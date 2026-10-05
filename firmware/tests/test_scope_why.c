/*
 * Host tests for the "why not?" reasons (scope_why.c).
 *
 * Two things are tested, and the second is the one with teeth:
 *
 *   1. THE TEXT. Every cause has its own two lines, ASCII only, at most
 *      SCOPE_WHY_LINE_MAX characters, and at most 316 px in font_small
 *      (measured with the real glyph advances from src/fonts/font_small.c,
 *      not estimated). Each cause carries a keyword that appears in no other
 *      cause, so a swapped or shifted table row fails.
 *   2. THE MAPPING AGREES WITH THE GLASS. Each value is rendered through the
 *      formatter the screen uses (scope_probe_range_label, scope_timebase_label,
 *      scope_probe_format_counts, scope_cursor_format, scope_freq_estimate on
 *      a real record) and the marker it printed — "--", "~", "cnt", "smp",
 *      "px" or nothing — must be explained by the cause the classifier gives.
 *      A classifier that drifted from the renderer fails here even if every
 *      cause is individually "reasonable".
 *
 * VERIFIED BY MUTATION (2026-10-02): each applied to a scratch copy of
 * src/, this file rebuilt against it, run went red [FAIL lines].
 *   W1  two table rows swapped (RATE_NONE <-> CAL_NONE)                [2]
 *   W2  freq: "not sharp" tested before "< 4 periods"                   [1]
 *   W3  freq: display/FPGA code mismatch not checked                    [1]
 *   W4  vdiv: the x10 caveat dropped                                    [6]
 *   W5  cursor: 1/dt with dx == 0 reported as "rate not measured"      [21]
 *   W6  amplitude: clip checked before "cnt" (answers the wrong question) [16]
 *   W7  record_clipped reads the record head                            [2]
 *   W8  autoset: DONE ignores the rough-timebase flag                   [1]
 *   W9  a line over the length limit                                   [1]
 *   W10 scope_autoset_trigger_level() never flags an unreachable code  [1]
 *       (added after review 2026-10-02; drives the helper the binding uses)
 */

#include "../src/ui/scope_why.h"
#include "../src/ui/scope_cal.h"
#include "../src/ui/scope_cursor.h"
#include "../src/ui/scope_freq.h"
#include "../src/ui/scope_measure.h"
#include "../src/ui/scope_probe.h"
#include "../src/ui/scope_record.h"
#include "../src/ui/scope_timebase.h"
#include "../src/fonts/font.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>
#include "font_px.h"   /* font_test_each_family() */

static int failures = 0;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                       \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
            failures++;                                                       \
        }                                                                     \
    } while (0)

static unsigned px_width(const char *s, const font_t *f)
{
    unsigned w = 0;
    for (; *s; s++) {
        const unsigned c = (unsigned char)*s;
        if (c < f->first_char || c > f->last_char) return 9999u;
        w += f->advances[f->charmap[c - f->first_char]];
    }
    return w;
}

static void lower(char *d, const char *s, size_t n)
{
    size_t i = 0;
    for (; s[i] && i + 1 < n; i++) d[i] = (char)tolower((unsigned char)s[i]);
    d[i] = '\0';
}

/* ── 1. the text ───────────────────────────────────────────────────────── */

/* One keyword per cause that must appear in that cause's text and nowhere
 * else. Stated here, independently of the table. */
