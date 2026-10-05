/*
 * OpenScope 2C53T - The device menu: its tree, its values, what each row does.
 *
 * menu.c is the navigator (pure, host-tested); this file is the firmware side:
 * the concrete pages, the getters/setters behind every row, and the screens
 * the menu can show (the row list, About, and the three tools).
 *
 * THE MENU IS MODE_SETTINGS. Opening it from any mode remembers that mode and
 * sets current_mode = MODE_SETTINGS; closing it (MENU at the top) returns to
 * the remembered mode — or to the one picked on the Mode row. Keeping the
 * overlay as a mode rather than a flag is the least invasive choice: every
 * renderer and every `current_mode` test in fpga.c / usb_debug.c already knows
 * what MODE_SETTINGS means, and the remote STATUS byte keeps reporting 3
 * ("settings") while the menu is up; GET_FOCUS reports the selected row and its
 * MENU_F_DANGER mark, which the host-side MCP filter (tools/openscope_host
 * mcp_server.py) refuses OK (and a dangerous value change) on.
 * While the menu covers the screen the scope is not DRAWN and its display-
 * task heartbeat stops (main.c), and the meter is not polled (fpga.c polls
 * only in MODE_MULTIMETER). Acquisition itself is NOT stopped in warm-handoff
 * builds (guest-coldtrace*): fpga_warmtest_acq_task never checks current_mode
 * and keeps polling SPI3 under the menu, as it did under the old Settings
 * screen. Menu > Trigger > Level still writes reg 0x08 through
 * fpga_acq_pause(), which waits at most 1 s.
 */

#ifndef MENU_TREE_H
#define MENU_TREE_H

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>

#include "ui.h"
#include "menu.h"

/* What the menu is showing. The numbers are the old settings_depth values for
 * the same screens, so `ui dump` keeps reading the same way. */
typedef enum {
    UI_MENU_SCREEN_LIST      = 0,
    UI_MENU_SCREEN_ABOUT     = 2,
    UI_MENU_SCREEN_COMPONENT = 4,
    UI_MENU_SCREEN_RESISTOR  = 5,
    UI_MENU_SCREEN_BODE      = 6,
} ui_menu_screen_t;

/* Where a menu opens: the top, or straight into a submenu (key shortcuts). */
typedef enum {
    UI_MENU_AT_TOP = 0,
    UI_MENU_AT_CH1,
    UI_MENU_AT_CH2,
    UI_MENU_AT_TRIGGER,
    UI_MENU_AT_MEASURE,
    UI_MENU_AT_DISPLAY,
} ui_menu_entry_t;

/* Returned by ui_menu_handle_key() for a key that changed nothing on screen. */
#define UI_MENU_NO_REDRAW  0xFFu

/* Open the menu over the current mode. No-op if it is already open. */
void ui_menu_open(ui_menu_entry_t where);

/* One key while current_mode == MODE_SETTINGS (POWER excluded: it keeps its
 * global meaning). Returns the display command to send, or UI_MENU_NO_REDRAW. */
uint8_t ui_menu_handle_key(button_id_t b);

/* True once after a key closed the menu into the meter: the caller (the
 * input task, after queueing the repaint ui_menu_handle_key() returned) owes
 * the meter its entry transition, meter_ui_enter_function(). Clears itself. */
bool ui_menu_take_meter_entry(void);

/* The mode the menu will return to (Mode row / where it was opened from). */
device_mode_t ui_menu_return_mode(void);

/* For a path that sets current_mode itself while the menu may be open (the
 * shell's `mode scope` / `mode meter` / `meter autoscan`): forget the menu's
 * navigation state so it is not left "open" under another mode. Nothing else
 * — no mode hooks (the caller runs its own) and no settings flush (only the
 * input task flushes; its settle timer still commits a pending change). */
void ui_menu_force_close(void);

/* ── Read side, for settings_ui.c and the hint strip ───────────────── */
uint8_t           ui_menu_screen(void);            /* ui_menu_screen_t */
const menu_nav_t *ui_menu_nav(void);
const char       *ui_menu_row_disabled(const menu_row_t *r);
/* Right-hand value text of a row, or NULL for none. May use `buf`. */
const char       *ui_menu_row_value(const menu_row_t *r, char *buf, size_t n);
/* A one-line note shown under the list while the row is selected (what the
 * row really does, when that is less than its label suggests). */
const char       *ui_menu_row_note(const menu_row_t *r);
/* The consequence line of a CONFIRM row (what the second OK does). */
const char       *ui_menu_row_consequence(const menu_row_t *r);
/* Why the last key was refused (a disabled row, or an unavailable value of
 * an ENUM row), or NULL. Cleared by the next key and when the menu opens. */
const char       *ui_menu_refusal(void);

#ifdef FEATURE_FFT
/* Switch the scope view, claiming/releasing the shared FFT pool as needed.
 * The one place a view changes (Menu > Display > View; PRM until piece 3). */
void ui_scope_set_view(uint8_t view);
#endif

#endif /* MENU_TREE_H */
