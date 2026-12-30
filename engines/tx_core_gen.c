/* SPDX-License-Identifier: GPL-3.0-only */
/* Textura GEN: a lane's generator (tx_core_gen.h). */
#include "tx_core_gen.h"
#include "tx_core_lin.h"

const tx_param_t tx_gen_params[TX_GEN_NP] = {
    {"ACTIVITY", 127, 64, TX_TEXT("the lane's activity (the fader): how much happens; EVOLVE wanders around it (+-20, down at most a quarter of it, narrowing to none at 0 and 127)")},
    {"ROOT", 127, 60, TX_TEXT("the lowest note of the lane (MIDI; 60 = C4): its pitch sets the source's size, as a key")},
    {"SPAN", 36, 12, TX_TEXT("the lane's range above ROOT: 0 .. 36 semitones (chromatic)")},
    {"WANDER", 127, 64, TX_TEXT("how the pitch moves: anywhere in the span .. a walk of 1-3 semitones (64) .. close to a drifting centre")},
    {"RANDOMNESS", 127, 64, TX_TEXT("the timing: steady .. random (64, Poisson) .. bursty and clumped (flurries and silences)")},
    {"EVOLVE", 127, 64, TX_TEXT("the horizon of the slow change: 10 s .. 2 h (log; 64 ~ 4 min): a 1/f wander up to it")},
    {"RECALL", 127, 50, TX_TEXT("memory: how often the lane returns to a stretch it has played, and replays its motifs (0 .. 1)")},
    {"MUTATE", 127, 40, TX_TEXT("how much a return varies: an exact return .. a loose one (notes moved, the walk kept)")},
};

/* 1 / sqrt(k) for k = 1 .. 14, Q15 */
static const uint16_t INV_SQRT[TX_GEN_K + 1] = { 0, 32767, 23170, 18919, 16384, 14654, 13377, 12385, 11585, 10923, 10362,
                                                  9880, 9459, 9088, 8757 };

static int32_t clamp32(int32_t x, int32_t lo, int32_t hi) { return x < lo ? lo : x > hi ? hi : x; }

static int32_t gauss12(tx_rng_t *r)                        /* N(0, 1), Q12 */
{
    uint32_t a = tx_rand(r), b = tx_rand(r);
    int32_t s = (int32_t)(a >> 16) + (int32_t)(a & 0xFFFFu) + (int32_t)(b >> 16) + (int32_t)(b & 0xFFFFu) - 131072;
    return (s * 3547) >> 15;
}

static uint32_t exp16(tx_rng_t *r)                          /* Exp(1), Q16 */
{
    return (tx_neglog2_q12(tx_rand(r)) * 2839u) >> 8;
}

/* an OU step with a per-step constant of 172 (each walk is stepped every 2^k blocks: its time constant 2^k s) */
static int32_t ou(tx_rng_t *r, int32_t w)
{
    w += -((w * 381) >> 16) + ((gauss12(r) * 3533) >> 12);
    return clamp32(w, -98304, 98304);
}

/* sqrt(x), x < 2^30 (bit by bit) */
static int32_t isqrt30(uint32_t x)
{
    uint32_t r = 0, b = 1u << 30;
    while (b > x) b >>= 2;
    while (b) {
        if (x >= r + b) { x -= r + b; r = (r >> 1) + b; } else r >>= 1;
        b >>= 2;
    }
    return (int32_t)r;
}

/* s / n rounded to the nearest, a half to the even one: no bias either way (a memory read back again and again, through
 * recalls of recalls, must not creep: the old floor lost ~0.9 knob units each time round, the lanes ran sparser by the
 * hour) */
static uint32_t rdiv(uint32_t s, uint32_t n)
{
    uint32_t q = s / n, r = s - q * n;
    return 2u * r > n || (2u * r == n && (q & 1u)) ? q + 1u : q;
}

/* the horizon: seconds, 10 .. 7200 (log) */
static uint32_t horizon_s(const tx_gen_t *g) { return tx_exp2(217706 + (int32_t)g->p[TX_GEN_EVOLVE] * 4898); }
/* walks within it: 1 .. 14 */
static unsigned kact(const tx_gen_t *g)
{
    int32_t l = 217706 + (int32_t)g->p[TX_GEN_EVOLVE] * 4898;   /* log2 10 + v log2 720 / 127, Q16 */
    unsigned k = (unsigned)(l >> 16) + 1u;
    return k > TX_GEN_K ? TX_GEN_K : k;
}

