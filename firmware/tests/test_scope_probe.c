/*
 * Host tests for the probe factor (scope_probe.c) and its one consumer that
 * already exists, the cursor dV (scope_cursor.c).
 *
 * The probe control has existed since the start and reached no number: the
 * decorative-control defect. These tests pin the four rules in scope_probe.h,
 * which are what stop the fix from becoming a different defect:
 *
 *   1. x1 is byte-identical to the strings the instrument printed before
 *      (every scope_cal_range_label entry), so binding a call site to this
 *      module is a no-op until the user picks x10;
 *   2. x10 multiplies VOLTS by exactly ten and nothing else — a range with no
 *      calibration stays "--" / raw counts (a count is measured after the
 *      probe; "370cnt" for 37 counts would be an invented unit);
 *   3. the tier ('~') does not move with the probe;
 *   4. an out-of-domain probe value refuses rather than clamping.
 *
 * Expected strings are LITERALS computed from the bench table (scope_cal.c)
 * by hand/float32, not recomputed through the code under test, so a formula
 * error in the module cannot agree with itself.
 *
 * NEGATIVE CONTROLS at the bottom transcribe the plausible wrong
 * implementations (factor ignored, factor applied to the counts fallback,
 * truncating formatter, ten applied to the tier) and assert this suite
 * rejects each one. A control that stops failing is reported as a failure.
 *
 * VERIFIED BY MUTATION (2026-10-02): each line below was applied to a scratch
 * copy of src/, this file rebuilt against it, and the run went red.
 *   P1  scope_probe_factor() always returns 1 (probe ignored)      -> caught
 *   P2  the counts fallback multiplied by the factor ("370cnt")     -> caught
 *   P3  fmt_volts()'s truncation instead of one rounding            -> caught
 *   P4  x10 demotes MEASURED to PROVISIONAL                         -> caught
 *   P5  an out-of-domain probe clamps to x10                        -> caught
 *   P6  mV/V chosen on the unrounded value ("1000mV")               -> caught
 *   P7  scope_cursor_delta_v_probe() uses scope_cal's gain          -> caught
 *   P8  an uncalibrated label prints "0mV" instead of "--"          -> caught
 *   P9  "-0mV" for a value that rounds to zero                      -> caught
 *   P10 "-0cnt" for a count difference that rounds to zero          -> caught
 *       (added after review 2026-10-02: mutant Pb survived P1-P9)
 *
 * Merge with upstream EXP-70 (2026-10-05): upstream applies the probe inside
 * scope_cal through a registered source. test_probe_scales_once_end_to_end()
 * registers the source main.c does and pins x10 = exactly ten times the BNC
 * on every on-screen path (state line, badges' gain, cursor), the BNC
 * calibration table unchanged, and a double-scaling negative control.
 * Verified by mutation the same day:
 *   E1  scope_probe_volts_per_count() back on scope_cal_volts_per_count()
 *       (x100 under the source)                                     -> caught
 *   E2  scope_cursor_delta_v() on the BNC gain (probe ignored)       -> caught
 */

#include "../src/ui/scope_probe.h"
#include "../src/ui/scope_cal.h"
#include "../src/ui/scope_cursor.h"

#include <math.h>
#include <stdio.h>
#include <string.h>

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

static int close_rel(float a, float b, float tol)
{
    const float m = fabsf(b) > 1e-12f ? fabsf(b) : 1.0f;
    return fabsf(a - b) / m <= tol;
}

/*
 * The bench table rendered by hand (float32, SCOPE_CAL_SOURCE_SCALE 0.92,
 * 32 counts/div). x1 column = the labels in docs (ui-map §2 "Derived
 * labels"); x10 column = ten times the same volts/div, rounded once.
 */
