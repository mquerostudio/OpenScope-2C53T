/*
 * Host test for src/ui/scope_readout.{c,h}: the scope screen's text and
 * layout decisions (UX phase 1 binder B, 2026-10-05).
 *
 * Widths are the device's own font advance tables (tests/font_px.h, the
 * loop font_string_width() runs), so "fits" here means fits on the glass.
 *
 *   1  Hz / seconds formatters: three significant digits, unit carry, '~',
 *      refusal of 0 / negative / NaN.
 *   2  every value a badge can print fits its 72-px cell with the label
 *      paint_badge() chooses (long, else short) -- amplitudes over every
 *      (channel, range, probe, clip), Hz and seconds over 0.1 Hz..200 MHz.
 *   3  "why not?": blank detection, every cause a badge classifier returns
 *      has a short text, and every legend fits the narrowest legend slot.
 *   4  the big counter: mode detection and a layout that never overlaps.
 *   5  the state line fits for every (range x probe x coupling) per channel
 *      x trigger x timebase x run state.
 *   6  the status bar's PC mark sits between the widest mode name and the
 *      model name.
 *
 * Negative controls (each must FAIL the check it targets):
 *   N1  the old badge Hz formatter ("123.45kHz")             -> check 2
 *   N2  a badge painter that always uses the long label      -> check 2
 *   N3  scope_why_line() (the 38-char text) as the legend    -> check 3
 *   N4  a state line without the short-prefix rung           -> check 5
 *   N5  "PC" right-aligned at the model's right edge          -> check 6
 *
 * Build/run:  make -C firmware test-scope-readout
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "icons.h"     /* Menu > Display > Icons: the state line with icons */
#include "font_px.h"
#include "scope_readout.h"
#include "scope_state.h"
#include "scope_probe.h"
#include "scope_cal.h"
#include "scope_timebase.h"
#include "scope_why.h"
#include "scope_stopview.h"


static int checks = 0, failed = 0;

#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        checks++;                                                           \
        if (!(cond)) { failed++; printf("  FAIL: " __VA_ARGS__); printf("\n"); } \
    } while (0)

static uint16_t ws(const char *s) { return (uint16_t)font_px(s, &font_small); }
static uint16_t wl(const char *s) { return (uint16_t)font_px(s, &font_large); }

/* ── 1. formatters ──────────────────────────────────────────────────── */

static void check_formatters(void)
{
    printf("1. Hz / seconds formatters\n");
    static const struct { float v; bool t; const char *hz; } H[] = {
        { 0.5f, false, "0.50Hz" },   { 50.0f, false, "50.0Hz" },  { 999.0f, false, "999Hz" },
        { 999.6f, false, "1.00kHz" },{ 1000.0f, false, "1.00kHz" },{ 12345.0f, false, "12.3kHz" },
        { 123456.f, false, "123kHz" },{ 9.996f, false, "10.0Hz" },{ 99.96f, false, "100Hz" },
        { 12.4e6f, false, "12.4MHz" },{ 1000.0f, true, "~1.00kHz" },
        { 0.0f, false, "--" },       { -3.0f, false, "--" },
    };
    char b[16];
    for (unsigned i = 0; i < sizeof H / sizeof H[0]; i++) {
        scope_rd_format_hz(H[i].v, H[i].t, b, sizeof b);
        CHECK(strcmp(b, H[i].hz) == 0, "hz(%g) = \"%s\", want \"%s\"", (double)H[i].v, b, H[i].hz);
    }
    scope_rd_format_hz(NAN, false, b, sizeof b);
    CHECK(strcmp(b, "--") == 0, "hz(NaN) = \"%s\"", b);
    static const struct { float v; const char *s; } S[] = {
        { 80.6e-9f, "80.6ns" }, { 1.0e-6f, "1.00us" }, { 999e-6f, "999us" },
        { 0.9996e-3f, "1.00ms" }, { 0.123f, "123ms" }, { 2.05f, "2.05s" },
    };
    for (unsigned i = 0; i < sizeof S / sizeof S[0]; i++) {
        scope_rd_format_seconds(S[i].v, false, b, sizeof b);
        CHECK(strcmp(b, S[i].s) == 0, "s(%g) = \"%s\", want \"%s\"", (double)S[i].v, b, S[i].s);
    }
}

