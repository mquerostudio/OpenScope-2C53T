/*
 * OpenScope 2C53T - meter MIN / MAX / AVG / P-P model
 *
 * See meter_stats.h for the three rules this file exists to keep.
 */

#include "meter_stats.h"

#include <string.h>

/* A display unit is stepped up while a value would need this many integer
 * digits or more: 1e6 leaves "999999.99" as the widest text, which is what
 * the stats rows were laid out for. */
#define METER_STATS_FIT_LIMIT 1.0e6f

static int8_t meter_quantum(const meter_view_t *v)
{
    return (int8_t)((int)v->unit.exp10 - (int)v->decimals);
}

static float meter_absf(float x)
{
    return x < 0.0f ? -x : x;
}

void meter_stats_reset(meter_stats_t *s)
{
    if (s == NULL) return;
    memset(s, 0, sizeof(*s));
}

static void meter_stats_start(meter_stats_t *s, const meter_view_t *v,
                              float base)
{
    int8_t q = meter_quantum(v);

    s->min_base = base;
    s->max_base = base;
    s->mean_base = base;
    s->count = 1;
    s->family = v->unit.family;
    s->q_min = q;
    s->q_max = q;
    s->q_finest = q;
    s->exp_finest = v->unit.exp10;
    s->valid = true;
}

bool meter_stats_add(meter_stats_t *s, const meter_view_t *v, bool *restarted)
{
    meter_unit_t base_unit;
    float base;

    if (restarted != NULL) *restarted = false;
    if (s == NULL || v == NULL || !v->numeric) return false;

    base_unit.family = v->unit.family;
    base_unit.exp10 = 0;
    if (!meter_unit_convert(v->value, v->unit, base_unit, &base)) {
        return false;   /* METER_UNIT_FAMILY_NONE: not a unit */
    }

    if (!s->valid || s->family != v->unit.family) {
        /* First reading, or another quantity under the same function: start
         * over rather than mix units. */
        if (s->valid && restarted != NULL) *restarted = true;
        meter_stats_start(s, v, base);
        return true;
    }

    int8_t q = meter_quantum(v);
    if (base < s->min_base) {
        s->min_base = base;
        s->q_min = q;
    }
    if (base > s->max_base) {
        s->max_base = base;
        s->q_max = q;
    }
    if (q < s->q_finest) {
        s->q_finest = q;
        s->exp_finest = v->unit.exp10;
    }
    if (s->count < UINT32_MAX) s->count++;
    s->mean_base += (base - s->mean_base) / (float)s->count;
    return true;
}

meter_unit_t meter_stats_display_unit(const meter_stats_t *s)
{
    meter_unit_t u = { METER_UNIT_FAMILY_NONE, 0 };

    if (s == NULL || !s->valid) return u;
    u.family = s->family;
    u.exp10 = s->exp_finest;

    float span = meter_absf(s->min_base);
    if (meter_absf(s->max_base) > span) span = meter_absf(s->max_base);

    for (;;) {
        meter_unit_t base_unit = { s->family, 0 };
        meter_unit_t bigger;
        float in_u;

        if (!meter_unit_convert(span, base_unit, u, &in_u) ||
            in_u < METER_STATS_FIT_LIMIT ||
            !meter_unit_next_larger(u, &bigger)) {
            break;
        }
        u = bigger;
    }
    return u;
}

const char *meter_stats_unit_name(const meter_stats_t *s)
{
    if (s == NULL || !s->valid) return "";
    return meter_unit_name(meter_stats_display_unit(s));
}

bool meter_stats_value(const meter_stats_t *s, meter_stat_t which, float *out)
{
    float base;

    if (s == NULL || !s->valid) return false;
    switch (which) {
    case METER_STAT_MIN: base = s->min_base; break;
    case METER_STAT_MAX: base = s->max_base; break;
    case METER_STAT_AVG: base = s->mean_base; break;
    case METER_STAT_PP:  base = s->max_base - s->min_base; break;
    default:             return false;
    }
    meter_unit_t base_unit = { s->family, 0 };
    return meter_unit_convert(base, base_unit, meter_stats_display_unit(s),
                              out);
}

uint8_t meter_stats_decimals(const meter_stats_t *s, meter_stat_t which)
{
    int q;

    if (s == NULL || !s->valid) return 0;
    switch (which) {
    case METER_STAT_MIN: q = s->q_min; break;
    case METER_STAT_MAX: q = s->q_max; break;
    case METER_STAT_PP:  q = s->q_min > s->q_max ? s->q_min : s->q_max; break;
    case METER_STAT_AVG:
    default:             q = s->q_finest; break;
    }
    int d = (int)meter_stats_display_unit(s).exp10 - q;
    if (d < 0) d = 0;
    if (d > 4) d = 4;
    return (uint8_t)d;
}

bool meter_stats_text(const meter_stats_t *s, meter_stat_t which,
                      char *out, size_t n)
{
    float v;

    if (out == NULL || n == 0) return false;
    if (!meter_stats_value(s, which, &v) ||
        !meter_format_fixed(out, n, v, meter_stats_decimals(s, which))) {
        if (n >= 4) {
            memcpy(out, "---", 4);
        } else {
            out[0] = '\0';
        }
        return false;
    }
    return true;
}
