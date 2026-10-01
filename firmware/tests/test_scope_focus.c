/*
 * Host tests for who owns the scope's arrow keys (scope_focus_step() in
 * src/ui/scope_state.c, UX phase 1 piece 3).
 *
 * The defect this replaces: MOVE cycled an INVISIBLE focus (V/div -> trigger
 * level -> position) whose only trace was a popup that expired. The new
 * focus is one of three named states the bottom bar boxes and the hint strip
 * names. What is pinned here:
 *
 *   1. The transitions the hint strip promises (hints.c): TRIGGER takes and
 *      gives back; MOVE takes for the cursors and walks Time -> Volts ->
 *      Both -> Off; MENU gives TRIGGER's arrows back and otherwise opens the
 *      menu; selecting a channel returns the arrows to V/div.
 *   2. The invariant: the arrows are never owned by cursors that are off.
 *   3. No silent key: TRIGGER, MOVE and MENU always change the visible state
 *      (focus or cursor mode) or open the menu.
 *
 * NEGATIVE CONTROL: a copy of the step without its invariant clamp must be
 * caught by the invariant check (MOVE from Both lands on Off).
 */

#include "../src/ui/scope_state.h"

#include <stdio.h>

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

static const scope_focus_key_t keys[] = {
    SCOPE_FKEY_TRIGGER, SCOPE_FKEY_MOVE, SCOPE_FKEY_MENU, SCOPE_FKEY_CHANNEL,
};

static int invariant_ok(scope_focus_step_t r)
{
    return !(r.focus == SCOPE_FOCUS_CURSOR && r.cursor_mode == CURSOR_OFF);
}

static void test_trigger(void)
{
    scope_focus_step_t r = scope_focus_step(SCOPE_FOCUS_BASE, CURSOR_OFF, SCOPE_FKEY_TRIGGER);
    CHECK(r.focus == SCOPE_FOCUS_TRIGGER && !r.open_menu, "TRIGGER takes the arrows");
    r = scope_focus_step(r.focus, r.cursor_mode, SCOPE_FKEY_TRIGGER);
    CHECK(r.focus == SCOPE_FOCUS_BASE, "TRIGGER again gives them back");

    r = scope_focus_step(SCOPE_FOCUS_CURSOR, CURSOR_BOTH, SCOPE_FKEY_TRIGGER);
    CHECK(r.focus == SCOPE_FOCUS_TRIGGER && r.cursor_mode == CURSOR_BOTH,
          "TRIGGER takes them from the cursors, which stay drawn");
    r = scope_focus_step(r.focus, r.cursor_mode, SCOPE_FKEY_TRIGGER);
    CHECK(r.focus == SCOPE_FOCUS_BASE && r.cursor_mode == CURSOR_BOTH,
          "and gives them back to BASE (MOVE retakes the cursors)");
}

static void test_move(void)
{
    scope_focus_step_t r = scope_focus_step(SCOPE_FOCUS_BASE, CURSOR_OFF, SCOPE_FKEY_MOVE);
    CHECK(r.focus == SCOPE_FOCUS_CURSOR && r.cursor_mode == CURSOR_VERTICAL,
          "MOVE from base with no cursors: Time cursors, arrows on them");

    const uint8_t walk[] = { CURSOR_HORIZONTAL, CURSOR_BOTH, CURSOR_OFF };
    for (unsigned i = 0; i < 3; i++) {
        r = scope_focus_step(r.focus, r.cursor_mode, SCOPE_FKEY_MOVE);
        CHECK(r.cursor_mode == walk[i], "MOVE walk step %u: mode %u, want %u",
              i, r.cursor_mode, walk[i]);
    }
    CHECK(r.focus == SCOPE_FOCUS_BASE, "cursors Off hands the arrows back");

    r = scope_focus_step(SCOPE_FOCUS_BASE, CURSOR_HORIZONTAL, SCOPE_FKEY_MOVE);
    CHECK(r.focus == SCOPE_FOCUS_CURSOR && r.cursor_mode == CURSOR_HORIZONTAL,
          "MOVE with cursors drawn but not focused takes them without changing mode");
    r = scope_focus_step(SCOPE_FOCUS_TRIGGER, CURSOR_OFF, SCOPE_FKEY_MOVE);
    CHECK(r.focus == SCOPE_FOCUS_CURSOR, "MOVE takes the arrows from TRIGGER too");
}

