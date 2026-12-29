/* SPDX-License-Identifier: GPL-3.0-only */
/* Textura's modulation (UI-PLAN 6, the MVP's part): 8 LFOs (engines/tx_mod.c), a 16-slot matrix, the song position
 * the synced LFOs read, mod learn; 2 envelopes and 2 followers (engines/tx_mod.c: tx_env, tx_fol).
 *
 * In the audio interrupt, at the start of each block (mod_block, from lanes.c after the queued events): the song
 * position steps on, the LFOs restart on their triggers and run, the matrix sums every route into its target
 * (final = base + sum of depth x source x the target's range, Q8), and the targets whose value changed are set, at most
 * MOD_SENDS a block in rotation (and one more each block refreshed, so a value the panel sent meanwhile is put back).
 *
 * In the main loop (mod_poll): the routes. Each slot's TARGET is an index into one list (mod_tgt_*): lane 1..4 or ALL
 * LANES (LEVEL, PAN, HOW MANY, HOW ACTIVE, the sound's 8 cards; FILTER FREQ / RESO / LFO / RATE once: retired, skipped,
 * a scene's routes onto them dropped), the grain delay's
 * and the reverb's amounts, each LFO's RATE and LEVEL, the mix's DRIVE AMOUNT / TONE / MIX, the mix's FILTER HIGH PASS /
 * LOW PASS, the M/S's MID and SIDE (appended; a lane's DRIVE
 * targets of before, still in the list where they were, are the mix's DRIVE now: mod_tgt_drv); then, appended again
 * (MT_CP0 ..): the COMPRESSOR's THR ATTACK REL RATIO MAKEUP, the GRAIN delay's MOD RATE, the FILTER's RESONANCE, the
 * M/S's WIDTH, OUTPUT's BINAURAL AMOUNT, each LFO's PHASE WIDTH JITTER FADE, each ENV's ATTACK DECAY RELEASE SUSTAIN
 * CURVE VARY, each FOLLOW's ATTACK RELEASE GAIN (MK_SRCP: the interrupt runs the source with the value for the block,
 * its own value kept), and lanes 5 .. 16 each on its own (MT_LX0: LEVEL PAN HOW MANY HOW ACTIVE and the 8 cards; a
 * build with 4 lanes skips them as the retired ones); then the FILTER's HP RESO (MT_MFHR: the RESONANCE above is its
 * LP RESO now, the LOW PASS's); then each lane's RATE, ALL LANES' RATE and the MASTER RATE (MT_RT0: rate.c's steps,
 * log spaced, so a route's DEPTH of 100 % spans them all; the route's step is the nearest, set in the main loop over
 * the user's, which stays the saved one). Every value moves on its own scale, whose law is already the
 * parameter's (the times exponential, the filter's edges log). Never: a TYPE, FREEZE, SYNC, SHIFT, a
 * sound's PRESET / TYPE (the cards hold none), COMP on / off, SLOPE, INTERVALS, MONO, OUTPUT, HEAD SIZE, an LFO's SHAPE
 * SYNC MODE RESTART, a TRIGGER, LOOP, INPUT, the matrix's own DEPTH and SPREAD (the routes themselves). The routes
 * are rebuilt into the other of two buffers whenever a slot, a base value or a lane's sound changes and the interrupt
 * takes the new one at its next block; a target that loses its last route gets its base value back. HOW MANY is changed through the lane model (scape.c), at most every 250 ms
 * and with most of a step of hysteresis; HOW ACTIVE is the generator's ACTIVITY (or the source's own, Notes off).
 *
 * Sources: LFO 1..8 (bipolar), VELOCITY (the last note), MOD WHEEL (CC 1), AFTERTOUCH, CC (MOD CC, learnable on the
 * MATRIX page), HOW ACTIVE (the target's lane; a global target: the selected lane's), RANDOM (a fresh value at each
 * note), CONSTANT, ENV 1..2, FOLLOW 1..2 (appended: the stored numbers never change). SPREAD (ALL LANES): lane k
 * reads the source k x SPREAD later (up to 90 degrees of its cycle; an LFO's only).
 *
 * The envelopes' triggers, each block: KEY (a note on any lane: a key or the generator's), LANE n (its notes, or its
 * start), EVENTS n (the lane's particles in the last block), RANDOM (tx_env's own), LFO n rising through 0, START
 * (the transport). Their sustain holds while the notes are held (KEY: any lane's, LANE n: that lane's; counted from
 * the note on / off events, reset when the lane's engine changes). The followers' inputs: a lane's level or the
 * mix's (the last block's peak, in dB), a lane's event rate, the grain delay's grains sounding. */
#include "tx_mod.h"

#define MOD_NS 16u                              /* slots */
#if SC_N > 4
#define MOD_NT 255u                             /* (more lanes, the desktop plugin: ALL LANES on up to 16 each; nt, nr
                                                 * and a route's target are bytes) */
#define MOD_NR 255u
#define MOD_LK(k) (k)                           /* lane k's notes: its own count (LANE 1 .. 4 read the first four) */
#else
#define MOD_NT 64u                              /* targets at most (16 slots x 4 lanes) */
#define MOD_NR 64u
#define MOD_LK(k) ((k) & 3u)
#endif
#define MOD_SENDS 8u                            /* set() calls a block at most (the cost's cap) */
enum { MS_NONE, MS_LFO1, MS_VEL = 9, MS_MODW, MS_AT, MS_CC, MS_ACTIVE, MS_RANDOM, MS_CONST, MS_ENV1, MS_FOL1 = MS_ENV1 + TX_ENV_N,
       MS_N = MS_FOL1 + TX_FOL_N };   /* (append only: a scene stores the number) */
enum { ME_VEL, ME_MODW, ME_AT, ME_CC, ME_ACT1, ME_RANDOM = ME_ACT1 + SC_N, ME_CONST, ME_ENV1, ME_FOL1 = ME_ENV1 + TX_ENV_N,
       ME_N = ME_FOL1 + TX_FOL_N };   /* mod_ext[] */
enum { MK_ENG, MK_HOST, MK_PAN, MK_FX, MK_ACT, MK_COUNT, MK_LRATE, MK_LLEVEL, MK_GRV, MK_SRCP, MK_RATE };   /* (MK_GRV: GROOVE
                                                 * AMOUNT; MK_SRCP: an LFO's, ENV's or FOLLOW's parameter, lane the
                                                 * source MSP_*, pid its parameter; MK_RATE: a lane's RATE, lane SC_N the
                                                 * MASTER RATE, set in the main loop, rate.c rt_mod) */
enum { MSP_LFO0, MSP_ENV0 = TX_LFO_N, MSP_FOL0 = MSP_ENV0 + TX_ENV_N, MSP_N = MSP_FOL0 + TX_FOL_N };
#define MT_LANE_N 19u                           /* a lane's targets */
#define MT_GRAIN0 (1u + 5u * MT_LANE_N)         /* 96 */
#define MT_REV0 (MT_GRAIN0 + 11u)               /* 107 */
#define MT_LFO0 (MT_REV0 + 8u)                  /* 115 */
#define MT_DRV0 (MT_LFO0 + 2u * TX_LFO_N)       /* 131: the mix's DRIVE AMOUNT TONE MIX */
#define MT_MF0 (MT_DRV0 + 3u)                   /* 134: the mix's FILTER HIGH PASS LOW PASS */
#define MT_GMOD (MT_MF0 + 2u)                   /* 136: the GRAIN delay's MOD */
#define MT_GRV (MT_GMOD + 1u)                   /* 137: GROOVE AMOUNT (groove.c) */
#define MT_MS0 (MT_GRV + 1u)                    /* 138: the M/S's MID, SIDE */
#define MT_CP0 (MT_MS0 + 2u)                    /* 140: the COMPRESSOR's THR ATTACK REL RATIO MAKEUP (appended) */
#define MT_GMR (MT_CP0 + 5u)                    /* 145: the GRAIN delay's MOD RATE */
#define MT_MFR (MT_GMR + 1u)                    /* 146: the mix's FILTER RESONANCE (its LP RESO: the one of both edges
                                                 * once; HP RESO: MT_MFHR) */
#define MT_MSW (MT_MFR + 1u)                    /* 147: the M/S's WIDTH */
#define MT_BIN (MT_MSW + 1u)                    /* 148: OUTPUT's BINAURAL AMOUNT */
#define MT_LFX0 (MT_BIN + 1u)                   /* 149: LFO n's PHASE WIDTH JITTER FADE (4 each) */
#define MT_ENV0 (MT_LFX0 + 4u * TX_LFO_N)       /* 181: ENV n's ATTACK DECAY RELEASE SUSTAIN CURVE VARY (6 each) */
#define MT_FOL0 (MT_ENV0 + 6u * TX_ENV_N)       /* 193: FOLLOW n's ATTACK RELEASE GAIN (3 each) */
#define MT_LX0 (MT_FOL0 + 3u * TX_FOL_N)        /* 199: lanes 5 .. 16, MT_LX_N each (LEVEL PAN HOW MANY HOW ACTIVE, the
                                                 * cards 1 .. 8) */
