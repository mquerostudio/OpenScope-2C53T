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
 * Binding A (2026-10-02): the rows that reach hardware — menu_values.c,
 * the code menu_tree.c runs for Sound / Brightness / Auto power-off / Reset
 * settings / Coupling / 20 MHz limit.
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

static void sys_press(menu_nav_t *n, const menu_page_t *pg, menu_key_t k)
{
    (void)pg;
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
            sys_press(&n, pg, dir > 0 ? MENU_KEY_RIGHT : MENU_KEY_LEFT);
            if (sound_light_get_brightness() != want) bad++;
        }
        for (uint8_t i = 0; i < AUTO_SHUTDOWN_OPTION_COUNT; i++) {
            menu_nav_t n;
            menu_open(&n, pg);
            menu_input(&n, &sys_ops, MENU_KEY_DOWN);                 /* row 1 */
            (void)auto_shutdown_set_minutes(auto_shutdown_option(i));
            const uint8_t want = auto_shutdown_step(dir);
            (void)auto_shutdown_set_minutes(auto_shutdown_option(i));
            sys_press(&n, pg, dir > 0 ? MENU_KEY_RIGHT : MENU_KEY_LEFT);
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
    }
    for (uint8_t i = 0; i < SOUND_LIGHT_BRIGHTNESS_LEVELS; i++) {
        CHECK(menu_bright_index(menu_bright_percent(i)) == i, "brightness level %u round trip", i);
        CHECK(strcmp(menu_bright_label(i), sound_light_brightness_label(sound_light_brightness_level(i))) == 0,
              "brightness label %u", i);
    }
    /* A stored value that is no option reads as the leaf reads it: auto-off
     * Off (never another timeout), brightness 100 % (never dimmer). The 80 /
     * 30 pair is what every pre-2026-10-02 record holds. */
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

/* Mode row: every mode offered (the generator is real since siggen.md). */
static int modes_refused(const char *(*refusal)(uint8_t))
{
    int n = 0;
    for (uint8_t m = 0; m < MENU_MODE_COUNT; m++)
        if (refusal(m) != NULL) n++;
    return n;
}

/* The policy this replaced: warm-handoff builds refused the generator. */
static const char *old_mode_refusal(uint8_t m)
{
    return (m == 2u) ? "Signal gen: not in this build" : NULL;
}

static void test_mode_row(void)
{
    CHECK(modes_refused(menu_mode_option_refusal) == 0, "a mode is refused");
    CHECK(menu_mode_option_refusal(MENU_MODE_COUNT) != NULL, "out-of-range mode must be refused");
    CHECK(modes_refused(old_mode_refusal) == 1,
          "negative control: the old generator refusal must be caught");
    CHECK(strstr(menu_note(MENU_NOTE_MODE), "gen") == NULL,
          "the Mode note must not say the generator is missing");
}