static const char *const keyword[SCOPE_WHY_COUNT] = {
    [SCOPE_WHY_NO_CAPTURE]         = "no capture",
    [SCOPE_WHY_CH_OFF]             = "channel is off",
    [SCOPE_WHY_DEMO]               = "demo",
    [SCOPE_WHY_SPI3_TIMEOUT]       = "timing out",
    [SCOPE_WHY_CAL_NONE]           = "tier none",
    [SCOPE_WHY_CAL_PROVISIONAL]    = "range cal provisional",
    [SCOPE_WHY_PROBE_RATIO]        = "x10",
    [SCOPE_WHY_CLIPPED]            = "clipped at the adc rail",
    [SCOPE_WHY_TOO_SMALL]          = "6 adc counts",
    [SCOPE_WHY_NO_OFFSET_CAL]      = "0 v reference",
    [SCOPE_WHY_RATE_NONE]          = "rate not measured",
    [SCOPE_WHY_RATE_PROVISIONAL]   = "rate provisional",
    [SCOPE_WHY_RATE_MISMATCH]      = "fpga timebase differ",
    [SCOPE_WHY_FREQ_NO_PEAK]       = "no spectral peak",
    [SCOPE_WHY_FREQ_FEW_PERIODS]   = "< 4 periods",
    [SCOPE_WHY_FREQ_NOT_SHARP]     = "not one clean tone",
    [SCOPE_WHY_FEW_CROSSINGS]      = "< 2 periods",
    [SCOPE_WHY_CURSOR_SAME_COL]    = "same column",
    [SCOPE_WHY_CURSOR_NO_SCALE]    = "screen pixels",
    [SCOPE_WHY_NOT_APPLIED]        = "not applied",
    [SCOPE_WHY_AUTO_RUNNING]       = "in progress",
    [SCOPE_WHY_AUTO_NO_SIGNAL]     = "no ac signal",
    [SCOPE_WHY_AUTO_NO_CHANNEL]    = "both channels",
    [SCOPE_WHY_AUTO_TOO_BIG]       = "largest v/div",
    [SCOPE_WHY_AUTO_OFF_CENTRE]    = "centring",
    [SCOPE_WHY_AUTO_UNSETTLED]     = "8 passes",
    [SCOPE_WHY_AUTO_RANGE_NONE]    = "no calibrated range",
    [SCOPE_WHY_AUTO_AMP_SMALL]     = "< 2 div",
    [SCOPE_WHY_AUTO_RANGE_OSC]     = "v/div choice",
    [SCOPE_WHY_AUTO_TB_ROUGH]      = "edge count",
    [SCOPE_WHY_AUTO_TB_SLOW]       = "slowest",
    [SCOPE_WHY_AUTO_TB_FAST]       = "faster than",
    [SCOPE_WHY_AUTO_TB_BAND]       = "2-4 periods",
    [SCOPE_WHY_AUTO_TB_BOUNCE]     = "timebase choice",
    [SCOPE_WHY_AUTO_TB_UNVERIFIED] = "one timebase only",
    [SCOPE_WHY_AUTO_ALIAS]         = "moved with the timebase",
    [SCOPE_WHY_AUTO_TRIG_SOFT]     = "ch2 trigger",
    [SCOPE_WHY_AUTO_TRIG_CLAMPED]  = "trigger level",
};

