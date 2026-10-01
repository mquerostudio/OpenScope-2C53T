/*
 * Host tests for the crash-streak record behind safe mode
 * (src/util/safe_boot.c, docs/ux-phase-1/safe-boot.md).
 *
 * What has to hold, in the order it would hurt to get wrong:
 *   1. SRAM noise after a power-up reads as NO streak. A power cycle is the
 *      documented way out of safe mode; noise that validated could put a
 *      healthy unit into it.
 *   2. Exactly SAFE_BOOT_THRESHOLD crashing boots in a row enter safe mode —
 *      not one (a single unlucky fault is not a loop), not three.
 *   3. Entering CONSUMES the streak, so the reset at the end of fwapply/fwswap
 *      (or a pinhole reset) retries a normal boot.
 *   4. A healthy boot clears the streak only once it has been up
 *      SAFE_BOOT_HEALTHY_S seconds, and writes the record only once.
 *   5. The count saturates: a long crash loop must stay a crash loop, not
 *      wrap or fall out of the trust rule and read as zero.
 *
 * Build: make -C firmware test-safe-boot
 * Also the target of scripts/test_safe_boot.py, which deletes each guard in
 * safe_boot.c in turn and requires this suite to fail.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "safe_boot.h"

static int tests_run = 0;
static int tests_failed = 0;
static int current_failed = 0;

#define CHECK(cond, ...) do {                       \
    if (!(cond)) {                                  \
        printf("  FAIL (line %d): ", __LINE__);     \
        printf(__VA_ARGS__);                        \
        printf("\n");                               \
        current_failed++;                           \
    }                                               \
} while (0)

#define RUN(fn) do {                                \
    current_failed = 0;                             \
    printf("%s\n", #fn);                            \
    fn();                                           \
    tests_run++;                                    \
    if (current_failed) { tests_failed++; printf("  -> FAILED\n"); }   \
    else { printf("  ok\n"); }                      \
} while (0)

/* Deterministic "power-up SRAM": xorshift32, so a failure is reproducible. */
static uint32_t rng_state = 0x2C53u;
static uint32_t rng(void)
{
    uint32_t x = rng_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return rng_state = x;
}

static safe_boot_streak_t raw(uint32_t count, uint32_t check)
{
    safe_boot_streak_t s;
    s.count = count;
    s.check = check;
    return s;
}

/* What one boot does to the record, as the firmware wires it: the boot-time
 * verdict, then either a crash before the healthy window or a run past it.
 * Safe mode has no 1-second timer (drivers/safe_mode.c starts only the USB
 * shell), so a safe-mode boot never runs the healthy clear: whatever it
 * leaves is what at_boot() stored. Returns whether this boot came up in
 * safe mode. */
static bool boot(safe_boot_streak_t *rec, bool crashes)
{
    safe_boot_verdict_t v = safe_boot_at_boot(*rec);
    *rec = v.next;
    if (crashes) {
        *rec = safe_boot_after_crash(*rec);
    } else if (!v.enter) {
        for (uint32_t t = 1; t <= SAFE_BOOT_HEALTHY_S + 5u; t++) {
            if (safe_boot_should_clear(*rec, t)) {
                *rec = safe_boot_encode(0u);
            }
        }
    }
    return v.enter;
}

/* ── 1. trust rule ───────────────────────────────────────────────────── */

static void test_encoded_records_round_trip(void)
{
    for (uint32_t n = 0; n <= SAFE_BOOT_COUNT_MAX; n++) {
        safe_boot_streak_t s = safe_boot_encode(n);
        CHECK(safe_boot_valid(s), "encode(%u) does not validate", (unsigned)n);
        CHECK(safe_boot_count(s) == n, "encode(%u) reads back %u",
              (unsigned)n, (unsigned)safe_boot_count(s));
    }
}