#define MT_LX_N 12u
#define MT_LXE (MT_LX0 + 12u * MT_LX_N)         /* 343: past lane 16's */
#define MT_MFHR MT_LXE                          /* 343: the mix's FILTER HP RESO (appended; MT_MFR: its LP RESO) */
#define MT_RT0 (MT_MFHR + 1u)                   /* 344: lane 1 .. 16's RATE (appended; lanes this build has not: retired) */
#define MT_RTA (MT_RT0 + 16u)                   /* 360: ALL LANES' RATE */
#define MT_RTM (MT_RTA + 1u)                    /* 361: the MASTER RATE */
#define MT_N (MT_RTM + 1u)                      /* 362: TARGET 0 (none) .. 361 */
#define MT_N7 140u                              /* the list a 7-bit NRPN's TARGET spans (params.c p_scale7): the one of
                                                 * before the appended, so a controller's values pick what they did */
typedef char mt_n_fixed[MT_N == 362u && MT_RT0 == 344u && MT_LX0 == 199u && MT_N7 == MT_CP0 && MT_N7 == 140u ? 1 : -1];   /* (a scene
                                                 * stores the number: append only) */
#define MV_FOL0 32u                             /* scope 6 (P_ENV): FOLLOW n at 32 + n x 16 + its param */
#define MT_LDRV 12u                             /* a lane's targets 12 .. 14: its DRIVE once, the mix's now */
static const uint8_t MT_GRAIN[11] = {TX_GD_MIX, TX_GD_TIME, TX_GD_FEEDBACK, TX_GD_GRAINS, TX_GD_SIZE, TX_GD_SPRAY,
                                     TX_GD_PITCH, TX_GD_REVERSE, TX_GD_SPREAD, TX_GD_TONE, TX_GD_GRAIN};
static const uint8_t MT_REV[8] = {TX_RV_MIX, TX_RV_DECAY, TX_RV_TONE, TX_RV_PREDELAY, TX_RV_SIZE, TX_RV_MOD,
                                  TX_RV_LOWCUT, TX_RV_SHIMMER};

static TX_RTD tx_lfo_t mod_lfo[TX_LFO_N];
static tx_env_t mod_env[TX_ENV_N];
static tx_fol_t mod_fol[TX_FOL_N];
static int32_t m_lprev[TX_LFO_N];               /* (the LFOs' last values: an envelope's LFO n trigger) */
static uint8_t m_held[SC_N];                    /* notes held per lane (the envelopes' sustain) */
static struct { uint8_t src; uint16_t tgt; uint8_t depth, spread; } mslot[MOD_NS];   /* depth 0 .. 200: -100 .. +100 % */
static uint8_t mod_cc = 2;                      /* MOD CC (the CC source's number; 2: breath) */
static volatile int16_t mod_ext[ME_N];

typedef struct {
    uint16_t id;                                /* the param id (params.c) it is */
    uint8_t kind, lane, pid, grp, hi, inv;
    int16_t base;
    int8_t snd;                                 /* a card: the lane's sound it was resolved on (its family: fam); the */
    uint8_t fam;                                /* source engine plays many sounds, each its own cards */
    const tx_engine_t *eng;                     /* MK_ENG / MK_HOST: the engine it was resolved on */
} mt_t;
typedef struct { uint8_t nt, nr; mt_t t[MOD_NT]; tx_mod_rt_t r[MOD_NR]; } mbuf_t;
static TX_RTD mbuf_t mbuf[2];
static volatile uint8_t mcur;
static volatile uint32_t mgen;
/* the interrupt's */
static int16_t m_last[MOD_NT];
static volatile int16_t m_final[MOD_NT];
static TX_RTD volatile int32_t m_fq8[MOD_NT];          /* (HOW MANY: the final in Q8, for its hysteresis) */
static TX_RTD int32_t m_sum[MOD_NT];
static uint32_t m_seen, m_rot, m_ref;
static uint8_t m_lrate[TX_LFO_N], m_llev[TX_LFO_N], m_lmod;   /* the LFOs' RATE / LEVEL as modulated (m_lmod: by LFO) */
static uint8_t m_spv[MSP_N][8], m_spm[MSP_N];   /* the sources' other parameters as modulated (m_spm: bit p, param p) */
static uint32_t m_trig, m_rng = 0x2545F491u;
static volatile uint32_t mpos, mblk_n, mblk_ms;   /* the song position (1/96 quarter, Q8); the last block's count, ms */
static uint32_t mpos_frac;
static volatile uint32_t mpos_inc = 285u << 8;  /* its step a block, Q16 (120 BPM) */
static volatile int32_t mpos_nudge;
static volatile uint8_t mpos_snap, m_start;
static volatile uint32_t mpos_snap_v;
#define MPOS_W ((uint32_t)TX_POS_WRAP << 8)
/* RATE below x1 (rate.c): the laps the song position has made (the absolute tick count is laps x TX_POS_WRAP + mpos:
 * a slow lane's position is exact over any span, tx_rate_pos), and the ratio each LFO and envelope runs at (its one
 * lane's, when every route it has is on one lane; else the master's; rt_q's form, 0: x1); the envelopes' carry */
static volatile uint32_t mpos_laps, mpos_snap_l;
static volatile uint32_t m_lq[TX_LFO_N], m_eq[TX_ENV_N];
static uint32_t m_eacc[TX_ENV_N];
static uint32_t mpos_at(uint32_t q)             /* the song position at ratio q (the interrupt's) */
{
    tx_ratio_t r = rt_unpack(q);
    return q && r.num < r.den ? tx_rate_pos(r, mpos_laps, mpos, TX_POS_WRAP) : mpos;
}

/* ---- the interrupt */
static void mod_key_isr(uint32_t k, uint32_t vel)   /* a note on (a key, the generator, a lane's start: lanes.c) */
{
    m_trig |= 1u << MOD_LK(k);
#ifdef DINGHY_HOST
    gr_note_host(k);                            /* (groove.c: how near its pulse each note falls) */
#endif
    if (m_held[MOD_LK(k)] < 255u) m_held[MOD_LK(k)]++;
    mod_ext[ME_VEL] = (int16_t)(vel > 127u ? 32767 : vel * 258u);
    m_rng ^= m_rng << 13; m_rng ^= m_rng >> 17; m_rng ^= m_rng << 5;
    mod_ext[ME_RANDOM] = (int16_t)(m_rng >> 17);
}
static void mod_key_off_isr(uint32_t k)        /* a note off (lanes.c) */
{
    if (m_held[MOD_LK(k)]) m_held[MOD_LK(k)]--;
}
static void mod_lane_reset_isr(uint32_t k) { m_held[MOD_LK(k)] = 0; }   /* the lane's engine changed: its notes gone */
/* a source's modulated parameters into its p[] for its block, and back again (the same call twice: p keeps its own,
 * the value the panel shows and a scene keeps) */
