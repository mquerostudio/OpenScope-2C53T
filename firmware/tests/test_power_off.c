/*
 * Host tests for src/util/power_off.c — what holds auto power-off off, and the
 * tail of every orderly power-off once PC9 is LOW.
 *
 * Build (from firmware/):  make test-power-off
 * (also built, run and mutated by scripts/test_system_settings.py)
 *
 * The properties that matter on the device, each with the case that breaks it:
 *   - external power (charging, or an enumerated USB host) holds auto power-off
 *     off: otherwise a unit on USB says "Goodbye!" and cannot go off;
 *   - after a POWER hold the tail never resets while the key is still down
 *     (on battery the key holds the rail; a reset would boot the unit back on
 *     under the finger), but it does end — in a reset — after the release
 *     plus the rail grace, and after the stuck-key limit;
 *   - after auto power-off the tail resumes instead of resetting;
 *   - nothing is decided before the rail grace has run.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>

#include "power_off.h"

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

#define POLL_MS 50u   /* system_ctl.c polls the tail every 50 ms */

/* Run the tail from `t0`, POWER down until `release_at` (absolute ms; pass
 * UINT32_MAX for "never released"), polling every 50 ms up to `limit` ms
 * after t0. Returns the first non-WAIT action and its time in *at. */
static power_off_action_t run_tail(power_off_cause_t cause, uint32_t t0, uint32_t release_at,
                                   uint32_t limit, uint32_t *at)
{
    power_off_tail_t tail;
    power_off_tail_begin(&tail, cause, t0);
    for (uint32_t dt = POLL_MS; dt <= limit; dt += POLL_MS) {
        uint32_t now = t0 + dt;
        bool down = (release_at == UINT32_MAX) || ((uint32_t)(now - t0) < (uint32_t)(release_at - t0));
        power_off_action_t a = power_off_tail_step(&tail, now, down);
        if (a != POWER_OFF_WAIT) {
            *at = dt;
            return a;
        }
    }
    *at = UINT32_MAX;
    return POWER_OFF_WAIT;
}

/* ═══════════════════════════════════════════════════════════════════
 * 1. Holds
 * ═══════════════════════════════════════════════════════════════════ */

static void test_nothing_set_does_not_hold(void)
{
    const power_off_holds_t none = { 0 };
    CHECK(!power_off_auto_held(&none), "no hold set, yet auto power-off is held");
}

static void test_each_hold_alone_holds(void)
{
    power_off_holds_t h;

    h = (power_off_holds_t){ .external_power = true };
    CHECK(power_off_auto_held(&h), "charging (external power) does not hold auto power-off");
    h = (power_off_holds_t){ .usb_host = true };
    CHECK(power_off_auto_held(&h), "an enumerated USB host does not hold auto power-off");
    h = (power_off_holds_t){ .fw_install = true };
    CHECK(power_off_auto_held(&h), "a firmware install does not hold auto power-off");
    h = (power_off_holds_t){ .debugger = true };
    CHECK(power_off_auto_held(&h), "an attached debugger does not hold auto power-off");
    h = (power_off_holds_t){ .modal = true };
    CHECK(power_off_auto_held(&h), "a modal overlay does not hold auto power-off");
}

/* ═══════════════════════════════════════════════════════════════════
 * 2. The tail after a POWER hold
 * ═══════════════════════════════════════════════════════════════════ */

static void test_key_hold_never_resets_while_the_key_is_down(void)
{
    /* Held 6 s past "Goodbye!", well past the rail grace: on battery the rail
     * is still up only because of the key; a reset here reboots the unit. */
    uint32_t at;
    power_off_action_t a = run_tail(POWER_OFF_BY_KEY, 1000u, 1000u + 6000u, 30000u, &at);
    CHECK(a == POWER_OFF_RESET, "a POWER hold on external power did not end in a reset (%d)", a);
    CHECK(at >= 6000u + POWER_OFF_RAIL_GRACE_MS,
          "reset %u ms after PC9 LOW, while POWER was down until 6000 ms (+%u ms grace)",
          at, POWER_OFF_RAIL_GRACE_MS);
    CHECK(at <= 6000u + POWER_OFF_RAIL_GRACE_MS + POLL_MS,
          "reset late: %u ms (released at 6000, grace %u)", at, POWER_OFF_RAIL_GRACE_MS);
}

