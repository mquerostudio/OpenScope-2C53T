/*
 * Host tests for the single hierarchical menu's navigator (src/ui/menu.c).
 *
 * The tree here is a TEST tree, not the device's (that one lives in
 * menu_tree.c and needs the firmware around it). What is tested is the
 * grammar every page of the device menu inherits:
 *
 *   1. UP/DOWN wrap; the 7-row window always contains the selection and never
 *      scrolls past the end.
 *   2. LEFT/RIGHT change ENUM values in place, wrapping by default, clamping
 *      with MENU_F_CLAMP, and stepping OVER options that are not available.
 *   3. A CONFIRM row needs a second OK; MENU cancels it, and so does any other
 *      key — without also doing what that key would normally do. "Any other
 *      key" means every front-panel button but POWER: the device's own
 *      button -> menu key map (menu_keys.h) is checked to be total, so a
 *      non-menu button reaches the navigator as MENU_KEY_OTHER.
 *   4. Disabled rows are shown and selectable but never act: every acting key
 *      returns MENU_FX_REFUSED with the row's reason.
 *   5. MENU goes back one level, closes at the floor; a shortcut opened with
 *      menu_open_at() has its floor at the submenu, so MENU there closes.
 *
 * NEGATIVE CONTROLS (the project's "prove the test can fail" rule): the
 * window-visibility check is run against a transcription of the menu this
 * replaced — the Oscilloscope sub-menu drew 8 rows with the scroll offset
 * pinned at 0, which is how "Trigger Edge" became selectable but invisible —
 * and MUST flag it; and against a navigator copy whose scroll never follows
 * the selection, which MUST be caught too.
 */

#include "../src/ui/menu.h"
#include "../src/ui/menu_keys.h"
#include "../src/ui/scope_view_pool.h"
#include "../src/ui/menu_values.h"
#include "../src/util/auto_shutdown.h"
#include "../src/util/sound_light.h"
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

/* ═══════════════════════════════════════════════════════════════════
 * Test tree
 * ═══════════════════════════════════════════════════════════════════ */

enum {
    ID_MODE = 1,     /* ENUM, 3 values, value 2 unavailable               */
    ID_SUB,          /* SUBMENU -> long page (scrolling)                  */
    ID_ACT,          /* ACTION                                            */
    ID_CONF,         /* CONFIRM                                           */
    ID_DIS_ACT,      /* ACTION, disabled                                  */
    ID_INFO,         /* INFO                                              */
    ID_LEVEL,        /* ENUM, 5 values, MENU_F_CLAMP                      */
    ID_DIS_ENUM,     /* ENUM, disabled                                    */
    ID_LONELY,       /* ENUM, 3 values, only the current one available    */
    ID_SUBROW0 = 40, /* rows of the long page: 40..48                     */
};

static const menu_row_t long_rows[] = {
    { "L0", MENU_ROW_INFO, ID_SUBROW0 + 0, 0, NULL, NULL },
    { "L1", MENU_ROW_INFO, ID_SUBROW0 + 1, 0, NULL, NULL },
    { "L2", MENU_ROW_INFO, ID_SUBROW0 + 2, 0, NULL, NULL },
    { "L3", MENU_ROW_INFO, ID_SUBROW0 + 3, 0, NULL, NULL },
    { "L4", MENU_ROW_INFO, ID_SUBROW0 + 4, 0, NULL, NULL },
    { "L5", MENU_ROW_INFO, ID_SUBROW0 + 5, 0, NULL, NULL },
    { "L6", MENU_ROW_INFO, ID_SUBROW0 + 6, 0, NULL, NULL },
    { "L7", MENU_ROW_INFO, ID_SUBROW0 + 7, 0, NULL, NULL },
    { "L8", MENU_ROW_INFO, ID_SUBROW0 + 8, 0, NULL, NULL },
};
static const menu_page_t long_page = { "Long", long_rows, 9 };

static const menu_row_t root_rows[] = {
    { "Mode",    MENU_ROW_ENUM,    ID_MODE,     0,            NULL,       NULL },
    { "Sub",     MENU_ROW_SUBMENU, ID_SUB,      0,            &long_page, NULL },
    { "Act",     MENU_ROW_ACTION,  ID_ACT,      0,            NULL,       NULL },
    { "Conf",    MENU_ROW_CONFIRM, ID_CONF,     0,            NULL,       "Writes flash" },
    { "DisAct",  MENU_ROW_ACTION,  ID_DIS_ACT,  0,            NULL,       NULL },
    { "Info",    MENU_ROW_INFO,    ID_INFO,     0,            NULL,       NULL },
    { "Level",   MENU_ROW_ENUM,    ID_LEVEL,    MENU_F_CLAMP, NULL,       NULL },
    { "DisEnum", MENU_ROW_ENUM,    ID_DIS_ENUM, 0,            NULL,       NULL },
    { "Lonely",  MENU_ROW_ENUM,    ID_LONELY,   0,            NULL,       NULL },
};
static const menu_page_t root_page = { "Menu", root_rows, 9 };

enum { R_MODE, R_SUB, R_ACT, R_CONF, R_DIS_ACT, R_INFO, R_LEVEL, R_DIS_ENUM, R_LONELY };

/* Fake application state behind the ops. */
static uint8_t app_mode;
static uint8_t app_level;

static const char *t_disabled(uint8_t id)
{
    if (id == ID_DIS_ACT)  return "not in this build";
    if (id == ID_DIS_ENUM) return "pending hardware";
    return NULL;
}

static uint8_t t_count(uint8_t id)
{
    switch (id) {
    case ID_MODE:     return 3;
    case ID_LEVEL:    return 5;
    case ID_DIS_ENUM: return 3;
    case ID_LONELY:   return 3;
    default:          return 0;
    }
}

static uint8_t t_get(uint8_t id)
{
    switch (id) {
    case ID_MODE:  return app_mode;
    case ID_LEVEL: return app_level;
    default:       return 0;
    }
}

static const char *t_opt(uint8_t id, uint8_t v)
{
    if (id == ID_MODE && v == 2)   return "generator: not in this build";
    if (id == ID_LONELY && v != 0) return "only one option here";
    return NULL;
}

static const menu_ops_t ops = { t_disabled, t_count, t_get, t_opt };

/* Apply an effect the way menu_tree.c does: only VALUE changes app state. */
static menu_fx_t press(menu_nav_t *n, menu_key_t k)
{
    menu_fx_t fx = menu_input(n, &ops, k);
    if (fx.kind == MENU_FX_VALUE) {
        if (fx.id == ID_MODE)  app_mode  = fx.value;
        if (fx.id == ID_LEVEL) app_level = fx.value;
    }
    return fx;
}

static void goto_row(menu_nav_t *n, uint8_t row)
{
    for (int guard = 0; guard < 32 && menu_selected(n) != row; guard++)
        press(n, MENU_KEY_DOWN);
}

