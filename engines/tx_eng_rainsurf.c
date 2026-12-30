/* SPDX-License-Identifier: GPL-3.0-only */
/* Textura #3 Rain on surfaces: rain on leaves, a tent, a wooden deck or shingles, a window, a metal roof (research
 * notes 03, 02, 18).
 *
 * While a key is held it rains (velocity: heavier), release lets the shower pass (~3-4 s); a press also drops one big
 * drop near you (key row: lower = bigger drop, 2 .. 6 mm). Physics:
 *   drops    four size classes (0.7-1.2 / 1.2-2.4 / 2.4-4.1 / > 4.1 mm, L21) arriving per m^2 per s as note 02's table
 *            (Marshall-Palmer x Gunn-Kinzer, L15 / L16; log-log in R), times the listening AREA; DROPS shifts the size
 *            mix (drizzle .. convective: the small and big classes x 4^-+1, ours as note 02's Lambda knob).
 *   force    a drop pushes the surface for ~2 D / V with Mitchell's shape F = 3.596 t'^0.5 exp(-3.333 t'),
 *            t' = V t / D, peak 0.85 rho D^2 V^2 at 0.15 D / V, impulse = momentum (L29, L31 / L33): big drops are
 *            louder and darker (corner V / (2 pi 0.3 D)).
 *   every drop is its own event, never a noise bed (the user, 2026-10-25: dense rain must not become a flat hiss):
 *            each lands at its own time, size (+-0.4 octave of D inside its class: pulse length, corner and level) and
 *            place on the surface heard from about 0.5 m: over a disc of the AREA its level falls as 1 / distance,
 *            so the few nearest stand out and the mass behind is softer (p(r) ~ r). The nearest (inside 0.5 m) are full
 *            Mitchell pulses (PARTICLES per block); the others are impulses of the same momentum through their class's
 *            corner (the same low-frequency force, one sample each); past FAR_CAP a block the rest join them with
 *            their power (sqrt of the count), so the cost stays flat.
 *   splash   a drop on a hard wet surface throws a crown of droplets: a bright tick (differentiated, low-passed at the
 *            surface's corner), its share drawn per drop (0.25 .. 2 x: no two drops alike), bigger on wet wood and
 *            metal, little on fabric and leaves (ours, fitted to the references' upper octaves).
 *   surface  a roof or a window is modally dense: a log grid of 8 bands (150 Hz .. 1.7 kHz, half-octave, Q 2-5) whose
 *            gains are the surface's body (fitted per surface to the references: a tent's 0.3-2 kHz drum, a porch's
 *            boards, a window's low panel (its coincidence near 2.7 kHz: the shelf's), a metal roof's flat ring), plus 4
 *            low panel modes at the surface's own frequencies and Q (tent membrane 70-230 Hz; glass Q 120; steel Q 300).
 *            SURFACE moves between the five continuously (bands, modes, splash interpolated).
 *   leaves   a water-repellent leaf gets a second, weaker push from the rebounding jet at 0.44 tau_g,
 *            tau_g = sqrt(rho D^3 / gamma) (gain 0.2, measured < 0.37 when splashing), on the near drops.
 *   inside   heard from under the roof: a low-pass (~600 Hz .. open) (ours).
 *   hail     (HAIL > 0: in place of the rain) ice falling on a metal roof, a car, through leaves, or sleet on a
 *            window. Stones of four size classes (hail 5 / 10 / 18 / 30 mm, sleet's pellets 1.5 .. 5 mm), an
 *            exponential size mix N(D) ~ exp(-D / D0) (D0 3 .. 8 mm by DROPS; sleet 0.8 .. 2 mm), 0.5 .. 500 stones per
 *            m^2 per s by RATE (sleet 5 .. 3000), falling at V = 9 (D / 1 cm)^0.8 m/s (pellets 4 (D / 2 mm)^0.6).
 *            Ice is hard: a Hertz contact of ~25 us (D / 1 cm)^0.84 (V / 9)^-0.2 (a click, bright to the top); its push
 *            ~ the momentum's fourth root, D^0.75 V^0.25 (compressed as the rain's), the biggest at most x 2.
 *            A stone bounces (restitution e 0.3 .. 0.5): it lands again after 2 e V / g x (0.3 .. 1) (its angle), up to
 *            twice, each softer; through leaves it falls on to lower leaves after 50 .. 400 ms. The bigger stones
 *            shatter (the splash path: a spray of ice fragments); no drips, no water. Ice is irregular: a stone meets
 *            the surface at two or three points 0.05 .. 1 ms apart, a struck leaf flaps (a short noise burst), so no
 *            two stones of a sparse fall ring alike (ours). Each kind its own surface, fitted
 *            to hail references (ours): the roof's steel ringing, the car's thin panels over the cabin (low modes
 *            140 .. 450 Hz, Q 60, a bright clank), leaves' crisp slaps, a window's pellets ticking (little body). */
#include "tx_engine.h"
#include "tx_core_trim.h"
#include "tx_core_vary.h"
#include "tx_core_cloud.h"
#include "tx_core_noise.h"

#define OUT_TRIM 8096               /* output gain, Q12 (x the surface's level): a key held 10 s at the defaults -22.7 LUFS
                                    * raw at LEVEL 100, as before the rework (note 18) */

/* no two presses alike (tx_core_vary.h): press level VARY_LO .. VARY_HI, tilt +-VARY_TILT, drift +-VARY_DRIFT
 * (tenths of a dB), the tilt's corner VARY_SPLIT */
#define VARY_LO -130
#define VARY_HI 15
#define VARY_TILT 160
#define VARY_DRIFT 40
#define VARY_SPLIT 3

enum { P_RATE, P_SURFACE, P_DROPS, P_AREA, P_INSIDE, P_HAIL, P_BOUNCE, NP };

static const tx_param_t PARAMS[NP] = {
    {"RATE", 127, 70, TX_TEXT("rain rate R: 0.1 .. 100 mm/h (log): drizzle .. downpour")},
    {"SURFACE", 127, 64, TX_TEXT("leaves | tent | wood (deck, shingles) | glass (window) | metal roof, continuous between")},
    {"DROPS", 127, 64, TX_TEXT("drop sizes: drizzle (small drops) .. convective (big drops: louder, darker); above 64 also drips off eaves and leaves (4-5.5 mm)")},
    {"AREA", 127, 50, TX_TEXT("area heard: 0.1 .. 20 m^2 (log): a few drops near you .. a whole roof (the near few stand out)")},
    {"INSIDE", 127, 0, TX_TEXT("outside .. inside under the roof (low-passed)")},
    {"HAIL", 127, 0, TX_TEXT("rain (0) .. ice, 32 steps each: hail on a metal roof | hail on a car | hail in leaves | sleet on a window "
                     "(SURFACE then unused; RATE: stones per m^2, DROPS: their sizes)")},
    {"BOUNCE", 127, 64, TX_TEXT("ice: soft ground .. bouncing stones (restitution x 0.5 .. 1.5, landing again 1 .. 3 times)")},
};

#define NC 4u
#define NB 8u                      /* the surface's bands (150 Hz .. 1.7 kHz; the bank runs 8 a call: the 4 above,
                                    * to 6.8 kHz, never sounded and were dropped, 2026-10-26: the upper octaves are
                                    * the shelf's and the splash's) */
#define NPANEL 4u
#define LITE_NB 4u                  /* the lite surface's bands (one an octave over the 8; no panel modes) */
#define NSURF 5u
#define TABN 64u
#define CARRY 64u
#define NAMP 32u                   /* the distance law's quantiles */
#define FAR_CAP 48u                /* far drops per class per block, beyond: merged (power) */
#define A_REF 3800                 /* the biggest class's pulse peak (Q15 force units; calibrated by render) */