static void test_power_up_noise_is_no_streak(void)
{
    unsigned trusted = 0, entered = 0;
    for (int i = 0; i < 200000; i++) {
        safe_boot_streak_t s = raw(rng(), rng());
        if (safe_boot_valid(s)) trusted++;
        if (safe_boot_should_enter(s)) entered++;
    }
    CHECK(trusted == 0, "%u of 200000 noise records validated", trusted);
    CHECK(entered == 0, "%u of 200000 noise records entered safe mode", entered);
}

/* Noise with a SMALL count word: only the check stands between this and a
 * trusted streak. Kills a mutant that drops the check compare. */
static void test_small_count_with_wrong_check_is_rejected(void)
{
    for (uint32_t n = 0; n <= SAFE_BOOT_COUNT_MAX; n++) {
        uint32_t good = safe_boot_check_of(n);
        for (int k = 0; k < 64; k++) {
            uint32_t bad = rng();
            if (bad == good) continue;
            safe_boot_streak_t s = raw(n, bad);
            CHECK(!safe_boot_valid(s), "count %u with check %08X validated",
                  (unsigned)n, (unsigned)bad);
            CHECK(safe_boot_count(s) == 0u, "count %u with wrong check reads %u",
                  (unsigned)n, (unsigned)safe_boot_count(s));
        }
        /* a single flipped bit in either word */
        for (int b = 0; b < 32; b++) {
            CHECK(!safe_boot_valid(raw(n, good ^ (1u << b))),
                  "count %u with check bit %d flipped validated", (unsigned)n, b);
        }
    }
}

/* Structured patterns SRAM is likely to hold. {n, ~n} kills a mutant that
 * drops the KEY (then the complement idiom of some other record, or a
 * coincidence of two inverted words, would read as a streak of n). */
static void test_structured_patterns_are_rejected(void)
{
    CHECK(!safe_boot_valid(raw(0u, 0u)), "{0,0} validated");
    CHECK(!safe_boot_valid(raw(0xFFFFFFFFu, 0xFFFFFFFFu)), "{~0,~0} validated");
    CHECK(!safe_boot_valid(raw(0xFFFFFFFFu, 0u)), "{~0,0} validated");
    for (uint32_t n = 0; n <= SAFE_BOOT_COUNT_MAX; n++) {
        CHECK(!safe_boot_valid(raw(n, ~n)), "{%u, ~%u} validated", (unsigned)n, (unsigned)n);
        CHECK(!safe_boot_valid(raw(n, n)), "{%u, %u} validated", (unsigned)n, (unsigned)n);
    }
    CHECK(!safe_boot_should_enter(raw(2u, ~2u)), "{2,~2} entered safe mode");
}

/* A check that matches but a count above the bound: only the bound rejects
 * it. Kills a mutant that drops the bound (which the saturation test then
 * also depends on). */
static void test_count_bound_is_part_of_trust(void)
{
    const uint32_t big[] = { SAFE_BOOT_COUNT_MAX + 1u, 1000u, 0x80000000u, 0xFFFFFFFEu };
    for (size_t i = 0; i < sizeof(big) / sizeof(big[0]); i++) {
        safe_boot_streak_t s = raw(big[i], safe_boot_check_of(big[i]));
        CHECK(!safe_boot_valid(s), "count %u over the bound validated", (unsigned)big[i]);
        CHECK(!safe_boot_should_enter(s), "count %u over the bound entered", (unsigned)big[i]);
    }
}

/* ── 2. threshold ────────────────────────────────────────────────────── */

static void test_threshold_is_exactly_two(void)
{
    CHECK(SAFE_BOOT_THRESHOLD == 2u, "threshold is %u, the documented value is 2",
          (unsigned)SAFE_BOOT_THRESHOLD);
    CHECK(!safe_boot_should_enter(safe_boot_encode(0u)), "0 crashes entered");
    CHECK(!safe_boot_should_enter(safe_boot_encode(1u)), "1 crash entered");
    CHECK(safe_boot_should_enter(safe_boot_encode(2u)), "2 crashes did not enter");
    CHECK(safe_boot_should_enter(safe_boot_encode(3u)), "3 crashes did not enter");
    CHECK(safe_boot_should_enter(safe_boot_encode(SAFE_BOOT_COUNT_MAX)), "max did not enter");
}