/* ═══════════════════════════════════════════════════════════════════
 * Tests
 * ═══════════════════════════════════════════════════════════════════ */

static void test_open_close(void)
{
    menu_nav_t n;
    memset(&n, 0xA5, sizeof n);           /* garbage in: open must reset */
    menu_open(&n, &root_page);
    CHECK(menu_is_open(&n), "menu_open must open");
    CHECK(menu_selected(&n) == 0 && menu_scroll(&n) == 0, "opens on row 0, unscrolled");
    CHECK(menu_current_page(&n) == &root_page, "opens at the root");
    CHECK(menu_at_floor(&n), "the root is the floor");
    CHECK(!menu_is_armed(&n), "nothing armed on open");

    menu_fx_t fx = press(&n, MENU_KEY_MENU);
    CHECK(fx.kind == MENU_FX_CLOSE, "MENU at depth 0 closes (got %d)", fx.kind);
    CHECK(!menu_is_open(&n), "closed after MENU at the floor");
    fx = press(&n, MENU_KEY_DOWN);
    CHECK(fx.kind == MENU_FX_NONE, "a closed menu ignores keys");
}

static void test_wrap_and_scroll(void)
{
    menu_nav_t n;
    menu_open(&n, &root_page);

    menu_fx_t fx = press(&n, MENU_KEY_UP);
    CHECK(fx.kind == MENU_FX_MOVED, "UP moves");
    CHECK(menu_selected(&n) == 8, "UP from the first row wraps to the last (got %u)",
          menu_selected(&n));
    CHECK(menu_scroll(&n) == 2, "the window shows the last 7 rows (top %u)", menu_scroll(&n));
    fx = press(&n, MENU_KEY_DOWN);
    CHECK(menu_selected(&n) == 0 && menu_scroll(&n) == 0,
          "DOWN from the last row wraps to the first and unscrolls");

    /* Walk all the way down and back up: the selection is always visible and
     * the window never runs past the end. */
    for (int i = 0; i < 20; i++) {
        press(&n, MENU_KEY_DOWN);
        CHECK(menu_row_visible(menu_selected(&n), menu_scroll(&n)),
              "selection %u outside window at %u", menu_selected(&n), menu_scroll(&n));
        CHECK(menu_scroll(&n) <= 9 - MENU_VISIBLE_ROWS, "scrolled past the end");
    }
    for (int i = 0; i < 20; i++) {
        press(&n, MENU_KEY_UP);
        CHECK(menu_row_visible(menu_selected(&n), menu_scroll(&n)),
              "selection %u outside window at %u (up)", menu_selected(&n), menu_scroll(&n));
    }

    /* Scrolling down one at a time moves the window by exactly one row. */
    menu_open(&n, &root_page);
    goto_row(&n, 6);
    CHECK(menu_scroll(&n) == 0, "row 6 fits without scrolling");
    press(&n, MENU_KEY_DOWN);
    CHECK(menu_selected(&n) == 7 && menu_scroll(&n) == 1, "row 7 scrolls by one");
}

static void test_enum_left_right(void)
{
    menu_nav_t n;
    menu_open(&n, &root_page);
    app_mode = 0;

    menu_fx_t fx = press(&n, MENU_KEY_RIGHT);
    CHECK(fx.kind == MENU_FX_VALUE && fx.id == ID_MODE && fx.value == 1,
          "RIGHT on an enum steps 0 -> 1 (kind %d value %u)", fx.kind, fx.value);
    CHECK(app_mode == 1, "the caller applied it");

    fx = press(&n, MENU_KEY_RIGHT);
    CHECK(fx.kind == MENU_FX_VALUE && fx.value == 0,
          "RIGHT steps over the unavailable value 2 and wraps to 0 (got %u)", fx.value);
    fx = press(&n, MENU_KEY_LEFT);
    CHECK(fx.kind == MENU_FX_VALUE && fx.value == 1,
          "LEFT from 0 wraps backwards over value 2 to 1 (got %u)", fx.value);
    fx = press(&n, MENU_KEY_OK);
    CHECK(fx.kind == MENU_FX_VALUE && fx.value == 0, "OK on an enum steps forward");
    CHECK(menu_selected(&n) == R_MODE && menu_is_open(&n), "enum changes do not navigate");

    /* Clamp. */
    goto_row(&n, R_LEVEL);
    app_level = 4;
    fx = press(&n, MENU_KEY_RIGHT);
    CHECK(fx.kind == MENU_FX_NONE, "a clamped enum at its last value does nothing");
    CHECK(app_level == 4, "and changes nothing");
    fx = press(&n, MENU_KEY_LEFT);
    CHECK(fx.kind == MENU_FX_VALUE && fx.value == 3, "clamped enum steps down");
    app_level = 0;
    fx = press(&n, MENU_KEY_LEFT);
    CHECK(fx.kind == MENU_FX_NONE, "a clamped enum at 0 does not wrap");

    /* No other option available: refused with the option's reason. */
    goto_row(&n, R_LONELY);
    fx = press(&n, MENU_KEY_RIGHT);
    CHECK(fx.kind == MENU_FX_REFUSED && fx.reason != NULL &&
          strcmp(fx.reason, "only one option here") == 0,
          "an enum with nothing else selectable is refused with the reason");

    /* LEFT/RIGHT mean nothing on other row kinds. */
    goto_row(&n, R_ACT);
    CHECK(press(&n, MENU_KEY_LEFT).kind == MENU_FX_NONE, "LEFT on an action is a no-op");
    CHECK(press(&n, MENU_KEY_RIGHT).kind == MENU_FX_NONE, "RIGHT on an action is a no-op");
    goto_row(&n, R_INFO);
    CHECK(press(&n, MENU_KEY_OK).kind == MENU_FX_NONE, "OK on an info row is a no-op");
}