/* per class: arrivals per m^2 per s at R = 1, 5, 25, 100 mm/h (note 02, L15 x L16), x 100 */
static const uint32_t RATE_TAB[NC][4] = {
    {34000, 97700, 211100, 345000}, {7400, 42800, 159800, 378100}, {80, 1900, 19500, 89400}, {1, 20, 670, 7700}
};
static const uint16_t D_UM[NC] = { 950, 1700, 3100, 5000 };   /* representative diameters */
static const uint16_t V_MM[NC] = { 3850, 5800, 8100, 9100 };  /* terminal speeds (L16), mm/s */

/* the surfaces (note 18: fitted to the references' 1/3-octave spectra, dense rain; ours): band gains (dB, bands at
 * 150 Hz x 2^(i/2)), band Q x4, panel modes (Hz), their Q and gain (dB), the splash into the body and in the air
 * above it (dB, the air's corner in 100 Hz), the
 * drop's own push heard directly (dB), the leaf rebound (Q8), the surface's damping of the top (a 2-pole corner, 100 Hz),
 * its brightness over ~2 kHz (a shelf: 1 + k), its level (dB: every surface
 * equally loud at the defaults, by render) */
typedef struct {
    int8_t g[NB];
    uint8_t q4;
    uint16_t pf[NPANEL];
    uint16_t pq;
    int8_t pg, sp, air;
    uint8_t spc;
    int8_t dir;
    uint8_t reb, top, shelf;
    int8_t lvl;
} surf_t;
static const surf_t SURF[NSURF] = {
    /* leaves: soft ticks, little body, a light mid-high patter */
    {{-40, -19, -17, -31, -26, -30, -40, -40}, 10, {180, 260, 390, 560}, 6, -60, 26, -53, 55, -60, 51, 80, 7, 10},
    /* tent: the fabric drums 0.3-2 kHz, falls fast above 3 kHz; its membrane 70-230 Hz */
    {{-40, -26, -6, -20, -17, -18, -29, -20}, 8, {69, 105, 160, 230}, 6, -60, 21, -70, 50, -60, 0, 28, 3, 11},
    /* wood (boards, shingles): distinct drops on wood, its body 1-2 kHz (the porch, darker above: the cleanest sound) */
    {{7, -16, -11, -14, -14, -17, -27, -40}, 12, {120, 175, 250, 360}, 15, -60, 16, -9, 60, -60, 0, 90, 5, 10},
    /* glass (a window): its panel low, the coincidence near 2.7 kHz, dull above */
    {{19, 16, 12, -8, -2, -4, -3, -6}, 16, {64, 118, 172, 662}, 120, -51, 20, -40, 60, -60, 0, 140, 0, -5},
    /* metal roof: flat 0.2-4 kHz, a steel ring (Q 300) at its panel modes */
    {{-7, -3, -12, -12, -18, -24, -40, -40}, 20, {215, 436, 527, 2083}, 300, -60, 26, -59, 50, -60, 0, 60, 7, 7},
};

/* the ice kinds' surfaces (as SURF; fitted to the hail references; ours): the top open (ice clicks are bright) */
static const surf_t HSURF_T[4] = {
    /* a metal roof under hail: the sheet drumming between its purlins (~70 Hz), the low bands up (the references' 63-250 Hz) */
    {{8, 9, -2, -6, -18, -24, -30, -30}, 20, {70, 215, 436, 2083}, 300, -40, 26, -20, 120, -50, 0, 160, 8, 0},
    /* a car: thin steel panels over the cabin's cavity: low panel modes (90-300 Hz), a clank 1-4 kHz, no shatter heard
     * (the references: dark, their lows 125-500 Hz) */
    {{26, 28, 22, 18, 12, 8, 0, -4}, 16, {90, 140, 210, 300}, 60, -18, 0, -40, 80, -50, 0, 80, 6, 0},
    /* leaves */
    {{-30, -30, -30, -45, -45, -45, -45, -40}, 10, {180, 260, 390, 560}, 6, -70, 26, -26, 80, -70, 0, 160, 12, 0},
    /* a window under sleet: the pellets' ticks in the air, little of the pane; no shelf, the top damped from 6 kHz
     * (the references: +18 / +10 dB at 8 kHz re 500 Hz, falling above; ours had +5 dB too much at 1-2 kHz and above
     * 8 kHz) */
    {{-30, -30, -30, -30, -30, -30, -30, -30}, 16, {64, 118, 172, 662}, 120, -60, 20, 0, 160, -60, 0, 60, 0, 0},
};
#define NHK 4u
static const uint8_t H_SG[4] = { 128, 128, 0, 128 };  /* ice: the fall's surges by kind, x 2^(+-2) at 128 and
                                    * full (sd ~0.6 octave of the rate; the leaves' reference is steady; sleet comes
                                    * in the wind's gusts: its references' 0.5-1 Hz modulation, 48 was 4 dB short) */
#define HSHIFT 6                   /* their tau, 2^6 blocks: 0.37 s (the references' 0.5-4 Hz modulation) */
#define SLEET_NEAR 8u               /* sleet: full pulses a block at most (the pellets are tiny: the rest far; CPU) */
static const surf_t *const HSURF[NHK] = { &HSURF_T[0], &HSURF_T[1], &HSURF_T[2], &HSURF_T[3] };
static const uint8_t H_E[NHK] = { 115, 102, 128, 77 };    /* restitution, Q8 (0.45, 0.4, 0.5: on through the leaves, 0.3) */
static const int8_t H_LVL[NHK] = { -9, -7, 10, 7 };      /* level, dB (by render: -24 .. -27 LUFS at RATE 90) */
static const uint16_t H_D[2][NC] = { {5000, 10000, 18000, 30000}, {1500, 2500, 3500, 5000} };   /* um */
static const uint8_t H_DD[2][NC] = { {5, 6, 10, 14}, {10, 10, 10, 20} };   /* the classes' widths (mm; sleet 0.1 mm) */
#define A_REF_H 24000              /* a 1 cm hailstone's push at 9 m/s (Q15 force units; set by render) */
#define NBQ 24u                    /* bounces in flight */
typedef struct { uint32_t t, f; int32_t a; uint16_t len, n; } bounce_t;   /* lands in t samples; its flight f */

typedef struct {
    tx_cloud_t cloud;
    tx_dcblock_t hp;
    tx_svf_t band[NB], panel[NPANEL];
    int32_t bf[NB], bgin[NB], bg[NB], pf[NPANEL], pgin[NPANEL], pg[NPANEL], bq, pq;
    tx_event_t ev[TX_CLOUD_EV_MAX];
    int16_t tab[TABN + 1];         /* Mitchell's pulse shape, Q15 peak */
    int16_t amp_t[NAMP];           /* the distance law: level at each quantile of the disc, Q15 */
    int32_t ex[TX_BLOCK + CARRY], buf[TX_BLOCK], fb[TX_BLOCK];   /* fb: a class's far impulses, then the splash */
    int32_t flp[NC];               /* the far drops' corner low-passes (Q15) */
    int32_t olp, olp2, olpa;       /* the top's damping and the inside: a 2-pole low-pass */
    int32_t sx1, slp, slp2, spa, spg, airg, dirg, senv, shlp, shk, otrim;
    uint32_t srng;   /* the splash: last input, its low-pass, its coefficient (Q15), gain (Q11); direct (Q11) */
    uint32_t lam_q8[NC];           /* arrivals per second over the AREA, Q8 */
    uint32_t drip_q8;              /* drips off the eaves / leaves per second, Q8 */
    int32_t dtrim;                 /* DROPS' level (Q12): bigger drops and stones louder (see rates) */
    uint32_t len[NC];              /* pulse length (samples) */
    int32_t amp[NC], fca[NC];      /* pulse peak (Q15), the corner as a one-pole (Q15) */
    uint32_t tg[NC];               /* leaves: the rebound delay, samples */
    int32_t wet;                   /* rain on (Q15 ramp) */
    uint32_t mtab;                 /* the pulse's mean over its length, Q15 (a far drop's momentum) */
    uint32_t top;                  /* the surface's top corner, Hz */
    uint8_t p[NP], limit, quiet, reb, near_n, nrain, pad[3];
    int32_t level;
    uint16_t dropped, pad2;
    tx_vary_t vy;
    uint8_t hk, nbq, lite, nbl;    /* the ice kind (0: rain), bounces in flight; the lite surface (hosted: 4 bands,
                                    * no panel modes), the bands run */
    uint8_t bsc, bmax, pad4[2];    /* BOUNCE: the restitution's scale (Q7), the landings a stone has after its first */
    int32_t surge;                 /* ice: the fall's surges (hail comes in bursts: Q15, AR(1) 0.37 s; ours, set to the
                                    * references' 0.5-4 Hz modulation) */
    uint32_t hv[NC];               /* the stones' fall speed by class, mm/s (the bounces' flights) */
    bounce_t bnc[NBQ];
} rain_t;