static const char *const exp_x1[2][10] = {
    { "--", "--", "--", "--", "~415mV", "643mV", "1.26V", "2.60V", "~8.22V", "~10.37V" },
    { "--", "--", "--", "--", "~279mV", "617mV", "1.23V", "2.47V", "~6.59V", "~12.51V" },
};
static const char *const exp_x10[2][10] = {
    { "--", "--", "--", "--", "~4.15V", "6.43V", "12.64V", "26.03V", "~82.15V", "~103.7V" },
    { "--", "--", "--", "--", "~2.79V", "6.17V", "12.28V", "24.67V", "~65.86V", "~125.1V" },
};

/* ── 1. x1 changes nothing ─────────────────────────────────────────────── */

static void test_x1_is_identical_to_scope_cal(void)
{
    for (uint8_t ch = 1; ch <= 2; ch++) {
        for (uint8_t r = 0; r < SCOPE_CAL_RANGE_COUNT; r++) {
            char a[16], b[16];
            scope_cal_range_label(ch, r, a, sizeof(a));
            scope_probe_range_label(ch, r, PROBE_1X, b, sizeof(b));
            CHECK(strcmp(a, b) == 0,
                  "ch%u r%u x1: probe label '%s' != scope_cal label '%s'",
                  ch, r, b, a);
            CHECK(strcmp(b, exp_x1[ch - 1][r]) == 0,
                  "ch%u r%u x1: '%s', expected '%s'", ch, r, b, exp_x1[ch - 1][r]);

            CHECK(scope_probe_volts_per_div(ch, r, PROBE_1X) ==
                  scope_cal_volts_per_div(ch, r),
                  "ch%u r%u x1: volts/div must be scope_cal's, bit for bit", ch, r);
            CHECK(scope_probe_volts_per_count(ch, r, PROBE_1X) ==
                  scope_cal_volts_per_count(ch, r),
                  "ch%u r%u x1: volts/count must be scope_cal's, bit for bit", ch, r);
        }
    }
}

/* ── 2. x10 multiplies volts, and only volts ───────────────────────────── */

static void test_x10_labels(void)
{
    for (uint8_t ch = 1; ch <= 2; ch++) {
        for (uint8_t r = 0; r < SCOPE_CAL_RANGE_COUNT; r++) {
            char got[16];
            scope_probe_range_label(ch, r, PROBE_10X, got, sizeof(got));
            CHECK(strcmp(got, exp_x10[ch - 1][r]) == 0,
                  "ch%u r%u x10: '%s', expected '%s'", ch, r, got,
                  exp_x10[ch - 1][r]);

            const float k1  = scope_probe_volts_per_div(ch, r, PROBE_1X);
            const float k10 = scope_probe_volts_per_div(ch, r, PROBE_10X);
            CHECK(close_rel(k10, 10.0f * k1, 1e-6f),
                  "ch%u r%u: x10 volts/div %g is not ten times x1 %g",
                  ch, r, (double)k10, (double)k1);
        }
    }
}

static void test_the_owner_example(void)
{
    /* "500mV/div x10 -> 5V/div" (UX proposal). Not a table row, so through
     * the formatter: the same once-rounded path the labels use. */
    char s[16];
    scope_probe_format_volts(0.5f, s, sizeof(s));
    CHECK(strcmp(s, "500mV") == 0, "0.5 V: '%s'", s);
    scope_probe_format_volts(0.5f * scope_probe_factor(PROBE_10X), s, sizeof(s));
    CHECK(strcmp(s, "5.00V") == 0, "0.5 V x10: '%s'", s);
}

