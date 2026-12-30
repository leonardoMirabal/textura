/* SPDX-License-Identifier: GPL-3.0-only */
/* txrate: a lane's RATE (engines/tx_rate.h), measured. RATE changes when things happen, never what they sound like: each
 * sound is driven as the player drives a lane (txactivity's driver: the generator on, its INTENSITY each block, its notes as
 * keys; a classic engine held or pressed as a quick lane), at x1 and at the RATE steps, the generator told the ratio
 * (tx_gen_rate), the engine TX_PID_RATE, a quick lane's presses spaced by it (the first press keeps real time, a fast
 * press never closer than the lane's busiest). Per sound and step, SEEDS runs:
 *   ev/s     the engine's events per second (tx_stats_t.total); x: the slowing against x1 (the step's D for /D; a fast
 *            step's speed-up, never past the busiest: ACTIVITY 127 at x1, the "top" row)
 *   CV       the events' inter-onset spread (block resolution; >= 0.9: no regular beat)
 *   t1       the first moment sounding (momentary over -60 LUFS, s): a start answers within 0.15 .. 2.5 s at every step
 *   gap      the longest silence (s), and "stuck": a run whose last quarter has no event while its rate expects >= 3
 *   LUFS     the sounding moments' 95th percentile (momentary, 400 ms): an event sounds the same at every step (sparser:
 *            fewer overlap, the moments quieter); a fast step never over 1.5 dB above the busiest (ACTIVITY 127 or this
 *            activity at x1, the louder)
 *   nCV      the generator's notes' inter-onset spread (what a fast step speeds)
 *   back     after a step's run, the lane back at x1: its first event (s; none within 120 s: STUCK)
 * verdicts: LATE (the first event or sound later than 2.5 s and than x1's), STUCK, OVERCAP (a fast step's notes or presses
 * past the busiest's), LOUD (a fast step over the loudest x1: ACTIVITY 64, 96, 127 or its own), BEAT (a slow step's CV
 * under 0.9 and 0.15 under x1's; a fast step's notes' under 0.9 and the busiest's)
  * Long renders: a slow step renders max(SECS, LONG) s (-l; 600 s by default: minutes between events at /64), /128 and
 * /256 four times that (40 minutes)
 * -u: the unit checks (no audio): tx_rate_of's table, tx_rate_pos against a 64-bit reference over hours (exact, no
 * drift, continuous), the generator's wander at /D the x1 wander D times slower.
 *   txrate [-u] [-s SECS] [-l LONG] [-n SEEDS] [-f SUBSTRING] [-r STEP,STEP,..] (steps: indexes 0 .. 24, x1 = 16) */
#include <math.h>
#include <stdio.h>
#include <time.h>
#include <stdlib.h>
#include <string.h>
#include "tx_host.h"
#include "tx_core_gen.h"
#include "tx_core_mix.h"
#include "tx_rate.h"
#include "tx_mod.h"

#define MAXR 25u

typedef struct { const char *name, *pre; unsigned type; double every[2]; } snd_t;   /* every: a quick lane's gaps (s) */
static const snd_t SND[] = {
    {"rain on water", "rain on water", 0, {0, 0}}, {"water drops", "water", 0, {0, 0}}, {"brook", "water", 48, {0, 0}},
    {"stones", "stone cloud", 0, {0, 0}}, {"gravel", "gravel", 0, {0, 0}}, {"icicles", "ice", 8, {0, 0}},
    {"campfire", "fire", 0, {0, 0}}, {"spruce", "wood", 9, {0, 0}}, {"wind", "wind", 0, {0, 0}},
    {"gusty autumn", "wind", 48, {0, 0}}, {"field cricket", "crickets", 10, {0, 0}}, {"cicada chorus", "cicadas", 64, {0, 0}},
    {"songbird", "songbird", 0, {0, 0}}, {"blackbird", "blackbird", 0, {0, 0}}, {"cuckoo", "cuckoo", 0, {0, 0}},
    {"thunder", "#thunder", 0, {40, 8}}, {"spring echo", "#spring", 0, {20, 0.25}}, {"sparks", "#sparks", 0, {0, 0}},
    {"thunder sheet", "#plate", 0, {20, 0.35}}, {"marbles", "gravel", 96, {0, 0}},
};
#define NSND (sizeof SND / sizeof SND[0])

typedef struct {
    double evs, cv, t1, t1s, gap, lu, nps, ncv, resume;
    double us_mean, us_w8;                                /* the lane's render, host us a block: mean, worst 8-block mean */
    int stuck;
} res_t;