static void test_menu_and_channel(void)
{
    scope_focus_step_t r = scope_focus_step(SCOPE_FOCUS_TRIGGER, CURSOR_OFF, SCOPE_FKEY_MENU);
    CHECK(r.focus == SCOPE_FOCUS_BASE && !r.open_menu, "MENU releases TRIGGER, opens nothing");
    r = scope_focus_step(SCOPE_FOCUS_BASE, CURSOR_OFF, SCOPE_FKEY_MENU);
    CHECK(r.open_menu && r.focus == SCOPE_FOCUS_BASE, "MENU in base opens the menu");
    /* Review 2026-10-02: MENU gives the CURSORS' arrows back too (the hint
     * says "MENU:Done"), keeping the cursors drawn; only BASE opens the menu.
     * It used to open the menu here, leaving MOVE-to-Off (which discards the
     * cursors) as the only hinted way back. */
    for (uint8_t m = CURSOR_VERTICAL; m < CURSOR_MODE_COUNT; m++) {
        r = scope_focus_step(SCOPE_FOCUS_CURSOR, m, SCOPE_FKEY_MENU);
        CHECK(!r.open_menu && r.focus == SCOPE_FOCUS_BASE && r.cursor_mode == m,
              "MENU with cursor focus (mode %u) hands the arrows back, cursors kept", m);
        r = scope_focus_step(r.focus, r.cursor_mode, SCOPE_FKEY_MENU);
        CHECK(r.open_menu && r.cursor_mode == m, "a second MENU opens the menu");
    }

    for (uint8_t f = 0; f <= SCOPE_FOCUS_CURSOR; f++) {
        r = scope_focus_step(f, CURSOR_BOTH, SCOPE_FKEY_CHANNEL);
        CHECK(r.focus == SCOPE_FOCUS_BASE && r.cursor_mode == CURSOR_BOTH && !r.open_menu,
              "selecting a channel from focus %u returns the arrows to V/div", f);
    }
}

static void test_properties_over_every_state(void)
{
    for (uint8_t f = 0; f <= SCOPE_FOCUS_CURSOR; f++)
        for (uint8_t m = 0; m < CURSOR_MODE_COUNT; m++)
            for (unsigned k = 0; k < sizeof keys / sizeof keys[0]; k++) {
                scope_focus_step_t r = scope_focus_step(f, m, keys[k]);
                CHECK(invariant_ok(r), "focus %u mode %u key %u leaves cursor focus on no cursors",
                      f, m, (unsigned)keys[k]);
                CHECK(r.focus <= SCOPE_FOCUS_CURSOR && r.cursor_mode < CURSOR_MODE_COUNT,
                      "out-of-range result");
                if (keys[k] != SCOPE_FKEY_CHANNEL && invariant_ok((scope_focus_step_t){ f, m, false }))
                    CHECK(r.open_menu || r.focus != f || r.cursor_mode != m,
                          "key %u from focus %u mode %u changes nothing visible",
                          (unsigned)keys[k], f, m);
            }

    /* Out-of-range inputs are normalised, not propagated. */
    scope_focus_step_t r = scope_focus_step(99, 99, SCOPE_FKEY_CHANNEL);
    CHECK(r.focus == SCOPE_FOCUS_BASE && r.cursor_mode == CURSOR_OFF, "garbage in is clamped");
}

/* ── Volts cursors stay in the VISIBLE plot band ──────────────────────
 * Rows 184.. are always covered by the badge rows and the bottom bar
 * (scope_ui.c BADGE_ROW2_Y), so a cursor parked there is invisible while its
 * dV keeps changing (review 2026-10-02: H2 at y=187). */
#define FIRST_COVERED_ROW 184

static int lowest_reachable_row(int16_t (*clamp)(int16_t))
{
    int16_t y = 155;                       /* H2's old default */
    for (int i = 0; i < 100; i++) y = clamp((int16_t)(y + 4));   /* DOWN, held */
    return y;
}