static void test_counts_are_never_scaled(void)
{
    /* Ranges 0-3 have no gain: whatever the probe, the readout is the exact
     * count the ADC saw, and "--" for the label — never "0mV", never x10. */
    for (uint8_t ch = 1; ch <= 2; ch++) {
        for (uint8_t r = 0; r < 4; r++) {
            char s[16];
            scope_probe_format_counts(ch, r, PROBE_10X, 37.0f, s, sizeof(s));
            CHECK(strcmp(s, "37cnt") == 0,
                  "ch%u r%u x10: 37 counts printed as '%s'", ch, r, s);
            scope_probe_format_counts(ch, r, PROBE_10X, -12.4f, s, sizeof(s));
            CHECK(strcmp(s, "-12cnt") == 0,
                  "ch%u r%u x10: -12.4 counts printed as '%s'", ch, r, s);
            /* A difference that rounds to zero has no sign: "0cnt", not
             * "-0cnt" (the relative trigger readout in the note produces
             * small negative counts). */
            scope_probe_format_counts(ch, r, PROBE_1X, -0.3f, s, sizeof(s));
            CHECK(strcmp(s, "0cnt") == 0,
                  "ch%u r%u: -0.3 counts printed as '%s'", ch, r, s);
            CHECK(scope_probe_volts_per_count(ch, r, PROBE_10X) == 0.0f,
                  "ch%u r%u x10: an uncalibrated range must stay at 0 V/count",
                  ch, r);
        }
    }
}

static void test_format_counts_calibrated(void)
{
    char s[16];
    /* CH1 r6: 42.95 mV/count x 0.92 = 39.514 mV/count; 100 counts = 3.9514 V */
    scope_probe_format_counts(1u, 6u, PROBE_1X, 100.0f, s, sizeof(s));
    CHECK(strcmp(s, "3.95V") == 0, "ch1 r6 100cnt x1: '%s'", s);
    scope_probe_format_counts(1u, 6u, PROBE_10X, 100.0f, s, sizeof(s));
    CHECK(strcmp(s, "39.51V") == 0, "ch1 r6 100cnt x10: '%s'", s);

    /* Provisional range, negative delta: CH1 r4 14.08 x 0.92 = 12.954 mV;
     * -20 counts = -259.1 mV. '~' leads the sign, as the cursor does. */
    scope_probe_format_counts(1u, 4u, PROBE_1X, -20.0f, s, sizeof(s));
    CHECK(strcmp(s, "~-259mV") == 0, "ch1 r4 -20cnt x1: '%s'", s);
    scope_probe_format_counts(1u, 4u, PROBE_10X, -20.0f, s, sizeof(s));
    CHECK(strcmp(s, "~-2.59V") == 0, "ch1 r4 -20cnt x10: '%s'", s);
}

/* ── 3. tier does not move with the probe ──────────────────────────────── */

static void test_tier_is_invariant(void)
{
    for (uint8_t ch = 1; ch <= 2; ch++) {
        for (uint8_t r = 0; r < SCOPE_CAL_RANGE_COUNT; r++) {
            const scope_cal_tier_t t = scope_cal_get_tier(ch, r);
            CHECK(scope_probe_tier(ch, r, PROBE_1X) == t,
                  "ch%u r%u: x1 tier differs from scope_cal", ch, r);
            CHECK(scope_probe_tier(ch, r, PROBE_10X) == t,
                  "ch%u r%u: x10 tier differs from scope_cal", ch, r);

            char a[16], b[16];
            scope_probe_range_label(ch, r, PROBE_1X, a, sizeof(a));
            scope_probe_range_label(ch, r, PROBE_10X, b, sizeof(b));
            CHECK((a[0] == '~') == (b[0] == '~'),
                  "ch%u r%u: '~' at x1 ('%s') and x10 ('%s') disagree", ch, r, a, b);
            CHECK((strcmp(a, "--") == 0) == (strcmp(b, "--") == 0),
                  "ch%u r%u: '--' at x1 ('%s') and x10 ('%s') disagree", ch, r, a, b);
        }
    }
}

/* ── 4. out-of-domain probe refuses ────────────────────────────────────── */

static void test_bad_probe_refuses(void)
{
    const probe_t bad[] = { (probe_t)PROBE_COUNT, (probe_t)7, (probe_t)255 };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        char s[16];
        CHECK(scope_probe_factor(bad[i]) == 0.0f,
              "probe %u: factor must be 0", (unsigned)bad[i]);
        CHECK(scope_probe_tier(1u, 6u, bad[i]) == SCOPE_CAL_NONE,
              "probe %u: tier must be NONE", (unsigned)bad[i]);
        scope_probe_range_label(1u, 6u, bad[i], s, sizeof(s));
        CHECK(strcmp(s, "--") == 0, "probe %u: label '%s'", (unsigned)bad[i], s);
        scope_probe_format_counts(1u, 6u, bad[i], 50.0f, s, sizeof(s));
        CHECK(strcmp(s, "50cnt") == 0, "probe %u: counts '%s'", (unsigned)bad[i], s);
    }
}