static void mod_sp_swap(uint8_t *p, uint32_t s)
{
    uint32_t m = m_spm[s], j;
    for (j = 0; m; j++, m >>= 1)
        if (m & 1u) { uint8_t t = p[j]; p[j] = m_spv[s][j]; m_spv[s][j] = t; }
}
/* the envelopes and the followers, a block: their triggers and inputs (lanes.c's last block: ln.lpk, ln.lev) */
static void mod_env_block(uint32_t trig, uint32_t start)
{
    uint32_t i, k, held = 0;
    for (k = 0; k < 4u; k++) held |= (m_held[k] != 0) << k;
    for (i = 0; i < TX_ENV_N; i++) {
        tx_env_t *e = &mod_env[i];
        uint32_t t = e->p[TX_EP_TRIGGER], tg = 0, gate = 0;
        if (t == TX_ET_KEY) { tg = trig != 0; gate = held != 0; }
        else if (t < TX_ET_LANE1 + 4u) { tg = trig >> (t - TX_ET_LANE1) & 1u; gate = held >> (t - TX_ET_LANE1) & 1u; }
        else if (t < TX_ET_EV1 + 4u) tg = ln.lev[t - TX_ET_EV1] != 0;
        else if (t >= TX_ET_LFO1 && t < TX_ET_LFO1 + TX_LFO_N) tg = m_lprev[t - TX_ET_LFO1] < 0 && mod_lfo[t - TX_ET_LFO1].out >= 0;
        else if (t == TX_ET_START) tg = start;
        if (m_eq[i] && (m_eq[i] & 0xFFFFu) < m_eq[i] >> 16) {   /* RATE below x1: a step every den / num blocks (a
                                                 * trigger at once), each a block's; num | den << 16 */
            m_eacc[i] += m_eq[i] & 0xFFFFu;
            if (m_eacc[i] >= m_eq[i] >> 16) m_eacc[i] -= m_eq[i] >> 16;
            else if (!tg) { mod_ext[ME_ENV1 + i] = (int16_t)e->out; continue; }
        }
        mod_sp_swap(e->p, MSP_ENV0 + i);
        tx_env_block(e, tg, gate);
        mod_sp_swap(e->p, MSP_ENV0 + i);
        mod_ext[ME_ENV1 + i] = (int16_t)e->out;
    }
    for (i = 0; i < TX_LFO_N; i++) m_lprev[i] = mod_lfo[i].out;
    for (i = 0; i < TX_FOL_N; i++) {
        tx_fol_t *f = &mod_fol[i];
        uint32_t in = f->p[TX_FP_INPUT];
        int32_t x;
        if (in < TX_FI_RATE1) x = tx_fol_level_q15((uint32_t)ln.lpk[in - TX_FI_LEVEL1]);
        else if (in < TX_FI_MIX) x = tx_fol_rate_q15((uint32_t)ln.lev[in - TX_FI_RATE1] << 8);
        else if (in == TX_FI_MIX) x = tx_fol_level_q15((uint32_t)(ln.mix.raw_peak > 0 ? ln.mix.raw_peak : 0));
        else x = ln.fx.gd.act >= 16u ? 32767 : (int32_t)(ln.fx.gd.act * 32767u / 16u);   /* (16 grains: full scale, as
                                                         * before 30: the same follower up to 16) */
        mod_sp_swap(f->p, MSP_FOL0 + i);
        tx_fol_block(f, x);
        mod_sp_swap(f->p, MSP_FOL0 + i);
        mod_ext[ME_FOL1 + i] = (int16_t)f->out;
    }
}
static void mod_apply(const mt_t *t, uint32_t v)
{
    ln_ev_t ev = {0, t->lane, 0, 0, 0};
    uint32_t k = t->lane;
    if (t->kind == MK_ENG || t->kind == MK_HOST) {
        if (k >= LN_N || !ln.mix.e[k] || (t->eng && ln.mix.e[k] != t->eng)) return;   /* (the lane switched meanwhile) */
        ev.kind = t->kind == MK_ENG ? LN_EV_PARAM : LN_EV_HOST;
        ev.a = t->pid; ev.b = (uint8_t)(t->inv ? t->hi - v : v);
    } else if (t->kind == MK_PAN) { ev.kind = LN_EV_PAN; ev.a = (uint8_t)v; }
    else if (t->kind == MK_FX) {
        if (t->grp == LN_FX_PHONES && !v && t->base) v = 1u;   /* (BINAURAL AMOUNT: never through 0, the speakers' path,
                                                 * while its own value is the binaural pan) */
        ev.kind = LN_EV_FX; ev.a = t->grp; ev.b = t->pid; ev.c = (uint8_t)v;
    }
    else if (t->kind == MK_ACT) {
        if (k >= LN_N || !ln.mix.e[k]) return;
        if (ln.gen_on[k]) { ev.kind = LN_EV_GEN_PARAM; ev.a = TX_GEN_ACTIVITY; ev.b = (uint8_t)v; }
        else if (ln.int_id[k] >= 0) { ev.kind = LN_EV_PARAM; ev.a = (uint8_t)ln.int_id[k]; ev.b = (uint8_t)v; }
        else return;
    } else return;
    ln_event(&ev);
}
static void mod_block(void)
{
    const mbuf_t *b = &mbuf[mcur];
    uint32_t i, sent = 0, t, trig = m_trig, start = m_start;
    mblk_n++; mblk_ms = fm1_ms;
    {                                           /* the song position */
        uint32_t f = mpos_frac + mpos_inc, p = mpos + (f >> 8);
        mpos_frac = f & 255u;
        if (mpos_snap) { p = mpos_snap_v; mpos_laps = mpos_snap_l; mpos_snap = 0; }
        else if (mpos_nudge) { p += (uint32_t)mpos_nudge; mpos_nudge = 0; }
        if ((int32_t)p < 0) { p += MPOS_W; mpos_laps--; }
        while (p >= MPOS_W) { p -= MPOS_W; mpos_laps++; }
        mpos = p;
    }
    m_trig = 0; m_start = 0;
    for (i = 0; i < TX_LFO_N; i++) {            /* the LFOs: their triggers, then a block */
        tx_lfo_t *l = &mod_lfo[i];
        uint32_t m = l->p[TX_LP_MODE];
        mod_sp_swap(l->p, MSP_LFO0 + i);
        if ((trig && (m == TX_LM_KEY || m == TX_LM_ONESHOT)) || (m >= TX_LM_LANE1 && m <= TX_LM_LANE4 && trig >> (m - TX_LM_LANE1) & 1u) ||
            (start && l->p[TX_LP_RESTART])) tx_lfo_restart(l);
        tx_lfo_block(l, m_lmod >> i & 1u ? m_lrate[i] : l->p[TX_LP_RATE], m_lmod >> (i + 8u) & 1u ? m_llev[i] : l->p[TX_LP_LEVEL],
                     m_lq[i] ? mpos_at(m_lq[i]) : mpos);   /* (synced: at its lane's RATE below x1) */
        mod_sp_swap(l->p, MSP_LFO0 + i);
    }
    mod_env_block(trig, start);
    if (mgen != m_seen) {
        m_seen = mgen; for (t = 0; t < MOD_NT; t++) m_last[t] = -1;
        m_lmod = 0; gr_amt_on = 0;
        for (t = 0; t < MSP_N; t++) m_spm[t] = 0;
    }
    if (!b->nt) return;
    for (t = 0; t < b->nt; t++) m_sum[t] = 0;
    tx_mod_sum(b->r, b->nr, mod_lfo, (const int16_t *)mod_ext, m_sum);
    for (t = 0; t < b->nt; t++) {
        const mt_t *d = &b->t[t];
        int32_t q = ((int32_t)d->base << 8) + m_sum[t], v;
        if (q < 0) q = 0;
        if (q > (int32_t)d->hi << 8) q = (int32_t)d->hi << 8;
        v = (q + 128) >> 8;
        if (v > d->hi) v = d->hi;
        m_fq8[t] = q; m_final[t] = (int16_t)v;
        if (d->kind == MK_LRATE) { m_lrate[d->lane] = (uint8_t)v; m_lmod |= 1u << d->lane; }
        else if (d->kind == MK_LLEVEL) { m_llev[d->lane] = (uint8_t)v; m_lmod |= 1u << (d->lane + 8u); }
        else if (d->kind == MK_GRV) { gr_amt_mod = (uint8_t)v; gr_amt_on = 1; }   /* (groove.c reads it this block) */
        else if (d->kind == MK_SRCP) { m_spv[d->lane][d->pid & 7u] = (uint8_t)v; m_spm[d->lane] |= (uint8_t)(1u << (d->pid & 7u)); }
    }
    for (i = 0; i < b->nt && sent < MOD_SENDS; i++) {   /* the changed ones, in rotation */
        t = (m_rot + i) % b->nt;
        if (b->t[t].kind >= MK_COUNT || m_final[t] == m_last[t]) continue;
        mod_apply(&b->t[t], (uint32_t)m_final[t]);
        m_last[t] = m_final[t];
        sent++;
    }
    m_rot = (m_rot + 1u) % b->nt;
    t = m_ref++ % b->nt;                        /* one refreshed (a value the panel sent meanwhile: put back) */
    if (b->t[t].kind < MK_COUNT && m_last[t] >= 0) mod_apply(&b->t[t], (uint32_t)m_last[t]);
}

/* ---- the targets' list (TARGET 1 .. MT_N - 1) */
static uint32_t mod_tgt_drv(uint32_t T)         /* the mix's DRIVE parameter T is (TX_DR_NP: not one) */
{
    if (T >= MT_DRV0 && T < MT_MF0) return T - MT_DRV0;
    if (T && T < MT_GRAIN0 && (T - 1u) % MT_LANE_N >= MT_LDRV && (T - 1u) % MT_LANE_N < MT_LDRV + 3u)
        return (T - 1u) % MT_LANE_N - MT_LDRV;   /* (TX_DR_AMOUNT TONE MIX: 0 1 2) */
    return TX_DR_NP;
}
/* a lane's FILTER FREQ / RESO / LFO / RATE (15 .. 18): retired, dropped; so is a lane this build has not (lanes 5 .. 16
 * on the FM-1): skipped when turned, a scene's route onto it dropped */