/* the memory at second x (Q8): its slot's mean and the next one's, interpolated over the step (the slot being
 * filled now, x's own: held, its next is the oldest) */
static int32_t mem_at(const uint8_t *m, uint32_t n, uint32_t step, uint32_t x, uint32_t now)
{
    uint32_t i = x / step, f = x % step, cur = (now + TX_GEN_HSECS - 1u) % TX_GEN_HSECS / step;
    int32_t a = m[i], b = i == cur ? a : m[(i + 1u) % n];
    return (a << 8) + (int32_t)(((b - a) * (int32_t)(f << 8)) / (int32_t)step);
}

void tx_gen_init(tx_gen_t *g, uint32_t seed)
{
    uint8_t *b = (uint8_t *)g;
    unsigned i;
    tx_zero(b, sizeof *g);
    tx_rng_seed(&g->rng, seed ^ 0x6E4E4E21u);
    for (i = 0; i < TX_GEN_NP; i++) g->p[i] = tx_gen_params[i].def;
    for (i = 0; i < TX_GEN_K; i++) { g->wa[i] = gauss12(&g->rng) * 8; g->wp[i] = gauss12(&g->rng) * 8; }
    g->wr = gauss12(&g->rng) * 8;                            /* (the walks drawn at their own spread, sd 1: the first
                                                              * minutes wander as the hours after them, not narrower) */
    g->a = 64 << 8;
    g->pc = (int32_t)g->p[TX_GEN_SPAN] << 7;
    g->last = g->p[TX_GEN_SPAN] / 2;
    g->thr = 65536;
    g->play = 0xFF;
    g->dec = 10;
}

void tx_gen_param(tx_gen_t *g, unsigned id, unsigned v)
{
    if (id == TX_GEN_START) {                                /* a start: a fresh draw for the next note, due within */
        uint32_t j16 = g->p[TX_GEN_RANDOM] >= 64u ? 65536u : (uint32_t)g->p[TX_GEN_RANDOM] * 1024u;   /* 2.5 s */
        g->acc = 0;
        g->thr = (65536u - j16) + (uint32_t)(((uint64_t)j16 * exp16(&g->rng)) >> 16);
        if (g->thr < 64u) g->thr = 64u;
        if (g->thr > (6u << 16)) g->thr = 6u << 16;
        g->first = 6615u + tx_rand_below_f(&g->rng, 103635u);   /* 0.15 .. 2.5 s */
        return;
    }
    if (id == TX_GEN_RECENTRE) {                             /* the memory forgotten, a recall glides out (~3 s) */
        unsigned i;
        g->hlen = 0;
        g->r_len = 0;
        if (v)                                               /* (and new walks, drawn at their own spread) */
            for (i = 0; i < TX_GEN_K; i++) { g->wa[i] = gauss12(&g->rng) * 8; g->wp[i] = gauss12(&g->rng) * 8; }
        return;
    }
    if (id >= TX_GEN_NP) return;
    if (v > tx_gen_params[id].max) v = tx_gen_params[id].max;
    g->p[id] = (uint8_t)v;
    if (id == TX_GEN_ACTIVITY && !g->blk) g->a = (int32_t)v << 8;   /* (before its first block: read at the fader, not 64) */
}

/* the notes' longest hold at this RATE: 1.5 s, slow motion stretched (to 30 s at most) */
static uint32_t dur_cap(const tx_gen_t *g)
{
    uint32_t c = g->rden && g->rnum < g->rden ? 66150u / g->rnum * g->rden : 66150u;
    return c > 1323000u ? 1323000u : c;
}

void tx_gen_rate(tx_gen_t *g, unsigned num, unsigned den)
{
    unsigned k;
    if (!num || !den || num == den) num = den = 0;
    if (num == g->rnum && den == g->rden) return;
    g->rnum = (uint16_t)num; g->rden = (uint16_t)den;
    g->vrem = 0; g->vblk = 0;
    for (k = 0; k < g->noff; k++) if (g->off[k].wait > dur_cap(g)) g->off[k].wait = dur_cap(g);   /* (back from a slow
                                                             * RATE: no note held on minutes into the faster one) */
}

