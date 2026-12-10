/* SPDX-License-Identifier: MIT */
/*
 * Host tests for AppleAopT8142SpkProt (J813 speaker protection).
 * Runs under -std=c11 -Wall -Wextra -Wpedantic -Wconversion -Werror and ASan/UBSan.
 *
 * Written from the ways the J813 protection could let a speaker cook or the
 * fail-safes could fail open, none of which is visible until it is too late:
 *
 *   0. A model record that is absent, corrupt or physically implausible is
 *      used instead of keeping the speakers muted.
 *   1. The model is quiet when it should be hot: wrong record decoding, wrong
 *      sense scaling, wrong substep length, or heating integrated slower than
 *      the exact two-pole response under sustained power.
 *   2. Stale or absent sense does not mute within 100 ms while the amps play.
 *   3. Absurd sense (open coil, dead V or I lane, shorted coil, resistive part
 *      below 1 ohm, negative power) is believed instead of tripping.
 *   4. The ramp-down curve is wrong: limiting starts late, is not monotonic,
 *      rounds toward louder, or the thermal mute does not hold to T_SOFT.
 *   5. The level ceiling is not enforced: SpeakerMaxGainDb can go above
 *      0 dB, a positive (sign-error) value opens it, or a measured voltage
 *      above it is tolerated.
 *   6. The gate opens before arming, without authorisation, or after a trip.
 *   7. Blind sense (all zeros while the render plays) is not caught.
 *   8. A lane is modelled only with its own (possibly cooler) bank.
 *
 * Every model value here is synthetic (physically sensible, not any Mac's).
 *   9. Idle cooling cools faster than physics.
 *  10. Amp fault latches / die temperature do not trip.
 *  11. Sense words from before the amps' sense is on (SHUTDOWN bus words,
 *      start-up garbage -- J813 first boot tripped UNEXPECTED_DRIVE on them)
 *      are judged, or a real drive on a muted amp is no longer caught.
 */

#include <assert.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../AppleAopT8142SpkProt.h"

#define PERIOD 1024u
#define MS(x) ((uint64_t)(x) * 10000u)
#define SEC(x) ((uint64_t)(x) * 10000000u)

static int16_t g_sense[PERIOD * NTASI_J813SP_SENSE_CHANNELS];
static int32_t g_render[480u * NTASI_J813SP_RENDER_SLOTS];

static double fx_to_d(ntasi_fx_t v)
{
    return (double)v / 4294967296.0;
}

static double mdeg(ntasi_fx_t v)
{
    return fx_to_d(v);
}

/* Fill one period: every lane a +-a_v / +-a_i square wave at 1 kHz (24-sample
 * half periods), V and I in phase (a resistor). */
static void fill_square(int16_t a_v[4], int16_t a_i[4])
{
    uint32_t f;
    uint32_t k;

    for (f = 0u; f < PERIOD; f++) {
        int sign = ((f / 24u) & 1u) ? -1 : 1;
        for (k = 0u; k < 4u; k++) {
            g_sense[f * 8u + 2u * k] = (int16_t)(sign * a_v[k]);
            g_sense[f * 8u + 2u * k + 1u] = (int16_t)(sign * a_i[k]);
        }
    }
}

static void fill_quiet(void)
{
    memset(g_sense, 0, sizeof(g_sense));
}

/* ---- the synthetic model record ------------------------------------------- */

/* Bank A slow and cool, bank B fast and hot; lanes 0-1 on A, 2-3 on B. Soft
 * limit 118 C -> ramp 98, mute 108, trip 113, hot start 112; 10 dB ramp;
 * model ambient 45 C; full scale = the gain law at field 15 (11.89 V). */
#define T_RAMP   98.0
#define T_MUTE   108.0
#define T_TRIP   113.0
#define T_AMB    45.0
#define ATTEN_DB 10.0
static const struct ntasi_j813sp_thermal_cfg k_bank[2] = {
    { 30000, 5000, 25000, 60000, 45000 },
    { 120000, 2000, 180000, 45000, 45000 },
};
static uint8_t g_model[NTASI_J813SP_REC_BYTES];

static void put32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
    p[2] = (uint8_t)(v >> 16);
    p[3] = (uint8_t)(v >> 24);
}

static void seal(uint8_t *b)
{
    put32(b + NTASI_J813SP_REC_BYTES - 4u, ntasi_j813sp_crc32(b, NTASI_J813SP_REC_BYTES - 4u));
}

static void build_model(uint8_t *b)
{
    uint32_t k;

    memset(b, 0, NTASI_J813SP_REC_BYTES);
    put32(b + 0, NTASI_J813SP_REC_MAGIC);
    put32(b + 4, NTASI_J813SP_REC_FORMAT | (NTASI_J813SP_REC_BYTES << 16));
    memcpy(b + 8, "j813", 4);
    put32(b + 12, 4u);
    put32(b + 16, 2u);
    for (k = 0u; k < 2u; k++) {
        uint8_t *q = b + 24u + 20u * k;
        put32(q + 0, (uint32_t)k_bank[k].rth_vc_mdeg_per_w);
        put32(q + 4, (uint32_t)k_bank[k].tau_vc_ms);
        put32(q + 8, (uint32_t)k_bank[k].rth_mag_mdeg_per_w);
        put32(q + 12, (uint32_t)k_bank[k].tau_mag_ms);
        put32(q + 16, (uint32_t)k_bank[k].ambient_mdeg);
    }
    for (k = 0u; k < 4u; k++) {
        uint8_t *q = b + 104u + 20u * k;
        put32(q + 0, k / 2u);
        put32(q + 4, 11890u);
        put32(q + 8, 118000u);
        put32(q + 12, 128000u);
        put32(q + 16, 10000u);
    }
    for (k = 0u; k < 32u; k++)
        b[184u + k] = (uint8_t)(0xA0u + k);
    seal(b);
}

static void init_sp(struct ntasi_j813sp *sp, int32_t ceiling_db, bool authorised, uint64_t now)
{
    ntasi_j813sp_init(sp, g_model, sizeof(g_model), ceiling_db, true, authorised, 15u, now);
    assert(sp->model_valid);
}

/* The amps' sense is on: arm it and feed the settle periods (garbage-proof). */
static void go_live(struct ntasi_j813sp *sp, uint64_t *now)
{
    uint32_t p;

    ntasi_j813sp_sense_armed(sp);
    for (p = 0u; p < NTASI_J813SP_SENSE_SETTLE_PERIODS; p++) {
        *now += MS(21);
        ntasi_j813sp_on_sense(sp, *now, g_sense, PERIOD, 48000u);
    }
}

/* A system 1 h after load (cool), armed, with @authorised. */
static uint64_t make_armed(struct ntasi_j813sp *sp, bool authorised, int32_t ceiling_db)
{
    uint64_t now = SEC(3600);
    uint32_t p;

    init_sp(sp, ceiling_db, authorised, 0u);
    ntasi_j813sp_stream_begin(sp, now);
    fill_quiet();
    go_live(sp, &now);
    for (p = 0u; p < NTASI_J813SP_ARM_MIN_PERIODS; p++) {
        now += MS(21);
        ntasi_j813sp_on_sense(sp, now, g_sense, PERIOD, 48000u);
    }
    assert(sp->armed && !sp->tripped);
    return now;
}