/* frontend.md item 0, the label rule's own examples, plus the rest. */
static void test_coupling_value(void)
{
    static const struct {
        uint8_t ch; coupling_t req, in_force; const char *want;
    } tab[] = {
        { 1, COUPLING_DC,  COUPLING_DC,    "DC" },
        { 1, COUPLING_AC,  COUPLING_AC,    "AC" },
        { 2, COUPLING_AC,  COUPLING_AC,    "~AC" },      /* CH2 relay PROVISIONAL */
        { 2, COUPLING_DC,  COUPLING_DC,    "~DC" },
        { 1, COUPLING_GND, COUPLING_GND,   "GND sw" },
        { 2, COUPLING_GND, COUPLING_GND,   "GND sw" },
        { 1, COUPLING_AC,  COUPLING_DC,    "DC!" },      /* flag off: AC persisted, DC in force */
        { 1, COUPLING_GND, COUPLING_COUNT, "?no hw!" },  /* build that cannot drive */
        { 1, COUPLING_DC,  COUPLING_COUNT, "?no hw!" },  /* unknown is never "set" */
        { 2, COUPLING_DC,  COUPLING_AC,    "~AC!" },
    };
    char buf[16];
    for (unsigned i = 0; i < sizeof tab / sizeof tab[0]; i++) {
        const char *v = menu_coupling_value(tab[i].ch, tab[i].req, tab[i].in_force, buf, sizeof buf);
        CHECK(strcmp(v, tab[i].want) == 0, "CH%u req %d force %d: \"%s\", want \"%s\"",
              tab[i].ch, (int)tab[i].req, (int)tab[i].in_force, v, tab[i].want);
    }

    /* The property, over every combination: the label never names a coupling
     * that is not in force, and "!" appears exactly when the request differs. */
    int bad = 0;
    for (uint8_t ch = 1; ch <= 2; ch++)
        for (int r = 0; r < COUPLING_COUNT; r++)
            for (int f = 0; f <= COUPLING_COUNT; f++) {
                const char *v = menu_coupling_value(ch, (coupling_t)r, (coupling_t)f, buf, sizeof buf);
                const int bang = (strchr(v, '!') != NULL);
                if (bang != (r != f)) bad++;
                for (int c = 0; c < COUPLING_COUNT; c++)
                    if (c != f && strstr(v, coupling_labels[c]) != NULL) bad++;
            }
    CHECK(bad == 0, "%d coupling labels claim something not in force", bad);

    /* NEGATIVE CONTROL: the label as the 2026-08-15 trap drew it (the
     * request) must fail the same property. */
    int trap = 0;
    for (int r = 0; r < COUPLING_COUNT; r++)
        for (int f = 0; f <= COUPLING_COUNT; f++) {
            const char *v = coupling_labels[r];           /* the request */
            for (int c = 0; c < COUPLING_COUNT; c++)
                if (c != f && strstr(v, coupling_labels[c]) != NULL) trap++;
        }
    CHECK(trap > 0, "negative control: a request-drawn label must be caught");

    /* Notes: soft GND is said; the CH2 relay's tier is said; unknown is said. */
    CHECK(strstr(menu_coupling_note(1, COUPLING_GND, COUPLING_GND), "Software GND") != NULL,
          "GND note must say it is a software ground");
    CHECK(strstr(menu_coupling_note(2, COUPLING_AC, COUPLING_AC), "unverified") != NULL,
          "CH2 note must say its relay is unverified");
    CHECK(strstr(menu_coupling_note(1, COUPLING_DC, COUPLING_COUNT), "unknown") != NULL,
          "unknown note");
    CHECK(strstr(menu_coupling_note(1, COUPLING_AC, COUPLING_DC), "!") != NULL,
          "not-set note explains the '!'");
}

/* Fake relay driver: records the call, refuses on demand. */
static int  fake_calls;
static uint8_t fake_ch;
static int  fake_val;
static bool fake_ok;
static bool fake_apply_coupling(uint8_t ch, coupling_t c)
{
    fake_calls++; fake_ch = ch; fake_val = (int)c;
    return fake_ok;
}
static bool fake_apply_bw(uint8_t ch, bool on)
{
    fake_calls++; fake_ch = ch; fake_val = on ? 1 : 0;
    return fake_ok;
}

/* The old decorative order (store, then drive), for the negative control. */
static const char *store_then_apply(channel_state_t *cs, uint8_t ch, coupling_t v,
                                    bool (*apply)(uint8_t, coupling_t))
{
    cs->coupling = v;
    return apply(ch, v) ? NULL : "NOT SET";
}

/* Does an apply function keep the request when the relay refuses? */
static int refusal_moves_state(const char *(*fn)(channel_state_t *, uint8_t, coupling_t,
                                                  bool (*)(uint8_t, coupling_t)))
{
    channel_state_t cs;
    memset(&cs, 0, sizeof cs);
    cs.coupling = COUPLING_DC;
    fake_ok = false;
    (void)fn(&cs, 1, COUPLING_AC, fake_apply_coupling);
    return cs.coupling != COUPLING_DC;
}

