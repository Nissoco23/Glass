/* SPDX-License-Identifier: MIT */
#ifndef NTASI_APPLE_AOP_T8142_SPKPROT_H
#define NTASI_APPLE_AOP_T8142_SPKPROT_H

/*
 * J813 (13-inch MacBook Air, M5, T8142) speaker protection: a voice-coil
 * thermal model driven by the four SN012776 amps' own V/I sense, a hard level
 * ceiling, and a fail-closed supervisor. Pure C: no MMIO, no WDK, no floating
 * point (Q31.32 helpers from AppleSpeakerSafetyCore), host-testable.
 *
 * ==========================================================================
 *                         THE MODEL IS LOADED AT RUNTIME
 * ==========================================================================
 * No speaker-specific number is compiled in. The thermal banks (voice-coil
 * and magnet thermal resistance and time constant, model ambient), the
 * per-lane temperature limits, the maximum thermal attenuation and the amp
 * full-scale voltage are this Mac's own: tools/extract-j813-speaker-model.py
 * reads them from the speaker tuning the Aurora installer extracted from the
 * owner's macOS, and writes the record this file parses
 * (ntasi_j813sp_model_parse) into the SpeakerProtectionModel registry value.
 * Every field is checked against generic physical bounds compiled in here;
 * a missing, corrupt or out-of-bounds record keeps the speakers muted
 * (NTASI_J813SP_MUTE_NO_MODEL) while the jack and microphones work.
 *
 * What is compiled in is policy, and it is more conservative than the
 * record's own limits:
 *   - limiting starts 20 C under the record's lowest soft limit (and never
 *     above 100 C), the ramp reaches its full attenuation 10 C under it
 *     (never above 110 C), the lane group then mutes until back at the ramp
 *     start, and a latched trip fires 5 C under it (never above 115 C);
 *   - the modelled power is max(mean(V*I), mean(V^2)/R_floor), with R_floor
 *     under any 4-ohm-class driver's Rdc: for a passive load
 *     P <= Vrms^2/Rdc, so the bound holds whatever the V/I alignment;
 *   - every loaded bank runs on every lane and the hottest governs, so a
 *     lane/bank mix-up cannot under-predict; the model ambient is the
 *     highest of the banks';
 *   - the start state is hot (every coil 1 C under the trip, magnets at the
 *     steady split of that rise), idle gaps cool by backward-Euler steps that
 *     always cool less than the exact solution;
 *   - heating integrates with forward Euler (>= exact), cooling with
 *     backward Euler (<= exact), on a 32-frame (0.67 ms) substep;
 *   - a hard level ceiling (SpeakerMaxGainDb, default -30 dB, never above
 *     0 dB re amp full scale) sits under all of it.
 * The record's full-scale voltage must agree within 1 dB with the amps'
 * programmed analog gain (TAS2764 gain law, +11 dBV + 0.5 dB per step); the
 * driver then uses the value from the gain law.
 *
 * ==========================================================================
 *                             SENSE LAYOUT
 * ==========================================================================
 * Eight S16 words per frame on base-ns RX0. The amps transmit V at 8-bit slot
 * 4k and I at 4k+2 (ADT speaker-config bytes 2/3; the J815 device tree uses
 * the same "V below I" order). So lane k: V = word 2k, I = word 2k+1, lanes
 * left woofer, right woofer, left tweeter, right tweeter. TAS2764-family
 * sense full scale: 14 V and 3.75 A.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "../AppleMcaAudio/AppleSpeakerSafetyCore.h"

#define NTASI_J813SP_MODEL_VERSION        2u   /* telemetry: runtime-loaded model */

#define NTASI_J813SP_SPEAKERS             4u
#define NTASI_J813SP_GROUPS               2u   /* 0 woofers, 1 tweeters */
#define NTASI_J813SP_SENSE_CHANNELS       8u
#define NTASI_J813SP_RENDER_SLOTS         4u
#define NTASI_J813SP_SAMPLE_RATE          48000u
#define NTASI_J813SP_SUBSTEP_FRAMES       32u  /* thermal substep, 0.67 ms at 48 kHz */

/* Sense full scale (TAS2764 family), thousandths. */
#define NTASI_J813SP_VS_SCALE_MILLI       14000
#define NTASI_J813SP_IS_SCALE_MILLI       3750