/* Exact two-pole reference: RK4 on the voice-coil / magnet network. */
struct ref_net {
    double coil, mag;
};

static void ref_step(struct ref_net *r, const struct ntasi_j813sp_thermal_cfg *c, double p,
                     double dt)
{
    double rc = c->rth_vc_mdeg_per_w / 1000.0, rm = c->rth_mag_mdeg_per_w / 1000.0;
    double tc = c->tau_vc_ms / 1000.0, tm = c->tau_mag_ms / 1000.0;
    double k1c, k1m, k2c, k2m, k3c, k3m, k4c, k4m;

#define DC(C, M) (((M) + p * rc - (C)) / tc)
#define DM(M) ((c->ambient_mdeg / 1000.0 + p * rm - (M)) / tm)
    k1c = DC(r->coil, r->mag);
    k1m = DM(r->mag);
    k2c = DC(r->coil + dt / 2 * k1c, r->mag + dt / 2 * k1m);
    k2m = DM(r->mag + dt / 2 * k1m);
    k3c = DC(r->coil + dt / 2 * k2c, r->mag + dt / 2 * k2m);
    k3m = DM(r->mag + dt / 2 * k2m);
    k4c = DC(r->coil + dt * k3c, r->mag + dt * k3m);
    k4m = DM(r->mag + dt * k3m);
#undef DC
#undef DM
    r->coil += dt / 6 * (k1c + 2 * k2c + 2 * k3c + k4c);
    r->mag += dt / 6 * (k1m + 2 * k2m + 2 * k3m + k4m);
}

/* ---- 0. the model record ---------------------------------------------------- */

static uint32_t parse_status(const uint8_t *b, uint32_t *detail)
{
    struct ntasi_j813sp_model m;
    return ntasi_j813sp_model_parse(b, NTASI_J813SP_REC_BYTES, &m, detail);
}

/* Patch one i32 field, reseal, expect OUT_OF_BOUNDS naming that offset. */
static void expect_oob(uint32_t off, int32_t v)
{
    uint8_t b[NTASI_J813SP_REC_BYTES];
    uint32_t detail = 0u;

    build_model(b);
    put32(b + off, (uint32_t)v);
    seal(b);
    assert(parse_status(b, &detail) == NTASI_J813SP_MODEL_OUT_OF_BOUNDS);
    assert(detail == off);
}

static void test_model_record(void)
{
    uint8_t b[NTASI_J813SP_REC_BYTES];
    struct ntasi_j813sp_model m;
    struct ntasi_j813sp sp;
    uint32_t detail = 99u;
    uint32_t k;

    /* CRC-32 is zlib's. */
    assert(ntasi_j813sp_crc32((const uint8_t *)"123456789", 9u) == 0xCBF43926u);

    build_model(b);
    assert(ntasi_j813sp_model_parse(b, sizeof(b), &m, &detail) == NTASI_J813SP_MODEL_OK);
    assert(detail == 0u && m.bank_count == 2u);
    assert(m.bank[1].rth_mag_mdeg_per_w == 180000 && m.lane[3].bank == 1u);
    assert(m.source_sha256[0] == 0xA0u && m.source_sha256[31] == 0xBFu);

    /* Policy derived from the record, under the compiled caps. */
    init_sp(&sp, -30, true, 0u);
    assert(sp.t_ramp_mdeg == 98000 && sp.t_mute_mdeg == 108000 && sp.t_trip_mdeg == 113000);
    assert(sp.t_ambient_mdeg == 45000 && sp.ramp_atten_mdb == 10000);
    assert(sp.vfs_mv >= 11880 && sp.vfs_mv <= 11899); /* +18.5 dBV, peak */
    /* A record with soft limits far above the caps is capped. */
    build_model(b);
    for (k = 0u; k < 4u; k++) {
        put32(b + 104u + 20u * k + 8u, 130000u);
        put32(b + 104u + 20u * k + 12u, 140000u);
    }
    seal(b);
    ntasi_j813sp_init(&sp, b, sizeof(b), -30, true, true, 15u, 0u);
    assert(sp.model_valid && sp.t_ramp_mdeg == 100000 && sp.t_mute_mdeg == 110000 &&
           sp.t_trip_mdeg == 115000);

    /* Framing. */
    assert(ntasi_j813sp_model_parse(NULL, 0u, &m, &detail) == NTASI_J813SP_MODEL_ABSENT);
    build_model(b);
    assert(ntasi_j813sp_model_parse(b, sizeof(b) - 1u, &m, &detail) ==
           NTASI_J813SP_MODEL_BAD_SIZE);
    b[0] ^= 1u;
    assert(parse_status(b, &detail) == NTASI_J813SP_MODEL_BAD_MAGIC);
    build_model(b);
    b[100] ^= 0x10u;                  /* one bit, CRC not resealed */
    assert(parse_status(b, &detail) == NTASI_J813SP_MODEL_BAD_CRC);
    build_model(b);
    put32(b + 4, 2u | (NTASI_J813SP_REC_BYTES << 16));
    seal(b);
    assert(parse_status(b, &detail) == NTASI_J813SP_MODEL_BAD_FORMAT);
    build_model(b);
    b[10] = '2';                      /* "j823" */
    seal(b);
    assert(parse_status(b, &detail) == NTASI_J813SP_MODEL_BAD_BOARD);
    build_model(b);
    b[24u + 20u * 3u] = 1u;           /* unused bank slot not zero */
    seal(b);
    assert(parse_status(b, &detail) == NTASI_J813SP_MODEL_BAD_FORMAT);
    build_model(b);
    put32(b + 104u + 20u * 2u, 0u);   /* bank 1 used by one lane only: fine */
    seal(b);
    assert(parse_status(b, &detail) == NTASI_J813SP_MODEL_OK);
    put32(b + 104u + 20u * 3u, 0u);   /* bank 1 used by no lane */
    seal(b);
    assert(parse_status(b, &detail) == NTASI_J813SP_MODEL_OUT_OF_BOUNDS && detail == 16u);

    /* Generic physical bounds, field by field. */
    expect_oob(16u, 0);                          /* no bank */
    expect_oob(16u, 5);                          /* too many banks */
    expect_oob(24u + 0u, 4000);                  /* Rth_vc < 5 K/W */
    expect_oob(24u + 0u, 1000001);
    expect_oob(24u + 4u, 99);                    /* tau_vc < 0.1 s */
    expect_oob(24u + 8u, 0);                     /* Rth_mag */
    expect_oob(24u + 12u, 4000);                 /* tau_mag < tau_vc */
    expect_oob(24u + 12u, 600001);
    expect_oob(24u + 20u + 16u, 24000);          /* ambient */
    expect_oob(24u + 20u + 16u, 71000);
    expect_oob(104u + 0u, 2);                    /* lane bank >= banks */
    expect_oob(104u + 20u + 4u, 500);            /* full scale */
    expect_oob(104u + 40u + 8u, 59000);          /* soft limit */
    expect_oob(104u + 40u + 8u, 131000);
    expect_oob(104u + 60u + 12u, 117000);        /* hard < soft */
    expect_oob(104u + 60u + 12u, 161000);
    expect_oob(104u + 16u, 2000);                /* max attenuation */
    expect_oob(104u + 16u, 31000);

    /* Full scale must match the amps' gain within 1 dB. */
    build_model(b);
    put32(b + 104u + 20u * 2u + 4u, 9000u);      /* -2.4 dB */
    seal(b);
    ntasi_j813sp_init(&sp, b, sizeof(b), -30, true, true, 15u, 0u);
    assert(!sp.model_valid && sp.model_status == NTASI_J813SP_MODEL_VFS_MISMATCH &&
           sp.model_detail == 2u);
    build_model(b);
    ntasi_j813sp_init(&sp, b, sizeof(b), -30, true, true, 11u, 0u); /* 2 dB lower gain */
    assert(!sp.model_valid && sp.model_status == NTASI_J813SP_MODEL_VFS_MISMATCH);

    /* Absent or invalid: muted for good -- armed, authorised, fresh, cool and
     * still never permitted, reason NO_MODEL; the checks keep running. */
    {
        uint64_t now = SEC(3600);
        ntasi_j813sp_init(&sp, NULL, 0u, -30, true, true, 15u, 0u);
        assert(!sp.model_valid && sp.model_status == NTASI_J813SP_MODEL_ABSENT);
        ntasi_j813sp_stream_begin(&sp, now);
        fill_quiet();
        ntasi_j813sp_sense_armed(&sp);
        for (k = 0u; k < 20u; k++)
            ntasi_j813sp_on_sense(&sp, now += MS(21), g_sense, PERIOD, 48000u);
        assert(sp.armed && !sp.tripped && !ntasi_j813sp_render_permitted(&sp, now));
        assert(ntasi_j813sp_mute_reasons(&sp, now) == NTASI_J813SP_MUTE_NO_MODEL);
        for (k = 0u; k < 4u; k++)
            assert(ntasi_j813sp_dvc(&sp, k, now) == 0xC8u);
        ntasi_j813sp_set_output_active(&sp, true, now);
        assert(sp.tripped && !sp.output_active);
    }

    /* Lane k: V word 2k, I word 2k+1, order LW RW LT RT; generic lane bounds. */
    for (k = 0u; k < 4u; k++) {
        assert(ntasi_j813sp_speakers[k].vs_chan == 2u * k);
        assert(ntasi_j813sp_speakers[k].is_chan == 2u * k + 1u);
        assert(ntasi_j813sp_speakers[k].r_floor_mohm == 2000);
    }
    assert(ntasi_j813sp_speakers[0].role == NTASI_J813SP_WOOFER);
    assert(ntasi_j813sp_speakers[3].role == NTASI_J813SP_TWEETER);
    assert(NTASI_J813SP_STALE_MS < 100u);

    /* The half-dB table: 0 dB, -20 dB. */
    assert(ntasi_j813sp_half_db_energy[0] == 0x100000000ULL);
    assert(ntasi_j813sp_half_db_energy[40] == 42949673ULL);
}

