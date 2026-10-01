/*
 * Host tests for the shared pool's tenants: the REAL fft.c, persistence.c and
 * shared_mem.c, plus the view rule in src/ui/scope_view_pool.h.
 * Built with AddressSanitizer (`make test-shared-pool`), so a write through a
 * NULL or stale pool pointer is a test failure, not a silent pass.
 *
 * The two crashes this pins (2026-10-02 review of ux/phase-1), each replayed
 * exactly as the reviewer reproduced it:
 *
 *   A. persist_init, persist_init, persist_deinit, persist_decay
 *      -> memset(NULL, 0, 65920). On the device: Menu > Display > Persistence
 *      On then Off while the X-Y view keeps fading its phosphor buffer.
 *   B. fft_init, fft_deinit, fft_cycle_window
 *      -> compute_window() through window_coeffs == NULL. On the device:
 *      Persistence On in a spectrum view (which ran fft_deinit), then SELECT.
 *
 * And the rule that keeps the tenants apart (scope_view_pool.h): the FFT holds
 * the pool exactly while a spectrum view is shown, and persistence is only
 * switched on in the time view.
 *
 * NEGATIVE CONTROL / MUTANT: the view rule this replaced (claim on leaving
 * TIME, release on returning to TIME) is run through the same property check
 * and must be caught: TIME -> X-Y leaves a claim in X-Y, and X-Y -> FFT keeps
 * a claim persistence has evicted, so the spectrum view has no buffer.
 */

#include "../src/dsp/fft.h"
#include "../src/dsp/shared_mem.h"
#include "../src/ui/persistence.h"
#include "../src/ui/scope_view_pool.h"

#include <stdio.h>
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

/* What ui_scope_set_view() passes to fft_init(). */
static void fft_start(void)
{
    fft_config_t c;
    memset(&c, 0, sizeof c);
    c.window         = FFT_WINDOW_HANNING;
    c.sample_rate_hz = 44100.0f;
    c.db_range       = 80.0f;
    c.peak_count     = 4;
    c.zoom_start_bin = 1;
    c.zoom_end_bin   = FFT_BINS - 1;
    fft_init(&c);
}

/* Leave every tenant and the pool as at boot. */
static void reset_all(void)
{
    fft_deinit();
    persist_deinit();
    shared_mem_release();
    persist_set_mode(PERSIST_OFF);
}

static uint16_t y_vals[PERSIST_WIDTH];
static int16_t  samples[FFT_SIZE];

/* ── A: persistence after it was switched off ─────────────────────────── */
static void test_persistence_after_deinit_is_inert(void)
{
    reset_all();
    persist_init();
    persist_init();
    persist_deinit();
    CHECK(!persist_is_initialized(), "deinit must leave no buffer");
    CHECK(persist_get_buffer() == NULL, "deinit must hand out no buffer");

    /* The exact crashing call, then every other buffer accessor. */
    persist_decay();
    persist_set_mode(PERSIST_MEDIUM);
    persist_decay();
    persist_add_trace(y_vals, 0);
    persist_add_point(10, 10);
    persist_clear();
    CHECK(persist_get_intensity(10, 10) == 0, "no buffer reads as zero intensity");
    CHECK(shared_mem_owner() == SHMEM_OWNER_NONE, "deinit must have released the pool");
}

/* ── B: the FFT after it was released ─────────────────────────────────── */
static void test_fft_after_deinit_is_inert(void)
{
    reset_all();
    fft_start();
    CHECK(fft_is_initialized() && fft_get_sample_buf() != NULL, "fft_init must claim the pool");
    fft_deinit();
    CHECK(!fft_is_initialized(), "deinit must leave the FFT unusable");
    CHECK(fft_get_sample_buf() == NULL, "deinit must hand out no sample buffer");

    /* The exact crashing call: SELECT in a spectrum view. */
    const fft_window_t before = fft_get_config()->window;
    const fft_window_t after = fft_cycle_window();
    CHECK(after != before && fft_get_config()->window == after,
          "the window choice must still be recorded for the next fft_init");
    fft_set_window(FFT_WINDOW_FLAT_TOP);
    fft_set_max_hold(true);
    fft_reset_max_hold();

    fft_result_t r;
    memset(&r, 0xA5, sizeof r);
    fft_result_t untouched;
    memcpy(&untouched, &r, sizeof r);
    fft_process(samples, FFT_SIZE, &r);
    CHECK(memcmp(&r, &untouched, sizeof r) == 0, "fft_process must not run without the pool");
}