static int mod_tgt_retired(uint32_t T)
{
    if (T >= MT_LX0 && T < MT_LXE) return 4u + (T - MT_LX0) / MT_LX_N >= SC_N;
    if (T >= MT_RT0 && T < MT_RTA) return T - MT_RT0 >= SC_N;
    return T && T < MT_GRAIN0 && (T - 1u) % MT_LANE_N >= 15u;
}
static uint32_t mod_tgt_lanes(uint32_t T)       /* 0..3, 4 ALL, 5 none (a global), 6 .. 17 lane 5 .. 16 (its index + 2) */
{
    if (T >= MT_LX0 && T < MT_LXE) return 6u + (T - MT_LX0) / MT_LX_N;
    if (T >= MT_RT0 && T < MT_RTA) return T - MT_RT0 < 4u ? T - MT_RT0 : T - MT_RT0 + 2u;
    if (T == MT_RTA) return 4u;
    return T && T < MT_GRAIN0 && mod_tgt_drv(T) == TX_DR_NP ? (T - 1u) / MT_LANE_N : 5u;
}
static int mod_tgt_one(uint32_t T)              /* the one lane T is on (0 .. 15), -1: ALL LANES or a global */
{
    uint32_t l = mod_tgt_lanes(T);
    return l < 4u ? (int)l : l >= 6u ? (int)l - 2 : -1;
}
static uint32_t mod_tgt_k(uint32_t T)           /* the lane to read T's param id on: its own, else lane 1 */
{
    int k = mod_tgt_one(T);
    return k < 0 ? 0u : (uint32_t)k;
}
static uint32_t mod_tgt_pid_x(uint32_t T)       /* the appended ones (MT_CP0 ..): the param id */
{
    uint32_t n, j;
    if (T == MT_MFHR) return PID(P_GLOBAL, PG_MFHR);
    if (T >= MT_LX0) {                          /* lane 5 .. 16's own */
        static const uint8_t J[4] = {PL_LEVEL, PL_PAN, PL_COUNT, PL_ACTIVE};
        n = 4u + (T - MT_LX0) / MT_LX_N; j = (T - MT_LX0) % MT_LX_N;
        if (n >= SC_N) return NOID_P;
        return PID(P_LS(n), j < 4u ? J[j] : PL_CARD0 + j - 4u);
    }
    if (T >= MT_FOL0) { n = (T - MT_FOL0) / 3u; j = (T - MT_FOL0) % 3u; return PID(P_ENV, MV_FOL0 + n * 16u + TX_FP_ATTACK + j); }
    if (T >= MT_ENV0) { n = (T - MT_ENV0) / 6u; j = (T - MT_ENV0) % 6u; return PID(P_ENV, n * 16u + TX_EP_ATTACK + j); }
    if (T >= MT_LFX0) { n = (T - MT_LFX0) / 4u; j = (T - MT_LFX0) % 4u; return PID(P_LFO, n * 16u + TX_LP_PHASE + j); }
    if (T == MT_BIN) return PID(P_GLOBAL, PG_BINAMT);
    if (T == MT_MSW) return PID(P_GLOBAL, PG_MS0 + TX_MS_WIDTH);
    if (T == MT_MFR) return PID(P_GLOBAL, PG_MF0 + TX_MF_RESO);
    if (T == MT_GMR) return PID(P_GLOBAL, PG_GD(TX_GD_MODRATE));
    return PID(P_GLOBAL, PG_COMP0 + TX_CP_THR + (T - MT_CP0));   /* (THR ATTACK REL RATIO MAKEUP) */
}
static uint32_t mod_tgt_pid(uint32_t T, uint32_t k)   /* the param id it is on lane k */
{
    if (!T || T >= MT_N || mod_tgt_retired(T)) return NOID_P;
    if (T >= MT_RT0) return T == MT_RTM ? PID(P_GLOBAL, PG_RATE) : PID(P_LS(T == MT_RTA ? k : T - MT_RT0), PL_RATE);
    if (T >= MT_CP0) return mod_tgt_pid_x(T);
    if (mod_tgt_drv(T) < TX_DR_NP) return PID(P_GLOBAL, PG_DRIVE0 + mod_tgt_drv(T));
    if (T == MT_GMOD) return PID(P_GLOBAL, PG_GD(TX_GD_MOD));
    if (T == MT_GRV) return PID(P_GLOBAL, PG_GRV0);
    if (T >= MT_MS0) return PID(P_GLOBAL, PG_MS0 + (T == MT_MS0 ? TX_MS_MID : TX_MS_SIDE));
    if (T >= MT_MF0) return PID(P_GLOBAL, PG_MF0 + (T - MT_MF0));   /* (TX_MF_LOW, TX_MF_HIGH) */
    if (T < MT_GRAIN0) {
        static const uint8_t J[MT_LANE_N] = {PL_LEVEL, PL_PAN, PL_COUNT, PL_ACTIVE, PL_CARD0, PL_CARD0 + 1, PL_CARD0 + 2,
            PL_CARD0 + 3, PL_CARD0 + 4, PL_CARD0 + 5, PL_CARD0 + 6, PL_CARD0 + 7, 0, 0, 0,   /* (12 .. 14: mod_tgt_drv) */
            0, 0, 0, 0};                        /* (15 .. 18: retired, mod_tgt_retired) */
        return PID(P_LS(k), J[(T - 1u) % MT_LANE_N]);
    }
    if (T < MT_REV0) return PID(P_GLOBAL, PG_GRAIN0 + MT_GRAIN[T - MT_GRAIN0]);
    if (T < MT_LFO0) return PID(P_GLOBAL, PG_REVERB0 + MT_REV[T - MT_REV0]);
    return PID(P_LFO, ((T - MT_LFO0) / 2u) * 16u + ((T - MT_LFO0) & 1u ? TX_LP_LEVEL : TX_LP_RATE));
}
/* "L2 SIZE", "ALL LEVEL", "GRAIN MIX", "REV DECAY", "LFO3 RATE", "DRV AMOUNT" */
static void mod_tgt_text(uint32_t T, char *s)
{
    uint32_t sc_ = mod_tgt_lanes(T), k = mod_tgt_one(T) >= 0 ? (uint32_t)mod_tgt_one(T) : sc.sel;
    s[0] = 0;
    if (!T || T >= MT_N || mod_tgt_retired(T)) { p_strcpy(s, "NONE", 5); return; }
    if (T >= MT_RT0) {                          /* "L2 RATE", "L12 RATE", "ALL RATE", "MASTER RATE" */
        char n[4] = {0, 0, 0, 0};
        if (T == MT_RTM) { p_strcpy(s, "MASTER RATE", 23); return; }
        if (T == MT_RTA) { p_strcpy(s, "ALL RATE", 23); return; }
        k = T - MT_RT0;
        if (k >= 9u) { n[0] = '1'; n[1] = (char)('0' + k - 9u); } else n[0] = (char)('1' + k);
        s[0] = 'L'; s[1] = 0; p_cat(s, n, 23); p_cat(s, " RATE", 23);
        return;
    }
    if ((T >= MT_CP0 && T < MT_LX0) || T == MT_MFHR) {   /* the appended globals: "COMP THR", "LFO3 PHASE", "FOL1 GAIN" */
        uint32_t id = mod_tgt_pid_x(T);
        char n[2] = {0, 0};
        if (T == MT_BIN) { p_strcpy(s, "BINAURAL AMT", 23); return; }
        if (T == MT_MFHR) { p_strcpy(s, "FLT ", 6); p_cat(s, p_lab(id), 23); return; }   /* (appended after lane 16's) */
        if (T >= MT_FOL0) { n[0] = (char)('1' + (T - MT_FOL0) / 3u); p_strcpy(s, "FOL", 3); p_cat(s, n, 23); p_cat(s, " ", 23); }
        else if (T >= MT_ENV0) { n[0] = (char)('1' + (T - MT_ENV0) / 6u); p_strcpy(s, "ENV", 3); p_cat(s, n, 23); p_cat(s, " ", 23); }
        else if (T >= MT_LFX0) { n[0] = (char)('1' + (T - MT_LFX0) / 4u); p_strcpy(s, "LFO", 3); p_cat(s, n, 23); p_cat(s, " ", 23); }
        else p_strcpy(s, T == MT_MSW ? "M/S " : T == MT_MFR ? "FLT " : T == MT_GMR ? "GRAIN " : "COMP ", 6);
        p_cat(s, P_MODS(P_SCOPE(id)) ? mod_lab(id) : p_lab(id), 23);
        return;
    }
    if (T >= MT_LX0) {                          /* lane 5 .. 16's own: "L12 LEVEL", "L5 DIST" */
        uint32_t j = (T - MT_LX0) % MT_LX_N;
        char n[4] = {0, 0, 0, 0};
        s[0] = 'L'; s[1] = 0;
        if (k >= 9u) { n[0] = '1'; n[1] = (char)('0' + k - 9u); } else n[0] = (char)('1' + k);
        p_cat(s, n, 23); p_cat(s, " ", 23);
        if (j >= 4u && !p_valid(mod_tgt_pid(T, k))) { char c[3] = {'C', (char)('1' + j - 4u), 0}; p_cat(s, c, 23); return; }
        p_cat(s, p_lab(mod_tgt_pid(T, k)), 23);
        return;
    }
    if (mod_tgt_drv(T) < TX_DR_NP) { p_strcpy(s, "DRV ", 4); p_cat(s, p_lab(mod_tgt_pid(T, 0)), 23); return; }
    if (T == MT_GMOD) { p_strcpy(s, "GRAIN ", 6); p_cat(s, p_lab(mod_tgt_pid(T, 0)), 23); return; }
    if (T == MT_GRV) { p_strcpy(s, "GROOVE AMOUNT", 23); return; }
    if (T >= MT_MS0) { p_strcpy(s, "M/S ", 4); p_cat(s, p_lab(mod_tgt_pid(T, 0)), 23); return; }
    if (T >= MT_MF0) { p_strcpy(s, "FLT ", 4); p_cat(s, p_lab(mod_tgt_pid(T, 0)), 23); return; }
    if (sc_ < 4u) { s[0] = 'L'; s[1] = (char)('1' + sc_); s[2] = ' '; s[3] = 0; }
    else if (sc_ == 4u) p_strcpy(s, "ALL ", 4);
    else if (T < MT_REV0) p_strcpy(s, "GRAIN ", 6);
    else if (T < MT_LFO0) p_strcpy(s, "REV ", 4);
    else { p_strcpy(s, "LFO", 3); { char n[2] = {(char)('1' + (T - MT_LFO0) / 2u), 0}; p_cat(s, n, 23); } p_cat(s, " ", 23); }
    if (T < MT_GRAIN0) {
        uint32_t j = (T - 1u) % MT_LANE_N;
        if (j >= 4u && j < 12u && !p_valid(mod_tgt_pid(T, k))) { char c[4] = {'C', (char)('1' + j - 4u), 0, 0}; p_cat(s, c, 23); return; }
    }
    p_cat(s, p_lab(mod_tgt_pid(T, k)), 23);
}
/* the TARGET index of a param id (0: not a target) */
static uint32_t mod_tgt_of(uint32_t id)
{
    uint32_t T, k = P_IS_LANE(P_SCOPE(id)) ? P_LANE_OF(P_SCOPE(id)) : 0u;
    for (T = 1; T < MT_N; T++) {
        uint32_t l = mod_tgt_lanes(T);
        if (l == 4u || (mod_tgt_one(T) >= 0 && (uint32_t)mod_tgt_one(T) != k)) continue;   /* (a lane's target: that
                                                 * lane's, not lane 1's) */
        if (T < MT_GRAIN0 && mod_tgt_drv(T) < TX_DR_NP) continue;   /* (the old lane DRIVE's: the appended ones) */
        if (mod_tgt_pid(T, k) == id) return T;
    }
    return 0;
}