/* ---- 5. the ceiling ---------------------------------------------------------- */

static void test_ceiling(void)
{
    bool invalid = true;
    struct ntasi_j813sp sp;
    uint64_t now;
    uint32_t k;

    assert(ntasi_j813sp_clamp_ceiling_db(0, false, &invalid) == -30 && !invalid);
    assert(ntasi_j813sp_clamp_ceiling_db(-45, true, &invalid) == -45 && !invalid);
    assert(ntasi_j813sp_clamp_ceiling_db(-10, true, &invalid) == -10 && !invalid);
    assert(ntasi_j813sp_clamp_ceiling_db(0, true, &invalid) == 0 && !invalid);
    assert(ntasi_j813sp_clamp_ceiling_db(-90, true, &invalid) == -60 && !invalid);
    /* "30" meant -30 (or nonsense): never louder, flagged. */
    assert(ntasi_j813sp_clamp_ceiling_db(30, true, &invalid) == -30 && invalid);
    assert(ntasi_j813sp_clamp_ceiling_db(INT32_MAX, true, &invalid) == -30 && invalid);

    /* Nominal DVC is exactly the ceiling: -30 dB = 60 steps; -3 dB = 6; 0 dB = 0. */
    now = make_armed(&sp, true, -30);
    for (k = 0u; k < 4u; k++)
        assert(ntasi_j813sp_dvc(&sp, k, now) == 60u);
    assert(ntasi_j813sp_gain_cap_mdb(&sp, 0u, now) == -30000);
    now = make_armed(&sp, true, 6);
    assert(sp.ceiling_db == -30 && sp.ceiling_request_invalid);
    now = make_armed(&sp, true, -3);
    for (k = 0u; k < 4u; k++)
        assert(ntasi_j813sp_dvc(&sp, k, now) == 6u);
    now = make_armed(&sp, true, 0);
    for (k = 0u; k < 4u; k++)
        assert(ntasi_j813sp_dvc(&sp, k, now) == 0u);

    /* A measured voltage above the ceiling trips at once (one period). */
    {
        int16_t av[4] = { 0, 0, 0, 0 };
        int16_t ai[4] = { 0, 0, 0, 0 };
        now = make_armed(&sp, true, -30);
        /* -30 dB: 11.89 V * 0.0316 = 0.376 V peak; allow (x2 energy) = 0.53 V.
         * Drive 0.6 V square on LT (1404 LSB), 4 ohm. */
        av[2] = 1404;
        ai[2] = 524;
        fill_square(av, ai);
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
        assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_OVER_VOLTAGE) != 0u);
        assert(sp.trip_speaker == 2u);
        assert(!ntasi_j813sp_render_permitted(&sp, now));
        for (k = 0u; k < 4u; k++)
            assert(ntasi_j813sp_dvc(&sp, k, now) == 0xC8u);
    }
}

/* ---- 6. the gate ------------------------------------------------------------- */

