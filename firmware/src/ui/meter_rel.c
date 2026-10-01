/*
 * OpenScope 2C53T - meter REL (relative) model, units and fixed-point text
 *
 * See meter_rel.h for the three rules this file exists to keep.
 */

#include "meter_rel.h"
#include "meter_tier.h"

#include <string.h>

/* ── Units ──────────────────────────────────────────────────────────── */

typedef struct {
    const char *name;
    uint8_t     family;
    int8_t      exp10;
} meter_unit_row_t;

/* Every suffix meter_data.c can emit (unit_suffix_from_stock and the
 * resistance/capacitance band overrides), plus the obvious neighbours. */
static const meter_unit_row_t meter_unit_rows[] = {
    { "V",    METER_UNIT_FAMILY_VOLT,     0 },
    { "mV",   METER_UNIT_FAMILY_VOLT,    -3 },
    { "A",    METER_UNIT_FAMILY_AMP,      0 },
    { "mA",   METER_UNIT_FAMILY_AMP,     -3 },
    { "uA",   METER_UNIT_FAMILY_AMP,     -6 },
    { "Ohm",  METER_UNIT_FAMILY_OHM,      0 },
    { "kOhm", METER_UNIT_FAMILY_OHM,      3 },
    { "MOhm", METER_UNIT_FAMILY_OHM,      6 },
    { "mF",   METER_UNIT_FAMILY_FARAD,   -3 },
    { "uF",   METER_UNIT_FAMILY_FARAD,   -6 },
    { "nF",   METER_UNIT_FAMILY_FARAD,   -9 },
    { "C",    METER_UNIT_FAMILY_CELSIUS,  0 },
    { "Hz",   METER_UNIT_FAMILY_HERTZ,    0 },
    { "kHz",  METER_UNIT_FAMILY_HERTZ,    3 },
    { "MHz",  METER_UNIT_FAMILY_HERTZ,    6 },
};

#define METER_UNIT_ROW_COUNT (sizeof(meter_unit_rows) / sizeof(meter_unit_rows[0]))

bool meter_unit_parse(const char *suffix, meter_unit_t *out)
{
    if (suffix == NULL || suffix[0] == '\0') return false;
    for (size_t i = 0; i < METER_UNIT_ROW_COUNT; i++) {
        if (strcmp(suffix, meter_unit_rows[i].name) == 0) {
            if (out != NULL) {
                out->family = meter_unit_rows[i].family;
                out->exp10 = meter_unit_rows[i].exp10;
            }
            return true;
        }
    }
    return false;
}

const char *meter_unit_name(meter_unit_t unit)
{
    for (size_t i = 0; i < METER_UNIT_ROW_COUNT; i++) {
        if (meter_unit_rows[i].family == unit.family &&
            meter_unit_rows[i].exp10 == unit.exp10) {
            return meter_unit_rows[i].name;
        }
    }
    return "";
}

bool meter_unit_convert(float v, meter_unit_t from, meter_unit_t to, float *out)
{
    if (from.family == METER_UNIT_FAMILY_NONE || from.family != to.family) {
        return false;
    }
    int shift = (int)from.exp10 - (int)to.exp10;
    float r = v;
    /* Multiply or divide by exact powers of ten one step at a time: the
     * shifts here are at most 9 decades, and 10^k is exact in float up to
     * k = 10, so a single scale factor would be as good; the loop keeps the
     * code free of a pow() dependency. */
    while (shift > 0) { r *= 10.0f; shift--; }
    while (shift < 0) { r /= 10.0f; shift++; }
    if (out != NULL) *out = r;
    return true;
}

bool meter_unit_next_larger(meter_unit_t unit, meter_unit_t *out)
{
    bool found = false;
    meter_unit_t best = unit;

    if (unit.family == METER_UNIT_FAMILY_NONE) return false;
    for (size_t i = 0; i < METER_UNIT_ROW_COUNT; i++) {
        if (meter_unit_rows[i].family != unit.family ||
            meter_unit_rows[i].exp10 <= unit.exp10) {
            continue;
        }
        if (!found || meter_unit_rows[i].exp10 < best.exp10) {
            best.family = meter_unit_rows[i].family;
            best.exp10 = meter_unit_rows[i].exp10;
            found = true;
        }
    }
    if (found && out != NULL) *out = best;
    return found;
}

/* ── Text ───────────────────────────────────────────────────────────── */

uint8_t meter_display_decimals(const char *display_str)
{
    if (display_str == NULL) return 0;
    const char *dot = strchr(display_str, '.');
    if (dot == NULL) return 0;
    uint8_t n = 0;
    for (const char *p = dot + 1; *p >= '0' && *p <= '9'; p++) {
        n++;
    }
    return n;
}

#define METER_FMT_MAX_DECIMALS 4u

