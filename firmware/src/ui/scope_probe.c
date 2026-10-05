/*
 * OpenScope 2C53T — probe attenuation (x1 / x10) applied to displayed volts
 *
 * See scope_probe.h for the rules and what x10 assumes. Free of hardware and
 * RTOS dependencies; tests/test_scope_probe.c compiles THIS file.
 *
 * RAM: none. The factor table is const (flash); there is no state.
 */

#include "scope_probe.h"

#include <stdio.h>

/* Indexed by probe_t. Nominal ratios of the probe switch positions — see
 * "WHAT x10 ASSUMES" in the header. */
static const float probe_factor[PROBE_COUNT] = {
    1.0f,     /* PROBE_1X  */
    10.0f,    /* PROBE_10X */
};

float scope_probe_factor(probe_t probe)
{
    /* probe_t is an enum the settings store restores from flash; a value it
     * did not clamp must not silently become one of the two settings. */
    if ((unsigned)probe >= (unsigned)PROBE_COUNT)
        return 0.0f;
    return probe_factor[probe];
}

float scope_probe_state_factor(uint8_t ch)
{
    if (ch != 1u && ch != 2u)
        return 1.0f;
    const scope_state_t *ss = scope_state_get();
    return scope_probe_factor((ch == 2u) ? ss->ch2.probe : ss->ch1.probe);
}

/* BNC-referred on purpose: scope_cal_volts_per_count() already carries the
 * registered probe factor, and this function's own `probe` is the factor to
 * apply (see "ONE application point" in scope_probe.h). */
float scope_probe_volts_per_count(uint8_t ch, uint8_t range_idx, probe_t probe)
{
    return scope_cal_mv_per_count(ch, range_idx) / 1000.0f * scope_probe_factor(probe);
}

float scope_probe_volts_per_div(uint8_t ch, uint8_t range_idx, probe_t probe)
{
    return scope_probe_volts_per_count(ch, range_idx, probe) * SCOPE_CAL_COUNTS_PER_DIV;
}

scope_cal_tier_t scope_probe_tier(uint8_t ch, uint8_t range_idx, probe_t probe)
{
    if (scope_probe_factor(probe) <= 0.0f)
        return SCOPE_CAL_NONE;
    /* Rule 3: the probe never moves the tier. A PROVISIONAL row is
     * provisional because CH1 and CH2 disagree on it; multiplying both by ten
     * does not make them agree, and a MEASURED row does not become less so. */
    return scope_cal_get_tier(ch, range_idx);
}

void scope_probe_format_volts(float v, char *out, uint32_t n)
{
    if (out == NULL || n == 0u)
        return;

    const char *sign = "";
    if (v < 0.0f) {
        sign = "-";
        v = -v;
    }

    /* NaN fails every comparison, so this also catches it. The bound keeps
     * the unsigned casts below defined. */
    if (!(v < 1.0e6f)) {
        snprintf(out, n, "--");
        return;
    }

    /* Each branch is chosen on the value ROUNDED at the resolution the
     * previous branch would print, so a value that rounds up to the next
     * unit is printed in it: 0.9996 V -> "1.00V" (not "1000mV"),
     * 99.996 V -> "100.0V" (not "100.00V"). */
    const unsigned mv = (unsigned)(v * 1000.0f + 0.5f);
    if (mv == 0u)
        sign = "";                      /* never print "-0mV" */
    if (mv < 1000u) {
        snprintf(out, n, "%s%umV", sign, mv);
        return;
    }

    const unsigned cv = (unsigned)(v * 100.0f + 0.5f);
    if (cv < 10000u) {
        snprintf(out, n, "%s%u.%02uV", sign, cv / 100u, cv % 100u);
        return;
    }

    const unsigned dv = (unsigned)(v * 10.0f + 0.5f);
    if (dv < 10000u) {
        snprintf(out, n, "%s%u.%uV", sign, dv / 10u, dv % 10u);
        return;
    }

    snprintf(out, n, "%s%uV", sign, (unsigned)(v + 0.5f));
}

void scope_probe_range_label(uint8_t ch, uint8_t range_idx, probe_t probe,
                             char *out, uint32_t n)
{
    if (out == NULL || n == 0u)
        return;

    const float v = scope_probe_volts_per_div(ch, range_idx, probe);
    if (!(v > 0.0f)) {
        /* No calibration (or no valid probe): the grid has no volts meaning,
         * at any probe setting. Same string scope_cal_range_label prints. */
        snprintf(out, n, "--");
        return;
    }

    const char *mark =
        (scope_probe_tier(ch, range_idx, probe) == SCOPE_CAL_PROVISIONAL)
            ? "~" : "";

    char body[12];
    scope_probe_format_volts(v, body, sizeof(body));
    snprintf(out, n, "%s%s", mark, body);
}

void scope_probe_format_counts(uint8_t ch, uint8_t range_idx, probe_t probe,
                               float counts, char *out, uint32_t n)
{
    if (out == NULL || n == 0u)
        return;

    const float k = scope_probe_volts_per_count(ch, range_idx, probe);
    if (!(k > 0.0f)) {
        /* Rule 2: counts are what the ADC saw, after the probe. They are
         * exact and they are NOT volts, so the probe factor does not touch
         * them. */
        const float mag = (counts < 0.0f) ? -counts : counts;
        if (!(mag < 1.0e6f)) {
            snprintf(out, n, "--");
            return;
        }
        const unsigned c = (unsigned)(mag + 0.5f);
        const char *sign = (counts < 0.0f && c != 0u) ? "-" : "";
        snprintf(out, n, "%s%ucnt", sign, c);
        return;
    }

    const char *mark =
        (scope_probe_tier(ch, range_idx, probe) == SCOPE_CAL_PROVISIONAL)
            ? "~" : "";

    char body[12];
    scope_probe_format_volts(counts * k, body, sizeof(body));
    snprintf(out, n, "%s%s", mark, body);
}
