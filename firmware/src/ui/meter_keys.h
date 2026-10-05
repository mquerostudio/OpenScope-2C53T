/*
 * OpenScope 2C53T - the multimeter's key map (UX phase 1 binding).
 *
 * PURE (ui.h's button ids and layout numbers only), so tests/test_meter_keys.c
 * checks the map the device runs, and the hint that describes it, against
 * each other. input_handler.c executes the plan: it owns the calls into
 * meter_ui.c / fuse_ui.c and the popups.
 *
 *   key        Full / Chart / Stats              Fuse
 *   LEFT/RIGHT function (meter_ui_change_function) fuse type
 *   UP/DOWN    -- (says so)                       rating; threshold in Scan
 *   OK         next view (layout)                 next view
 *   PRM        REL on/off (docs/ux-phase-1/meter.md section 4)   -- (says so)
 *   TRIGGER    HOLD (as before)                   -- (says so)
 *   SELECT     clear MIN/MAX/AVG                  fuse page (Detail/Multi/Scan)
 *   MENU       the menu                           the menu
 *   CH1/CH2    "Scope: MENU > Mode"               same
 *   MOVE       "Not used here"                    same
 *   AUTO, SAVE, POWER: not here (the general switch keeps them: AUTO scan,
 *              debug overlay, power).
 *
 * Nothing here accelerates: the function list, the fuse lists and the views
 * are rungs, one per press (docs/ux-phase-1/buttons.md).
 */

#ifndef METER_KEYS_H
#define METER_KEYS_H

#include <stddef.h>
#include <stdint.h>

#include "ui.h"

typedef enum {
    METER_DO_NONE = 0,     /* not the meter's key: the general switch's     */
    METER_DO_MENU,         /* open the menu                                 */
    METER_DO_FUNCTION,     /* meter_ui_change_function(dir)                 */
    METER_DO_FUSE_TYPE,    /* dir > 0 fuse_next_type, else fuse_prev_type   */
    METER_DO_FUSE_RATING,  /* dir > 0 fuse_next_rating, else prev (in the
                            * Scan page these move the threshold up/down)   */
    METER_DO_FUSE_PAGE,    /* fuse_cycle_view                               */
    METER_DO_REL,          /* meter_ui_rel_toggle                           */
    METER_DO_HOLD,         /* meter_toggle_hold                             */
    METER_DO_CLEAR,        /* meter_reset_minmaxavg                         */
    METER_DO_VIEW,         /* meter_layout = meter_next_layout(...)         */
    METER_DO_REFUSE,       /* nothing changes; `why` is the popup           */
} meter_do_t;

typedef struct {
    uint8_t     what;      /* meter_do_t                                    */
    int8_t      dir;       /* FUNCTION / FUSE_TYPE / FUSE_RATING            */
    const char *why;       /* REFUSE only, else NULL                        */
} meter_key_plan_t;

/* What key `b` does on layout `layout` (METER_LAYOUT_*), with the fuse
 * tester's page `fuse_view` (FUSE_VIEW_*, read only on the Fuse layout). */
meter_key_plan_t meter_key_plan(button_id_t b, uint8_t layout, uint8_t fuse_view);

/* The hint for the info bar: the keys that act on this layout/page, and only
 * those. A string literal, so its address is a valid redraw-epoch term:
 * status_bar.c's ui_hint_now() returns it in the meter, and main.c's
 * info_bar_epoch() already mixes that address. Fits METER_HINT_MAX_PX after
 * the function name. */
const char *meter_key_hint(uint8_t layout, uint8_t fuse_view);

/* The info bar line: function name at x = 4, hint right-aligned to x = 318.
 * The widest name ("Temperature") is 67 px in font_small; with a 6 px gap the
 * hint may take 318 - 4 - 67 - 6 = 241 px. */
#define METER_HINT_MAX_PX   241u

/* OK's next view, wrapping over METER_LAYOUT_COUNT; an out-of-range layout
 * goes to Full. */
uint8_t meter_next_layout(uint8_t layout);

/*
 * The Full view's "why?" line for a tagged function: "<tag>: <why>", e.g.
 * "UNVERIFIED: No AC source ever applied". Writes nothing and returns 0 when
 * the tag is empty (a checked function says nothing) or the line would not
 * fit `n`; otherwise returns its length. The tag is at most 12 characters
 * ("NOT IN BUILD") and the reason at most 40 (meter_tier.h).
 */
#define METER_WHY_LINE_MAX  56u
size_t meter_why_line(char *out, size_t n, const char *tag, const char *why);

#endif /* METER_KEYS_H */