static void test_text(void)
{
    CHECK(scope_why_line(SCOPE_WHY_OK, 0)[0] == '\0' &&
          scope_why_line(SCOPE_WHY_OK, 1)[0] == '\0',
          "OK must have no text");
    CHECK(scope_why_line(SCOPE_WHY_COUNT, 0)[0] == '\0' &&
          scope_why_line((scope_why_t)200, 1)[0] == '\0' &&
          scope_why_line(SCOPE_WHY_CAL_NONE, 2)[0] == '\0',
          "out-of-range cause or line must give \"\", never NULL");

    for (int w = 1; w < SCOPE_WHY_COUNT; w++) {
        const char *l1 = scope_why_line((scope_why_t)w, 0);
        const char *l2 = scope_why_line((scope_why_t)w, 1);
        CHECK(l1[0] != '\0', "cause %d has no text", w);
        for (int k = 0; k < 2; k++) {
            const char *l = k ? l2 : l1;
            CHECK(strlen(l) <= SCOPE_WHY_LINE_MAX, "cause %d line %d is %zu chars: '%s'",
                  w, k, strlen(l), l);
            for (const char *p = l; *p; p++)
                CHECK(*p >= 32 && *p <= 126, "cause %d line %d: non-ASCII byte", w, k);
            CHECK(px_width(l, &font_small) <= 316u,
                  "cause %d line %d is %u px in font_small: '%s'", w, k,
                  px_width(l, &font_small), l);
        }

        CHECK(keyword[w] != NULL, "cause %d has no keyword in the test", w);
        if (keyword[w] == NULL) continue;
        int found_in = 0, own = 0;
        for (int v = 1; v < SCOPE_WHY_COUNT; v++) {
            char a[64], b[64], both[130];
            lower(a, scope_why_line((scope_why_t)v, 0), sizeof(a));
            lower(b, scope_why_line((scope_why_t)v, 1), sizeof(b));
            snprintf(both, sizeof(both), "%s / %s", a, b);
            if (strstr(both, keyword[w]) != NULL) {
                found_in++;
                if (v == w) own = 1;
            }
        }
        CHECK(own, "cause %d text '%s / %s' lacks its keyword '%s'", w, l1, l2, keyword[w]);
        CHECK(found_in == 1, "keyword '%s' appears in %d causes", keyword[w], found_in);
    }

    static const scope_autoset_status_t st[] = {
        SCOPE_AUTOSET_AGAIN, SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_NO_SIGNAL,
        SCOPE_AUTOSET_CLIPPED, SCOPE_AUTOSET_UNSETTLED };
    for (unsigned i = 0; i < sizeof(st) / sizeof(st[0]); i++) {
        const char *t = scope_why_autoset_title(st[i]);
        /* the popup is 200 px wide, 1 px border each side, drawn in font_large */
        CHECK(px_width(t, &font_large) <= 196u, "title '%s' is %u px in font_large",
              t, px_width(t, &font_large));
    }
}

/* ── 2. the mapping agrees with the glass ──────────────────────────────── */

static void test_vdiv_matches_the_label(void)
{
    for (uint8_t ch = 1; ch <= 2; ch++)
        for (uint8_t r = 0; r < SCOPE_CAL_RANGE_COUNT; r++)
            for (int p = 0; p < PROBE_COUNT; p++) {
                char lbl[16];
                scope_probe_range_label(ch, r, (probe_t)p, lbl, sizeof(lbl));
                const scope_why_t w = scope_why_vdiv(ch, r, (probe_t)p);
                if (strcmp(lbl, "--") == 0)
                    CHECK(w == SCOPE_WHY_CAL_NONE, "ch%u r%u p%d: '--' explained by %d", ch, r, p, w);
                else if (lbl[0] == '~')
                    CHECK(w == SCOPE_WHY_CAL_PROVISIONAL, "ch%u r%u p%d: '~' explained by %d", ch, r, p, w);
                else if (p == PROBE_10X)
                    CHECK(w == SCOPE_WHY_PROBE_RATIO, "ch%u r%u x10 plain '%s': %d", ch, r, lbl, w);
                else
                    CHECK(w == SCOPE_WHY_OK, "ch%u r%u x1 plain '%s': %d", ch, r, lbl, w);
            }
}

static void test_timebase_matches_the_label(void)
{
    for (unsigned c = 0; c < SCOPE_TIMEBASE_CODE_COUNT + 3u; c++) {
        char lbl[16];
        scope_timebase_label((uint8_t)c, lbl, sizeof(lbl));
        const scope_why_t w = scope_why_timebase((uint8_t)c);
        if (strcmp(lbl, "--") == 0)
            CHECK(w == SCOPE_WHY_RATE_NONE, "code 0x%02X '--': %d", c, w);
        else if (lbl[0] == '~')
            CHECK(w == SCOPE_WHY_RATE_PROVISIONAL, "code 0x%02X '~': %d", c, w);
        else
            CHECK(w == SCOPE_WHY_OK, "code 0x%02X '%s': %d", c, lbl, w);
        CHECK(scope_why_fft((uint8_t)c, (uint8_t)c) == w,
              "code 0x%02X: FFT axis and H= label must agree", c);
    }
    CHECK(scope_why_fft(0x10u, 0x0Eu) == SCOPE_WHY_RATE_MISMATCH,
          "FFT with display != FPGA code must say mismatch (scope_ui.c:2382-2388)");
}