/* ── formatter: unit rollover, rounding, sign, guards ──────────────────── */

static void test_formatter(void)
{
    static const struct { float v; const char *s; } cases[] = {
        { 0.0f,      "0mV"    },
        { 0.0004f,   "0mV"    },
        { -0.0004f,  "0mV"    },   /* no "-0mV" */
        { 0.6427f,   "643mV"  },
        { 0.99949f,  "999mV"  },
        { 0.99951f,  "1.00V"  },   /* unit chosen on the ROUNDED value */
        { 1.2659f,   "1.27V"  },   /* rounds; fmt_volts truncated to 1.26V */
        { -1.234f,   "-1.23V" },
        { 9.996f,    "10.00V" },
        { 12.5051f,  "12.51V" },
        { 99.994f,   "99.99V" },
        { 99.996f,   "100.0V" },
        { 125.1234f, "125.1V" },
        { 999.94f,   "999.9V" },
        { 999.96f,   "1000V"  },
        { 4321.4f,   "4321V"  },
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        char s[16];
        scope_probe_format_volts(cases[i].v, s, sizeof(s));
        CHECK(strcmp(s, cases[i].s) == 0, "format(%g): '%s', expected '%s'",
              (double)cases[i].v, s, cases[i].s);
    }

    char s[16];
    scope_probe_format_volts(NAN, s, sizeof(s));
    CHECK(strcmp(s, "--") == 0, "NaN: '%s'", s);
    scope_probe_format_volts(2.0e6f, s, sizeof(s));
    CHECK(strcmp(s, "--") == 0, "2e6 V: '%s'", s);

    char tiny[4];
    memset(tiny, 'X', sizeof(tiny));
    scope_probe_format_volts(1.234f, tiny, sizeof(tiny));
    CHECK(tiny[3] == '\0', "format must NUL-terminate within n");
}

static void test_buffers_are_big_enough(void)
{
    /* The header promises 10 bytes for a label and 12 for a counts readout;
     * check the worst case over the whole table, both probes, full ADC span. */
    for (uint8_t ch = 1; ch <= 2; ch++) {
        for (uint8_t r = 0; r < SCOPE_CAL_RANGE_COUNT; r++) {
            for (int p = 0; p < PROBE_COUNT; p++) {
                char big[32];
                scope_probe_range_label(ch, r, (probe_t)p, big, sizeof(big));
                CHECK(strlen(big) < 10, "ch%u r%u p%d label '%s' needs > 10 bytes",
                      ch, r, p, big);
                scope_probe_format_counts(ch, r, (probe_t)p, -255.0f, big, sizeof(big));
                CHECK(strlen(big) < 12, "ch%u r%u p%d '-255cnt' -> '%s' needs > 12 bytes",
                      ch, r, p, big);
            }
        }
    }
}

/* ── the cursor goes through the probe ─────────────────────────────────── */

static scope_cursor_vmap_t vmap(uint8_t ch, uint8_t r)
{
    scope_cursor_vmap_t m = { 256.0f / 206.0f, ch, r };
    return m;
}