static void test_confirm(void)
{
    menu_nav_t n;
    menu_open(&n, &root_page);
    goto_row(&n, R_CONF);

    menu_fx_t fx = press(&n, MENU_KEY_OK);
    CHECK(fx.kind == MENU_FX_ARMED && fx.id == ID_CONF, "first OK arms");
    CHECK(menu_is_armed(&n), "the row reads as armed");
    fx = press(&n, MENU_KEY_OK);
    CHECK(fx.kind == MENU_FX_ACTION && fx.id == ID_CONF, "second OK runs it");
    CHECK(!menu_is_armed(&n), "and disarms");

    /* MENU cancels, and only cancels: still open, same level, same row. */
    press(&n, MENU_KEY_OK);
    fx = press(&n, MENU_KEY_MENU);
    CHECK(fx.kind == MENU_FX_CANCELLED, "MENU cancels a pending confirmation");
    CHECK(menu_is_open(&n) && menu_selected(&n) == R_CONF, "cancel does not close or move");
    fx = press(&n, MENU_KEY_OK);
    CHECK(fx.kind == MENU_FX_ARMED, "after a cancel, OK arms again (not runs)");

    /* Any other key cancels without doing its own job. */
    fx = press(&n, MENU_KEY_DOWN);
    CHECK(fx.kind == MENU_FX_CANCELLED && menu_selected(&n) == R_CONF,
          "DOWN while armed cancels and does not move");
    press(&n, MENU_KEY_OK);
    fx = press(&n, MENU_KEY_RIGHT);
    CHECK(fx.kind == MENU_FX_CANCELLED, "RIGHT while armed cancels");
    fx = press(&n, MENU_KEY_OK);
    CHECK(fx.kind == MENU_FX_ARMED, "...so the next OK is a first OK again");
    press(&n, MENU_KEY_MENU);

    /* A non-menu key (SELECT, CH1, ...) cancels too, and otherwise is inert. */
    press(&n, MENU_KEY_OK);
    fx = press(&n, MENU_KEY_OTHER);
    CHECK(fx.kind == MENU_FX_CANCELLED && !menu_is_armed(&n) && menu_selected(&n) == R_CONF,
          "OTHER while armed cancels, clears the arm, does not move");
    fx = press(&n, MENU_KEY_OK);
    CHECK(fx.kind == MENU_FX_ARMED, "after OTHER the next OK is a first OK again");
    press(&n, MENU_KEY_MENU);
    const uint8_t depth = n.depth, sel = menu_selected(&n);
    fx = press(&n, MENU_KEY_OTHER);
    CHECK(fx.kind == MENU_FX_NONE && menu_is_open(&n) && n.depth == depth &&
          menu_selected(&n) == sel && !menu_is_armed(&n),
          "OTHER with nothing armed changes nothing");
}

/* ── The DEMO overlay rows (Display > Persistence / Math) ───────────────
 * A two-row page whose option_disabled is the device's own rule
 * (scope_view_pool.h scope_overlay_refusal), under a settable state. */
enum { ID_PERSIST = 40, ID_MATH = 41 };
static const menu_row_t overlay_rows[] = {
    { "Persistence", MENU_ROW_ENUM, ID_PERSIST, 0, NULL, NULL },
    { "Math",        MENU_ROW_ENUM, ID_MATH,    0, NULL, NULL },
};
static const menu_page_t overlay_page = { "Display", overlay_rows, 2 };
static uint8_t ov_value[2];          /* Persistence 0/1, Math 0..4 (0 = Off) */
static bool    ov_live;
static uint8_t ov_view;
static int     ov_old_rule;          /* 1 = the rule before the review */

static uint8_t ov_count(uint8_t id) { return id == ID_PERSIST ? 2u : 5u; }
static uint8_t ov_get(uint8_t id)   { return ov_value[id - ID_PERSIST]; }
static const char *ov_option_disabled(uint8_t id, uint8_t v)
{
    if (ov_old_rule)                 /* no live gate, no view gate */
        return NULL;
    return scope_overlay_refusal(id == ID_PERSIST, v, ov_live, ov_view);
}
static const menu_ops_t ov_ops = { NULL, ov_count, ov_get, ov_option_disabled };

/* Feed `k` to the row `row` and apply a VALUE the way menu_tree.c does. */
static menu_fx_t ov_press(uint8_t row, menu_key_t k)
{
    menu_nav_t n;
    menu_open(&n, &overlay_page);
    n.sel[0] = row;
    menu_fx_t fx = menu_input(&n, &ov_ops, k);
    if (fx.kind == MENU_FX_VALUE) ov_value[fx.id - ID_PERSIST] = fx.value;
    return fx;
}

/* Can an overlay row be switched ON over a live trace, or persistence
 * outside the time view? Returns how many such switches went through. */
static int overlay_rule_breaches(void)
{
    int bad = 0;
    for (uint8_t row = 0; row < 2; row++) {
        ov_value[0] = ov_value[1] = 0;
        ov_live = true;  ov_view = SVP_VIEW_TIME;
        ov_press(row, MENU_KEY_RIGHT);
        ov_press(row, MENU_KEY_LEFT);
        ov_press(row, MENU_KEY_OK);
        if (ov_value[row] != 0) bad++;
    }
    ov_value[0] = 0;
    ov_live = false;
    for (uint8_t v = 1; v < SVP_VIEW_COUNT; v++) {
        ov_view = v;
        ov_press(0, MENU_KEY_RIGHT);
        if (ov_value[0] != 0) { bad++; ov_value[0] = 0; }
    }
    return bad;
}

static void test_demo_overlay_rows(void)
{
    ov_old_rule = 0;
    CHECK(overlay_rule_breaches() == 0, "an overlay went ON over live capture or outside TIME");

    /* The refusal names its reason (the footer shows it: ui_menu_refusal). */
    ov_value[0] = ov_value[1] = 0;
    ov_live = true;  ov_view = SVP_VIEW_TIME;
    menu_fx_t fx = ov_press(1, MENU_KEY_RIGHT);
    CHECK(fx.kind == MENU_FX_REFUSED && fx.reason != NULL && strstr(fx.reason, "DEMO"),
          "Math ON over a live trace must be refused with the DEMO reason");
    ov_live = false;  ov_view = SVP_VIEW_FFT;
    fx = ov_press(0, MENU_KEY_RIGHT);
    CHECK(fx.kind == MENU_FX_REFUSED && fx.reason != NULL && strstr(fx.reason, "Time view"),
          "Persistence ON in a spectrum view must be refused with the view reason");

    /* OFF is always reachable: math restored ON from flash, capture live. */
    ov_live = true;  ov_view = SVP_VIEW_XY;
    for (uint8_t start = 1; start < 5; start++) {
        ov_value[1] = start;
        ov_press(1, MENU_KEY_RIGHT);
        CHECK(ov_value[1] == 0, "Math %u -> RIGHT over live capture must land on Off", start);
        ov_value[1] = start;
        ov_press(1, MENU_KEY_LEFT);
        CHECK(ov_value[1] == 0, "Math %u -> LEFT over live capture must land on Off", start);
    }
    ov_value[0] = 1;
    ov_press(0, MENU_KEY_OK);
    CHECK(ov_value[0] == 0, "Persistence ON -> OK must reach Off in any state");

    /* Not live, time view: both work as plain ENUM rows. */
    ov_live = false;  ov_view = SVP_VIEW_TIME;
    ov_value[0] = ov_value[1] = 0;
    ov_press(0, MENU_KEY_RIGHT);
    ov_press(1, MENU_KEY_RIGHT);
    CHECK(ov_value[0] == 1 && ov_value[1] == 1, "with no capture, in TIME, both can go ON");

    /* NEGATIVE CONTROL: the rule before the review lets them through. */
    ov_old_rule = 1;
    CHECK(overlay_rule_breaches() > 0, "negative control: the ungated rule must be caught");
    ov_old_rule = 0;
}

