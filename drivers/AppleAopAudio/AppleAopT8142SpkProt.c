/* SPDX-License-Identifier: MIT */
/*
 * J813 speaker protection. See AppleAopT8142SpkProt.h for where the model
 * comes from (the Mac's own data, loaded at runtime) and the policy on top.
 *
 * Integer arithmetic only (Q31.32 through AppleSpeakerSafetyCore's helpers):
 * this runs in a DPC at DISPATCH_LEVEL and must be bit-exact on the host.
 */

#include "AppleAopT8142SpkProt.h"

/* ======================================================================== */
/*  Constants                                                               */
/* ======================================================================== */

/*
 * Lane plausibility, generic for 4-ohm-class micro-speakers. r_floor: under
 * any such driver's Rdc, so V^2/r_floor bounds the true power. |Z| of a
 * passive driver is never below Rdc and, with voice-coil inductance and the
 * motional peak, stays well under 12 ohm to 20 kHz on a hot coil. r_eff (the
 * resistive part) is >= Rdc for a passive load.
 */
const struct ntasi_j813sp_speaker_cfg ntasi_j813sp_speakers[NTASI_J813SP_SPEAKERS] = {
    { "Left Woofer",   NTASI_J813SP_WOOFER,  0u, 1u, 2000, 1600, 12000, 1000 },
    { "Right Woofer",  NTASI_J813SP_WOOFER,  2u, 3u, 2000, 1600, 12000, 1000 },
    { "Left Tweeter",  NTASI_J813SP_TWEETER, 4u, 5u, 2000, 1600, 12000, 1000 },
    { "Right Tweeter", NTASI_J813SP_TWEETER, 6u, 7u, 2000, 1600, 12000, 1000 },
};

/* round(10^(-k/20) * 2^32): the energy factor of k half-dB DVC steps. */
const uint64_t ntasi_j813sp_half_db_energy[NTASI_J813SP_DB_TABLE_STEPS] = {
    0x00100000000ULL, 0x000E4290580ULL, 0x000CB59185EULL, 0x000B53BEF57ULL,
    0x000A1866BA8ULL, 0x0008FF599E1ULL, 0x000804DCE7AULL, 0x0007259DB1CULL,
    0x00065EA59FEULL, 0x0005AD50CDFULL, 0x00050F44D89ULL, 0x00048268DECULL,
    0x000404DE61FULL, 0x000394FAED0ULL, 0x000331426AFULL, 0x0002D8621C7ULL,
    0x0002892C18BULL, 0x000242934C0ULL, 0x000203A7E5BULL, 0x0001CB94299ULL,
    0x0001999999AULL, 0x00016D0E6F3ULL, 0x0001455B5A3ULL, 0x000121F97EFULL,
    0x00010270AC4ULL, 0x0000E655C30ULL, 0x0000CD494A6ULL, 0x0000B6F62B6ULL,
    0x0000A310900ULL, 0x00009154E16ULL, 0x00008186E27ULL, 0x00007370E31ULL,
    0x000066E309DULL, 0x00005BB2B15ULL, 0x000051B9D78ULL, 0x000048D69C7ULL,
    0x000040EACF4ULL, 0x000039DB87AULL, 0x00003390CA3ULL, 0x00002DF5376ULL,
    0x000028F5C29ULL, 0x00002481718ULL, 0x0000208922AULL, 0x00001CFF598ULL,
    0x000019D8114ULL, 0x00001708938ULL, 0x00001487544ULL, 0x0000124BD12ULL,
    0x0000104E74DULL, 0x00000E887CFULL, 0x00000CF3E37ULL, 0x00000B8B49FULL,
    0x00000A49E76ULL, 0x0000092B782ULL, 0x0000082C2F2ULL, 0x00000748A94ULL,
    0x0000067DE18ULL, 0x000005C9273ULL, 0x00000528143ULL, 0x00000498859ULL,
    0x00000418937ULL, 0x000003A68B6ULL, 0x00000340E9EULL, 0x000002E655CULL,
    0x000002959B5ULL, 0x0000024DA86ULL, 0x0000020D887ULL, 0x000001D461BULL,
    0x000001A1721ULL, 0x000001740C8ULL, 0x0000014B96CULL, 0x00000127876ULL,
    0x0000010763FULL, 0x000000EABF3ULL, 0x000000D137FULL, 0x000000BA775ULL,
    0x000000A6302ULL, 0x000000941D8ULL, 0x00000084020ULL, 0x00000075A6FULL,
    0x00000068DB9ULL, 0x0000005D745ULL, 0x000000534A9ULL, 0x0000004A3BCULL,
    0x00000042292ULL, 0x0000003AF74ULL, 0x000000348DAULL, 0x0000002ED69ULL,
    0x00000029BEAULL, 0x00000025347ULL, 0x0000002128BULL, 0x0000001D8D9ULL,
    0x0000001A56DULL, 0x00000017798ULL, 0x00000014EC0ULL, 0x00000012A59ULL,
    0x000000109E7ULL, 0x0000000ECFCULL, 0x0000000D336ULL, 0x0000000BC3EULL,
    0x0000000A7C6ULL, 0x00000009587ULL, 0x00000008544ULL, 0x000000076C6ULL,
    0x000000069DBULL, 0x00000005E58ULL, 0x00000005416ULL, 0x00000004AF1ULL,
    0x000000042CBULL, 0x00000003B87ULL, 0x0000000350EULL, 0x00000002F49ULL,
    0x00000002A24ULL, 0x0000000258FULL, 0x0000000217AULL, 0x00000001DD6ULL,
    0x00000001A97ULL, 0x000000017B3ULL, 0x0000000151FULL, 0x000000012D3ULL,
    0x000000010C7ULL, 0x00000000EF4ULL, 0x00000000D54ULL, 0x00000000BE1ULL,
    0x00000000A96ULL, 0x0000000096FULL, 0x00000000869ULL, 0x0000000077EULL,
    0x000000006AEULL, 0x000000005F4ULL, 0x0000000054EULL, 0x000000004BAULL,
    0x00000000437ULL, 0x000000003C2ULL, 0x00000000359ULL, 0x000000002FCULL,
    0x000000002A9ULL, 0x0000000025FULL, 0x0000000021DULL, 0x000000001E2ULL,
    0x000000001ADULL, 0x0000000017FULL, 0x00000000155ULL, 0x00000000130ULL,
    0x0000000010FULL, 0x000000000F2ULL, 0x000000000D7ULL, 0x000000000C0ULL,
    0x000000000ABULL, 0x00000000098ULL, 0x00000000088ULL, 0x00000000079ULL,
    0x0000000006CULL, 0x00000000060ULL, 0x00000000056ULL, 0x0000000004CULL,
    0x00000000044ULL, 0x0000000003DULL, 0x00000000036ULL, 0x00000000030ULL,
    0x0000000002BULL, 0x00000000026ULL, 0x00000000022ULL, 0x0000000001EULL,
    0x0000000001BULL, 0x00000000018ULL, 0x00000000016ULL, 0x00000000013ULL,
    0x00000000011ULL, 0x0000000000FULL, 0x0000000000EULL, 0x0000000000CULL,
    0x0000000000BULL, 0x0000000000AULL, 0x00000000009ULL, 0x00000000008ULL,
    0x00000000007ULL, 0x00000000006ULL, 0x00000000005ULL, 0x00000000005ULL,
    0x00000000004ULL, 0x00000000004ULL, 0x00000000003ULL, 0x00000000003ULL,
    0x00000000003ULL, 0x00000000002ULL, 0x00000000002ULL, 0x00000000002ULL,
    0x00000000002ULL, 0x00000000002ULL, 0x00000000001ULL, 0x00000000001ULL,
    0x00000000001ULL, 0x00000000001ULL, 0x00000000001ULL, 0x00000000001ULL,
    0x00000000001ULL, 0x00000000001ULL, 0x00000000001ULL, 0x00000000000ULL,
    0x00000000000ULL, 0x00000000000ULL,
};