/* the next note: its pitch (semitones above ROOT) */
static int32_t next_pitch(tx_gen_t *g)
{
    tx_rng_t *r = &g->rng;
    int32_t span = g->p[TX_GEN_SPAN], w = g->p[TX_GEN_WANDER], c = g->pc >> 8, p;
    if (g->play != 0xFF) {                                   /* a motif replayed (moved by MUTATE) */
        const tx_gen_motif_t *m = &g->mot[g->play];
        p = c + m->d[g->pi];
        if ((tx_rand(r) >> 17) < (uint32_t)g->p[TX_GEN_MUTATE] * 129u)   /* probability MUTATE / 2 */
            p += (tx_rand(r) & 1u) ? 1 + (int32_t)(tx_rand(r) & 1u) : -1 - (int32_t)(tx_rand(r) & 1u);
        if (++g->pi >= m->len) g->play = 0xFF;
    } else if (w < 64 && (tx_rand(r) >> 26) < (uint32_t)(64 - w)) {   /* anywhere in the span */
        p = (int32_t)tx_rand_below(r, (uint32_t)span + 1u);
    } else {                                                 /* a walk, pulled toward the centre as WANDER rises */
        int32_t maxs = w <= 64 ? 3 : 3 - (2 * (w - 64)) / 63, st = 1 + (int32_t)tx_rand_below(r, (uint32_t)maxs);
        int32_t pull = w <= 64 ? 0 : ((c - g->last) * (w - 64)) / 126;
        p = g->last + ((tx_rand(r) & 1u) ? st : -st) + pull;
    }
    while (p < 0 || p > span) p = p < 0 ? -p : 2 * span - p;   /* reflect at the edges */
    if (span == 0) p = 0;
    return p;
}