static void test_cursor_dv_follows_the_probe(void)
{
    for (uint8_t ch = 1; ch <= 2; ch++) {
        for (uint8_t r = 4; r < SCOPE_CAL_RANGE_COUNT; r++) {
            const scope_cursor_vmap_t m = vmap(ch, r);
            const scope_cursor_reading_t a = scope_cursor_delta_v_probe(&m, PROBE_1X, 40);
            const scope_cursor_reading_t b = scope_cursor_delta_v_probe(&m, PROBE_10X, 40);
            CHECK(a.unit == SCOPE_CURSOR_UNIT_VOLTS && b.unit == SCOPE_CURSOR_UNIT_VOLTS,
                  "ch%u r%u: calibrated cursor dV must be volts", ch, r);
            CHECK(close_rel(b.value, 10.0f * a.value, 1e-6f),
                  "ch%u r%u: x10 cursor dV %g is not 10 x %g",
                  ch, r, (double)b.value, (double)a.value);
            CHECK(a.confidence == b.confidence,
                  "ch%u r%u: cursor confidence moved with the probe", ch, r);

            /* The legacy entry point is exactly x1. */
            const scope_cursor_reading_t l = scope_cursor_delta_v(&m, 40);
            CHECK(l.unit == a.unit && l.value == a.value && l.confidence == a.confidence,
                  "ch%u r%u: scope_cursor_delta_v() is not the x1 reading", ch, r);
        }
    }

    /* Uncalibrated range: counts, identical at both probes. */
    const scope_cursor_vmap_t n = vmap(1u, 2u);
    const scope_cursor_reading_t c1  = scope_cursor_delta_v_probe(&n, PROBE_1X, 30);
    const scope_cursor_reading_t c10 = scope_cursor_delta_v_probe(&n, PROBE_10X, 30);
    CHECK(c1.unit == SCOPE_CURSOR_UNIT_COUNTS && c10.unit == SCOPE_CURSOR_UNIT_COUNTS,
          "r2 cursor dV must be counts at both probes");
    CHECK(c1.value == c10.value, "r2 cursor counts changed with the probe (%g vs %g)",
          (double)c1.value, (double)c10.value);

    /* Unknown transform: pixels, untouched by the probe. */
    const scope_cursor_vmap_t z = { 0.0f, 1u, 6u };
    const scope_cursor_reading_t px = scope_cursor_delta_v_probe(&z, PROBE_10X, 12);
    CHECK(px.unit == SCOPE_CURSOR_UNIT_PIXELS && px.value == 12.0f,
          "unknown transform at x10 must stay 12 px");

    /* Out-of-domain probe: no volts. */
    const scope_cursor_vmap_t g = vmap(1u, 6u);
    CHECK(scope_cursor_delta_v_probe(&g, (probe_t)9, 40).unit == SCOPE_CURSOR_UNIT_COUNTS,
          "out-of-domain probe must fall back to counts");
}

/* ── x10 scales EXACTLY ONCE, end to end (merge with upstream EXP-70) ──────
 *
 * Upstream applies the probe inside scope_cal_volts_per_count() through a
 * registered source; main.c registers scope_probe_state_factor(). Everything
 * on the glass reads through that: the state line and the V/div popups
 * (scope_cal_range_label: status_bar.c, input_handler.c), the Vpp/Vrms/CH2pp
 * badges (scope_cal_volts_per_count: scope_ui.c) and the cursor dV
 * (scope_cursor_delta_v). This test registers the SAME source main.c does,
 * sets x10 in scope_state, and requires every one of those to read ten times
 * the BNC -- not one (probe ignored) and not a hundred (applied twice, which
 * is what the pre-merge scope_probe helpers would have done on top of the
 * source). The expected labels are the hand-computed literals above. */