typedef struct { double b0, b1, b2, a1, a2, x1, x2, y1, y2; } bq_t;
static double bq(bq_t *f, double x)
{
    double y = f->b0 * x + f->b1 * f->x1 + f->b2 * f->x2 - f->a1 * f->y1 - f->a2 * f->y2;
    f->x2 = f->x1; f->x1 = x; f->y2 = f->y1; f->y1 = y;
    return y;
}
static void kw_init(bq_t *s, bq_t *h)
{
    double fs = 44100.0, K = tan(M_PI * 1681.974450955533 / fs), Q = 0.7071752369554196, Vh = pow(10.0, 3.999843853973347 / 20);
    double Vb = pow(Vh, 0.4996667741545416), a0 = 1 + K / Q + K * K;
    memset(s, 0, sizeof *s); memset(h, 0, sizeof *h);
    s->b0 = (Vh + Vb * K / Q + K * K) / a0; s->b1 = 2 * (K * K - Vh) / a0; s->b2 = (Vh - Vb * K / Q + K * K) / a0;
    s->a1 = 2 * (K * K - 1) / a0; s->a2 = (1 - K / Q + K * K) / a0;
    K = tan(M_PI * 38.13547087602444 / fs); Q = 0.5003270373238773; a0 = 1 + K / Q + K * K;
    h->b0 = 1; h->b1 = -2; h->b2 = 1; h->a1 = 2 * (K * K - 1) / a0; h->a2 = (1 - K / Q + K * K) / a0;
}
static int cmpd(const void *a, const void *b) { double x = *(const double *)a, y = *(const double *)b; return x < y ? -1 : x > y; }

static int preset_index(const tx_engine_t *e, const char *name)
{
    int id = tx_param_find(e, "PRESET");
    const char *h = id >= 0 ? e->params[id].help : 0, *p;
    size_t n = strlen(name);
    if (!h) return -1;
    for (p = strchr(h, ':'); p && *p; p++) {
        int k;
        char *q;
        if (*p < '0' || *p > '9') continue;
        k = (int)strtol(p, &q, 10);
        while (*q == ' ') q++;
        if (!strncmp(q, name, n) && (q[n] == ' ' || q[n] == 0 || q[n] == '|')) return k;
        p = q;
    }
    return -1;
}

/* the walk's variogram at lag (values): the mean squared change over that many values */
static double vario(const double *x, uint32_t n, uint32_t lag)
{
    double a = 0;
    uint32_t i;
    for (i = 0; i + lag < n; i++) a += (x[i + lag] - x[i]) * (x[i + lag] - x[i]);
    return n > lag ? a / (n - lag) : 0;
}