/* ── 2. badge fit ───────────────────────────────────────────────────── */

/* The badge Hz formatter as it was until 2026-10-05 (scope_ui.c fmt_hz). */
static void old_fmt_hz(char *b, size_t n, float hz)
{
    if (hz < 1000.0f) {
        const unsigned t = (unsigned)(hz * 10.0f + 0.5f);
        snprintf(b, n, "%u.%uHz", t / 10u, t % 10u);
    } else if (hz < 1000000.0f) {
        const unsigned h = (unsigned)(hz / 10.0f + 0.5f);
        snprintf(b, n, "%u.%02ukHz", h / 100u, h % 100u);
    } else {
        const unsigned h = (unsigned)(hz / 10000.0f + 0.5f);
        snprintf(b, n, "%u.%02uMHz", h / 100u, h % 100u);
    }
}

/* paint_badge()'s choice; `always_long` = N2. Returns false when even the
 * chosen label and the value overlap. */
static bool badge_fits(int badge, const char *value, bool always_long)
{
    const scope_rd_badge_t *d = &scope_rd_badges[badge];
    const uint16_t wv = ws(value);
    const char *label = (always_long || scope_rd_badge_long_fits(ws(d->label), wv))
                        ? d->label : d->short_label;
    return (uint32_t)ws(label) + SCOPE_RD_BADGE_MIN_GAP + wv <= SCOPE_RD_BADGE_INTERIOR;
}

static int amp_misfits(bool always_long, bool report)
{
    int bad = 0;
    char v[14], c[16];
    static const float counts[] = { 0.0f, 1.0f, 6.0f, 37.4f, 99.5f, 127.6f, 254.6f, 255.0f };
    for (int ch = 1; ch <= 2; ch++)
        for (int r = 0; r < VDIV_COUNT; r++)
            for (int p = 0; p < 2; p++)
                for (unsigned k = 0; k < sizeof counts / sizeof counts[0]; k++)
                    for (int clip = 0; clip < 2; clip++) {
                        scope_probe_format_counts((uint8_t)ch, (uint8_t)r, (probe_t)p, counts[k], v, sizeof v);
                        scope_rd_clip_mark(v, clip, c, sizeof c);
                        for (int b = 1; b <= 5; b++) {          /* Vpp Vrms Duty* Per* CH2pp */
                            if (b == 3 || b == 4) continue;
                            if ((b == 5) != (ch == 2)) continue;
                            if (!badge_fits(b, c, always_long)) {
                                bad++;
                                if (report)
                                    CHECK(0, "%s \"%s\" overlaps its cell", scope_rd_badges[b].label, c);
                            }
                        }
                    }
    return bad;
}

/* Values that would cost the Freq badge its long label ("Freq"): with the
 * old formatter's five digits, most kHz readings did. */
static int hz_long_label_lost(void (*fmt)(char *, size_t, float), bool report)
{
    int bad = 0;
    char b[16];
    for (float hz = 0.1f; hz < 2.0e8f; hz *= 1.0123f) {
        fmt(b, sizeof b, hz);
        if (!scope_rd_badge_long_fits(ws("Freq"), ws(b))) {
            bad++;
            if (report && bad < 4) CHECK(0, "Freq \"%s\" loses its long label", b);
        }
    }
    return bad;
}

static void new_hz(char *b, size_t n, float hz) { scope_rd_format_hz(hz, false, b, n); }