#define MUL15(a, b) ((((a) >> 15) * (b)) + ((((a) & 0x7FFF) * (b)) >> 15))

static inline int32_t log2_q16(uint32_t x) { return tx_log2_q16(x ? x : 1u); }
static int32_t db_q11(int32_t db10) { return (int32_t)tx_exp2((11 << 16) + db10 * 1089); }   /* tenths of a dB -> Q11 */
static uint32_t corner_a(uint32_t hz) { return 32768u - tx_exp2((15 << 16) - (int32_t)((hz > 20000u ? 20000u : hz) * 862u >> 6)); }

static void build_table(rain_t *s)
{
    unsigned i;
    int32_t peak = 1, v[TABN + 1];
    uint32_t sum = 0;
    for (i = 0; i <= TABN; i++) {                            /* t' = i / 32 (0 .. 2): F ~ sqrt(t') exp(-3.333 t') */
        uint32_t sq = i ? tx_exp2((log2_q16(i) - (5 << 16)) / 2 + (15 << 16)) : 0u;   /* sqrt(i / 32), Q15 */
        uint32_t ex = tx_exp2((15 << 16) - (int32_t)(i * 9849u));   /* exp(-3.333 i / 32) = 2^(-0.1503 i), Q15 */
        v[i] = (int32_t)((sq * ex) >> 15);
        if (v[i] > peak) peak = v[i];
    }
    for (i = 0; i <= TABN; i++) { s->tab[i] = (int16_t)(v[i] * 32767 / peak); sum += (uint32_t)s->tab[i]; }
    s->tab[TABN] = 0;
    s->mtab = sum / TABN;
}

/* the surface now: rows m and m + 1 mixed by fr (Q7) */
static void surface(rain_t *s)
{
    unsigned i, v = s->p[P_SURFACE] * 4u, m = v >> 7, fr = v & 127u;
    const surf_t *a = &SURF[m], *b = &SURF[m + 1u < NSURF ? m + 1u : m];
    if (s->hk) { a = b = HSURF[s->hk - 1u]; fr = 0; }        /* the ice kinds: their own surface */
    int32_t q4 = (a->q4 * (128 - (int32_t)fr) + b->q4 * (int32_t)fr) >> 7;
    int32_t lq = (log2_q16(a->pq) * (128 - (int32_t)fr) + log2_q16(b->pq) * (int32_t)fr) >> 7;
    uint32_t pq = tx_exp2_f(lq);
#define MIX(x, y) (((int32_t)(x) * (128 - (int32_t)fr) + (int32_t)(y) * (int32_t)fr) >> 7)
    if (q4 < 4) q4 = 4;
    if (s->lite || s->hk == NHK) {   /* the lite surface (a host's cheaper rain, under its own sounds; sleet, whose
                      * window is flat over the grid): one band an octave, between two of the grid's 8, at their Q, the
                      * pair's gains summed (their level, by render: within 1 dB on every surface) */
        s->nbl = LITE_NB;
        s->bq = (int32_t)(65536u / (uint32_t)q4);
        for (i = 0; i < LITE_NB; i++) {
            uint32_t hz = tx_exp2_f(473750 + (int32_t)i * 65536 + 16384);
            s->bf[i] = tx_svf_coef_f(hz);
            s->bgin[i] = (int32_t)tx_svf_gin_noise(hz, (uint32_t)q4 * 4u);
            s->bg[i] = (db_q11(MIX(a->g[2 * i], b->g[2 * i]) * 10 + ((int32_t)(2 * i) - 9) * 30)
                        + db_q11(MIX(a->g[2 * i + 1], b->g[2 * i + 1]) * 10 + ((int32_t)(2 * i + 1) - 9) * 30));
        }
    } else {
        s->nbl = NB;
        s->bq = (int32_t)(65536u / (uint32_t)q4);            /* 16384 / Q */
        for (i = 0; i < NB; i++) {
            uint32_t hz = tx_exp2_f(473750 + (int32_t)i * 32768);   /* 150 Hz x 2^(i/2) .. 1.7 kHz */
            s->bf[i] = tx_svf_coef_f(hz);
            s->bgin[i] = (int32_t)tx_svf_gin_noise(hz, (uint32_t)q4 * 4u);
            s->bg[i] = db_q11(MIX(a->g[i], b->g[i]) * 10 + ((int32_t)i - 9) * 30);   /* + 6 dB / oct: a plate radiates
                                                              * better as f rises (below coincidence), then the surface */
        }
    }
    s->pq = (int32_t)(16384u / (pq < 2u ? 2u : pq));
    for (i = 0; i < NPANEL; i++) {
        uint32_t hz = tx_exp2_f(MIX(log2_q16(a->pf[i]) >> 4, log2_q16(b->pf[i]) >> 4) << 4);
        s->pf[i] = tx_svf_coef_f(hz);
        s->pgin[i] = (int32_t)tx_svf_gin_noise(hz, pq * 16u);
        s->pg[i] = db_q11(MIX(a->pg, b->pg) * 10 - (int32_t)i * 15 + 120);
    }
    s->spg = db_q11(MIX(a->sp, b->sp) * 10);
    {   /* the air path runs on the splash already at the bands' scale: its gain re the splash's, Q15 (x 4: the scales) */
        int32_t l = (17 << 16) + (MIX(a->air, b->air) - MIX(a->sp, b->sp)) * 10890;   /* log2 Q16 */
        int32_t r = l >= (15 << 16) ? 32767 : (int32_t)tx_exp2_f(l);
        s->airg = r > 32767 ? 32767 : r;
    }
    s->spa = (int32_t)corner_a((uint32_t)MIX(a->spc, b->spc) * 100u);
    s->dirg = db_q11(MIX(a->dir, b->dir) * 10) * 64;          /* Q15 (the push heard directly, re the bands' input) */
    if (s->dirg > 32767) s->dirg = 32767;
    s->reb = (uint8_t)(s->hk ? 0 : MIX(a->reb, b->reb));    /* (ice through leaves: the bounces) */
    s->top = (uint32_t)MIX(a->top, b->top) * 100u;
    s->shk = MIX(a->shelf, b->shelf);
    s->otrim = (int32_t)(((int64_t)OUT_TRIM * db_q11((MIX(a->lvl, b->lvl) + (s->hk ? H_LVL[s->hk - 1u] : 0)) * 10)) >> 11);
    if (s->otrim > 65535) s->otrim = 65535;
#undef MIX
}

/* a pulse's peak from D and V: A_REF sqrt((D / 5 mm) (V / 9.1 m/s)): the force F_max = 0.85 rho D^2 V^2, compressed to
 * its fourth root (ours: the references' drops vary 1-5 dB, crest 10-13 dB; the D^2 V^2 law gave a 44 dB spread) */
