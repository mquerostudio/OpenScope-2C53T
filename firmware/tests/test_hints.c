/*
 * Host tests for the hint strip (src/ui/hints.c).
 *
 *   1. FIT. Every string hint_text() can return is measured in the device's
 *      own font (font_small.c is compiled in, its advance table summed here)
 *      and must fit HINT_MAX_PX. font.c drops a glyph that would cross the
 *      right edge without a trace, so an over-long hint would silently lose
 *      its last key — the one telling you how to give the arrows back.
 *      Then every string is DRAWN the way status_bar.c draws it: from HINT_X
 *      through a copy of font.c's loop, dropping a glyph whose bitmap
 *      crosses HINT_LCD_WIDTH; none may lose a glyph. Negative controls: the
 *      350-px draft loses its tail, and the base strip moved right until
 *      its last bitmap is 1 px over loses exactly that glyph ("OK:Sto").
 *   2. STATE -> SENTENCE. The mapping is pinned for every state that changes
 *      what a key does: base run/stop, trigger focus, each cursor, each view,
 *      each menu row kind, armed, disabled, floor vs. deeper, each tool screen.
 *   3. Who has the arrows is always said: a borrowed-focus hint names the key
 *      that gives them back.
 *
 * NEGATIVE CONTROL: the width checker is run against the menu's old bottom
 * line padded the way the first draft of this strip was ("SEL:Measure
 * MOVE:Cursors PRM:Display TRIG:Trigger OK:Stop", 350 px) and must reject it.
 */

#include "../src/ui/hints.h"
#include "../src/fonts/font.h"

#include <stdio.h>
#include <string.h>
#include "font_px.h"   /* font_test_each_family() */

static int failures = 0;
static int checks = 0;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        checks++;                                                             \
        if (!(cond)) {                                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                       \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
            failures++;                                                       \
        }                                                                     \
    } while (0)

/* font_string_width() without font.c (which needs the LCD): the same sum. */
static unsigned width_px(const char *s, const font_t *f)
{
    unsigned w = 0;
    for (; *s; s++) {
        uint8_t code = (uint8_t)*s;
        if (code < f->first_char || code > f->last_char) { w += f->height / 3u; continue; }
        uint8_t idx = f->charmap[code - f->first_char];
        w += (idx < f->num_glyphs) ? f->advances[idx] : (unsigned)(f->height / 3u);
    }
    return w;
}

/* font.c's draw loop, minus the LCD: font_draw_string() from x0 with
 * font_draw_char()'s per-glyph rule -- a glyph whose BITMAP (width, not
 * advance) would cross HINT_LCD_WIDTH is skipped but still advances, and the
 * loop stops at x >= the width. Returns the number of glyphs not drawn;
 * *ink_right gets the right edge of the last drawn glyph. */
static unsigned drawn_drops(const char *s, const font_t *f, unsigned x0, unsigned *ink_right)
{
    unsigned x = x0, dropped = 0, right = 0;
    for (; *s; s++) {
        if (x >= HINT_LCD_WIDTH) { dropped++; continue; }
        uint8_t code = (uint8_t)*s;
        uint8_t idx = (code < f->first_char || code > f->last_char) ? 0xFFu
                                                                    : f->charmap[code - f->first_char];
        if (idx == 0xFFu || idx >= f->num_glyphs) { x += f->height / 3u; continue; }
        if (x + f->widths[idx] > HINT_LCD_WIDTH) dropped++;
        else if (x + f->widths[idx] > right) right = x + f->widths[idx];
        x += f->advances[idx];
    }
    if (ink_right) *ink_right = right;
    return dropped;
}

static hint_ctx_t scope_ctx(void)
{
    hint_ctx_t c;
    memset(&c, 0, sizeof c);
    c.mode = HINT_MODE_SCOPE;
    c.view = HINT_VIEW_TIME;
    c.focus = HINT_FOCUS_BASE;
    c.running = 1;
    return c;
}

static hint_ctx_t menu_ctx(void)
{
    hint_ctx_t c;
    memset(&c, 0, sizeof c);
    c.mode = HINT_MODE_MENU;
    c.screen = HINT_SCREEN_LIST;
    c.at_floor = 1;
    return c;
}

static int has(const char *s, const char *needle)
{
    return s != NULL && strstr(s, needle) != NULL;
}