#define J813SP_DVC_MUTE   0xC8u /* NTASI_TAS2764_DVC_LOCKED */
/* The loudest DVC the ceiling can ever allow (0.5 dB steps). */
#define J813SP_DVC_FLOOR  ((uint32_t)(-NTASI_J813SP_CEILING_MAX_DB * 2))
#define J813SP_LTCH0_FAULT_MASK 0xF7u /* bit 3 is "limiter active" */
#define J813SP_DIE_TRIP_C 100

#define J813SP_100NS_PER_MS 10000u

/* ======================================================================== */
/*  Integer helpers                                                         */
/* ======================================================================== */

/* floor(a * b / d), UINT64_MAX when the quotient does not fit or d == 0. */
static uint64_t j813sp_muldiv(uint64_t a, uint64_t b, uint64_t d)
{
    uint64_t a_lo = a & 0xFFFFFFFFu, a_hi = a >> 32;
    uint64_t b_lo = b & 0xFFFFFFFFu, b_hi = b >> 32;
    uint64_t ll = a_lo * b_lo, lh = a_lo * b_hi, hl = a_hi * b_lo, hh = a_hi * b_hi;
    uint64_t mid = (ll >> 32) + (lh & 0xFFFFFFFFu) + (hl & 0xFFFFFFFFu);
    uint64_t hi = hh + (lh >> 32) + (hl >> 32) + (mid >> 32);
    uint64_t lo = (ll & 0xFFFFFFFFu) | (mid << 32);
    uint64_t q = 0u;
    unsigned int i;

    if (d == 0u || hi >= d)
        return UINT64_MAX;
    for (i = 0u; i < 64u; i++) {
        uint64_t carry = hi >> 63;
        hi = (hi << 1) | (lo >> 63);
        lo <<= 1;
        q <<= 1;
        if (carry != 0u || hi >= d) {
            hi -= d;
            q |= 1u;
        }
    }
    return q;
}

static ntasi_fx_t j813sp_u_to_fx(uint64_t v)
{
    return (v > (uint64_t)INT64_MAX) ? NTASI_FX_MAX : (ntasi_fx_t)v;
}

static ntasi_fx_t j813sp_s_muldiv(int64_t a, uint64_t b, uint64_t d)
{
    uint64_t ua = (a < 0) ? (uint64_t)(-(a + 1)) + 1u : (uint64_t)a;
    ntasi_fx_t m = j813sp_u_to_fx(j813sp_muldiv(ua, b, d));
    return (a < 0) ? -m : m;
}

static uint64_t j813sp_isqrt(uint64_t v)
{
    uint64_t r = 0u;
    uint64_t bit = 1ULL << 62;

    while (bit > v)
        bit >>= 2;
    while (bit != 0u) {
        if (v >= r + bit) {
            v -= r + bit;
            r = (r >> 1) + bit;
        } else {
            r >>= 1;
        }
        bit >>= 2;
    }
    return r;
}

static ntasi_fx_t j813sp_max(ntasi_fx_t a, ntasi_fx_t b) { return (a > b) ? a : b; }
static ntasi_fx_t j813sp_min(ntasi_fx_t a, ntasi_fx_t b) { return (a < b) ? a : b; }

/* V^2 of a millivolt / milliamp threshold, fx. */
static ntasi_fx_t j813sp_sq_milli(int32_t milli)
{
    ntasi_fx_t v = ntasi_fx_from_milli(milli);
    return ntasi_fx_mul(v, v);
}

static ntasi_fx_t j813sp_energy_factor(uint32_t half_db_steps)
{
    if (half_db_steps >= NTASI_J813SP_DB_TABLE_STEPS)
        return 0;
    return (ntasi_fx_t)ntasi_j813sp_half_db_energy[half_db_steps];
}

int32_t ntasi_j813sp_fx_to_milli_sat(ntasi_fx_t v)
{
    int64_t m = ntasi_fx_to_milli(v);
    if (m > INT32_MAX)
        return INT32_MAX;
    if (m < -INT32_MAX)
        return -INT32_MAX;
    return (int32_t)m;
}

int32_t ntasi_j813sp_fx_to_micro_sat(ntasi_fx_t v)
{
    ntasi_fx_t m = j813sp_s_muldiv(v, 1000000u, NTASI_FX_ONE);
    if (m > INT32_MAX)
        return INT32_MAX;
    if (m < -INT32_MAX)
        return -INT32_MAX;
    return (int32_t)m;
}

uint32_t ntasi_j813sp_fx_sqrt_micro(ntasi_fx_t v2)
{
    uint64_t q16;
    uint64_t micro;

    if (v2 <= 0)
        return 0u;
    q16 = j813sp_isqrt((uint64_t)v2);              /* sqrt(v) * 2^16 */
    micro = j813sp_muldiv(q16, 1000000u, 1u << 16);
    return (micro > UINT32_MAX) ? UINT32_MAX : (uint32_t)micro;
}

/* ======================================================================== */
/*  Thermal network                                                         */
/* ======================================================================== */

/*
 * One substep of @frames at 48 kHz. Heating uses forward Euler,
 * a = dt / tau >= 1 - exp(-dt/tau); cooling uses backward Euler,
 * a = dt / (tau + dt) <= 1 - exp(-dt/tau). Both err hot.
 */
static ntasi_fx_t j813sp_alpha(uint32_t frames, int32_t tau_ms, bool heating)
{
    uint64_t den = (uint64_t)NTASI_J813SP_SAMPLE_RATE / 1000u * (uint64_t)tau_ms;

    if (!heating)
        den += frames;
    if (den == 0u)
        return NTASI_FX_ONE;
    return j813sp_u_to_fx(j813sp_muldiv(frames, NTASI_FX_ONE, den));
}

static ntasi_fx_t j813sp_approach(ntasi_fx_t cur, ntasi_fx_t target, ntasi_fx_t a_up,
                                  ntasi_fx_t a_dn)
{
    ntasi_fx_t d = target - cur;
    ntasi_fx_t a = (d > 0) ? a_up : a_dn;

    if (a > NTASI_FX_ONE)
        a = NTASI_FX_ONE;
    return cur + ntasi_fx_mul(d, a);
}

static void j813sp_alphas_for(const struct ntasi_j813sp_thermal_cfg *c, uint32_t frames,
                              struct ntasi_j813sp_alphas *a)
{
    a->vc_up = j813sp_alpha(frames, c->tau_vc_ms, true);
    a->vc_dn = j813sp_alpha(frames, c->tau_vc_ms, false);
    a->mg_up = j813sp_alpha(frames, c->tau_mag_ms, true);
    a->mg_dn = j813sp_alpha(frames, c->tau_mag_ms, false);
}

static void j813sp_net_step(const struct ntasi_j813sp *sp, struct ntasi_j813sp_net *n,
                            uint32_t bank, const struct ntasi_j813sp_alphas *a, ntasi_fx_t p)
{
    ntasi_fx_t coil_t = n->t_mag + ntasi_fx_mul(p, sp->k_rth_vc[bank]);
    ntasi_fx_t mag_t = sp->k_amb + ntasi_fx_mul(p, sp->k_rth_mag[bank]);

    n->t_coil = j813sp_approach(n->t_coil, coil_t, a->vc_up, a->vc_dn);
    n->t_mag = j813sp_approach(n->t_mag, mag_t, a->mg_up, a->mg_dn);
}

/*
 * Cool over an idle gap (no power). Backward-Euler steps of at most 1 s, the
 * coil approaching the magnet temperature of the START of each step, the
 * magnet approaching ambient. Each step cools less than the exact two-pole
 * solution, and the update is monotone, so the result never undershoots it.
 * After 600 steps (10 min) the remainder is one more step.
 */
#define J813SP_IDLE_STEP_MS   1000u
#define J813SP_IDLE_MAX_STEPS 600u