static void check_badges(void)
{
    printf("2. every badge value fits its cell\n");
    amp_misfits(false, true);
    hz_long_label_lost(new_hz, true);
    char b[16];
    for (float hz = 0.1f; hz < 2.0e8f; hz *= 1.0123f) {
        scope_rd_format_hz(hz, true, b, sizeof b);
        CHECK(badge_fits(0, b, false), "Freq \"%s\" overlaps its cell", b);
    }
    for (float s = 5e-9f; s < 20.0f; s *= 1.0123f) {
        scope_rd_format_seconds(s, true, b, sizeof b);
        CHECK(badge_fits(4, b, false), "Per \"%s\" overlaps its cell", b);
    }
    CHECK(badge_fits(3, "100.0%", false), "Duty 100.0%% overlaps");
    CHECK(badge_fits(4, "1023smp", false), "Per 1023smp overlaps");
    CHECK(badge_fits(0, "--", false) && badge_fits(5, "off", false), "-- / off overlap");
    /* the long label is kept wherever it fits: "Freq 1.00kHz" */
    CHECK(scope_rd_badge_long_fits(ws("Freq"), ws("1.00kHz")), "Freq lost its long label");

    int n1 = hz_long_label_lost(old_fmt_hz, false);
    CHECK(n1 > 0, "N1: the old Hz formatter kept the long label everywhere -- check is blind");
    int n2 = amp_misfits(true, false);
    CHECK(n2 > 0, "N2: always-long labels fitted everywhere -- check is blind");
    printf("   N1 old fmt_hz: %d readings lose \"Freq\" (caught); N2 always-long label: %d "
           "overlaps (caught)\n", n1, n2);
    /* the clip mark */
    scope_rd_clip_mark("~1.23V", true, b, sizeof b);
    CHECK(strcmp(b, ">1.23V") == 0, "clip of ~1.23V = \"%s\"", b);
    scope_rd_clip_mark("643mV", true, b, sizeof b);
    CHECK(strcmp(b, ">643mV") == 0, "clip of 643mV = \"%s\"", b);
    scope_rd_clip_mark("~1.23V", false, b, sizeof b);
    CHECK(strcmp(b, "~1.23V") == 0, "unclipped = \"%s\"", b);
}

/* ── 3. why not ─────────────────────────────────────────────────────── */

#define LEGEND_MIN_AVAIL ((uint16_t)(320u - (2u + 2u * (76u + 2u))))   /* MASK_SLOT_X */