static void test_amplitude_matches_the_badge(void)
{
    for (uint8_t ch = 1; ch <= 2; ch++)
        for (uint8_t r = 0; r < SCOPE_CAL_RANGE_COUNT; r++)
            for (int p = 0; p < PROBE_COUNT; p++) {
                char v[16];
                scope_probe_format_counts(ch, r, (probe_t)p, 120.0f, v, sizeof(v));
                const scope_why_t w = scope_why_amplitude(true, true, ch, r, (probe_t)p, false);
                if (strstr(v, "cnt") != NULL)
                    CHECK(w == SCOPE_WHY_CAL_NONE, "ch%u r%u: '%s' explained by %d", ch, r, v, w);
                else if (v[0] == '~')
                    CHECK(w == SCOPE_WHY_CAL_PROVISIONAL, "ch%u r%u: '%s' explained by %d", ch, r, v, w);
                else
                    CHECK(w == (p == PROBE_10X ? SCOPE_WHY_PROBE_RATIO : SCOPE_WHY_OK),
                          "ch%u r%u p%d: '%s' explained by %d", ch, r, p, v, w);

                /* A clipped record: a volts figure is a lower bound and says
                 * so; a "cnt" figure is still explained by the missing cal. */
                const scope_why_t wc = scope_why_amplitude(true, true, ch, r, (probe_t)p, true);
                if (strstr(v, "cnt") != NULL)
                    CHECK(wc == SCOPE_WHY_CAL_NONE, "ch%u r%u clipped cnt: %d", ch, r, wc);
                else
                    CHECK(wc == SCOPE_WHY_CLIPPED, "ch%u r%u clipped volts: %d", ch, r, wc);
            }
    CHECK(scope_why_amplitude(false, true, 1, 6, PROBE_1X, false) == SCOPE_WHY_NO_CAPTURE,
          "no capture");
    CHECK(scope_why_amplitude(true, false, 1, 6, PROBE_1X, false) == SCOPE_WHY_CH_OFF,
          "channel off");
}

static void test_cursor_matches_the_readout(void)
{
    static const int32_t dxs[] = { 0, 37, -12 };
    for (unsigned c = 0; c < SCOPE_TIMEBASE_CODE_COUNT; c++)
        for (unsigned i = 0; i < 3; i++) {
            char s[24];
            const int32_t dx = dxs[i];
            scope_cursor_reading_t r = scope_cursor_delta_t((uint8_t)c, dx);
            scope_cursor_format(&r, s, sizeof(s));
            scope_why_t w = scope_why_cursor(&r, dx, PROBE_1X);
            if (strstr(s, "smp")) CHECK(w == SCOPE_WHY_RATE_NONE, "dt '%s': %d", s, w);
            else if (s[0] == '~') CHECK(w == SCOPE_WHY_RATE_PROVISIONAL, "dt '%s': %d", s, w);
            else CHECK(w == SCOPE_WHY_OK, "dt '%s' code 0x%02X: %d", s, c, w);

            r = scope_cursor_one_over_dt((uint8_t)c, dx);
            scope_cursor_format(&r, s, sizeof(s));
            w = scope_why_cursor(&r, dx, PROBE_1X);
            if (strcmp(s, "--") == 0)
                CHECK(w == (dx == 0 ? SCOPE_WHY_CURSOR_SAME_COL : SCOPE_WHY_RATE_NONE),
                      "1/dt '--' dx %d code 0x%02X: %d", dx, c, w);
            else if (s[0] == '~') CHECK(w == SCOPE_WHY_RATE_PROVISIONAL, "1/dt '%s': %d", s, w);
            else CHECK(w == SCOPE_WHY_OK, "1/dt '%s': %d", s, w);
        }

    for (uint8_t r = 0; r < SCOPE_CAL_RANGE_COUNT; r++)
        for (int k = 0; k < 2; k++)
            for (int p = 0; p < PROBE_COUNT; p++) {
                const scope_cursor_vmap_t m = { k ? 1.25f : 0.0f, 1u, r };
                const scope_cursor_reading_t rd = scope_cursor_delta_v_probe(&m, (probe_t)p, 30);
                char s[24];
                scope_cursor_format(&rd, s, sizeof(s));
                const scope_why_t w = scope_why_cursor(&rd, 0, (probe_t)p);
                if (strstr(s, "px")) CHECK(w == SCOPE_WHY_CURSOR_NO_SCALE, "dV '%s': %d", s, w);
                else if (strstr(s, "cnt")) CHECK(w == SCOPE_WHY_CAL_NONE, "dV '%s': %d", s, w);
                else if (s[0] == '~') CHECK(w == SCOPE_WHY_CAL_PROVISIONAL, "dV '%s': %d", s, w);
                else CHECK(w == (p == PROBE_10X ? SCOPE_WHY_PROBE_RATIO : SCOPE_WHY_OK),
                           "dV '%s' p%d: %d", s, p, w);
            }
}