static void j813sp_net_idle_step(struct ntasi_j813sp_net *n,
                                 const struct ntasi_j813sp_thermal_cfg *c, ntasi_fx_t amb,
                                 uint64_t dt_ms)
{
    ntasi_fx_t mag_before = n->t_mag;
    ntasi_fx_t a_c = j813sp_u_to_fx(j813sp_muldiv(dt_ms, NTASI_FX_ONE,
                                                  dt_ms + (uint64_t)c->tau_vc_ms));
    ntasi_fx_t a_m = j813sp_u_to_fx(j813sp_muldiv(dt_ms, NTASI_FX_ONE,
                                                  dt_ms + (uint64_t)c->tau_mag_ms));

    if (n->t_mag > amb)
        n->t_mag = n->t_mag + ntasi_fx_mul(amb - n->t_mag, a_m);
    if (n->t_coil > mag_before)
        n->t_coil = n->t_coil + ntasi_fx_mul(mag_before - n->t_coil, a_c);
}

static void j813sp_net_idle(struct ntasi_j813sp_net *n, const struct ntasi_j813sp_thermal_cfg *c,
                            ntasi_fx_t amb, uint64_t elapsed_ms)
{
    uint32_t steps = 0u;

    if (elapsed_ms > 0x7FFFFFFFu)
        elapsed_ms = 0x7FFFFFFFu;
    while (elapsed_ms > 0u && steps < J813SP_IDLE_MAX_STEPS) {
        uint64_t dt = (elapsed_ms > J813SP_IDLE_STEP_MS) ? J813SP_IDLE_STEP_MS : elapsed_ms;
        j813sp_net_idle_step(n, c, amb, dt);
        elapsed_ms -= dt;
        steps++;
    }
    if (elapsed_ms > 0u)
        j813sp_net_idle_step(n, c, amb, elapsed_ms);
}

static ntasi_fx_t j813sp_gov(const struct ntasi_j813sp *sp, const struct ntasi_j813sp_speaker *s)
{
    ntasi_fx_t t = 0;
    uint32_t n;

    for (n = 0u; n < sp->model.bank_count; n++) {
        t = j813sp_max(t, s->net[n].t_coil);
        t = j813sp_max(t, s->net[n].t_mag);
    }
    return t;
}

/* ======================================================================== */
/*  Gain law                                                                */
/* ======================================================================== */

static uint32_t j813sp_group_of(uint32_t speaker)
{
    return (ntasi_j813sp_speakers[speaker].role == NTASI_J813SP_TWEETER) ? 1u : 0u;
}

static void j813sp_update_groups(struct ntasi_j813sp *sp)
{
    ntasi_fx_t soft = ntasi_fx_from_milli(sp->t_ramp_mdeg);
    ntasi_fx_t hard = ntasi_fx_from_milli(sp->t_mute_mdeg);
    uint32_t g;
    uint32_t i;

    if (!sp->model_valid)
        return; /* no model: both groups stay muted */
    for (g = 0u; g < NTASI_J813SP_GROUPS; g++) {
        ntasi_fx_t t = NTASI_FX_MIN;
        for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++) {
            if (j813sp_group_of(i) == g)
                t = j813sp_max(t, sp->spk[i].t_hold);
        }
        /* Linked within a group (left and right move together). Mute at the
         * full-ramp temperature, release at the ramp start. */
        if (sp->group_muted[g]) {
            if (t <= soft)
                sp->group_muted[g] = false;
        } else if (t >= hard) {
            sp->group_muted[g] = true;
        }
        if (sp->group_muted[g] || t >= hard) {
            sp->group_atten_mdb[g] = sp->ramp_atten_mdb;
        } else if (t <= soft) {
            sp->group_atten_mdb[g] = 0;
        } else {
            /* RAMP * (t - soft) / (hard - soft), rounded up. */
            int64_t num = (int64_t)ntasi_fx_to_milli(t - soft) * sp->ramp_atten_mdb;
            int64_t den = (int64_t)sp->t_mute_mdeg - sp->t_ramp_mdeg;
            int64_t a = (num + den - 1) / den;
            if (a > sp->ramp_atten_mdb)
                a = sp->ramp_atten_mdb;
            if (a < 0)
                a = 0;
            sp->group_atten_mdb[g] = (int32_t)a;
        }
    }
}

static uint8_t j813sp_dvc_for(const struct ntasi_j813sp *sp, uint32_t speaker)
{
    uint32_t g = j813sp_group_of(speaker);
    uint32_t steps;

    if (sp->group_muted[g])
        return (uint8_t)J813SP_DVC_MUTE;
    /* 0.5 dB per step, attenuation rounded up: never louder than asked. */
    steps = sp->ceiling_steps + (uint32_t)((sp->group_atten_mdb[g] + 499) / 500);
    if (steps < J813SP_DVC_FLOOR)
        steps = J813SP_DVC_FLOOR;
    if (steps > J813SP_DVC_MUTE)
        steps = J813SP_DVC_MUTE;
    return (uint8_t)steps;
}

static void j813sp_refresh_dvc(struct ntasi_j813sp *sp)
{
    uint32_t i;

    for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++)
        sp->spk[i].dvc = (sp->tripped || !sp->armed) ? (uint8_t)J813SP_DVC_MUTE
                                                     : j813sp_dvc_for(sp, i);
}

/* ======================================================================== */
/*  Lifecycle                                                               */
/* ======================================================================== */

int32_t ntasi_j813sp_clamp_ceiling_db(int32_t requested_db, bool present, bool *invalid)
{
    if (invalid != NULL)
        *invalid = false;
    if (!present)
        return NTASI_J813SP_CEILING_DEFAULT_DB;
    if (requested_db > 0) {
        /* A positive "max gain" is a sign error (30 meant -30) or nonsense:
         * never read it as permission to go louder. */
        if (invalid != NULL)
            *invalid = true;
        return NTASI_J813SP_CEILING_DEFAULT_DB;
    }
    if (requested_db > NTASI_J813SP_CEILING_MAX_DB)
        return NTASI_J813SP_CEILING_MAX_DB;
    if (requested_db < NTASI_J813SP_CEILING_MIN_DB)
        return NTASI_J813SP_CEILING_MIN_DB;
    return requested_db;
}

static void j813sp_reset_windows(struct ntasi_j813sp *sp)
{
    uint32_t i;

    sp->win_periods = 0u;
    for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++) {
        struct ntasi_j813sp_speaker *s = &sp->spk[i];
        s->win_meas = 0;
        s->win_meas_n = 0u;
        s->win_exp_lo = 0;
        s->win_exp_hi = 0;
        s->win_exp_frames = 0u;
        s->strikes_blind = 0u;
        s->strikes_over = 0u;
    }
}

/* ======================================================================== */
/*  The runtime model record                                                */
/* ======================================================================== */

uint32_t ntasi_j813sp_crc32(const uint8_t *buf, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    size_t i;
    unsigned int b;

    if (buf == NULL)
        return 0u;
    for (i = 0u; i < len; i++) {
        crc ^= buf[i];
        for (b = 0u; b < 8u; b++)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return ~crc;
}

static uint32_t j813sp_le32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
           ((uint32_t)p[3] << 24);
}

static int32_t j813sp_le32s(const uint8_t *p)
{
    return (int32_t)j813sp_le32(p);
}

static bool j813sp_in(int32_t v, int32_t lo, int32_t hi)
{
    return v >= lo && v <= hi;
}

uint32_t ntasi_j813sp_model_parse(const uint8_t *buf, size_t len,
                                  struct ntasi_j813sp_model *out, uint32_t *detail)
{
    struct ntasi_j813sp_model m;
    uint32_t used = 0u;
    uint32_t i;
    uint32_t k;
    uint32_t dummy;

    if (detail == NULL)
        detail = &dummy;
    *detail = 0u;
    if (out != NULL) {
        for (i = 0u; i < sizeof(*out); i++)
            ((uint8_t *)out)[i] = 0u;
    }
    for (i = 0u; i < sizeof(m); i++)
        ((uint8_t *)&m)[i] = 0u;

