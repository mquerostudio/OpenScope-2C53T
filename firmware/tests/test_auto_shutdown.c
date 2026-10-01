/*
 * Host tests for src/util/auto_shutdown.c — the idle timer behind "Auto
 * power-off". Pure logic: time is passed in, inhibitors are a flag.
 *
 * Build (from firmware/):  make test-auto-shutdown
 * (also built, run and mutated by scripts/test_system_settings.py)
 *
 * The properties that matter on the device, each with the case that would
 * break it:
 *   - it never fires early (one millisecond before the timeout is "no");
 *   - it fires once, and a press re-arms it;
 *   - Off never fires, and an unknown stored value is Off;
 *   - an inhibitor (external power, a USB host, an install) holds it off, and the
 *     FULL timeout runs again after the inhibitor clears;
 *   - the tick counter wrapping does not stall it or fire it.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "auto_shutdown.h"

static int tests_run = 0;
static int tests_failed = 0;
static int current_failed = 0;

#define CHECK(cond, ...) do {                                   \
    if (!(cond)) {                                              \
        printf("  FAIL (line %d): ", __LINE__);                 \
        printf(__VA_ARGS__);                                    \
        printf("\n");                                           \
        current_failed++;                                       \
    }                                                           \
} while (0)

static void run(const char *name, void (*fn)(void))
{
    current_failed = 0;
    tests_run++;
    fn();
    if (current_failed) {
        tests_failed++;
        printf("FAIL  %s\n", name);
    } else {
        printf("ok    %s\n", name);
    }
}

#define MIN_MS  60000u

/* Fresh timer: `minutes`, last activity at `t0`. */
static void start(uint8_t minutes, uint32_t t0)
{
    CHECK(auto_shutdown_set_minutes(minutes), "%u should be an option", minutes);
    auto_shutdown_activity(t0);
}

/* Tick every 100 ms (the input task's cadence) from `from` to `to`
 * inclusive; return the first time it fired, or UINT32_MAX. */
static uint32_t tick_until(uint32_t from, uint32_t to, bool inhibited)
{
    for (uint32_t t = from; (uint32_t)(t - from) <= (uint32_t)(to - from); t += 100u) {
        if (auto_shutdown_tick(t, inhibited)) return t;
        if ((uint32_t)(to - t) < 100u) break;
    }
    return UINT32_MAX;
}

/* ═══════════════════════════════════════════════════════════════════ */

static void test_options_and_labels(void)
{
    const uint8_t want[] = { 0, 5, 15, 30, 60 };
    const char *labels[] = { "Off", "5 min", "15 min", "30 min", "60 min" };
    CHECK(AUTO_SHUTDOWN_OPTION_COUNT == 5, "five options expected");
    for (uint8_t i = 0; i < 5; i++) {
        CHECK(auto_shutdown_option(i) == want[i], "option %u is %u", i, auto_shutdown_option(i));
        CHECK(strcmp(auto_shutdown_label(want[i]), labels[i]) == 0,
              "label of %u is \"%s\"", want[i], auto_shutdown_label(want[i]));
    }
    CHECK(auto_shutdown_option(5) == 0, "out-of-range option index must read Off");
    CHECK(strcmp(auto_shutdown_label(7), "Off") == 0, "a non-option labels as Off");
    CHECK(auto_shutdown_set_minutes(AUTO_SHUTDOWN_DEFAULT_MINUTES), "the default is not an option");
}

static void test_unknown_value_is_off(void)
{
    /* 10 was listed in an old config.h comment and never offered; 80 and 255
     * are what a damaged record could hold. None may arm the timer. */
    const uint8_t bad[] = { 1, 10, 31, 80, 255 };
    for (size_t k = 0; k < sizeof bad; k++) {
        CHECK(auto_shutdown_set_minutes(30), "30 refused");
        CHECK(!auto_shutdown_set_minutes(bad[k]), "%u accepted", bad[k]);
        CHECK(auto_shutdown_get_minutes() == 0, "%u did not read as Off", bad[k]);
        auto_shutdown_activity(0);
        CHECK(tick_until(0, 300u * MIN_MS, false) == UINT32_MAX, "%u fired", bad[k]);
    }
}

