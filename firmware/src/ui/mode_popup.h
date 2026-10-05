/*
 * OpenScope 2C53T - popups over the generator and the meter (UX piece 17).
 *
 * The quick-change popup (scope_show_popup, scope_ui.c) used to be drawn only
 * by the scope renderer, so every popup raised in the meter or the generator
 * ("AUTO DMM", a refused REL, "Output off in build") was never seen. The
 * scope's full path redraws it every frame; these two screens are not redrawn
 * every frame (the generator only on a key, the meter on a new reading), so
 * the display loop drives the popup here instead:
 *
 *   TICK   a popup is up: spend one of its frames (scope_popup_overlay_tick
 *          paints the box the first time). Their own draws repaint the box
 *          after clearing under it (scope_popup_repaint).
 *   ERASE  the popup just ended: repaint the screen under it once. Nothing
 *          else would: the generator's DCMD_DRAW_SIGGEN is epoch-gated and its
 *          settings did not change, and the meter retains its frame.
 *   IDLE   nothing to do.
 *
 * Pure: the caller passes scope_popup_active() and owns *shown (one bool), so
 * tests/test_meter_keys.c pins the edges.
 */

#ifndef MODE_POPUP_H
#define MODE_POPUP_H

#include <stdbool.h>

typedef enum {
    MODE_POPUP_IDLE = 0,
    MODE_POPUP_TICK,
    MODE_POPUP_ERASE,
} mode_popup_step_t;

static inline mode_popup_step_t mode_popup_step(bool active, bool *shown)
{
    if (active) {
        *shown = true;
        return MODE_POPUP_TICK;
    }
    if (*shown) {
        *shown = false;
        return MODE_POPUP_ERASE;
    }
    return MODE_POPUP_IDLE;
}

#endif /* MODE_POPUP_H */