/* Records through the real estimator. */
#define N 1024u
static uint8_t rec[N];

static void fill_sine(float cycles, float amp, float ph)
{
    for (unsigned i = 0; i < N; i++)
        rec[i] = (uint8_t)(128.0f + amp * sinf(2.0f * 3.14159265f * cycles * (float)i / (float)N + ph) + 0.5f);
}

static scope_why_t freq_why_for(uint8_t code, bool *answered, scope_freq_t *fr)
{
    *answered = scope_freq_estimate(rec, N, scope_timebase_sample_rate(code), fr);
    return scope_why_freq(true, true, code, code, *answered, fr);
}

static void test_freq_matches_the_estimator(void)
{
    scope_freq_t fr;
    bool ok;

    fill_sine(40.3f, 80.0f, 0.3f);
    CHECK(freq_why_for(0x10u, &ok, &fr) == SCOPE_WHY_OK && ok, "clean sine at 0x10: OK");
    CHECK(freq_why_for(0x07u, &ok, &fr) == SCOPE_WHY_RATE_PROVISIONAL && ok,
          "clean sine at PROVISIONAL 0x07: answered, with the rate caveat");
    CHECK(freq_why_for(0x03u, &ok, &fr) == SCOPE_WHY_RATE_NONE && !ok,
          "code 0x03 has no rate: the reason is the rate, not the record");
    CHECK(scope_why_freq(true, true, 0x10u, 0x0Eu, true, &fr) == SCOPE_WHY_RATE_MISMATCH,
          "an answer computed for a code the FPGA is not running is suspect");

    memset(rec, 131, N);
    CHECK(freq_why_for(0x10u, &ok, &fr) == SCOPE_WHY_FREQ_NO_PEAK && !ok,
          "flat record: no peak (window %u)", fr.window);

    fill_sine(0.15f, 60.0f, 2.1f);   /* a slow signal at a fast timebase */
    scope_why_t w = freq_why_for(0x08u, &ok, &fr);
    CHECK(!ok && w == SCOPE_WHY_FREQ_FEW_PERIODS,
          "0.15 period: '< 4 periods' expected, got %d (bin %.2f sharp %.2f)",
          w, (double)fr.bin, (double)fr.sharpness);

    fill_sine(2.6f, 60.0f, 0.7f);    /* sharp, but below MIN_BIN */
    w = freq_why_for(0x10u, &ok, &fr);
    CHECK(!ok && w == SCOPE_WHY_FREQ_FEW_PERIODS, "2.6 cycles: got %d (bin %.2f sharp %.2f)",
          w, (double)fr.bin, (double)fr.sharpness);

    /* Too few periods AND not sharp: the actionable reason is the timebase
     * (more cycles in the record is also what sharpens a peak). Driven with
     * diagnostics by hand: with real records the two gates barely overlap,
     * because below ~3 bins the harmonic comb's +/-1-bin windows tile the
     * whole spectrum and sharpness reads 1.0 whatever the noise (a 2.6-cycle
     * sine under +/-30 counts of noise scored 1.00) — MIN_BIN is the only
     * gate that works down there. */
    {
        const scope_freq_t both = { 0.0f, 2.0f, 0.50f, (uint16_t)N, false };
        CHECK(scope_why_freq(true, true, 0x10u, 0x10u, false, &both) ==
              SCOPE_WHY_FREQ_FEW_PERIODS,
              "both gates: '< 4 periods' must win");
        const scope_freq_t torn = { 0.0f, 40.0f, 0.50f, (uint16_t)N, false };
        CHECK(scope_why_freq(true, true, 0x10u, 0x10u, false, &torn) ==
              SCOPE_WHY_FREQ_NOT_SHARP, "sharpness alone");
    }

    /* Broadband: no tone anywhere. */
    uint32_t x = 0x2C53u;
    for (unsigned i = 0; i < N; i++) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        rec[i] = (uint8_t)(88u + (x % 81u));
    }
    w = freq_why_for(0x10u, &ok, &fr);
    CHECK(!ok, "noise answered %.1f Hz", (double)fr.hz);
    CHECK(w == (fr.bin < SCOPE_FREQ_MIN_BIN ? SCOPE_WHY_FREQ_FEW_PERIODS : SCOPE_WHY_FREQ_NOT_SHARP),
          "noise: classifier disagrees with the estimator's own gates (%d)", w);
    CHECK(w == SCOPE_WHY_FREQ_NOT_SHARP,
          "this noise record should be refused for sharpness (bin %.1f sharp %.2f)",
          (double)fr.bin, (double)fr.sharpness);

    CHECK(scope_why_freq(false, true, 0x10u, 0x10u, false, NULL) == SCOPE_WHY_NO_CAPTURE, "no capture");
    CHECK(scope_why_freq(true, false, 0x10u, 0x10u, false, NULL) == SCOPE_WHY_CH_OFF, "ch off");
}