static void test_first_crash_after_power_up_counts_one(void)
{
    for (int i = 0; i < 1000; i++) {
        safe_boot_streak_t noise = raw(rng(), rng());
        safe_boot_streak_t s = safe_boot_after_crash(noise);
        CHECK(safe_boot_valid(s), "after_crash(noise) is not a valid record");
        CHECK(safe_boot_count(s) == 1u, "first crash after noise stored %u",
              (unsigned)safe_boot_count(s));
    }
    /* noise that happens to carry a big count word */
    safe_boot_streak_t s = safe_boot_after_crash(raw(7u, 0x12345678u));
    CHECK(safe_boot_count(s) == 1u, "after_crash trusted an invalid count of 7: %u",
          (unsigned)safe_boot_count(s));
}

static void test_crashes_accumulate(void)
{
    safe_boot_streak_t s = safe_boot_encode(0u);
    for (uint32_t n = 1; n <= 10u; n++) {
        s = safe_boot_after_crash(s);
        CHECK(safe_boot_count(s) == n, "after %u crashes count is %u",
              (unsigned)n, (unsigned)safe_boot_count(s));
    }
}

/* ── 5. saturation ───────────────────────────────────────────────────── */

static void test_count_saturates_and_stays_over_threshold(void)
{
    safe_boot_streak_t s = safe_boot_encode(0u);
    for (uint32_t n = 0; n < SAFE_BOOT_COUNT_MAX + 50u; n++) {
        s = safe_boot_after_crash(s);
        CHECK(safe_boot_valid(s), "record invalid after %u crashes", (unsigned)(n + 1u));
    }
    CHECK(safe_boot_count(s) == SAFE_BOOT_COUNT_MAX, "saturated at %u, expected %u",
          (unsigned)safe_boot_count(s), (unsigned)SAFE_BOOT_COUNT_MAX);
    CHECK(safe_boot_should_enter(s), "a saturated streak does not enter safe mode");
}

/* ── 3. boot verdict and consumption ─────────────────────────────────── */

static void test_boot_verdict(void)
{
    safe_boot_verdict_t v;

    v = safe_boot_at_boot(safe_boot_encode(1u));
    CHECK(!v.enter && v.streak == 1u, "count 1: enter=%d streak=%u", v.enter, (unsigned)v.streak);
    CHECK(safe_boot_count(v.next) == 1u, "not entering must leave the count (got %u)",
          (unsigned)safe_boot_count(v.next));

    v = safe_boot_at_boot(safe_boot_encode(2u));
    CHECK(v.enter && v.streak == 2u, "count 2: enter=%d streak=%u", v.enter, (unsigned)v.streak);
    CHECK(safe_boot_valid(v.next) && v.next.count == 0u,
          "entering must store a valid zero (count %u check %08X)",
          (unsigned)v.next.count, (unsigned)v.next.check);

    v = safe_boot_at_boot(raw(5u, 5u));
    CHECK(!v.enter && v.streak == 0u, "noise: enter=%d streak=%u", v.enter, (unsigned)v.streak);
}

/* The scenario safe mode exists for, end to end on the pure model. */
static void test_crash_loop_lands_in_safe_mode_and_reset_retries(void)
{
    safe_boot_streak_t rec = raw(rng(), rng());   /* cold power-up */

    CHECK(!boot(&rec, true), "boot 1 (power-up) came up in safe mode");
    CHECK(!boot(&rec, true), "boot 2 came up in safe mode after only one crash");
    CHECK(boot(&rec, false), "boot 3 did not enter safe mode after two crashing boots");
    /* the reset that ends fwapply: the new (fixed) image boots normally */
    CHECK(!boot(&rec, false), "reset out of safe mode came back into safe mode");
    CHECK(safe_boot_count(rec) == 0u, "healthy boot left a streak of %u",
          (unsigned)safe_boot_count(rec));
}