static void test_probe_scales_once_end_to_end(void)
{
    scope_state_t *ss = scope_state_get();
    scope_state_init(ss);
    scope_cal_set_probe_source(scope_probe_state_factor);   /* as main.c */
    ss->ch1.probe = PROBE_10X;
    ss->ch2.probe = PROBE_10X;

    for (uint8_t ch = 1; ch <= 2; ch++) {
        CHECK(scope_cal_probe_factor(ch) == 10.0f,
              "ch%u: the registered source must report x10", ch);
        for (uint8_t r = 0; r < SCOPE_CAL_RANGE_COUNT; r++) {
            const float bnc = scope_cal_mv_per_count(ch, r) / 1000.0f;
            const float k   = scope_cal_volts_per_count(ch, r);

            /* The gain every on-screen volts number uses: x10, once. */
            if (bnc > 0.0f)
                CHECK(close_rel(k, 10.0f * bnc, 1e-6f),
                      "ch%u r%u: on-screen gain %g is not 10 x BNC %g (x%g)",
                      ch, r, (double)k, (double)bnc, (double)(k / bnc));
            else
                CHECK(k == 0.0f, "ch%u r%u: an uncalibrated range grew a gain", ch, r);

            /* The state line / V/div popup string. Below 100 V scope_cal and
             * scope_probe format identically, so the hand literal applies;
             * the two >= 100 V entries are checked by value and prefix. */
            char lbl[16];
            scope_cal_range_label(ch, r, lbl, sizeof(lbl));
            const char *want = exp_x10[ch - 1][r];
            if (strcmp(want, "~103.7V") == 0 || strcmp(want, "~125.1V") == 0)
                CHECK(strncmp(lbl, want, 5) == 0 &&
                      close_rel(scope_cal_volts_per_div(ch, r),
                                10.0f * bnc * SCOPE_CAL_COUNTS_PER_DIV, 1e-6f),
                      "ch%u r%u: state-line label '%s', want ~%s", ch, r, lbl, want);
            else
                CHECK(strcmp(lbl, want) == 0,
                      "ch%u r%u: state-line label '%s', want '%s'", ch, r, lbl, want);

            /* The explicit-probe helpers agree with it instead of
             * compounding on it. */
            CHECK(close_rel(scope_probe_volts_per_div(ch, r, PROBE_10X),
                            scope_cal_volts_per_div(ch, r), 1e-6f) ||
                  (bnc <= 0.0f && scope_probe_volts_per_div(ch, r, PROBE_10X) == 0.0f),
                  "ch%u r%u: scope_probe x10 %g vs on-screen %g", ch, r,
                  (double)scope_probe_volts_per_div(ch, r, PROBE_10X),
                  (double)scope_cal_volts_per_div(ch, r));

            /* The calibration dump (`fpga scope cal`) stays at the BNC. */
            char bl[16];
            scope_cal_range_label_bnc(ch, r, bl, sizeof(bl));
            CHECK(strcmp(bl, exp_x1[ch - 1][r]) == 0,
                  "ch%u r%u: the BNC table moved with the probe: '%s'", ch, r, bl);

            /* The cursor dV the screen draws. */
            if (r >= 4u) {
                const scope_cursor_vmap_t m = vmap(ch, r);
                const scope_cursor_reading_t on  = scope_cursor_delta_v(&m, 40);
                const scope_cursor_reading_t x1  = scope_cursor_delta_v_probe(&m, PROBE_1X, 40);
                const scope_cursor_reading_t x10 = scope_cursor_delta_v_probe(&m, PROBE_10X, 40);
                CHECK(on.unit == SCOPE_CURSOR_UNIT_VOLTS &&
                      close_rel(on.value, 10.0f * x1.value, 1e-6f) &&
                      close_rel(on.value, x10.value, 1e-6f),
                      "ch%u r%u: screen cursor %g, BNC %g, explicit x10 %g", ch, r,
                      (double)on.value, (double)x1.value, (double)x10.value);
            }
        }
    }

    /* Per channel: CH2 back at x1 reads the BNC while CH1 stays x10. */
    ss->ch2.probe = PROBE_1X;
    for (uint8_t r = 0; r < SCOPE_CAL_RANGE_COUNT; r++) {
        char l2[16];
        scope_cal_range_label(2u, r, l2, sizeof(l2));
        CHECK(strcmp(l2, exp_x1[1][r]) == 0, "ch2 r%u at x1 reads '%s'", r, l2);
    }

    /* NEGATIVE CONTROL: the pre-merge helper (scope_cal_volts_per_count x
     * the factor) under the same registered source reads x100; the check
     * above must be able to tell. */
    {
        const float bnc = scope_cal_mv_per_count(1u, 6u) / 1000.0f;
        const float twice = scope_cal_volts_per_count(1u, 6u) * scope_probe_factor(PROBE_10X);
        CHECK(!close_rel(twice, 10.0f * bnc, 1e-3f),
              "negative control: double scaling (%g = x%g) passes the once check",
              (double)twice, (double)(twice / bnc));
    }

    scope_cal_set_probe_source(NULL);
    scope_state_init(ss);
}