static void test_every_hint_fits(void)
{
    const char *const *all = NULL;
    unsigned n = hint_all(&all);
    CHECK(n > 0 && all != NULL, "hint table is empty");
    unsigned widest = 0;
    for (unsigned i = 0; i < n; i++) {
        CHECK(all[i] != NULL, "hint %u is NULL (gap in the table)", i);
        if (all[i] == NULL) continue;
        unsigned w = width_px(all[i], &font_small);
        if (w > widest) widest = w;
        CHECK(w <= HINT_MAX_PX, "\"%s\" is %u px, over %u", all[i], w, HINT_MAX_PX);
        int printable = 1;
        for (const char *p = all[i]; *p; p++)
            if (*p < 32 || *p > 126) printable = 0;
        CHECK(printable, "\"%s\" has a char font_small lacks", all[i]);
    }
    printf("  widest hint: %u px of %u\n", widest, HINT_MAX_PX);
}

/* The renderer's real geometry (status_bar.c draws every strip with
 * font_draw_string(HINT_X, ...); font.c drops a glyph whose bitmap crosses
 * x = 320): every hint, drawn that way, loses no glyph. The base strip of the
 * time view ("... OK:Stop") is reported by itself. */
static void test_every_hint_draws_whole_from_hint_x(void)
{
    CHECK(HINT_X + HINT_MAX_PX <= HINT_LCD_WIDTH, "HINT_MAX_PX from HINT_X runs off the panel");
    const char *const *all = NULL;
    const unsigned n = hint_all(&all);
    unsigned rightmost = 0;
    for (unsigned i = 0; i < n; i++) {
        if (all[i] == NULL) continue;
        unsigned right = 0;
        const unsigned d = drawn_drops(all[i], &font_small, HINT_X, &right);
        if (right > rightmost) rightmost = right;
        CHECK(d == 0, "\"%s\" drawn from x=%u loses %u glyph(s)", all[i], HINT_X, d);
    }
    hint_ctx_t c = scope_ctx();
    unsigned base_right = 0;
    const unsigned base_d = drawn_drops(hint_text(&c), &font_small, HINT_X, &base_right);
    CHECK(base_d == 0 && has(hint_text(&c), "OK:Stop"), "base strip clipped: \"%s\"", hint_text(&c));
    printf("  drawn from x=%u: base strip ink ends at x=%u, rightmost hint at x=%u (panel %u)\n",
           HINT_X, base_right, rightmost, HINT_LCD_WIDTH);

    /* NEGATIVE CONTROLS for the draw model: the over-long draft loses its
     * tail from HINT_X, and the base strip moved right until its last glyph
     * crosses the edge loses exactly that glyph ("OK:Sto"). */
    const char *too_long = "SEL:Measure  MOVE:Cursors  PRM:Display  TRIG:Trigger  OK:Stop";
    CHECK(drawn_drops(too_long, &font_small, HINT_X, NULL) > 0,
          "negative control: the 350-px draft must lose glyphs from x=%u", HINT_X);
    unsigned ink = 0;
    (void)drawn_drops(hint_text(&c), &font_small, 0u, &ink);   /* ink width from x = 0 */
    const unsigned x_bad = HINT_LCD_WIDTH - ink + 1u;          /* last bitmap 1 px over */
    CHECK(drawn_drops(hint_text(&c), &font_small, x_bad, NULL) == 1u,
          "negative control: the base strip drawn from x=%u must lose exactly its last glyph",
          x_bad);
    CHECK(drawn_drops(hint_text(&c), &font_small, x_bad - 1u, NULL) == 0u,
          "control: one pixel to the left (x=%u) it must fit", x_bad - 1u);
}