static void test_gate(void)
{
    struct ntasi_j813sp sp;
    uint64_t now = 0u;
    uint32_t k;

    /* Post-init: hot, muted, not armed, every DVC locked, nothing permitted. */
    init_sp(&sp, -30, true, now);
    assert(!sp.armed && !sp.tripped && !sp.output_active);
    assert(sp.group_muted[0] && sp.group_muted[1]);
    for (k = 0u; k < 4u; k++) {
        assert(ntasi_j813sp_dvc(&sp, k, now) == 0xC8u);
        assert(mdeg(sp.spk[k].t_gov) >= T_TRIP - 1.001 && mdeg(sp.spk[k].t_gov) < T_TRIP - 0.999);
    }
    assert(!ntasi_j813sp_render_permitted(&sp, now));

    /* Hot start: a stream 1 s after load is still thermally muted; one that
     * starts 10 s after load is not. */
    ntasi_j813sp_stream_begin(&sp, SEC(1));
    assert(sp.group_muted[0] && sp.group_muted[1]);
    ntasi_j813sp_stream_end(&sp, SEC(1));
    ntasi_j813sp_stream_begin(&sp, SEC(10));
    assert(!sp.group_muted[0] && !sp.group_muted[1]);
    ntasi_j813sp_stream_end(&sp, SEC(10));
    init_sp(&sp, -30, true, now);

    /* Enabling output before the gate opens is itself a trip. */
    ntasi_j813sp_set_output_active(&sp, true, now);
    assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_NOT_ARMED) != 0u);
    assert(!sp.output_active);

    /* Arming needs ARM_MIN fresh periods after the stream starts. */
    init_sp(&sp, -30, true, 0u);
    now = SEC(3600);
    ntasi_j813sp_stream_begin(&sp, now);
    fill_quiet();
    go_live(&sp, &now);
    for (k = 0u; k + 1u < NTASI_J813SP_ARM_MIN_PERIODS; k++) {
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
        assert(!ntasi_j813sp_render_permitted(&sp, now));
    }
    now += MS(21);
    ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    assert(ntasi_j813sp_render_permitted(&sp, now));
    assert(ntasi_j813sp_mute_reasons(&sp, now) == 0u);

    /* SpeakerAudible != 1: armed, cool, fresh -- and still never permitted. */
    now = make_armed(&sp, false, -30);
    assert(!ntasi_j813sp_render_permitted(&sp, now));
    assert((ntasi_j813sp_mute_reasons(&sp, now) & NTASI_J813SP_MUTE_NOT_AUTHORISED) != 0u);
    for (k = 0u; k < 4u; k++)
        assert(ntasi_j813sp_dvc(&sp, k, now) == 0xC8u);

    /* 11. Drive on the coil while muted before arming: a trip once the sense
     * is on and settled, if it persists for two periods (85 mV here). */
    {
        int16_t av[4] = { 200, 0, 0, 0 };
        int16_t ai[4] = { 200, 0, 0, 0 };
        now = SEC(10);
        init_sp(&sp, -30, true, 0u);
        ntasi_j813sp_stream_begin(&sp, now);
        fill_quiet();
        go_live(&sp, &now);
        fill_square(av, ai);
        ntasi_j813sp_on_sense(&sp, now + MS(21), g_sense, PERIOD, 48000u);
        assert(!sp.tripped);
        ntasi_j813sp_on_sense(&sp, now + MS(42), g_sense, PERIOD, 48000u);
        assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_UNEXPECTED_DRIVE) != 0u);
        assert(sp.trip_speaker == 0u && !sp.armed);
        /* The trip snapshot names what was seen. */
        assert(sp.trip_v_peak == 200u && sp.trip_i_peak == 200u);
        assert(ntasi_j813sp_fx_sqrt_micro(sp.trip_e_v) > 85000u &&
               ntasi_j813sp_fx_sqrt_micro(sp.trip_e_v) < 86000u);
    }

    /* 11. The J813 first-boot case: the sense DMA runs while the amps are in
     * SHUTDOWN (sense powered down) and its words are full-scale garbage.
     * Nothing is judged or modelled until the sense is on, nor for the
     * settle periods after; then exact zeros arm cleanly. */
    {
        uint32_t f;
        uint32_t w;
        uint32_t x = 0x12345678u;
        ntasi_fx_t t0;
        now = SEC(10);
        init_sp(&sp, -30, true, 0u);
        ntasi_j813sp_stream_begin(&sp, now);
        t0 = sp.spk[2].t_gov;
        for (f = 0u; f < PERIOD; f++) {
            for (w = 0u; w < 8u; w++) {
                x = x * 1103515245u + 12345u;
                g_sense[f * 8u + w] = (int16_t)(uint16_t)(x >> 16);
            }
        }
        for (k = 0u; k < 6u; k++)       /* SHUTDOWN: sense not on yet */
            ntasi_j813sp_on_sense(&sp, now += MS(21), g_sense, PERIOD, 48000u);
        ntasi_j813sp_sense_armed(&sp);
        for (k = 0u; k < NTASI_J813SP_SENSE_SETTLE_PERIODS; k++) /* in flight */
            ntasi_j813sp_on_sense(&sp, now += MS(21), g_sense, PERIOD, 48000u);
        assert(!sp.tripped && !sp.armed && sp.spk[2].t_gov == t0);
        assert(sp.periods_discarded == 6u + NTASI_J813SP_SENSE_SETTLE_PERIODS);
        assert(!ntasi_j813sp_render_permitted(&sp, now));
        fill_quiet();                    /* MUTE: exactly 0 LSB, as measured */
        for (k = 0u; k < NTASI_J813SP_ARM_MIN_PERIODS; k++)
            ntasi_j813sp_on_sense(&sp, now += MS(21), g_sense, PERIOD, 48000u);
        assert(sp.armed && !sp.tripped && ntasi_j813sp_render_permitted(&sp, now));

        /* A single glitch period after the settle is a strike, not a trip;
         * the strike clears on the next quiet period. */
        init_sp(&sp, -30, true, 0u);
        ntasi_j813sp_stream_begin(&sp, now);
        fill_quiet();
        go_live(&sp, &now);
        {
            int16_t av[4] = { 0, 0, 0, 100 }; /* 43 mV */
            int16_t ai[4] = { 0, 0, 0, 0 };
            fill_square(av, ai);
        }
        ntasi_j813sp_on_sense(&sp, now += MS(21), g_sense, PERIOD, 48000u);
        fill_quiet();
        ntasi_j813sp_on_sense(&sp, now += MS(21), g_sense, PERIOD, 48000u);
        assert(!sp.tripped && sp.spk[3].strikes_quiet == 0u);

        /* Without sense_armed the stream never arms, however long it runs. */
        init_sp(&sp, -30, true, 0u);
        ntasi_j813sp_stream_begin(&sp, now);
        for (k = 0u; k < 100u; k++)
            ntasi_j813sp_on_sense(&sp, now += MS(21), g_sense, PERIOD, 48000u);
        assert(!sp.armed && !ntasi_j813sp_render_permitted(&sp, now));
    }

    /* Wrong rate: trip. A trip survives a stream restart. */
    now = make_armed(&sp, true, -30);
    ntasi_j813sp_on_sense(&sp, now + MS(21), g_sense, PERIOD, 44100u);
    assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_RATE) != 0u);
    ntasi_j813sp_stream_end(&sp, now + MS(40));
    ntasi_j813sp_stream_begin(&sp, now + MS(60));
    ntasi_j813sp_sense_armed(&sp);
    fill_quiet();
    for (k = 0u; k < 20u; k++)
        ntasi_j813sp_on_sense(&sp, now + MS(80 + 21 * k), g_sense, PERIOD, 48000u);
    assert(sp.tripped && !ntasi_j813sp_render_permitted(&sp, now + MS(500)));
}

/* ---- 1. temperature rise under sustained power ------------------------------ */