/* The caller this replaced: menu_tree.c dropped every button that is not a
 * menu key BEFORE the navigator (`default: return UI_MENU_NO_REDRAW`). */
static int old_caller_feeds(button_id_t b, menu_key_t *k)
{
    const menu_key_t m = menu_key_for_button(b);
    if (m == MENU_KEY_OTHER) return 0;          /* dropped */
    *k = m;
    return 1;
}

static int new_caller_feeds(button_id_t b, menu_key_t *k)
{
    *k = menu_key_for_button(b);
    return 1;
}

/* The reviewer's repro on a confirm row: OK (arm), <b>, OK. Returns 1 if the
 * action ran — i.e. <b> did NOT cancel. */
static int action_runs_after(int (*feed)(button_id_t, menu_key_t *), button_id_t b)
{
    menu_nav_t n;
    menu_open(&n, &root_page);
    goto_row(&n, R_CONF);
    press(&n, MENU_KEY_OK);
    menu_key_t k;
    if (feed(b, &k)) press(&n, k);
    return press(&n, MENU_KEY_OK).kind == MENU_FX_ACTION;
}

static void test_button_map_is_total(void)
{
    static const struct { button_id_t b; menu_key_t k; } menu_buttons[] = {
        { BTN_UP, MENU_KEY_UP }, { BTN_DOWN, MENU_KEY_DOWN }, { BTN_LEFT, MENU_KEY_LEFT },
        { BTN_RIGHT, MENU_KEY_RIGHT }, { BTN_OK, MENU_KEY_OK }, { BTN_MENU, MENU_KEY_MENU },
    };
    for (unsigned i = 0; i < sizeof menu_buttons / sizeof menu_buttons[0]; i++)
        CHECK(menu_key_for_button(menu_buttons[i].b) == menu_buttons[i].k,
              "button %d maps to the wrong menu key", (int)menu_buttons[i].b);

    /* Every other button (POWER never reaches the menu: input_handler.c). */
    static const button_id_t others[] = { BTN_CH1, BTN_CH2, BTN_MOVE, BTN_SELECT,
                                          BTN_TRIGGER, BTN_PRM, BTN_AUTO, BTN_SAVE };
    int old_runs = 0;
    for (unsigned i = 0; i < sizeof others / sizeof others[0]; i++) {
        CHECK(menu_key_for_button(others[i]) == MENU_KEY_OTHER,
              "button %d must reach the navigator as OTHER", (int)others[i]);
        CHECK(!action_runs_after(new_caller_feeds, others[i]),
              "OK, button %d, OK ran the confirmed action", (int)others[i]);
        old_runs += action_runs_after(old_caller_feeds, others[i]);
    }
    /* NEGATIVE CONTROL: the old caller lets every one of them through. */
    CHECK(old_runs == (int)(sizeof others / sizeof others[0]),
          "negative control: the old caller must let OK, <non-menu key>, OK run "
          "(caught %d of %u)", old_runs, (unsigned)(sizeof others / sizeof others[0]));
}

static void test_disabled_rows(void)
{
    menu_nav_t n;
    menu_open(&n, &root_page);

    goto_row(&n, R_DIS_ACT);
    CHECK(menu_selected(&n) == R_DIS_ACT, "a disabled row can be selected (to read why)");
    menu_fx_t fx = press(&n, MENU_KEY_OK);
    CHECK(fx.kind == MENU_FX_REFUSED && fx.reason && strcmp(fx.reason, "not in this build") == 0,
          "OK on a disabled action is refused with its reason");

    goto_row(&n, R_DIS_ENUM);
    fx = press(&n, MENU_KEY_RIGHT);
    CHECK(fx.kind == MENU_FX_REFUSED && fx.reason && strcmp(fx.reason, "pending hardware") == 0,
          "RIGHT on a disabled enum is refused");
    fx = press(&n, MENU_KEY_LEFT);
    CHECK(fx.kind == MENU_FX_REFUSED, "LEFT on a disabled enum is refused");
    fx = press(&n, MENU_KEY_OK);
    CHECK(fx.kind == MENU_FX_REFUSED, "OK on a disabled enum is refused");
    CHECK(press(&n, MENU_KEY_DOWN).kind == MENU_FX_MOVED, "but you can move off it");
}

static void test_submenu_and_back(void)
{
    menu_nav_t n;
    menu_open(&n, &root_page);
    goto_row(&n, R_SUB);

    menu_fx_t fx = press(&n, MENU_KEY_OK);
    CHECK(fx.kind == MENU_FX_ENTER, "OK opens a submenu");
    CHECK(menu_current_page(&n) == &long_page && menu_selected(&n) == 0,
          "entered at its first row");
    CHECK(menu_page_at(&n, 0) == &root_page, "breadcrumb level 0 is the root");
    CHECK(!menu_at_floor(&n), "a submenu opened from the root is above the floor");

    press(&n, MENU_KEY_UP);                     /* wrap inside the child */
    CHECK(menu_selected(&n) == 8 && menu_scroll(&n) == 2, "child scrolls on its own");

    fx = press(&n, MENU_KEY_MENU);
    CHECK(fx.kind == MENU_FX_BACK, "MENU in a submenu goes back");
    CHECK(menu_current_page(&n) == &root_page && menu_selected(&n) == R_SUB,
          "back on the row we came from");
    CHECK(menu_is_open(&n), "back does not close");

    fx = press(&n, MENU_KEY_RIGHT);
    CHECK(fx.kind == MENU_FX_ENTER, "RIGHT also opens a submenu");
    CHECK(menu_selected(&n) == 0 && menu_scroll(&n) == 0,
          "re-entering starts at the top again");
    press(&n, MENU_KEY_MENU);
    fx = press(&n, MENU_KEY_MENU);
    CHECK(fx.kind == MENU_FX_CLOSE, "two MENUs from a submenu close");
}

static void test_open_at_shortcut(void)
{
    menu_nav_t n;
    menu_open_at(&n, &root_page, R_SUB);
    CHECK(menu_is_open(&n) && menu_current_page(&n) == &long_page,
          "open_at lands in the submenu");
    CHECK(menu_page_at(&n, 0) == &root_page, "with the full path for the breadcrumb");
    CHECK(menu_at_floor(&n), "the shortcut's submenu is the floor");
    menu_fx_t fx = press(&n, MENU_KEY_MENU);
    CHECK(fx.kind == MENU_FX_CLOSE, "MENU in a shortcut submenu closes in one press");

    /* A row that is not a submenu falls back to the root. */
    menu_open_at(&n, &root_page, R_ACT);
    CHECK(menu_current_page(&n) == &root_page && menu_at_floor(&n),
          "open_at on a non-submenu row opens the root");
    menu_open_at(&n, &root_page, 200);
    CHECK(menu_current_page(&n) == &root_page, "open_at out of range opens the root");
}