/* Highest CHNL_0 analog gain field the driver programs (TAS2764 gain law:
 * +11 dBV + 0.5 dB per step). */
#define NTASI_J813SP_AMP_GAIN_FIELD_MAX   15u

/* Hard level ceiling, dB re amp digital full scale (registry SpeakerMaxGainDb). */
#define NTASI_J813SP_CEILING_DEFAULT_DB   (-30)
#define NTASI_J813SP_CEILING_MAX_DB       0     /* DVC 0: the amps' own full scale */
#define NTASI_J813SP_CEILING_MIN_DB       (-60)
#define NTASI_J813SP_CEILING_ABSENT       0x7FFFFFFF

/* Thermal policy (milli-degC): offsets under the record's lowest soft limit,
 * and absolute caps that apply whatever the record says. */
#define NTASI_J813SP_RAMP_BELOW_SOFT_MDEG 20000
#define NTASI_J813SP_MUTE_BELOW_SOFT_MDEG 10000
#define NTASI_J813SP_TRIP_BELOW_SOFT_MDEG 5000
#define NTASI_J813SP_RAMP_CAP_MDEG        100000
#define NTASI_J813SP_MUTE_CAP_MDEG        110000
#define NTASI_J813SP_TRIP_CAP_MDEG        115000
#define NTASI_J813SP_START_BELOW_TRIP_MDEG 1000  /* hot start */
#define NTASI_J813SP_T_HYST_MDEG          5000   /* peak-hold hysteresis */

/* ---- the runtime model record (little-endian, NTASI_J813SP_REC_BYTES) ----
 *   0  u32 magic "ASPM"          4  u16 format (1)    6  u16 size (220)
 *   8  u8[4] board "j813"       12  u32 lanes (4)    16  u32 banks (1..4)
 *  20  u32 flags (0)
 *  24  bank[4] x 20: i32 rth_vc mK/W, tau_vc ms, rth_mag mK/W, tau_mag ms,
 *                    ambient mdegC (unused slots all zero)
 * 104  lane[4] x 20: u32 bank, i32 full-scale mV (peak), soft-limit mdegC,
 *                    hard-limit mdegC, max thermal attenuation mdB
 * 184  u8[32] SHA-256 of the source data (provenance, not checked)
 * 216  u32 CRC-32 (IEEE) of bytes 0..215
 */
#define NTASI_J813SP_REC_MAGIC            0x4D505341u /* "ASPM" */
#define NTASI_J813SP_REC_FORMAT           1u
#define NTASI_J813SP_REC_BYTES            220u
#define NTASI_J813SP_BANKS_MAX            4u

/* Generic physical bounds every loaded value must meet (not any machine's
 * numbers: what a laptop micro-speaker and its amp can plausibly be). */
#define NTASI_J813SP_RTH_MIN_MDEG_W       5000      /* 5 K/W */
#define NTASI_J813SP_RTH_MAX_MDEG_W       1000000   /* 1000 K/W */
#define NTASI_J813SP_TAU_MIN_MS           100       /* 0.1 s */
#define NTASI_J813SP_TAU_MAX_MS           600000    /* 600 s */
#define NTASI_J813SP_AMBIENT_MIN_MDEG     25000
#define NTASI_J813SP_AMBIENT_MAX_MDEG     70000
#define NTASI_J813SP_SOFT_MIN_MDEG        60000
#define NTASI_J813SP_SOFT_MAX_MDEG        130000
#define NTASI_J813SP_HARD_MAX_MDEG        160000
#define NTASI_J813SP_ATTEN_MIN_MDB        3000
#define NTASI_J813SP_ATTEN_MAX_MDB        30000
#define NTASI_J813SP_VFS_TOL_HALF_DB      2u        /* +-1 dB vs the gain law */

/* ntasi_j813sp_model_parse / model status (telemetry). */
#define NTASI_J813SP_MODEL_OK             0u
#define NTASI_J813SP_MODEL_ABSENT         1u
#define NTASI_J813SP_MODEL_BAD_SIZE       2u
#define NTASI_J813SP_MODEL_BAD_MAGIC      3u
#define NTASI_J813SP_MODEL_BAD_FORMAT     4u
#define NTASI_J813SP_MODEL_BAD_BOARD      5u
#define NTASI_J813SP_MODEL_BAD_CRC        6u
#define NTASI_J813SP_MODEL_OUT_OF_BOUNDS  7u  /* detail: byte offset of the field */
#define NTASI_J813SP_MODEL_VFS_MISMATCH   8u  /* detail: lane */