static void test_scope_time_view(void)
{
    hint_ctx_t c = scope_ctx();
    const char *h = hint_text(&c);
    CHECK(has(h, "SEL:Meas") && has(h, "MOVE:Cursor") && has(h, "PRM:Disp"),
          "base hint must name SEL/MOVE/PRM: \"%s\"", h);
    CHECK(has(h, "OK:Stop"), "running: OK stops (\"%s\")", h);

    c.running = 0;
    h = hint_text(&c);
    CHECK(has(h, "OK:Run") && has(h, "STOPPED"), "stopped: says so and OK runs (\"%s\")", h);
    /* STOP zooms and pans the frozen record (piece 6, input_handler.c
     * scope_stop_navigate): the strip says so, and no longer claims the
     * arrows change V/div or time/div there. */
    CHECK(has(h, "UP/DN:Zoom") && has(h, "L/R:Pan"),
          "stopped: says the arrows zoom and pan (\"%s\")", h);
    CHECK(!has(h, "V/div") && !has(h, "L/R:Time"),
          "stopped: no stale V/div / time claim (\"%s\")", h);

    c.running = 1;
    c.focus = HINT_FOCUS_TRIGGER;
    h = hint_text(&c);
    CHECK(has(h, "UP/DN:Level") && has(h, "L/R:Position") && has(h, "OK:Mode"),
          "trigger focus names what the arrows and OK do (\"%s\")", h);
    CHECK(has(h, "TRIG/MENU:Done"), "trigger focus says how to give the arrows back");

    /* STOP does not hide a borrowed focus. */
    c.running = 0;
    CHECK(hint_text(&c) == h, "trigger focus wins over the STOP hint");

    /* The off-axis pair nudges the SAME cursor along its own axis by 1 px
     * (input_handler.c scope_cursor_arrow); the hint must say "1px", not a
     * vaguer "Fine" that reads as motion on the other axis. And, like every
     * borrowed-focus strip, it must name the key that gives the arrows back:
     * MENU (scope_focus_step, review 2026-10-02 — it used to name none). */
    static const struct { uint8_t sel; const char *name; const char *move; const char *nudge; } cur[] = {
        { HINT_SEL_V1, "V1", "L/R:Move",   "UP/DN:1px" }, { HINT_SEL_V2, "V2", "L/R:Move",   "UP/DN:1px" },
        { HINT_SEL_H1, "H1", "UP/DN:Move", "L/R:1px" },   { HINT_SEL_H2, "H2", "UP/DN:Move", "L/R:1px" },
    };
    c = scope_ctx();
    c.focus = HINT_FOCUS_CURSOR;
    c.cursor_mode = HINT_CURSOR_BOTH;
    for (unsigned i = 0; i < 4; i++) {
        c.cursor_sel = cur[i].sel;
        h = hint_text(&c);
        CHECK(has(h, cur[i].move) && has(h, cur[i].nudge) && has(h, "OK:Next") &&
              has(h, "MOVE:Mode") && has(h, "MENU:Done"), "cursor %s hint: \"%s\"", cur[i].name, h);
    }

    /* Cursor focus with the cursors off is not a state the handler leaves
     * the scope in, but if it ever happens the strip must not describe
     * cursors that are not there. */
    c.cursor_mode = HINT_CURSOR_OFF;
    h = hint_text(&c);
    CHECK(has(h, "SEL:Meas"), "cursor focus with no cursors falls back to base (\"%s\")", h);
}

/* MOVE's mask stage and the stop-on-fail hold (upstream's mask pass/fail,
 * ported into this key map): the strip says what the arrows, SEL and OK do
 * there, and a held failure wins over any focus because OK changes meaning. */
/* Every borrowed-focus strip names the key that gives the arrows back
 * (UX proposal section 1.1). As a checker that can be pointed at anything. */
static int names_give_back(const char *h)
{
    return has(h, "MENU:Done") || has(h, "TRIG/MENU:Done");
}

static void test_scope_mask(void)
{
    hint_ctx_t c = scope_ctx();
    c.focus = HINT_FOCUS_MASK;
    const char *h = hint_text(&c);
    CHECK(has(h, "UP/DN:Tol V") && has(h, "L/R:Tol H") && has(h, "SEL:Stop"),
          "mask focus names the tolerances and SEL (\"%s\")", h);
    CHECK(names_give_back(h), "mask focus says how to give the arrows back (\"%s\")", h);

    for (uint8_t f = HINT_FOCUS_BASE; f <= HINT_FOCUS_MASK; f++) {
        c.focus = f;
        c.mask_hold = 1;
        h = hint_text(&c);
        CHECK(has(h, "OK:Resume") && has(h, "Menu>Tools>Mask"),
              "a held mask failure says OK resumes and where clearing lives, from focus %u "
              "(\"%s\")", f, h);
    }
    c.mask_hold = 0;
    c.focus = HINT_FOCUS_BASE;
    CHECK(has(hint_text(&c), "OK:Stop"), "no hold: OK is RUN/STOP again");
}

