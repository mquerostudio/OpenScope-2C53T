/*
 * OpenScope 2C53T - The values, texts and apply rules behind the menu rows
 * that reach hardware (UX phase 1 binding, 2026-10-02).
 *
 * PURE C: no HAL, no RTOS, no LCD. menu_tree.c (firmware only) is the glue
 * that calls the device; everything here that DECIDES something — which
 * option index a stored value is, what a coupling row may claim, when the
 * request may be stored, what the footer says after a reset — is a function
 * of its arguments, so tests/test_menu.c checks the code the device runs.
 * Every string here is a literal (flash): the binding adds no RAM for text.
 *
 * THE RULES THESE ENCODE
 *   - System rows (Sound, Brightness, Auto power-off) are ENUM rows over the
 *     leaves' own option tables (sound_light.h, auto_shutdown.h). A stored
 *     value that is not an option reads as the leaf reads it: Off for the
 *     auto power-off, 100 % for the backlight — never as a different option.
 *   - A coupling row SHOWS WHAT IS IN FORCE, never the request
 *     (docs/ux-phase-1/frontend.md item 0, scope_frontend_map.h). The request
 *     is stored only after fpga_apply_coupling() succeeded; a refusal leaves
 *     the state alone and says "NOT SET".
 *   - The 20 MHz limit has NO known hardware path (tier NONE, frontend.md
 *     "Conservative choices": the computed task said PROVISIONAL, the leaf's
 *     evidence demoted it). "On" therefore reads "On no hw", and the row's
 *     note says it is unverified.
 */

#ifndef MENU_VALUES_H
#define MENU_VALUES_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "menu.h"                 /* MENU_F_CLAMP                       */
#include "scope_state.h"          /* coupling_t, channel_state_t        */
#include "scope_frontend_map.h"   /* scope_fe_coupling_view()           */
#include "settings_store.h"       /* settings_reset_result_t            */

/* ── System rows ─────────────────────────────────────────────────────── */

/* Row flags of the System rows, used by menu_tree.c's tree AND by the test
 * that drives them through the navigator: Brightness clamps at its ends
 * (sound_light_step_brightness), Auto power-off wraps (auto_shutdown_step). */
#define MENU_SYS_BRIGHT_FLAGS   MENU_F_CLAMP
#define MENU_SYS_AUTOOFF_FLAGS  0u

/* Footer: font_small from x = 16 (settings_ui.c MENU_LEFT) to the scroll bar
 * at x = 315, less a margin. */
#define MENU_FOOTER_MAX_PX      296u

/* Index of `value` in a leaf's option table (option(0..count-1)), or
 * `fallback` when it is not one of them. */
uint8_t menu_option_index(uint8_t value, uint8_t (*option)(uint8_t), uint8_t count,
                          uint8_t fallback);

/* Auto power-off row: index <-> minutes over auto_shutdown_option(). A
 * stored value that is no option reads as index 0 = "Off" (auto_shutdown.h:
 * an unknown number must never make the device switch itself off). */
uint8_t     menu_autooff_index(uint8_t minutes);
uint8_t     menu_autooff_minutes(uint8_t index);
const char *menu_autooff_label(uint8_t index);

/* Brightness row: index <-> percent over sound_light_brightness_level(),
 * dimmest first. A non-level reads as the last index (100 %). The row is
 * MENU_F_CLAMP: one press too many on "brighter" must not jump to 25 %. */
uint8_t     menu_bright_index(uint8_t percent);
uint8_t     menu_bright_percent(uint8_t index);
const char *menu_bright_label(uint8_t index);

/* Footer line after "Reset settings" ran: OK, or which error. Never NULL. */
const char *menu_reset_footer(settings_reset_result_t r);

/* ── Mode row ────────────────────────────────────────────────────────── */

/* Why Mode value `mode` (0 scope, 1 meter, 2 signal gen; ui.h device_mode_t)
 * cannot be picked, or NULL. Every mode is offered in every build since the
 * generator drives DAC2 (siggen.md); only an out-of-range value is refused. */
#define MENU_MODE_COUNT  3u
const char *menu_mode_option_refusal(uint8_t mode);

/* ── Channel rows ────────────────────────────────────────────────────── */

/* Value text of a coupling row (ch 1-based) under the label rule:
 *   the in-force coupling ("DC", "AC", "GND sw"), "~" before it while its
 *   evidence tier is PROVISIONAL (CH2 DC/AC), "?no hw" when nothing is known
 *   to be in force, and "!" after it whenever the request is not what is in
 *   force. Examples: "DC", "~AC", "GND sw", "DC!", "?no hw!".
 * Writes into buf (>= 12 bytes) and returns it. */
const char *menu_coupling_value(uint8_t ch, coupling_t requested, coupling_t in_force,
                                char *buf, size_t n);

/* The footer note for a coupling row: what the value above does NOT say
 * (soft GND, unverified CH2 relay, unknown state, a request not in force). */
const char *menu_coupling_note(uint8_t ch, coupling_t requested, coupling_t in_force);

/* LEFT/RIGHT/OK on a coupling row: drive the relay through `apply` (the
 * firmware passes fpga_apply_coupling) and store the request ONLY if that
 * succeeded — the split fpga_apply_vdiv / ss->vdiv_idx always had. Returns
 * NULL on success, otherwise the refusal text for the footer (state
 * unchanged). */
const char *menu_coupling_apply(channel_state_t *cs, uint8_t ch, coupling_t v,
                                bool (*apply)(uint8_t ch, coupling_t c));

/* 20 MHz limit: value "Off" / "On no hw" (tier tag of scope_fe_bw_limit_tier),
 * and the note. */
const char *menu_bw_value(bool on);
const char *menu_bw_note(void);

/* LEFT/RIGHT/OK on a 20M row: `apply` (fpga_apply_bw_limit) records the
 * request and may queue the legacy word; only a refusal (bad channel,
 * `refused` true) leaves the state alone. Returns NULL or the refusal text. */
const char *menu_bw_apply(channel_state_t *cs, uint8_t ch, bool on,
                          bool (*apply)(uint8_t ch, bool on));

/* ── Fixed row notes / reasons the binding added ────────────────────── */
typedef enum {
    MENU_NOTE_SOUND = 0,     /* Sound row                                  */
    MENU_NOTE_BRIGHT,        /* Brightness row                             */
    MENU_NOTE_AUTOOFF,       /* Auto power-off row                         */
    MENU_NOTE_PROBE,         /* Probe row                                  */
    MENU_NOTE_MODE,          /* Mode row                                   */
    MENU_NOTE_COUP_NO_PIN,   /* coupling greyed: relay pins not ours here  */
    MENU_NOTE_COUNT
} menu_note_t;

const char *menu_note(menu_note_t which);   /* never NULL */

/* Every literal this module can return, for the footer-width test. */
unsigned menu_values_all_texts(const char *const **out);

#endif /* MENU_VALUES_H */