/* Fail-safe timing. */
#define NTASI_J813SP_STALE_MS             75u  /* ~3.5 sense periods of 1024 frames */
#define NTASI_J813SP_ARM_MIN_PERIODS      8u   /* fresh, quiet periods before output */
/*
 * Sense periods are only evidence once the amps' sense is on: the sense DMA
 * starts while the amps are still in SHUTDOWN with V/I sense powered down,
 * and the TDM RX slots then carry undriven-bus / start-up words (J813, first
 * boot of 0.1.342.829: UNEXPECTED_DRIVE on lane 0 within the first periods,
 * while every word read exactly 0 once the amps sat in MUTE). So nothing is
 * modelled or judged until ntasi_j813sp_sense_armed(), and then the next
 * ring's worth of periods (4 in flight + 1 straddling the arm) is discarded
 * too: any of them may hold words captured before the sense was on.
 */
#define NTASI_J813SP_SENSE_SETTLE_PERIODS 5u
#define NTASI_J813SP_STRIKES              2u   /* consecutive bad periods/windows */
#define NTASI_J813SP_WINDOW_PERIODS       12u  /* ~256 ms consistency window */

/* Sense plausibility (milli-units). */
#define NTASI_J813SP_DRIVEN_V_MV          20   /* Vrms that counts as driven */
#define NTASI_J813SP_DRIVEN_I_MA          5
#define NTASI_J813SP_R_CHECK_I_MA         10   /* Irms needed to judge R */
#define NTASI_J813SP_NEG_POWER_MW         10   /* -0.01 W */
/* Pre-arm, amps in MUTE: the measured floor is exactly 0 LSB on all eight
 * words; 20 mV / 5 mA rms is 47 / 44 LSB. Two consecutive periods. */
#define NTASI_J813SP_QUIET_V_MV           20
#define NTASI_J813SP_QUIET_I_MA           5
#define NTASI_J813SP_BLIND_MIN_MV         20   /* expected Vrms to run the blind check */

/* Latched trip reasons. */
#define NTASI_J813SP_TRIP_LEASE           0x00000001u /* sense stale while output on */
#define NTASI_J813SP_TRIP_OVER_TEMP       0x00000002u /* model >= T_TRIP */
#define NTASI_J813SP_TRIP_BAD_SENSE       0x00000004u /* mean power negative */
#define NTASI_J813SP_TRIP_IMPLAUSIBLE_Z   0x00000008u /* Vrms/Irms out of range */
#define NTASI_J813SP_TRIP_IMPLAUSIBLE_R   0x00000010u /* P/Irms^2 absurd */
#define NTASI_J813SP_TRIP_SENSE_MISMATCH  0x00000020u /* sense disagrees with render */
#define NTASI_J813SP_TRIP_OVER_VOLTAGE    0x00000040u /* above the ceiling */
#define NTASI_J813SP_TRIP_UNEXPECTED_DRIVE 0x00000080u /* drive while muted pre-arm */
#define NTASI_J813SP_TRIP_AMP_FAULT       0x00000100u /* INT_LTCH0 fault */
#define NTASI_J813SP_TRIP_DIE_TEMP        0x00000200u /* amp die >= 100 C */
#define NTASI_J813SP_TRIP_RATE            0x00000400u
#define NTASI_J813SP_TRIP_I2C             0x00000800u /* DVC write / readback */
#define NTASI_J813SP_TRIP_SENSE_CHANNEL   0x00001000u /* sense DMA not running */
#define NTASI_J813SP_TRIP_NOT_ARMED       0x00002000u /* output enabled unarmed */
#define NTASI_J813SP_TRIP_INTERNAL        0x00004000u
#define NTASI_J813SP_TRIP_EXPLICIT        0x00008000u

/* Live mute reasons (0 == output permitted). */
#define NTASI_J813SP_MUTE_NOT_AUTHORISED  0x00000001u /* SpeakerAudible != 1 */
#define NTASI_J813SP_MUTE_NO_STREAM       0x00000002u
#define NTASI_J813SP_MUTE_NOT_ARMED       0x00000004u
#define NTASI_J813SP_MUTE_SENSE_STALE     0x00000008u
#define NTASI_J813SP_MUTE_TRIPPED         0x00000010u
#define NTASI_J813SP_MUTE_THERMAL_WOOFER  0x00000020u
#define NTASI_J813SP_MUTE_THERMAL_TWEETER 0x00000040u
#define NTASI_J813SP_MUTE_NO_MODEL        0x00000080u /* no valid model record */