    if (buf == NULL)
        return NTASI_J813SP_MODEL_ABSENT;
    if (len != NTASI_J813SP_REC_BYTES)
        return NTASI_J813SP_MODEL_BAD_SIZE;
    if (j813sp_le32(buf) != NTASI_J813SP_REC_MAGIC)
        return NTASI_J813SP_MODEL_BAD_MAGIC;
    if (ntasi_j813sp_crc32(buf, NTASI_J813SP_REC_BYTES - 4u) !=
        j813sp_le32(buf + NTASI_J813SP_REC_BYTES - 4u)) {
        *detail = NTASI_J813SP_REC_BYTES - 4u;
        return NTASI_J813SP_MODEL_BAD_CRC;
    }
    if ((j813sp_le32(buf + 4) & 0xFFFFu) != NTASI_J813SP_REC_FORMAT ||
        (j813sp_le32(buf + 4) >> 16) != NTASI_J813SP_REC_BYTES) {
        *detail = 4u;
        return NTASI_J813SP_MODEL_BAD_FORMAT;
    }
    if (buf[8] != 'j' || buf[9] != '8' || buf[10] != '1' || buf[11] != '3' ||
        j813sp_le32(buf + 12) != NTASI_J813SP_SPEAKERS) {
        *detail = 8u;
        return NTASI_J813SP_MODEL_BAD_BOARD;
    }
    m.bank_count = j813sp_le32(buf + 16);
    if (m.bank_count == 0u || m.bank_count > NTASI_J813SP_BANKS_MAX) {
        *detail = 16u;
        return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
    }
    if (j813sp_le32(buf + 20) != 0u) {
        *detail = 20u;
        return NTASI_J813SP_MODEL_BAD_FORMAT;
    }

    for (k = 0u; k < NTASI_J813SP_BANKS_MAX; k++) {
        const uint8_t *b = buf + 24u + 20u * k;
        struct ntasi_j813sp_thermal_cfg *c = &m.bank[k];

        c->rth_vc_mdeg_per_w = j813sp_le32s(b + 0);
        c->tau_vc_ms = j813sp_le32s(b + 4);
        c->rth_mag_mdeg_per_w = j813sp_le32s(b + 8);
        c->tau_mag_ms = j813sp_le32s(b + 12);
        c->ambient_mdeg = j813sp_le32s(b + 16);
        if (k >= m.bank_count) {
            for (i = 0u; i < 20u; i++) {
                if (b[i] != 0u) {
                    *detail = 24u + 20u * k + i;
                    return NTASI_J813SP_MODEL_BAD_FORMAT;
                }
            }
            continue;
        }
        if (!j813sp_in(c->rth_vc_mdeg_per_w, NTASI_J813SP_RTH_MIN_MDEG_W,
                       NTASI_J813SP_RTH_MAX_MDEG_W)) {
            *detail = 24u + 20u * k + 0u;
            return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
        }
        if (!j813sp_in(c->tau_vc_ms, NTASI_J813SP_TAU_MIN_MS, NTASI_J813SP_TAU_MAX_MS)) {
            *detail = 24u + 20u * k + 4u;
            return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
        }
        if (!j813sp_in(c->rth_mag_mdeg_per_w, NTASI_J813SP_RTH_MIN_MDEG_W,
                       NTASI_J813SP_RTH_MAX_MDEG_W)) {
            *detail = 24u + 20u * k + 8u;
            return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
        }
        /* A magnet is slower than its voice coil. */
        if (!j813sp_in(c->tau_mag_ms, NTASI_J813SP_TAU_MIN_MS, NTASI_J813SP_TAU_MAX_MS) ||
            c->tau_mag_ms < c->tau_vc_ms) {
            *detail = 24u + 20u * k + 12u;
            return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
        }
        if (!j813sp_in(c->ambient_mdeg, NTASI_J813SP_AMBIENT_MIN_MDEG,
                       NTASI_J813SP_AMBIENT_MAX_MDEG)) {
            *detail = 24u + 20u * k + 16u;
            return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
        }
    }

    for (k = 0u; k < NTASI_J813SP_SPEAKERS; k++) {
        const uint8_t *l = buf + 104u + 20u * k;
        struct ntasi_j813sp_lane_cfg *c = &m.lane[k];

        c->bank = j813sp_le32(l + 0);
        c->vfs_mv = j813sp_le32s(l + 4);
        c->soft_mdeg = j813sp_le32s(l + 8);
        c->hard_mdeg = j813sp_le32s(l + 12);
        c->max_atten_mdb = j813sp_le32s(l + 16);
        if (c->bank >= m.bank_count) {
            *detail = 104u + 20u * k + 0u;
            return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
        }
        used |= 1u << c->bank;
        if (!j813sp_in(c->vfs_mv, 1000, 30000)) {
            *detail = 104u + 20u * k + 4u;
            return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
        }
        if (!j813sp_in(c->soft_mdeg, NTASI_J813SP_SOFT_MIN_MDEG, NTASI_J813SP_SOFT_MAX_MDEG)) {
            *detail = 104u + 20u * k + 8u;
            return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
        }
        if (!j813sp_in(c->hard_mdeg, c->soft_mdeg, NTASI_J813SP_HARD_MAX_MDEG)) {
            *detail = 104u + 20u * k + 12u;
            return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
        }
        if (!j813sp_in(c->max_atten_mdb, NTASI_J813SP_ATTEN_MIN_MDB,
                       NTASI_J813SP_ATTEN_MAX_MDB)) {
            *detail = 104u + 20u * k + 16u;
            return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
        }
    }
    /* Every bank in the record is some lane's. */
    if (used != (1u << m.bank_count) - 1u) {
        *detail = 16u;
        return NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
    }
    for (i = 0u; i < 32u; i++)
        m.source_sha256[i] = buf[184u + i];
    if (out != NULL)
        *out = m;
    return NTASI_J813SP_MODEL_OK;
}

/* ======================================================================== */
/*  Lifecycle                                                               */
/* ======================================================================== */

static int32_t j813sp_min32(int32_t a, int32_t b) { return (a < b) ? a : b; }