static void test_temperature_rise(void)
{
    struct ntasi_j813sp sp;
    struct ref_net ref[2];
    uint64_t now;
    uint32_t p;
    uint32_t n;
    /* Tweeter lanes: 758 LSB = 0.3239 V square; 708 LSB = 0.0810 A (4 ohm).
     * P_vi = 26.2 mW; bound V^2/2.0 ohm = 52.4 mW governs. Woofer lanes:
     * 700 LSB V, 4 ohm; bound V^2/2.0 = 44.7 mW. */
    int16_t av[4] = { 700, 700, 758, 758 };
    int16_t ai[4] = { 653, 653, 708, 708 };
    double v_tw = 758.0 / 32768.0 * 14.0;
    double v_wf = 700.0 / 32768.0 * 14.0;
    double p_tw = v_tw * v_tw / 2.0;
    double p_wf = v_wf * v_wf / 2.0;
    double t;

    now = make_armed(&sp, false, -30);
    /* 1 h of idle after a hot start: within 1 C of ambient. */
    for (n = 0u; n < 4u; n++)
        assert(mdeg(sp.spk[n].t_gov) < T_AMB + 1.0);

    for (n = 0u; n < 2u; n++) {
        ref[n].coil = mdeg(sp.spk[2].net[n].t_coil);
        ref[n].mag = mdeg(sp.spk[2].net[n].t_mag);
    }

    fill_square(av, ai);
    /* 120 s of sustained power, checked every 10 s against the exact network. */
    for (p = 1u; p <= 5625u; p++) {
        uint32_t s;
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
        assert(!sp.tripped);
        for (s = 0u; s < 32u; s++)
            for (n = 0u; n < 2u; n++)
                ref_step(&ref[n], &k_bank[n], p_tw, 32.0 / 48000.0);
        if (p % 469u == 0u) {
            for (n = 0u; n < 2u; n++) {
                double m_coil = mdeg(sp.spk[2].net[n].t_coil);
                double m_mag = mdeg(sp.spk[2].net[n].t_mag);
                /* Never cooler than physics, and not wildly hotter. */
                assert(m_coil >= ref[n].coil - 0.001);
                assert(m_mag >= ref[n].mag - 0.001);
                assert(m_coil <= ref[n].coil + 0.05);
                assert(m_mag <= ref[n].mag + 0.05);
            }
        }
    }
    /* Power telemetry: the bound governs and V*I is measured right. */
    assert(fx_to_d(sp.spk[2].p_bound) > p_tw - 0.0001 && fx_to_d(sp.spk[2].p_bound) < p_tw + 0.0001);
    assert(fx_to_d(sp.spk[2].p_vi) > 0.0261 && fx_to_d(sp.spk[2].p_vi) < 0.0263);
    assert(fx_to_d(sp.spk[0].p_bound) > p_wf - 0.0001 && fx_to_d(sp.spk[0].p_bound) < p_wf + 0.0001);
    /* Impedance and resistance read back ~4 ohm. */
    assert(fx_to_d(sp.spk[2].z2) > 15.9 && fx_to_d(sp.spk[2].z2) < 16.1);
    assert(fx_to_d(sp.spk[2].r_eff) > 3.99 && fx_to_d(sp.spk[2].r_eff) < 4.01);

    /* Long-run: steady state = ambient + P * (Rvc + Rmag). 480 s more (> 7 tau). */
    for (p = 0u; p < 22500u; p++) {
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    }
    assert(!sp.tripped);
    t = T_AMB + p_tw * (120.0 + 180.0);    /* its own bank B */
    assert(mdeg(sp.spk[2].net[1].t_coil) > t - 0.05 && mdeg(sp.spk[2].net[1].t_coil) < t + 0.05);
    t = T_AMB + p_tw * (30.0 + 25.0);       /* bank A on the same lane */
    assert(mdeg(sp.spk[2].net[0].t_coil) > t - 0.05 && mdeg(sp.spk[2].net[0].t_coil) < t + 0.05);
    /* 8. A lane on bank A is governed by the hotter bank B too. */
    t = T_AMB + p_wf * (120.0 + 180.0);
    assert(mdeg(sp.spk[0].t_gov) > t - 0.05 && mdeg(sp.spk[0].t_gov) < t + 0.05);
    assert(sp.spk[0].t_gov == sp.spk[0].net[1].t_coil);
    /* Below the ramp start: no limiting. */
    assert(sp.group_atten_mdb[0] == 0 && sp.group_atten_mdb[1] == 0);

    /* When V*I exceeds the bound (R below r_floor), V*I governs. LT at 1.9
     * ohm: 758 LSB V, 1490 LSB I. */
    {
        int16_t bv[4] = { 0, 0, 758, 0 };
        int16_t bi[4] = { 0, 0, 1490, 0 };
        double pv = v_tw * (1490.0 / 32768.0 * 3.75);
        now = make_armed(&sp, false, -30);
        fill_square(bv, bi);
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
        assert(!sp.tripped);
        assert(fx_to_d(sp.spk[2].p_vi) > pv - 0.0002 && fx_to_d(sp.spk[2].p_vi) < pv + 0.0002);
        assert(sp.spk[2].p_vi > sp.spk[2].p_bound);
    }
}

/* ---- 9. idle cooling --------------------------------------------------------- */

static void test_idle_cooling(void)
{
    static const uint32_t gaps_s[] = { 1u, 5u, 30u, 120u, 900u };
    size_t g;

    for (g = 0u; g < sizeof(gaps_s) / sizeof(gaps_s[0]); g++) {
        struct ntasi_j813sp sp;
        struct ref_net ref[2];
        uint32_t n;
        uint32_t s;

        init_sp(&sp, -30, true, 0u);
        for (n = 0u; n < 2u; n++) {
            ref[n].coil = mdeg(sp.spk[3].net[n].t_coil);
            ref[n].mag = mdeg(sp.spk[3].net[n].t_mag);
        }
        ntasi_j813sp_stream_begin(&sp, SEC(gaps_s[g]));
        for (s = 0u; s < gaps_s[g] * 1000u; s++)
            for (n = 0u; n < 2u; n++)
                ref_step(&ref[n], &k_bank[n], 0.0, 0.001);
        for (n = 0u; n < 2u; n++) {
            /* Never cooler than physics. */
            assert(mdeg(sp.spk[3].net[n].t_coil) >= ref[n].coil - 0.001);
            assert(mdeg(sp.spk[3].net[n].t_mag) >= ref[n].mag - 0.001);
        }
    }
}

/* ---- 4. the ramp-down curve -------------------------------------------------- */

static void set_temp(struct ntasi_j813sp *sp, uint32_t lane, double t)
{
    ntasi_fx_t v = (ntasi_fx_t)(t * 4294967296.0);
    uint32_t n;

    for (n = 0u; n < sp->model.bank_count; n++) {
        sp->spk[lane].net[n].t_coil = v;
        sp->spk[lane].net[n].t_mag = v;
    }
    sp->spk[lane].t_hold = v;
}