static int32_t peak_of(uint32_t d_um, uint32_t v_mm)
{
    int32_t l = ((log2_q16(d_um) - 805306) + (log2_q16(v_mm) - 862000)) / 2;   /* log2 5000, log2 9100 */
    return (int32_t)tx_exp2(log2_q16(A_REF) + (l > (2 << 16) ? (2 << 16) : l));
}

/* a stone of D um: its fall speed (mm/s), contact (pulse length, samples), push (Q15) and corner, ice kind k (1..4) */
static void stone(unsigned k, uint32_t d_um, uint32_t *v_mm, uint32_t *len, int32_t *amp, int32_t *fca)
{
    int32_t ld = log2_q16(d_um), lv, lt;
    if (k == NHK) lv = 784190 + ((ld - 718654) * 3) / 5;     /* sleet: log2 4000 + 0.6 log2(D / 2 mm) */
    else lv = 860859 + ((ld - 870820) * 4) / 5;              /* hail: log2 9000 + 0.8 log2(D / 10 mm) */
    *v_mm = tx_exp2(lv);
    lt = 9227 + ((ld - 870820) * 21) / 25 - (lv - 860859) / 5;   /* log2(25 us x fs) .. */
    *len = 2u + ((tx_exp2(lt + (8 << 16)) + 128u) >> 8);
    {   /* (m V)^(1/4) re a 1 cm stone at 9 m/s: (3 log2 D + log2 V) / 4 (compressed as the rain's) */
        int32_t l = (3 * (ld - 870820) + (lv - 860859)) / 4;
        *amp = (int32_t)tx_exp2(log2_q16(A_REF_H) + (l > (1 << 16) ? (1 << 16) : l));
    }
    *fca = (int32_t)corner_a(20000u);   /* (every ice class: one corner, one far pass) */
}

static void rates(rain_t *s)
{
    static const int32_t LR[4] = { 0, 152170, 304340, 435412 };   /* log2 1, 5, 25, 100 */
    int32_t lr = -217706 + (int32_t)(s->p[P_RATE] * 5142u);   /* log2(0.1) + v log2(1000) / 127 */
    int32_t la = -217706 + (int32_t)(s->p[P_AREA] * 3896u);   /* log2(0.1 m^2) + v log2(200) / 127 */
    int32_t shift = ((int32_t)s->p[P_DROPS] - 64) * 2048;     /* +-2 octaves of the size mix */
    unsigned c, k;
    /* the level over DROPS: at one rain rate, smaller drops are many more (the volume ~ D^3) but each far quieter;
     * the pushes are compressed (a fourth root), which left drizzle 4 dB over the default and a convective rain 3 dB
     * under it: rain 0.12 dB a step (drizzle -8, convective +8 re the compressed sum: about -4 / +5 dB in all);
     * stones 0.08 (big hail thuds: 3 .. 8 mm D0, about -8 / +5 dB in all) */
    s->dtrim = (int32_t)tx_exp2((12 << 16) + ((int32_t)s->p[P_DROPS] - 64) * (s->hk ? 870 : 1306));   /* 0.08 / 0.12 dB:
                                                                   * x 10885 / 1000 (log2 Q16 a dB is 10885) */
    if (s->hk) {   /* ice: stones per m^2 per s, the size mix exp(-D / D0) over the classes' widths */
        unsigned sl = s->hk == NHK;
        int32_t lf = sl ? 152170 + (int32_t)(s->p[P_RATE] * 4765u) : -65536 + (int32_t)(s->p[P_RATE] * 5143u);   /* log2 5 .. 3000 / 0.5 .. 500 */
        uint32_t d0 = tx_exp2((sl ? 632043 : 756997) + (int32_t)s->p[P_DROPS] * (sl ? 678 : 727));   /* 0.8 .. 2 / 3 .. 8 mm */
        int32_t lw[NC], mx = -(30 << 16), sum = 0;
        for (c = 0; c < NC; c++) {
            uint32_t ratio = ((uint32_t)H_D[sl][c] << 12) / d0;  /* D / D0, Q12 */
            lw[c] = log2_q16(H_DD[sl][c]) - (int32_t)((ratio * 94548u) >> 12);   /* x 1 / ln 2 */
            if (lw[c] > mx) mx = lw[c];
        }
        for (c = 0; c < NC; c++) sum += (int32_t)tx_exp2(lw[c] - mx + (12 << 16));
        for (c = 0; c < NC; c++) {
            uint32_t v;
            int32_t lv = lf + lw[c] - mx + (12 << 16) - log2_q16((uint32_t)sum) + la + (8 << 16);
            s->lam_q8[c] = lv > (26 << 16) ? (1u << 26) : lv < 0 ? 0u : tx_exp2(lv);
            stone(s->hk, H_D[sl][c], &v, &s->len[c], &s->amp[c], &s->fca[c]);
            s->hv[c] = v;
            s->tg[c] = 0;
        }
        s->drip_q8 = 0;
    } else
    for (c = 0; c < NC; c++) {
        int32_t l0, l1, lv;
        uint32_t L, fc;
        k = lr < LR[1] ? 0u : lr < LR[2] ? 1u : 2u;
        l0 = log2_q16(RATE_TAB[c][k]); l1 = log2_q16(RATE_TAB[c][k + 1]);
        lv = l0 + ((((l1 - l0) >> 4) * ((lr - LR[k]) >> 4)) / ((LR[k + 1] - LR[k]) >> 8));   /* log-log, 32-bit */
        lv += la - 435412 + (8 << 16);                       /* / 100 (the table), x area, Q8 */
        lv += c >= 2u ? shift : -shift / 2;                  /* convective: more big drops, fewer small */
        s->lam_q8[c] = lv > (26 << 16) ? (1u << 26) : lv < 0 ? 0u : tx_exp2(lv);
        L = 882u * D_UM[c] / V_MM[c] / 10u;                  /* 2 D / V in samples */
        s->len[c] = L ? L : 1u;
        fc = (uint32_t)V_MM[c] * 531u / D_UM[c];             /* V / (2 pi 0.3 D): (mm/s / um) x 1e3 / 1.885 */
        s->fca[c] = (int32_t)corner_a(fc);
        s->amp[c] = peak_of(D_UM[c], V_MM[c]);
        s->tg[c] = tx_exp2((3 * log2_q16(D_UM[c])) / 2 - 574900);   /* 0.44 tau_g = 0.002287 D_um^1.5 samples */
    }
    if (!s->hk) {   /* drips: water caught above (eaves, gutters, leaves) falls in big drops (Tate: ~4.5 mm off an edge), 0 .. 3 /s
         * by DROPS over 64 x (0.3 + R / 25 mm/h, at most 1.3): the porch's and the window's single drops (ours) */
        int32_t d = (int32_t)s->p[P_DROPS] - 64;
        uint32_t rr = lr > 304340 ? 256u : tx_exp2(lr - 304340 + (8 << 16));   /* R / 25, Q8 */
        s->drip_q8 = d > 0 ? (uint32_t)(d * d) * 768u / 3969u * (77u + rr) >> 8 : 0u;
    }
    {   /* the distance law over the AREA heard from h = 0.5 m: a(u) = 1 / sqrt(1 + (A / pi h^2) u), u the disc's
         * quantile (p(r) ~ r); the nearest (r < h: u < pi h^2 / A) are the full pulses */
        int32_t lk = la + 22605;                             /* log2(A / (pi 0.25)) = log2 A + 0.345 */
        uint32_t kq8 = lk > (20 << 16) ? (1u << 28) : tx_exp2(lk + (8 << 16));   /* k, Q8 */
        unsigned i;
        for (i = 0; i < NAMP; i++) {
            uint32_t x = 256u + (uint32_t)(((uint64_t)kq8 * (2u * i + 1u)) >> 6);   /* 1 + k u, Q8 (/ 2 NAMP) */
            s->amp_t[i] = (int16_t)tx_exp2((15 << 16) - (log2_q16(x) - (8 << 16)) / 2);
            if (s->amp_t[i] < 0) s->amp_t[i] = 32767;
        }
        i = kq8 > 256u ? (uint32_t)((NAMP << 8) / kq8) : NAMP;   /* quantiles inside r < h */
        s->near_n = (uint8_t)(i < 1u ? 1u : i);
    }
}

