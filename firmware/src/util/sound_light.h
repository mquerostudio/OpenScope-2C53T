/*
 * sound_light.h — "Sound and light" (System menu): buzzer on/off and backlight
 * brightness. The settings, not the hardware.
 *
 * Pure: no GPIO, no timer, no RTOS. The hardware follows on its own:
 *   - the continuity buzzer task reads sound_light_buzzer_enabled() before it
 *     beeps (drivers/continuity_buzzer.c); any future key click must too;
 *   - the input task's idle pass (tasks/system_ctl.c) pushes
 *     sound_light_get_brightness() to drivers/backlight.c whenever it differs
 *     from what the panel has, so a menu change shows within the same pass and
 *     the value restored at boot is applied on the input task's first pass.
 *
 * PERSISTED through settings_store capture/apply in the v3 fields that already
 * existed and were never applied: device_config_t.sound_enabled (0 = off,
 * anything else = on) and device_config_t.display_brightness (percent). No
 * layout change.
 *
 * BRIGHTNESS is one of SOUND_LIGHT_BRIGHTNESS_LEVELS percent levels, 25 to 100.
 * 100 is the panel exactly as it has always been: PB8 driven HIGH, no timer.
 * Below 100 the backlight is PWM-dimmed (PB8 = TMR10_CH1). A stored value that
 * is not a level reads as 100 — an unknown number must never dim the screen.
 * That includes the 80 every record written before 2026-10-02 carries: it was
 * config_init_defaults()'s value for a field nothing applied, so those panels
 * stay at the full brightness they always had. (Their first saved change
 * rewrites the record with 100.)
 */
#ifndef SOUND_LIGHT_H
#define SOUND_LIGHT_H

#include <stdint.h>
#include <stdbool.h>

#define SOUND_LIGHT_BRIGHTNESS_LEVELS  4u     /* 25, 50, 75, 100 % */
#define SOUND_LIGHT_BRIGHTNESS_FULL    100u   /* default; PB8 solid HIGH */

/* ── Buzzer ──────────────────────────────────────────────────────── */

/* On by default (and before the saved settings are applied): the continuity
 * beep is what the device has always done. */
bool sound_light_buzzer_enabled(void);
void sound_light_set_buzzer(bool on);
bool sound_light_toggle_buzzer(void);     /* menu OK / LEFT / RIGHT; returns new state */

/* ── Backlight ───────────────────────────────────────────────────── */

/* Current level in percent: 25, 50, 75 or 100. */
uint8_t sound_light_get_brightness(void);

/* Returns false — and sets 100 — when `percent` is not a level. */
bool sound_light_set_brightness(uint8_t percent);

/* Menu LEFT (dir < 0, dimmer) / RIGHT (dir > 0, brighter). Stops at the ends
 * rather than wrapping: one press too many on "brighter" must not jump to the
 * dimmest level. Returns the new level. */
uint8_t sound_light_step_brightness(int dir);

/* Level i (0..SOUND_LIGHT_BRIGHTNESS_LEVELS-1) in percent, dimmest first;
 * 100 out of range. */
uint8_t sound_light_brightness_level(uint8_t i);

/* "25%", "50%", "75%", "100%" ("100%" for a non-level). Static strings. */
const char *sound_light_brightness_label(uint8_t percent);

/* PWM compare value for `percent` on a timer whose period is `period_counts`
 * counts (compare = period means always on): 0 -> 0, >= 100 -> period,
 * otherwise rounded to nearest. For drivers/backlight.c; pure so it is tested. */
uint16_t sound_light_duty_counts(uint8_t percent, uint16_t period_counts);

#endif /* SOUND_LIGHT_H */
