/*
 * Host tests for STOP's zoom/pan of the frozen record (src/ui/scope_stopview.c,
 * UX phase 1 piece 6).
 *
 *   1. ENTRY. STOP enters at x1 on the live window's own start, which is the
 *      identity view: one sample per column, exactly what the live path drew.
 *   2. LADDER. UP x1 -> x2 -> x4 then refuses; DOWN x1 -> /2 -> All then
 *      refuses; "All" is the whole valid body [128, 1024); zoom keeps the
 *      centre where the bounds allow.
 *   3. COVERAGE (every view any key sequence reaches, random walks): the 320
 *      columns cover [start, start + width) exactly, in order, without a gap
 *      or a sample past the record; the window never leaves the record and is
 *      never pushed further into the invalid head than it started.
 *   4. INVERSE. ssv_sample_to_col() names the first column whose range holds
 *      the sample, for every sample of every reached view; -1 outside.
 *   5. CURSOR dt. A dx of N columns is N * width / 320 samples (rounded,
 *      symmetric), so zoomed cursor times stay exact.
 *   6. LABEL. scope_timebase_label_zoomed() at 320 equals the live label on
 *      every code, and halves / doubles the time per division where a rate
 *      exists; "--" stays "--".
 *
 * NEGATIVE CONTROLS: a column mapper that rounds the window short (drops
 * its last sample), a clamp that lets a pan reach the invalid head, and a dx
 * that ignores the zoom must each be caught by the same checkers.
 */

#include "scope_stopview.h"
#include "scope_timebase.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;
static int checks = 0;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        checks++;                                                             \
        if (!(cond)) {                                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                       \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
            failures++;                                                       \
        }                                                                     \
    } while (0)

typedef void (*col_fn)(const scope_stopview_t *, uint16_t, uint16_t *, uint16_t *);

/* Mutant: the window's columns computed with a truncated width, so the last
 * sample(s) of a zoomed-out window are never drawn. */
static void col_range_short(const scope_stopview_t *v, uint16_t x, uint16_t *lo, uint16_t *hi)
{
    const uint32_t w = ssv_width(v) - 2u;
    const uint32_t s = v->start;
    uint32_t a = s + ((uint32_t)x * w) / SSV_COLS;
    uint32_t b = s + ((uint32_t)(x + 1u) * w) / SSV_COLS;
    if (b <= a) b = a + 1u;
    *lo = (uint16_t)a;
    *hi = (uint16_t)b;
}

/* Returns the number of defects in the columns of view v. */
static int coverage_defects(const scope_stopview_t *v, col_fn fn)
{
    int bad = 0;
    const uint32_t w = ssv_width(v);
    uint16_t lo, hi, prev_lo = 0, prev_hi = 0;
    for (uint16_t x = 0; x < SSV_COLS; x++) {
        fn(v, x, &lo, &hi);
        if (hi <= lo) bad++;
        if (hi > SSV_RECORD_N) bad++;
        if (x == 0 && lo != v->start) bad++;
        if (x > 0) {
            if (lo < prev_lo) bad++;                 /* in order            */
            if (lo > prev_hi) bad++;                 /* no gap              */
            if (w >= SSV_COLS && lo != prev_hi) bad++; /* zoomed out: no overlap */
        }
        prev_lo = lo;
        prev_hi = hi;
    }
    if (prev_hi != v->start + w) bad++;              /* ends where it should */
    return bad;
}

static int bounds_defects(const scope_stopview_t *v, uint16_t entry_start)
{
    int bad = 0;
    const uint16_t floor_ = (entry_start < SSV_HEAD) ? entry_start : (uint16_t)SSV_HEAD;
    if ((uint32_t)v->start + ssv_width(v) > SSV_RECORD_N) bad++;
    if (!ssv_is_identity(v) && v->start < floor_) bad++;
    if (v->zoom == SSV_ZOOM_ALL && v->start != SSV_HEAD) bad++;
    return bad;
}

/* Mutant clamp for the negative control: a pan that ignores the head. */
static void pan_into_head(scope_stopview_t *v)
{
    if (v->start >= 40u) v->start = (uint16_t)(v->start - 40u);
}

static void check_entry(void)
{
    printf("1. entry is the identity view\n");
    scope_stopview_t v;
    ssv_clear(&v);
    CHECK(ssv_is_identity(&v) && ssv_width(&v) == 320u, "cleared view is the live geometry");
    ssv_reset(&v, 300u, 7u);
    CHECK(v.active && v.zoom == SSV_ZOOM_X1 && v.start == 300u && ssv_is_identity(&v),
          "STOP enters at x1 on the live start");
    for (uint16_t x = 0; x < SSV_COLS; x++) {
        uint16_t lo, hi;
        ssv_col_range(&v, x, &lo, &hi);
        if (lo != 300u + x || hi != 301u + x) {
            CHECK(0, "x1 column %u is [%u,%u), not one sample", x, lo, hi);
            break;
        }
    }
    ssv_reset(&v, 1000u, 7u);
    CHECK(v.start == SSV_RECORD_N - SSV_COLS, "a live start past the end is clamped (%u)", v.start);
    CHECK(strcmp(ssv_zoom_label(SSV_ZOOM_X1), "x1") == 0 && strcmp(ssv_zoom_label(SSV_ZOOM_ALL), "All") == 0,
          "labels");
}