static void set_param(rain_t *s, unsigned id, unsigned v)
{
    if (id >= NP) return;
    if (v > PARAMS[id].max) v = PARAMS[id].max;
    s->p[id] = (uint8_t)v;
    if (id == P_BOUNCE) {                                    /* (64: e as the kind's, 2 landings more) */
        s->bsc = (uint8_t)(64u + v);
        s->bmax = (uint8_t)(1u + (2u * v + 63u) / 127u);
        return;
    }
    if (id == P_HAIL) {
        s->hk = (uint8_t)(v ? 1u + ((v * NHK) >> 7) : 0u);
        if (s->hk > NHK) s->hk = NHK;
        rates(s);
    }
    if (id == P_SURFACE || id == P_INSIDE || id == P_HAIL) {   /* the top: the surface's damping, or inside the roof */
        uint32_t in = tx_knob_exp_f(127u - s->p[P_INSIDE], 600u, 315000);   /* 600 Hz .. 16.6 kHz */
        if (id != P_INSIDE) surface(s);
        s->olpa = (int32_t)corner_a(in < s->top ? in : s->top);
    } else rates(s);
}

/* a host's cheaper rain (the storm, under its wind and thunder): the lite surface (4 bands, no panel modes), about
 * a third of the surface's cost; on = 1 after init, before the first render */
void tx_rainsurf_lite(void *st, unsigned on)
{
    rain_t *s = (rain_t *)st;
    s->lite = (uint8_t)(on != 0);
    surface(s);
}

static void rain_init(void *st, uint32_t seed)
{
    rain_t *s = (rain_t *)st;
    uint8_t *b = (uint8_t *)st;
    unsigned i;
    tx_zero(b, sizeof *s);
    tx_cloud_init(&s->cloud, seed);
    tx_cloud_burst(&s->cloud, 1, 0);
    tx_cloud_rate(&s->cloud, 0);
    build_table(s);
    s->srng = seed * 2654435761u + 77u;
    if (!s->srng) s->srng = 1u;
    s->limit = 16;
    for (i = 0; i < NP; i++) set_param(s, i, PARAMS[i].def);
    s->level = tx_level_q15(100);
    s->quiet = 1;
    tx_vary_init(&((rain_t *)st)->vy, seed, VARY_LO, VARY_HI, VARY_TILT, VARY_DRIFT, VARY_SPLIT);
}

static void rain_key(void *st, uint8_t note, uint8_t vel, uint8_t on)
{
    if (on && vel) tx_vary_press(&((rain_t *)st)->vy);
    tx_cloud_key(&((rain_t *)st)->cloud, note, vel, on);
}

static void rain_param(void *st, uint8_t id, uint8_t val)
{
    rain_t *s = (rain_t *)st;
    if (id == TX_PID_RATE) tx_vary_rate(&s->vy, val);       /* (DIVIDE: the drift slower too) */
    if (tx_cloud_keyat(&s->cloud, id, val) || tx_cloud_rateat(&s->cloud, id, val)) return;   /* (TX_PID_KEYAT, TX_PID_RATE) */
    if (id == TX_PID_PARTICLES) s->limit = (uint8_t)(val < 1u ? 1u : val > 32u ? 32u : val);
    else if (id == TX_PID_LEVEL) s->level = tx_level_q15(val > 127u ? 127u : val);
    else set_param(s, id, val);
}

/* one drop: a Mitchell pulse (length len samples, peak a, Q15) into the excitation at off */
static void pulse(rain_t *s, unsigned off, uint32_t len, int32_t a)
{
    uint32_t pos = 0, step = ((uint32_t)TABN << 16) / (len ? len : 1u);
    unsigned j = off;
    while (pos < ((uint32_t)TABN << 16) && j < TX_BLOCK + CARRY) {
        uint32_t k = pos >> 16, fr = (pos >> 8) & 255u;
        int32_t v = s->tab[k] + (((s->tab[k + 1] - s->tab[k]) * (int32_t)fr) >> 8);
        s->ex[j++] += (v * (a >> 4)) >> 5;                   /* Q15 x Q11 >> 5 -> Q21 (the bands' input: Q23 / 4) */
        pos += step;
    }
}

/* a hailstone's contact: ice is irregular, so a stone meets the surface at two or three points, 0.05 .. 1 ms
 * apart (log-uniform), the later ones 0.15 .. 0.8 of the first. Each stone's own comb over the surface's response: a
 * lone stone's ring no longer repeats one waveform (it did: 30-57 % of the pairs of a sparse fall correlated > 0.95) */
#define LEAF_G 16384                /* a leaf's burst re the stone's push, Q15 (0.5) */
static void contact(rain_t *s, tx_rng_t *r, unsigned off, uint32_t len, int32_t a, int sparse)
{
    uint32_t x = tx_rand(r);
    unsigned i, m = 1u + (x & 1u);                           /* further contacts: 1 or 2 */
    if (len) pulse(s, off, len, a); else s->ex[off] += a * 64;   /* (len 0: a far stone, its momentum at once, Q15) */
    if (s->hk == 3u && sparse) {                             /* through leaves: the struck leaf flaps, a burst of its
                                                              * own (0.45 .. 1.9 ms of noise, decaying): every leaf
                                                              * another (a dense fall is a blur: none, CPU) */
        unsigned j, L = 20u + (x >> 26);
        if (off + L > TX_BLOCK + CARRY) L = TX_BLOCK + CARRY - off;   /* (the carry's end: >= 64 left) */
        int32_t e = (int32_t)(((int64_t)a * LEAF_G) >> 15) >> 4, dk = 32768 - (int32_t)(98304u / L);
        for (j = 0; j + 1u < L; j += 2u) {                   /* (two samples a draw; 32-bit products) */
            uint32_t z = tx_rand(r);
            s->ex[off + j] += ((int32_t)(int16_t)(z >> 16) * e) >> 5;
            s->ex[off + j + 1u] += ((int32_t)(int16_t)z * e) >> 5;
            e = MUL15(e, dk); e = MUL15(e, dk);
        }
    }
    for (i = 0; i < m; i++) {
        uint32_t y = tx_rand(r);
        unsigned d = tx_exp2((int32_t)(((y >> 16) * 283u) >> 6) + (16 << 16)) >> 15;   /* 2 .. ~43 samples */
        int32_t g = 4915 + (int32_t)(((y & 0xFFFFu) * 21299u) >> 16);   /* 0.15 .. 0.8, Q15 */
        off += d;
        if (off + (len ? len : 1u) > TX_BLOCK + CARRY) break;   /* (only whole contacts: none cut at the carry's end) */
        if (len) pulse(s, off, len, (int32_t)(((int64_t)a * g) >> 15));
        else s->ex[off] += (int32_t)(((int64_t)a * g) >> 15) * 64;
    }
}

/* a drop's splash: 0.25 .. 2.8 x its push, log-uniform (one drop thuds, the next splashes bright: the references'
 * drops spread 1-2.6 octaves in centroid); its crown's droplets land over ~1 ms (the spray: below) */
static void splash(rain_t *s, uint32_t r, unsigned off, int32_t a)
{
    int32_t sh = (int32_t)tx_exp2((int32_t)((r >> 22) & 1023u) * 224 + (8 << 16));   /* 2^-2 .. 2^1.5, Q10 (log-uniform) */
    int32_t v = (a * sh) >> 2;                               /* (Q15 x Q10 >> 2 -> Q23: as a push's peak) */
    (void)r;
    s->fb[off] += (int32_t)(((int64_t)v * s->spg) >> 13);    /* into the bands' scale (Q21) */
}

