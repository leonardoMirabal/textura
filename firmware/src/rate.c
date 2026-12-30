/* SPDX-License-Identifier: GPL-3.0-only */
/* DIVIDE: the tempo divider and multiplier, the landscape's time slower or faster (engines/tx_rate.h: what it slows,
 * what it speeds, what keeps real time).
 *
 *   one step for the whole landscape (global 39, CC 13 on the globals' channel; K2 of the TEMPO page; saved in the
 *   settings with the tempo, and in a scene beside its tempo: a load sets it only with PRESETS CHANGE TEMPO at YES, as
 *   the tempo). The steps: /256 /192 /128 /96 /64 /48 /32 /24 /16 /12 /8 /6 /4 /3 /2 /1.5 x1 x1.5 x2 x3 x4 x6 x8 x12
 *   x16 (x1 the default, index 16). It stretches time only: HOW MANY and HOW ACTIVE stay what they are.
 *   Sent to the interrupt (lanes.c LN_EV_RATE, each lane: the generator, the engine's TX_PID_RATE); read there by the
 *   groove's pulse and the modulation's synced LFOs and envelopes (rt_qm); here by a classic engine's presses
 *   (scape.c). x1 everywhere: nothing of it runs. Main loop, but rt_qm (read in the interrupt). */

#ifdef DINGHY_HOST
#define RT_BSS
#else
#define RT_BSS __attribute__((section(".bss.groove")))   /* (beside GROOVE's: zeros at boot, rt_init) */
#endif
static RT_BSS uint8_t rt_master;                 /* the step (0 .. TX_RATE_N - 1; rt_init: x1) */
static RT_BSS volatile uint32_t rt_qm;           /* its ratio, num | den << 16 (the interrupt's; 0: x1) */
static RT_BSS uint8_t rt_mm;                     /* a route's step over the user's (mod.c MK_RATE; RT_NOMOD: none); the
                                                 * user's step (saved) stays as it is */
#define RT_NOMOD 0xFFu
static uint32_t rt_mnow(void) { return rt_mm != RT_NOMOD ? rt_mm : rt_master; }   /* the step playing now */

static uint32_t rt_pack(tx_ratio_t r) { return r.num == r.den ? 0u : (uint32_t)r.num | (uint32_t)r.den << 16; }
static tx_ratio_t rt_unpack(uint32_t q)
{
    tx_ratio_t r;
    r.num = (uint16_t)(q ? q & 0xFFFFu : 1u); r.den = (uint16_t)(q ? q >> 16 : 1u);
    return r;
}
static tx_ratio_t rt_of(void) { return tx_rate_step(rt_mnow()); }

static void rt_send(void)                       /* the step playing now to the interrupt and to every lane */
{
    uint32_t k, q = rt_pack(rt_of());
    for (k = 0; k < SC_N; k++) {
        if (q != rt_qm && sc.run[k] && sc.q_next[k] && !sc_is_src(k)) {   /* a classic engine's next press drawn anew at
                                                 * the new step (its gaps are memoryless: the same law; else a press
                                                 * drawn at /256 would keep the lane silent for an hour back at x1) */
            sc.q_next[k] = fm1_ms + sc_quick_gap(k); if (!sc.q_next[k]) sc.q_next[k] = 1;
        }
        (void)ln_rate(k, rt_mnow(), TX_RATE_X1);
    }
    rt_qm = q;
}
static void rt_init(void)
{
    rt_master = TX_RATE_X1; rt_qm = 0; rt_mm = RT_NOMOD;
}
static void rt_set_master(uint32_t v)
{
    if (v >= TX_RATE_N || rt_master == v) return;
    rt_master = (uint8_t)v;
    if (rt_mm == RT_NOMOD) rt_send();           /* (a route holds it: the user's step is its base, mod.c) */
}
/* a route's step (mod.c MK_RATE, main loop; RT_NOMOD: released, the user's step back) */
static void rt_mod(uint32_t v)
{
    if (v != RT_NOMOD && v >= TX_RATE_N) v = TX_RATE_N - 1u;
    if (rt_mm == v) return;
    rt_mm = (uint8_t)v;
    rt_send();
}
/* the text: "x4", "/16", "x1.5", "x3/8" (the screen's x and /) */
static void rt_text(tx_ratio_t r, char *t)
{
    uint32_t i;
    tx_rate_text(r, t);
    for (i = 0; t[i]; i++) if (t[i] == TX_RATE_MUL) t[i] = 'x';
}

/* a classic engine's press gap (ms) at DIVIDE: slower, that much longer (at most 2 hours: gr_due's span);
 * faster, that much shorter, but never closer than the busiest (the press rate at C6, rb per 10^4 s; r: the rate now) */
static uint32_t rt_gap(uint32_t ms, uint32_t r, uint32_t rb)
{
    tx_ratio_t q = rt_of();
    if (q.num == q.den) return ms;
    if (q.num < q.den) {
        uint32_t g = ms * q.den / q.num;                    /* (600 000 x 2304 < 2^32) */
        return g > 7200000u ? 7200000u : g;
    }
    {
        uint32_t top = rb > r ? rb : r, f = r * q.num / q.den;   /* (presses per 10^4 s: x16 of 10^4 < 2^32) */
        if (f > top) f = top;
        return f > r ? ms * ((r << 8) / f) >> 8 : ms;     /* (the gap shrinks as the rate grows; 32 bits) */
    }
}