void ntasi_j813sp_init(struct ntasi_j813sp *sp, const uint8_t *model, size_t model_len,
                       int32_t ceiling_requested_db, bool ceiling_present, bool authorised,
                       uint32_t amp_gain_field, uint64_t now_100ns)
{
    ntasi_fx_t amb;
    ntasi_fx_t hot;
    ntasi_fx_t vrms2;
    uint32_t i;
    uint32_t n;
    int32_t soft;
    bool invalid = false;

    if (sp == NULL)
        return;
    for (i = 0u; i < sizeof(*sp); i++)
        ((uint8_t *)sp)[i] = 0u;

    sp->ceiling_requested_db = ceiling_present ? ceiling_requested_db : NTASI_J813SP_CEILING_ABSENT;
    sp->ceiling_db = ntasi_j813sp_clamp_ceiling_db(ceiling_requested_db, ceiling_present, &invalid);
    sp->ceiling_request_invalid = invalid;
    sp->ceiling_steps = (uint32_t)(-sp->ceiling_db * 2);
    sp->authorised = authorised;
    sp->trip_speaker = NTASI_J813SP_NO_SPEAKER;
    for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++)
        sp->spk[i].dvc = (uint8_t)J813SP_DVC_MUTE;
    for (i = 0u; i < NTASI_J813SP_GROUPS; i++)
        sp->group_muted[i] = true;
    sp->model_100ns = now_100ns;
    for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++)
        sp->k_r_floor[i] = ntasi_fx_from_milli(ntasi_j813sp_speakers[i].r_floor_mohm);

    /* Amp full scale from the TAS2764 gain law: Vrms = +11 dBV + 0.5 dB per
     * step, so Vrms^2 = 10^((22 + g) / 20); the peak is sqrt(2) higher. */
    if (amp_gain_field > NTASI_J813SP_AMP_GAIN_FIELD_MAX)
        amp_gain_field = NTASI_J813SP_AMP_GAIN_FIELD_MAX;
    vrms2 = ntasi_fx_div(NTASI_FX_ONE, j813sp_energy_factor(22u + amp_gain_field));
    sp->vfs2 = ntasi_fx_mul(vrms2, ntasi_fx_from_int(2));
    sp->vfs_mv = (int32_t)(ntasi_j813sp_fx_sqrt_micro(sp->vfs2) / 1000u);
    /* A full-scale square wave under the ceiling, +3 dB for gain tolerance. */
    sp->e_allow = ntasi_fx_mul(ntasi_fx_mul(sp->vfs2, j813sp_energy_factor(sp->ceiling_steps)),
                               ntasi_fx_from_int(2));

    sp->model_status = ntasi_j813sp_model_parse(model, model_len, &sp->model, &sp->model_detail);
    if (sp->model_status != NTASI_J813SP_MODEL_OK)
        return;

    /* The record's full scale must be what these amps produce (+-1 dB). */
    for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++) {
        ntasi_fx_t v = ntasi_fx_from_milli(sp->model.lane[i].vfs_mv);
        ntasi_fx_t v2 = ntasi_fx_mul(v, v);
        ntasi_fx_t tol = j813sp_energy_factor(NTASI_J813SP_VFS_TOL_HALF_DB);
        if (v2 < ntasi_fx_mul(sp->vfs2, tol) || ntasi_fx_mul(v2, tol) > sp->vfs2) {
            sp->model_status = NTASI_J813SP_MODEL_VFS_MISMATCH;
            sp->model_detail = i;
            return;
        }
    }

    /* Policy from the record: the lowest soft limit and maximum attenuation,
     * the highest ambient, then the compiled caps. */
    soft = sp->model.lane[0].soft_mdeg;
    sp->ramp_atten_mdb = sp->model.lane[0].max_atten_mdb;
    for (i = 1u; i < NTASI_J813SP_SPEAKERS; i++) {
        soft = j813sp_min32(soft, sp->model.lane[i].soft_mdeg);
        sp->ramp_atten_mdb = j813sp_min32(sp->ramp_atten_mdb, sp->model.lane[i].max_atten_mdb);
    }
    sp->t_ambient_mdeg = sp->model.bank[0].ambient_mdeg;
    for (n = 1u; n < sp->model.bank_count; n++) {
        if (sp->model.bank[n].ambient_mdeg > sp->t_ambient_mdeg)
            sp->t_ambient_mdeg = sp->model.bank[n].ambient_mdeg;
    }
    sp->t_ramp_mdeg = j813sp_min32(soft - NTASI_J813SP_RAMP_BELOW_SOFT_MDEG,
                                   NTASI_J813SP_RAMP_CAP_MDEG);
    sp->t_mute_mdeg = j813sp_min32(soft - NTASI_J813SP_MUTE_BELOW_SOFT_MDEG,
                                   NTASI_J813SP_MUTE_CAP_MDEG);
    sp->t_trip_mdeg = j813sp_min32(soft - NTASI_J813SP_TRIP_BELOW_SOFT_MDEG,
                                   NTASI_J813SP_TRIP_CAP_MDEG);
    /* The model must have room above its own ambient to work in. */
    if (sp->t_ramp_mdeg <= sp->t_ambient_mdeg + 10000) {
        sp->model_status = NTASI_J813SP_MODEL_OUT_OF_BOUNDS;
        sp->model_detail = 104u + 8u;
        return;
    }

    amb = ntasi_fx_from_milli(sp->t_ambient_mdeg);
    hot = ntasi_fx_from_milli(sp->t_trip_mdeg - NTASI_J813SP_START_BELOW_TRIP_MDEG);
    sp->k_amb = amb;
    for (n = 0u; n < sp->model.bank_count; n++) {
        sp->k_rth_vc[n] = ntasi_fx_from_milli(sp->model.bank[n].rth_vc_mdeg_per_w);
        sp->k_rth_mag[n] = ntasi_fx_from_milli(sp->model.bank[n].rth_mag_mdeg_per_w);
        j813sp_alphas_for(&sp->model.bank[n], NTASI_J813SP_SUBSTEP_FRAMES, &sp->k_alpha[n]);
    }

    /* Hot start: every coil 1 C under the trip, magnets at the steady split
     * of that rise. Muted until the model has cooled below the ramp start. */
    for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++) {
        struct ntasi_j813sp_speaker *s = &sp->spk[i];
        for (n = 0u; n < sp->model.bank_count; n++) {
            const struct ntasi_j813sp_thermal_cfg *c = &sp->model.bank[n];
            ntasi_fx_t frac = ntasi_fx_div(ntasi_fx_from_milli(c->rth_mag_mdeg_per_w),
                                           ntasi_fx_from_milli(c->rth_mag_mdeg_per_w +
                                                               c->rth_vc_mdeg_per_w));
            s->net[n].t_coil = hot;
            s->net[n].t_mag = amb + ntasi_fx_mul(hot - amb, frac);
        }
        s->t_gov = j813sp_gov(sp, s);
        s->t_hold = s->t_gov;
    }
    for (i = 0u; i < NTASI_J813SP_GROUPS; i++)
        sp->group_atten_mdb[i] = sp->ramp_atten_mdb;
    sp->model_valid = true;
}

static void j813sp_hold(const struct ntasi_j813sp *sp, struct ntasi_j813sp_speaker *s)
{
    ntasi_fx_t hyst = ntasi_fx_from_milli(NTASI_J813SP_T_HYST_MDEG);

    s->t_gov = j813sp_gov(sp, s);
    /* Hold the peak, decaying no faster than t + hysteresis. */
    s->t_hold = j813sp_min(j813sp_max(s->t_hold, s->t_gov), s->t_gov + hyst);
}

static void j813sp_advance_idle(struct ntasi_j813sp *sp, uint64_t now_100ns)
{
    uint64_t elapsed_ms;
    uint32_t i;
    uint32_t n;

    if (!sp->model_valid || now_100ns <= sp->model_100ns)
        return;
    elapsed_ms = (now_100ns - sp->model_100ns) / J813SP_100NS_PER_MS;
    if (elapsed_ms == 0u)
        return;
    for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++) {
        for (n = 0u; n < sp->model.bank_count; n++)
            j813sp_net_idle(&sp->spk[i].net[n], &sp->model.bank[n], sp->k_amb, elapsed_ms);
        j813sp_hold(sp, &sp->spk[i]);
    }
    sp->model_100ns = now_100ns;
    j813sp_update_groups(sp);
}

void ntasi_j813sp_stream_begin(struct ntasi_j813sp *sp, uint64_t now_100ns)
{
    uint32_t i;

    if (sp == NULL)
        return;
    j813sp_advance_idle(sp, now_100ns);
    sp->stream_running = true;
    sp->armed = false;
    sp->output_active = false;
    sp->have_sense = false;
    sp->periods_since_start = 0u;
    sp->sense_live = false;
    sp->settle_left = 0u;
    for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++) {
        sp->spk[i].strikes_quiet = 0u;
        sp->spk[i].strikes_neg = 0u;
        sp->spk[i].strikes_z = 0u;
        sp->spk[i].strikes_r = 0u;
        sp->spk[i].v_seen = false;
        sp->spk[i].i_seen = false;
    }
    j813sp_reset_windows(sp);
    j813sp_refresh_dvc(sp);
}

void ntasi_j813sp_sense_armed(struct ntasi_j813sp *sp)
{
    if (sp == NULL || !sp->stream_running || sp->sense_live)
        return;
    sp->sense_live = true;
    sp->settle_left = NTASI_J813SP_SENSE_SETTLE_PERIODS;
}

void ntasi_j813sp_stream_end(struct ntasi_j813sp *sp, uint64_t now_100ns)
{
    (void)now_100ns;
    if (sp == NULL)
        return;
    sp->stream_running = false;
    sp->sense_live = false;
    sp->armed = false;
    sp->output_active = false;
    j813sp_reset_windows(sp);
    j813sp_refresh_dvc(sp);
}