#define NTASI_J813SP_NO_SPEAKER           0xFFFFFFFFu

enum ntasi_j813sp_role {
    NTASI_J813SP_WOOFER = 0,
    NTASI_J813SP_TWEETER = 1,
};

/* One two-node (voice coil, magnet) thermal network. */
struct ntasi_j813sp_thermal_cfg {
    int32_t rth_vc_mdeg_per_w;
    int32_t tau_vc_ms;
    int32_t rth_mag_mdeg_per_w;
    int32_t tau_mag_ms;
    int32_t ambient_mdeg;
};

struct ntasi_j813sp_lane_cfg {
    uint32_t bank;
    int32_t  vfs_mv;
    int32_t  soft_mdeg;
    int32_t  hard_mdeg;
    int32_t  max_atten_mdb;
};

/* A parsed, bounds-checked model record. */
struct ntasi_j813sp_model {
    uint32_t bank_count;
    struct ntasi_j813sp_thermal_cfg bank[NTASI_J813SP_BANKS_MAX];
    struct ntasi_j813sp_lane_cfg lane[NTASI_J813SP_SPEAKERS];
    uint8_t  source_sha256[32];
};

/* CRC-32 (IEEE 802.3, reflected, as zlib). */
uint32_t ntasi_j813sp_crc32(const uint8_t *buf, size_t len);

/*
 * Parse and bounds-check a model record. Returns NTASI_J813SP_MODEL_*; on
 * anything but OK, *out is zeroed and *detail names the offending byte
 * offset (or 0). The full-scale cross-check against the amp gain is done by
 * ntasi_j813sp_init, which knows the gain.
 */
uint32_t ntasi_j813sp_model_parse(const uint8_t *buf, size_t len,
                                  struct ntasi_j813sp_model *out, uint32_t *detail);

struct ntasi_j813sp_speaker_cfg {
    const char *name;
    enum ntasi_j813sp_role role;
    uint8_t vs_chan;
    uint8_t is_chan;
    int32_t r_floor_mohm;   /* below any plausible Rdc: power bound */
    int32_t z_min_mohm;     /* Vrms/Irms plausibility */
    int32_t z_max_mohm;
    int32_t r_eff_min_mohm; /* mean(VI)/Irms^2 lower bound */
};

extern const struct ntasi_j813sp_speaker_cfg ntasi_j813sp_speakers[NTASI_J813SP_SPEAKERS];

/* Energy factor 10^(-k/20) for k half-dB steps (Q32), k = 0..201. */
#define NTASI_J813SP_DB_TABLE_STEPS 202u
extern const uint64_t ntasi_j813sp_half_db_energy[NTASI_J813SP_DB_TABLE_STEPS];

/* Per-substep Euler coefficients of one bank (heating up, cooling down). */
struct ntasi_j813sp_alphas {
    ntasi_fx_t vc_up, vc_dn, mg_up, mg_dn;
};

struct ntasi_j813sp_net {
    ntasi_fx_t t_coil;
    ntasi_fx_t t_mag;
};

struct ntasi_j813sp_speaker {
    struct ntasi_j813sp_net net[NTASI_J813SP_BANKS_MAX]; /* every bank runs */
    ntasi_fx_t t_gov;                /* hottest node of every network */
    ntasi_fx_t t_hold;               /* hysteresis hold, drives the gain law */

    /* last sense period */
    ntasi_fx_t p_vi;                 /* W, signed */
    ntasi_fx_t p_bound;              /* W */
    ntasi_fx_t e_v;                  /* mean V^2 (DC included: drives the bound) */
    ntasi_fx_t e_i;                  /* mean I^2 */
    ntasi_fx_t e_v_ac;               /* mean-removed, for the plausibility checks */
    ntasi_fx_t e_i_ac;
    ntasi_fx_t r_eff;                /* ohm, AC power / Irms^2; 0 when not judged */
    ntasi_fx_t z2;                   /* (Vrms/Irms)^2, 0 when not driven */
    uint32_t   strikes_neg;
    uint32_t   strikes_z;
    uint32_t   strikes_r;
    uint32_t   strikes_quiet;
    uint16_t   v_peak;                /* last period max |word| (LSB) */
    uint16_t   i_peak;
    bool       v_seen;
    bool       i_seen;

