/*
 * OpenScope 2C53T - multimeter screen: API for the key and menu binding
 *
 * The drawing entry points (draw_meter_screen, meter_screen_invalidate, ...)
 * stay declared in ui.h. This header is what UX phase 1's binding work calls;
 * the intended call sites are written down in docs/ux-phase-1/meter.md.
 *
 * Thread model: these calls are made from the input task. The meter_ui_rel_*
 * calls take a critical section around the one REL instance the display task
 * reads. None of them touch the LCD, and only meter_ui_change_function()
 * blocks (it runs the meter transition, as LEFT/RIGHT do today). After a call
 * the binding sends DCMD_DRAW_METER (or DCMD_REDRAW_ALL) as it does for every
 * meter key today.
 */

#ifndef METER_UI_H
#define METER_UI_H

#include <stdbool.h>
#include <stdint.h>

#include "meter_rel.h"
#include "meter_tier.h"

/* ── REL ────────────────────────────────────────────────────────────── */

/*
 * The REL key. Clears REL when it is on; otherwise zeroes on the live reading
 * of the current function. Refuses, leaving REL off, when there is no live
 * number (METER_REL_NO_READING: "---", OL, ERR, or a frame from another
 * function while the SoC settles) or in Continuity / Diode
 * (METER_REL_NOT_HERE). Show meter_rel_result_text(result) as the popup.
 */
meter_rel_result_t meter_ui_rel_toggle(void);

/* Re-zero on the current reading without turning REL off (a long-press or a
 * menu row, if the binding wants one). Same refusals as above. */
meter_rel_result_t meter_ui_rel_rezero(void);

/* Turn REL off. REL also clears itself when the function changes. */
void meter_ui_rel_clear(void);

bool meter_ui_rel_active(void);

/* ── Per-function availability and honesty (menu, hint strip, "why?") ── */

/* Evidence tier of a function in THIS build (meter_tier.h). */
meter_tier_t meter_ui_submode_tier(uint8_t submode);

/* False only for functions this build cannot select ("NOT IN BUILD"): the
 * menu shows them grey. Every function is available when the build carries
 * FPGA_METER_SUBMODES (guest-coldtrace-crumbs, guest-coldtrace-meter) or is
 * not a warm-handoff build. */
bool meter_ui_submode_available(uint8_t submode);

/* "" | "UNVERIFIED" | "NOT DECODED" | "NOT IN BUILD" -- the tag the meter
 * screen draws; the menu can draw the same. */
const char *meter_ui_submode_tag(uint8_t submode);

/* One line (<= 40 chars) for an OK-on-the-value "why?" popup. */
const char *meter_ui_submode_why(uint8_t submode);

/* "Auto" for functions whose range the SoC chooses, "" for Continuity,
 * Diode and Temperature. For the info bar, which today prints a literal
 * "Auto Range" for every function (status_bar.c). */
const char *meter_ui_range_text(uint8_t submode);

/* Next (dir > 0) or previous (dir < 0) available function from `from`,
 * wrapping; `from` itself if none (meter_submode_step in this build). */
uint8_t meter_ui_step_submode(uint8_t from, int8_t dir);

/* ── Function change (LEFT/RIGHT) ───────────────────────────────────── */

/*
 * The function key, in place of today's
 *   meter_submode = (meter_submode + 1) % METER_SUBMODE_COUNT;
 *   meter_reset_minmaxavg(); fpga_set_meter_mode(meter_submode);
 *
 * Refuses, touching nothing, while the AUTO scan runs (AUTO_RUNNING), while
 * another task's transition runs (BUSY), for a key queued during the
 * previous change (STALE), and when no other function is available in this
 * build (NO_OTHER). Otherwise steps to the next available function, resets
 * MIN/MAX/AVG, and runs the transition: it BLOCKS the calling task for it,
 * about 1.4 s and up to about 5 s (see meter_fn_key_gate in meter_tier.h for
 * the numbers and why each refusal exists). Popup: meter_fn_key_text().
 */
meter_fn_key_t meter_ui_change_function(int8_t dir);

/*
 * Call right after any meter transition the binding runs itself (the
 * fpga_set_meter_mode() of MENU into the meter), so that keys queued while it
 * blocked are dropped as STALE too. meter_ui_change_function() calls it
 * for its own transitions.
 */
void meter_ui_transition_done(void);

/*
 * The meter's own entry transition, for MENU closing into the meter
 * (input_handler.c, after the repaint is queued) and a settings reset while
 * the meter is current (system_ctl.c). In order (docs/ux-phase-1/meter.md
 * section 4):
 *   1. wait, polling every METER_ENTRY_POLL_MS and checking in with the
 *      health monitor, until neither the AUTO scan nor another task's
 *      transition runs (meter_entry_step, meter_tier.h), bounded by
 *      METER_ENTRY_TIMEOUT_MS;
 *   2. if the meter is still the current mode and the wait did not time
 *      out, fpga_set_meter_mode(meter_submode) -- read AFTER the wait, since
 *      a scan that ran meanwhile chose the function. On a timeout nothing
 *      runs (never two transitions at once) and the scan is cancelled again;
 *   3. meter_ui_transition_done() in every case, so keys queued while this
 *      blocked are dropped as STALE instead of starting blind transitions.
 * BLOCKS the calling task: ~1.4 s for the transition, up to ~4.7 s on a wake
 * timeout, plus the wait. Returns true if the transition ran.
 */
bool meter_ui_enter_function(void);

#endif /* METER_UI_H */