static void test_the_shell_argument(void)
{
    static const struct { const char *s; bool ok; uint8_t m; } cases[] = {
        { "off", true, 0 }, { "0", true, 0 }, { "5", true, 5 }, { "15", true, 15 },
        { "30", true, 30 }, { "60", true, 60 }, { "30 ", true, 30 }, { "off ", true, 0 },
        { "10", false, 0 }, { "1", false, 0 }, { "45", false, 0 }, { "300", false, 0 },
        { "286", false, 0 },  /* 286 & 0xFF = 30: must not wrap into an option */
        { "5x", false, 0 }, { "offx", false, 0 }, { "of", false, 0 }, { "", false, 0 },
        { "-5", false, 0 }, { "5000", false, 0 },
    };
    for (size_t k = 0; k < sizeof cases / sizeof cases[0]; k++) {
        uint8_t m = 123;
        bool ok = auto_shutdown_parse(cases[k].s, &m);
        CHECK(ok == cases[k].ok, "\"%s\": %s, expected %s", cases[k].s, ok ? "accepted" : "refused",
              cases[k].ok ? "accepted" : "refused");
        if (cases[k].ok) {
            CHECK(m == cases[k].m, "\"%s\" parsed as %u", cases[k].s, m);
        } else {
            CHECK(m == 123, "\"%s\" was refused but wrote %u", cases[k].s, m);
        }
    }
    CHECK(!auto_shutdown_parse(NULL, NULL), "NULL accepted");
}

static void test_step_wraps_through_the_options(void)
{
    CHECK(auto_shutdown_set_minutes(0), "Off refused");
    const uint8_t up[] = { 5, 15, 30, 60, 0, 5 };
    for (size_t k = 0; k < sizeof up; k++) {
        CHECK(auto_shutdown_step(+1) == up[k], "step up %zu gave %u", k, auto_shutdown_get_minutes());
    }
    const uint8_t down[] = { 0, 60, 30, 15, 5, 0 };
    for (size_t k = 0; k < sizeof down; k++) {
        CHECK(auto_shutdown_step(-1) == down[k], "step down %zu gave %u", k,
              auto_shutdown_get_minutes());
    }
    CHECK(auto_shutdown_step(0) == 0, "step 0 must not move");
    (void)auto_shutdown_set_minutes(77);              /* -> Off */
    CHECK(auto_shutdown_step(+1) == 5, "stepping from an unknown value starts at Off");
}

static void test_fires_at_the_timeout_and_not_before(void)
{
    const uint8_t opts[] = { 5, 15, 30, 60 };
    for (size_t k = 0; k < sizeof opts; k++) {
        const uint32_t t0 = 12345u;
        const uint32_t to = (uint32_t)opts[k] * MIN_MS;
        start(opts[k], t0);
        CHECK(!auto_shutdown_tick(t0 + to - 1u, false), "%u min fired 1 ms early", opts[k]);
        CHECK(auto_shutdown_remaining_ms(t0 + to - 1u) == 1u, "%u min: remaining should be 1 ms",
              opts[k]);
        CHECK(auto_shutdown_tick(t0 + to, false), "%u min did not fire on time", opts[k]);
        CHECK(auto_shutdown_remaining_ms(t0 + to) == 0u, "remaining after firing must be 0");
    }
}

static void test_fires_once_and_a_press_rearms_it(void)
{
    start(5, 0);
    CHECK(tick_until(0, 5u * MIN_MS, false) == 5u * MIN_MS, "did not fire at 5 min");
    CHECK(tick_until(5u * MIN_MS + 100u, 30u * MIN_MS, false) == UINT32_MAX,
          "fired a second time without a press");
    auto_shutdown_activity(30u * MIN_MS);
    CHECK(tick_until(30u * MIN_MS, 40u * MIN_MS, false) == 35u * MIN_MS,
          "a press did not re-arm the full 5 minutes");
}

static void test_activity_restarts_the_window(void)
{
    start(15, 0);
    for (uint32_t m = 1; m <= 120; m++) {                /* a press every 14 minutes */
        if (m % 14u == 0u) auto_shutdown_activity(m * MIN_MS);
        CHECK(!auto_shutdown_tick(m * MIN_MS, false), "fired at %u min despite presses", m);
    }
    CHECK(tick_until(120u * MIN_MS, 200u * MIN_MS, false) == (112u + 15u) * MIN_MS,
          "did not fire 15 min after the last press (at 112 min)");
}