void ntasi_j813sp_trip(struct ntasi_j813sp *sp, uint32_t reason, uint32_t speaker)
{
    if (sp == NULL)
        return;
    if (!sp->tripped) {
        sp->trip_speaker = speaker;
        sp->trip_period = sp->sense_periods + sp->periods_discarded;
        if (speaker < NTASI_J813SP_SPEAKERS) {
            sp->trip_e_v = sp->spk[speaker].e_v;
            sp->trip_e_i = sp->spk[speaker].e_i;
            sp->trip_v_peak = sp->spk[speaker].v_peak;
            sp->trip_i_peak = sp->spk[speaker].i_peak;
            sp->trip_win_exp = sp->spk[speaker].last_win_exp;
            sp->trip_win_meas = sp->spk[speaker].last_win_meas;
        }
    }
    sp->tripped = true;
    sp->trip_mask |= (reason != 0u) ? reason : NTASI_J813SP_TRIP_INTERNAL;
    sp->armed = false;
    j813sp_refresh_dvc(sp);
}

void ntasi_j813sp_set_output_active(struct ntasi_j813sp *sp, bool active, uint64_t now_100ns)
{
    if (sp == NULL)
        return;
    if (active && !ntasi_j813sp_render_permitted(sp, now_100ns)) {
        ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_NOT_ARMED, NTASI_J813SP_NO_SPEAKER);
        active = false;
    }
    if (active != sp->output_active)
        j813sp_reset_windows(sp);
    sp->output_active = active;
}

/* ======================================================================== */
/*  Sense                                                                   */
/* ======================================================================== */

/* Sums -> fx, for n frames of S16 sense: V*I in W, V^2 in V^2, I^2 in A^2. */
#define J813SP_K_VI ((uint64_t)NTASI_J813SP_VS_SCALE_MILLI * NTASI_J813SP_IS_SCALE_MILLI * 4u)
#define J813SP_K_VV ((uint64_t)NTASI_J813SP_VS_SCALE_MILLI * NTASI_J813SP_VS_SCALE_MILLI * 4u)
#define J813SP_K_II ((uint64_t)NTASI_J813SP_IS_SCALE_MILLI * NTASI_J813SP_IS_SCALE_MILLI * 4u)

static ntasi_fx_t j813sp_mean_vi(int64_t s, uint64_t n)
{
    return j813sp_s_muldiv(s, J813SP_K_VI, n * 1000000u);
}

static ntasi_fx_t j813sp_mean_sq(uint64_t s, uint64_t k, uint64_t n)
{
    return j813sp_u_to_fx(j813sp_muldiv(s, k, n * 1000000u));
}

/* Signed mean of S16 words -> V or A in fx. */
static ntasi_fx_t j813sp_mean_lin(int64_t s, int32_t scale_milli, uint64_t n)
{
    /* x/32768 * scale -> fx: s * scale_milli * 2^32 / (32768 * 1000 * n) */
    return j813sp_s_muldiv(s, (uint64_t)scale_milli * 131072u, n * 1000u);
}

static void j813sp_check_period(struct ntasi_j813sp *sp, uint32_t i, int64_t s_v, int64_t s_i,
                                uint64_t n)
{
    struct ntasi_j813sp_speaker *s = &sp->spk[i];
    const struct ntasi_j813sp_speaker_cfg *c = &ntasi_j813sp_speakers[i];
    ntasi_fx_t mv = j813sp_mean_lin(s_v, NTASI_J813SP_VS_SCALE_MILLI, n);
    ntasi_fx_t mi = j813sp_mean_lin(s_i, NTASI_J813SP_IS_SCALE_MILLI, n);
    ntasi_fx_t ev_ac = s->e_v - ntasi_fx_mul(mv, mv);
    ntasi_fx_t ei_ac = s->e_i - ntasi_fx_mul(mi, mi);
    ntasi_fx_t p_ac = s->p_vi - ntasi_fx_mul(mv, mi);
    bool driven;

    if (ev_ac < 0)
        ev_ac = 0;
    if (ei_ac < 0)
        ei_ac = 0;
    s->e_v_ac = ev_ac;
    s->e_i_ac = ei_ac;
    s->z2 = 0;
    s->r_eff = 0;

    /* Mean electrical power meaningfully negative: the sense is lying. */
    if (s->p_vi < -ntasi_fx_from_milli(NTASI_J813SP_NEG_POWER_MW)) {
        if (++s->strikes_neg >= NTASI_J813SP_STRIKES)
            ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_BAD_SENSE, i);
    } else {
        s->strikes_neg = 0u;
    }

    /* Hard ceiling, measured: no period may carry more than the ceiling allows. */
    if (s->e_v > sp->e_allow)
        ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_OVER_VOLTAGE, i);

    /* Before arming the amps are in MUTE with zero samples: nothing may be on
     * the coil. Drive here means MUTE is not muting or the sense is not ours. */
    if (sp->stream_running && !sp->armed &&
        (ev_ac > j813sp_sq_milli(NTASI_J813SP_QUIET_V_MV) ||
         ei_ac > j813sp_sq_milli(NTASI_J813SP_QUIET_I_MA))) {
        if (++s->strikes_quiet >= NTASI_J813SP_STRIKES)
            ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_UNEXPECTED_DRIVE, i);
    } else {
        s->strikes_quiet = 0u;
    }

    driven = ev_ac >= j813sp_sq_milli(NTASI_J813SP_DRIVEN_V_MV) ||
             ei_ac >= j813sp_sq_milli(NTASI_J813SP_DRIVEN_I_MA);
    if (driven) {
        /* |Z| = Vrms/Irms is immune to V/I misalignment; compare squares. */
        ntasi_fx_t zmin = ntasi_fx_from_milli(c->z_min_mohm);
        ntasi_fx_t zmax = ntasi_fx_from_milli(c->z_max_mohm);
        bool bad = (ev_ac < ntasi_fx_mul(ntasi_fx_mul(zmin, zmin), ei_ac)) ||
                   (ev_ac > ntasi_fx_mul(ntasi_fx_mul(zmax, zmax), ei_ac));
        s->z2 = (ei_ac > 0) ? ntasi_fx_div(ev_ac, ei_ac) : NTASI_FX_MAX;
        if (bad) {
            if (++s->strikes_z >= NTASI_J813SP_STRIKES)
                ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_IMPLAUSIBLE_Z, i);
        } else {
            s->strikes_z = 0u;
        }
    } else {
        s->strikes_z = 0u;
    }

    if (ei_ac >= j813sp_sq_milli(NTASI_J813SP_R_CHECK_I_MA)) {
        s->r_eff = ntasi_fx_div(p_ac, ei_ac);
        if (s->r_eff < ntasi_fx_from_milli(c->r_eff_min_mohm)) {
            if (++s->strikes_r >= NTASI_J813SP_STRIKES)
                ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_IMPLAUSIBLE_R, i);
        } else {
            s->strikes_r = 0u;
        }
    } else {
        s->strikes_r = 0u;
    }
}

static void j813sp_eval_window(struct ntasi_j813sp *sp)
{
    ntasi_fx_t blind_min = j813sp_sq_milli(NTASI_J813SP_BLIND_MIN_MV);
    ntasi_fx_t floor = j813sp_sq_milli(NTASI_J813SP_DRIVEN_V_MV);
    uint32_t i;

    for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++) {
        struct ntasi_j813sp_speaker *s = &sp->spk[i];
        ntasi_fx_t meas = (s->win_meas_n != 0u) ? s->win_meas / (ntasi_fx_t)s->win_meas_n : 0;
        ntasi_fx_t lo = (s->win_exp_frames != 0u) ? s->win_exp_lo / (ntasi_fx_t)s->win_exp_frames : 0;
        ntasi_fx_t hi = (s->win_exp_frames != 0u) ? s->win_exp_hi / (ntasi_fx_t)s->win_exp_frames : 0;

        s->last_win_exp = lo;
        s->last_win_meas = meas;

        /* Blind: the render says the coil is driven, the sense says not.
         * 18 dB of slack for ring latency, BOP and gain tolerance. */
        if (lo >= blind_min && ntasi_fx_mul(meas, ntasi_fx_from_int(64)) < lo) {
            if (++s->strikes_blind >= NTASI_J813SP_STRIKES)
                ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_SENSE_MISMATCH, i);
        } else {
            s->strikes_blind = 0u;
        }
        /* Louder than rendered at the least attenuation in force (+12 dB):
         * a DVC that did not take, or sense that is not this lane. */
        if (meas > ntasi_fx_mul(hi, ntasi_fx_from_int(16)) + floor) {
            if (++s->strikes_over >= NTASI_J813SP_STRIKES)
                ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_SENSE_MISMATCH, i);
        } else {
            s->strikes_over = 0u;
        }
        s->win_meas = 0;
        s->win_meas_n = 0u;
        s->win_exp_lo = 0;
        s->win_exp_hi = 0;
        s->win_exp_frames = 0u;
    }
    sp->win_periods = 0u;
}