    /* consistency window */
    ntasi_fx_t win_meas;             /* sum of per-period E_v */
    uint32_t   win_meas_n;
    ntasi_fx_t win_exp_lo;           /* sum of E_exp * frames, max attenuation */
    ntasi_fx_t win_exp_hi;           /* min attenuation */
    uint32_t   win_exp_frames;
    uint32_t   strikes_blind;
    uint32_t   strikes_over;
    ntasi_fx_t last_win_exp;         /* V^2 */
    ntasi_fx_t last_win_meas;

    uint8_t    dvc;                  /* what the amp should hold now */
};

struct ntasi_j813sp {
    struct ntasi_j813sp_speaker spk[NTASI_J813SP_SPEAKERS];

    /* The loaded model and the policy derived from it. */
    bool     model_valid;
    uint32_t model_status;           /* NTASI_J813SP_MODEL_* */
    uint32_t model_detail;
    struct ntasi_j813sp_model model;
    int32_t  t_ambient_mdeg;
    int32_t  t_ramp_mdeg;            /* limiting starts */
    int32_t  t_mute_mdeg;            /* full ramp, then mute */
    int32_t  t_trip_mdeg;            /* latched */
    int32_t  ramp_atten_mdb;
    int32_t  vfs_mv;                 /* from the gain law */

    /* Constants in fx, computed once at init (the model runs in a DPC). */
    ntasi_fx_t k_amb;
    ntasi_fx_t k_rth_vc[NTASI_J813SP_BANKS_MAX];
    ntasi_fx_t k_rth_mag[NTASI_J813SP_BANKS_MAX];
    struct ntasi_j813sp_alphas k_alpha[NTASI_J813SP_BANKS_MAX];  /* 32-frame substep */
    ntasi_fx_t k_r_floor[NTASI_J813SP_SPEAKERS];

    int32_t  ceiling_db;             /* effective, clamped */
    int32_t  ceiling_requested_db;   /* as read; NTASI_J813SP_CEILING_ABSENT */
    bool     ceiling_request_invalid;
    uint32_t ceiling_steps;          /* DVC steps of the ceiling */
    ntasi_fx_t vfs2;                 /* (amp full-scale peak V)^2 */
    ntasi_fx_t e_allow;              /* largest plausible E_v under the ceiling */

    bool     authorised;             /* SpeakerAudible == 1 */
    bool     stream_running;
    bool     armed;
    bool     output_active;
    bool     tripped;
    uint32_t trip_mask;
    uint32_t trip_speaker;

    bool     group_muted[NTASI_J813SP_GROUPS];
    int32_t  group_atten_mdb[NTASI_J813SP_GROUPS];

    uint64_t model_100ns;            /* time the model was last advanced to */
    uint64_t last_sense_100ns;
    bool     have_sense;
    uint64_t sense_periods;
    uint64_t sense_frames;
    uint32_t periods_since_start;     /* live (judged) periods this stream */
    bool     sense_live;              /* the amps' V/I sense is on */
    uint32_t settle_left;
    uint64_t periods_discarded;

    /* Snapshot of the first trip (telemetry). */
    uint64_t trip_period;             /* sense_periods + periods_discarded at the trip */
    ntasi_fx_t trip_e_v;
    ntasi_fx_t trip_e_i;
    uint16_t trip_v_peak;
    uint16_t trip_i_peak;
    ntasi_fx_t trip_win_exp;          /* the lane's last consistency window */
    ntasi_fx_t trip_win_meas;
    uint32_t win_periods;
};

/* ---- lifecycle ---------------------------------------------------------- */

/* Clamp a SpeakerMaxGainDb registry value. Absent or positive (invalid) ->
 * the default; otherwise clamped into [CEILING_MIN_DB, CEILING_MAX_DB]. */
int32_t ntasi_j813sp_clamp_ceiling_db(int32_t requested_db, bool present, bool *invalid);

/*
 * Post-condition: not armed, not tripped, every DVC 0xC8, both groups
 * thermally muted, every coil 1 C under the trip (hot start).
 * @model/@model_len: the SpeakerProtectionModel record (NULL when absent);
 * without a valid one the speakers stay muted (NTASI_J813SP_MUTE_NO_MODEL).
 * @amp_gain_field is the CHNL_0 gain the amps were programmed with.
 */