static void test_scope_other_views(void)
{
    hint_ctx_t c = scope_ctx();
    const uint8_t spectral[] = { HINT_VIEW_FFT, HINT_VIEW_SPLIT, HINT_VIEW_WATERFALL };
    for (unsigned i = 0; i < 3; i++) {
        c.view = spectral[i];
        c.focus = HINT_FOCUS_TRIGGER;           /* focus is a time-view thing */
        const char *h = hint_text(&c);
        CHECK(has(h, "SEL:Window") && has(h, "L/R:Zoom") && has(h, "UP/DN:Ref lvl"),
              "spectrum view %u: \"%s\"", spectral[i], h);
        /* The FFT window name shares this line, and SEL cycles it: if the
         * hint grows into its room the name stops drawing and SEL loses its
         * only feedback (a regression this test was written after). */
        CHECK(width_px(h, &font_small) <= HINT_SPECTRUM_MAX_PX,
              "spectrum hint is %u px, leaves no room for the window name",
              width_px(h, &font_small));
        CHECK(!has(h, "OK:"), "spectrum hint spends no room on OK");
    }
    /* A held mask failure (stop-on-fail) changes what OK does in these
     * views too (input_handler.c releases the hold instead of RUN/STOP), so
     * the strip must say so here -- without AUTO, which drives the FFT
     * engine outside the time view -- and still leave the window name room. */
    const uint8_t others[] = { HINT_VIEW_FFT, HINT_VIEW_SPLIT, HINT_VIEW_WATERFALL, HINT_VIEW_XY };
    for (unsigned i = 0; i < 4; i++) {
        c.view = others[i];
        c.focus = HINT_FOCUS_BASE;
        c.mask_hold = 1;
        const char *h = hint_text(&c);
        CHECK(has(h, "MASK") && has(h, "OK:Resume"), "view %u names the hold (\"%s\")",
              others[i], h);
        CHECK(!has(h, "AUTO:"), "view %u: AUTO is not the mask key here (\"%s\")", others[i], h);
        CHECK(width_px(h, &font_small) <= HINT_SPECTRUM_MAX_PX,
              "held hint in view %u is %u px, over the shared line", others[i],
              width_px(h, &font_small));
    }
    c.mask_hold = 0;
    c.view = HINT_VIEW_XY;
    CHECK(has(hint_text(&c), "PRM:Disp"), "XY names PRM");
    /* XY shares its line with "STOP" while stopped (status_bar.c). */
    CHECK(width_px(hint_text(&c), &font_small) <= HINT_SPECTRUM_MAX_PX,
          "XY hint leaves no room for STOP");
}

static void test_menu(void)
{
    hint_ctx_t c = menu_ctx();
    const struct { uint8_t kind; const char *must; } kinds[] = {
        { HINT_ROW_SUBMENU, "OK:Open" },
        { HINT_ROW_ACTION,  "OK:Open" },
        { HINT_ROW_ENUM,    "L/R:Change" },
        { HINT_ROW_CONFIRM, "OK twice:Run" },
        { HINT_ROW_INFO,    "UP/DN:Select" },
    };
    for (unsigned i = 0; i < 5; i++) {
        c.row_kind = kinds[i].kind;
        c.at_floor = 1;
        const char *h = hint_text(&c);
        CHECK(has(h, kinds[i].must) && has(h, "MENU:Close"),
              "row kind %u at the floor: \"%s\"", kinds[i].kind, h);
        c.at_floor = 0;
        h = hint_text(&c);
        CHECK(has(h, kinds[i].must) && has(h, "MENU:Back"),
              "row kind %u deeper: \"%s\"", kinds[i].kind, h);
    }
    CHECK(!has(hint_text(&c), "L/R"), "an info row offers no L/R");

    c.row_kind = HINT_ROW_ENUM;
    c.row_disabled = 1;
    CHECK(!has(hint_text(&c), "L/R:Change") && has(hint_text(&c), "not available"),
          "a disabled row does not offer to change: \"%s\"", hint_text(&c));
    c.row_disabled = 0;

    c.row_kind = HINT_ROW_CONFIRM;
    c.armed = 1;
    CHECK(has(hint_text(&c), "OK:Confirm") && has(hint_text(&c), "Cancel"),
          "armed: \"%s\"", hint_text(&c));
    c.armed = 0;

    c.screen = HINT_SCREEN_COMPONENT;
    CHECK(has(hint_text(&c), "SEL:Type"), "component tester: \"%s\"", hint_text(&c));
    c.screen = HINT_SCREEN_RESISTOR;
    CHECK(has(hint_text(&c), "DEMO"), "resistor calc labels the simulated measure");
    c.screen = HINT_SCREEN_ABOUT;
    CHECK(has(hint_text(&c), "MENU:Back"), "about: \"%s\"", hint_text(&c));
    c.screen = HINT_SCREEN_BODE;
    CHECK(has(hint_text(&c), "MENU:Back"), "bode: \"%s\"", hint_text(&c));
}