static void test_safe_mode_is_not_sticky_but_returns(void)
{
    safe_boot_streak_t rec = safe_boot_encode(0u);
    CHECK(!boot(&rec, true), "1");
    CHECK(!boot(&rec, true), "2");
    CHECK(boot(&rec, false), "3: expected safe mode");
    /* the broken image is still installed and someone resets: it crashes
     * twice more, then safe mode again */
    CHECK(!boot(&rec, true), "4: a reset out of safe mode must retry normally");
    CHECK(!boot(&rec, true), "5");
    CHECK(boot(&rec, false), "6: expected safe mode again");
}

/* ── 4. healthy clear ────────────────────────────────────────────────── */

static void test_clear_waits_for_the_healthy_window(void)
{
    safe_boot_streak_t one = safe_boot_encode(1u);
    for (uint32_t t = 0; t < SAFE_BOOT_HEALTHY_S; t++) {
        CHECK(!safe_boot_should_clear(one, t), "cleared at %u s, before the window", (unsigned)t);
    }
    CHECK(safe_boot_should_clear(one, SAFE_BOOT_HEALTHY_S), "not cleared at the window");
    CHECK(safe_boot_should_clear(one, 100000u), "not cleared long after the window");
    CHECK(safe_boot_should_clear(raw(3u, 3u), SAFE_BOOT_HEALTHY_S),
          "noise not normalised at the window");
}

static void test_clear_writes_once(void)
{
    safe_boot_streak_t zero = safe_boot_encode(0u);
    for (uint32_t t = SAFE_BOOT_HEALTHY_S; t < SAFE_BOOT_HEALTHY_S + 100u; t++) {
        CHECK(!safe_boot_should_clear(zero, t), "rewrote a valid zero at %u s", (unsigned)t);
    }
}

/* A crash after the healthy window starts a NEW streak of one — a unit that
 * faults every 30 s keeps resetting (it is reachable for 30 s at a time) but
 * never reaches safe mode. That is the documented limit, pinned here so a
 * change to it is deliberate. */
static void test_late_crash_starts_fresh(void)
{
    safe_boot_streak_t rec = safe_boot_encode(0u);
    for (int b = 0; b < 10; b++) {
        safe_boot_verdict_t v = safe_boot_at_boot(rec);
        CHECK(!v.enter, "late-crash boot %d entered safe mode", b);
        rec = v.next;
        for (uint32_t t = 1; t <= SAFE_BOOT_HEALTHY_S + 10u; t++) {
            if (safe_boot_should_clear(rec, t)) rec = safe_boot_encode(0u);
        }
        rec = safe_boot_after_crash(rec);   /* crash at ~30 s */
        CHECK(safe_boot_count(rec) == 1u, "late crash %d stored %u", b,
              (unsigned)safe_boot_count(rec));
    }
}

int main(void)
{
    RUN(test_encoded_records_round_trip);
    RUN(test_power_up_noise_is_no_streak);
    RUN(test_small_count_with_wrong_check_is_rejected);
    RUN(test_structured_patterns_are_rejected);
    RUN(test_count_bound_is_part_of_trust);
    RUN(test_threshold_is_exactly_two);
    RUN(test_first_crash_after_power_up_counts_one);
    RUN(test_crashes_accumulate);
    RUN(test_count_saturates_and_stays_over_threshold);
    RUN(test_boot_verdict);
    RUN(test_crash_loop_lands_in_safe_mode_and_reset_retries);
    RUN(test_safe_mode_is_not_sticky_but_returns);
    RUN(test_clear_waits_for_the_healthy_window);
    RUN(test_clear_writes_once);
    RUN(test_late_crash_starts_fresh);

    printf("\n%d tests, %d failed\n", tests_run, tests_failed);
    return tests_failed ? EXIT_FAILURE : EXIT_SUCCESS;
}
