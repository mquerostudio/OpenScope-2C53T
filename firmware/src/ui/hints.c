/*
 * OpenScope 2C53T - Hint strip text. See hints.h.
 *
 * Every sentence describes what input_handler.c / menu_tree.c actually do
 * with the key in that state; when either changes, this table changes with
 * it (test_hints.c pins the state -> sentence mapping).
 */

#include "hints.h"

#include <stddef.h>

enum {
    /* scope, time view */
    H_BASE_RUN, H_BASE_STOP, H_TRIG, H_AUTOSET,
    H_CUR_TIME, H_CUR_VOLTS,
    H_MASK, H_MASK_HOLD,
    /* scope, other views */
    H_SPECTRUM, H_XY, H_MASK_HOLD_OTHER,
    /* menu list */
    H_M_OPEN_BACK, H_M_OPEN_CLOSE,
    H_M_ENUM_BACK, H_M_ENUM_CLOSE,
    H_M_CONF_BACK, H_M_CONF_CLOSE,
    H_M_INFO_BACK, H_M_INFO_CLOSE,
    H_M_DIS_BACK,  H_M_DIS_CLOSE,
    H_M_ARMED,
    /* menu screens */
    H_S_BACK, H_S_COMPONENT, H_S_RESISTOR,
    H_COUNT
};

static const char *const k_hints[H_COUNT] = {
    /* Base state: UP/DN = V/div of the highlighted channel and L/R = time/div
     * are on the state line just above (both boxed), so the strip spends its
     * room on the keys whose meaning is not printed on them. AUTO (autoset)
     * and SAVE (screenshot) do what is printed on them and each answers with
     * a popup, so they are not repeated here: this line is 302 of 316 px,
     * and adding "AUTO:Set" makes it 340 px even with single spaces
     * (binder A, 2026-10-05; the TRIG item is the one that borrows the
     * arrows, so it stays). */
    [H_BASE_RUN]   = "SEL:Meas  MOVE:Cursor  PRM:Disp  TRIG:Level  OK:Stop",
    /* STOP does not pan/zoom the record yet (input_handler.c, piece 6): the
     * arrows keep their base meaning, and the strip says so rather than
     * leave the design's "LT/RT desplazar" to be guessed. */
    [H_BASE_STOP]  = "STOPPED  OK:Run  UP/DN:V/div  L/R:Time  PRM:Disp",
    /* "OK:Mode" sits under the boxed trigger-mode item of the state line;
     * "OK:Trig mode" is 317 px, one over the line. */
    [H_TRIG]       = "UP/DN:Level  L/R:Position  OK:Mode  TRIG/MENU:Done",
    /* AUTO is running (input_handler.c, scope_autoset_run.h): every key --
     * AUTO and MENU too -- cancels it and gives the user's settings back,
     * and does nothing else (POWER keeps its meaning after the cancel).
     * Wins over any focus and over STOP. */
    [H_AUTOSET]    = "AUTO running  any key:Cancel",
    /* Cursor focus: both pairs move the cursor along its own axis — the
     * matching pair 4 px, the other pair 1 px (input_handler.c
     * scope_cursor_arrow); OK picks the next cursor; MOVE the next mode;
     * MENU hands the arrows back with the cursors still drawn
     * (scope_focus_step). The active cursor's name is not repeated here: it
     * is the boxed tag in the readout row (scope_ui.c draw_cursor_readouts),
     * and with it "MENU:Done" would not fit (331 px). */
    [H_CUR_TIME]   = "L/R:Move  UP/DN:1px  OK:Next  MOVE:Mode  MENU:Done",
    [H_CUR_VOLTS]  = "UP/DN:Move  L/R:1px  OK:Next  MOVE:Mode  MENU:Done",
    /* MOVE's mask stage (only while a pass/fail mask exists): UP/DN = vertical
     * tolerance (2 counts a press), L/R = horizontal (1 sample), SEL toggles
     * stop-on-fail; the popup reports the tolerance the mask acknowledged. */
    [H_MASK]       = "UP/DN:Tol V  L/R:Tol H  SEL:Stop on fail  MENU:Done",
    /* Stop-on-fail is holding a failed record: OK resumes testing (it does
     * not toggle RUN/STOP while held). Clearing the mask lives in Menu >
     * Tools > Mask since AUTO became autoset (2026-10-05); AUTO itself
     * refuses while held ("AUTO: OK resumes first"). Any focus. */
    [H_MASK_HOLD]  = "MASK FAIL held  OK:Resume  Clear:Menu>Tools>Mask",
    /* Shares its line with the FFT window name SEL cycles (status_bar.c), so
     * it leaves HINT_SPECTRUM_MAX_PX free: OK (RUN/STOP, as printed on the
     * key, in every scope view) is not repeated here. */
    [H_SPECTRUM]   = "SEL:Window  L/R:Zoom  UP/DN:Ref lvl  PRM:Disp",
    [H_XY]         = "PRM:Disp  OK:Run/Stop  (arrows/SEL/MOVE: none)",
    /* The same hold seen from the spectrum and X-Y views: OK resumes there
     * too (input_handler.c), but AUTO drives the FFT engine, so the
     * time view's "AUTO:Clear mask" would be false here. Without this the
     * hold was invisible outside the time view while OK quietly stopped
     * being RUN/STOP. Fits HINT_SPECTRUM_MAX_PX (shares the line). */
    [H_MASK_HOLD_OTHER] = "MASK FAIL held  OK:Resume",

    [H_M_OPEN_BACK]  = "UP/DN:Select  OK:Open  MENU:Back",
    [H_M_OPEN_CLOSE] = "UP/DN:Select  OK:Open  MENU:Close",
    [H_M_ENUM_BACK]  = "UP/DN:Select  L/R:Change  MENU:Back",
    [H_M_ENUM_CLOSE] = "UP/DN:Select  L/R:Change  MENU:Close",
    [H_M_CONF_BACK]  = "UP/DN:Select  OK twice:Run  MENU:Back",
    [H_M_CONF_CLOSE] = "UP/DN:Select  OK twice:Run  MENU:Close",
    [H_M_INFO_BACK]  = "UP/DN:Select  MENU:Back",
    [H_M_INFO_CLOSE] = "UP/DN:Select  MENU:Close",
    [H_M_DIS_BACK]   = "UP/DN:Select  (not available)  MENU:Back",
    [H_M_DIS_CLOSE]  = "UP/DN:Select  (not available)  MENU:Close",
    /* True of every key but POWER since menu_keys.h made the map total. */
    [H_M_ARMED]      = "OK:Confirm  any other key:Cancel",

    [H_S_BACK]       = "OK/MENU:Back",
    [H_S_COMPONENT]  = "SEL:Type  OK/MENU:Back",
    [H_S_RESISTOR]   = "L/R:Band  UP/DN:Colour  SEL:Meas(DEMO)  OK/MENU:Back",
};