static void test_modes_without_a_strip(void)
{
    hint_ctx_t c;
    memset(&c, 0, sizeof c);
    c.mode = HINT_MODE_METER;
    CHECK(hint_text(&c) == NULL, "the meter keeps its own bar");
    c.mode = HINT_MODE_SIGGEN;
    CHECK(hint_text(&c) == NULL, "the generator keeps its own bar");
    CHECK(hint_text(NULL) == NULL, "NULL context");
}


static void test_borrowed_focus_says_how_back(void)
{
    hint_ctx_t c = scope_ctx();
    c.focus = HINT_FOCUS_TRIGGER;
    CHECK(names_give_back(hint_text(&c)), "trigger strip: \"%s\"", hint_text(&c));
    c.focus = HINT_FOCUS_CURSOR;
    for (uint8_t m = HINT_CURSOR_TIME; m <= HINT_CURSOR_BOTH; m++)
        for (uint8_t s = HINT_SEL_V1; s <= HINT_SEL_H2; s++) {
            c.cursor_mode = m;
            c.cursor_sel = s;
            CHECK(names_give_back(hint_text(&c)), "cursor strip (mode %u sel %u): \"%s\"",
                  m, s, hint_text(&c));
        }
}


/* AUTO is autoset now (binder A, 2026-10-05). No strip may still say AUTO
 * clears or teaches a mask; while it runs, one strip says any key cancels. */
static int claims_auto_masks(const char *h)
{
    return has(h, "AUTO:Clear") || has(h, "AUTO:Teach") || has(h, "AUTO:Mask");
}

static void test_scope_autoset(void)
{
    const char *const *all;
    const unsigned n = hint_all(&all);
    int stale = 0;
    for (unsigned i = 0; i < n; i++)
        if (all[i] && claims_auto_masks(all[i])) stale++;
    CHECK(stale == 0, "%d strip(s) still say AUTO drives the mask", stale);
    CHECK(claims_auto_masks("MASK FAIL held  OK:Resume  AUTO:Clear mask"),
          "negative control: the pre-binding hold strip must be caught");

    hint_ctx_t c = scope_ctx();
    c.autoset = 1;
    for (uint8_t f = HINT_FOCUS_BASE; f <= HINT_FOCUS_MASK; f++)
        for (uint8_t run = 0; run <= 1; run++) {
            c.focus = f;
            c.running = run;
            c.cursor_mode = HINT_CURSOR_BOTH;
            const char *h = hint_text(&c);
            CHECK(has(h, "AUTO running") && has(h, "any key:Cancel"),
                  "AUTO running wins over focus %u / run %u (\"%s\")", f, run, h);
        }
    c = scope_ctx();
    CHECK(!has(hint_text(&c), "AUTO running"), "no AUTO session: no AUTO strip");
    /* Outside the time view AUTO drives the FFT engine: no autoset strip. */
    c.autoset = 1;
    c.view = HINT_VIEW_FFT;
    CHECK(!has(hint_text(&c), "AUTO running"), "spectrum view keeps its own strip");

    /* The base strip does not name AUTO because it cannot: pinned here so a
     * later edit that finds room knows the measured reason. */
    CHECK(width_px("SEL:Meas MOVE:Cursor PRM:Disp TRIG:Level AUTO:Set OK:Stop", &font_small)
          > HINT_MAX_PX, "the base strip with AUTO would fit now: add it");
}

static void test_negative_control(void)
{
    const char *too_long = "SEL:Measure  MOVE:Cursors  PRM:Display  TRIG:Trigger  OK:Stop";
    unsigned w = width_px(too_long, &font_small);
    CHECK(w > HINT_MAX_PX, "negative control: the checker must reject a %u px line", w);

    /* The cursor strip as it was before the review: it named no way back. */
    CHECK(!names_give_back("V1  L/R:Move  UP/DN:1px  OK:Next  MOVE:Mode"),
          "negative control: the give-back checker must reject the old cursor strip");
}

/* Body of the test, run once per font family (main below). */
static int test_body(void)
{
    test_every_hint_fits();
    test_every_hint_draws_whole_from_hint_x();
    test_scope_time_view();
    test_scope_mask();
    test_scope_autoset();
    test_scope_other_views();
    test_menu();
    test_modes_without_a_strip();
    test_borrowed_focus_says_how_back();
    test_negative_control();

    if (failures == 0) {
        printf("test_hints: all %d checks passed\n", checks);
        return 0;
    }
    printf("test_hints: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
}

int main(void)
{
    return font_test_each_family(test_body);
}