static void test_key_released_at_once_resets_after_the_grace(void)
{
    uint32_t at;
    power_off_action_t a = run_tail(POWER_OFF_BY_KEY, 5000u, 5000u, 30000u, &at);
    CHECK(a == POWER_OFF_RESET, "released POWER on external power: no reset (%d)", a);
    CHECK(at >= POWER_OFF_RAIL_GRACE_MS, "reset after %u ms, before the %u ms rail grace",
          at, POWER_OFF_RAIL_GRACE_MS);
    CHECK(at <= POWER_OFF_RAIL_GRACE_MS + POLL_MS, "reset late: %u ms", at);
}

static void test_a_stuck_key_still_ends(void)
{
    /* The reviewed failure: an endless spin on "Goodbye!" with USB dead. */
    uint32_t at;
    power_off_action_t a = run_tail(POWER_OFF_BY_KEY, 0u, UINT32_MAX, 60000u, &at);
    CHECK(a == POWER_OFF_RESET, "a never-released POWER key never ended the tail (%d)", a);
    CHECK(at >= POWER_OFF_KEY_WAIT_MAX_MS + POWER_OFF_RAIL_GRACE_MS,
          "stuck key: reset at %u ms, before the key limit + grace", at);
    CHECK(at <= POWER_OFF_KEY_WAIT_MAX_MS + POWER_OFF_RAIL_GRACE_MS + 2u * POLL_MS,
          "stuck key: reset late, %u ms", at);
}

/* ═══════════════════════════════════════════════════════════════════
 * 3. The tail after auto power-off
 * ═══════════════════════════════════════════════════════════════════ */

static void test_idle_power_off_resumes_instead_of_resetting(void)
{
    uint32_t at;
    power_off_action_t a = run_tail(POWER_OFF_BY_IDLE, 777u, 777u, 30000u, &at);
    CHECK(a == POWER_OFF_RESUME,
          "auto power-off on external power did not resume (%d): a reset loses the session "
          "and repeats every timeout", a);
    CHECK(at >= POWER_OFF_RAIL_GRACE_MS && at <= POWER_OFF_RAIL_GRACE_MS + POLL_MS,
          "resumed at %u ms, expected right after the %u ms grace", at, POWER_OFF_RAIL_GRACE_MS);
}

static void test_idle_power_off_with_the_key_down_waits_for_the_release(void)
{
    uint32_t at;
    power_off_action_t a = run_tail(POWER_OFF_BY_IDLE, 0u, 4000u, 30000u, &at);
    CHECK(a == POWER_OFF_RESUME, "expected a resume (%d)", a);
    CHECK(at >= 4000u + POWER_OFF_RAIL_GRACE_MS, "resumed at %u ms with POWER down until 4000", at);
}

static void test_the_tail_survives_the_tick_counter_wrapping(void)
{
    uint32_t at;
    power_off_action_t a = run_tail(POWER_OFF_BY_KEY, UINT32_MAX - 300u, UINT32_MAX - 300u,
                                    30000u, &at);
    CHECK(a == POWER_OFF_RESET, "wrap: no reset (%d)", a);
    CHECK(at >= POWER_OFF_RAIL_GRACE_MS && at <= POWER_OFF_RAIL_GRACE_MS + POLL_MS,
          "wrap: reset at %u ms", at);
}

int main(void)
{
    printf("=== orderly power-off: holds and tail ===\n");
    run("nothing set does not hold", test_nothing_set_does_not_hold);
    run("each hold alone holds", test_each_hold_alone_holds);
    run("a POWER hold never resets while the key is down",
        test_key_hold_never_resets_while_the_key_is_down);
    run("POWER released at once resets after the grace",
        test_key_released_at_once_resets_after_the_grace);
    run("a stuck key still ends", test_a_stuck_key_still_ends);
    run("auto power-off resumes instead of resetting",
        test_idle_power_off_resumes_instead_of_resetting);
    run("auto power-off with POWER down waits for the release",
        test_idle_power_off_with_the_key_down_waits_for_the_release);
    run("the tail survives the tick counter wrapping",
        test_the_tail_survives_the_tick_counter_wrapping);

    printf("\n%d tests, %d failed\n", tests_run, tests_failed);
    if (tests_failed == 0) {
        printf("%d tests OK\n", tests_run);
    }
    return tests_failed == 0 ? 0 : 1;
}