/* ═══════════════════════════════════════════════════════════════════
 * Negative controls
 * ═══════════════════════════════════════════════════════════════════ */

/* The visibility property, as a checker that can be pointed at anything. */
static int count_invisible_selections(uint8_t rows, uint8_t (*scroll_for)(uint8_t sel))
{
    int bad = 0;
    for (uint8_t sel = 0; sel < rows; sel++)
        if (!menu_row_visible(sel, scroll_for(sel)))
            bad++;
    return bad;
}

/* Transcribed from the menu this replaced: draw_settings_osc() passed a
 * scroll offset of 0 for its 8 rows (settings_ui.c before 2026-10-02). */
static uint8_t old_osc_submenu_scroll(uint8_t sel) { (void)sel; return 0; }

/* The real navigator's window for selection `sel` on a 9-row page. */
static uint8_t real_scroll(uint8_t sel)
{
    menu_nav_t n;
    menu_open(&n, &root_page);
    goto_row(&n, sel);
    return menu_scroll(&n);
}

static void test_negative_controls(void)
{
    /* Must flag the old "Trigger Edge" row (index 7 of 8) as invisible. */
    int bad_old = count_invisible_selections(8, old_osc_submenu_scroll);
    CHECK(bad_old == 1, "negative control: the old pinned-scroll submenu must hide "
          "exactly its 8th row (checker found %d)", bad_old);

    /* And must pass the real navigator on every row. */
    int bad_real = count_invisible_selections(9, real_scroll);
    CHECK(bad_real == 0, "real navigator hides %d selection(s)", bad_real);

    /* A navigator whose window never follows the selection is caught too:
     * reuse the real one but freeze `top` after every move. */
    menu_nav_t n;
    menu_open(&n, &root_page);
    int caught = 0;
    for (int i = 0; i < 9; i++) {
        menu_input(&n, &ops, MENU_KEY_DOWN);
        n.top[n.depth] = 0;                       /* the injected bug */
        if (!menu_row_visible(menu_selected(&n), menu_scroll(&n)))
            caught++;
    }
    CHECK(caught > 0, "negative control: a frozen window must be detected");
}


/* ═══════════════════════════════════════════════════════════════════
 * Binding A (2026-10-05): the System rows that reach hardware --
 * menu_values.c, the code menu_tree.c runs for Sound / Brightness /
 * Auto power-off / Reset settings / Battery.
 * ═══════════════════════════════════════════════════════════════════ */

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

/* Does "label  < value >" fit a menu row (settings_ui.c draw_row)? */
static int row_fits(const char *label, const char *value)
{
    char shown[48];
    snprintf(shown, sizeof shown, "< %s >", value);
    return width_px(label, &font_medium) + 8u + width_px(shown, &font_medium)
           <= MENU_ROW_TEXT_MAX_PX;
}

/* One System row driven through the REAL navigator, with the device's row
 * flags and ops that read/write the leaf's own state through menu_values.c
 * exactly as menu_tree.c's ops_get / apply_value do. */
enum { ID_BRIGHT = 60, ID_AUTOOFF };
static const menu_row_t sys_test_rows[] = {
    { "Brightness",     MENU_ROW_ENUM, ID_BRIGHT,  MENU_SYS_BRIGHT_FLAGS,  NULL, NULL },
    { "Auto power-off", MENU_ROW_ENUM, ID_AUTOOFF, MENU_SYS_AUTOOFF_FLAGS, NULL, NULL },
};
static const menu_page_t sys_test_page = { "System", sys_test_rows, 2 };

static uint8_t sys_count(uint8_t id)
{
    return (id == ID_BRIGHT) ? SOUND_LIGHT_BRIGHTNESS_LEVELS : AUTO_SHUTDOWN_OPTION_COUNT;
}
static uint8_t sys_get(uint8_t id)
{
    return (id == ID_BRIGHT) ? menu_bright_index(sound_light_get_brightness())
                             : menu_autooff_index(auto_shutdown_get_minutes());
}
static const menu_ops_t sys_ops = { NULL, sys_count, sys_get, NULL };

static void sys_press(menu_nav_t *n, menu_key_t k)
{
    menu_fx_t fx = menu_input(n, &sys_ops, k);
    if (fx.kind != MENU_FX_VALUE) return;
    if (fx.id == ID_BRIGHT)  (void)sound_light_set_brightness(menu_bright_percent(fx.value));
    if (fx.id == ID_AUTOOFF) (void)auto_shutdown_set_minutes(menu_autooff_minutes(fx.value));
}

/* The row must step exactly as the leaf's own step function does (clamp vs
 * wrap) from every value, both directions. Returns the mismatches. */
static int sys_row_mismatches(const menu_page_t *pg)
{
    int bad = 0;
    for (int dir = -1; dir <= 1; dir += 2) {
        for (uint8_t i = 0; i < SOUND_LIGHT_BRIGHTNESS_LEVELS; i++) {
            menu_nav_t n;
            menu_open(&n, pg);
            (void)sound_light_set_brightness(sound_light_brightness_level(i));
            const uint8_t want = sound_light_step_brightness(dir);   /* leaf's rule */
            (void)sound_light_set_brightness(sound_light_brightness_level(i));
            sys_press(&n, dir > 0 ? MENU_KEY_RIGHT : MENU_KEY_LEFT);
            if (sound_light_get_brightness() != want) bad++;
        }
        for (uint8_t i = 0; i < AUTO_SHUTDOWN_OPTION_COUNT; i++) {
            menu_nav_t n;
            menu_open(&n, pg);
            menu_input(&n, &sys_ops, MENU_KEY_DOWN);                 /* row 1 */
            (void)auto_shutdown_set_minutes(auto_shutdown_option(i));
            const uint8_t want = auto_shutdown_step(dir);
            (void)auto_shutdown_set_minutes(auto_shutdown_option(i));
            sys_press(&n, dir > 0 ? MENU_KEY_RIGHT : MENU_KEY_LEFT);
            if (auto_shutdown_get_minutes() != want) bad++;
        }
    }
    return bad;
}