static void check_ladder(void)
{
    printf("2. zoom ladder\n");
    scope_stopview_t v;
    ssv_reset(&v, 300u, 1u);                       /* centre 460 */
    CHECK(ssv_zoom(&v, +1) && ssv_width(&v) == 160u && v.start == 380u,
          "x2 keeps the centre (start %u)", v.start);
    CHECK(!ssv_is_identity(&v), "x2 is not the identity");
    CHECK(ssv_zoom(&v, +1) && ssv_width(&v) == 80u && v.start == 420u, "x4 (start %u)", v.start);
    CHECK(!ssv_zoom(&v, +1) && ssv_width(&v) == 80u, "x4 is the end of the ladder");
    CHECK(ssv_zoom(&v, -1) && ssv_zoom(&v, -1) && ssv_width(&v) == 320u, "back to x1");
    CHECK(v.start == 300u && ssv_is_identity(&v), "and to the identity (start %u)", v.start);
    CHECK(ssv_zoom(&v, -1) && ssv_width(&v) == 640u && v.start == 140u, "/2 (start %u)", v.start);
    CHECK(ssv_zoom(&v, -1) && ssv_width(&v) == 896u && v.start == SSV_HEAD, "All = valid body");
    CHECK(!ssv_zoom(&v, -1), "All is the end of the ladder");

    /* Pan: an eighth of the window per tap, times the hold multiplier. */
    ssv_reset(&v, 300u, 1u);
    ssv_zoom(&v, +1); ssv_zoom(&v, +1);            /* x4, start 420 */
    CHECK(ssv_pan(&v, +1, 1) && v.start == 430u, "x4 tap pans 10 (start %u)", v.start);
    CHECK(ssv_pan(&v, -1, 5) && v.start == 380u, "held x5 pans 50 (start %u)", v.start);
    CHECK(!ssv_zoom(&(scope_stopview_t){0}, +1) && !ssv_pan(&(scope_stopview_t){0}, 1, 1),
          "an inactive view refuses keys");
    for (int i = 0; i < 200; i++) ssv_pan(&v, +1, 10);
    CHECK(v.start + ssv_width(&v) == SSV_RECORD_N && !ssv_pan(&v, +1, 1), "stops at the record end");
    for (int i = 0; i < 200; i++) ssv_pan(&v, -1, 10);
    CHECK(v.start == SSV_HEAD && !ssv_pan(&v, -1, 1), "stops at the valid body's start");
}

static void check_walks(void)
{
    printf("3/4. random walks: coverage, bounds, inverse\n");
    srand(12345);
    int cov = 0, bnd = 0, inv = 0, views = 0;
    int mut_cov = 0, mut_bnd = 0;
    const uint16_t entries[] = { 0u, 64u, 128u, 300u, 512u, 704u };
    for (unsigned e = 0; e < sizeof entries / sizeof entries[0]; e++) {
        for (int walk = 0; walk < 60; walk++) {
            scope_stopview_t v;
            ssv_reset(&v, entries[e], 1u);
            for (int step = 0; step < 40; step++) {
                const int r = rand() % 4;
                if (r == 0) ssv_zoom(&v, +1);
                else if (r == 1) ssv_zoom(&v, -1);
                else ssv_pan(&v, (r == 2) ? -1 : +1, (uint8_t)(1 + rand() % 10));
                views++;
                cov += coverage_defects(&v, ssv_col_range);
                bnd += bounds_defects(&v, entries[e]);
                mut_cov += coverage_defects(&v, col_range_short) > 0 ? 1 : 0;
                scope_stopview_t m = v;
                if (!ssv_is_identity(&m)) { pan_into_head(&m); m.start = (uint16_t)(m.start % 100u); }
                mut_bnd += bounds_defects(&m, entries[e]) > 0 ? 1 : 0;
                /* inverse, on a sparse set of samples */
                const int w = (int)ssv_width(&v);
                for (int idx = (int)v.start - 3; idx < (int)v.start + w + 3; idx += 7) {
                    const int col = ssv_sample_to_col(&v, idx);
                    if (idx < (int)v.start || idx >= (int)v.start + w) {
                        if (col != -1) inv++;
                        continue;
                    }
                    uint16_t lo, hi;
                    if (col < 0) { inv++; continue; }
                    ssv_col_range(&v, (uint16_t)col, &lo, &hi);
                    if (!((int)lo <= idx && idx < (int)hi)) inv++;
                    if (col > 0) {
                        ssv_col_range(&v, (uint16_t)(col - 1), &lo, &hi);
                        if ((int)lo <= idx && idx < (int)hi) inv++;   /* not the first */
                    }
                }
            }
        }
    }
    printf("   %d views checked\n", views);
    CHECK(cov == 0, "%d coverage defects", cov);
    CHECK(bnd == 0, "%d bounds defects", bnd);
    CHECK(inv == 0, "%d inverse defects", inv);
    CHECK(mut_cov > 0, "negative control: a window rounded short must be caught (%d)", mut_cov);
    CHECK(mut_bnd > 0, "negative control: a pan into the head must be caught (%d)", mut_bnd);
    printf("   negative controls caught: short window %d, head %d\n", mut_cov, mut_bnd);
}