static void check_why(void)
{
    printf("3. \"why not?\" legend\n");
    static const char *const blank[] = { "--", "~643mV", ">1.23V", "37cnt", "512smp", "~1.00kHz" };
    static const char *const plain[] = { "643mV", "1.00kHz", "48.7%", "off", "", "1.00ms" };
    for (unsigned i = 0; i < 6; i++) {
        CHECK(scope_rd_value_blank(blank[i]), "\"%s\" not blank", blank[i]);
        CHECK(!scope_rd_value_blank(plain[i]), "\"%s\" blank", plain[i]);
    }
    CHECK(!scope_rd_value_blank("cnt") && !scope_rd_value_blank("smp"), "bare suffix counted as blank");

    /* Every cause the badge classifiers can return has a short text. */
    bool seen[SCOPE_WHY_COUNT];
    memset(seen, 0, sizeof seen);
    for (int have = 0; have < 2; have++)
        for (int en = 0; en < 2; en++)
            for (int ch = 1; ch <= 2; ch++)
                for (int r = 0; r < VDIV_COUNT; r++)
                    for (int p = 0; p < 2; p++)
                        for (int clip = 0; clip < 2; clip++)
                            seen[scope_why_amplitude(have, en, (uint8_t)ch, (uint8_t)r,
                                                     (probe_t)p, clip)] = true;
    for (int code = 0; code < TIMEBASE_COUNT; code++)
        for (int fc = 0; fc < TIMEBASE_COUNT; fc += 5)
            for (int have = 0; have < 2; have++) {
                seen[scope_why_freq(have, true, (uint8_t)code, (uint8_t)fc, false, NULL)] = true;
                seen[scope_why_timebase((uint8_t)code)] = true;
            }
    scope_measure_t m;
    memset(&m, 0, sizeof m);
    for (int have = 0; have < 2; have++) {
        seen[scope_why_duty(have, true, &m)] = true;
        seen[scope_why_period(have, true, false, SCOPE_WHY_FREQ_FEW_PERIODS, &m)] = true;
    }
    static const scope_why_t badge_causes[] = {
        SCOPE_WHY_NO_CAPTURE, SCOPE_WHY_CAL_NONE, SCOPE_WHY_CAL_PROVISIONAL, SCOPE_WHY_CLIPPED,
        SCOPE_WHY_TOO_SMALL, SCOPE_WHY_RATE_NONE, SCOPE_WHY_RATE_PROVISIONAL,
        SCOPE_WHY_RATE_MISMATCH, SCOPE_WHY_FREQ_NO_PEAK, SCOPE_WHY_FREQ_FEW_PERIODS,
        SCOPE_WHY_FREQ_NOT_SHARP, SCOPE_WHY_FEW_CROSSINGS, SCOPE_WHY_PROBE_RATIO,
    };
    for (unsigned i = 0; i < sizeof badge_causes / sizeof badge_causes[0]; i++)
        seen[badge_causes[i]] = true;
    for (int c = 1; c < SCOPE_WHY_COUNT; c++)
        if (seen[c])
            CHECK(scope_rd_why_short((scope_why_t)c) != NULL,
                  "cause %d (\"%s\") has no short text", c, scope_why_line((scope_why_t)c, 0));

    /* Every legend fits the narrowest slot, with the badge's name when it can. */
    int n3 = 0, named = 0, total = 0;
    char out[48];
    for (int c = 1; c < SCOPE_WHY_COUNT; c++) {
        const char *sh = scope_rd_why_short((scope_why_t)c);
        if (sh == NULL) continue;
        CHECK(strlen(sh) <= 21u, "short text \"%s\" > 21 chars", sh);
        CHECK(ws(sh) <= LEGEND_MIN_AVAIL, "\"%s\" (%u px) > %u px", sh, ws(sh), LEGEND_MIN_AVAIL);
        if (ws(scope_why_line((scope_why_t)c, 0)) > LEGEND_MIN_AVAIL) n3++;
        for (int b = 0; b < 6; b++) {
            scope_rd_legend(scope_rd_badges[b].label, (scope_why_t)c, LEGEND_MIN_AVAIL, ws,
                            out, sizeof out);
            CHECK(out[0] != '\0' && ws(out) <= LEGEND_MIN_AVAIL, "legend for %s/%d: \"%s\"",
                  scope_rd_badges[b].label, c, out);
            total++;
            named += (strchr(out, ':') != NULL);
        }
    }
    scope_rd_legend("Freq", SCOPE_WHY_OK, LEGEND_MIN_AVAIL, ws, out, sizeof out);
    CHECK(out[0] == '\0', "OK produced a legend \"%s\"", out);
    CHECK(n3 > 0, "N3: the long why text fitted the slot everywhere -- check is blind");
    printf("   %d of %d legends carry the badge name; N3 long texts: %d overflow (caught)\n",
           named, total, n3);
}

/* ── 4. counter ─────────────────────────────────────────────────────── */