static void test_ramp_curve(void)
{
    /* (temperature, expected attenuation mdB, expected DVC at -30 dB): a
     * 10 dB ramp over 98..108 C, 1 dB per degree, DVC rounded up. */
    static const struct { double t; int32_t att; unsigned dvc; } pts[] = {
        { 60.0,   0,    60u },
        { 97.9,   0,    60u },
        { 98.0,   0,    60u },
        { 99.0,   1000, 62u },
        { 100.5,  2500, 65u },
        { 103.0,  5000, 70u },
        { 105.5,  7500, 75u },
        { 107.0,  9000, 78u },
        { 107.9,  9900, 80u }, /* 9.9 dB -> 20 steps (rounded up) */
    };
    struct ntasi_j813sp sp;
    uint64_t now;
    size_t i;
    int32_t last = -1;

    for (i = 0u; i < sizeof(pts) / sizeof(pts[0]); i++) {
        int32_t att;
        now = make_armed(&sp, true, -30);
        set_temp(&sp, 2u, pts[i].t);
        set_temp(&sp, 3u, pts[i].t - 1.0);  /* linked: the hotter tweeter governs */
        fill_quiet();
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
        att = sp.group_atten_mdb[1];
        /* Within the 21 ms of cooling and the 1 mdB rounding. */
        assert(att >= pts[i].att - 40 && att <= pts[i].att + 1);
        assert(att >= last);   /* monotonic */
        last = att;
        assert(ntasi_j813sp_dvc(&sp, 2u, now) == ntasi_j813sp_dvc(&sp, 3u, now));
        assert(ntasi_j813sp_dvc(&sp, 2u, now) == pts[i].dvc);
        /* The woofer group is untouched. */
        assert(sp.group_atten_mdb[0] == 0 && ntasi_j813sp_dvc(&sp, 0u, now) == 60u);
        assert(!sp.group_muted[1] && !sp.tripped);
    }

    /* At the full-ramp temperature the group mutes (and only that group). */
    now = make_armed(&sp, true, -30);
    set_temp(&sp, 2u, T_MUTE + 0.2);
    fill_quiet();
    now += MS(21);
    ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    assert(sp.group_muted[1] && !sp.group_muted[0] && !sp.tripped);
    assert(ntasi_j813sp_dvc(&sp, 2u, now) == 0xC8u && ntasi_j813sp_dvc(&sp, 3u, now) == 0xC8u);
    assert(ntasi_j813sp_dvc(&sp, 0u, now) == 60u);
    assert((ntasi_j813sp_mute_reasons(&sp, now) & NTASI_J813SP_MUTE_THERMAL_TWEETER) != 0u);
    assert(ntasi_j813sp_render_permitted(&sp, now)); /* woofers still play */

    /* Hysteresis: still muted at 102, released once the hold <= the ramp start. */
    set_temp(&sp, 2u, 102.0);
    now += MS(21);
    ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    assert(sp.group_muted[1]);
    set_temp(&sp, 2u, 97.0);
    now += MS(21);
    ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    assert(!sp.group_muted[1]);

    /* Peak hold: a sharp drop decays the hold to t + 5 C, not to t. */
    now = make_armed(&sp, true, -30);
    set_temp(&sp, 2u, 106.0);
    now += MS(21);
    ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    {
        uint32_t n;
        ntasi_fx_t v = (ntasi_fx_t)(88.0 * 4294967296.0);
        for (n = 0u; n < 2u; n++) {
            sp.spk[2].net[n].t_coil = v;
            sp.spk[2].net[n].t_mag = v;
        }
    }
    now += MS(21);
    ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    assert(mdeg(sp.spk[2].t_hold) > 92.9 && mdeg(sp.spk[2].t_hold) < 93.01);

    /* Both groups muted: the render gate closes. */
    now = make_armed(&sp, true, -30);
    set_temp(&sp, 0u, T_MUTE + 0.5);
    set_temp(&sp, 2u, T_MUTE + 0.5);
    now += MS(21);
    ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    assert(!ntasi_j813sp_render_permitted(&sp, now));

    /* The trip temperature latches. */
    now = make_armed(&sp, true, -30);
    set_temp(&sp, 1u, T_TRIP + 0.1);
    now += MS(21);
    ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_OVER_TEMP) != 0u);
    assert(sp.trip_speaker == 1u);

    /* Sustained heavy power on a cool tweeter: the model limits, then mutes,
     * long before the trip, and never lets the model pass T_TRIP. 0.9 V square
     * at a -20 dB ceiling (allow 1.68 V). */
    {
        int16_t av[4] = { 0, 0, 2107, 0 };
        int16_t ai[4] = { 0, 0, 1966, 0 };
        uint32_t p;
        bool limited = false;
        bool muted = false;
        now = make_armed(&sp, true, -20);
        fill_square(av, ai);
        for (p = 0u; p < 3000u && !muted; p++) {
            now += MS(21);
            ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
            assert(!sp.tripped);
            if (sp.group_atten_mdb[1] > 0)
                limited = true;
            if (sp.group_muted[1]) {
                muted = true;
                assert(mdeg(sp.spk[2].t_hold) >= T_MUTE);
            }
        }
        assert(limited && muted);
    }
}

/* ---- 2. stale / absent sense ------------------------------------------------- */

static void test_stale_sense(void)
{
    struct ntasi_j813sp sp;
    uint64_t now;
    uint64_t t;

    now = make_armed(&sp, true, -30);
    ntasi_j813sp_set_output_active(&sp, true, now);
    assert(sp.output_active && !sp.tripped);

    /* The render gate closes on its own the moment sense is stale ... */
    assert(ntasi_j813sp_render_permitted(&sp, now + MS(NTASI_J813SP_STALE_MS)));
    assert(!ntasi_j813sp_render_permitted(&sp, now + MS(NTASI_J813SP_STALE_MS) + 1u));
    assert(ntasi_j813sp_dvc(&sp, 0u, now + MS(NTASI_J813SP_STALE_MS) + 1u) == 0xC8u);

    /* ... and the 2 ms watchdog trips (latched) within 100 ms of the last period. */
    for (t = now + MS(2); t <= now + MS(100); t += MS(2)) {
        ntasi_j813sp_tick(&sp, t, true);
        if (sp.tripped)
            break;
    }
    assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_LEASE) != 0u);
    assert(t - now <= MS(NTASI_J813SP_STALE_MS + 2u));
    assert(!ntasi_j813sp_render_permitted(&sp, t));
    assert((ntasi_j813sp_mute_reasons(&sp, t) & NTASI_J813SP_MUTE_TRIPPED) != 0u);
    /* Fresh data afterwards does not un-trip. */
    fill_quiet();
    ntasi_j813sp_on_sense(&sp, t + MS(1), g_sense, PERIOD, 48000u);
    assert(sp.tripped && !ntasi_j813sp_render_permitted(&sp, t + MS(1)));

    /* Absent sense: a stream whose sense never arrives never arms. */
    init_sp(&sp, -30, true, 0u);
    ntasi_j813sp_stream_begin(&sp, SEC(100));
    ntasi_j813sp_tick(&sp, SEC(101), true);
    assert(!sp.armed && !ntasi_j813sp_render_permitted(&sp, SEC(101)));
    assert(ntasi_j813sp_sense_age_ms(&sp, SEC(101)) == UINT32_MAX);

    /* Sense DMA stopped while output is on: trip even with a fresh period. */
    now = make_armed(&sp, true, -30);
    ntasi_j813sp_set_output_active(&sp, true, now);
    ntasi_j813sp_tick(&sp, now + MS(2), false);
    assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_SENSE_CHANNEL) != 0u);

    /* Stale while NOT playing: muted and reported, not a trip. */
    now = make_armed(&sp, true, -30);
    ntasi_j813sp_tick(&sp, now + MS(500), true);
    assert(!sp.tripped);
    assert((ntasi_j813sp_mute_reasons(&sp, now + MS(500)) & NTASI_J813SP_MUTE_SENSE_STALE) != 0u);
    assert(ntasi_j813sp_sense_age_ms(&sp, now + MS(500)) == 500u);
}

/* ---- 3. absurd R / Z / power ------------------------------------------------- */

