/*
 * Host tests for src/util/sound_light.c — "Sound and light", the settings
 * half (the PB8 driver is drivers/backlight.c, device only).
 *
 * Build (from firmware/):  make test-sound-light
 * (also built, run and mutated by scripts/test_system_settings.py)
 *
 * What must hold on the device:
 *   - before any saved settings are applied the buzzer is on and the panel at
 *     full brightness (today's behaviour);
 *   - only the four levels exist, and anything else — including the 80 every
 *     old record holds — reads as full, never dimmer;
 *   - LEFT/RIGHT stop at the ends (no jump from brightest to dimmest);
 *   - the PWM compare value: 0 % is dark, 100 % is the whole period (always
 *     on), the levels in between are the proportional count.
 */

#include <stdio.h>
#include <stdint.h>
#include <stdbool.h>
#include <string.h>

#include "sound_light.h"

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

/* Runs first, before anything sets the state: the power-on values. */
static void test_power_on_state_is_todays_behaviour(void)
{
    CHECK(sound_light_buzzer_enabled(), "the buzzer starts off");
    CHECK(sound_light_get_brightness() == 100, "brightness starts at %u, expected 100",
          sound_light_get_brightness());
}

static void test_buzzer_set_and_toggle(void)
{
    sound_light_set_buzzer(false);
    CHECK(!sound_light_buzzer_enabled(), "set off did not stick");
    CHECK(sound_light_toggle_buzzer() == true && sound_light_buzzer_enabled(), "toggle to on");
    CHECK(sound_light_toggle_buzzer() == false && !sound_light_buzzer_enabled(), "toggle to off");
    sound_light_set_buzzer(true);
    CHECK(sound_light_buzzer_enabled(), "set on did not stick");
}

static void test_levels_and_labels(void)
{
    const uint8_t want[] = { 25, 50, 75, 100 };
    const char *labels[] = { "25%", "50%", "75%", "100%" };
    CHECK(SOUND_LIGHT_BRIGHTNESS_LEVELS == 4, "four levels expected");
    for (uint8_t i = 0; i < 4; i++) {
        CHECK(sound_light_brightness_level(i) == want[i], "level %u is %u", i,
              sound_light_brightness_level(i));
        CHECK(sound_light_set_brightness(want[i]), "%u refused", want[i]);
        CHECK(sound_light_get_brightness() == want[i], "%u did not stick", want[i]);
        CHECK(strcmp(sound_light_brightness_label(want[i]), labels[i]) == 0,
              "label of %u is \"%s\"", want[i], sound_light_brightness_label(want[i]));
    }
    CHECK(sound_light_brightness_level(4) == 100, "out-of-range level must read full");
    CHECK(strcmp(sound_light_brightness_label(80), "100%") == 0, "a non-level labels as 100%%");
}

static void test_a_non_level_is_full_never_dimmer(void)
{
    const uint8_t bad[] = { 0, 1, 24, 26, 80, 99, 101, 255 };
    for (size_t k = 0; k < sizeof bad; k++) {
        CHECK(sound_light_set_brightness(25), "25 refused");
        CHECK(!sound_light_set_brightness(bad[k]), "%u accepted", bad[k]);
        CHECK(sound_light_get_brightness() == 100, "%u read as %u, expected 100", bad[k],
              sound_light_get_brightness());
    }
}

static void test_step_stops_at_the_ends(void)
{
    CHECK(sound_light_set_brightness(25), "25 refused");
    CHECK(sound_light_step_brightness(-1) == 25, "dimmer than the dimmest moved");
    const uint8_t up[] = { 50, 75, 100, 100, 100 };
    for (size_t k = 0; k < sizeof up; k++) {
        CHECK(sound_light_step_brightness(+1) == up[k], "step up %zu gave %u", k,
              sound_light_get_brightness());
    }
    const uint8_t down[] = { 75, 50, 25, 25 };
    for (size_t k = 0; k < sizeof down; k++) {
        CHECK(sound_light_step_brightness(-1) == down[k], "step down %zu gave %u", k,
              sound_light_get_brightness());
    }
    CHECK(sound_light_step_brightness(0) == 25, "step 0 moved");
}

static void test_duty_counts(void)
{
    CHECK(sound_light_duty_counts(0, 1000) == 0, "0 %% must be dark");
    CHECK(sound_light_duty_counts(100, 1000) == 1000, "100 %% must be the whole period");
    CHECK(sound_light_duty_counts(150, 1000) == 1000, "over 100 %% must clamp to always on");
    CHECK(sound_light_duty_counts(25, 1000) == 250, "25 %% of 1000 is %u",
          sound_light_duty_counts(25, 1000));
    CHECK(sound_light_duty_counts(50, 1000) == 500, "50 %%");
    CHECK(sound_light_duty_counts(75, 1000) == 750, "75 %%");
    CHECK(sound_light_duty_counts(1, 1000) == 10, "1 %%");
    CHECK(sound_light_duty_counts(33, 100) == 33, "33 %% of 100");
    CHECK(sound_light_duty_counts(50, 3) == 2, "rounding: 50 %% of 3 counts is 1.5 -> 2");
    CHECK(sound_light_duty_counts(99, 65535) == 64880, "99 %% of a full 16-bit period is %u",
          sound_light_duty_counts(99, 65535));
    /* Every level is strictly brighter than the one below it. */
    uint16_t prev = 0;
    for (uint8_t i = 0; i < SOUND_LIGHT_BRIGHTNESS_LEVELS; i++) {
        uint16_t d = sound_light_duty_counts(sound_light_brightness_level(i), 1000);
        CHECK(d > prev, "level %u (%u counts) is not brighter than the one below", i, d);
        prev = d;
    }
}

int main(void)
{
    printf("=== sound and light ===\n");
    run("power-on state is today's behaviour", test_power_on_state_is_todays_behaviour);
    run("buzzer set and toggle", test_buzzer_set_and_toggle);
    run("levels and labels", test_levels_and_labels);
    run("a non-level is full, never dimmer", test_a_non_level_is_full_never_dimmer);
    run("step stops at the ends", test_step_stops_at_the_ends);
    run("PWM duty counts", test_duty_counts);

    printf("\n%d tests, %d failed\n", tests_run, tests_failed);
    if (tests_failed == 0) {
        printf("%d tests OK\n", tests_run);
    }
    return tests_failed == 0 ? 0 : 1;
}