static void check_counter(void)
{
    printf("4. big frequency counter\n");
    CHECK(scope_rd_counter_mode((uint8_t)(SCOPE_BADGE_ALL & ~SCOPE_BADGE_FREQ)), "Freq-only not detected");
    CHECK(!scope_rd_counter_mode(0u), "all badges = counter");
    CHECK(!scope_rd_counter_mode(SCOPE_BADGE_ALL), "no badges = counter");
    CHECK(!scope_rd_counter_mode((uint8_t)(SCOPE_BADGE_ALL & ~(SCOPE_BADGE_FREQ | SCOPE_BADGE_PERIOD))),
          "Freq+Per = counter");
    static const char *const vals[] = { "--", "~999kHz", "~12.4MHz", "1.00kHz", "~0.50Hz" };
    static const char *const notes[] = { NULL, "T=~999us", "T=80.6ns", "timebase not applied",
                                         "not one clean tone", "rate not measured" };
    for (unsigned i = 0; i < 5; i++)
        for (unsigned j = 0; j < 6; j++) {
            const uint16_t wv = wl(vals[i]), wn = notes[j] ? ws(notes[j]) : 0u;
            scope_rd_counter_layout_t l = scope_rd_counter_layout(320, ws("Freq"), wv, wn);
            CHECK(l.x_value >= l.x_label + ws("Freq"), "label under value");
            CHECK(l.x_value + wv <= 320u, "\"%s\" runs off the screen", vals[i]);
            if (l.show_note)
                CHECK(l.x_note >= l.x_value + wv + 6u && l.x_note + wn <= 318u,
                      "note \"%s\" overlaps \"%s\"", notes[j], vals[i]);
            if (notes[j] && strcmp(vals[i], "--") == 0)
                CHECK(l.show_note, "reason \"%s\" hidden beside \"--\"", notes[j]);
        }
    CHECK(font_large.height <= 29u - 4u, "font_large (%u px) no longer fits the badge band",
          font_large.height);
}

/* ── 5. state line ──────────────────────────────────────────────────── */

typedef struct { uint16_t l, s; } chw_t;

/* With `icons` the items are drawn as status_bar.c draws them with Menu >
 * Display > Icons on: the coupling (AC or DC) an icon after the V/div
 * instead of " AC", the edge an icon after the mode, a square before STOP;
 * each icon costs its width + SB_ICON_GAP. */
static uint16_t icon_cost(icon_id_t id) { return (uint16_t)(icon_width(id) + SB_ICON_GAP); }