static void test_coupling_and_bw_apply(void)
{
    channel_state_t cs;
    memset(&cs, 0, sizeof cs);
    cs.coupling = COUPLING_DC;

    fake_calls = 0; fake_ok = true;
    CHECK(menu_coupling_apply(&cs, 2, COUPLING_AC, fake_apply_coupling) == NULL, "accepted apply");
    CHECK(fake_calls == 1 && fake_ch == 2 && fake_val == COUPLING_AC,
          "the relay driver must get channel 2 (1-based) and AC");
    CHECK(cs.coupling == COUPLING_AC, "an accepted apply stores the request");

    fake_calls = 0; fake_ok = false;
    const char *r = menu_coupling_apply(&cs, 1, COUPLING_GND, fake_apply_coupling);
    CHECK(r != NULL && strstr(r, "CH1") && strstr(r, "NOT SET"), "refusal text: \"%s\"", r ? r : "(null)");
    CHECK(cs.coupling == COUPLING_AC, "a refused apply must leave the request alone");
    CHECK(menu_coupling_apply(&cs, 1, COUPLING_COUNT, fake_apply_coupling) != NULL &&
          cs.coupling == COUPLING_AC, "an out-of-range value is refused");

    CHECK(refusal_moves_state(menu_coupling_apply) == 0, "menu_coupling_apply moved state on refusal");
    CHECK(refusal_moves_state(store_then_apply) == 1,
          "negative control: store-then-drive (the decorative order) must be caught");

    /* 20 MHz: records whatever the driver records; only a refusal keeps it. */
    cs.bw_limit = false;
    fake_ok = true;
    CHECK(menu_bw_apply(&cs, 1, true, fake_apply_bw) == NULL && cs.bw_limit, "20M on");
    fake_ok = false;
    CHECK(menu_bw_apply(&cs, 1, false, fake_apply_bw) != NULL && cs.bw_limit,
          "a refused 20M request keeps the state");

    /* Value: "On no hw" is "On " + the tier tag of a path with no hardware. */
    char want[16];
    snprintf(want, sizeof want, "On %s", scope_fe_tier_tag(scope_fe_bw_limit_tier()));
    CHECK(strcmp(menu_bw_value(true), want) == 0, "20M on reads \"%s\", want \"%s\"",
          menu_bw_value(true), want);
    CHECK(strcmp(menu_bw_value(false), "Off") == 0, "20M off");
    CHECK(strstr(menu_bw_note(), "Unverified") != NULL, "20M note says unverified");
}

/* Every text this binding prints fits where it is printed: footers in
 * font_small from x = 16; row values, selected ("< v >"), in font_medium to
 * the right of their label (label from x = 32, value right edge x = 296). */
static int footer_fits(const char *t) { return width_px(t, &font_small) <= MENU_FOOTER_MAX_PX; }

static void test_texts_fit(void)
{
    const char *const *all = NULL;
    unsigned n = menu_values_all_texts(&all);
    CHECK(n > 0, "no texts");
    for (unsigned i = 0; i < n; i++) {
        CHECK(all[i] != NULL, "text %u missing", i);
        if (all[i] == NULL) continue;
        CHECK(footer_fits(all[i]), "\"%s\" is %u px, footer holds %u", all[i],
              width_px(all[i], &font_small), MENU_FOOTER_MAX_PX);
    }
    for (int r = 0; r < MENU_NOTE_COUNT; r++)
        CHECK(menu_note((menu_note_t)r)[0] != '\0', "note %d empty", r);

    static const struct { const char *label; const char *value; } rows[] = {
        { "Auto power-off", "60 min" }, { "Brightness", "100%" }, { "Sound", "Off" },
        { "Coupling", "?no hw!" }, { "Coupling", "GND sw!" }, { "20 MHz limit", "On no hw" },
    };
    for (unsigned i = 0; i < sizeof rows / sizeof rows[0]; i++) {
        char shown[32];
        snprintf(shown, sizeof shown, "< %s >", rows[i].value);
        const unsigned lw = width_px(rows[i].label, &font_medium);
        const unsigned vw = width_px(shown, &font_medium);
        CHECK(32u + lw + 8u <= 296u - vw, "row \"%s\" %s: label %u px + value %u px overlap",
              rows[i].label, shown, lw, vw);
    }

    /* NEGATIVE CONTROL: the width checker must reject an over-long footer. */
    CHECK(!footer_fits("Reset FAILED: the settings log erase did not complete, kept"),
          "negative control: the footer checker must reject a long line");
}

int main(void)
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
    test_mode_row();
    test_coupling_value();
    test_coupling_and_bw_apply();
    test_texts_fit();

    if (failures == 0) {
        printf("test_menu: all %d checks passed\n", checks);
        return 0;
    }
    printf("test_menu: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
}