static int32_t dx_ignoring_zoom(const scope_stopview_t *v, int32_t dx)
{
    (void)v;
    return dx;
}

static int dx_defects(int32_t (*fn)(const scope_stopview_t *, int32_t))
{
    int bad = 0;
    scope_stopview_t v;
    ssv_reset(&v, 300u, 1u);
    for (int z = 0; z < SSV_ZOOM_COUNT; z++) {
        v.zoom = (uint8_t)z;
        if (z == SSV_ZOOM_ALL) v.start = SSV_HEAD;
        const int32_t w = (int32_t)ssv_zoom_width((uint8_t)z);
        for (int32_t dx = -319; dx <= 319; dx += 11) {
            const int32_t got = fn(&v, dx);
            /* the exact value is dx*w/320; allow half a sample of rounding */
            const int32_t twice = 2 * got * 320 - 2 * dx * w;
            if (twice > 320 || twice < -320) bad++;
            if (fn(&v, -dx) != -got) bad++;
        }
    }
    return bad;
}

static void check_dx(void)
{
    printf("5. cursor dt in samples\n");
    scope_stopview_t v;
    ssv_clear(&v);
    CHECK(ssv_dx_samples(&v, 123) == 123, "no view: columns are samples");
    CHECK(dx_defects(ssv_dx_samples) == 0, "%d dx defects", dx_defects(ssv_dx_samples));
    ssv_reset(&v, 300u, 1u);
    ssv_zoom(&v, +1);
    CHECK(ssv_dx_samples(&v, 100) == 50, "x2: 100 columns are 50 samples");
    ssv_zoom(&v, -1); ssv_zoom(&v, -1); ssv_zoom(&v, -1);
    CHECK(ssv_dx_samples(&v, 100) == 280, "All: 100 columns are 280 samples (%d)",
          (int)ssv_dx_samples(&v, 100));
    CHECK(dx_defects(dx_ignoring_zoom) > 0,
          "negative control: a dx ignoring the zoom must be caught");
}

static void check_label(void)
{
    printf("6. zoomed time/div label\n");
    char a[16], b[16];
    int same = 0;
    for (uint8_t c = 0; c < SCOPE_TIMEBASE_CODE_COUNT; c++) {
        scope_timebase_label(c, a, sizeof a);
        scope_timebase_label_zoomed(c, 320u, b, sizeof b);
        same += (strcmp(a, b) == 0);
        if (scope_timebase_sample_rate(c) <= 0.0f) {
            scope_timebase_label_zoomed(c, 160u, b, sizeof b);
            CHECK(strcmp(b, "--") == 0, "code %u: no rate stays \"--\" zoomed (\"%s\")", c, b);
        }
    }
    CHECK(same == (int)SCOPE_TIMEBASE_CODE_COUNT, "x1 label equals the live label on every code");
    scope_timebase_label(0x10, a, sizeof a);
    scope_timebase_label_zoomed(0x10, 160u, b, sizeof b);
    printf("   0x10: x1 %s, x2 %s\n", a, b);
    CHECK(strcmp(a, "2.56ms") == 0 && strcmp(b, "1.28ms") == 0, "0x10 x2 halves: %s -> %s", a, b);
    scope_timebase_label_zoomed(0x10, 640u, b, sizeof b);
    CHECK(strcmp(b, "5.12ms") == 0, "0x10 /2 doubles: %s", b);
}

static void check_position_bar(void)
{
    printf("7. position bar\n");
    scope_stopview_t v;
    int bad = 0;
    for (uint16_t s0 = 0; s0 <= SSV_RECORD_N - SSV_COLS; s0 += 13) {
        ssv_reset(&v, s0, 1u);
        for (int z = 0; z < 3; z++) {
            uint16_t x0, x1;
            ssv_position_bar(&v, &x0, &x1);
            if (!(x0 < x1 && x1 <= SSV_COLS)) bad++;
            /* it covers the window's share of the record, rounded outward */
            if ((uint32_t)x0 * SSV_RECORD_N > (uint32_t)v.start * SSV_COLS) bad++;
            if ((uint32_t)x1 * SSV_RECORD_N < ((uint32_t)v.start + ssv_width(&v)) * SSV_COLS) bad++;
            ssv_zoom(&v, -1);
        }
    }
    CHECK(bad == 0, "%d position-bar defects", bad);
}

int main(void)
{
    printf("test_scope_stopview: STOP zoom/pan (UX piece 6)\n");
    check_entry();
    check_ladder();
    check_walks();
    check_dx();
    check_label();
    check_position_bar();
    if (failures) {
        printf("test_scope_stopview: %d of %d checks FAILED\n", failures, checks);
        return 1;
    }
    printf("test_scope_stopview: all %d checks passed\n", checks);
    return 0;
}