/* ---- the routes (main loop) */
static uint8_t m_cbase[SC_N], m_cb_ok[SC_N], m_capplied[SC_N];   /* HOW MANY: the user's value, the one set by mod */
static uint32_t m_ct[SC_N], m_rt_t[SC_N + 1u];   /* (m_rt_t: a RATE route's last step, lane k's; SC_N the master's) */
static int mod_concrete_x(uint32_t T, uint32_t id, mt_t *o)   /* an appended global (MT_CP0 .. MT_LX0 - 1, MT_MFHR) */
{
    uint32_t i = P_IDX(id);
    o->lane = 0;
    if (T >= MT_LFX0 && T < MT_LX0) {           /* an LFO's, ENV's or FOLLOW's parameter: the interrupt runs it so */
        uint32_t n, j;
        const uint8_t *p;
        if (T >= MT_FOL0) { n = (T - MT_FOL0) / 3u; j = TX_FP_ATTACK + (T - MT_FOL0) % 3u; o->lane = (uint8_t)(MSP_FOL0 + n); p = mod_fol[n].p; o->hi = (uint8_t)tx_fol_params[j].max; }
        else if (T >= MT_ENV0) { n = (T - MT_ENV0) / 6u; j = TX_EP_ATTACK + (T - MT_ENV0) % 6u; o->lane = (uint8_t)(MSP_ENV0 + n); p = mod_env[n].p; o->hi = (uint8_t)tx_env_params[j].max; }
        else { n = (T - MT_LFX0) / 4u; j = TX_LP_PHASE + (T - MT_LFX0) % 4u; o->lane = (uint8_t)(MSP_LFO0 + n); p = mod_lfo[n].p; o->hi = (uint8_t)tx_lfo_params[j].max; }
        o->kind = MK_SRCP; o->pid = (uint8_t)j; o->base = p[j];
        return 1;
    }
    o->kind = MK_FX;
    if (T == MT_BIN) { o->grp = LN_FX_PHONES; o->pid = 1; o->hi = 100; o->base = p_binamt; return 1; }   /* (lanes.c: b 1) */
    o->hi = (uint8_t)p_hi(id); o->base = (int16_t)pv_glob[i];
    if (T == MT_MSW) { o->grp = LN_FX_MS; o->pid = (uint8_t)(i - PG_MS0); }
    else if (T == MT_MFR || T == MT_MFHR) { o->grp = LN_FX_DRIVE; o->pid = (uint8_t)(TX_FX_MF_ID + PG_MFE(i)); }   /* (the mix's first
                                                 * stage: the DRIVE, then the FILTER) */
    else if (T == MT_GMR) { o->grp = LN_FX_GRAIN; o->pid = (uint8_t)PG_GDE(i); }
    else { o->grp = LN_FX_COMP; o->pid = (uint8_t)(i - PG_COMP0); }
    return 1;
}
static int mod_concrete(uint32_t T, uint32_t k, mt_t *o)   /* target T on lane k: 1 if it can be set now */
{
    uint32_t id = mod_tgt_pid(T, k), i = P_IDX(id);
    o->id = (uint16_t)id; o->lane = (uint8_t)k; o->inv = 0; o->eng = 0; o->grp = 0; o->pid = 0; o->snd = -1; o->fam = 0;
    if (id == NOID_P) return 0;
    if (T >= MT_RT0) {                          /* a lane's RATE, the MASTER RATE: steps, the route's at the nearest
                                                 * (the main loop sets it, mod_poll) */
        o->kind = MK_RATE; o->hi = TX_RATE_N - 1u;
        if (T == MT_RTM) { o->lane = SC_N; o->base = rt_master; return 1; }
        if (k >= SC_N) return 0;
        o->base = rt_lane[k];
        return 1;
    }
    if ((T >= MT_CP0 && T < MT_LX0) || T == MT_MFHR) return mod_concrete_x(T, id, o);
    if (T >= MT_LX0) goto lane;                 /* (lane 5 .. 16's own: k is that lane, mod_routes) */
    if (mod_tgt_drv(T) < TX_DR_NP) {            /* the mix's DRIVE */
        o->kind = MK_FX; o->lane = 0; o->grp = LN_FX_DRIVE; o->pid = (uint8_t)mod_tgt_drv(T);
        o->hi = (uint8_t)p_hi(id); o->base = (int16_t)pv_glob[i];
        return 1;
    }
    if (T == MT_GMOD) {                         /* the GRAIN delay's MOD */
        o->kind = MK_FX; o->lane = 0; o->grp = LN_FX_GRAIN; o->pid = TX_GD_MOD;
        o->hi = (uint8_t)p_hi(id); o->base = (int16_t)pv_glob[i];
        return 1;
    }
    if (T == MT_GRV) {                          /* GROOVE AMOUNT (the interrupt sets groove.c's gr_amt_mod) */
        o->kind = MK_GRV; o->lane = 0; o->hi = 127; o->base = gr_amount;
        return 1;
    }
    if (T >= MT_MS0) {                          /* the M/S's MID, SIDE (the mix's last effect) */
        o->kind = MK_FX; o->lane = 0; o->grp = LN_FX_MS; o->pid = (uint8_t)(i - PG_MS0);
        o->hi = (uint8_t)p_hi(id); o->base = (int16_t)pv_glob[i];
        return 1;
    }
    if (T >= MT_MF0) {                          /* the mix's FILTER (the DRIVE's group: the mix's first stage) */
        o->kind = MK_FX; o->lane = 0; o->grp = LN_FX_DRIVE; o->pid = (uint8_t)(TX_FX_MF_ID + T - MT_MF0);
        o->hi = (uint8_t)p_hi(id); o->base = (int16_t)pv_glob[i];
        return 1;
    }
    if (T >= MT_LFO0) {
        uint32_t n = (T - MT_LFO0) / 2u;
        o->kind = (T - MT_LFO0) & 1u ? MK_LLEVEL : MK_LRATE; o->lane = (uint8_t)n; o->hi = 127;
        o->base = mod_lfo[n].p[o->kind == MK_LRATE ? TX_LP_RATE : TX_LP_LEVEL];
        return 1;
    }
    if (T >= MT_GRAIN0) {
        o->kind = MK_FX; o->lane = 0;
        o->grp = T < MT_REV0 ? LN_FX_GRAIN : LN_FX_REVERB;
        o->pid = (uint8_t)(T < MT_REV0 ? i - PG_GRAIN0 : i - PG_REVERB0);
        o->hi = (uint8_t)p_hi(id); o->base = (int16_t)pv_glob[i];
        return 1;
    }
lane:
    if (k >= SC_N || sc.snd[k] < 0 || !sc.eng[k]) return 0;
    if (i == PL_LEVEL) { o->kind = MK_ENG; o->pid = TX_PID_LEVEL; o->hi = 127; o->base = (int16_t)sc_vol_of(k); return 1; }
    if (i == PL_PAN) { o->kind = MK_PAN; o->hi = 127; o->base = sc.pan[k]; return 1; }
    if (i == PL_COUNT) {
        if (!sc.run[k]) return 0;
        if (!m_cb_ok[k]) { m_cbase[k] = (uint8_t)sc_cnt_of(k); m_capplied[k] = m_cbase[k]; m_cb_ok[k] = 1; }
        o->kind = MK_COUNT; o->hi = LS_NCNT - 1u; o->base = m_cbase[k];
        return 1;
    }
    if (i == PL_ACTIVE) {
        if (!sc.run[k]) return 0;
        o->kind = MK_ACT; o->hi = 127; o->base = (int16_t)sc_act_val(sc.step[k]);
        return 1;
    }
    if (i >= PL_CARD0 && i < PL_CARD0 + SCD_MAX) {
        p_cards_t *c = p_cards(k);
        uint32_t j = i - PL_CARD0;
        if (j >= c->n || sc_eq(c->lab[j], "TYPE") || sc_eq(c->lab[j], "PRESET")) return 0;
        if (c->cv[j] == 0xFF) c->cv[j] = (uint8_t)p_card_get(k, j);   /* (the value now is the base from here on) */
        o->kind = c->kind[j] & CK_HOST ? MK_HOST : MK_ENG; o->pid = c->id[j]; o->hi = c->hi[j];
        o->inv = (uint8_t)((c->kind[j] & CK_INV) != 0); o->base = c->cv[j]; o->eng = sc.eng[k];
        o->snd = c->snd; o->fam = c->fam;
        return 1;
    }
    return 0;
}
/* a card target without routes: its base back. Another engine on the lane since: nothing (it started at its own).
 * The same engine playing another sound (the source plays many, a scene load switches between them): not the old
 * sound's base, the card of the sound now gets its own value (as set, else its default), unless a route holds it */