/* ── NEGATIVE CONTROLS ─────────────────────────────────────────────────── */

/* Each wrong implementation is run through the SAME predicate the positive
 * tests above use; the control fails if the predicate would accept it. */

static int label_x10_ok(uint8_t ch, uint8_t r, const char *got)
{
    return strcmp(got, exp_x10[ch - 1][r]) == 0;
}

/* W1: the probe ignored — today's behaviour, the decorative control. */
static void wrong_label_ignores_probe(uint8_t ch, uint8_t r, char *out, uint32_t n)
{
    scope_cal_range_label(ch, r, out, n);
}

/* W2: the factor applied to the counts fallback as well. */
static void wrong_counts_scaled(uint8_t ch, uint8_t r, float counts, char *out, uint32_t n)
{
    const float k = scope_cal_volts_per_count(ch, r);
    if (k <= 0.0f) {
        snprintf(out, n, "%ucnt", (unsigned)(counts * 10.0f + 0.5f));
        return;
    }
    scope_probe_format_volts(counts * k * 10.0f, out, n);
}

/* W3: the fmt_volts() rule (scope_ui.c): round to mV, then truncate. */
static void wrong_truncating_format(float v, char *out, uint32_t n)
{
    const unsigned mv = (unsigned)(v * 1000.0f + 0.5f);
    if (mv < 1000u) snprintf(out, n, "%umV", mv);
    else            snprintf(out, n, "%u.%02uV", mv / 1000u, (mv % 1000u) / 10u);
}

static void negative_controls(void)
{
    int caught;

    /* W1 */
    caught = 0;
    for (uint8_t ch = 1; ch <= 2; ch++)
        for (uint8_t r = 0; r < SCOPE_CAL_RANGE_COUNT; r++) {
            char s[16];
            wrong_label_ignores_probe(ch, r, s, sizeof(s));
            if (!label_x10_ok(ch, r, s)) caught++;
        }
    CHECK(caught == 12, "W1 (probe ignored): caught on %d of the 12 calibrated "
          "rows, expected all 12", caught);

    /* W2 */
    {
        char s[16];
        wrong_counts_scaled(1u, 2u, 37.0f, s, sizeof(s));
        CHECK(strcmp(s, "37cnt") != 0,
              "W2 (counts x10) produced '37cnt' — the counts test cannot see it");
    }

    /* W3 */
    {
        char s[16];
        wrong_truncating_format(1.2659f, s, sizeof(s));
        CHECK(strcmp(s, "1.27V") != 0,
              "W3 (truncating format) agrees with the rounding case — the "
              "formatter test cannot see it");
    }

    /* W4: a tier that follows the probe (MEASURED demoted at x10) would put
     * '~' on r5-r7 at x10; the invariance test compares '~' at x1 vs x10. */
    {
        const char *x1 = exp_x1[0][6], *x10_demoted = "~12.64V";
        CHECK((x1[0] == '~') != (x10_demoted[0] == '~'),
              "W4 (tier moved by probe) would not be caught by the '~' check");
    }
}

int main(void)
{
    test_x1_is_identical_to_scope_cal();
    test_x10_labels();
    test_the_owner_example();
    test_counts_are_never_scaled();
    test_format_counts_calibrated();
    test_tier_is_invariant();
    test_bad_probe_refuses();
    test_formatter();
    test_buffers_are_big_enough();
    test_cursor_dv_follows_the_probe();
    test_probe_scales_once_end_to_end();
    negative_controls();

    if (failures == 0) {
        printf("test_scope_probe: PASS\n");
        return 0;
    }
    printf("test_scope_probe: %d FAILURES\n", failures);
    return 1;
}