static int16_t clamp_now(int16_t y)
{
    /* The real path: scope_cursor_move() on the active volts cursor. */
    scope_state_t *ss = scope_state_get();
    ss->cursor.h2_y = (uint16_t)(y - 4);
    scope_cursor_move(4);
    return (int16_t)ss->cursor.h2_y;
}

static int16_t clamp_old(int16_t y)        /* CURSOR_SCOPE_BOT was 224 */
{
    return (y > 224) ? 224 : y;
}

static void test_volts_cursor_stays_visible(void)
{
    scope_state_init(scope_state_get());
    scope_cursor_set_mode(CURSOR_HORIZONTAL);
    scope_cursor_next_sel();               /* H1 -> H2 */
    CHECK(scope_state_get()->cursor.active == CURSOR_SEL_H2, "setup: H2 active");
    const cursor_state_t *c = &scope_state_get()->cursor;
    CHECK(c->h1_y < FIRST_COVERED_ROW && c->h2_y < FIRST_COVERED_ROW,
          "default volts cursors start in covered rows (%u, %u)", c->h1_y, c->h2_y);

    const int low = lowest_reachable_row(clamp_now);
    CHECK(low < FIRST_COVERED_ROW, "H2 held DOWN reaches covered row %d", low);
    CHECK(low == FIRST_COVERED_ROW - 1, "H2 should stop on the last visible row, got %d", low);

    CHECK(lowest_reachable_row(clamp_old) >= FIRST_COVERED_ROW,
          "negative control: the old clamp (224) must reach the covered rows");
}

/* Can every borrowed focus be handed back with MENU without losing the
 * cursors? As a checker that can be pointed at any step function. */
static int menu_gives_back_everywhere(scope_focus_step_t (*step)(uint8_t, uint8_t, scope_focus_key_t))
{
    int bad = 0;
    for (uint8_t m = CURSOR_VERTICAL; m < CURSOR_MODE_COUNT; m++) {
        scope_focus_step_t r = step(SCOPE_FOCUS_CURSOR, m, SCOPE_FKEY_MENU);
        if (r.open_menu || r.focus != SCOPE_FOCUS_BASE || r.cursor_mode != m) bad++;
    }
    scope_focus_step_t r = step(SCOPE_FOCUS_TRIGGER, CURSOR_OFF, SCOPE_FKEY_MENU);
    if (r.open_menu || r.focus != SCOPE_FOCUS_BASE) bad++;
    return bad;
}

/* The MENU arm as it was before the review: only TRIGGER gave back. */
static scope_focus_step_t step_old_menu(uint8_t focus, uint8_t mode, scope_focus_key_t key)
{
    scope_focus_step_t r = scope_focus_step(focus, mode, key);
    if (key == SCOPE_FKEY_MENU && focus == SCOPE_FOCUS_CURSOR) {
        r.focus = SCOPE_FOCUS_CURSOR;
        r.open_menu = true;
    }
    return r;
}

/* The step without its final clamp, as a negative control. */
static scope_focus_step_t step_without_invariant(uint8_t focus, uint8_t mode)
{
    scope_focus_step_t r = { focus, mode, false };
    if (r.focus == SCOPE_FOCUS_CURSOR)
        r.cursor_mode = (uint8_t)((r.cursor_mode + 1u) % CURSOR_MODE_COUNT);
    return r;
}

static void test_negative_control(void)
{
    scope_focus_step_t bad = step_without_invariant(SCOPE_FOCUS_CURSOR, CURSOR_BOTH);
    CHECK(!invariant_ok(bad), "negative control: the invariant check must catch "
          "cursor focus left on cursors that are off");

    CHECK(menu_gives_back_everywhere(scope_focus_step) == 0,
          "MENU must hand back every borrowed focus");
    CHECK(menu_gives_back_everywhere(step_old_menu) > 0,
          "negative control: the old MENU arm (cursors kept the arrows) must be caught");
}

int main(void)
{
    test_trigger();
    test_move();
    test_menu_and_channel();
    test_properties_over_every_state();
    test_volts_cursor_stays_visible();
    test_negative_control();

    if (failures == 0) {
        printf("test_scope_focus: all %d checks passed\n", checks);
        return 0;
    }
    printf("test_scope_focus: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
}