unsigned tx_gen_block(tx_gen_t *g, unsigned n, tx_gen_ev_t *ev, unsigned max, uint8_t *intensity)
{
    tx_rng_t *r = &g->rng;
    unsigned k, ne = 0, ka = kact(g);
    int32_t ea = 0, ep = 0, base = (int32_t)g->p[TX_GEN_ACTIVITY] << 8, span = g->p[TX_GEN_SPAN];
    int32_t aw, pw, ar, pr, wid, wdn, ef = 0, af, as;
    uint32_t hz = horizon_s(g);
    int slow = g->rden && g->rnum < g->rden, fast = g->rden && g->rnum > g->rden;
    unsigned vs = n, stepw = 1;                              /* the virtual samples and whether a virtual block passed */
    if (max > TX_GEN_EV_MAX) max = TX_GEN_EV_MAX;
    if (slow) {                                              /* (a slow RATE: time runs num / den as fast for the wander) */
        g->vrem += n * g->rnum; vs = g->vrem / g->rden; g->vrem -= vs * g->rden;
        g->vblk += g->rnum; stepw = g->vblk >= g->rden; if (stepw) g->vblk -= g->rden;
    }
    /* the walks (walk k every 2^k blocks), the 1/f sums over the horizon's walks */
    for (k = 0; k < TX_GEN_K; k++) {
        if (stepw && !(g->blk & ((1u << k) - 1u))) { g->wa[k] = ou(r, g->wa[k]); g->wp[k] = ou(r, g->wp[k]); }
        if (k < ka) { ea += g->wa[k]; ep += g->wp[k]; }
        if (k == TX_GEN_KF - 1u) ef = ea;                    /* (the fast walks: the memory's 4 s means miss them) */
    }
    if (stepw && !(g->blk & 63u)) g->wr = ou(r, g->wr);
    if (stepw) g->blk++;
    ea = (int32_t)(((int64_t)ea * INV_SQRT[ka]) >> 15);      /* sd ~1 (Q15) whatever the horizon */
    ef = (int32_t)(((int64_t)ef * INV_SQRT[ka]) >> 15);
    ep = (int32_t)(((int64_t)ep * INV_SQRT[ka]) >> 15);
    wid = base < (127 << 8) - base ? base : (127 << 8) - base;   /* the wander narrows at the ends: 0 stays nothing, */
    wid = wid < 5120 ? wid : 5120;                                  /* 127 stays the full cloud */
    /* +-20 knob units, but at most a quarter of the fader (1 sd) and never under half of it: the sounds' rates go as the
     * activity^2.5 (tx_core_lin.h), so a dip of 20 under a low fader (HOW ACTIVE 2 .. 4: 16 .. 48) left a lane all but
     * silent for as long as the slow walks stayed down (minutes), a lull the next keys could not lift; now a dip costs
     * about half the rate at 1 sd and at most ~0.8 of it. Both ways alike, so the mean stays at the fader (the keys'
     * steps as even as before); from 80 up nothing changes */
    wdn = base >> 2 < wid ? base >> 2 : wid;
    wid = wdn;
    aw = base + ((ea * wid) >> 15);
    af = (ef * wid) >> 15;                                   /* the fast walks' part: never recalled, always on */
    as = aw - base - af;                                     /* the slow walks' part (what the memory keeps) */
    pw = (span << 7) + ((ep * (span << 6)) >> 15);           /* the centre +-SPAN / 4 (1 sd) */
    /* the memory: the recalled stretch, glided in and out (~3 s) */
    if (stepw) g->g += ((g->r_len ? 32767 : 0) - g->g) >> 9;
    if (g->g > 64 || g->r_len) {
        int32_t c2 = (int32_t)g->p[TX_GEN_MUTATE] * 258, c1 = isqrt30((1u << 30) - (uint32_t)(c2 * c2));
        int32_t rb = (c1 * (g->g > 32767 ? 32767 : g->g)) >> 15, ra = isqrt30((1u << 30) - (uint32_t)(rb * rb));
        uint32_t x = (g->r_at + g->r_el) % TX_GEN_HSECS;
        ar = ((mem_at(g->hist, TX_GEN_HIST, TX_GEN_HSTEP, x, g->hpos) - (128 << 8)) * wid) / 8192;   /* (its distance
                                                             * from the fader, now at this fader's width) */
        pr = mem_at(g->phist, TX_GEN_PHIST, TX_GEN_PSTEP, x, g->hpos);
        /* the activity's slow part: the stretch x b + the walk x sqrt(1 - b^2), b = sqrt(1 - m^2) x the glide (m = MUTATE):
         * an OU step around the fader, its spread kept all through the glide (the fast walks go on under it). Was the
         * stretch + the walk x m, glided straight: a recall of a recall lost the fast walks' share and the floors' 0.9,
         * and the lane drifted sparser by the hour */
        as = ((ar * rb) >> 15) + ((as * ra) >> 15);
        aw = base + af + as;
        pr += ((pw - (span << 7)) * (int32_t)g->p[TX_GEN_MUTATE]) / 127;   /* the walk keeps MUTATE of its motion */
        pw += (int32_t)(((int64_t)(pr - pw) * g->g) >> 15);
    }
    g->a = clamp32(clamp32(aw, base - 2 * wdn, base + 3 * wid), 0, 127 << 8);   /* (a recall stays near the fader) */
    if (pw < 0) pw = -pw;                                    /* a soft edge: the centre reflects, never sticks */
    if (pw > (span << 8)) pw = 2 * (span << 8) - pw;
    g->pc = clamp32(pw, 0, span << 8);
    *intensity = g->intensity = (uint8_t)(g->a >> 8);
    /* once a second: record; at decision times, perhaps recall */
    g->sec += vs;
    if (g->sec >= TX_FS) {
        g->sec -= TX_FS;
        g->secs++;
        {                                                    /* the memory: this second into its slots' means */
            uint32_t j = g->hpos % TX_GEN_HSTEP, q = g->hpos % TX_GEN_PSTEP;
            int32_t d = as * 32, z = 0;                      /* the activity's slow part: its distance from the
                                                             * fader, 1/32 of the wander's width (+-4), rounded */
            if (wid) z = d >= 0 ? (d + (wid >> 1)) / wid : -((-d + (wid >> 1)) / wid);
            z = clamp32(z, -128, 127) + 128;
            g->hsum = (uint16_t)((j ? g->hsum : 0u) + (uint32_t)z);
            g->psum = (uint16_t)((q ? g->psum : 0u) + (uint32_t)((g->pc + 128) >> 8));
            g->hist[g->hpos / TX_GEN_HSTEP] = (uint8_t)rdiv(g->hsum, j + 1u);
            g->phist[g->hpos / TX_GEN_PSTEP] = (uint8_t)rdiv(g->psum, q + 1u);
        }
        g->hpos = (uint16_t)((g->hpos + 1u) % TX_GEN_HSECS);
        if (g->hlen < TX_GEN_HSECS) g->hlen++;
        if (g->r_len && ++g->r_el >= g->r_len) g->r_len = 0;
        if (!g->dec || !--g->dec) {
            uint32_t mean = hz / 32u < 2u ? 2u : hz / 32u, avail = g->hlen < hz ? g->hlen : hz;
            g->dec = 1u + (uint32_t)(((uint64_t)mean * exp16(r)) >> 16);
            /* (a recall once half the horizon is remembered: a return to somewhere else, not a copy of a moment ago,
             * which, still close to the walk under it, widened the first minutes' wander and left them unlike the rest) */
            if (!g->r_len && avail > 8u && avail >= hz / 2u && (tx_rand(r) >> 25) < g->p[TX_GEN_RECALL]) {
                uint32_t lo = hz / 16u, hi = hz / 4u, len, back, u1 = tx_rand(r) >> 16, u2 = tx_rand(r) >> 16;
                len = lo + (uint32_t)(((uint64_t)(hi - lo) * (tx_rand(r) >> 16)) >> 16);
                if (len > avail / 2u) len = avail / 2u;
                if (len < 2u) len = 2u;
                back = len + (uint32_t)(((uint64_t)(avail - len) * (u1 > u2 ? u1 : u2)) >> 16);   /* older likelier */
                g->r_at = (g->hpos + TX_GEN_HSECS - back) % TX_GEN_HSECS;
                g->r_len = len; g->r_el = 0;
            }
        }
    }
    /* releases due in this block */
    for (k = 0; k < g->noff; ) {
        if (g->off[k].wait < n) {
            if (ne < max) { ev[ne].off = (uint16_t)g->off[k].wait; ev[ne].note = g->off[k].note; ev[ne].vel = 0; ne++; }
            g->off[k] = g->off[--g->noff];
        } else { g->off[k].wait -= n; k++; }
    }
    /* the notes: the rate from the activity, steady .. Poisson .. self-exciting */
    {
        int32_t rand_ = clamp32((int32_t)g->p[TX_GEN_RANDOM] + ((g->wr * 16) >> 15), 0, 127);
        uint32_t j16 = rand_ >= 64 || ((slow || fast) && g->p[TX_GEN_RANDOM] >= 64u) ? 65536u : (uint32_t)rand_ * 1024u;
                                                             /* (a RATE: RANDOMNESS at Poisson or over stays Poisson at
                                                             * least, its wander's dips not steadying it: slow, the
                                                             * wander and the rate's swings slowed with it, fast, the
                                                             * rate held under the top's, would leave a beat) */
        uint32_t n16 = rand_ > 64 ? (uint32_t)(rand_ - 64) * 832u : 0u;   /* branching 0 .. 0.8 */
        uint32_t lam = 31u + ((5089u * tx_lin_frac(g->a)) >> 16);   /* notes/s Q8: 0.12 .. 20, perceptually even (each
                                                             * step of the activity sounds the same more: tx_core_lin.h;
                                                             * the floor 0.12, not 0.05: a lane at the rarest step heard
                                                             * every ~8 s, not every 20, with the gap's cap below) */
        uint32_t lam0 = (uint32_t)(((uint64_t)lam * (65536u - n16)) >> 16) + (uint32_t)g->exc;
        uint32_t inc = ((lam0 > 6400u ? 6400u : lam0) * n * 380u) >> 16, prev = g->acc, gap = (TX_FS << 8) / (lam ? lam : 1u);
                                                             /* (the excited rate held at 25 /s, 1.25 x the top: on the
                                                             * even curve the top is reached often, and a burst over it
                                                             * would rattle, 40+ notes in a second) */
        if (slow || fast) {                                  /* a RATE: the base rate scaled (fast: up to the top's, the
                                                             * flurries' excitation as it is; slow: it too); the
                                                             * integral's fraction kept */
            uint32_t lb = (uint32_t)(((uint64_t)lam * (65536u - n16)) >> 16), e = (uint32_t)g->exc, f;
            if (fast) {
                uint32_t top = (uint32_t)(((uint64_t)5120u * (65536u - n16)) >> 16);
                lb = lb * g->rnum / g->rden;
                if (lb > top) lb = top;
                gap = (TX_FS << 8) / ((lam * g->rnum / g->rden) < 5120u ? lam * g->rnum / g->rden : 5120u);
            }
            if (lb + e > 6400u) e = lb < 6400u ? 6400u - lb : 0u;
            if (lb > 6400u) lb = 6400u;
            f = lb * n * 380u;
            if (slow) {                                      /* (slow: the flurries too, in slow motion: their rate
                                                             * scaled, their decay at the virtual blocks below) */
                f += e * n * 380u;
                f = f / g->rden * g->rnum + (f % g->rden) * g->rnum / g->rden;
            } else
                f += e * n * 380u;
            g->ifr += f & 0xFFFFu;
            inc = (f >> 16) + (g->ifr >> 16);
            g->ifr &= 0xFFFFu;
        }
        inc = (inc * (uint32_t)(4096 + g->rlean)) >> 12;   /* (a GROOVE: the rate leans toward its pulse; 0: exact) */
        g->acc += inc;
        if (stepw) g->exc -= (int32_t)(((uint32_t)g->exc * 950u) >> 16) + (g->exc > 0);   /* tau 0.4 s */
        if (g->exc < 0) g->exc = 0;
        if (g->since >= 29u * TX_FS && g->acc < g->thr) g->acc = g->thr;   /* no gap over 29 s: never half a
                                                             * minute of nothing from a lane that plays (at the floor's
                                                             * rate 3.5 mean gaps: an Exp cut there keeps a CV of 0.91,
                                                             * still random, never a beat; faster rates never reach it) */
        if (g->first) {                                      /* (TX_GEN_START: the first note due by now) */
            if (g->first <= n) { g->first = 0; if (g->acc < g->thr) g->acc = g->thr; }
            else g->first -= n;
        }
        while (g->acc >= g->thr && ne < max) {
            unsigned off = inc ? (unsigned)(((g->thr > prev ? g->thr - prev : 0u) * n) / inc) : 0u;   /* (< 2^30) */
            int32_t p, vel;
            uint32_t dur;
            if (off >= n) off = n - 1u;
            g->acc -= g->thr; prev = 0; g->first = 0;
            g->thr = (65536u - j16) + (uint32_t)(((uint64_t)j16 * exp16(r)) >> 16);
            if (g->thr < 64u) g->thr = 64u;
            if (g->thr > (6u << 16)) g->thr = 6u << 16;       /* (an Exp over 6: once in 400; the integral cap above it) */
            g->exc += (int32_t)(n16 / 102u);                 /* each note: alpha = n / tau */
            if (g->exc > 16384) g->exc = 16384;
            /* a phrase: notes closer than twice the mean gap; a long gap ends it (kept as a motif) */
            if (g->since > 2u * gap) {
                if (g->mrec_len >= 2u) {
                    tx_gen_motif_t *m = &g->mot[g->nmot < TX_GEN_MOT ? g->nmot++ : tx_rand_below(r, TX_GEN_MOT)];
                    for (k = 0; k < g->mrec_len; k++) m->d[k] = g->mrec[k];
                    m->len = g->mrec_len;
                }
                g->mrec_len = 0;
                g->play = 0xFF;
                if (g->nmot && (tx_rand(r) >> 25) < g->p[TX_GEN_RECALL]) { g->play = (uint8_t)tx_rand_below(r, g->nmot); g->pi = 0; }
            }
            g->since = 0;
            p = next_pitch(g);
            g->last = p;
            if (g->mrec_len < TX_GEN_MLEN) g->mrec[g->mrec_len++] = (int8_t)clamp32(p - (g->pc >> 8), -36, 36);
            vel = clamp32(64 + ((g->a - (64 << 8)) >> 9) + (int32_t)tx_rand_below(r, 41u) - 20, 1, 127);
            dur = (gap * 4u) / 5u;
            if (slow) dur = dur / g->rnum * g->rden;         /* (a slow RATE: the notes held that much longer, slow motion) */
            dur = dur < 1323u ? 1323u : dur > dur_cap(g) ? dur_cap(g) : dur;
            if (g->noff >= TX_GEN_OFFS) {                    /* too many sounding: the oldest released now */
                if (ne < max) { ev[ne].off = (uint16_t)off; ev[ne].note = g->off[0].note; ev[ne].vel = 0; ne++; }
                g->off[0] = g->off[--g->noff];
            }
            if (ne < max) {
                ev[ne].off = (uint16_t)off; ev[ne].note = (uint8_t)clamp32((int32_t)g->p[TX_GEN_ROOT] + p, 0, 127);
                ev[ne].vel = (uint8_t)vel; ne++;
                g->off[g->noff].wait = off + dur; g->off[g->noff].note = ev[ne - 1].note; g->noff++;
                g->notes++;
            }
        }
        if (g->acc > (16u << 16)) g->acc = 16u << 16;
        g->since += vs;
    }
    return ne;
}

unsigned tx_gen_stop(tx_gen_t *g, tx_gen_ev_t *ev, unsigned max)
{
    unsigned ne = 0;
    while (g->noff && ne < max) { g->noff--; ev[ne].off = 0; ev[ne].note = g->off[g->noff].note; ev[ne].vel = 0; ne++; }
    return ne;
}