static int bar_misfits_ex(bool with_short_rung, bool report, unsigned *rungs, bool icons)
{
    /* every channel item, per channel */
    static chw_t items[2][VDIV_COUNT * 2 * 2 + 1];
    int nitems[2] = { 0, 0 };
    char vd[12], a[SCOPE_RD_ITEM_MAX], b[SCOPE_RD_ITEM_MAX];
    for (int ch = 1; ch <= 2; ch++) {
        for (int r = 0; r < VDIV_COUNT; r++)
            for (int p = 0; p < 2; p++)
                for (int ac = 0; ac < 2; ac++) {
                    scope_probe_range_label((uint8_t)ch, (uint8_t)r, (probe_t)p, vd, sizeof vd);
                    scope_rd_channel_item((uint8_t)ch, true, vd, ac && !icons, true, a, sizeof a);
                    scope_rd_channel_item((uint8_t)ch, true, vd, ac && !icons, false, b, sizeof b);
                    const uint16_t ic = icons ? icon_cost(ac ? ICON_COUPLING_AC : ICON_COUPLING_DC) : 0u;
                    items[ch - 1][nitems[ch - 1]++] = (chw_t){ (uint16_t)(ws(a) + ic),
                                                               (uint16_t)(ws(b) + ic) };
                }
        scope_rd_channel_item((uint8_t)ch, false, NULL, false, true, a, sizeof a);
        scope_rd_channel_item((uint8_t)ch, false, NULL, false, false, b, sizeof b);
        items[ch - 1][nitems[ch - 1]++] = (chw_t){ ws(a), ws(b) };
    }
    /* hw[c][0]: RUN's "H=..."; hw[c][1]: STOP's widest "x? H=..." over the
     * zoom ladder (piece 6, status_bar.c) -- the one that must still fit. */
    uint16_t trig[TRIG_COUNT * TRIG_EDGE_COUNT], hw[TIMEBASE_COUNT][2];
    int nt = 0;
    for (int m = 0; m < TRIG_COUNT; m++)
        for (int e = 0; e < TRIG_EDGE_COUNT; e++) {
            if (icons) {
                snprintf(a, sizeof a, "%s", trigger_mode_labels[m]);
                trig[nt++] = (uint16_t)(ws(a) + icon_cost(e ? ICON_EDGE_FALL : ICON_EDGE_RISE));
            } else {
                snprintf(a, sizeof a, "%s %c", trigger_mode_labels[m], e ? 'v' : '^');
                trig[nt++] = ws(a);
            }
        }
    for (int c = 0; c < TIMEBASE_COUNT; c++) {
        scope_timebase_label((uint8_t)c, vd, sizeof vd);
        snprintf(a, sizeof a, "H=%s", vd);
        hw[c][0] = ws(a);
        hw[c][1] = 0;
        for (uint8_t z = 0; z < SSV_ZOOM_COUNT; z++) {
            scope_timebase_label_zoomed((uint8_t)c, ssv_zoom_width(z), vd, sizeof vd);
            snprintf(a, sizeof a, "%s H=%s", ssv_zoom_label(z), vd);
            if (ws(a) > hw[c][1]) hw[c][1] = ws(a);
        }
    }
    int bad = 0;
    for (int i = 0; i < nitems[0]; i++)
        for (int j = 0; j < nitems[1]; j++)
            for (int t = 0; t < nt; t++)
                for (int c = 0; c < TIMEBASE_COUNT; c++)
                    for (int run = 0; run < 2; run++) {
                        scope_rd_bar_in_t in;
                        in.lcd_w = 320;
                        in.ch_long[0] = items[0][i].l; in.ch_short[0] = items[0][i].s;
                        in.ch_long[1] = items[1][j].l; in.ch_short[1] = items[1][j].s;
                        in.trig = trig[t];
                        in.stop = run ? 0u : (uint16_t)(ws("STOP") + (icons ? icon_cost(ICON_STOP) : 0u));
                        in.h = hw[c][run ? 0 : 1];
                        if (!with_short_rung) { in.ch_short[0] = in.ch_long[0]; in.ch_short[1] = in.ch_long[1]; }
                        scope_rd_bar_fit_t f = scope_rd_bar_fit(&in);
                        if (rungs) rungs[f.level]++;
                        /* independent geometry: the left items' last box must
                         * end at or before the H box */
                        uint32_t x = 0, end = 0;
                        const uint16_t cw[2] = { f.long_prefix ? in.ch_long[0] : in.ch_short[0],
                                                 f.long_prefix ? in.ch_long[1] : in.ch_short[1] };
                        for (int k = 0; k < 2; k++) { end = x + cw[k] + 6u; x += cw[k] + 8u; }
                        end = x + in.trig + 6u; x += in.trig + 8u;
                        if (f.stop) { end = x + in.stop + 6u; }
                        const uint32_t hx = 320u - in.h - 8u;
                        if (!f.fits || end > hx || (!run && f.level == 0u && !f.stop)) {
                            bad++;
                            if (report && bad < 5)
                                CHECK(0, "state line overflows: ch %d/%d trig %d tb %d run %d",
                                      i, j, t, c, run);
                        }
                    }
    return bad;
}

static int bar_misfits(bool with_short_rung, bool report, unsigned *rungs)
{
    return bar_misfits_ex(with_short_rung, report, rungs, false);
}