void ntasi_j813sp_on_sense(struct ntasi_j813sp *sp, uint64_t now_100ns,
                           const int16_t *frames, size_t frame_count,
                           uint32_t sample_rate)
{
    ntasi_fx_t trip_t = ntasi_fx_from_milli(sp != NULL ? sp->t_trip_mdeg : 0);
    int64_t s_vi[NTASI_J813SP_SPEAKERS] = { 0 };
    uint64_t s_vv[NTASI_J813SP_SPEAKERS] = { 0 };
    uint64_t s_ii[NTASI_J813SP_SPEAKERS] = { 0 };
    int64_t s_v[NTASI_J813SP_SPEAKERS] = { 0 };
    int64_t s_i[NTASI_J813SP_SPEAKERS] = { 0 };
    uint32_t pk_v[NTASI_J813SP_SPEAKERS] = { 0 };
    uint32_t pk_i[NTASI_J813SP_SPEAKERS] = { 0 };
    size_t f0;
    uint32_t i;
    uint32_t n;

    if (sp == NULL || frames == NULL || frame_count == 0u || frame_count > 65536u)
        return;
    if (sample_rate != NTASI_J813SP_SAMPLE_RATE) {
        ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_RATE, NTASI_J813SP_NO_SPEAKER);
        return;
    }
    /* Words from before the amps' sense was on are not measurements of
     * anything (see NTASI_J813SP_SENSE_SETTLE_PERIODS). The amps are in
     * SHUTDOWN or MUTE at DVC 0xC8 throughout, so nothing is being driven. */
    if (!sp->sense_live || sp->settle_left > 0u) {
        if (sp->settle_left > 0u)
            sp->settle_left--;
        sp->periods_discarded++;
        return;
    }

    for (f0 = 0u; f0 < frame_count; f0 += NTASI_J813SP_SUBSTEP_FRAMES) {
        size_t cnt = frame_count - f0;
        struct ntasi_j813sp_alphas part[NTASI_J813SP_BANKS_MAX];
        const struct ntasi_j813sp_alphas *al = sp->k_alpha;

        if (cnt > NTASI_J813SP_SUBSTEP_FRAMES)
            cnt = NTASI_J813SP_SUBSTEP_FRAMES;
        if (cnt != NTASI_J813SP_SUBSTEP_FRAMES) {
            for (n = 0u; n < sp->model.bank_count; n++)
                j813sp_alphas_for(&sp->model.bank[n], (uint32_t)cnt, &part[n]);
            al = part;
        }

        for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++) {
            const struct ntasi_j813sp_speaker_cfg *c = &ntasi_j813sp_speakers[i];
            struct ntasi_j813sp_speaker *s = &sp->spk[i];
            int64_t vi = 0;
            uint64_t vv = 0u;
            uint64_t ii = 0u;
            ntasi_fx_t p_vi;
            ntasi_fx_t p_bound;
            ntasi_fx_t p;
            size_t f;

            for (f = 0u; f < cnt; f++) {
                const int16_t *fr = frames + (f0 + f) * NTASI_J813SP_SENSE_CHANNELS;
                int32_t v = fr[c->vs_chan];
                int32_t a = fr[c->is_chan];
                vi += (int64_t)v * a;
                vv += (uint64_t)((int64_t)v * v);
                ii += (uint64_t)((int64_t)a * a);
                s_v[i] += v;
                s_i[i] += a;
                if ((uint32_t)(v < 0 ? -v : v) > pk_v[i])
                    pk_v[i] = (uint32_t)(v < 0 ? -v : v);
                if ((uint32_t)(a < 0 ? -a : a) > pk_i[i])
                    pk_i[i] = (uint32_t)(a < 0 ? -a : a);
                if (v != 0)
                    s->v_seen = true;
                if (a != 0)
                    s->i_seen = true;
            }
            s_vi[i] += vi;
            s_vv[i] += vv;
            s_ii[i] += ii;

            p_vi = j813sp_mean_vi(vi, cnt);
            p_bound = ntasi_fx_div(j813sp_mean_sq(vv, J813SP_K_VV, cnt), sp->k_r_floor[i]);
            /* The model never takes less than the passive-load bound. */
            p = j813sp_max(j813sp_max(p_vi, p_bound), 0);

            if (!sp->model_valid)
                continue; /* muted (NO_MODEL): the checks still run */
            for (n = 0u; n < sp->model.bank_count; n++)
                j813sp_net_step(sp, &s->net[n], n, &al[n], p);
            s->t_gov = j813sp_gov(sp, s);
            if (s->t_gov >= trip_t)
                ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_OVER_TEMP, i);
        }
    }

    for (i = 0u; i < NTASI_J813SP_SPEAKERS; i++) {
        struct ntasi_j813sp_speaker *s = &sp->spk[i];

        s->p_vi = j813sp_mean_vi(s_vi[i], frame_count);
        s->e_v = j813sp_mean_sq(s_vv[i], J813SP_K_VV, frame_count);
        s->e_i = j813sp_mean_sq(s_ii[i], J813SP_K_II, frame_count);
        s->p_bound = ntasi_fx_div(s->e_v, sp->k_r_floor[i]);
        s->v_peak = (uint16_t)((pk_v[i] > 0xFFFFu) ? 0xFFFFu : pk_v[i]);
        s->i_peak = (uint16_t)((pk_i[i] > 0xFFFFu) ? 0xFFFFu : pk_i[i]);
        j813sp_check_period(sp, i, s_v[i], s_i[i], frame_count);
        if (sp->model_valid)
            j813sp_hold(sp, s);
        if (sp->output_active) {
            s->win_meas += s->e_v_ac;
            s->win_meas_n++;
        }
    }
    j813sp_update_groups(sp);

    sp->model_100ns = now_100ns;
    sp->last_sense_100ns = now_100ns;
    sp->have_sense = true;
    sp->sense_periods++;
    sp->sense_frames += frame_count;
    if (sp->periods_since_start < UINT32_MAX)
        sp->periods_since_start++;

    if (sp->stream_running && !sp->armed && !sp->tripped &&
        sp->periods_since_start >= NTASI_J813SP_ARM_MIN_PERIODS)
        sp->armed = true;

    if (sp->output_active && ++sp->win_periods >= NTASI_J813SP_WINDOW_PERIODS)
        j813sp_eval_window(sp);

    j813sp_refresh_dvc(sp);
}