static void run_two(struct ntasi_j813sp *sp, uint64_t *now, int16_t av[4], int16_t ai[4],
                    uint32_t lane, uint32_t expect_trip)
{
    *now = make_armed(sp, true, -30);
    fill_square(av, ai);
    *now += MS(21);
    ntasi_j813sp_on_sense(sp, *now, g_sense, PERIOD, 48000u);
    assert(!sp->tripped);  /* one bad period is a strike, not a trip */
    *now += MS(21);
    ntasi_j813sp_on_sense(sp, *now, g_sense, PERIOD, 48000u);
    assert(sp->tripped && (sp->trip_mask & expect_trip) != 0u);
    assert(sp->trip_speaker == lane);
    assert(!ntasi_j813sp_render_permitted(sp, *now));
}

static void test_absurd_r(void)
{
    struct ntasi_j813sp sp;
    uint64_t now;

    /* Open coil / dead current sense: 0.2 V, no current. */
    {
        int16_t av[4] = { 468, 0, 0, 0 };
        int16_t ai[4] = { 0, 0, 0, 0 };
        run_two(&sp, &now, av, ai, 0u, NTASI_J813SP_TRIP_IMPLAUSIBLE_Z);
    }
    /* Dead voltage sense: current but no voltage. */
    {
        int16_t av[4] = { 0, 0, 0, 0 };
        int16_t ai[4] = { 0, 437, 0, 0 };
        run_two(&sp, &now, av, ai, 1u, NTASI_J813SP_TRIP_IMPLAUSIBLE_Z);
    }
    /* Shorted coil: 0.5 ohm (0.1 V, 0.2 A). */
    {
        int16_t av[4] = { 0, 0, 234, 0 };
        int16_t ai[4] = { 0, 0, 1748, 0 };
        run_two(&sp, &now, av, ai, 2u, NTASI_J813SP_TRIP_IMPLAUSIBLE_Z);
    }
    /* 40 ohm on a tweeter: above any plausible |Z|. */
    {
        int16_t av[4] = { 0, 0, 0, 936 };
        int16_t ai[4] = { 0, 0, 0, 87 };
        run_two(&sp, &now, av, ai, 3u, NTASI_J813SP_TRIP_IMPLAUSIBLE_Z);
    }
    /* Plausible |Z| (4 ohm) but no real power: V and I in quadrature. The
     * resistive part is ~0 -> the sense is misaligned or not this coil. */
    {
        uint32_t f;
        uint32_t p;
        now = make_armed(&sp, true, -30);
        memset(g_sense, 0, sizeof(g_sense));
        for (f = 0u; f < PERIOD; f++) {
            /* 1 kHz: V square, I square shifted by a quarter period. */
            int sv = ((f / 24u) & 1u) ? -1 : 1;
            int si = (((f + 12u) / 24u) & 1u) ? -1 : 1;
            g_sense[f * 8u + 0u] = (int16_t)(sv * 468);
            g_sense[f * 8u + 1u] = (int16_t)(si * 437);
        }
        for (p = 0u; p < 2u; p++) {
            now += MS(21);
            ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
        }
        assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_IMPLAUSIBLE_R) != 0u);
        assert(sp.trip_speaker == 0u);
    }
    /* Negative mean power (V and I in anti-phase): the sense is lying. */
    {
        int16_t av[4] = { 0, 0, 936, 0 };   /* 0.4 V */
        int16_t ai[4] = { 0, 0, -874, 0 };  /* -0.1 A: -40 mW */
        run_two(&sp, &now, av, ai, 2u, NTASI_J813SP_TRIP_BAD_SENSE);
    }
    /* A sound 4 ohm load over many periods never trips; R reads back. */
    {
        int16_t av[4] = { 468, 468, 468, 468 };
        int16_t ai[4] = { 437, 437, 437, 437 };
        uint32_t p;
        now = make_armed(&sp, true, -30);
        fill_square(av, ai);
        for (p = 0u; p < 200u; p++) {
            now += MS(21);
            ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
        }
        assert(!sp.tripped);
        assert(ntasi_j813sp_fx_sqrt_micro(sp.spk[0].z2) > 3980000u &&
               ntasi_j813sp_fx_sqrt_micro(sp.spk[0].z2) < 4020000u);
        assert(fx_to_d(sp.spk[0].r_eff) > 3.98 && fx_to_d(sp.spk[0].r_eff) < 4.02);
        /* Telemetry: Vrms 0.2 V, Irms 50 mA. */
        assert(ntasi_j813sp_fx_sqrt_micro(sp.spk[0].e_v) > 199000u &&
               ntasi_j813sp_fx_sqrt_micro(sp.spk[0].e_v) < 201000u);
        assert(ntasi_j813sp_fx_sqrt_micro(sp.spk[0].e_i) > 49800u &&
               ntasi_j813sp_fx_sqrt_micro(sp.spk[0].e_i) < 50200u);
    }
    /* A small DC offset on an idle lane is not "driven". */
    {
        uint32_t f;
        uint32_t p;
        now = make_armed(&sp, true, -30);
        memset(g_sense, 0, sizeof(g_sense));
        for (f = 0u; f < PERIOD; f++)
            g_sense[f * 8u + 4u] = 60; /* 26 mV DC on LT V, no current */
        for (p = 0u; p < 10u; p++) {
            now += MS(21);
            ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
        }
        assert(!sp.tripped);
    }
}

/* ---- 7. blind sense ---------------------------------------------------------- */

static void fill_render(int32_t amp)
{
    uint32_t f;
    uint32_t k;

    for (f = 0u; f < 480u; f++) {
        int sign = ((f / 24u) & 1u) ? -1 : 1;
        for (k = 0u; k < 4u; k++)
            g_render[f * 4u + k] = sign * amp;
    }
}

static void test_blind_sense(void)
{
    struct ntasi_j813sp sp;
    uint64_t now;
    uint8_t dvc[4];
    uint32_t p;
    uint32_t k;
    /* Digital square at -6 dBFS (S24 0x400000): at the -30 dB ceiling the coil
     * sees 11.89 * 0.5 * 0.0316 = 0.188 V. */
    int16_t av[4] = { 440, 440, 440, 440 };
    int16_t ai[4] = { 410, 410, 410, 410 };

    /* Consistent render and sense: no trip over many windows. */
    now = make_armed(&sp, true, -30);
    ntasi_j813sp_set_output_active(&sp, true, now);
    for (k = 0u; k < 4u; k++)
        dvc[k] = ntasi_j813sp_dvc(&sp, k, now);
    fill_render(0x00400000);   /* S24_LE word, -6 dBFS */
    fill_square(av, ai);
    for (p = 0u; p < 100u; p++) {
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
        ntasi_j813sp_tick(&sp, now, true);
    }
    assert(!sp.tripped);
    assert(ntasi_j813sp_fx_sqrt_micro(sp.spk[0].last_win_exp) > 180000u &&
           ntasi_j813sp_fx_sqrt_micro(sp.spk[0].last_win_exp) < 196000u);

    /* Blind: the render plays, the sense is all zeros -> trip in 2 windows. */
    now = make_armed(&sp, true, -30);
    ntasi_j813sp_set_output_active(&sp, true, now);
    fill_quiet();
    for (p = 0u; p < 2u * NTASI_J813SP_WINDOW_PERIODS && !sp.tripped; p++) {
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    }
    assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_SENSE_MISMATCH) != 0u);
    assert(p == 2u * NTASI_J813SP_WINDOW_PERIODS);

    /* Sense louder than any DVC in force allows (> +12 dB): the DVC did not
     * take. Rendered at DVC 60 (0.188 V expected), the coil shows 1.0 V:
     * +14.5 dB, still under the -20 dB ceiling's 1.68 V. */
    now = make_armed(&sp, true, -20);
    ntasi_j813sp_set_output_active(&sp, true, now);
    for (k = 0u; k < 4u; k++)
        dvc[k] = 60u;
    {
        int16_t bv[4] = { 2341, 2341, 2341, 2341 }; /* 1.0 V */
        int16_t bi[4] = { 2185, 2185, 2185, 2185 }; /* 0.25 A */
        fill_square(bv, bi);
    }
    for (p = 0u; p < 2u * NTASI_J813SP_WINDOW_PERIODS && !sp.tripped; p++) {
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    }
    assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_SENSE_MISMATCH) != 0u);
}

