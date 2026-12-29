/* SPDX-License-Identifier: GPL-3.0-only */
/* Textura RATE: the steps, a lane's ratio, its text and its song position (tx_rate.h). */
#include "tx_rate.h"
#include "tx_core_math.h"

/* the steps as 2^a 3^b: /256 /192 /128 /96 /64 /48 /32 /24 /16 /12 /8 /6 /4 /3 /2 /1.5 x1 x1.5 x2 x3 x4 x6 x8 x12 x16 */
const int8_t TX_RATE_A[TX_RATE_N] = {-8, -6, -7, -5, -6, -4, -5, -3, -4, -2, -3, -1, -2, 0, -1, 1, 0, -1, 1, 0, 2, 1, 3, 2, 4};
const int8_t TX_RATE_B[TX_RATE_N] = { 0, -1,  0, -1,  0, -1,  0, -1,  0, -1,  0, -1,  0, -1, 0, -1, 0, 1, 0, 1, 0, 1, 0, 1, 0};

static uint32_t pw(uint32_t b, int e) { uint32_t x = 1u; while (e-- > 0) x *= b; return x; }

tx_ratio_t tx_rate_of(unsigned m, unsigned l, int *cap)
{
    int a, b;
    uint32_t num, den;
    tx_ratio_t r;
    if (m >= TX_RATE_N) m = TX_RATE_X1;
    if (l >= TX_RATE_N) l = TX_RATE_X1;
    a = TX_RATE_A[m] + TX_RATE_A[l];
    b = TX_RATE_B[m] + TX_RATE_B[l];
    num = pw(2u, a) * pw(3u, b);
    den = pw(2u, -a) * pw(3u, -b);
    if (cap) *cap = 0;
    if (256u * num < den) { num = 1u; den = 256u; if (cap) *cap = 1; }      /* (under /256) */
    else if (num > 16u * den) { num = 16u; den = 1u; if (cap) *cap = 1; }   /* (over x16) */
    r.num = (uint16_t)num; r.den = (uint16_t)den;
    return r;
}

uint8_t tx_rate_pid(tx_ratio_t r)
{
    int32_t v = 128;
    uint32_t n = r.num, d = r.den;
    while (n && !(n & 1u)) { n >>= 1; v += 16; }
    while (d && !(d & 1u)) { d >>= 1; v -= 16; }
    while (n >= 3u && n % 3u == 0u) { n /= 3u; v += 25; }   /* (16 log2 3 = 25.4) */
    while (d >= 3u && d % 3u == 0u) { d /= 3u; v -= 25; }
    if (r.num % 9u == 0u) v += 1;                          /* (9: 50.7, not 50) */
    if (r.den % 9u == 0u) v -= 1;
    return (uint8_t)(v < 0 ? 0 : v > 255 ? 255 : v);
}

static char *put_u(char *s, uint32_t v)
{
    char t[8];
    int n = 0;
    do { t[n++] = (char)('0' + v % 10u); v /= 10u; } while (v && n < 7);
    while (n) *s++ = t[--n];
    return s;
}

void tx_rate_text(tx_ratio_t r, char *s)
{
    if (r.num == 3u && r.den == 2u) { s[0] = TX_RATE_MUL; s[1] = '1'; s[2] = '.'; s[3] = '5'; s[4] = 0; return; }
    if (r.num == 2u && r.den == 3u) { s[0] = TX_RATE_DIV; s[1] = '1'; s[2] = '.'; s[3] = '5'; s[4] = 0; return; }
    if (r.den == 1u) { *s++ = TX_RATE_MUL; s = put_u(s, r.num); }
    else if (r.num == 1u) { *s++ = TX_RATE_DIV; s = put_u(s, r.den); }
    else { *s++ = TX_RATE_MUL; s = put_u(s, r.num); *s++ = '/'; s = put_u(s, r.den); }
    *s = 0;
}

uint32_t tx_rate_pos(tx_ratio_t r, uint32_t laps, uint32_t pos_q8, uint32_t wrap)
{
    uint32_t den = r.den, num = r.num, m, t, x, q, f;
    if (num >= den || !num) return pos_q8;
    m = wrap * den;                                         /* (<= 73728 x 2304 < 2^28) */
    t = (laps % den) * wrap + (pos_q8 >> 8);                /* the ticks modulo wrap x den */
    if (t >= m) t -= m;
    x = t * num;                                            /* (< 2^28 x 9) */
    q = x / den;
    f = ((x - q * den) * 256u + (pos_q8 & 255u) * num) / den;   /* the fraction, Q8 */
    q += f >> 8;
    return (q % wrap) << 8 | (f & 255u);
}

uint32_t tx_slow_keep(uint8_t slow)
{
    return slow ? tx_exp2_f((32 << 16) - ((int32_t)slow << 12)) : 0xFFFFFFFFu;
}