static void test_off_never_fires(void)
{
    CHECK(auto_shutdown_set_minutes(0), "Off refused");
    auto_shutdown_activity(0);
    CHECK(tick_until(0, 600u * MIN_MS, false) == UINT32_MAX, "Off fired");
    CHECK(auto_shutdown_remaining_ms(600u * MIN_MS) == UINT32_MAX, "Off must report no deadline");
}

static void test_switching_on_after_a_long_idle_gives_the_full_timeout(void)
{
    /* Off for ten hours with ticks running, then 5 min chosen: the timer must
     * count from now, not from the last press ten hours ago. */
    CHECK(auto_shutdown_set_minutes(0), "Off refused");
    auto_shutdown_activity(0);
    CHECK(tick_until(0, 600u * MIN_MS, false) == UINT32_MAX, "Off fired");
    CHECK(auto_shutdown_set_minutes(5), "5 refused");
    CHECK(tick_until(600u * MIN_MS + 100u, 700u * MIN_MS, false) == 605u * MIN_MS,
          "enabling after a long Off did not give the full 5 minutes");
}

static void test_an_inhibitor_holds_it_off_and_the_window_restarts_after(void)
{
    /* Host opens the port at 1 min and holds it for two hours. */
    start(5, 0);
    CHECK(tick_until(0, 1u * MIN_MS, false) == UINT32_MAX, "fired before the host came");
    CHECK(tick_until(1u * MIN_MS, 121u * MIN_MS, true) == UINT32_MAX,
          "fired while inhibited (a USB host attached)");
    /* Released at 121 min: the full 5 minutes run from there. */
    uint32_t fired = tick_until(121u * MIN_MS + 100u, 200u * MIN_MS, false);
    CHECK(fired >= 126u * MIN_MS && fired <= 126u * MIN_MS + 100u,
          "after the host left it fired at %u ms, expected 5 min after release", fired);
}

static void test_an_inhibitor_at_the_deadline_wins(void)
{
    start(5, 0);
    CHECK(!auto_shutdown_tick(5u * MIN_MS, true), "fired while inhibited at the deadline");
    CHECK(!auto_shutdown_tick(5u * MIN_MS + 100u, false), "fired right after the inhibitor cleared");
}

static void test_tick_counter_wrap(void)
{
    /* Last press 1 minute before the 32-bit millisecond counter wraps. */
    const uint32_t t0 = UINT32_MAX - MIN_MS + 1u;
    start(5, t0);
    /* The deadline has wrapped, the counter has not yet: a naive
     * `now >= last + timeout` fires right here. */
    CHECK(!auto_shutdown_tick(t0 + 30000u, false), "fired 30 s in, before the counter wrapped");
    CHECK(!auto_shutdown_tick(t0 + 2u * MIN_MS, false), "fired 2 min in, across the wrap");
    CHECK(auto_shutdown_remaining_ms(t0 + 2u * MIN_MS) == 3u * MIN_MS,
          "remaining across the wrap is %u", auto_shutdown_remaining_ms(t0 + 2u * MIN_MS));
    CHECK(auto_shutdown_tick(t0 + 5u * MIN_MS, false), "did not fire 5 min in, across the wrap");
}

int main(void)
{
    printf("=== auto power-off timer ===\n");
    run("options and labels", test_options_and_labels);
    run("an unknown value is Off", test_unknown_value_is_off);
    run("the shell argument", test_the_shell_argument);
    run("step wraps through the options", test_step_wraps_through_the_options);
    run("fires at the timeout and not before", test_fires_at_the_timeout_and_not_before);
    run("fires once, and a press re-arms it", test_fires_once_and_a_press_rearms_it);
    run("activity restarts the window", test_activity_restarts_the_window);
    run("Off never fires", test_off_never_fires);
    run("switching on after a long idle gives the full timeout",
        test_switching_on_after_a_long_idle_gives_the_full_timeout);
    run("an inhibitor holds it off and the window restarts after",
        test_an_inhibitor_holds_it_off_and_the_window_restarts_after);
    run("an inhibitor at the deadline wins", test_an_inhibitor_at_the_deadline_wins);
    run("the tick counter wrapping", test_tick_counter_wrap);

    printf("\n%d tests, %d failed\n", tests_run, tests_failed);
    if (tests_failed == 0) {
        printf("%d tests OK\n", tests_run);
    }
    return tests_failed == 0 ? 0 : 1;
}
