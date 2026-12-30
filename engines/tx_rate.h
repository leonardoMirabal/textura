/* SPDX-License-Identifier: GPL-3.0-only */
/* Textura RATE: a lane's time, slower or faster. RATE changes when things happen, never what they sound like.
 *
 *   the steps      25 musical ratios, 2^n and 3 x 2^n and their reciprocals: /256 /192 /128 /96 /64 /48 /32 /24 /16 /12
 *                  /8 /6 /4 /3 /2 /1.5 x1 x1.5 x2 x3 x4 x6 x8 x12 x16 (neighbours 3:2 or 4:3 apart). DIVIDE (the master) and
 *                  each lane's offset take the same list; a lane plays at master x lane, an exact ratio 2^a 3^b clamped
 *                  to /256 .. x16 (tx_rate_of)
 *   below x1       everything between a lane's events slows by the ratio: its generator's notes and slow wander
 *                  (tx_core_gen: tx_gen_rate), the engine's streams, bouts, gusts and LIFE (TX_PID_RATE), a classic
 *                  engine's presses, the lane's groove pulse, and the synced LFOs and the envelopes that move only it.
 *                  What happens inside an event (pitch, size, decay, a call's pulses, a song's syllables, a cascade) and
 *                  its first event after a start (0.15 .. 2.5 s) keep real time
 *   above x1       only the generator's notes and a classic engine's presses come faster, never past the lane's own
 *                  busiest (its activity at the top); the rest stays exactly as at x1
 *   x1             the old code path, bit for bit
 * Integers only; 32-bit. */
#ifndef TX_RATE_H
#define TX_RATE_H
#include <stdint.h>

#define TX_RATE_N 25u               /* the steps */
#define TX_RATE_X1 16u              /* x1's index */
#define TX_RATE_MAXDEN 2304u        /* a combined ratio's largest denominator (9 x 256) */

typedef struct { uint16_t num, den; } tx_ratio_t;   /* a ratio, reduced; {1, 1} = x1 */

/* step i (0 .. TX_RATE_N - 1): its exponents of 2 and 3 */
extern const int8_t TX_RATE_A[TX_RATE_N], TX_RATE_B[TX_RATE_N];
/* the lane's ratio: master step m x lane step l, clamped to /256 .. x16; *cap: 1 when the clamp acted (else 0) */
tx_ratio_t tx_rate_of(unsigned m, unsigned l, int *cap);
static inline tx_ratio_t tx_rate_step(unsigned i) { return tx_rate_of(TX_RATE_X1, i, 0); }
/* TX_PID_RATE's value for ratio r: 128 + 16 log2 r (rounded; 0 .. 192), 128 = x1 */
uint8_t tx_rate_pid(tx_ratio_t r);
/* the text: "x1", "/4", "x16", "x1.5", "/1.5", "x3/8" (ASCII x and /; the panels draw their own signs: tx_rate_text's
 * sign bytes TX_RATE_MUL / TX_RATE_DIV mark them) */
#define TX_RATE_MUL '*'
#define TX_RATE_DIV '/'
void tx_rate_text(tx_ratio_t r, char *s);          /* (12 bytes at least) */
/* a slow ratio's song position: the absolute tick count t (1/96 quarter, Q8, as laps x wrap + pos) scaled by r < 1 and
 * wrapped at wrap (ticks): exact over any span (the tick count is taken modulo wrap x den first, so nothing overflows
 * and nothing drifts); r >= 1: pos as it is */
uint32_t tx_rate_pos(tx_ratio_t r, uint32_t laps, uint32_t pos_q8, uint32_t wrap);
static inline int tx_rate_slow(tx_ratio_t r) { return r.num < r.den; }
static inline int tx_rate_fast(tx_ratio_t r) { return r.num > r.den; }

/* ---- an engine's slowing (TX_PID_RATE): val < 128 slows it by 2^((128 - val) / 16), 0 = /256; 128 and over: none.
 * An event is kept with probability tx_slow_keep (Q32; a thinned Poisson stream stays Poisson at the slower rate); a
 * countdown runs at tx_slow_step's pace (Q16 of a step a block); a time constant in log2 grows by tx_slow_l2 (Q16) */
static inline uint8_t tx_slow_of(uint8_t val) { return val < 128u ? (uint8_t)(128u - val) : 0u; }
uint32_t tx_slow_keep(uint8_t slow);                /* 2^32 / D (0xFFFFFFFF: slow 0) */
static inline uint32_t tx_slow_step(uint8_t slow) { return slow ? tx_slow_keep(slow) >> 16 : 65536u; }
static inline int32_t tx_slow_l2(uint8_t slow) { return (int32_t)slow << 12; }
/* a slowed walk's block: 1 when it steps this block (keep 0: every block, x1; else once every 2^32 / keep blocks, the
 * remainder carried in *acc: exact over any span). A walk stepped only then wanders at the slower pace, its steps the
 * same (a time constant in blocks stays in range: no 1 / tau rounding to nothing) */
static inline int tx_slow_tick(uint32_t *acc, uint32_t keep)
{
    uint32_t o = *acc;
    if (!keep) return 1;
    *acc = o + keep;
    return *acc < o;
}

#endif
