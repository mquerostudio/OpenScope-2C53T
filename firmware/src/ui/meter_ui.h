/*
 * OpenScope 2C53T - multimeter screen: API for the key and menu binding
 *
 * The drawing entry points (draw_meter_screen, meter_screen_invalidate, ...)
 * stay declared in ui.h. This header is what UX phase 1's binding work calls;
 * the intended call sites are written down in docs/ux-phase-1/meter.md.
 *
 * Thread model: the meter_ui_rel_* calls are made from the input task and
 * take a critical section around the one REL instance the display task
 * reads. None of them block or touch the LCD; after a call the binding sends
 * DCMD_DRAW_METER (or DCMD_REDRAW_ALL) as it does for every meter key today.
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
 * wrapping; `from` itself if none. LEFT/RIGHT can use it to skip
 * NOT IN BUILD functions instead of landing on them. */
uint8_t meter_ui_step_submode(uint8_t from, int8_t dir);

#endif /* METER_UI_H */