/* ── Eviction: a claim takes the pool without telling the old tenant ───── */
static void test_eviction_both_ways(void)
{
    /* Persistence takes the pool from a running FFT. */
    reset_all();
    fft_start();
    persist_init();
    CHECK(!fft_is_initialized(), "an evicted FFT must not report itself usable");
    CHECK(fft_get_sample_buf() == NULL, "an evicted FFT must hand out no sample buffer");
    persist_add_point(5, 7);
    (void)fft_cycle_window();                        /* SELECT */
    fft_reset_max_hold();
    fft_result_t r;
    memset(&r, 0, sizeof r);
    fft_process(samples, FFT_SIZE, &r);
    CHECK(persist_get_intensity(5, 7) == 255, "the evicted FFT wrote into persistence's buffer");
    fft_deinit();
    CHECK(shared_mem_owner() == SHMEM_OWNER_PERSISTENCE,
          "an evicted FFT's deinit released the pool from under persistence");
    CHECK(persist_is_initialized(), "persistence lost its buffer to someone else's deinit");

    /* The FFT takes the pool from persistence. */
    reset_all();
    persist_init();
    persist_set_mode(PERSIST_OFF);                   /* OFF = clear all each frame */
    fft_start();
    CHECK(!persist_is_initialized() && persist_get_buffer() == NULL,
          "evicted persistence must hand out no buffer");
    uint8_t *pool = shared_mem_get(SHMEM_OWNER_FFT);
    CHECK(pool != NULL, "fft_init must own the pool");
    static uint8_t snap[PERSIST_WIDTH * PERSIST_HEIGHT];
    if (pool) memcpy(snap, pool, sizeof snap);
    persist_decay();                                 /* would memset the FFT's tables */
    persist_add_trace(y_vals, 0);
    persist_add_point(1, 1);
    persist_clear();
    CHECK(pool == NULL || memcmp(snap, pool, sizeof snap) == 0,
          "evicted persistence wrote into the FFT's pool");
    persist_deinit();
    CHECK(fft_is_initialized(), "evicted persistence's deinit released the pool from under the FFT");
}

/* ── The view rule ────────────────────────────────────────────────────── */

typedef scope_view_pool_action_t (*rule_fn)(uint8_t prev, uint8_t next);

/* The rule ui_scope_set_view() used until this fix. */
static scope_view_pool_action_t old_time_rule(uint8_t prev, uint8_t next)
{
    if (prev == SVP_VIEW_TIME && next != SVP_VIEW_TIME) return SVP_CLAIM_FFT;
    if (prev != SVP_VIEW_TIME && next == SVP_VIEW_TIME) return SVP_RELEASE_FFT;
    return SVP_KEEP;
}

/* One frame of `view`, reduced to what touches the pool: X-Y claims
 * persistence for its phosphor when it has none (draw_xy_screen, every frame)
 * and fades it. */
static void draw_frame(uint8_t view)
{
    if (view == SVP_VIEW_XY) {
        if (!persist_is_initialized()) {
            persist_init();
            persist_set_mode(PERSIST_LOW);
        }
        persist_decay();
    }
}

static int g_release_phosphor = 1;   /* 0 = the mutant that never gives X-Y's pool back */

/* The device, reduced to what touches the pool: start settled in `start`,
 * then for each view of `walk` ui_scope_set_view() under `rule` (persistence
 * off) and one frame. Checked right after each switch (before the frame can
 * paper over it): a spectrum view has a live FFT that SELECT can act on; no
 * other view holds an FFT claim; and the time view leaves the pool FREE (the
 * meter's panel only takes a free pool). Returns the number of violations. */
static int view_walk_violations(rule_fn rule, uint8_t start, const uint8_t *walk, unsigned n)
{
    int bad = 0;
    reset_all();
    if (scope_view_is_spectrum(start)) fft_start();
    uint8_t view = start;
    draw_frame(view);
    for (unsigned i = 0; i < n; i++) {
        const uint8_t next = walk[i];
        if (g_release_phosphor && scope_view_releases_phosphor(view, next, false))
            persist_deinit();
        const scope_view_pool_action_t a = rule(view, next);
        if (a == SVP_CLAIM_FFT)   fft_start();
        if (a == SVP_RELEASE_FFT) fft_deinit();
        view = next;

        if (scope_view_is_spectrum(view)) {
            if (!fft_is_initialized() || fft_get_sample_buf() == NULL) bad++;
            (void)fft_cycle_window();                /* SELECT */
        } else if (fft_is_initialized()) {
            bad++;                                   /* a claim no view uses */
        }
        if (view == SVP_VIEW_TIME && shared_mem_owner() != SHMEM_OWNER_NONE)
            bad++;                                   /* a pool nobody here uses */
        draw_frame(view);
    }
    return bad;
}