/* a stone landed: it bounces (up to twice), landing again after 2 e V / g x (0.3 .. 1), softer by sqrt(e) (through
 * leaves: on to lower leaves after 50 .. 400 ms) */
static void bounce(rain_t *s, uint32_t r, uint32_t v_mm, uint32_t len, int32_t a, unsigned left)
{
    bounce_t *b;
    uint32_t e, t;
    if (!left || s->nbq >= NBQ || a < 64) return;
    e = (H_E[s->hk - 1u] * (uint32_t)s->bsc) >> 7;
    e = e > 230u ? 230u : e;
    if (s->hk == 3u) t = 2205u + ((r >> 16) * 15435u >> 16);  /* 50 .. 400 ms */
    else t = ((((v_mm * e) >> 8) * 9u) * (77u + ((r >> 24) * 179u >> 8))) >> 8;   /* 2 e V / g x fs = 9 e V (x 0.3 .. 1) */
    b = &s->bnc[s->nbq++];
    b->t = t; b->f = t;
    b->a = (int32_t)((a * (int32_t)(e + 96u)) >> 9);          /* ~ sqrt(e) */
    b->len = (uint16_t)(len + 1u);
    b->n = (uint16_t)(left - 1u);
}

/* the far drops of classes c and c + 1 through their corners (b0: c's impulses, b1: c + 1's), into ex; on: the
 * classes with a pass to run (far: drops or a corner not at rest), far: each class's far drops. The two side by side
 * when both run (one read and write of ex a sample: the same sum); the impulses cleared */
#if NC != 4u
#error "corners: the classes run in pairs (0, 1) and (2, 3)"
#endif
static void corners(rain_t *s, int32_t *ex, int32_t *b0, int32_t *b1, unsigned c, unsigned on, const uint32_t *far,
                    unsigned n)
{
    unsigned j, a = on >> c & 1u, b = on >> (c + 1u) & 1u;
    int32_t l0 = s->flp[c], l1 = s->flp[c + 1u], f0 = s->fca[c], f1 = s->fca[c + 1u];
    if (a && b)
        for (j = 0; j < n; j++) {
            int32_t d0 = b0[j] - l0, d1 = b1[j] - l1;
            l0 += MUL15(d0, f0);
            l1 += MUL15(d1, f1);
            ex[j] += l0 * 64 + l1 * 64;                      /* Q15 -> Q21 */
            b0[j] = 0; b1[j] = 0;
        }
    else {
        int32_t *bi = a ? b0 : b1, l = a ? l0 : l1, fa = a ? f0 : f1;
        for (j = 0; j < n; j++) {
            int32_t d = bi[j] - l;
            l += MUL15(d, fa);
            ex[j] += l * 64;
            bi[j] = 0;
        }
        if (a) l0 = l; else l1 = l;
    }
    if (a) { if (!far[c] && l0 > -16 && l0 < 16) l0 = 0; s->flp[c] = l0; }
    if (b) { if (!far[c + 1u] && l1 > -16 && l1 < 16) l1 = 0; s->flp[c + 1u] = l1; }
}