static void test_system_rows(void)
{
    /* Index <-> value round trip over every option, labels from the leaf. */
    for (uint8_t i = 0; i < AUTO_SHUTDOWN_OPTION_COUNT; i++) {
        CHECK(menu_autooff_index(menu_autooff_minutes(i)) == i, "auto-off option %u round trip", i);
        CHECK(strcmp(menu_autooff_label(i), auto_shutdown_label(auto_shutdown_option(i))) == 0,
              "auto-off label %u", i);
        CHECK(row_fits("Auto power-off", menu_autooff_label(i)), "auto-off row %u too wide", i);
    }
    /* The options the proposal names, in order. */
    static const uint8_t want_min[] = { 0, 5, 15, 30, 60 };
    CHECK(AUTO_SHUTDOWN_OPTION_COUNT == 5u, "five auto-off options");
    for (uint8_t i = 0; i < 5u; i++)
        CHECK(menu_autooff_minutes(i) == want_min[i], "auto-off option %u is %u min", i, want_min[i]);
    for (uint8_t i = 0; i < SOUND_LIGHT_BRIGHTNESS_LEVELS; i++) {
        CHECK(menu_bright_index(menu_bright_percent(i)) == i, "brightness level %u round trip", i);
        CHECK(menu_bright_percent(i) == (uint8_t)(25u * (i + 1u)), "brightness level %u is %u%%",
              i, 25u * (i + 1u));
        CHECK(strcmp(menu_bright_label(i), sound_light_brightness_label(sound_light_brightness_level(i))) == 0,
              "brightness label %u", i);
    }
    /* A stored value that is no option reads as the leaf reads it: auto-off
     * Off (never another timeout), brightness 100 % (never dimmer). 80 / 30
     * is what every pre-2026-10-02 record holds. */
    CHECK(menu_autooff_index(7u) == 0u && menu_autooff_index(255u) == 0u,
          "unknown auto-off minutes must read as Off");
    CHECK(strcmp(menu_autooff_label(menu_autooff_index(7u)), "Off") == 0, "unknown auto-off label");
    CHECK(menu_bright_percent(menu_bright_index(80u)) == 100u, "brightness 80 must read as 100%%");
    CHECK(menu_bright_percent(menu_bright_index(0u)) == 100u, "brightness 0 must read as 100%%");

    /* Through the navigator, with the device's flags. */
    CHECK(sys_row_mismatches(&sys_test_page) == 0,
          "Brightness / Auto power-off rows step differently from the leaves");

    /* NEGATIVE CONTROL: the same rows with the flags swapped (Brightness
     * wrapping 100 % -> 25 %, auto-off stopping at 60) must be caught. */
    static const menu_row_t swapped_rows[] = {
        { "Brightness",     MENU_ROW_ENUM, ID_BRIGHT,  MENU_SYS_AUTOOFF_FLAGS, NULL, NULL },
        { "Auto power-off", MENU_ROW_ENUM, ID_AUTOOFF, MENU_SYS_BRIGHT_FLAGS,  NULL, NULL },
    };
    static const menu_page_t swapped_page = { "System", swapped_rows, 2 };
    CHECK(sys_row_mismatches(&swapped_page) >= 2,
          "negative control: swapped clamp/wrap flags must be detected");

    /* The auto-off note says what holds it (the task's wording). */
    CHECK(strstr(menu_note(MENU_NOTE_AUTOOFF), "Held while on USB or charging") != NULL,
          "auto-off note: \"%s\"", menu_note(MENU_NOTE_AUTOOFF));

    (void)sound_light_set_brightness(100u);
    (void)auto_shutdown_set_minutes(0u);
}

static void test_reset_footer(void)
{
    const settings_reset_result_t all[] = {
        SETTINGS_RESET_OK, SETTINGS_RESET_NO_STORAGE,
        SETTINGS_RESET_WRITES_DISABLED, SETTINGS_RESET_ERASE_FAILED,
    };
    for (unsigned i = 0; i < 4; i++) {
        const char *t = menu_reset_footer(all[i]);
        CHECK(t != NULL && t[0] != '\0', "result %u has no footer", i);
        for (unsigned j = 0; j < i; j++)
            CHECK(strcmp(t, menu_reset_footer(all[j])) != 0,
                  "results %u and %u read the same: \"%s\"", i, j, t);
    }
    CHECK(strstr(menu_reset_footer(SETTINGS_RESET_OK), "NOT") == NULL &&
          strstr(menu_reset_footer(SETTINGS_RESET_OK), "FAIL") == NULL, "OK must not read as a failure");
    CHECK(strstr(menu_reset_footer(SETTINGS_RESET_ERASE_FAILED), "FAILED") != NULL &&
          strstr(menu_reset_footer(SETTINGS_RESET_ERASE_FAILED), "kept") != NULL,
          "erase failure must say it failed and the settings were kept");
    CHECK(strstr(menu_reset_footer(SETTINGS_RESET_NO_STORAGE), "NOT saved") != NULL &&
          strstr(menu_reset_footer(SETTINGS_RESET_WRITES_DISABLED), "NOT saved") != NULL,
          "defaults that cannot persist must say NOT saved");
    CHECK(menu_reset_footer((settings_reset_result_t)99) != NULL, "unknown result");
}

/* The pre-binding battery row, transcribed, for the negative control: on USB
 * it printed the charger rail as if it were the cell ("CHG  4.98V"). */
static const char *old_battery_value(uint16_t mv, bool chg, uint8_t pct, char *buf, size_t n)
{
    if (mv == 0u) return "no reading yet";
    if (chg) snprintf(buf, n, "CHG  %u.%02uV", mv / 1000u, (mv % 1000u) / 10u);
    else     snprintf(buf, n, "%u%%  %u.%02uV", (unsigned)pct, mv / 1000u, (mv % 1000u) / 10u);
    return buf;
}

/* A battery formatter claims a cell voltage on USB when its text has a
 * "V" reading in it. Counted over a sweep; 0 is the requirement. */
static int usb_volt_claims(const char *(*fn)(uint16_t, bool, uint8_t, char *, size_t))
{
    int bad = 0;
    char buf[24];
    for (uint32_t mv = 0; mv <= 5500u; mv += 37u) {
        const char *t = fn((uint16_t)mv, true, 100u, buf, sizeof buf);
        if (strchr(t, 'V') != NULL) bad++;
    }
    return bad;
}