static void test_view_rule(void)
{
    /* Every pair, both directions. */
    for (uint8_t a = 0; a < SVP_VIEW_COUNT; a++)
        for (uint8_t b = 0; b < SVP_VIEW_COUNT; b++) {
            const uint8_t walk[] = { a, b, a };
            CHECK(view_walk_violations(scope_view_pool_action, SVP_VIEW_TIME, walk, 3) == 0,
                  "view walk TIME -> %u -> %u -> %u broke the pool rule", a, b, a);
        }

    /* The reviewer's route: one LEFT from Time selects X-Y, then FFT. */
    const uint8_t route[] = { SVP_VIEW_XY, SVP_VIEW_FFT, SVP_VIEW_WATERFALL, SVP_VIEW_XY,
                              SVP_VIEW_SPLIT, SVP_VIEW_TIME, SVP_VIEW_SPLIT, SVP_VIEW_FFT };
    CHECK(view_walk_violations(scope_view_pool_action, SVP_VIEW_TIME, route, sizeof route) == 0,
          "the reviewer's view route broke the pool rule");

    CHECK(scope_view_pool_action(SVP_VIEW_FFT, SVP_VIEW_SPLIT) == SVP_KEEP,
          "spectrum -> spectrum must keep the FFT (window and zoom survive)");
    CHECK(scope_view_pool_action(SVP_VIEW_TIME, SVP_VIEW_XY) == SVP_KEEP,
          "TIME -> X-Y must not claim the FFT");

    /* Persistence ON only in the time view. */
    for (uint8_t v = 0; v < SVP_VIEW_COUNT; v++)
        CHECK(scope_view_allows_persistence(v) == (v == SVP_VIEW_TIME),
              "persistence gate wrong for view %u", v);

    /* MUTANT: the old TIME-based rule must be caught by the same check. */
    const uint8_t to_xy[] = { SVP_VIEW_XY };
    CHECK(view_walk_violations(old_time_rule, SVP_VIEW_TIME, to_xy, 1) > 0,
          "negative control: the old rule's claim in X-Y (from TIME) went unnoticed");
    const uint8_t to_fft[] = { SVP_VIEW_FFT };
    CHECK(view_walk_violations(old_time_rule, SVP_VIEW_XY, to_fft, 1) > 0,
          "negative control: the old rule's missing claim in FFT (from X-Y) went unnoticed");
    CHECK(view_walk_violations(scope_view_pool_action, SVP_VIEW_XY, to_fft, 1) == 0,
          "X-Y -> FFT must claim the FFT");

    /* Leaving X-Y frees the phosphor's pool (persistence off) ... */
    const uint8_t to_time[] = { SVP_VIEW_TIME };
    CHECK(view_walk_violations(scope_view_pool_action, SVP_VIEW_XY, to_time, 1) == 0,
          "X-Y -> TIME must leave the pool free");
    CHECK(!scope_view_releases_phosphor(SVP_VIEW_XY, SVP_VIEW_TIME, true),
          "...but not while the time view's persistence overlay is on");
    /* MUTANT: never giving it back keeps persistence on the pool in TIME. */
    g_release_phosphor = 0;
    CHECK(view_walk_violations(scope_view_pool_action, SVP_VIEW_XY, to_time, 1) > 0,
          "negative control: X-Y's pool kept after leaving X-Y went unnoticed");
    g_release_phosphor = 1;
}

/* The blocker's own sequence through the menu, with and without the gate:
 * TIME -> FFT, Persistence On, SELECT. */
static int blocker_sequence(int gated)
{
    reset_all();
    uint8_t view = SVP_VIEW_TIME;
    if (scope_view_pool_action(view, SVP_VIEW_FFT) == SVP_CLAIM_FFT) fft_start();
    view = SVP_VIEW_FFT;
    if (!gated || scope_view_allows_persistence(view)) {
        /* set_persistence(true), as menu_tree.c does it */
        if (fft_is_initialized()) fft_deinit();
        persist_init();
        persist_set_mode(PERSIST_MEDIUM);
    }
    (void)fft_cycle_window();                        /* SELECT: must not fault */
    return fft_get_sample_buf() != NULL;             /* does the view still draw? */
}

static void test_blocker_sequence(void)
{
    CHECK(blocker_sequence(1) == 1, "with the gate, the FFT view must keep its buffer");
    /* Without the gate the guards still stop the fault (ASan would abort
     * here otherwise), and the view honestly has no buffer to draw. */
    CHECK(blocker_sequence(0) == 0, "negative control: ungated persistence must evict the FFT");
}

int main(void)
{
    for (unsigned i = 0; i < PERSIST_WIDTH; i++)
        y_vals[i] = (uint16_t)(i % PERSIST_HEIGHT);
    for (unsigned i = 0; i < FFT_SIZE; i++)
        samples[i] = (int16_t)((i & 16u) ? 1000 : -1000);

    test_persistence_after_deinit_is_inert();
    test_fft_after_deinit_is_inert();
    test_eviction_both_ways();
    test_view_rule();
    test_blocker_sequence();

    if (failures == 0) {
        printf("test_shared_pool: all %d checks passed\n", checks);
        return 0;
    }
    printf("test_shared_pool: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
}