static void test_period_and_duty(void)
{
    scope_measure_t m;

    memset(rec, 130, N);
    scope_measure_record(rec, N, &m);
    CHECK(scope_why_duty(true, true, &m) == SCOPE_WHY_TOO_SMALL, "flat duty");
    CHECK(scope_why_period(true, true, false, SCOPE_WHY_FREQ_NO_PEAK, &m) == SCOPE_WHY_TOO_SMALL,
          "flat period");

    fill_sine(0.6f, 70.0f, 0.0f);    /* one rising crossing at most */
    scope_measure_record(rec, N, &m);
    CHECK(m.level_valid && !m.period_valid, "fixture: swing but no period");
    CHECK(scope_why_period(true, true, false, SCOPE_WHY_FREQ_FEW_PERIODS, &m) == SCOPE_WHY_FEW_CROSSINGS,
          "under one period: '< 2 periods'");
    CHECK(scope_why_duty(true, true, &m) == SCOPE_WHY_OK, "a swing has a duty");

    fill_sine(9.3f, 70.0f, 0.0f);
    scope_measure_record(rec, N, &m);
    CHECK(m.period_valid, "fixture: periodic");
    /* "Nsmp": the period exists, its Hz was refused — the Freq reason. */
    CHECK(scope_why_period(true, true, false, SCOPE_WHY_RATE_NONE, &m) == SCOPE_WHY_RATE_NONE,
          "Nsmp at a NONE code");
    CHECK(scope_why_period(true, true, false, SCOPE_WHY_FREQ_NOT_SHARP, &m) == SCOPE_WHY_FREQ_NOT_SHARP,
          "Nsmp after a sharpness refusal");
    CHECK(scope_why_period(true, true, true, SCOPE_WHY_OK, &m) == SCOPE_WHY_OK, "seconds");
}