TX_AUDIO_CODE static void rain_render(void *st, int32_t *mix, unsigned n)
{
    rain_t *s = (rain_t *)st;
    tx_rng_t *r = &s->cloud.rng;
    unsigned k, i, j, c, nexp = 0, nlim, farall = 0, sparse = 0;
    int32_t *ex = s->ex, *buf = s->buf, *fb = s->fb, any = 0;
    uint16_t d0 = s->dropped;
    if (n > TX_BLOCK) n = TX_BLOCK;
    for (j = 0; j < n; j++) buf[j] = 0;
    k = tx_cloud_block(&s->cloud, s->ev, n);
    if (!k && s->quiet && !tx_cloud_held(&s->cloud)) return;   /* silent and nothing new: nothing to compute */
    for (i = 0; i < k; i++) {                                /* a press: one big drop near you (2 .. 6 mm by key) */
        const tx_event_t *e = &s->ev[i];
        if (s->hk && !s->wet) {   /* pressed from calm: the fall's first stone, one of its own (its class drawn by
                                   * the size mix, its size and distance as the fall's), at once. A big stone near you
                                   * here opened a lane louder than its fall went on (a car: +3.6 dB, -11 dBFS peaks) */
            uint32_t x = tx_rand(r), y = tx_rand(r), tot = 0, pick, v;
            unsigned u = x & (NAMP - 1u);
            int32_t sz = (int32_t)tx_exp2((int32_t)((x >> 5) & 32767u) * 4 + (14 << 16)), a, ad;   /* 0.5 .. 2 x its class */
            uint32_t len;
            for (c = 0; c < NC; c++) tot += s->lam_q8[c] >> 8;
            pick = tot ? tx_rand_below(r, tot) : 0u;
            for (c = 0; c + 1u < NC && pick >= (s->lam_q8[c] >> 8); c++) pick -= s->lam_q8[c] >> 8;
            a = (int32_t)(((int64_t)s->amp[c] * s->level) >> 15);
            a = (int32_t)(((int64_t)a * sz) >> 15);
            ad = a < 65536 ? (a * s->amp_t[u]) >> 15 : ((a >> 1) * s->amp_t[u]) >> 14;
            len = (s->len[c] * (uint32_t)(sz >> 7)) >> 8;
            if (len > CARRY) len = CARRY;
            v = s->hv[c];
            contact(s, r, e->offset, len, ad, 1);
            if (c >= 2u || (y & 3u) == 0u) splash(s, y, e->offset, ad);
            bounce(s, y, v, len, ad, s->bmax);
            continue;
        }
        if (s->hk) {   /* a big stone near you: hail 12 .. 40 mm by key (lower: bigger), sleet 3 .. 6 mm (into a fall
                        * that is on) */
            uint32_t v, len, D;
            int32_t a, fca, lo = s->hk == NHK ? 701223 : 917589, sp = s->hk == NHK ? 65536 : 113770;   /* log2 3 / 12 mm, + 1 / 1.74 oct */
            int32_t dl = lo + ((84 - (int32_t)(e->note < 48 ? 48 : e->note > 84 ? 84 : e->note)) * sp) / 36 - (tx_vary_tone(&s->vy) >> 3);
            D = tx_exp2(dl);
            stone(s->hk, D, &v, &len, &a, &fca);
            a = a * e->vel * e->vel / 16129;                    /* (<= 2^16 x 2^14: 32-bit) */
            a = (int32_t)(((int64_t)a * s->level) >> 15);
            contact(s, r, e->offset, len, a, 1);
            splash(s, tx_rand(r), e->offset, a);
            bounce(s, tx_rand(r), v, len, a, s->bmax);
            continue;
        }
        {
        int32_t dl2 = 718615 + (60 - (int32_t)e->note) * 3641 - (tx_vary_tone(&s->vy) >> 2);   /* brighter = smaller drops */
        uint32_t D = tx_exp2(dl2 < 718615 ? 718615 : dl2 > 822500 ? 822500 : dl2), L = 882u * D / 9100u / 10u;
        int32_t a = peak_of(D, 9100u) * e->vel * e->vel / 16129;   /* (<= 2^16 x 2^14: 32-bit) */
        a = (int32_t)(((int64_t)a * s->level) >> 15);
        pulse(s, e->offset, L, a);
        }
    }
    if (s->nbq) {   /* the bounces landing in this block (a bounce landing again within it: another pass, on its own
                     * sample, not at the next block's start) */
        unsigned q = 0, pass, land = 1;
        for (pass = 0; land && pass < 4u; pass++) {
        land = 0; q = 0;
        for (i = 0; i < s->nbq; i++) {
            bounce_t b = s->bnc[i];
            if (b.t < n) {
                uint32_t x = tx_rand(r);
                if (s->hk) contact(s, r, b.t, b.len, b.a, 1); else pulse(s, b.t, b.len, b.a);
                if ((x & 3u) == 0u) splash(s, x, b.t, b.a >> 1);
                if (s->hk && b.n) {                  /* it bounces again, its flight x e (the queue compacts in place) */
                    uint32_t e = (H_E[s->hk - 1u] * (uint32_t)s->bsc) >> 7, f;
                    e = e > 230u ? 230u : e;
                    f = s->hk == 3u ? 2205u + ((x >> 16) * 15435u >> 16) : (b.f * e) >> 8;
                    bounce_t *nb = &s->bnc[q];
                    nb->t = b.t + f; nb->f = f;              /* (from this block's start: it may land in it) */
                    nb->a = (int32_t)((b.a * (int32_t)(e + 96u)) >> 9);
                    nb->len = (uint16_t)(b.len + 1u); nb->n = (uint16_t)(b.n - 1u);
                    if (nb->a >= 64) { land |= nb->t < n; q++; }
                }
            } else { s->bnc[q] = b; q++; }
        }
        s->nbq = (uint8_t)q;
        }
        for (i = 0; i < s->nbq; i++) s->bnc[i].t = s->bnc[i].t >= n ? s->bnc[i].t - n : 0u;   /* (to the next block) */
    }
    {   /* rain: on while a key is held; released, the shower passes over ~3-4 s (session 5: no hard stop) */
        unsigned held = tx_cloud_held(&s->cloud);
        s->wet += held ? (32768 - s->wet) >> 4 : -((s->wet >> 7) + 1);   /* (released: tau 0.74 s, the rate thins) */
        if (s->wet < 0) s->wet = 0;
    }
    for (j = 0; j < n; j++) fb[j] = 0;
    nlim = s->hk == NHK && s->limit > SLEET_NEAR ? SLEET_NEAR : s->limit;   /* (sleet: its tiny pellets, CPU) */
    if (s->hk && tx_cloud_tick(&s->cloud)) {                 /* ice: the fall surging (DIVIDE below x1: that much slower) */
        s->surge += ((tx_rand_s15(r) * 3) >> (HSHIFT / 2 + 2)) - (s->surge >> HSHIFT);
        s->surge = s->surge > 32767 ? 32767 : s->surge < -32767 ? -32767 : s->surge;
    }
    if (s->hk) {                                             /* ice: under 64 stones a second the stones are heard one
                                                              * by one (each its own contacts), over it a blur */
        uint32_t t = 0;
        for (c = 0; c < NC; c++) t += s->lam_q8[c] >> 8;
        sparse = t < 64u;
    }
    if (s->wet) {
        int32_t b2[TX_BLOCK];                                /* (the odd classes' far impulses: two classes a pass) */
        uint32_t farc[NC];
        unsigned on = 0, b2z = 0;
        uint32_t sg = s->hk ? tx_exp2(((s->surge * (int32_t)H_SG[s->hk - 1u]) >> 5) + (12 << 16)) : 4096u;   /* Q12 */
        for (c = 0; c < NC; c++) {
            int32_t *bc = !s->hk && (c & 1u) ? b2 : buf;
            if (c == 2u && (on & 3u)) corners(s, ex, buf, b2, 0u, on, farc, n);   /* (classes 0, 1: buf free again) */
            uint32_t lam = tx_cloud_thin(&s->cloud, (uint32_t)(((((uint64_t)s->lam_q8[c] * (uint32_t)s->wet) >> 15) * sg) >> 12));
                                                             /* (DIVIDE below x1: the drops that much rarer) */
            uint32_t mu_q8 = (lam >> 4) * n / 2756u;           /* drops expected in this block, Q8 (fs / 16 = 2756) */
            int32_t a = (int32_t)(((int64_t)s->amp[c] * s->level) >> 15);
            int32_t mom = (int32_t)(((uint64_t)(uint32_t)a * s->len[c] * s->mtab) >> 15);   /* a far drop's momentum (Q15 x samples) */
            int32_t fg = 256;
            uint32_t want = 0, far = 0;
            if (!mu_q8 && lam && lam < (1u << 20)) {         /* (under one Q8 step: drawn as 0 or 1 at that mean, so a
                                                              * stray stone or drop still falls, never none) */
                uint32_t x = (lam * n) >> 4;                 /* (< 2756 x 16 here: 32-bit) */
                mu_q8 = tx_rand_below(r, 2756u) < x ? 1u : 0u;
            }
            if (mu_q8 >= (8u << 8)) want = (mu_q8 + (tx_rand(r) >> 24)) >> 8;   /* dense: the mean (a Poisson's spread is small) */
            else if (mu_q8) {                                /* sparse: a Poisson count (exponential gaps in blocks) */
                uint32_t mean = 65536u / mu_q8, acc = tx_cloud_exp_q8(&s->cloud, mean);
                while (acc < 256u && want < 64u) { want++; acc += tx_cloud_exp_q8(&s->cloud, mean); }
            }
            if (!want && !s->flp[c]) continue;
            if (bc == b2 && !b2z) { for (j = 0; j < n; j++) b2[j] = 0; b2z = 1; }   /* (zeroed at first use) */
            if (want > FAR_CAP) {                            /* past the cap: the rest join with their power */
                fg = (int32_t)tx_exp2((log2_q16((want << 8) / FAR_CAP) - (8 << 16)) / 2 + (8 << 16));   /* sqrt, Q8 */
                s->dropped = (uint16_t)(s->dropped + (want - FAR_CAP));
                want = FAR_CAP;
            }
            for (i = 0; i < want; i++) {
                uint32_t x = tx_rand(r), y = tx_rand(r);
                unsigned off = ((x >> 16) * n) >> 16, u = x & (NAMP - 1u);
                int32_t sz = (int32_t)tx_exp2((int32_t)((x >> 5) & 32767u) * 4 + (14 << 16));   /* its own size: 0.5 .. 2 x its class (log) */
                int32_t ai = (int32_t)(((int64_t)a * sz) >> 15), ad = ai < 65536 ? (ai * s->amp_t[u]) >> 15 : ((ai >> 1) * s->amp_t[u]) >> 14;   /* (ice: ai to 2^17) */
                if (u < s->near_n && nexp < nlim) {              /* near: a full pulse of its own length */
                    uint32_t len = (s->len[c] * (uint32_t)(sz >> 7)) >> 8;
                    if (len > CARRY) len = CARRY;
                    if (s->hk) contact(s, r, off, len, ad, sparse); else pulse(s, off, len, ad);
                    if (s->reb && off + s->tg[c] + len < TX_BLOCK + CARRY)   /* leaves: the rebound */
                        pulse(s, off + s->tg[c], len, (ad * s->reb) >> 8);
                    if (s->hk) bounce(s, y, s->hv[c], len, ad, s->bmax);
                    nexp++;
                } else {                                     /* far: its momentum at once, through the corner below */
                    int32_t m = (int32_t)(((int64_t)mom * sz) >> 15);
                    m = (int32_t)(((int64_t)m * s->amp_t[u] * fg) >> 23);
                    if (sparse) contact(s, r, off, 0u, m, 1);  /* (ice, a sparse fall: each far stone its
                                                              * own contacts, straight in; dense, a blur: CPU) */
                    else bc[off] += m;                       /* (buf, b2: this class's impulses, ice: every class's
                                                              * in buf; Q15) */
                    far++;
                }
                if (!s->hk || c >= 2u || (y & 3u) == 0u) splash(s, y, off, (ad * fg) >> 8);   /* (ice: the big ones shatter) */
            }
            if (s->hk) { farall |= far; if (c) s->flp[c] = 0; continue; }   /* (ice: one pass below) */
            if (!far && !s->flp[c]) continue;                /* (no far drop and the corner at rest: nothing to add) */
            on |= 1u << c; farc[c] = far;                    /* (the far drops through their class's corner: below,
                                                              * two classes a pass) */
        }
        if (on & 12u) corners(s, ex, buf, b2, 2u, on, farc, n);
        if (s->hk && (farall || s->flp[0])) {               /* ice: the far stones of every class through the one
                                                              * corner (the four classes' sum, one pass: CPU) */
            int32_t lp = s->flp[0], fa = s->fca[0];
            for (j = 0; j < n; j++) {
                int32_t d = buf[j] - lp;
                lp += MUL15(d, fa);
                ex[j] += lp * 64;
                buf[j] = 0;
            }
            if (!farall && lp > -16 && lp < 16) lp = 0;
            s->flp[0] = lp;
        }
        if (s->drip_q8) {                                    /* the drips: each its own size, fall and place */
            uint32_t mu_q8 = tx_cloud_thin(&s->cloud, (uint32_t)(((uint64_t)s->drip_q8 * (uint32_t)s->wet * n) >> 15)), d = 0;
            mu_q8 /= 44100u;                                 /* (thinned: DIVIDE below x1) */
            if (mu_q8) {
                uint32_t mean = 65536u / mu_q8, acc = tx_cloud_exp_q8(&s->cloud, mean);
                while (acc < 256u && d < 4u) {
                    uint32_t x = tx_rand(r), y = tx_rand(r);
                    uint32_t D = 4000u + ((x >> 20) & 1023u) * 3u / 2u, V = 3000u + ((x >> 8) & 4095u);   /* 4-5.5 mm, 3-7 m/s */
                    uint32_t L = 882u * D / V / 10u;
                    int32_t a = (int32_t)(((int64_t)peak_of(D, V) * s->level * (int32_t)(V >> 6)) >> 21);   /* x 4 V / 4 m/s: a drip
                                                              * is near and big, its push 20-30 dB over a raindrop's (D^2 V^2) */
                    unsigned off = (x & 255u) * n >> 8;
                    a = (a * s->amp_t[(x >> 3) & 15u]) >> 15;    /* nearer half of the area */
                    pulse(s, off, L > CARRY ? CARRY : L, a);
                    splash(s, y, off, a * 2);                    /* a big crown: a drip cracks on a wet board */
                    nexp++; d++;
                    acc += tx_cloud_exp_q8(&s->cloud, mean);
                }
            }
        }
    } else
        for (c = 0; c < NC; c++) s->flp[c] = 0;
    {   /* the splashes' spray: each crown's droplets land over ~0.7 ms (an envelope of tiny random impacts, decaying
         * 1/32 a sample), never a single-sample click; nothing between the drops */
        int32_t e = s->senv;
        uint32_t x = s->srng;
        for (j = 0; j < n; j++) {
            e += fb[j] - (e >> 5);
            x ^= x << 13; x ^= x >> 17; x ^= x << 5;
            fb[j] = (((int32_t)(x >> 16) - 32768) * (e >> 13)) >> 2;   /* (32-bit: |e| < 2^28) */
        }
        if (e < 32) e = 0;
        s->senv = e; s->srng = x;
    }
    /* the surface: 8 bands + its panel modes, rung by the pushes and the splashes; the push heard directly; the
     * splash's droplets in the air above the bands */
    for (j = 0; j < n; j++) {
        buf[j] = MUL15(ex[j], s->dirg);
        ex[j] += fb[j];
        any |= ex[j];
    }
    tx_svf_bank_add_g(s->band, s->bf, s->bq, s->bgin, s->bg, s->nbl, ex, buf, n);
    if (!s->lite) tx_svf_bank_add_g(s->panel, s->pf, s->pq, s->pgin, s->pg, NPANEL, ex, buf, n);   /* (lite: none, 0.2 dB) */
    {   /* a shelf: up to +24 dB over ~2 kHz (x + k (x - lp)), so the bands' own gains stay in their range (the surfaces'
         * upper octaves are 20-50 dB over a raindrop's force spectrum there); the splash's droplets in the air (d/dt: bright,
         * then the corner, 2 poles); the top's damping / inside (2 poles, 32-bit split products): one pass */
        int32_t sl = s->shlp, k = s->shk;
        int32_t x1 = s->sx1, lp = s->slp, lp2 = s->slp2, a = s->spa, g = s->airg;   /* (the air re the splash, Q15) */
        int32_t ol = s->olp, ol2 = s->olp2, oa = s->olpa, anyx = 0;
        for (j = 0; j < n; j++) {
            int32_t v = buf[j], d = fb[j] - x1;
            sl += MUL15(v - sl, 8960); v += k * (v - sl);
            x1 = fb[j];
            lp += MUL15(d - lp, a);
            lp2 += MUL15(lp - lp2, a);
            v += MUL15(lp2, g);
            anyx |= x1;
            ol += MUL15(v - ol, oa); ol2 += MUL15(ol - ol2, oa); buf[j] = ol2;
        }
        if (!any && sl > -64 && sl < 64) sl = 0;
        s->shlp = sl;
        any |= anyx;
        if (!any && lp > -64 && lp < 64 && lp2 > -64 && lp2 < 64) lp = lp2 = 0;
        s->sx1 = x1; s->slp = lp; s->slp2 = lp2;
        if (ol > -64 && ol < 64 && ol2 > -64 && ol2 < 64 && !any) ol = ol2 = 0;
        s->olp = ol; s->olp2 = ol2;
    }
    for (j = 0; j < CARRY; j++) { ex[j] = ex[n + j]; ex[n + j] = 0; }   /* the pulses' tails */
    for (j = CARRY; j < n; j++) ex[j] = 0;
    tx_vary_block(&s->vy, buf, n);
    tx_trim(buf, n, (int32_t)(((int64_t)s->otrim * s->dtrim) >> 12));
    tx_dcblock_add(&s->hp, buf, mix, n);
    s->cloud.last_dropped = (uint16_t)(s->cloud.last_dropped + (uint16_t)(s->dropped - d0));
    {
        int32_t z = s->hp.x1 | s->hp.y1 | s->wet | s->nbq | s->olp | s->olp2 | s->slp | s->slp2 | s->sx1 | s->senv | s->shlp | !tx_svf_bank_quiet(s->band, NB)
                    | !tx_svf_bank_quiet(s->panel, NPANEL);
        for (j = 0; j < CARRY; j++) z |= ex[j];
        for (c = 0; c < NC; c++) z |= s->flp[c];
        s->quiet = (uint8_t)(tx_cloud_idle(&s->cloud) && !z);
    }
    s->nrain = (uint8_t)(nexp > 255u ? 255u : nexp);
}

static void rain_stats(const void *st, tx_stats_t *o)
{
    const rain_t *s = (const rain_t *)st;
    o->particles = s->nrain;
    o->limit = s->limit;
    o->events = s->cloud.last_events;
    o->dropped = s->cloud.last_dropped;
    o->steals = 0;
    o->total = s->cloud.total;
    o->quiet = s->quiet;
}

/* the worst case: a downpour of big drops on a metal roof (bands + panel modes), the near pulses at the limit */
static const char SCENE_MAX[] =
    TX_TEXT("0 particles 32\n0 param RATE 127\n0 param DROPS 127\n0 param AREA 127\n0 param SURFACE 127\n0 param INSIDE 64\n"
    "0 on 53 127\n0 on 60 127\n0 on 67 127\n0 on 79 127\n1000 on 53 127\n2000 param AREA 40\n"
    "3000 off 53\n3000 off 60\n3000 off 67\n3000 off 79\n"
    "4000 end\n");

const tx_engine_t tx_eng_rainsurf = {
    "rainsurf", TX_TEXT("#3 Rain on surfaces"), NP, PARAMS, 32, 16, TX_STATE_SIZE(rain_t), SCENE_MAX,
    rain_init, rain_key, rain_param, rain_render, rain_stats,
};