static int dbg;                                           /* -d: each run's event times */
static double *kfr;                                       /* (set: the run hands its 10 ms K-weighted powers over here, */
static uint32_t knfr;                                     /* knfr of them; the caller frees them) */
static int keepfr;
static int nogen;                                         /* (set: the held key alone, no generator's notes) */
#define EV_MAX 400000u                                    /* (the events' times kept: the CV's) */
#define RESUME_S 120u                                     /* (back at x1 after a step: its next event within this) */
static int run(const snd_t *s, unsigned step, unsigned act, uint32_t seed, unsigned secs, res_t *r)
{
    static uint8_t arena[TX_STATE_MAX] __attribute__((aligned(64)));
    static tx_mix_t mx;
    static tx_gen_t gen;
    const tx_engine_t *e;
    tx_ratio_t ra = tx_rate_step(step);
    tx_stats_t stt;
    bq_t ks[2], kh[2];
    int classic = s->pre[0] == '#', iid = -1;
    uint32_t nb = secs * TX_FS / TX_BLOCK, nbx = RESUME_S * TX_FS / TX_BLOCK, b, tot0 = 0, nfr = 0, nev = 0, ntot = 0, late = 0;
    uint32_t rng = seed * 2654435761u + 12345u;
    double *fr = malloc(sizeof(double) * (secs * 100u + 8u)), *ev = malloc(sizeof(double) * EV_MAX);
    double nlast = -1, ns = 0, ns2 = 0, usum = 0, uw[8] = {0};
    double facc = 0, t = 0, nextp = -1, relp = -1, d = (double)ra.den / ra.num;
    unsigned fn = 0, k, nn = 0;
    int32_t L[TX_BLOCK], R[TX_BLOCK];
    if (!fr || !ev) return -1;
    e = tx_engine_find(classic ? s->pre + 1 : "source");
    if (!e || e->state_bytes > TX_STATE_MAX) return -1;
    tx_mix_init(&mx);
    memset(arena, 0, sizeof arena);
    tx_mix_set(&mx, 0, e, arena, seed);
    if (!classic) {
        int p = preset_index(e, s->pre), ti = tx_param_find(e, "TYPE");
        if (p < 0) { fprintf(stderr, "no preset '%s'\n", s->pre); return -1; }
        e->param(arena, (uint8_t)tx_param_find(e, "PRESET"), (uint8_t)p);
        if (ti >= 0) e->param(arena, (uint8_t)ti, (uint8_t)s->type);
        iid = tx_param_find(e, "ACTIVITY");
    }
    e->param(arena, TX_PID_RATE, tx_rate_pid(ra));
    tx_gen_init(&gen, seed);
    tx_gen_param(&gen, TX_GEN_ACTIVITY, act);
    tx_gen_rate(&gen, ra.num, ra.den);
    tx_gen_param(&gen, TX_GEN_RECENTRE, 1); tx_gen_param(&gen, TX_GEN_START, 0);   /* (a lane's start, as the FM-1's) */
    if (!s->every[0]) e->key(arena, 60, 100, 1);
    kw_init(&ks[0], &kh[0]); kw_init(&ks[1], &kh[1]);
    r->resume = ra.num == ra.den ? 0 : -1;
    r->us_w8 = 0;
    nbx = ra.num == ra.den ? 0u : nbx;                    /* (the run's end, fixed before the step goes back to x1) */
    for (b = 0; b < nb + nbx; b++) {
        tx_gen_ev_t gev[TX_GEN_EV_MAX];
        uint8_t in;
        unsigned ne, j;
        if (b == nb) {                                    /* (after it: back to x1, its events again soon: nothing
                                                     * stuck, no countdown left wound up) */
            ra.num = ra.den = 1; d = 1;
            tx_gen_rate(&gen, 1, 1); e->param(arena, TX_PID_RATE, 128u);
            if (s->every[0] && nextp >= 0) {              /* (a quick lane's next press drawn anew, as rate.c's rt_send) */
                double x = act / 127.0, mean = 1 / (1 / s->every[0] + (1 / s->every[1] - 1 / s->every[0]) * pow(x, 2.5));
                rng = rng * 1664525u + 1013904223u;
                nextp = t + fmax(0.15, -log(1 - ((rng >> 8) + 0.5) / 16777216.0) * mean);
            }
        }
        t += (double)TX_BLOCK / TX_FS;
        if (s->every[0]) {                                /* a quick lane's presses (as the FM-1's scape and the player) */
            if (nextp < 0 || t >= nextp) {
                double x = act / 127.0, mean = 1 / (1 / s->every[0] + (1 / s->every[1] - 1 / s->every[0]) * pow(x, 2.5)), u;
                if (nextp >= 0) { e->key(arena, 60, 100, 1); relp = t + 0.15; }
                if (ra.num > ra.den) mean = fmax(mean * d, s->every[1]);   /* (fast: never closer than its busiest) */
                else if (nextp >= 0) mean *= d;           /* (slow: the first press keeps real time) */
                rng = rng * 1664525u + 1013904223u;
                u = ((rng >> 8) + 0.5) / 16777216.0;
                nextp = t + fmax(0.15, -log(1 - u) * mean);
            }
            if (relp >= 0 && t >= relp) { e->key(arena, 60, 0, 0); relp = -1; }
        }
        tx_mix_begin(&mx, TX_BLOCK);
        ne = nogen ? 0u : tx_gen_block(&gen, TX_BLOCK, gev, TX_GEN_EV_MAX, &in);
        if (iid >= 0 && !nogen) e->param(arena, (uint8_t)iid, in);
        for (j = 0; j < ne && !classic; j++) e->key(arena, gev[j].note, gev[j].vel, gev[j].vel != 0);
        for (j = 0; j < ne && b < nb; j++) if (gev[j].vel) {
            double tn = t + gev[j].off / (double)TX_FS;
            if (nlast >= 0) { ns += tn - nlast; ns2 += (tn - nlast) * (tn - nlast); }
            nlast = tn; nn++;
        }
        {
            struct timespec t0, t1;
            double us;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            tx_mix_slot_render(&mx, 0, TX_BLOCK);
            clock_gettime(CLOCK_MONOTONIC, &t1);
            us = (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
            if (b < nb) {                                 /* (the run's blocks: the mean and the worst 8-block mean) */
                usum += us; uw[b & 7u] = us;
                if (b >= 7u) { double w = 0; for (k = 0; k < 8u; k++) w += uw[k]; if (w / 8 > r->us_w8) r->us_w8 = w / 8; }
            }
        }
        tx_mix_end(&mx, L, R, TX_BLOCK);
        e->stats(arena, &stt);
        if (b >= nb) {
            if (stt.total != tot0 && r->resume < 0) r->resume = t - secs;
            tot0 = stt.total;
            if (r->resume >= 0) break;
            continue;
        }
        if (b == 0) tot0 = stt.total;
        else for (k = tot0; k < stt.total; k++) { if (nev < EV_MAX) ev[nev++] = t; ntot++; late += t >= secs * 0.75; }
        tot0 = stt.total;
        for (j = 0; j < TX_BLOCK; j++) {
            double xl = L[j] / 8388608.0, xr = R[j] / 8388608.0, yl = bq(&kh[0], bq(&ks[0], xl)), yr = bq(&kh[1], bq(&ks[1], xr));
            facc += yl * yl + yr * yr;
            if (++fn == 441u) { fr[nfr++] = facc / 441.0; facc = 0; fn = 0; }
        }
    }
    {   /* momentary loudness (400 ms every 100 ms): the first moment sounding, the longest silence, the sounding p95 */
        double *mo = malloc(sizeof(double) * (nfr / 10u + 8u)), last = 0;
        uint32_t i, j, nm = 0;
        r->t1 = -1; r->gap = 0;
        for (i = 40; i <= nfr && mo; i += 10) {
            double a = 0, l;
            for (j = i - 40; j < i; j++) a += fr[j];
            l = a / 40 > 1e-12 ? -0.691 + 10 * log10(a / 40) : -120;
            if (l > -60) {
                if (r->t1 < 0) r->t1 = i / 100.0;
                if (i / 100.0 - last > r->gap) r->gap = i / 100.0 - last;
                last = i / 100.0;
                mo[nm++] = l;
            }
        }
        if (nfr / 100.0 - last > r->gap) r->gap = nfr / 100.0 - last;
        if (r->t1 < 0) r->t1 = 999;
        r->t1s = r->t1;
        qsort(mo, nm, sizeof *mo, cmpd);
        r->lu = nm ? mo[nm - 1 - nm / 20] : -120;
        free(mo);
    }
    if (dbg) { uint32_t i; printf("events:"); for (i = 0; i < nev && i < 200u; i++) printf(" %.1f", ev[i]); printf("\n"); }
    {   /* the events: their rate, their inter-onset spread, a last quarter with none */
        double m = 0, v = 0;
        uint32_t i;
        r->evs = ntot / (double)secs;
        for (i = 1; i < nev; i++) m += ev[i] - ev[i - 1];
        m /= nev > 1 ? nev - 1 : 1;
        for (i = 1; i < nev; i++) v += (ev[i] - ev[i - 1] - m) * (ev[i] - ev[i - 1] - m);
        r->cv = nev > 30 && m > 0 ? sqrt(v / (nev - 1)) / m : -1;   /* (30 gaps at least: else not judged) */
        r->stuck = !late && r->evs * secs * 0.25 >= 3;   /* (a last quarter with none: reported, the resume judges) */
        if (nev && ev[0] < r->t1) r->t1 = ev[0];          /* (the first event, or the first sound: the earlier) */
    }
    r->nps = classic ? 0 : nn / (double)secs;
    r->us_mean = usum / nb;
    r->ncv = nn > 30 ? sqrt(fmax(0, ns2 / (nn - 1) - (ns / (nn - 1)) * (ns / (nn - 1)))) / (ns / (nn - 1)) : -1;
    if (keepfr) { kfr = fr; knfr = nfr; } else free(fr);
    free(ev);
    return 0;
}

/* the level's change over lag (100 ms frames, dB): the mean squared change of a run's 100 ms levels (kfr's) */
static double env_vario(const double *fr, uint32_t nfr, uint32_t lag)
{
    uint32_t n = nfr / 10u, i, j;
    double *l = malloc(sizeof(double) * (n + 1u)), v;
    if (!l) return 0;
    for (i = 0; i < n; i++) {
        double a = 0;
        for (j = 0; j < 10u; j++) a += fr[i * 10u + j];
        l[i] = 10 * log10(a / 10 + 1e-12);
    }
    v = vario(l + 20u, n > 20u ? n - 20u : 0u, lag);      /* (the first 2 s out: the wind rising) */
    free(l);
    return v;
}

/* ---- the unit checks */
static int unit(void)
{
    unsigned m, l, fails = 0;
    uint32_t wrap = 73728u;                               /* the FM-1's song position wrap (192 bars of 1/96 quarters) */
    for (m = 0; m < TX_RATE_N; m++)                       /* the ratio table: exact, clamped, reduced */
        for (l = 0; l < TX_RATE_N; l++) {
            int cap;
            tx_ratio_t r = tx_rate_of(m, l, &cap);
            double want = pow(2, TX_RATE_A[m] + TX_RATE_A[l]) * pow(3, TX_RATE_B[m] + TX_RATE_B[l]), got = (double)r.num / r.den;
            double cl = want < 1 / 256.0 ? 1 / 256.0 : want > 16 ? 16 : want;
            uint8_t pv = tx_rate_pid(r);
            double pw = 128 + 16 * log2(got);
            if (fabs(got - cl) > 1e-12 || cap != (want != cl) || r.den > TX_RATE_MAXDEN || fabs(pv - pw) > 0.6) {
                printf("FAIL ratio %u x %u: %u/%u cap %d pid %u (want %g, pid %.1f)\n", m, l, r.num, r.den, cap, pv, cl, pw);
                fails++;
            }
        }
    {   /* the song position: every reachable ratio below x1, ten hours of ticks at 120 BPM (6.9 M ticks, the wrap crossed
         * 94 times), against a 64-bit reference; continuous (each tick's step is num / den of a tick) */
        static const unsigned dens[] = {2, 3, 4, 6, 8, 9, 12, 16, 18, 24, 27, 32, 36, 48, 64, 72, 96, 128, 144, 192, 256};
        unsigned di, nr = 0;
        for (di = 0; di < sizeof dens / sizeof dens[0]; di++) {
            uint32_t den = dens[di], num;
            for (num = 1; num < den; num++) {
                tx_ratio_t r;
                uint64_t T, n = 96ull * 2 * 3600 * 10;
                int bad = 0;
                if ((num % 2 == 0 && den % 2 == 0) || (num % 3 == 0 && den % 3 == 0)) continue;
                if (num != 1 && num != 3 && num != 9 && num != 2 && num != 4 && num != 8 && num != 16) continue;
                r.num = (uint16_t)num; r.den = (uint16_t)den;
                nr++;
                for (T = 0; T < n && !bad; T += T < 100000u ? 1u : 61u) {   /* (every tick at first, then every 61st) */
                    uint32_t laps = (uint32_t)(T / wrap), pos = (uint32_t)(T % wrap), sub = (uint32_t)((T * 37) & 255u);
                    uint64_t want = (((T << 8) | sub) * num / den) % ((uint64_t)wrap << 8);
                    uint32_t got = tx_rate_pos(r, laps, pos << 8 | sub, wrap);
                    if (got != want) { printf("FAIL pos %u/%u at tick %llu: %u want %llu\n", num, den, (unsigned long long)T, got, (unsigned long long)want); bad = 1; fails++; }
                }
            }
        }
        printf("tx_rate_pos: %u ratios over 10 h of ticks at 120 BPM: %s\n", nr, fails ? "FAIL" : "exact");
    }
    {   /* the generator at /D: its notes D times fewer, its wander D times slower (its activity walk's variogram, sampled once
         * a virtual block, against x1's) */
        static const unsigned st[] = {14, 12, 8, 4, 2, 0};
        unsigned si;
        for (si = 0; si < sizeof st / sizeof st[0]; si++) {
            static tx_gen_t g1, gd;
            tx_ratio_t r = tx_rate_step(st[si]);
            uint32_t D = r.den / r.num, nbk = D > 64u ? 40000u : 150000u, b, notes1 = 0, notesd = 0, ns = 0, sd;
            uint64_t bd;
            tx_gen_ev_t ev[TX_GEN_EV_MAX];
            uint8_t in;
            double *a1 = malloc(sizeof(double) * nbk), *ad = malloc(sizeof(double) * nbk), w1, wd, nr;
            for (sd = 7; sd < 11; sd++) {   /* (four seeds: the flurries' counts swing +-40 % over one run; four keep
                                             * the ratio within its bounds by chance far less often) */
            ns = 0;
            tx_gen_init(&g1, sd); tx_gen_init(&gd, sd);
            tx_gen_param(&g1, TX_GEN_ACTIVITY, 40); tx_gen_param(&gd, TX_GEN_ACTIVITY, 40);
            tx_gen_param(&g1, TX_GEN_RANDOM, 80); tx_gen_param(&gd, TX_GEN_RANDOM, 80);   /* (Poisson or over all along,
                                                 * its wander's dips too: x1 and /D draw alike, the same walk in their
                                                 * time; at 64 a RATE keeps Poisson where x1 steadies: another draw) */
            tx_gen_rate(&gd, r.num, r.den);
            for (b = 0; b < nbk; b++) {
                unsigned ne = tx_gen_block(&g1, TX_BLOCK, ev, TX_GEN_EV_MAX, &in), j;
                a1[b] = g1.a;
                for (j = 0; j < ne; j++) notes1 += ev[j].vel != 0;
            }
            for (bd = 0; bd < (uint64_t)nbk * D; bd++) {
                unsigned ne = tx_gen_block(&gd, TX_BLOCK, ev, TX_GEN_EV_MAX, &in), j;
                for (j = 0; j < ne; j++) notesd += ev[j].vel != 0;
                if ((bd + 1) % D == 0 && ns < nbk) ad[ns++] = gd.a;
            }
            }
            {   /* the change over 1 s and 8 s of x1 against over D x that at /D (its values once a virtual block) */
                double v1 = vario(a1, nbk, 172u), vd = vario(ad, ns, 172u), u1 = vario(a1, nbk, 1378u), ud = vario(ad, ns, 1378u);
                w1 = v1 > 0 ? vd / v1 : 0; wd = u1 > 0 ? ud / u1 : 0;
            }
            nr = notes1 ? (double)notesd / notes1 : 0;
            printf("gen /%-4u %6u x1 blocks (%.0f min): notes %u at x1, %u at /%u over %u x the time (%.2f); walk change "
                   "over D x 1 s / 8 s against x1's over 1 s / 8 s: %.2f / %.2f\n",
                   D, nbk, nbk * (double)TX_BLOCK / TX_FS / 60, notes1, notesd, D, D, nr, w1, wd);
            if (nr < 0.7 || nr > 1.4 || w1 < 0.5 || w1 > 2.0 || wd < 0.5 || wd > 2.0) { printf("FAIL gen /%u\n", D); fails++; }
            free(a1); free(ad);
        }
    }
    {   /* a synced LFO (a sine, 2 BAR) on a slow lane's song position: D times the period, the same curve (its value at
         * D x t the x1 LFO's at t), over a minute of x1 at 120 BPM: the song's ticks counted in laps as mod.c does */
        static const unsigned DD[4] = {4, 64, 192, 256};
        const uint32_t tpb = (uint32_t)((96.0 * 2 * 256 * TX_BLOCK / TX_FS) * 65536.0);   /* ticks Q8 a block, Q16 */
        unsigned i;
        for (i = 0; i < 4; i++) {
            static tx_lfo_t a, b;
            tx_ratio_t r = {1, (uint16_t)DD[i]};
            uint32_t nbk = 60u * TX_FS / TX_BLOCK, bk, ca = 0, cb = 0, laps = 0, pq = 0;
            uint64_t acc = 0;
            int32_t lasta = 0, lastb = 0, maxd = 0;
            int32_t *va = malloc(sizeof(int32_t) * nbk);
            tx_lfo_init(&a, 0, 1); tx_lfo_init(&b, 0, 1);
            tx_lfo_param(&a, TX_LP_SHAPE, 0); tx_lfo_param(&b, TX_LP_SHAPE, 0);
            tx_lfo_param(&a, TX_LP_SYNC, 18); tx_lfo_param(&b, TX_LP_SYNC, 18);   /* (768 ticks: 2 bars) */
            for (bk = 0; bk < nbk; bk++) {               /* x1 */
                uint32_t p = (uint32_t)((acc >> 16) % ((uint64_t)TX_POS_WRAP << 8));
                tx_lfo_block(&a, 64, 127, p);
                va[bk] = a.out; ca += lasta < 0 && a.out >= 0; lasta = a.out;
                acc += tpb;
            }
            acc = 0;
            for (bk = 0; bk < nbk * DD[i]; bk++) {       /* /D, D times as long */
                uint32_t p = (uint32_t)((acc >> 16) % ((uint64_t)TX_POS_WRAP << 8));
                laps = (uint32_t)((acc >> 16) / ((uint64_t)TX_POS_WRAP << 8));
                pq = tx_rate_pos(r, laps, p, TX_POS_WRAP);
                tx_lfo_block(&b, 64, 127, pq);
                cb += lastb < 0 && b.out >= 0; lastb = b.out;
                if (bk % DD[i] == 0u) { int32_t d = b.out - va[bk / DD[i]]; if (d < 0) d = -d; if (d > maxd) maxd = d; }
                acc += tpb;
            }
            printf("lfo /%-4u a synced sine, 2 BAR: %u cycles in 1 min at x1, %u in %u min at /%u; the curve at D x t against x1's "
                   "at t: %d of 32767 at most\n", DD[i], ca, cb, DD[i], DD[i], maxd);
            if (ca != cb || maxd > 700) { printf("FAIL lfo /%u\n", DD[i]); fails++; }
            free(va);
        }
    }
    {   /* DIVIDE stretches time only (the owner's rule: "activity and many are not affected by tempo, just things happen
         * slower"): the same lane, the same ACTIVITY (the generator's, as HOW ACTIVE sets it; HOW MANY untouched), at x1,
         * x4 and /16: its events per second /16 of x1's (two seeds, their sum). The fast side is not a full stretch yet:
         * the generator's notes come x4 (never past its top), but a note's or a held key's own stream keeps its pace, so
         * x4 gives 1 .. 2 x the events (sparks, held: 1 x); judged only as never fewer than x1's nor over 4 x */
        static const unsigned SI[3] = {0, 1, 17};         /* rain on water, water drops (the generator), sparks (pressed) */
        static const unsigned STEP[3] = {16, 20, 8}, SECS[3] = {120, 120, 1920};
        static const double WANT[3] = {1, 4, 1.0 / 16};
        unsigned i, j, sd;
        for (i = 0; i < 3; i++) {
            double ev[3] = {0, 0, 0};
            const snd_t *sn = &SND[SI[i]];
            for (j = 0; j < 3; j++)
                for (sd = 1; sd <= 2; sd++) {
                    res_t r;
                    if (run(sn, STEP[j], 24, sd, SECS[j], &r)) { printf("FAIL stretch %s: no run\n", sn->name); fails++; continue; }
                    ev[j] += r.evs;
                }
            {
                double up = ev[0] > 0 ? ev[1] / ev[0] / WANT[1] : 0, dn = ev[0] > 0 ? ev[2] / ev[0] / WANT[2] : 0;
                printf("stretch %-14s ACTIVITY 24 (the same at every step): ev/s x1 %.3f, x4 %.3f (%.2f of 4 x), /16 %.4f "
                       "(%.2f of 1/16)\n", sn->name, ev[0] / 2, ev[1] / 2, up, ev[2] / 2, dn);
                if (up < 0.24 || up > 1.5 || dn < 0.5 || dn > 1.8) { printf("FAIL stretch %s\n", sn->name); fails++; }
            }
        }
    }
    {   /* DIVIDE is slow motion for a continuous sound too: the wind (a held key, its gusts, its speed's slow walks) at
         * /16 swells and falls as x1 does over 16 x the time; over 1 s it moves far less than x1 over 1 s (the eddies'
         * flutter, an event's own sound, keeps its pace) */
        static const snd_t WC = {"wind", "#wind", 0, {0, 0}};   /* (the wind engine itself: the source's wind adds
                                                  * its bouts below ACTIVITY 64, lulls D x longer too, silent between) */
        const snd_t *sn = &WC;
        double v1[2] = {0, 0}, vd[3] = {0, 0, 0}, q1, q16, qf;
        res_t r;
        keepfr = 1; nogen = 1;
        if (run(sn, TX_RATE_X1, 24, 3, 240, &r)) { printf("FAIL wind: no run\n"); fails++; }
        else { v1[0] = env_vario(kfr, knfr, 10u); v1[1] = env_vario(kfr, knfr, 40u); free(kfr); }
        if (run(sn, 8, 24, 3, 3840, &r)) { printf("FAIL wind: no run\n"); fails++; }
        else { vd[0] = env_vario(kfr, knfr, 160u); vd[1] = env_vario(kfr, knfr, 640u); vd[2] = env_vario(kfr, knfr, 10u); free(kfr); }
        keepfr = 0; nogen = 0;
        q1 = v1[0] > 0 ? vd[0] / v1[0] : 0; q16 = v1[1] > 0 ? vd[1] / v1[1] : 0; qf = v1[0] > 0 ? vd[2] / v1[0] : 0;
        printf("wind /16 a held key, its level's change (dB^2) over 16 s / 64 s against x1's over 1 s / 4 s: %.2f / %.2f "
               "(%.1f / %.1f at x1); over 1 s at /16: %.2f of x1's\n", q1, q16, v1[0], v1[1], qf);
        if (q1 < 0.4 || q1 > 2.5 || q16 < 0.4 || q16 > 2.5 || qf > 0.8) { printf("FAIL wind /16\n"); fails++; }
    }
    printf("%s\n", fails ? "txrate -u: FAIL" : "txrate -u: ok");
    return fails ? 1 : 0;
}

/* ---- -c: the CPU at x16 against the busiest (x1 at ACTIVITY 127, what make tx-budget's worst case covers): the lane's
 * render, host us a block, the best of 3 runs (host noise out), for the busiest sounds */
static int cpu(void)
{
    static const char *const BUSY[] = {"brook", "rain on water", "campfire", "gravel", "field cricket", "stones"};
    static const unsigned ST[4][2] = {{TX_RATE_X1, 127}, {24, 127}, {24, 96}, {24, 64}};
    unsigned i, j, k, sd, worse = 0;
    printf("txrate -c: a lane's render (host us a block, best of 3 runs of 30 s): mean / worst 8-block mean\n");
    printf("%-14s | %15s | %15s | %15s | %15s\n", "sound", "x1 @127", "x16 @127", "x16 @96", "x16 @64");
    for (i = 0; i < sizeof BUSY / sizeof BUSY[0]; i++) {
        double m[4], w[4];
        for (j = 0; j < NSND && strcmp(SND[j].name, BUSY[i]); j++) {}
        if (j >= NSND) continue;
        for (k = 0; k < 4; k++) {
            m[k] = w[k] = 1e9;
            for (sd = 0; sd < 3; sd++) {
                res_t x;
                if (run(&SND[j], ST[k][0], ST[k][1], 77u, 30, &x)) return 1;   /* (the same seed: the same events) */
                if (x.us_mean < m[k]) m[k] = x.us_mean;
                if (x.us_w8 < w[k]) w[k] = x.us_w8;
            }
        }
        printf("%-14s | %6.1f / %6.1f | %6.1f / %6.1f | %6.1f / %6.1f | %6.1f / %6.1f\n", BUSY[i], m[0], w[0], m[1], w[1],
               m[2], w[2], m[3], w[3]);
        for (k = 1; k < 4; k++) worse += w[k] > w[0] * 1.15 + 2.0;
    }
    printf("%s\n", worse ? "txrate -c: x16 costs more than the busiest somewhere (see above)" : "txrate -c: x16 within the busiest's cost");
    return 0;
}

int main(int argc, char **argv)
{
    unsigned secs = 60, lng = 600, seeds = 2, i, si, ri, sd, nr = 9, act = 40;
    unsigned steps[MAXR] = {14, 12, 8, 4, 2, 0, 18, 20, 24};
    const char *filt = 0;
    int fails = 0;
    for (i = 1; i < (unsigned)argc; i++) {
        if (!strcmp(argv[i], "-u")) return unit();
        else if (!strcmp(argv[i], "-c")) return cpu();
        else if (!strcmp(argv[i], "-d")) dbg = 1;
        else if (!strcmp(argv[i], "-s") && i + 1 < (unsigned)argc) secs = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "-l") && i + 1 < (unsigned)argc) lng = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "-n") && i + 1 < (unsigned)argc) seeds = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "-a") && i + 1 < (unsigned)argc) act = (unsigned)atoi(argv[++i]);
        else if (!strcmp(argv[i], "-f") && i + 1 < (unsigned)argc) filt = argv[++i];
        else if (!strcmp(argv[i], "-r") && i + 1 < (unsigned)argc) {
            char *p = argv[++i];
            for (nr = 0; nr < MAXR && *p; ) { steps[nr++] = (unsigned)strtol(p, &p, 10); if (*p == ',') p++; else break; }
        }
    }
    printf("txrate: each sound as a lane at ACTIVITY %u, x1 and the RATE steps, %u seeds, %u s (x1 and the slow steps: %u s)\n",
           act, seeds, secs, lng > secs ? lng : secs);
    printf("%-14s %6s %5s | %8s %6s %7s %5s %5s %6s %7s %7s %6s | %s\n", "sound", "step", "secs", "ev/s", "x", "notes/s", "CV",
           "nCV", "t1", "gap", "LUFS95", "back", "verdict");
    for (si = 0; si < NSND; si++) {
        double ev1 = 0, lu1 = 0, cv1 = -1, t11 = 0, evtop = 0, lutop = -120, nptop = 0, ncvtop = 9, lumax = -120;
        unsigned ai;
        if (filt && !strstr(SND[si].name, filt)) continue;
        for (ai = 0; ai < 3; ai++) {                      /* the busiest (ACTIVITY 127 at x1: a fast step's cap), and
                                                     * the loudest x1 (127, 96, 64: a fast step never over it) */
            static const unsigned AA[3] = {127, 96, 64};
            double lu = -120;
            res_t x;
            for (sd = 0; sd < seeds; sd++) {
                if (run(&SND[si], 16, AA[ai], 0x9E3779B9u * (sd + 1u) + si, secs, &x)) { printf("%s: failed\n", SND[si].name); return 1; }
                if (x.lu > lu) lu = x.lu;
                if (ai) continue;
                evtop += x.evs / seeds; nptop += x.nps / seeds;
                if (x.ncv >= 0 && x.ncv < ncvtop) ncvtop = x.ncv;
            }
            if (!ai) lutop = lu;
            if (lu > lumax) lumax = lu;
        }
        printf("%-14s %6s %5u | %8.3f %6s %7.2f %5s %5.2f %6s %7s %7.1f %6s | top (loudest x1 %.1f)\n", SND[si].name, "x1@127",
               secs, evtop, "", nptop, "", ncvtop < 9 ? ncvtop : -1, "", "", lutop, "", lumax);
        for (ri = 0; ri <= nr; ri++) {                    /* (x1 first: the reference) */
            unsigned stp = ri ? steps[ri - 1] : TX_RATE_X1;
            tx_ratio_t ra = tx_rate_step(stp);
            unsigned sec = ra.num <= ra.den && lng > secs ? lng * (ra.den >= 128u * ra.num ? 4u : 1u) : secs;
            res_t a = {0}, x;
            double t1max = 0, gmax = 0, cvmin = 9, ncvmin = 9, back = 0;
            char nm[12], bk[12];
            const char *v = "ok";
            if (ri && stp == TX_RATE_X1) continue;
            tx_rate_text(ra, nm);
            for (sd = 0; sd < seeds; sd++) {
                if (run(&SND[si], stp, act, 0x9E3779B9u * (sd + 1u) + si, sec, &x)) { printf("%s: failed\n", SND[si].name); return 1; }
                a.evs += x.evs / seeds; a.lu += x.lu / seeds; a.nps += x.nps / seeds;
                if (x.cv >= 0 && x.cv < cvmin) cvmin = x.cv;
                if (x.ncv >= 0 && x.ncv < ncvmin) ncvmin = x.ncv;
                if (x.t1 > t1max) t1max = x.t1;
                if (x.gap > gmax) gmax = x.gap;
                if (back >= 0) back = x.resume < 0 ? -1 : fmax(back, x.resume);
            }
            if (!ri) { ev1 = a.evs; lu1 = a.lu; cv1 = cvmin < 9 ? cvmin : -1; t11 = t1max; }
            {
                double sp = ev1 > 0 && a.evs > 0 ? ev1 / a.evs : 0, late = fmax(2.5, t11 * 1.25 + 0.5);
                int fast = ra.num > ra.den, classic = SND[si].pre[0] == '#';
                if (t1max > late && t1max < 999) v = "LATE";
                else if (back < 0 && ev1 * RESUME_S >= 5) v = "STUCK";   /* (back at x1: none within RESUME_S) */
                else if (fast && (classic ? a.evs > evtop * 1.15 + 0.05 : a.nps > nptop * 1.15 + 0.05)) v = "OVERCAP";
                else if (fast && a.lu > (lumax > lu1 ? lumax : lu1) + 1.5) v = "LOUD";
                else if (!fast && cvmin < 9 && cvmin < 0.9 && (cv1 < 0 ? cvmin < 0.75 : cvmin < cv1 - 0.15)) v = "BEAT";
                else if (fast && ncvmin < 9 && ncvmin < 0.9 && ncvmin < (ncvtop < 9 ? ncvtop : 0.9) - 0.1) v = "BEAT";
                if (strcmp(v, "ok")) fails++;
                if (!ri || fast) snprintf(bk, sizeof bk, "-"); else if (back < 0) snprintf(bk, sizeof bk, "none"); else snprintf(bk, sizeof bk, "%.1f", back);
                printf("%-14s %6s %5u | %8.3f %6.1f %7.2f %5.2f %5.2f %6.2f %7.1f %7.1f %6s | %s%s\n", SND[si].name, nm, sec, a.evs,
                       fast || !ri ? (a.evs > 0 && ev1 > 0 ? a.evs / ev1 : 0) : sp, a.nps, cvmin < 9 ? cvmin : -1,
                       ncvmin < 9 ? ncvmin : -1, t1max, gmax, a.lu, bk, v,
                       !fast && a.lu < lu1 - 3.0 && a.lu > -100 ? " (sparser: quieter moments)" : "");
            }
        }
    }
    printf("%s\n", fails ? "txrate: some FAIL" : "txrate: all ok");
    return fails ? 1 : 0;
}