static void check_state_line(void)
{
    printf("5. state line fits for every label combination\n");
    unsigned rungs[3] = { 0, 0, 0 };
    int bad = bar_misfits(true, true, rungs);
    CHECK(bad == 0, "%d combinations overflow", bad);
    printf("   rungs taken: full %u, without STOP %u, short prefix %u\n", rungs[0], rungs[1], rungs[2]);
    CHECK(rungs[2] > 0, "the short rung is never needed? (AC worst case should need it)");
    unsigned irungs[3] = { 0, 0, 0 };
    int ibad = bar_misfits_ex(true, true, irungs, true);
    CHECK(ibad == 0, "with icons: %d combinations overflow", ibad);
    printf("   with icons, rungs taken: full %u, without STOP %u, short prefix %u\n",
           irungs[0], irungs[1], irungs[2]);
    int n4i = bar_misfits_ex(false, false, NULL, true);
    CHECK(n4i > 0, "N4 with icons: a line without the short rung fitted everywhere -- blind");
    int n4 = bar_misfits(false, false, NULL);
    CHECK(n4 > 0, "N4: a line without the short rung fitted everywhere -- check is blind");
    printf("   N4 no short-prefix rung: %d overflows (caught)\n", n4);
    char b[SCOPE_RD_ITEM_MAX];
    scope_rd_channel_item(1, true, "643mV", true, true, b, sizeof b);
    CHECK(strcmp(b, "CH1 643mV AC") == 0, "item \"%s\"", b);
    scope_rd_channel_item(2, true, "~279mV", false, false, b, sizeof b);
    CHECK(strcmp(b, "2:~279mV") == 0, "item \"%s\"", b);
    scope_rd_channel_item(2, false, "x", true, true, b, sizeof b);
    CHECK(strcmp(b, "CH2 off") == 0, "off item \"%s\" (no coupling on an off channel)", b);
}

/* ── 6. PC mark ─────────────────────────────────────────────────────── */

