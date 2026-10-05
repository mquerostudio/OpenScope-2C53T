/*
 * OpenScope 2C53T - The hint strip: what the ambiguous keys do RIGHT NOW.
 *
 * UX proposal 2026-10-02, sections 1.1 and 4: the arrows have one meaning in
 * the base state, a function key may borrow them (TRIGGER, MOVE), and a strip
 * at the bottom always says who has them and how to give them back. The
 * strip is a pure function of the UI state below — no hidden state of its
 * own — so the person and an agent pressing the same keys read the same
 * sentence, and it is host-testable (tests/test_hints.c, `make test-hints`),
 * including the property that matters on this panel: every string fits the
 * 320-px line in font_small, because font.c silently drops a glyph that
 * would cross the edge.
 *
 * PURE C: no ui.h (it drags fft.h in under FEATURE_FFT), no HAL. The enums
 * here mirror ui.h / scope_state.h / menu_tree.h values; status_bar.c
 * _Static_asserts that they agree.
 */

#ifndef HINTS_H
#define HINTS_H

#include <stdint.h>

/* Where status_bar.c draws every hint strip (scope time view, spectrum/X-Y
 * line, menu), and the panel width font.c clips against: a glyph is DROPPED
 * when x + its bitmap width > HINT_LCD_WIDTH (font_draw_char). status_bar.c
 * _Static_asserts both against ui.h / lcd.h; test_hints.c draws every
 * string from HINT_X with that rule. */
#define HINT_X          2u
#define HINT_LCD_WIDTH  320u
/* Usable width of a hint line: x = 2 .. 318 (2 px short of the drop limit,
 * a margin, not a requirement of font.c). */
#define HINT_MAX_PX  316u
/* The spectrum and X-Y views' hint shares the line with the FFT window name
 * ("Hamm", the widest, 34 px) or "STOP" (31 px), right-aligned after a gap. */
#define HINT_SPECTRUM_MAX_PX  (HINT_MAX_PX - 46u)

enum { HINT_MODE_SCOPE = 0, HINT_MODE_METER, HINT_MODE_SIGGEN, HINT_MODE_MENU };
enum { HINT_VIEW_TIME = 0, HINT_VIEW_FFT, HINT_VIEW_SPLIT, HINT_VIEW_WATERFALL, HINT_VIEW_XY };
enum { HINT_FOCUS_BASE = 0, HINT_FOCUS_TRIGGER, HINT_FOCUS_CURSOR, HINT_FOCUS_MASK };
enum { HINT_CURSOR_OFF = 0, HINT_CURSOR_TIME, HINT_CURSOR_VOLTS, HINT_CURSOR_BOTH };
enum { HINT_SEL_V1 = 0, HINT_SEL_V2, HINT_SEL_H1, HINT_SEL_H2 };
enum { HINT_SCREEN_LIST = 0, HINT_SCREEN_ABOUT = 2, HINT_SCREEN_COMPONENT = 4,
       HINT_SCREEN_RESISTOR = 5, HINT_SCREEN_BODE = 6 };
enum { HINT_ROW_SUBMENU = 0, HINT_ROW_ENUM, HINT_ROW_ACTION, HINT_ROW_CONFIRM, HINT_ROW_INFO };

typedef struct {
    uint8_t mode;          /* HINT_MODE_*                                   */
    /* scope */
    uint8_t view;          /* HINT_VIEW_*                                   */
    uint8_t focus;         /* HINT_FOCUS_*: who owns the arrows             */
    uint8_t running;       /* 0 = STOP                                      */
    uint8_t cursor_mode;   /* HINT_CURSOR_*                                 */
    uint8_t cursor_sel;    /* HINT_SEL_*: the cursor the arrows move        */
    uint8_t mask_hold;     /* stop-on-fail is holding a failed record       */
    uint8_t autoset;       /* AUTO is running: any key cancels it           */
    /* menu */
    uint8_t screen;        /* HINT_SCREEN_*                                 */
    uint8_t row_kind;      /* HINT_ROW_* of the selected row                */
    uint8_t row_disabled;  /* the selected row cannot act                   */
    uint8_t armed;         /* a confirmation is waiting for its second OK   */
    uint8_t at_floor;      /* MENU here closes the menu                     */
} hint_ctx_t;

/* The strip for this state, or NULL where the mode has no strip (meter and
 * signal generator keep their own bottom bars). Always a string literal, so
 * its address is a valid redraw-epoch term. */
const char *hint_text(const hint_ctx_t *c);

/* Every string hint_text() can return, for the width test. Returns the
 * count; *out points at a static table. */
unsigned hint_all(const char *const **out);

#endif /* HINTS_H */