static void mod_card_back(const mt_t *t, uint32_t k, uint32_t j)
{
    p_cards_t *c;
    if (sc.eng[k] != t->eng) return;
    c = p_cards(k);
    if (c->snd == t->snd && c->fam == t->fam) { p_card_set(k, j, (uint32_t)t->base); return; }
    if (j >= c->n) return;
    if (c->cv[j] != 0xFF) { p_card_set(k, j, c->cv[j]); return; }
    if (mod_holds(PID(P_LS(k), PL_CARD0 + j))) return;
    if (c->kind[j] & CK_HOST) ln_host(k, c->id[j], 0, 1);   /* (released: the source's curves again) */
    else ln_param(k, c->id[j], c->kind[j] & CK_INV ? c->hi[j] - c->def[j] : c->def[j]);
}
static void mod_restore(const mt_t *t)          /* a target without routes: its base value back */
{
    uint32_t k = t->lane, i = P_IDX(t->id);
    switch (t->kind) {
    case MK_ENG:
        if (t->pid == TX_PID_LEVEL) { sc.a_level[k] = -1; sc_sync(k); break; }
        if (i >= PL_CARD0) mod_card_back(t, k, i - PL_CARD0);
        break;
    case MK_HOST: mod_card_back(t, k, i - PL_CARD0); break;
    case MK_PAN: sc.a_pan[k] = 0xFF; sc_sync(k); break;
    case MK_FX: ln_fx(t->grp, k, t->pid, (uint32_t)t->base); break;
    case MK_ACT: sc.a_act[k] = -1; sc_sync(k); break;
    case MK_COUNT: if (sc_cnt_of(k) == m_capplied[k]) sc_count(k, m_cbase[k]); m_cb_ok[k] = 0; break;
    case MK_RATE: rt_mod(k, RT_NOMOD); break;
    }
}
static int mt_same(const mt_t *a, const mt_t *b) { return a->kind == b->kind && a->lane == b->lane && a->pid == b->pid && a->grp == b->grp && a->id == b->id; }
static void mod_routes(void)
{
    mbuf_t *nb = &mbuf[mcur ^ 1u];
    const mbuf_t *ob = &mbuf[mcur];
    uint32_t s, k, t;
    nb->nt = nb->nr = 0;
    for (s = 0; s < MOD_NS; s++) {
        uint32_t src = mslot[s].src, T = mslot[s].tgt, ln_ = mod_tgt_lanes(T), k0, k1;
        if (!src || src >= MS_N || !T || T >= MT_N || mslot[s].depth == 100u) continue;
        k0 = mod_tgt_k(T); k1 = mod_tgt_one(T) >= 0 ? k0 : ln_ == 4u ? SC_N - 1u : 0u;
        for (k = k0; k <= k1; k++) {
            mt_t c;
            tx_mod_rt_t *r;
            if (!mod_concrete(T, k, &c) || nb->nr >= MOD_NR) continue;
            for (t = 0; t < nb->nt && !mt_same(&nb->t[t], &c); t++) {}
            if (t == nb->nt) { if (nb->nt >= MOD_NT) continue; nb->t[nb->nt++] = c; }
            r = &nb->r[nb->nr++];
            r->depth = (int16_t)(((int32_t)mslot[s].depth - 100) * 32767 / 100);
            r->t = (uint8_t)t; r->hi = c.hi;
            r->lag = (uint8_t)(ln_ == 4u ? k * mslot[s].spread * 64u / 127u : 0u);   /* (8 ring steps = 90 degrees) */
            if (src <= TX_LFO_N) r->src = (uint8_t)(src - MS_LFO1);
            else if (src == MS_ACTIVE) r->src = (uint8_t)(TX_LFO_N + ME_ACT1 + (ln_ != 5u ? k : sc.sel));
            else if (src >= MS_ENV1) r->src = (uint8_t)(TX_LFO_N + ME_ENV1 + (src - MS_ENV1));   /* (ENV, FOLLOW) */
            else r->src = (uint8_t)(TX_LFO_N + (src == MS_VEL ? ME_VEL : src == MS_MODW ? ME_MODW : src == MS_AT ? ME_AT :
                                                 src == MS_CC ? ME_CC : src == MS_RANDOM ? ME_RANDOM : ME_CONST));
        }
    }
    {                                           /* the same as the interrupt's: nothing to do */
        int same = nb->nt == ob->nt && nb->nr == ob->nr;
        for (t = 0; same && t < nb->nt; t++) same = mt_same(&nb->t[t], &ob->t[t]) && nb->t[t].base == ob->t[t].base && nb->t[t].hi == ob->t[t].hi && nb->t[t].eng == ob->t[t].eng && nb->t[t].inv == ob->t[t].inv && nb->t[t].snd == ob->t[t].snd && nb->t[t].fam == ob->t[t].fam;
        for (t = 0; same && t < nb->nr; t++) same = nb->r[t].depth == ob->r[t].depth && nb->r[t].src == ob->r[t].src && nb->r[t].t == ob->r[t].t && nb->r[t].lag == ob->r[t].lag && nb->r[t].hi == ob->r[t].hi;
        if (same) return;
    }
    mcur ^= 1u;                                 /* (the interrupt takes it at its next block) */
    mgen++;
    for (t = 0; t < ob->nt; t++) {              /* the targets that lost every route: their base back */
        uint32_t u;
        for (u = 0; u < nb->nt && !mt_same(&nb->t[u], &ob->t[t]); u++) {}
        if (u == nb->nt) mod_restore(&ob->t[t]);
    }
}
/* the target holding param id now (-1: none) */
static int mod_t_of(uint32_t id)
{
    const mbuf_t *b = &mbuf[mcur];
    uint32_t t;
    for (t = 0; t < b->nt; t++) if (b->t[t].id == id && b->t[t].kind < MK_LRATE) return (int)t;
    for (t = 0; t < b->nt; t++) if (b->t[t].id == id) return (int)t;
    return -1;
}
static int mod_holds(uint32_t id) { return mod_t_of(id) >= 0; }   /* (params.c: the base only; the interrupt sets it) */
static int mod_live(uint32_t id, int32_t *v)    /* a modulated param's value now */
{
    int t = mod_t_of(id);
    if (t < 0) return 0;
    *v = m_final[t];
    return 1;
}

/* the song position against the tempo's beats (tempo.c: beat_t0 at pulse beat_k0, beat_ms a beat): a snap over half
 * a beat off, else 1/8 of the error a pass */
static uint32_t m_blk_seen, m_run_was;
static void mod_pos_poll(void)
{
    uint32_t n = mblk_n, ms, el, bm = beat_ms ? beat_ms : 500u, want, p;
    int32_t err;
    uint32_t inc = 1610612736u / (beat_smp ? beat_smp : 22050u);   /* 96 x 256 x 256 x 256 / beat_smp: Q16 a block */
    if (inc != mpos_inc) mpos_inc = inc;
    if (tm_running() && !m_run_was) m_start = 1;   /* START: the LFOs with RESTART ON START */
    m_run_was = (uint32_t)tm_running();
    if (n == m_blk_seen) return;
    m_blk_seen = n;
    ms = mblk_ms; p = mpos;
    el = ms - beat_t0;
    if ((int32_t)el < 0) el = 0;
    {
        uint32_t t0 = (beat_k0 * 4u) % TX_POS_WRAP + (el / bm % 768u) * 96u;   /* (the laps: as the ticks, RATE) */
        mpos_snap_l = (beat_k0 * 4u) / TX_POS_WRAP + t0 / TX_POS_WRAP;
        want = t0 % TX_POS_WRAP;
    }
    want = (want << 8) + (el % bm) * 24576u / bm;
    if (want >= MPOS_W) { want -= MPOS_W; mpos_snap_l++; }
    err = (int32_t)(want - p);
    if (err > (int32_t)(MPOS_W / 2u)) err -= (int32_t)MPOS_W;
    if (err < -(int32_t)(MPOS_W / 2u)) err += (int32_t)MPOS_W;
    if (gr_rephase || err > (96 << 7) || err < -(96 << 7)) { mpos_snap_v = want; mpos_snap = 1; gr_rephase = 0; }   /* (bar 1
                                                 * anew, tempo.c: the position snaps there, not glides) */
    else if (!mpos_nudge) mpos_nudge = err / 8;
}
/* each LFO's and envelope's RATE: the lane all its routes are on, or the master (none, several lanes, the effects) */
static void mod_rate_poll(void)
{
    uint32_t i, s;
    for (i = 0; i < TX_LFO_N + TX_ENV_N; i++) {
        uint32_t src = i < TX_LFO_N ? MS_LFO1 + i : MS_ENV1 + i - TX_LFO_N, q;
        int one = -2;
        for (s = 0; s < MOD_NS; s++) {
            int o;
            if (mslot[s].src != src || !mslot[s].tgt || mslot[s].tgt >= MT_N) continue;
            o = mod_tgt_one(mslot[s].tgt);
            one = o < 0 || (one != -2 && one != o) ? -1 : o;
            if (one == -1) break;
        }
        q = one >= 0 && (uint32_t)one < SC_N ? rt_q[one] : rt_qm;
        if (i < TX_LFO_N) { if (m_lq[i] != q) m_lq[i] = q; }
        else if (m_eq[i - TX_LFO_N] != q) m_eq[i - TX_LFO_N] = q;
    }
}
static void mod_poll(void)
{
    uint32_t k, t;
    const mbuf_t *b;
    for (k = 0; k < SC_N; k++) mod_ext[ME_ACT1 + k] = (int16_t)(sc.run[k] ? sc_act_val(sc.step[k]) * 258u : 0u);
    mod_pos_poll();
    mod_rate_poll();
    for (k = 0; k < SC_N; k++)                  /* HOW MANY changed by hand under a route: the new base */
        if (m_cb_ok[k] && sc_cnt_of(k) != m_capplied[k]) { m_cbase[k] = (uint8_t)sc_cnt_of(k); m_capplied[k] = m_cbase[k]; }
    mod_routes();
    b = &mbuf[mcur];
    for (t = 0; t < b->nt; t++) {               /* HOW MANY: through the lane model, every 250 ms at most */
        const mt_t *d = &b->t[t];
        int32_t q, cur;
        if (d->kind == MK_RATE) {               /* RATE: the nearest step, with a third of a step of hysteresis, every
                                                 * 40 ms at most (once the interrupt has the routes: m_fq8 is theirs) */
            k = d->lane;
            if (m_seen != mgen || fm1_ms - m_rt_t[k] < 40u) continue;
            q = m_fq8[t]; cur = (int32_t)(k < SC_N ? rt_lnow(k) : rt_mnow());
            if (q > (cur << 8) - 170 && q < (cur << 8) + 170) continue;
            m_rt_t[k] = fm1_ms;
            rt_mod(k, (uint32_t)((q + 128) >> 8));
            continue;
        }
        if (d->kind != MK_COUNT) continue;
        k = d->lane;
        q = m_fq8[t]; cur = (int32_t)sc_cnt_of(k);
        if (q > (cur << 8) - 192 && q < (cur << 8) + 192) continue;   /* (most of a step of hysteresis) */
        if (fm1_ms - m_ct[k] < 250u || !sc.run[k]) continue;
        cur = (q + 128) >> 8;
        if (cur < 1) cur = 1;                   /* (a route never stops the lane) */
        m_ct[k] = fm1_ms;
        if ((uint32_t)cur != sc_cnt_of(k)) { sc_count(k, (uint32_t)cur); m_capplied[k] = (uint8_t)sc_cnt_of(k); }
    }
}

