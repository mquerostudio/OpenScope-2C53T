/*
 * Host tests for the roll-mode policy (src/ui/scope_roll.h, UX phase 1
 * piece 20), against the real measured timebase table (scope_timebase.c).
 *
 *   1. THRESHOLD. Roll is wanted exactly on the MEASURED codes whose record
 *      takes >= 0.5 s to fill: 0x13 and 0x14 today. A code with no measured
 *      rate never qualifies (a scroll speed is a rate).
 *   2. REFUSAL. This image has no contiguous-sample feed, so the Display >
 *      Roll row is greyed with a reason, and the reason fits the menu footer
 *      (font_small, x = 16 .. 316).
 *
 * NEGATIVE CONTROLS: a policy that treats an unknown rate as "slow" (it would
 * roll 0x00-0x05, whose rates nobody measured) and one with the comparison
 * reversed must each disagree with the expected set.
 */

#include "scope_roll.h"
#include "scope_timebase.h"
#include "font_px.h"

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

typedef bool (*policy_fn)(float rate, bool measured);

static bool unknown_is_slow(float rate, bool measured)
{
    (void)measured;
    return rate <= 0.0f || (SCOPE_ROLL_RECORD_N / rate) >= SCOPE_ROLL_MIN_RECORD_S;
}

static bool reversed(float rate, bool measured)
{
    return measured && rate > 0.0f && (SCOPE_ROLL_RECORD_N / rate) < SCOPE_ROLL_MIN_RECORD_S;
}

/* Bitmask of the codes the policy rolls. */
static uint32_t rolled(policy_fn fn)
{
    uint32_t m = 0;
    for (uint8_t c = 0; c < SCOPE_TIMEBASE_CODE_COUNT; c++)
        if (fn(scope_timebase_sample_rate(c), scope_timebase_get_tier(c) == SCOPE_TB_MEASURED))
            m |= 1u << c;
    return m;
}

/* Body of the test, run once per font family (main below). */
static int test_body(void)
{
    printf("test_scope_roll: roll threshold and refusal (UX piece 20)\n");
    const uint32_t want = (1u << 0x13) | (1u << 0x14);
    const uint32_t got = rolled(scope_roll_wanted);
    CHECK(got == want, "roll codes 0x%05x, want 0x%05x (0x13, 0x14)", (unsigned)got, (unsigned)want);
    for (uint8_t c = 0; c < SCOPE_TIMEBASE_CODE_COUNT; c++)
        if (got & (1u << c)) {
            char lb[16];
            scope_timebase_label(c, lb, sizeof lb);
            printf("   0x%02X  %.1f S/s  record %.2f s  H=%s\n", c,
                   (double)scope_timebase_sample_rate(c),
                   (double)(1024.0f / scope_timebase_sample_rate(c)), lb);
        }
    CHECK(!scope_roll_wanted(0.0f, true) && !scope_roll_wanted(100.0f, false),
          "no rate, or a provisional one, never rolls");

    CHECK(rolled(unknown_is_slow) != want,
          "negative control: an unknown rate treated as slow must be caught");
    CHECK(rolled(reversed) != want, "negative control: a reversed threshold must be caught");

#if !SCOPE_ROLL_FEED
    const char *why = scope_roll_refusal();
    CHECK(why != NULL && why[0] != '\0', "this image greys the row with a reason");
    if (why) {
        const unsigned w = font_px(why, &font_small);
        printf("   reason \"%s\" %u px\n", why, w);
        CHECK(16u + w <= 316u, "reason fits the menu footer (%u px)", w);
    }
#endif
    if (failures) {
        printf("test_scope_roll: %d of %d checks FAILED\n", failures, checks);
        return 1;
    }
    printf("test_scope_roll: all %d checks passed\n", checks);
    return 0;
}

int main(void)
{
    return font_test_each_family(test_body);
}