static void check_pc(void)
{
    printf("6. status bar PC mark and GEN tag\n");
    static const char *const modes[] = { "SCOPE ", "METER ", "SIGGEN", "MENU  " };
    uint16_t mode_end = 0;
    for (int i = 0; i < 4; i++) {
        uint16_t e = (uint16_t)(SB_MODE_X + ws(modes[i]));
        if (e > mode_end) mode_end = e;
    }
    const uint16_t wm = ws("2C53T");
    const uint16_t model_l = (uint16_t)(SB_MODEL_RIGHT - wm);
    /* [l, r) spans with a 4-px margin */
#define CLEAR_OF(l1, r1, l2, r2) ((r1) + 4u <= (l2) || (r2) + 4u <= (l1))
    const uint16_t pr = scope_rd_pc_right(wm);
    const uint16_t pl = (uint16_t)(pr - sb_box_w(ws(SB_PC_TEXT), icon_width(ICON_PC)));
    CHECK(CLEAR_OF(pl, pr, SB_MODE_X, mode_end), "PC [%u,%u) runs into the mode name [%u,%u)",
          pl, pr, SB_MODE_X, mode_end);
    CHECK(CLEAR_OF(pl, pr, model_l, SB_MODEL_RIGHT), "PC [%u,%u) runs into 2C53T [%u,%u)",
          pl, pr, model_l, SB_MODEL_RIGHT);
    /* N5: the design sketch's place, after the model name, right-aligned to
     * where the model ends: the same predicate must call it an overlap. */
    const uint16_t n5r = SB_MODEL_RIGHT, n5l = (uint16_t)(n5r - ws(SB_PC_TEXT));
    CHECK(!CLEAR_OF(n5l, n5r, model_l, SB_MODEL_RIGHT), "N5: overlap with 2C53T not detected");
    /* and the battery text never reaches back to the model name */
    CHECK(SB_BATT_RIGHT - ws(" LOW") > SB_MODEL_RIGHT, "battery text overlaps 2C53T");
    /* ... nor with icons (status_bar.c draw_battery_icons: the widest of its
     * three states), with the same 4-px margin. */
    {
        uint16_t box = (uint16_t)(icon_width(ICON_BATTERY) + SB_ICON_GAP + ws(SB_BATT_ICON_TEXT));
        const uint16_t chg = (uint16_t)(icon_width(ICON_BOLT) + SB_ICON_GAP + icon_width(ICON_BATTERY));
        const uint16_t low = (uint16_t)(icon_width(ICON_WARNING) + SB_ICON_GAP + ws("LOW"));
        if (chg > box) box = chg;
        if (low > box) box = low;
        printf("   icon battery box [%u,%u)\n", SB_BATT_RIGHT - box, SB_BATT_RIGHT);
        CHECK(CLEAR_OF((unsigned)(SB_BATT_RIGHT - box), SB_BATT_RIGHT, model_l, SB_MODEL_RIGHT),
              "icon battery box [%u,%u) runs into 2C53T", SB_BATT_RIGHT - box, SB_BATT_RIGHT);
        /* N8: the same box with a '%' sign (what the text mode prints) must
         * be caught: that is why the icon mode drops it. */
        const uint16_t pbox = (uint16_t)(icon_width(ICON_BATTERY) + SB_ICON_GAP + ws("100%"));
        CHECK(!CLEAR_OF((unsigned)(SB_BATT_RIGHT - pbox), SB_BATT_RIGHT, model_l, SB_MODEL_RIGHT),
              "N8: icon + \"100%%\" overlapping 2C53T not detected");
    }

    /* GEN (the generator drives PA5, any mode): its own box, left of PC,
     * clear of the widest mode name, of PC and of the model name. */
    const uint16_t gr = scope_rd_gen_right(wm, sb_box_w(ws(SB_PC_TEXT), icon_width(ICON_PC)));
    const uint16_t gl = (uint16_t)(gr - sb_box_w(ws(SB_GEN_TEXT), icon_width(ICON_GEN)));
    printf("   mode name ends %u, GEN [%u,%u), PC [%u,%u), 2C53T [%u,%u)\n",
           mode_end, gl, gr, pl, pr, model_l, SB_MODEL_RIGHT);
    CHECK(gr > gl && gl > SB_MODE_X, "GEN box [%u,%u) is degenerate", gl, gr);
    CHECK(CLEAR_OF(gl, gr, SB_MODE_X, mode_end), "GEN [%u,%u) runs into the mode name [%u,%u)",
          gl, gr, SB_MODE_X, mode_end);
    CHECK(CLEAR_OF(gl, gr, pl, pr), "GEN [%u,%u) runs into PC [%u,%u)", gl, gr, pl, pr);
    CHECK(CLEAR_OF(gl, gr, model_l, SB_MODEL_RIGHT), "GEN [%u,%u) runs into 2C53T", gl, gr);
    /* N6: GEN right-aligned where PC ends (one shared box) must be flagged. */
    const uint16_t n6r = pr, n6l = (uint16_t)(n6r - ws(SB_GEN_TEXT));
    CHECK(!CLEAR_OF(n6l, n6r, pl, pr), "N6: GEN over PC not detected");
    /* N7: GEN with no gap after the widest mode name ("SIGGEN") must be
     * flagged by the same predicate. */
    const uint16_t n7l = mode_end, n7r = (uint16_t)(n7l + ws(SB_GEN_TEXT));
    CHECK(!CLEAR_OF(n7l, n7r, SB_MODE_X, mode_end), "N7: GEN touching the mode name not detected");
}

/* Body of the test, run once per font family (main below). */
static int test_body(void)
{
    printf("scope_readout -- badge text, why-not, counter, state line, PC\n");
    printf("================================================================\n");
    check_formatters();
    check_badges();
    check_why();
    check_counter();
    check_state_line();
    check_pc();
    printf("================================================================\n");
    if (failed == 0) {
        printf("PASS -- %d checks\n", checks);
        return 0;
    }
    printf("FAIL -- %d of %d checks failed\n", failed, checks);
    return 1;
}

int main(void)
{
    return font_test_each_family(test_body);
}