bool meter_format_fixed(char *out, size_t n, float v, uint8_t decimals)
{
    static const uint32_t pow10_tab[METER_FMT_MAX_DECIMALS + 1] = {
        1u, 10u, 100u, 1000u, 10000u
    };

    if (out == NULL || n == 0) return false;
    out[0] = '\0';
    /* NaN fails every comparison; +-inf fails the range test. */
    if (!(v < 1.0e7f && v > -1.0e7f)) return false;
    if (decimals > METER_FMT_MAX_DECIMALS) decimals = METER_FMT_MAX_DECIMALS;

    bool neg = v < 0.0f;
    float a = neg ? -v : v;
    uint32_t scale = pow10_tab[decimals];
    uint32_t ip = (uint32_t)a;                       /* < 1e7, exact */
    float frac = a - (float)ip;                      /* exact in float */
    uint32_t fp = (uint32_t)(frac * (float)scale + 0.5f);
    if (fp >= scale) {                               /* 0.99995 -> 1.0000 */
        ip += 1u;
        fp -= scale;
    }
    if (ip == 0u && fp == 0u) neg = false;           /* never "-0.00" */

    char digits[12];
    int nd = 0;
    do {
        digits[nd++] = (char)('0' + (ip % 10u));
        ip /= 10u;
    } while (ip > 0u && nd < (int)sizeof(digits));

    size_t need = (neg ? 1u : 0u) + (size_t)nd +
                  (decimals ? 1u + decimals : 0u) + 1u;
    if (need > n) return false;

    size_t i = 0;
    if (neg) out[i++] = '-';
    while (nd > 0) out[i++] = digits[--nd];
    if (decimals) {
        out[i++] = '.';
        for (int d = (int)decimals - 1; d >= 0; d--) {
            out[i + (size_t)d] = (char)('0' + (fp % 10u));
            fp /= 10u;
        }
        i += decimals;
    }
    out[i] = '\0';
    return true;
}

/* ── A reading as the screen shows it ───────────────────────────────── */

void meter_view_from_reading(const meter_reading_t *r, uint8_t submode,
                             meter_view_t *out)
{
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    if (r == NULL || !r->valid || r->submode != submode ||
        r->result_class != METER_RESULT_NORMAL) {
        return;
    }
    if (!meter_unit_parse(r->unit_suffix, &out->unit)) {
        return;
    }
    out->value = r->value;
    out->decimals = meter_display_decimals(r->display_str);
    out->numeric = true;
}

/* ── REL ────────────────────────────────────────────────────────────── */

void meter_rel_clear(meter_rel_t *rel)
{
    if (rel == NULL) return;
    memset(rel, 0, sizeof(*rel));
}

meter_rel_result_t meter_rel_capture(meter_rel_t *rel, const meter_view_t *now,
                                     uint8_t submode)
{
    if (!meter_submode_rel_allowed(submode)) return METER_REL_NOT_HERE;
    if (rel == NULL || now == NULL || !now->numeric) return METER_REL_NO_READING;

    rel->ref_value = now->value;
    rel->ref_unit = now->unit;
    rel->submode = submode;
    rel->active = true;
    return METER_REL_ARMED;
}

meter_rel_result_t meter_rel_toggle(meter_rel_t *rel, const meter_view_t *now,
                                    uint8_t submode)
{
    if (rel != NULL && rel->active) {
        meter_rel_clear(rel);
        return METER_REL_CLEARED;
    }
    return meter_rel_capture(rel, now, submode);
}

bool meter_rel_follow_submode(meter_rel_t *rel, uint8_t submode)
{
    if (rel == NULL || !rel->active || rel->submode == submode) return false;
    meter_rel_clear(rel);
    return true;
}

bool meter_rel_delta(const meter_rel_t *rel, const meter_view_t *now,
                     uint8_t submode, meter_view_t *delta)
{
    if (rel == NULL || !rel->active || now == NULL || !now->numeric ||
        rel->submode != submode) {
        return false;
    }
    float ref_in_now_unit;
    if (!meter_unit_convert(rel->ref_value, rel->ref_unit, now->unit,
                            &ref_in_now_unit)) {
        return false;
    }
    if (delta != NULL) {
        delta->value = now->value - ref_in_now_unit;
        delta->unit = now->unit;
        delta->decimals = now->decimals;
        delta->numeric = true;
    }
    return true;
}

const char *meter_rel_result_text(meter_rel_result_t result)
{
    switch (result) {
    case METER_REL_ARMED:      return "REL on";
    case METER_REL_CLEARED:    return "REL off";
    case METER_REL_NO_READING: return "REL: no reading";
    case METER_REL_NOT_HERE:   return "REL: n/a here";
    default:                   return "REL: ?";
    }
}

/* ── What other parts of the screen take from a reading ────────────── */

float meter_bar_fraction(const meter_view_t *v, bool overload, float bar_fs,
                         const char *bar_unit)
{
    meter_unit_t unit;
    float x;

    if (v == NULL) return 0.0f;
    if (!v->numeric) return overload ? 1.0f : 0.0f;
    if (!(bar_fs > 0.0f) || !meter_unit_parse(bar_unit, &unit) ||
        !meter_unit_convert(v->value, v->unit, unit, &x)) {
        return 0.0f;
    }
    if (x < 0.0f) x = -x;
    x /= bar_fs;
    return x > 1.0f ? 1.0f : x;
}

bool meter_fuse_input_mv(uint8_t submode, const meter_view_t *v, float *mv)
{
    static const meter_unit_t millivolt = { METER_UNIT_FAMILY_VOLT, -3 };

    if (submode != 0u || v == NULL || !v->numeric) return false;
    return meter_unit_convert(v->value, v->unit, millivolt, mv);
}