/* ---- MIDI: the mod wheel, aftertouch, MOD CC (and its learn) */
static uint8_t mod_cc_learn;                    /* (ui.c: the MATRIX page with a CC slot) */
static uint32_t mod_cc_learned;                 /* (ui.c: the CC just learned + 1) */
static void mod_cc_in(uint32_t cc, uint32_t v)
{
    if (cc == 1u) mod_ext[ME_MODW] = (int16_t)(v * 258u);
    if (mod_cc_learn && cc != 1u && cc < 120u) { mod_cc = (uint8_t)cc; mod_cc_learn = 0; mod_cc_learned = cc + 1u; }
    if (cc == mod_cc) mod_ext[ME_CC] = (int16_t)(v * 258u);
}
static void mod_at(uint32_t v) { mod_ext[ME_AT] = (int16_t)((v > 127u ? 127u : v) * 258u); }

/* ---- the params (params.c: scope 5 the LFOs, n x 16 + param, 10 NOW and 11 ROUTES read only; scope 7 the matrix,
 * slot x 4 + SOURCE TARGET DEPTH SPREAD, 64 MOD CC) */
static const char *const N_LSHAPE[TX_LS_N] = {"SINE", "TRI", "SAW UP", "SAW DN", "SQUARE", "PULSE", "S&H", "SMOOTH",
                                              "DRIFT", "GUSTS", "CHAOS", "STEPS"};
static const char *const N_LMODE[TX_LM_N] = {"FREE", "KEY", "LANE 1", "LANE 2", "LANE 3", "LANE 4", "ONE-SHOT"};
static const char *const N_LSYNC[TX_LFO_NSYNC] = {"FREE", "1/32T", "1/32", "1/16T", "1/16", "1/16D", "1/8T", "1/8",
    "1/8D", "1/4T", "1/4", "1/4D", "1/2T", "1/2", "1/2D", "1/1T", "1 BAR", "1D", "2 BAR", "4 BAR", "8 BAR", "16 BAR",
    "32 BAR", "64 BAR"};
static const char *const N_MSRC[MS_N] = {"NONE", "LFO 1", "LFO 2", "LFO 3", "LFO 4", "LFO 5", "LFO 6", "LFO 7", "LFO 8",
                                         "VELOCITY", "MOD WHEEL", "AFTERTCH", "CC", "ACTIVE", "RANDOM", "CONSTANT",
                                         "ENV 1", "ENV 2", "FOLLOW 1", "FOLLOW 2"};
static const char *const N_ETRIG[TX_ET_N] = {"KEY", "LANE 1", "LANE 2", "LANE 3", "LANE 4", "EVENTS 1", "EVENTS 2",
    "EVENTS 3", "EVENTS 4", "RANDOM", "LFO 1", "LFO 2", "LFO 3", "LFO 4", "LFO 5", "LFO 6", "LFO 7", "LFO 8", "START"};
static const char *const N_FIN[TX_FI_N] = {"LEVEL 1", "LEVEL 2", "LEVEL 3", "LEVEL 4", "RATE 1", "RATE 2", "RATE 3",
                                           "RATE 4", "MIX", "GRAIN"};
/* scope 6 (P_ENV): ENV n (0..1) at n x 16 + its param (tx_env_params order); FOLLOW n at 32 + n x 16 + its param
 * (MV_FOL0: above, the targets' list reads it) */