static const char *scope_hint(const hint_ctx_t *c)
{
    /* The hold changes what OK does in every view, so it wins over the
     * view's own line too. */
    if (c->mask_hold && c->view != HINT_VIEW_TIME)
        return k_hints[H_MASK_HOLD_OTHER];
    if (c->view == HINT_VIEW_XY)
        return k_hints[H_XY];
    if (c->view != HINT_VIEW_TIME)
        return k_hints[H_SPECTRUM];

    /* AUTO running: one meaning for every key. A held mask failure cannot
     * coexist (AUTO refuses to start while held, and a hold freezes the
     * records AUTO needs), but if it did, cancelling comes first. */
    if (c->autoset)
        return k_hints[H_AUTOSET];
    if (c->mask_hold)
        return k_hints[H_MASK_HOLD];
    if (c->focus == HINT_FOCUS_TRIGGER)
        return k_hints[H_TRIG];
    if (c->focus == HINT_FOCUS_MASK)
        return k_hints[H_MASK];
    if (c->focus == HINT_FOCUS_CURSOR && c->cursor_mode != HINT_CURSOR_OFF) {
        /* V1/V2 are time cursors (vertical lines), H1/H2 volts cursors. */
        return (c->cursor_sel == HINT_SEL_H1 || c->cursor_sel == HINT_SEL_H2)
               ? k_hints[H_CUR_VOLTS] : k_hints[H_CUR_TIME];
    }
    return c->running ? k_hints[H_BASE_RUN] : k_hints[H_BASE_STOP];
}

static const char *menu_hint(const hint_ctx_t *c)
{
    switch (c->screen) {
    case HINT_SCREEN_LIST:      break;
    case HINT_SCREEN_COMPONENT: return k_hints[H_S_COMPONENT];
    case HINT_SCREEN_RESISTOR:  return k_hints[H_S_RESISTOR];
    default:                    return k_hints[H_S_BACK];
    }

    if (c->armed)
        return k_hints[H_M_ARMED];
    const int close = c->at_floor ? 1 : 0;   /* +1 picks the "Close" twin */
    if (c->row_disabled)
        return k_hints[H_M_DIS_BACK + close];
    switch (c->row_kind) {
    case HINT_ROW_ENUM:    return k_hints[H_M_ENUM_BACK + close];
    case HINT_ROW_CONFIRM: return k_hints[H_M_CONF_BACK + close];
    case HINT_ROW_INFO:    return k_hints[H_M_INFO_BACK + close];
    default:               return k_hints[H_M_OPEN_BACK + close];  /* submenu, action */
    }
}

const char *hint_text(const hint_ctx_t *c)
{
    if (c == NULL) return NULL;
    switch (c->mode) {
    case HINT_MODE_SCOPE: return scope_hint(c);
    case HINT_MODE_MENU:  return menu_hint(c);
    default:              return NULL;
    }
}

unsigned hint_all(const char *const **out)
{
    if (out) *out = k_hints;
    return H_COUNT;
}