static void test_record_clipped(void)
{
    memset(rec, 128, N);
    for (unsigned i = 0; i < SCOPE_RECORD_HEAD_SKIP; i++) rec[i] = 0;
    CHECK(!scope_why_record_clipped(rec, N), "zeros in the head are not a clip");
    rec[600] = 255;
    CHECK(!scope_why_record_clipped(rec, N), "one sample at the rail is a noise tail");
    rec[601] = 254;
    CHECK(scope_why_record_clipped(rec, N), "two body samples at the rail are a clip");
    memset(rec, 128, N);
    rec[300] = 1; rec[700] = 0;
    CHECK(scope_why_record_clipped(rec, N), "low rail");
}

/* fpga_trigger_code_from_level(), fpga.c:3666-3674, transcribed. */
static uint8_t why_fpga_map(int level)
{
    if (level < -100) level = -100;
    if (level >  100) level =  100;
    int code = 128 + (level * 256) / 206;
    if (code < 1)   code = 1;
    if (code > 254) code = 254;
    return (uint8_t)code;
}

static scope_autoset_out_t as_out(scope_autoset_status_t st, uint16_t f, uint16_t cf0, uint16_t cf1)
{
    scope_autoset_out_t o;
    memset(&o, 0, sizeof(o));
    o.status = st; o.flags = f; o.ch_flags[0] = cf0; o.ch_flags[1] = cf1;
    return o;
}

static void test_autoset_reasons(void)
{
    scope_autoset_out_t o;
#define AS(st, f, c0, c1, want) do { o = as_out(st, f, c0, c1); \
        CHECK(scope_why_autoset(&o) == (want), "autoset %d f 0x%04X cf 0x%02X/0x%02X: %d, want %d", \
              st, (unsigned)(f), (unsigned)(c0), (unsigned)(c1), scope_why_autoset(&o), (want)); } while (0)

    AS(SCOPE_AUTOSET_AGAIN, 0, 0, 0, SCOPE_WHY_AUTO_RUNNING);
    AS(SCOPE_AUTOSET_NO_SIGNAL, 0, 0, 0, SCOPE_WHY_AUTO_NO_SIGNAL);
    AS(SCOPE_AUTOSET_NO_SIGNAL, SCOPE_AUTOSET_F_NO_CHANNEL, 0, 0, SCOPE_WHY_AUTO_NO_CHANNEL);
    AS(SCOPE_AUTOSET_NO_SIGNAL, SCOPE_AUTOSET_F_NO_CAPTURE, 0, 0, SCOPE_WHY_NO_CAPTURE);
    AS(SCOPE_AUTOSET_CLIPPED, 0, SCOPE_AUTOSET_CF_AMP_BIG, 0, SCOPE_WHY_AUTO_TOO_BIG);
    AS(SCOPE_AUTOSET_CLIPPED, 0, 0, SCOPE_AUTOSET_CF_OFF_CENTRE, SCOPE_WHY_AUTO_OFF_CENTRE);
    AS(SCOPE_AUTOSET_UNSETTLED, SCOPE_AUTOSET_F_PASS_LIMIT, 0, 0, SCOPE_WHY_AUTO_UNSETTLED);
    AS(SCOPE_AUTOSET_DONE, 0, 0, 0, SCOPE_WHY_OK);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_TB_ROUGH | SCOPE_AUTOSET_F_TB_OUT_OF_BAND,
       SCOPE_AUTOSET_CF_AMP_SMALL, 0, SCOPE_WHY_AUTO_TB_ROUGH);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_NO_FREQ | SCOPE_AUTOSET_F_TB_LIMIT_SLOW, 0, 0,
       SCOPE_WHY_AUTO_TB_SLOW);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_TB_OUT_OF_BAND | SCOPE_AUTOSET_F_TB_PROVISIONAL, 0, 0,
       SCOPE_WHY_AUTO_TB_BAND);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_TB_UNVERIFIED, SCOPE_AUTOSET_CF_RANGE_PROVISIONAL, 0,
       SCOPE_WHY_AUTO_TB_UNVERIFIED);
    AS(SCOPE_AUTOSET_DONE, 0, SCOPE_AUTOSET_CF_RANGE_PROVISIONAL | SCOPE_AUTOSET_CF_AMP_SMALL, 0,
       SCOPE_WHY_AUTO_AMP_SMALL);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_TB_PROVISIONAL, SCOPE_AUTOSET_CF_RANGE_PROVISIONAL, 0,
       SCOPE_WHY_CAL_PROVISIONAL);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_TB_PROVISIONAL, 0, 0, SCOPE_WHY_RATE_PROVISIONAL);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_TB_BOUNCE | SCOPE_AUTOSET_F_TB_ROUGH, 0, 0,
       SCOPE_WHY_AUTO_TB_BOUNCE);
    AS(SCOPE_AUTOSET_DONE, 0, 0, SCOPE_AUTOSET_CF_RANGE_NONE, SCOPE_WHY_AUTO_RANGE_NONE);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_ALIAS, SCOPE_AUTOSET_CF_OSCILLATION, 0,
       SCOPE_WHY_AUTO_RANGE_OSC);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_ALIAS, 0, 0, SCOPE_WHY_AUTO_ALIAS);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_TRIG_SOFT_ONLY, 0, 0, SCOPE_WHY_AUTO_TRIG_SOFT);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_TRIG_CLAMPED, 0, 0, SCOPE_WHY_AUTO_TRIG_CLAMPED);
    AS(SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_F_TB_LIMIT_FAST, 0, 0, SCOPE_WHY_AUTO_TB_FAST);