void ntasi_j813sp_on_render(struct ntasi_j813sp *sp, const int32_t *frames,
                            size_t frame_count,
                            const uint8_t dvc_lo_att[NTASI_J813SP_SPEAKERS],
                            const uint8_t dvc_hi_att[NTASI_J813SP_SPEAKERS])
{
    uint32_t k;

    if (sp == NULL || frames == NULL || dvc_lo_att == NULL || dvc_hi_att == NULL ||
        frame_count == 0u || frame_count > 4096u || !sp->output_active)
        return;

    for (k = 0u; k < NTASI_J813SP_RENDER_SLOTS; k++) {
        struct ntasi_j813sp_speaker *s = &sp->spk[k];
        int64_t sx = 0;
        uint64_t sx2 = 0u;
        int64_t mean;
        uint64_t ms;
        ntasi_fx_t e_dig;
        ntasi_fx_t e_lo;
        ntasi_fx_t e_hi;
        size_t f;

        for (f = 0u; f < frame_count; f++) {
            /* What the serializer sends: the word's low 24 bits (S24_LE). */
            uint32_t w = (uint32_t)frames[f * NTASI_J813SP_RENDER_SLOTS + k];
            int64_t x = (int64_t)((int32_t)(w << 8) >> 8);
            sx += x;
            sx2 += (uint64_t)(x * x);
        }
        mean = sx / (int64_t)frame_count;
        ms = sx2 / frame_count;
        /* AC energy: the amps' DC blocker removes the mean. */
        ms = (ms > (uint64_t)(mean * mean)) ? ms - (uint64_t)(mean * mean) : 0u;
        e_dig = (ntasi_fx_t)(ms >> 14); /* fraction of FS^2 (2^46), Q32 */
        e_dig = ntasi_fx_mul(e_dig, sp->vfs2);
        e_lo = ntasi_fx_mul(e_dig, j813sp_energy_factor(dvc_hi_att[k]));
        e_hi = ntasi_fx_mul(e_dig, j813sp_energy_factor(dvc_lo_att[k]));
        s->win_exp_lo += e_lo * (ntasi_fx_t)frame_count;
        s->win_exp_hi += e_hi * (ntasi_fx_t)frame_count;
        s->win_exp_frames += (uint32_t)frame_count;
    }
}

/* ======================================================================== */
/*  Supervision                                                             */
/* ======================================================================== */

uint32_t ntasi_j813sp_sense_age_ms(const struct ntasi_j813sp *sp, uint64_t now_100ns)
{
    uint64_t age;

    if (sp == NULL || !sp->have_sense)
        return UINT32_MAX;
    if (now_100ns <= sp->last_sense_100ns)
        return 0u;
    age = (now_100ns - sp->last_sense_100ns) / J813SP_100NS_PER_MS;
    return (age > UINT32_MAX - 1u) ? UINT32_MAX - 1u : (uint32_t)age;
}

static bool j813sp_fresh(const struct ntasi_j813sp *sp, uint64_t now_100ns)
{
    return sp->have_sense &&
           now_100ns >= sp->last_sense_100ns &&
           (now_100ns - sp->last_sense_100ns) <=
               (uint64_t)NTASI_J813SP_STALE_MS * J813SP_100NS_PER_MS;
}

void ntasi_j813sp_tick(struct ntasi_j813sp *sp, uint64_t now_100ns, bool sense_channel_running)
{
    if (sp == NULL || sp->tripped)
        return;
    if (sp->output_active) {
        if (!j813sp_fresh(sp, now_100ns))
            ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_LEASE, NTASI_J813SP_NO_SPEAKER);
        else if (!sense_channel_running)
            ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_SENSE_CHANNEL, NTASI_J813SP_NO_SPEAKER);
    }
}

void ntasi_j813sp_on_amp_fault(struct ntasi_j813sp *sp, uint32_t speaker, uint8_t int_ltch0)
{
    if (sp != NULL && (int_ltch0 & J813SP_LTCH0_FAULT_MASK) != 0u)
        ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_AMP_FAULT, speaker);
}

void ntasi_j813sp_on_die_temp(struct ntasi_j813sp *sp, uint32_t speaker, uint8_t raw)
{
    /* TAS2764 TEMP: degC = raw - 93; raw 0 = no sample (ADC off). */
    if (sp != NULL && raw != 0u && (int)raw - 93 >= J813SP_DIE_TRIP_C)
        ntasi_j813sp_trip(sp, NTASI_J813SP_TRIP_DIE_TEMP, speaker);
}

bool ntasi_j813sp_render_permitted(const struct ntasi_j813sp *sp, uint64_t now_100ns)
{
    if (sp == NULL)
        return false;
    return sp->model_valid && sp->authorised && sp->stream_running && sp->armed &&
           !sp->tripped &&
           j813sp_fresh(sp, now_100ns) && !(sp->group_muted[0] && sp->group_muted[1]);
}

uint8_t ntasi_j813sp_dvc(const struct ntasi_j813sp *sp, uint32_t speaker, uint64_t now_100ns)
{
    if (sp == NULL || speaker >= NTASI_J813SP_SPEAKERS ||
        !ntasi_j813sp_render_permitted(sp, now_100ns))
        return (uint8_t)J813SP_DVC_MUTE;
    return sp->spk[speaker].dvc;
}

int32_t ntasi_j813sp_gain_cap_mdb(const struct ntasi_j813sp *sp, uint32_t speaker,
                                  uint64_t now_100ns)
{
    uint8_t dvc = ntasi_j813sp_dvc(sp, speaker, now_100ns);

    if (dvc >= J813SP_DVC_MUTE)
        return INT32_MIN;
    return -(int32_t)dvc * 500;
}

uint32_t ntasi_j813sp_mute_reasons(const struct ntasi_j813sp *sp, uint64_t now_100ns)
{
    uint32_t r = 0u;

    if (sp == NULL)
        return NTASI_J813SP_MUTE_TRIPPED;
    if (!sp->authorised)
        r |= NTASI_J813SP_MUTE_NOT_AUTHORISED;
    if (!sp->stream_running)
        r |= NTASI_J813SP_MUTE_NO_STREAM;
    else if (!sp->armed && !sp->tripped)
        r |= NTASI_J813SP_MUTE_NOT_ARMED;
    if (sp->stream_running && !j813sp_fresh(sp, now_100ns))
        r |= NTASI_J813SP_MUTE_SENSE_STALE;
    if (sp->tripped)
        r |= NTASI_J813SP_MUTE_TRIPPED;
    if (!sp->model_valid)
        return r | NTASI_J813SP_MUTE_NO_MODEL;
    if (sp->group_muted[0])
        r |= NTASI_J813SP_MUTE_THERMAL_WOOFER;
    if (sp->group_muted[1])
        r |= NTASI_J813SP_MUTE_THERMAL_TWEETER;
    return r;
}

const char *ntasi_j813sp_trip_name(uint32_t trip_mask)
{
    static const struct { uint32_t bit; const char *name; } names[] = {
        { NTASI_J813SP_TRIP_LEASE, "J813 speaker sense stale" },
        { NTASI_J813SP_TRIP_OVER_TEMP, "J813 speaker coil over temperature" },
        { NTASI_J813SP_TRIP_BAD_SENSE, "J813 speaker sense negative power" },
        { NTASI_J813SP_TRIP_IMPLAUSIBLE_Z, "J813 speaker impedance implausible" },
        { NTASI_J813SP_TRIP_IMPLAUSIBLE_R, "J813 speaker resistance implausible" },
        { NTASI_J813SP_TRIP_SENSE_MISMATCH, "J813 speaker sense disagrees with render" },
        { NTASI_J813SP_TRIP_OVER_VOLTAGE, "J813 speaker voltage above ceiling" },
        { NTASI_J813SP_TRIP_UNEXPECTED_DRIVE, "J813 speaker driven while muted" },
        { NTASI_J813SP_TRIP_AMP_FAULT, "J813 amp fault latch" },
        { NTASI_J813SP_TRIP_DIE_TEMP, "J813 amp die temperature" },
        { NTASI_J813SP_TRIP_RATE, "J813 speaker sample rate" },
        { NTASI_J813SP_TRIP_I2C, "J813 amp I2C failure" },
        { NTASI_J813SP_TRIP_SENSE_CHANNEL, "J813 sense DMA not running" },
        { NTASI_J813SP_TRIP_NOT_ARMED, "J813 output enabled unarmed" },
        { NTASI_J813SP_TRIP_INTERNAL, "J813 speaker protection internal" },
        { NTASI_J813SP_TRIP_EXPLICIT, "J813 speaker protection explicit" },
    };
    size_t i;

    if (trip_mask == 0u)
        return NULL;
    for (i = 0u; i < sizeof(names) / sizeof(names[0]); i++) {
        if ((trip_mask & names[i].bit) != 0u)
            return names[i].name;
    }
    return "J813 speaker protection trip";
}
