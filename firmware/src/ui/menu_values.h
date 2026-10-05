/*
 * OpenScope 2C53T - The values and texts behind the menu rows that the UX
 * binding (binder A, 2026-10-05) made live: Menu > System (Sound, Brightness,
 * Auto power-off, Reset settings, Battery).
 *
 * PURE C: no HAL, no RTOS, no LCD. menu_tree.c (firmware only) is the glue
 * that calls the device; everything here that DECIDES something -- which
 * option index a stored value is, what the battery row may claim, what the
 * footer says after a reset -- is a function of its
 * arguments, so tests/test_menu.c checks the code the device runs. Every
 * string returned is a literal (flash) or the caller's buffer: no RAM.
 *
 * RULES THESE ENCODE
 *   - System rows are ENUM rows over the leaves' own option tables
 *     (sound_light.h, auto_shutdown.h). A stored value that is not an option
 *     reads as the leaf reads it: Off for the auto power-off, 100 % for the
 *     backlight -- never as a different option.
 *   - The battery row never prints a cell voltage it did not measure. On USB
 *     the ADC sees the charger rail (battery.c: "charging" means > 4.3 V), so
 *     the row says "on USB: not measured" and the note says how to read it.
 */

#ifndef MENU_VALUES_H
#define MENU_VALUES_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "menu.h"                 /* MENU_F_CLAMP                       */
#include "settings_store.h"       /* settings_reset_result_t            */

/* ── System rows ─────────────────────────────────────────────────────── */

/* Row flags, used by menu_tree.c's tree AND by the test that drives the rows
 * through the navigator: Brightness clamps at its ends
 * (sound_light_step_brightness), Auto power-off wraps (auto_shutdown_step). */
#define MENU_SYS_BRIGHT_FLAGS   MENU_F_CLAMP
#define MENU_SYS_AUTOOFF_FLAGS  0u

/* Footer: font_small from x = 16 (settings_ui.c MENU_LEFT) to the scroll bar
 * at x = 315, less a margin. */
#define MENU_FOOTER_MAX_PX      296u
/* Row: label at x = 32, value right-aligned at x = 296, both font_medium,
 * "< value >" while selected. Label + selected value + 8 px gap must fit. */
#define MENU_ROW_TEXT_MAX_PX    264u

/* Index of `value` in a leaf's option table (option(0..count-1)), or
 * `fallback` when it is not one of them. */
uint8_t menu_option_index(uint8_t value, uint8_t (*option)(uint8_t), uint8_t count,
                          uint8_t fallback);

/* Auto power-off: index <-> minutes over auto_shutdown_option(). A stored
 * value that is no option reads as index 0 = "Off" (auto_shutdown.h). */
uint8_t     menu_autooff_index(uint8_t minutes);
uint8_t     menu_autooff_minutes(uint8_t index);
const char *menu_autooff_label(uint8_t index);

/* Brightness: index <-> percent over sound_light_brightness_level(), dimmest
 * first. A non-level reads as the last index (100 %). */
uint8_t     menu_bright_index(uint8_t percent);
uint8_t     menu_bright_percent(uint8_t index);
const char *menu_bright_label(uint8_t index);

/* Footer line after "Reset settings" ran: OK, or which error. Never NULL. */
const char *menu_reset_footer(settings_reset_result_t r);

/* Battery row value. `mv` is battery_read_mv() (0 = no reading yet),
 * `on_usb` battery_is_charging() (the ADC reads > 4.3 V: the charger rail,
 * not the cell), `percent` battery_percent(). Writes into buf (>= 16 B):
 *   "no reading yet" | "on USB: not measured" | "87%  3.95V".
 * The volts are printed with two decimals, truncated, as before. */
const char *menu_battery_value(uint16_t mv, bool on_usb, uint8_t percent,
                               char *buf, size_t n);
/* Battery row note: "Unplug USB to read the cell" on USB, else NULL. */
const char *menu_battery_note(bool on_usb);

/* ── Mode row ────────────────────────────────────────────────────────── */

/* Why Mode value `mode` (0 scope, 1 meter, 2 signal gen; ui.h device_mode_t)
 * cannot be picked, or NULL. Every mode is offered in every build since the
 * generator drives DAC2/PA5, not DAC1 (docs/ux-phase-1/siggen.md); only an
 * out-of-range value is refused. */
#define MENU_MODE_COUNT  3u
const char *menu_mode_option_refusal(uint8_t mode);

/* ── Fixed row notes / reasons ───────────────────────────────────────── */
typedef enum {
    MENU_NOTE_SOUND = 0,     /* Sound row                                  */
    MENU_NOTE_BRIGHT,        /* Brightness row                             */
    MENU_NOTE_AUTOOFF,       /* Auto power-off row                         */
    MENU_NOTE_RESET,         /* Reset settings row                         */
    MENU_NOTE_MODE,          /* Mode row                                   */
    MENU_NOTE_COUNT
} menu_note_t;

const char *menu_note(menu_note_t which);   /* never NULL */

/* Every literal this module can return, for the width test. */
unsigned menu_values_all_texts(const char *const **out);

#endif /* MENU_VALUES_H */