void ntasi_j813sp_init(struct ntasi_j813sp *sp, const uint8_t *model, size_t model_len,
                       int32_t ceiling_requested_db, bool ceiling_present, bool authorised,
                       uint32_t amp_gain_field, uint64_t now_100ns);

/* Speaker stream start / stop. Start cools the model over the gap. */
void ntasi_j813sp_stream_begin(struct ntasi_j813sp *sp, uint64_t now_100ns);
void ntasi_j813sp_stream_end(struct ntasi_j813sp *sp, uint64_t now_100ns);

/* The amps are in MUTE with V/I sense powered and settled: sense periods
 * become evidence after NTASI_J813SP_SENSE_SETTLE_PERIODS more. */
void ntasi_j813sp_sense_armed(struct ntasi_j813sp *sp);

/* Output (amps ACTIVE) on/off. Enabling while render is not permitted trips. */
void ntasi_j813sp_set_output_active(struct ntasi_j813sp *sp, bool active, uint64_t now_100ns);

/* ---- data --------------------------------------------------------------- */

/* One sense period: @frames holds frame_count * 8 interleaved S16 words. */
void ntasi_j813sp_on_sense(struct ntasi_j813sp *sp, uint64_t now_100ns,
                           const int16_t *frames, size_t frame_count,
                           uint32_t sample_rate);

/* One render period as written to the speaker DMA (4 x S24_LE words per frame:
 * the low 24 bits are what the serializer sends, so that is what is modelled) and the
 * DVCs in force: @dvc_lo_att is the least attenuation either programmed or
 * requested, @dvc_hi_att the most. */
void ntasi_j813sp_on_render(struct ntasi_j813sp *sp, const int32_t *frames,
                            size_t frame_count,
                            const uint8_t dvc_lo_att[NTASI_J813SP_SPEAKERS],
                            const uint8_t dvc_hi_att[NTASI_J813SP_SPEAKERS]);

/* ---- supervision -------------------------------------------------------- */

/* Watchdog: trips on stale sense while output is active, or when the sense
 * channel is not running while the speaker stream is. Call from every timer. */
void ntasi_j813sp_tick(struct ntasi_j813sp *sp, uint64_t now_100ns, bool sense_channel_running);

void ntasi_j813sp_trip(struct ntasi_j813sp *sp, uint32_t reason, uint32_t speaker);
void ntasi_j813sp_on_amp_fault(struct ntasi_j813sp *sp, uint32_t speaker, uint8_t int_ltch0);
void ntasi_j813sp_on_die_temp(struct ntasi_j813sp *sp, uint32_t speaker, uint8_t raw);

/* THE render gate: authorised, armed, untripped, fresh sense, and at least
 * one group not thermally muted. Re-checked for every period. */
bool ntasi_j813sp_render_permitted(const struct ntasi_j813sp *sp, uint64_t now_100ns);

/* DVC the amp of @speaker must hold now (0xC8 unless render is permitted). */
uint8_t ntasi_j813sp_dvc(const struct ntasi_j813sp *sp, uint32_t speaker, uint64_t now_100ns);

uint32_t ntasi_j813sp_mute_reasons(const struct ntasi_j813sp *sp, uint64_t now_100ns);

/* Milliseconds since the last sense period (UINT32_MAX when none). */
uint32_t ntasi_j813sp_sense_age_ms(const struct ntasi_j813sp *sp, uint64_t now_100ns);

/* Gain cap of @speaker in milli-dB re amp full scale (INT32_MIN when muted). */
int32_t ntasi_j813sp_gain_cap_mdb(const struct ntasi_j813sp *sp, uint32_t speaker,
                                  uint64_t now_100ns);

const char *ntasi_j813sp_trip_name(uint32_t trip_mask);

/* ---- telemetry helpers (integers for the status record) ------------------ */

int32_t  ntasi_j813sp_fx_to_milli_sat(ntasi_fx_t v);
int32_t  ntasi_j813sp_fx_to_micro_sat(ntasi_fx_t v);
/* sqrt of a non-negative fx value, returned in millionths (uV from V^2). */
uint32_t ntasi_j813sp_fx_sqrt_micro(ntasi_fx_t v2);

#endif /* NTASI_APPLE_AOP_T8142_SPKPROT_H */
