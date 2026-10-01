/*
 * OpenScope 2C53T - signal generator rate planning. See siggen_plan.h.
 */

#include "siggen_plan.h"

/* Largest tick count one sample period can hold: (DIV+1) and (PR+1) are each
 * at most 65536. Kept as a 64-bit constant because 65536*65536 is 2^32. */
#define TICKS_MAX  ((uint64_t)65536u * 65536u)

uint32_t siggen_tmr_clock_hz(uint32_t hclk_hz, uint8_t apb1div_field)
{
    /* Same decode table as crm_clocks_freq_get() (at32f403a_407_crm.c:652):
     * fields 0-3 are "not divided", 4..7 are /2, /4, /8, /16. */
    static const uint8_t shift_table[8] = {0, 0, 0, 0, 1, 2, 3, 4};
    uint8_t shift = shift_table[apb1div_field & 7u];
    uint32_t pclk1 = hclk_hz >> shift;
    return (shift != 0u) ? pclk1 * 2u : pclk1;
}

uint32_t siggen_plan_freq_mhz(uint32_t tmr_clk_hz, uint16_t tmr_div,
                              uint16_t tmr_pr, uint16_t samples)
{
    uint64_t den = ((uint64_t)tmr_div + 1u) * ((uint64_t)tmr_pr + 1u) * samples;
    if (den == 0u) return 0u;
    uint64_t num = (uint64_t)tmr_clk_hz * 1000u;
    return (uint32_t)((num + den / 2u) / den);
}

/* Split a tick count into (DIV+1)*(PR+1) with both factors <= 65536: the
 * smallest prescaler that fits, then the nearest period. Above 65536 ticks the
 * product can differ from `ticks` by up to DIV/2, i.e. under 1/65536 relative;
 * the caller judges the result by the product, never by `ticks`. */
static void split_ticks(uint64_t ticks, uint32_t *div1, uint32_t *pr1)
{
    uint32_t d = (uint32_t)((ticks + 65535u) / 65536u);
    if (d == 0u) d = 1u;
    uint64_t p = (ticks + d / 2u) / d;
    if (p < 1u) p = 1u;
    if (p > 65536u) p = 65536u;
    *div1 = d;
    *pr1 = (uint32_t)p;
}

bool siggen_plan_compute(uint32_t tmr_clk_hz, uint32_t req_mhz, siggen_plan_t *out)
{
    if (out == 0 || req_mhz == 0u || tmr_clk_hz == 0u) return false;

    /* Most samples per cycle that keeps N * f <= SIGGEN_MAX_SAMPLE_RATE. */
    uint64_t n_cap = ((uint64_t)SIGGEN_MAX_SAMPLE_RATE * 1000u) / req_mhz;
    if (n_cap < SIGGEN_MIN_SAMPLES) return false;
    uint32_t n_hi = (n_cap > SIGGEN_MAX_SAMPLES) ? SIGGEN_MAX_SAMPLES : (uint32_t)n_cap;
    uint32_t n_lo = n_hi / 2u;
    if (n_lo < SIGGEN_MIN_SAMPLES) n_lo = SIGGEN_MIN_SAMPLES;

    const uint64_t num = (uint64_t)tmr_clk_hz * 1000u;   /* mHz-scaled clock */
    const uint64_t req_uhz = (uint64_t)req_mhz * 1000u;
    const uint64_t tol_uhz = (req_uhz * SIGGEN_PLAN_TOL_PPM) / 1000000u;

    bool have = false;
    siggen_plan_t best = {0};
    uint64_t best_err = 0;

    for (uint32_t n = n_hi; n >= n_lo; n--) {
        uint64_t den = (uint64_t)req_mhz * n;
        uint64_t ticks = (num + den / 2u) / den;   /* nearest ticks/sample */
        if (ticks == 0u || ticks > TICKS_MAX) continue;

        uint32_t div1, pr1;
        split_ticks(ticks, &div1, &pr1);
        uint64_t prod = (uint64_t)div1 * pr1;

        /* Achieved frequency in micro-hertz, for comparing candidates; the
         * reported figure is recomputed from the registers below. */
        uint64_t act_uhz = (num * 1000u + (prod * n) / 2u) / (prod * n);
        uint64_t err = (act_uhz > req_uhz) ? act_uhz - req_uhz : req_uhz - act_uhz;

        if (!have || err < best_err) {
            have = true;
            best_err = err;
            best.samples = (uint16_t)n;
            best.tmr_div = (uint16_t)(div1 - 1u);
            best.tmr_pr  = (uint16_t)(pr1 - 1u);
            best.ticks   = (uint32_t)(prod > 0xFFFFFFFFu ? 0xFFFFFFFFu : prod);
        }
        /* Descending N: the first candidate inside tolerance is the one with
         * the most samples per cycle, which is the one we want. */
        if (have && best_err <= tol_uhz) break;
        if (n == n_lo) break;
    }
    if (!have) return false;

    best.actual_mhz = siggen_plan_freq_mhz(tmr_clk_hz, best.tmr_div, best.tmr_pr,
                                           best.samples);
    *out = best;
    return true;
}

uint32_t siggen_freq_step_digit(uint32_t dhz, int digit_exp10, int delta)
{
    if (digit_exp10 < -1) digit_exp10 = -1;
    if (digit_exp10 > 4)  digit_exp10 = 4;

    int64_t step = 1;                          /* 10^(exp10+1) deci-hertz */
    for (int i = -1; i < digit_exp10; i++) step *= 10;

    int64_t v = (int64_t)dhz + step * (int64_t)delta;
    if (v < (int64_t)SIGGEN_FREQ_MIN_DHZ) v = SIGGEN_FREQ_MIN_DHZ;
    if (v > (int64_t)SIGGEN_FREQ_MAX_DHZ) v = SIGGEN_FREQ_MAX_DHZ;
    return (uint32_t)v;
}

int siggen_format_mhz(char *buf, int len, uint32_t mhz)
{
    char tmp[16];
    int n = 0;
    uint32_t whole = mhz / 1000u;
    uint32_t frac  = mhz % 1000u;

    /* integer part, reversed */
    do {
        tmp[n++] = (char)('0' + whole % 10u);
        whole /= 10u;
    } while (whole != 0u && n < 10);

    int need = n + 4;                          /* "." + 3 decimals */
    if (buf == 0 || len < need + 1) return 0;

    int o = 0;
    while (n > 0) buf[o++] = tmp[--n];
    buf[o++] = '.';
    buf[o++] = (char)('0' + frac / 100u);
    buf[o++] = (char)('0' + (frac / 10u) % 10u);
    buf[o++] = (char)('0' + frac % 10u);
    buf[o] = '\0';
    return o;
}