static int mod_is_env(uint32_t i) { return i < MV_FOL0 && i / 16u < TX_ENV_N && i % 16u < TX_EP_N; }
static int mod_is_fol(uint32_t i) { return i >= MV_FOL0 && (i - MV_FOL0) / 16u < TX_FOL_N && (i - MV_FOL0) % 16u < TX_FP_N; }
enum { ML_NOW = TX_LP_N, ML_ROUTES, ML_N };
enum { MQ_SRC, MQ_TGT, MQ_DEPTH, MQ_SPREAD, MQ_N };
#define MQ_CC 64u
static int mod_valid(uint32_t id)
{
    uint32_t s = P_SCOPE(id), i = P_IDX(id);
    if (s == P_LFO) return i / 16u < TX_LFO_N && i % 16u < ML_N;
    if (s == P_MAT) return i < MOD_NS * MQ_N || i == MQ_CC;
    if (s == P_ENV) return mod_is_env(i) || mod_is_fol(i);
    return 0;
}
static const char *mod_lab(uint32_t id)
{
    static const char *const L[ML_N] = {"SHAPE", "RATE", "SYNC", "MODE", "PHASE", "WIDTH", "JITTER", "FADE", "RESTART",
                                        "LEVEL", "NOW", "ROUTES"};
    static const char *const Q[MQ_N] = {"SOURCE", "TARGET", "DEPTH", "SPREAD"};
    uint32_t i = P_IDX(id);
    if (P_SCOPE(id) == P_ENV) return mod_is_env(i) ? tx_env_params[i % 16u].name : tx_fol_params[(i - MV_FOL0) % 16u].name;
    if (P_SCOPE(id) == P_LFO) return L[i % 16u];
    return i == MQ_CC ? "MOD CC" : Q[i % MQ_N];
}
static int32_t mod_hi(uint32_t id)
{
    static const uint16_t Q[MQ_N] = {MS_N - 1u, MT_N - 1u, 200, 127};
    uint32_t i = P_IDX(id);
    if (P_SCOPE(id) == P_ENV) return mod_is_env(i) ? tx_env_params[i % 16u].max : mod_is_fol(i) ? tx_fol_params[(i - MV_FOL0) % 16u].max : 0;
    if (P_SCOPE(id) == P_LFO) return i % 16u < TX_LP_N ? tx_lfo_params[i % 16u].max : 0;
    return i == MQ_CC ? 119 : Q[i % MQ_N];
}
static int32_t mod_get(uint32_t id)
{
    uint32_t i = P_IDX(id);
    if (P_SCOPE(id) == P_ENV) return mod_is_env(i) ? mod_env[i / 16u].p[i % 16u] : mod_is_fol(i) ? mod_fol[(i - MV_FOL0) / 16u].p[(i - MV_FOL0) % 16u] : 0;
    if (P_SCOPE(id) == P_LFO) {
        const tx_lfo_t *l = &mod_lfo[(i / 16u) % TX_LFO_N];
        if (i % 16u == ML_NOW) return (l->out + 32768) >> 11;   /* (in 32 steps: the screen's redraws) */
        if (i % 16u == ML_ROUTES) {
            uint32_t s, n = 0;
            for (s = 0; s < MOD_NS; s++) n += mslot[s].src == MS_LFO1 + i / 16u && mslot[s].tgt;
            return (int32_t)n;
        }
        return l->p[i % 16u];
    }
    if (i == MQ_CC) return mod_cc;
    switch (i % MQ_N) {
    case MQ_SRC: return mslot[i / MQ_N].src;
    case MQ_TGT: return mslot[i / MQ_N].tgt;
    case MQ_DEPTH: return mslot[i / MQ_N].depth;
    }
    return mslot[i / MQ_N].spread;
}
static void mod_set(uint32_t id, int32_t v)
{
    uint32_t i = P_IDX(id);
    if (v < 0) v = 0;
    if (v > mod_hi(id)) v = mod_hi(id);
    if (P_SCOPE(id) == P_ENV) {
        if (mod_is_env(i)) tx_env_param(&mod_env[i / 16u], i % 16u, (uint32_t)v);
        else if (mod_is_fol(i)) tx_fol_param(&mod_fol[(i - MV_FOL0) / 16u], (i - MV_FOL0) % 16u, (uint32_t)v);
        return;
    }
    if (P_SCOPE(id) == P_LFO) { if (i % 16u < TX_LP_N) tx_lfo_param(&mod_lfo[(i / 16u) % TX_LFO_N], i % 16u, (uint32_t)v); return; }
    if (i == MQ_CC) { mod_cc = (uint8_t)v; return; }
    switch (i % MQ_N) {
    case MQ_SRC: mslot[i / MQ_N].src = (uint8_t)v; break;
    case MQ_TGT: {                              /* (past a retired target, the way it was turned; none there: as it was) */
        int32_t o = mslot[i / MQ_N].tgt, st = v > o ? 1 : -1;
        int32_t w = v;
        while (w > 0 && w < (int32_t)MT_N && mod_tgt_retired((uint32_t)w)) w += st;
        if (w >= (int32_t)MT_N) { w = v; while (w > 0 && mod_tgt_retired((uint32_t)w)) w--; }   /* (past the last there
                                                 * is, lanes 5 .. 16 on the FM-1: that last one) */
        if (w >= 0 && w < (int32_t)MT_N) mslot[i / MQ_N].tgt = (uint16_t)w;
        break;
    }
    case MQ_DEPTH: mslot[i / MQ_N].depth = (uint8_t)v; break;
    default: mslot[i / MQ_N].spread = (uint8_t)v; break;
    }
}
static int mod_choice(uint32_t id)              /* a choice (segments; turned a step a detent) */
{
    uint32_t i = P_IDX(id) % 16u;
    if (P_SCOPE(id) == P_ENV) return mod_is_env(P_IDX(id)) ? i == TX_EP_TRIGGER || i == TX_EP_LOOP : i == TX_FP_INPUT;
    if (P_SCOPE(id) == P_LFO) return i == TX_LP_SHAPE || i == TX_LP_SYNC || i == TX_LP_MODE || i == TX_LP_RESTART;
    return P_IDX(id) != MQ_CC && (P_IDX(id) % MQ_N == MQ_SRC || P_IDX(id) % MQ_N == MQ_TGT);
}
static const char *mod_text(uint32_t id, char *t)
{
    uint32_t i = P_IDX(id), v = (uint32_t)mod_get(id);
    t[0] = 0;
    if (P_SCOPE(id) == P_ENV) {
        uint32_t ms;
        if (mod_is_env(i)) {
            switch (i % 16u) {
            case TX_EP_TRIGGER: p_strcpy(t, N_ETRIG[v % TX_ET_N], 10); return 0;
            case TX_EP_LOOP: p_strcpy(t, v ? "ON" : "OFF", 4); return 0;
            case TX_EP_ATTACK: case TX_EP_DECAY: case TX_EP_RELEASE: ms = tx_env_ms(v); break;
            default: p_fmt_int(t, (int32_t)((v * 100u + 63u) / 127u)); return "%";
            }
        } else {
            switch ((i - MV_FOL0) % 16u) {
            case TX_FP_INPUT: p_strcpy(t, N_FIN[v % TX_FI_N], 10); return 0;
            case TX_FP_GAIN: p_strcpy(t, "x", 1); { char n[8]; p_fmt_int(n, (int32_t)(v / 64u)); p_cat(t, n, 15); } p_cat(t, ".", 15);
                { char n[4]; uint32_t c = v % 64u * 100u / 64u; n[0] = (char)('0' + c / 10u); n[1] = (char)('0' + c % 10u); n[2] = 0; p_cat(t, n, 15); } return 0;
            default: ms = tx_fol_ms(v); break;
            }
        }
        if (ms >= 10000u) { p_fmt_int(t, (int32_t)((ms + 500u) / 1000u)); return "s"; }
        if (ms >= 1000u) { p_fmt_dec(t, (int32_t)(ms / 100u)); return "s"; }
        p_fmt_int(t, (int32_t)ms); return "ms";
    }
    if (P_SCOPE(id) == P_LFO) {
        const tx_lfo_t *l = &mod_lfo[(i / 16u) % TX_LFO_N];
        switch (i % 16u) {
        case TX_LP_SHAPE: p_strcpy(t, N_LSHAPE[v % TX_LS_N], 10); return 0;
        case TX_LP_SYNC: p_strcpy(t, N_LSYNC[v % TX_LFO_NSYNC], 10); return 0;
        case TX_LP_MODE: p_strcpy(t, N_LMODE[v % TX_LM_N], 10); return 0;
        case TX_LP_RESTART: p_strcpy(t, v ? "ON START" : "OFF", 9); return 0;
        case TX_LP_RATE: {                      /* Hz, or the period in s / min */
            uint32_t ms = tx_lfo_period_ms(v);
            if (l->p[TX_LP_SYNC]) { p_strcpy(t, N_LSYNC[l->p[TX_LP_SYNC]], 10); return 0; }
            if (ms >= 120000u) { p_fmt_dec(t, (int32_t)(ms / 6000u)); return "min"; }
            if (ms >= 10000u) { p_fmt_int(t, (int32_t)((ms + 500u) / 1000u)); return "s"; }
            if (ms >= 1000u) { p_fmt_dec(t, (int32_t)(ms / 100u)); return "s"; }
            {
                uint32_t c = 100000u / ms;      /* centi-Hz */
                p_fmt_int(t, (int32_t)(c / 100u));
                if (c < 1000u) { char d[3] = {(char)('0' + c / 10u % 10u), (char)('0' + c % 10u), 0}; p_cat(t, ".", 15); p_cat(t, d, 15); }
                return "Hz";
            }
        }
        case TX_LP_PHASE: p_fmt_int(t, (int32_t)(v * 360u / 128u)); return "deg";
        case TX_LP_JITTER: p_fmt_int(t, (int32_t)((v * 50u + 63u) / 127u)); return "%";
        case TX_LP_FADE: p_fmt_dec(t, (int32_t)(v * 100u / 127u)); return "s";
        case TX_LP_LEVEL: case TX_LP_WIDTH: p_fmt_int(t, (int32_t)((v * 100u + 63u) / 127u)); return "%";
        case ML_NOW: { int32_t pc = l->out * 100 / 32767; if (pc > 0) { t[0] = '+'; p_fmt_int(t + 1, pc); } else p_fmt_int(t, pc); return "%"; }
        }
        p_fmt_int(t, (int32_t)v);
        return 0;
    }
    if (i == MQ_CC) { p_strcpy(t, "CC ", 3); { char n[4]; p_fmt_int(n, (int32_t)v); p_cat(t, n, 15); } return 0; }
    switch (i % MQ_N) {
    case MQ_SRC:
        if (v == MS_CC) { p_strcpy(t, "CC ", 3); { char n[4]; p_fmt_int(n, mod_cc); p_cat(t, n, 15); } return 0; }
        p_strcpy(t, N_MSRC[v % MS_N], 10); return 0;
    case MQ_TGT: mod_tgt_text(v, t); return 0;
    case MQ_DEPTH: { int32_t d = (int32_t)v - 100; if (d > 0) { t[0] = '+'; p_fmt_int(t + 1, d); } else p_fmt_int(t, d); return "%"; }
    }
    p_fmt_int(t, (int32_t)(v * 90u / 127u)); return "deg";
}

/* ---- mod learn (ui.c: LFO or ENV held + a card turned): the source onto param id, its depth moved by d (%); 0 removes the slot.
 * Returns the slot (or -1: not a target, -2: the matrix is full) */
static int mod_learn(uint32_t src, uint32_t id, int32_t d)   /* src: an MS_ source (LFO n, ENV n, FOLLOW n) */
{
    uint32_t T = mod_tgt_of(id), s;
    int32_t dp;
    if (!T) return -1;
    for (s = 0; s < MOD_NS && !(mslot[s].src == src && mslot[s].tgt == T); s++) {}
    if (s == MOD_NS) {
        for (s = 0; s < MOD_NS && mslot[s].src && mslot[s].tgt; s++) {}
        if (s == MOD_NS) return -2;
        mslot[s].src = (uint8_t)src; mslot[s].tgt = (uint16_t)T; mslot[s].depth = 100; mslot[s].spread = 0;
    }
    dp = (int32_t)mslot[s].depth + d;
    mslot[s].depth = (uint8_t)(dp < 0 ? 0 : dp > 200 ? 200 : dp);
    if (mslot[s].depth == 100u) { mslot[s].src = MS_NONE; mslot[s].tgt = 0; }   /* (back to 0: the slot is free) */
    return (int)s;
}
static void mod_init(void)
{
    uint32_t i;
    for (i = 0; i < TX_LFO_N; i++) tx_lfo_init(&mod_lfo[i], i, tx_seed());
    for (i = 0; i < TX_ENV_N; i++) tx_env_init(&mod_env[i], tx_seed());
    for (i = 0; i < TX_FOL_N; i++) tx_fol_init(&mod_fol[i]);
    for (i = 0; i < MOD_NS; i++) { mslot[i].depth = 100; mslot[i].spread = 32; }
    mod_ext[ME_CONST] = 32767;
}
