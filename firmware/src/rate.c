/* SPDX-License-Identifier: GPL-3.0-only */
/* RATE: each lane's time, slower or faster (engines/tx_rate.h: what it slows, what it speeds, what keeps real time).
 *
 *   MASTER RATE    one step for the whole landscape (global 39, CC 13 on the globals' channel; the RATE page's
 *                  ALGORITHM; saved in the settings with the tempo, and in a scene beside its tempo: a load sets it
 *                  only with PRESETS CHANGE TEMPO at YES, as the tempo)
 *   a lane's RATE  its offset over the master (lane 50, CC 12 on the lane's channel; K1 .. K4 of the RATE page; a
 *                  scene's: one of before loads x1)
 *   the lane plays at master x lane, clamped to /256 .. x16 (tx_rate_of). The step lists are the same: /256 /192 /128
 *   /96 /64 /48 /32 /24 /16 /12 /8 /6 /4 /3 /2 /1.5 x1 x1.5 x2 x3 x4 x6 x8 x12 x16 (x1 the default, index 16).
 *   Sent to the interrupt (lanes.c LN_EV_RATE: the generator, the engine's TX_PID_RATE); read there by the groove's
 *   pulse and the modulation's synced LFOs and envelopes (rt_q); here by a classic engine's presses (scape.c). x1
 *   everywhere: nothing of it runs. Main loop, but rt_q (read in the interrupt). */

#ifdef DINGHY_HOST
#define RT_BSS
#else
#define RT_BSS __attribute__((section(".bss.groove")))   /* (beside GROOVE's: zeros at boot, rt_init) */
#endif
static RT_BSS uint8_t rt_master, rt_lane[SC_N];  /* the steps (0 .. TX_RATE_N - 1; rt_init: x1) */
static RT_BSS volatile uint32_t rt_q[SC_N];      /* each lane's ratio, num | den << 16 (the interrupt's; 0: x1) */
static RT_BSS volatile uint32_t rt_qm;           /* the master's alone (an LFO or envelope moving several lanes, or the
                                                 * effects, runs at it) */
static RT_BSS uint8_t rt_ml[SC_N], rt_mm;        /* a route's step over the user's (mod.c MK_RATE; RT_NOMOD: none): a
                                                 * lane's, the master's; the user's steps (saved) stay as they are */
#define RT_NOMOD 0xFFu
static uint32_t rt_mnow(void) { return rt_mm != RT_NOMOD ? rt_mm : rt_master; }   /* the master playing now */
static uint32_t rt_lnow(uint32_t k) { return rt_ml[k] != RT_NOMOD ? rt_ml[k] : rt_lane[k]; }

static uint32_t rt_pack(tx_ratio_t r) { return r.num == r.den ? 0u : (uint32_t)r.num | (uint32_t)r.den << 16; }
static tx_ratio_t rt_unpack(uint32_t q)
{
    tx_ratio_t r;
    r.num = (uint16_t)(q ? q & 0xFFFFu : 1u); r.den = (uint16_t)(q ? q >> 16 : 1u);
    return r;
}
static tx_ratio_t rt_of(uint32_t k) { return tx_rate_of(rt_mnow(), k < SC_N ? rt_lnow(k) : TX_RATE_X1, 0); }
static int rt_capped(uint32_t k) { int c; (void)tx_rate_of(rt_mnow(), rt_lnow(k), &c); return c; }

static void rt_send(uint32_t k)
{
    uint32_t q = rt_pack(rt_of(k));
    if (q != rt_q[k] && sc.run[k] && sc.q_next[k] && !sc_is_src(k)) {   /* a classic engine's next press drawn anew at
                                                 * the new RATE (its gaps are memoryless: the same law; else a press
                                                 * drawn at /256 would keep the lane silent for an hour back at x1) */
        sc.q_next[k] = fm1_ms + sc_quick_gap(k); if (!sc.q_next[k]) sc.q_next[k] = 1;
    }
    rt_q[k] = q;
    (void)ln_rate(k, rt_mnow(), rt_lnow(k));
}
static void rt_init(void)
{
    uint32_t k;
    rt_master = TX_RATE_X1; rt_qm = 0; rt_mm = RT_NOMOD;
    for (k = 0; k < SC_N; k++) { rt_lane[k] = TX_RATE_X1; rt_q[k] = 0; rt_ml[k] = RT_NOMOD; }
}
static void rt_set_lane(uint32_t k, uint32_t v)
{
    if (k >= SC_N || v >= TX_RATE_N || rt_lane[k] == v) return;
    rt_lane[k] = (uint8_t)v;
    rt_send(k);
}
static void rt_set_master(uint32_t v)
{
    uint32_t k;
    if (v >= TX_RATE_N || rt_master == v) return;
    rt_master = (uint8_t)v;
    if (rt_mm != RT_NOMOD) return;              /* (a route holds it: the user's step is its base, mod.c) */
    rt_qm = rt_pack(tx_rate_step(v));
    for (k = 0; k < SC_N; k++) rt_send(k);
}
/* a route's step (mod.c MK_RATE, main loop; RT_NOMOD: released, the user's step back): lane k's, or the master's
 * (k == SC_N) */
static void rt_mod(uint32_t k, uint32_t v)
{
    if (v != RT_NOMOD && v >= TX_RATE_N) v = TX_RATE_N - 1u;
    if (k < SC_N) {
        if (rt_ml[k] == v) return;
        rt_ml[k] = (uint8_t)v;
        rt_send(k);
        return;
    }
    if (rt_mm == v) return;
    rt_mm = (uint8_t)v;
    rt_qm = rt_pack(tx_rate_step(rt_mnow()));
    for (k = 0; k < SC_N; k++) rt_send(k);
}
/* the text: "x4", "/16", "x1.5", "x3/8" (the screen's x and /) */
static void rt_text(tx_ratio_t r, char *t)
{
    uint32_t i;
    tx_rate_text(r, t);
    for (i = 0; t[i]; i++) if (t[i] == TX_RATE_MUL) t[i] = 'x';
}

/* a classic engine's press gap (ms) at lane k's RATE: slower, that much longer (at most 2 hours: gr_due's span);
 * faster, that much shorter, but never closer than the busiest (the press rate at C6, rb per 10^4 s; r: the rate now) */
static uint32_t rt_gap(uint32_t k, uint32_t ms, uint32_t r, uint32_t rb)
{
    tx_ratio_t q = rt_of(k);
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