#undef AS

    /* Through the helper the binding gets the level from: a register code the
     * control cannot reach (it spans 4..252, fpga.c:3666-3674, transcribed
     * below) must reach the why text with no state kept by the binding. */
    {
        o = as_out(SCOPE_AUTOSET_DONE, 0, 0, 0);
        o.trig_valid = true;
        o.trig_reg_code = 254u;
        int16_t lv = 0;
        CHECK(scope_autoset_trigger_level(&o, why_fpga_map, &lv) &&
              scope_why_autoset(&o) == SCOPE_WHY_AUTO_TRIG_CLAMPED,
              "reg 254 through the helper: why %d", scope_why_autoset(&o));
        o = as_out(SCOPE_AUTOSET_DONE, 0, 0, 0);
        o.trig_valid = true;
        o.trig_reg_code = 156u;
        CHECK(scope_autoset_trigger_level(&o, why_fpga_map, &lv) &&
              scope_why_autoset(&o) == SCOPE_WHY_OK,
              "reg 156 (centred) through the helper: why %d", scope_why_autoset(&o));
    }

    /* And from a real step: no record on the one enabled channel. */
    scope_autoset_session_t s;
    scope_autoset_begin(&s, 6u, 6u, 0x10u);
    scope_autoset_in_t in;
    memset(&in, 0, sizeof(in));
    in.ch[0].enabled = true; in.ch[0].range_idx = 6u; in.ch[1].range_idx = 6u;
    in.tb_code = 0x10u;
    scope_autoset_step(&s, &in, &o);
    CHECK(scope_why_autoset(&o) == SCOPE_WHY_NO_CAPTURE, "real step without a record");
}

/* Body of the test, run once per font family (main below). */
static int test_body(void)
{
    test_text();
    test_vdiv_matches_the_label();
    test_timebase_matches_the_label();
    test_amplitude_matches_the_badge();
    test_cursor_matches_the_readout();
    test_freq_matches_the_estimator();
    test_period_and_duty();
    test_record_clipped();
    test_autoset_reasons();

    if (failures == 0) {
        printf("test_scope_why: PASS\n");
        return 0;
    }
    printf("test_scope_why: %d FAILURES\n", failures);
    return 1;
}

int main(void)
{
    return font_test_each_family(test_body);
}