static void test_battery_row(void)
{
    char buf[24];
    CHECK(strcmp(menu_battery_value(0u, false, 0u, buf, sizeof buf), "no reading yet") == 0,
          "no reading yet");
    CHECK(strcmp(menu_battery_value(3950u, false, 87u, buf, sizeof buf), "87%  3.95V") == 0,
          "on battery: \"%s\"", buf);
    CHECK(strcmp(menu_battery_value(4205u, false, 100u, buf, sizeof buf), "100%  4.20V") == 0,
          "truncated volts: \"%s\"", buf);
    CHECK(strcmp(menu_battery_value(3009u, false, 3u, buf, sizeof buf), "3%  3.00V") == 0,
          "leading zero in the centivolts: \"%s\"", buf);
    /* On USB: never a voltage, whatever the ADC said; even before any cell
     * sample (mv 0) it is the USB text, not "no reading yet". */
    CHECK(strcmp(menu_battery_value(4980u, true, 100u, buf, sizeof buf), "on USB: not measured") == 0,
          "on USB");
    CHECK(strcmp(menu_battery_value(0u, true, 0u, buf, sizeof buf), "on USB: not measured") == 0,
          "on USB before a cell sample");
    CHECK(usb_volt_claims(menu_battery_value) == 0, "a USB battery text claims volts");
    CHECK(usb_volt_claims(old_battery_value) > 0,
          "negative control: the old \"CHG 4.98V\" row must be caught");
    CHECK(menu_battery_note(true) != NULL &&
          strcmp(menu_battery_note(true), "Unplug USB to read the cell") == 0, "USB note");
    CHECK(menu_battery_note(false) == NULL, "no note on battery");
    /* Widths: the widest values in the row. The row is INFO (never "< >"),
     * but the check is the stricter one. */
    CHECK(row_fits("Battery", menu_battery_value(4980u, true, 100u, buf, sizeof buf)), "USB text width");
    CHECK(row_fits("Battery", menu_battery_value(4299u, false, 100u, buf, sizeof buf)), "100%% width");
}

/* Mode row: every mode is offered (the generator drives DAC2 now). */
static const char *old_mode_refusal(uint8_t mode)      /* pre-binding warm builds */
{
    return (mode == 2u) ? "Signal gen: not in this build" : NULL;
}

static int modes_refused(const char *(*fn)(uint8_t))
{
    int n = 0;
    for (uint8_t m = 0; m < MENU_MODE_COUNT; m++)
        if (fn(m) != NULL) n++;
    return n;
}

enum { ID_MODE_DEV = 70 };
static uint8_t dev_mode;
static uint8_t mode_cnt(uint8_t id) { (void)id; return MENU_MODE_COUNT; }
static uint8_t mode_get(uint8_t id) { (void)id; return dev_mode; }
static const char *mode_opt(uint8_t id, uint8_t v) { (void)id; return menu_mode_option_refusal(v); }
static const menu_ops_t mode_ops = { NULL, mode_cnt, mode_get, mode_opt };

static void test_mode_row(void)
{
    CHECK(MENU_MODE_COUNT == 3u, "three modes");
    CHECK(modes_refused(menu_mode_option_refusal) == 0, "a mode is refused");
    CHECK(menu_mode_option_refusal(3u) != NULL && menu_mode_option_refusal(255u) != NULL,
          "out-of-range mode values are refused");
    CHECK(modes_refused(old_mode_refusal) == 1,
          "negative control: the old Signal gen refusal must be caught");

    /* Through the navigator with the device's option check: from Scope,
     * RIGHT twice lands on Signal gen (it used to be skipped back to Scope). */
    static const menu_row_t mrows[] = {
        { "Mode", MENU_ROW_ENUM, ID_MODE_DEV, 0, NULL, NULL },
    };
    static const menu_page_t mpage = { "Menu", mrows, 1 };
    menu_nav_t n;
    menu_open(&n, &mpage);
    dev_mode = 0;
    for (int i = 0; i < 2; i++) {
        menu_fx_t fx = menu_input(&n, &mode_ops, MENU_KEY_RIGHT);
        if (fx.kind == MENU_FX_VALUE) dev_mode = fx.value;
    }
    CHECK(dev_mode == 2u, "RIGHT twice from Scope reaches Signal gen (got %u)", dev_mode);
}


/* "Teach from trace" greyed: broken = the rule before the review, which
 * only knew about a teach already running. */
static const char *teach_disabled_ignoring_mode(uint8_t return_mode, mask_pf_state_t st,
                                                bool stopped)
{
    (void)return_mode;
    if (st == MASK_PF_TEACHING) return menu_note(MENU_NOTE_MASK_TEACHING);
    return stopped ? "STOP: teaching needs RUN (OK)" : NULL;
}

/* UX piece 6: STOP holds the acquisition loop, so a teach started in STOP
 * would never get a record. Negative control for that rule. */
static const char *teach_disabled_ignoring_stop(uint8_t return_mode, mask_pf_state_t st,
                                                bool stopped)
{
    (void)stopped;
    return menu_mask_teach_disabled(return_mode, st, false);
}

static int teach_disabled_misses(const char *(*fn)(uint8_t, mask_pf_state_t, bool))
{
    int bad = 0;
    const mask_pf_state_t sts[] = { MASK_PF_EMPTY, MASK_PF_TEACHING, MASK_PF_READY };
    for (uint8_t mode = 0; mode < 4u; mode++) {          /* scope, meter, siggen, settings */
        for (unsigned i = 0; i < 3u; i++) {
          for (int stopped = 0; stopped < 2; stopped++) {
            const char *why = fn(mode, sts[i], stopped != 0);
            if (mode != 0u) {
                /* Off the scope: always greyed, and the reason says where. */
                if (why == NULL || strcmp(why, "Teach from the scope") != 0) bad++;
            } else if (sts[i] == MASK_PF_TEACHING) {
                if (why == NULL || strstr(why, "Teaching") == NULL) bad++;
            } else if (stopped) {
                /* Scope, stopped: greyed, and the reason says RUN. */
                if (why == NULL || strstr(why, "RUN") == NULL) bad++;
            } else if (why != NULL) {
                bad++;                                   /* scope, running, idle: usable */
            }
          }
        }
    }
    return bad;
}

/* Tools > Mask: the pure half of the rows (menu_values.c). */
static const char *teach_footer_ignoring_ack(bool acked, const char *refusal)
{
    (void)acked;                       /* the decorative order: claim, then ask */
    return refusal ? "Teach refused" : "Teaching: close the menu to watch it";
}

static int unacked_claims(const char *(*fn)(bool, const char *))
{
    /* A request the acquisition task never acknowledged must say NOT SET. */
    int bad = 0;
    const char *refs[] = { NULL, "trigger source is CH2; masks need a CH1 trigger" };
    for (unsigned i = 0; i < 2; i++) {
        const char *t = fn(false, refs[i]);
        if (t == NULL || strstr(t, "NOT SET") == NULL) bad++;
    }
    return bad;
}

