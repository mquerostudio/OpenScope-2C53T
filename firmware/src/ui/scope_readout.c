/*
 * OpenScope 2C53T - scope screen readouts: the pure half (scope_readout.h)
 */

#include "scope_readout.h"
#include "scope_state.h"

#include <stdio.h>
#include <string.h>

/* Three significant digits in the unit that keeps the rounded value in
 * [1, 1000) (the smallest unit takes anything below 1). */
static void fmt_sig3(float v, const char *const *unit, const float *scale, int nu,
                     bool tilde, char *out, size_t n)
{
    if (n == 0u) return;
    if (!(v > 0.0f) || v > 1.0e30f) {          /* also catches NaN */
        snprintf(out, n, "--");
        return;
    }
    int k = 0;
    while (k + 1 < nu && v >= scale[k + 1]) k++;
    for (;;) {
        const float x = v / scale[k];
        if (x >= 1.0e6f) { snprintf(out, n, "--"); return; }
        unsigned r;
        int dec;
        if (x < 10.0f) {
            r = (unsigned)(x * 100.0f + 0.5f); dec = 2;
            if (r >= 1000u) { r = (unsigned)(x * 10.0f + 0.5f); dec = 1; }
        } else if (x < 100.0f) {
            r = (unsigned)(x * 10.0f + 0.5f); dec = 1;
            if (r >= 1000u) { r = (unsigned)(x + 0.5f); dec = 0; }
        } else {
            r = (unsigned)(x + 0.5f); dec = 0;
        }
        if (dec == 0 && r >= 1000u && k + 1 < nu) { k++; continue; }
        const char *t = tilde ? "~" : "";
        if (dec == 2)      snprintf(out, n, "%s%u.%02u%s", t, r / 100u, r % 100u, unit[k]);
        else if (dec == 1) snprintf(out, n, "%s%u.%u%s", t, r / 10u, r % 10u, unit[k]);
        else               snprintf(out, n, "%s%u%s", t, r, unit[k]);
        return;
    }
}

void scope_rd_format_hz(float hz, bool tilde, char *out, size_t n)
{
    static const char *const u[] = { "Hz", "kHz", "MHz" };
    static const float s[] = { 1.0f, 1.0e3f, 1.0e6f };
    fmt_sig3(hz, u, s, 3, tilde, out, n);
}

void scope_rd_format_seconds(float sec, bool tilde, char *out, size_t n)
{
    static const char *const u[] = { "ns", "us", "ms", "s" };
    static const float s[] = { 1.0e-9f, 1.0e-6f, 1.0e-3f, 1.0f };
    fmt_sig3(sec, u, s, 4, tilde, out, n);
}

const scope_rd_badge_t scope_rd_badges[6] = {
    { SCOPE_BADGE_FREQ,   "Freq",  "F"   },
    { SCOPE_BADGE_VPP,    "Vpp",   "pp"  },
    { SCOPE_BADGE_VRMS,   "Vrms",  "rms" },
    { SCOPE_BADGE_DUTY,   "Duty",  "D"   },
    { SCOPE_BADGE_PERIOD, "Per",   "T"   },
    { SCOPE_BADGE_CH2PP,  "CH2pp", "CH2" },
};
_Static_assert(SCOPE_BADGE_COUNT == 6u, "scope_rd_badges[] lists every badge");

bool scope_rd_badge_long_fits(uint16_t w_label, uint16_t w_value)
{
    return (uint32_t)w_label + SCOPE_RD_BADGE_MIN_GAP + w_value <= SCOPE_RD_BADGE_INTERIOR;
}

void scope_rd_clip_mark(const char *v, bool clipped, char *out, size_t n)
{
    if (n == 0u) return;
    if (!clipped)       snprintf(out, n, "%s", v);
    else if (v[0] == '~') snprintf(out, n, ">%s", v + 1);
    else                snprintf(out, n, ">%s", v);
}

static bool ends_with(const char *s, const char *suf)
{
    const size_t a = strlen(s), b = strlen(suf);
    return a > b && strcmp(s + a - b, suf) == 0;   /* a digit before the suffix */
}

bool scope_rd_value_blank(const char *v)
{
    if (v == NULL || v[0] == '\0') return false;
    if (strcmp(v, "--") == 0) return true;
    if (v[0] == '~' || v[0] == '>') return true;
    return ends_with(v, "cnt") || ends_with(v, "smp");
}

