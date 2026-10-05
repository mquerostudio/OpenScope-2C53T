/*
 * OpenScope 2C53T - The values and texts behind the menu rows that the UX
 * binding (binder A, 2026-10-05) made live: Menu > System (Sound, Brightness,
 * Auto power-off, Reset settings, Battery) and Menu > Tools > Mask.
 *
 * PURE C: no HAL, no RTOS, no LCD. menu_tree.c (firmware only) is the glue
 * that calls the device; everything here that DECIDES something -- which
 * option index a stored value is, what the battery row may claim, what the
 * footer says after a reset or a mask request -- is a function of its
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
 *   - A mask row shows what the mask ACKNOWLEDGED (scope_mask_summary), never
 *     the value asked for; a request with no ack says "NOT SET".
 */

#ifndef MENU_VALUES_H
#define MENU_VALUES_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "menu.h"                 /* MENU_F_CLAMP                       */
#include "settings_store.h"       /* settings_reset_result_t            */
#include "mask_pf.h"              /* mask_pf_state_t, MASK_PF_HMAX      */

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

/* ── Tools > Mask ────────────────────────────────────────────────────── */

/* Vertical tolerance: 0..64 counts in steps of 2 (the MOVE Mask stage's
 * step, 1/16 division), 33 rungs. Horizontal: 0..MASK_PF_HMAX samples, 17
 * rungs. Both rows clamp. An acknowledged tol_v that is not a rung (an odd
 * value set from the shell) indexes as the rung below it; the row's label
 * prints the acknowledged number itself, never the rung. */
#define MENU_MASK_TOL_V_STEP    2u
#define MENU_MASK_TOL_V_MAX     64u
#define MENU_MASK_TOL_V_VALUES  (MENU_MASK_TOL_V_MAX / MENU_MASK_TOL_V_STEP + 1u)
#define MENU_MASK_TOL_H_VALUES  (MASK_PF_HMAX + 1u)

uint8_t menu_mask_tol_v_index(uint8_t tol_v);
uint8_t menu_mask_tol_v_counts(uint8_t index);
uint8_t menu_mask_tol_h_index(uint8_t tol_h);

/* Tolerance value texts: "8 cnt", "2 smp". Write buf (>= 8 B). */
const char *menu_mask_tol_v_label(uint8_t tol_v, char *buf, size_t n);
const char *menu_mask_tol_h_label(uint8_t tol_h, char *buf, size_t n);

/* Status row value: "none", "teach 3/8", "ready  0 fail", "HELD  3 fail".
 * Writes buf (>= 20 B). */
const char *menu_mask_status_value(mask_pf_state_t st, uint16_t got, uint16_t target,
                                   bool hold, uint32_t failed, char *buf, size_t n);

/* Footer after "Teach from trace": `acked` false -> NOT SET; a refusal from
 * scope_mask_teach_refusal() -> what to do about it; else "Teaching: close
 * the menu to watch it". A literal, never NULL. */
const char *menu_mask_teach_footer(bool acked, const char *refusal);
/* Why "Teach from trace" is greyed, or NULL (the build-level "needs live
 * capture" reason is decided before this, in menu_tree.c). `return_mode` is
 * the mode the menu closes into (ui.h device_mode_t, 0 = scope): a teach
 * learns from the scope's capture and is watched on the scope screen, so
 * from anywhere else it is refused with "Teach from the scope". That reason
 * comes first: it is what to do, and a teach running in the background ends
 * where it started. Then a teach already running: "Teaching now: Clear
 * cancels it". Then STOP (`stopped`): the acquisition loop holds in STOP
 * (UX piece 6), so no record would ever be committed to teach from. */
const char *menu_mask_teach_disabled(uint8_t return_mode, mask_pf_state_t st,
                                     bool stopped);
/* Footer after "Clear": NOT SET, "Teach cancelled" or "Mask cleared". */
const char *menu_mask_clear_footer(bool acked, mask_pf_state_t was);
/* Footer after a tolerance / stop-on-fail row: NULL on an ack (the row shows
 * the acknowledged value), else "Mask tolerance NOT SET" / "Stop on fail NOT
 * SET". */
const char *menu_mask_set_footer(bool acked, bool tolerance);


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
    MENU_NOTE_MASK_STATUS,   /* Mask > Status                              */
    MENU_NOTE_MASK_TEACH,    /* Mask > Teach from trace                    */
    MENU_NOTE_MASK_CLEAR,    /* Mask > Clear                               */
    MENU_NOTE_MASK_TOL,      /* Mask > Tol V / Tol H                       */
    MENU_NOTE_MASK_STOP,     /* Mask > Stop on fail                        */
    MENU_NOTE_MASK_NO_ACQ,   /* greyed: no acquisition loop in this build  */
    MENU_NOTE_MASK_EMPTY,    /* Clear greyed: no mask                      */
    MENU_NOTE_MASK_TEACHING, /* Teach greyed: a teach is running           */
    MENU_NOTE_MASK_NOT_SCOPE,/* Teach greyed: the menu returns elsewhere   */
    MENU_NOTE_COUNT
} menu_note_t;

const char *menu_note(menu_note_t which);   /* never NULL */

/* Every literal this module can return, for the width test. */
unsigned menu_values_all_texts(const char *const **out);

#endif /* MENU_VALUES_H */