static void test_mask_rows(void)
{
    char buf[32];
    /* Tolerance V: rungs of 2 counts 0..64, round trip, clamp, odd -> below. */
    CHECK(MENU_MASK_TOL_V_VALUES == 33u, "33 tol_v rungs");
    for (uint8_t i = 0; i < MENU_MASK_TOL_V_VALUES; i++)
        CHECK(menu_mask_tol_v_index(menu_mask_tol_v_counts(i)) == i, "tol_v rung %u round trip", i);
    CHECK(menu_mask_tol_v_counts(0) == 0u && menu_mask_tol_v_counts(32) == 64u, "tol_v ends");
    CHECK(menu_mask_tol_v_counts(200) == 64u && menu_mask_tol_v_index(255u) == 32u, "tol_v clamps");
    CHECK(menu_mask_tol_v_index(9u) == 4u, "odd tol_v indexes as the rung below");
    CHECK(menu_mask_tol_v_index(8u) == 4u, "default tol_v 8 is rung 4");
    /* Tolerance H: 0..MASK_PF_HMAX samples. */
    CHECK(MENU_MASK_TOL_H_VALUES == MASK_PF_HMAX + 1u, "tol_h rungs");
    CHECK(menu_mask_tol_h_index(2u) == 2u && menu_mask_tol_h_index(200u) == MASK_PF_HMAX,
          "tol_h index / clamp");
    CHECK(strcmp(menu_mask_tol_v_label(9u, buf, sizeof buf), "9 cnt") == 0,
          "the label prints the acknowledged number, not the rung");
    CHECK(strcmp(menu_mask_tol_h_label(3u, buf, sizeof buf), "3 smp") == 0, "tol_h label");
    CHECK(row_fits("Tolerance V", menu_mask_tol_v_label(64u, buf, sizeof buf)), "tol_v width");
    CHECK(row_fits("Tolerance H", menu_mask_tol_h_label(16u, buf, sizeof buf)), "tol_h width");

    /* Status. */
    CHECK(strcmp(menu_mask_status_value(MASK_PF_EMPTY, 0, 0, false, 0, buf, sizeof buf), "none") == 0,
          "empty");
    CHECK(strcmp(menu_mask_status_value(MASK_PF_TEACHING, 3, 8, false, 0, buf, sizeof buf),
                 "teach 3/8") == 0, "teaching: \"%s\"", buf);
    CHECK(strcmp(menu_mask_status_value(MASK_PF_READY, 8, 8, false, 0, buf, sizeof buf),
                 "ready  0 fail") == 0, "ready: \"%s\"", buf);
    CHECK(strcmp(menu_mask_status_value(MASK_PF_READY, 8, 8, true, 123456u, buf, sizeof buf),
                 "HELD  9999 fail") == 0, "held, bounded: \"%s\"", buf);
    CHECK(row_fits("Status", buf), "status width");

    /* Teach from trace: only when the menu returns into the scope. */
    CHECK(teach_disabled_misses(menu_mask_teach_disabled) == 0,
          "Teach greyed wrongly (%d cases)", teach_disabled_misses(menu_mask_teach_disabled));
    CHECK(teach_disabled_misses(teach_disabled_ignoring_mode) > 0,
          "negative control: a rule ignoring the return mode must be caught (%d)",
          teach_disabled_misses(teach_disabled_ignoring_mode));
    CHECK(teach_disabled_misses(teach_disabled_ignoring_stop) > 0,
          "negative control: a rule ignoring STOP must be caught (%d)",
          teach_disabled_misses(teach_disabled_ignoring_stop));
    CHECK(strcmp(menu_note(MENU_NOTE_MASK_NOT_SCOPE), "Teach from the scope") == 0,
          "the note is the reason");

    /* Footers: no ack is NOT SET, whatever else; refusals say what to do. */
    CHECK(unacked_claims(menu_mask_teach_footer) == 0, "an unacknowledged teach claims something");
    CHECK(unacked_claims(teach_footer_ignoring_ack) == 2,
          "negative control: a footer that claims before the ack must be caught");
    CHECK(strstr(menu_mask_teach_footer(true, NULL), "Teaching") != NULL, "teach started");
    CHECK(strstr(menu_mask_teach_footer(true, "trigger source is CH2; masks need a CH1 trigger"),
                 "Source CH1") != NULL, "CH2 refusal says what to set");
    CHECK(strstr(menu_mask_teach_footer(true, "out of heap for the mask (needs ~1.6 KB)"), "memory") != NULL,
          "heap refusal");
    CHECK(strstr(menu_mask_teach_footer(true, "no channel enabled"), "channel") != NULL,
          "channel refusal");
    CHECK(strstr(menu_mask_clear_footer(false, MASK_PF_READY), "NOT SET") != NULL, "clear no ack");
    CHECK(strcmp(menu_mask_clear_footer(true, MASK_PF_TEACHING), "Teach cancelled") == 0, "cancel");
    CHECK(strcmp(menu_mask_clear_footer(true, MASK_PF_READY), "Mask cleared") == 0, "cleared");
    CHECK(menu_mask_set_footer(true, true) == NULL && menu_mask_set_footer(true, false) == NULL,
          "an ack leaves the row to speak");
    CHECK(strstr(menu_mask_set_footer(false, true), "NOT SET") != NULL &&
          strstr(menu_mask_set_footer(false, false), "NOT SET") != NULL, "no ack: NOT SET");
}

/* Every literal fits the footer line (font_small); and the check can fail. */
static void test_value_texts_fit(void)
{
    const char *const *t;
    const unsigned n = menu_values_all_texts(&t);
    CHECK(n > 0u, "text table");
    for (unsigned i = 0; i < n; i++) {
        CHECK(t[i] != NULL, "text %u missing", i);
        if (t[i] == NULL) continue;
        CHECK(width_px(t[i], &font_small) <= MENU_FOOTER_MAX_PX,
              "\"%s\" is %u px, footer holds %u", t[i], width_px(t[i], &font_small),
              MENU_FOOTER_MAX_PX);
    }
    /* Menu > Display > Font / Icons (2026-10-05): every value, in the family
     * being measured (test_body runs once per family). */
    for (uint8_t f = 0; f < FONT_FAMILY_COUNT; f++)
        CHECK(row_fits("Font", font_family_name(f)), "Font row value \"%s\" does not fit",
              font_family_name(f));
    CHECK(row_fits("Icons", "Off") && row_fits("Icons", "On"), "Icons row values do not fit");
    CHECK(width_px("Defaults loaded, NOT saved: no storage, and this sentence runs on", &font_small)
          > MENU_FOOTER_MAX_PX, "negative control: an over-long footer must be rejected");
    CHECK(!row_fits("Auto power-off", "Off for ever and ever"),
          "negative control: an over-long row value must be rejected");
}

/* Body of the test, run once per font family (main below). */
static int test_body(void)
{
    test_open_close();
    test_wrap_and_scroll();
    test_enum_left_right();
    test_confirm();
    test_button_map_is_total();
    test_demo_overlay_rows();
    test_disabled_rows();
    test_submenu_and_back();
    test_open_at_shortcut();
    test_negative_controls();
    test_system_rows();
    test_reset_footer();
    test_battery_row();
    test_mode_row();
    test_mask_rows();
    test_value_texts_fit();

    if (failures == 0) {
        printf("test_menu: all %d checks passed\n", checks);
        return 0;
    }
    printf("test_menu: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
}

int main(void)
{
    return font_test_each_family(test_body);
}
