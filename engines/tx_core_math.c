/* SPDX-License-Identifier: GPL-3.0-only */
/* Textura math helpers out of line (tx_core_math.h): one copy for every cold call site (init, a parameter, a key, an
 * event, a block), so flash holds one body instead of one per site. Per-sample paths keep the inline ones. */
#include "tx_core_math.h"
#include "tx_core_noise.h"

uint32_t tx_exp2_f(int32_t x_q16) { return tx_exp2(x_q16); }
uint32_t tx_neglog2_f(uint32_t u) { return tx_neglog2_q12(u); }
int32_t tx_sin_f(uint32_t ph) { return tx_sin_q15(ph); }
uint32_t tx_rand_below_f(tx_rng_t *r, uint32_t n) { return tx_rand_below(r, n); }
uint32_t tx_knob_exp_f(uint32_t v, uint32_t lo, int32_t oct_q16) { return tx_knob_exp(v, lo, oct_q16); }
int32_t tx_svf_coef_f(uint32_t fc_hz) { return tx_svf_coef(fc_hz); }
int32_t tx_log2_q16(uint32_t x) { return (int32_t)(32u << 16) - (int32_t)(tx_neglog2_q12(x) << 4); }

int32_t tx_gauss_q12(tx_rng_t *r)
{
    uint32_t a = tx_rand(r), b = tx_rand(r);
    int32_t s = (int32_t)((a >> 16) + (a & 0xFFFFu) + (b >> 16) + (b & 0xFFFFu)) - 131072;
    return (s * 7094) >> 15;                                 /* the sum's SD is 37837: x 8192 / 37837 (SD 2.0 in Q12;
                                                              * every use is tuned to it, so it stays) */
}