/* ---- 12. the J813 0.1.342.861 trip, reproduced ------------------------------- */

/*
 * Status snapshot: -40 dB ceiling (DVC 0x50), output active, a quiet render,
 * lane 0 sense Vrms 57.8 mV, Irms 13.1 mA (|Z| 4.4 ohm: a real coil), trip
 * SENSE_MISMATCH at period 40 (5 discarded + 8 arming + ~3 to ACTIVE + two
 * 12-period windows). The driver then wrote MSB-aligned words to S24_LE
 * serializers, so the coil got the samples' low bits as noise. The check was
 * right and must stay: sense louder than the wire says by > 12 dB, twice.
 */
static void test_j813_mismatch_snapshot(void)
{
    struct ntasi_j813sp sp;
    uint64_t now;
    uint8_t dvc[4];
    uint32_t p;
    uint32_t k;
    int16_t av[4] = { 135, 135, 135, 135 };  /* 57.7 mV */
    int16_t ai[4] = { 115, 115, 115, 115 };  /* 13.2 mA */

    now = make_armed(&sp, true, -40);
    ntasi_j813sp_set_output_active(&sp, true, now);
    for (k = 0u; k < 4u; k++) {
        dvc[k] = ntasi_j813sp_dvc(&sp, k, now);
        assert(dvc[k] == 0x50u);
    }

    /* (a) What the wire really carried with the old MSB-aligned words: a
     * quiet 16-bit program (+-0x0123) became 0x01230000, whose low 24 bits
     * are 0x230000 -- near full scale. Modelled from the wire, the expected
     * level matches the sense and nothing trips. */
    fill_render((int32_t)0x01230000);
    fill_square(av, ai);
    for (p = 0u; p < 3u * NTASI_J813SP_WINDOW_PERIODS; p++) {
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    }
    assert(!sp.tripped);

    /* (b) The fixed wire carries that program as 0x000123 (-77 dBFS): the
     * coil must then be quiet. A coil carrying 58 mV is louder than anything
     * rendered and trips, in two windows, with the snapshot naming it. */
    now = make_armed(&sp, true, -40);
    ntasi_j813sp_set_output_active(&sp, true, now);
    fill_render(0x00000123);
    fill_square(av, ai);
    for (p = 0u; p < 2u * NTASI_J813SP_WINDOW_PERIODS && !sp.tripped; p++) {
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
        if (p + 1u < 2u * NTASI_J813SP_WINDOW_PERIODS)
            assert(!sp.tripped);
    }
    assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_SENSE_MISMATCH) != 0u);
    assert(sp.trip_speaker == 0u);
    assert(ntasi_j813sp_fx_sqrt_micro(sp.trip_e_v) > 57000u &&
           ntasi_j813sp_fx_sqrt_micro(sp.trip_e_v) < 58500u);
    assert(ntasi_j813sp_fx_sqrt_micro(sp.trip_e_i) > 12900u &&
           ntasi_j813sp_fx_sqrt_micro(sp.trip_e_i) < 13400u);
    /* Window: expected ~0.3 uV (the -77 dBFS program at -40 dB, as the
     * table resolves it), measured ~57.7 mV. */
    assert(ntasi_j813sp_fx_sqrt_micro(sp.trip_win_exp) < 100u);
    assert(ntasi_j813sp_fx_sqrt_micro(sp.trip_win_meas) > 57000u);

    /* (c) A real -6 dBFS program at -40 dB (0.042 V on the coil) with the
     * matching sense plays on. */
    now = make_armed(&sp, true, -40);
    ntasi_j813sp_set_output_active(&sp, true, now);
    fill_render(0x00400000);
    {
        int16_t bv[4] = { 98, 98, 98, 98 };   /* 41.9 mV */
        int16_t bi[4] = { 91, 91, 91, 91 };
        fill_square(bv, bi);
    }
    for (p = 0u; p < 5u * NTASI_J813SP_WINDOW_PERIODS; p++) {
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        ntasi_j813sp_on_render(&sp, g_render, 480u, dvc, dvc);
        now += MS(21);
        ntasi_j813sp_on_sense(&sp, now, g_sense, PERIOD, 48000u);
    }
    assert(!sp.tripped);
}

/* ---- 10. amp faults ---------------------------------------------------------- */

static void test_amp_faults(void)
{
    struct ntasi_j813sp sp;
    uint64_t now;

    now = make_armed(&sp, true, -30);
    ntasi_j813sp_on_amp_fault(&sp, 1u, 0x08u); /* limiter active: informational */
    ntasi_j813sp_on_die_temp(&sp, 1u, 0u);     /* no sample */
    ntasi_j813sp_on_die_temp(&sp, 1u, 93u + 99u);
    assert(!sp.tripped && ntasi_j813sp_render_permitted(&sp, now));
    ntasi_j813sp_on_amp_fault(&sp, 3u, 0x02u); /* over-current */
    assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_AMP_FAULT) != 0u);
    assert(sp.trip_speaker == 3u);

    now = make_armed(&sp, true, -30);
    ntasi_j813sp_on_die_temp(&sp, 0u, 93u + 100u);
    assert(sp.tripped && (sp.trip_mask & NTASI_J813SP_TRIP_DIE_TEMP) != 0u);
    assert(ntasi_j813sp_trip_name(sp.trip_mask) != NULL);
    assert(ntasi_j813sp_trip_name(0u) == NULL);

    now = make_armed(&sp, true, -30);
    ntasi_j813sp_trip(&sp, NTASI_J813SP_TRIP_I2C, 2u);
    assert(sp.tripped && ntasi_j813sp_dvc(&sp, 0u, now) == 0xC8u);
}

int main(void)
{
    build_model(g_model);
    test_model_record();
    test_ceiling();
    test_gate();
    test_temperature_rise();
    test_idle_cooling();
    test_ramp_curve();
    test_stale_sense();
    test_absurd_r();
    test_blind_sense();
    test_amp_faults();
    test_j813_mismatch_snapshot();
    printf("apple-aop-t8142-spkprot: all tests passed\n");
    return 0;
}