const char *scope_rd_why_short(scope_why_t c)
{
    switch (c) {
    case SCOPE_WHY_NO_CAPTURE:       return "no capture yet";
    case SCOPE_WHY_CH_OFF:           return "channel off";
    case SCOPE_WHY_DEMO:             return "demo trace";
    case SCOPE_WHY_SPI3_TIMEOUT:     return "FPGA reads time out";
    case SCOPE_WHY_CAL_NONE:         return "range has no cal";
    case SCOPE_WHY_CAL_PROVISIONAL:  return "cal provisional";
    case SCOPE_WHY_PROBE_RATIO:      return "x10 ratio nominal";
    case SCOPE_WHY_CLIPPED:          return "clipped: lower bound";
    case SCOPE_WHY_TOO_SMALL:        return "swing < 6 counts";
    case SCOPE_WHY_RATE_NONE:        return "rate not measured";
    case SCOPE_WHY_RATE_PROVISIONAL: return "rate provisional";
    case SCOPE_WHY_RATE_MISMATCH:    return "timebase not applied";
    case SCOPE_WHY_FREQ_NO_PEAK:     return "no spectral peak";
    case SCOPE_WHY_FREQ_FEW_PERIODS: return "< 4 periods";
    case SCOPE_WHY_FREQ_NOT_SHARP:   return "not one clean tone";
    case SCOPE_WHY_FEW_CROSSINGS:    return "< 2 periods";
    default:                         return NULL;
    }
}

void scope_rd_legend(const char *label, scope_why_t cause, uint16_t avail,
                     scope_rd_width_fn width, char *out, size_t n)
{
    if (n == 0u) return;
    out[0] = '\0';
    const char *r = scope_rd_why_short(cause);
    if (r == NULL || width == NULL) return;
    if (label != NULL) {
        snprintf(out, n, "%s: %s", label, r);
        if (width(out) <= avail) return;
    }
    snprintf(out, n, "%s", r);
    if (width(out) <= avail) return;
    out[0] = '\0';
}

bool scope_rd_counter_mode(uint8_t hide)
{
    return (hide & SCOPE_BADGE_ALL) == (SCOPE_BADGE_ALL & (uint8_t)~SCOPE_BADGE_FREQ);
}

scope_rd_counter_layout_t scope_rd_counter_layout(uint16_t lcd_w, uint16_t w_label,
                                                  uint16_t w_value, uint16_t w_note)
{
    scope_rd_counter_layout_t l;
    l.x_label = 4u;
    l.x_value = (uint16_t)(l.x_label + w_label + 8u);
    l.x_note  = (w_note + 2u < lcd_w) ? (uint16_t)(lcd_w - 2u - w_note) : 0u;
    l.show_note = (w_note > 0u) && ((uint32_t)l.x_note >= (uint32_t)l.x_value + w_value + 6u);
    return l;
}

void scope_rd_channel_item(uint8_t ch, bool enabled, const char *vdiv, bool ac,
                           bool long_prefix, char *out, size_t n)
{
    if (!enabled)
        snprintf(out, n, long_prefix ? "CH%u off" : "%u:off", (unsigned)ch);
    else
        snprintf(out, n, long_prefix ? "CH%u %s%s" : "%u:%s%s", (unsigned)ch,
                 vdiv ? vdiv : "--", ac ? " AC" : "");
}

/* Where the left items end (the x after the last one), with or without STOP. */
static uint32_t left_end(const scope_rd_bar_in_t *in, bool long_prefix, bool stop)
{
    uint32_t x = 0;
    for (int i = 0; i < 2; i++)
        x += (uint32_t)(long_prefix ? in->ch_long[i] : in->ch_short[i]) + SCOPE_RD_BAR_GAP;
    x += (uint32_t)in->trig + SCOPE_RD_BAR_GAP;
    if (stop) x += (uint32_t)in->stop + SCOPE_RD_BAR_GAP;
    return x;
}

scope_rd_bar_fit_t scope_rd_bar_fit(const scope_rd_bar_in_t *in)
{
    scope_rd_bar_fit_t f = { true, in->stop > 0u, 0u, true };
    const uint32_t hx = (in->lcd_w > in->h + SCOPE_RD_BAR_GAP)
                        ? (uint32_t)(in->lcd_w - in->h - SCOPE_RD_BAR_GAP) : 0u;
    /* The last item's box ends 2 px before its advance (w + 6 vs w + 8), so
     * "ends at or before hx" is left_end - 2 <= hx. */
    if (left_end(in, true, f.stop) <= hx + 2u) return f;
    f.level = 1u;
    f.stop = false;
    if (left_end(in, true, false) <= hx + 2u) return f;
    f.level = 2u;
    f.long_prefix = false;
    f.fits = (left_end(in, false, false) <= hx + 2u);
    return f;
}

uint16_t scope_rd_pc_right(uint16_t w_model)
{
    return (uint16_t)(SB_MODEL_RIGHT - w_model - SB_PC_GAP);
}

uint16_t scope_rd_gen_right(uint16_t w_model, uint16_t w_pc)
{
    return (uint16_t)(scope_rd_pc_right(w_model) - w_pc - SB_PC_GAP);
}
