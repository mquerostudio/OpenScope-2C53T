/*
 * Host tests for who owns the scope's arrow keys (scope_focus_step() in
 * src/ui/scope_state.c, UX phase 1 piece 3).
 *
 * The defect this replaces: MOVE cycled an INVISIBLE focus (V/div -> trigger
 * level -> position) whose only trace was a popup that expired. The new
 * focus is one of three named states (four while a pass/fail mask exists:
 * MOVE's mask stage, ported from upstream) the bottom bar boxes and the hint
 * strip names. What is pinned here:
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
 *
 * Also hold-to-accelerate (scope_keys.h, buttons.md): cursors, trigger
 * level/position and mask tolerances go faster while an arrow is held; the
 * V/div and time/div ladders and the cursors' 1 px nudge never do. Each
 * rule has a mutant that must be caught.
 */

#include "../src/ui/scope_state.h"
#include "../src/ui/scope_keys.h"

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
    scope_focus_step_t r = scope_focus_step(SCOPE_FOCUS_BASE, CURSOR_OFF, SCOPE_FKEY_TRIGGER, false);
    CHECK(r.focus == SCOPE_FOCUS_TRIGGER && !r.open_menu, "TRIGGER takes the arrows");
    r = scope_focus_step(r.focus, r.cursor_mode, SCOPE_FKEY_TRIGGER, false);
    CHECK(r.focus == SCOPE_FOCUS_BASE, "TRIGGER again gives them back");

    r = scope_focus_step(SCOPE_FOCUS_CURSOR, CURSOR_BOTH, SCOPE_FKEY_TRIGGER, false);
    CHECK(r.focus == SCOPE_FOCUS_TRIGGER && r.cursor_mode == CURSOR_BOTH,
          "TRIGGER takes them from the cursors, which stay drawn");
    r = scope_focus_step(r.focus, r.cursor_mode, SCOPE_FKEY_TRIGGER, false);
    CHECK(r.focus == SCOPE_FOCUS_BASE && r.cursor_mode == CURSOR_BOTH,
          "and gives them back to BASE (MOVE retakes the cursors)");
}

static void test_move(void)
{
    scope_focus_step_t r = scope_focus_step(SCOPE_FOCUS_BASE, CURSOR_OFF, SCOPE_FKEY_MOVE, false);
    CHECK(r.focus == SCOPE_FOCUS_CURSOR && r.cursor_mode == CURSOR_VERTICAL,
          "MOVE from base with no cursors: Time cursors, arrows on them");

    const uint8_t walk[] = { CURSOR_HORIZONTAL, CURSOR_BOTH, CURSOR_OFF };
    for (unsigned i = 0; i < 3; i++) {
        r = scope_focus_step(r.focus, r.cursor_mode, SCOPE_FKEY_MOVE, false);
        CHECK(r.cursor_mode == walk[i], "MOVE walk step %u: mode %u, want %u",
              i, r.cursor_mode, walk[i]);
    }
    CHECK(r.focus == SCOPE_FOCUS_BASE, "cursors Off hands the arrows back");

    r = scope_focus_step(SCOPE_FOCUS_BASE, CURSOR_HORIZONTAL, SCOPE_FKEY_MOVE, false);
    CHECK(r.focus == SCOPE_FOCUS_CURSOR && r.cursor_mode == CURSOR_HORIZONTAL,
          "MOVE with cursors drawn but not focused takes them without changing mode");
    r = scope_focus_step(SCOPE_FOCUS_TRIGGER, CURSOR_OFF, SCOPE_FKEY_MOVE, false);
    CHECK(r.focus == SCOPE_FOCUS_CURSOR, "MOVE takes the arrows from TRIGGER too");
}

/* MOVE's mask stage (upstream 504d1bb, ported into this focus model): it
 * exists only while a pass/fail mask does, comes after the cursors' Off, and
 * every other key leaves it the way it leaves the other borrowers. */
static void test_mask_stage(void)
{
    /* Walk MOVE from BASE with a mask: Time, Volts, Both, then MASK. */
    scope_focus_step_t r = scope_focus_step(SCOPE_FOCUS_BASE, CURSOR_OFF, SCOPE_FKEY_MOVE, true);
    for (unsigned i = 0; i < 3; i++)
        r = scope_focus_step(r.focus, r.cursor_mode, SCOPE_FKEY_MOVE, true);
    CHECK(r.focus == SCOPE_FOCUS_MASK && r.cursor_mode == CURSOR_OFF,
          "with a mask, MOVE after Both lands on MASK (cursors off), got focus %u mode %u",
          r.focus, r.cursor_mode);
    r = scope_focus_step(r.focus, r.cursor_mode, SCOPE_FKEY_MOVE, true);
    CHECK(r.focus == SCOPE_FOCUS_BASE && r.cursor_mode == CURSOR_OFF,
          "MOVE from MASK hands the arrows back to BASE");

    /* Without a mask the stage does not exist. */
    r = scope_focus_step(SCOPE_FOCUS_CURSOR, CURSOR_BOTH, SCOPE_FKEY_MOVE, false);
    CHECK(r.focus == SCOPE_FOCUS_BASE, "no mask: Both -> Off -> BASE as before");
    for (unsigned k = 0; k < sizeof keys / sizeof keys[0]; k++) {
        r = scope_focus_step(SCOPE_FOCUS_MASK, CURSOR_OFF, keys[k], false);
        CHECK(r.focus != SCOPE_FOCUS_MASK,
              "a MASK focus whose mask was cleared never survives a key (key %u)",
              (unsigned)keys[k]);
    }

    r = scope_focus_step(SCOPE_FOCUS_MASK, CURSOR_OFF, SCOPE_FKEY_MENU, true);
    CHECK(r.focus == SCOPE_FOCUS_BASE && !r.open_menu, "MENU from MASK: Done, no menu");
    r = scope_focus_step(SCOPE_FOCUS_MASK, CURSOR_OFF, SCOPE_FKEY_TRIGGER, true);
    CHECK(r.focus == SCOPE_FOCUS_TRIGGER, "TRIGGER takes the arrows from MASK");
    r = scope_focus_step(SCOPE_FOCUS_MASK, CURSOR_OFF, SCOPE_FKEY_CHANNEL, true);
    CHECK(r.focus == SCOPE_FOCUS_BASE, "a channel key from MASK returns to V/div");
}

static void test_menu_and_channel(void)
{
    scope_focus_step_t r = scope_focus_step(SCOPE_FOCUS_TRIGGER, CURSOR_OFF, SCOPE_FKEY_MENU, false);
    CHECK(r.focus == SCOPE_FOCUS_BASE && !r.open_menu, "MENU releases TRIGGER, opens nothing");
    r = scope_focus_step(SCOPE_FOCUS_BASE, CURSOR_OFF, SCOPE_FKEY_MENU, false);
    CHECK(r.open_menu && r.focus == SCOPE_FOCUS_BASE, "MENU in base opens the menu");
    /* Review 2026-10-02: MENU gives the CURSORS' arrows back too (the hint
     * says "MENU:Done"), keeping the cursors drawn; only BASE opens the menu.
     * It used to open the menu here, leaving MOVE-to-Off (which discards the
     * cursors) as the only hinted way back. */
    for (uint8_t m = CURSOR_VERTICAL; m < CURSOR_MODE_COUNT; m++) {
        r = scope_focus_step(SCOPE_FOCUS_CURSOR, m, SCOPE_FKEY_MENU, false);
        CHECK(!r.open_menu && r.focus == SCOPE_FOCUS_BASE && r.cursor_mode == m,
              "MENU with cursor focus (mode %u) hands the arrows back, cursors kept", m);
        r = scope_focus_step(r.focus, r.cursor_mode, SCOPE_FKEY_MENU, false);
        CHECK(r.open_menu && r.cursor_mode == m, "a second MENU opens the menu");
    }

    for (uint8_t f = 0; f <= SCOPE_FOCUS_CURSOR; f++) {
        r = scope_focus_step(f, CURSOR_BOTH, SCOPE_FKEY_CHANNEL, false);
        CHECK(r.focus == SCOPE_FOCUS_BASE && r.cursor_mode == CURSOR_BOTH && !r.open_menu,
              "selecting a channel from focus %u returns the arrows to V/div", f);
    }
}

static void test_properties_over_every_state(void)
{
    for (int mask = 0; mask <= 1; mask++)
    for (uint8_t f = 0; f <= (mask ? SCOPE_FOCUS_MASK : SCOPE_FOCUS_CURSOR); f++)
        for (uint8_t m = 0; m < CURSOR_MODE_COUNT; m++)
            for (unsigned k = 0; k < sizeof keys / sizeof keys[0]; k++) {
                scope_focus_step_t r = scope_focus_step(f, m, keys[k], mask != 0);
                CHECK(invariant_ok(r), "focus %u mode %u key %u leaves cursor focus on no cursors",
                      f, m, (unsigned)keys[k]);
                CHECK(r.focus <= (mask ? SCOPE_FOCUS_MASK : SCOPE_FOCUS_CURSOR) &&
                      r.cursor_mode < CURSOR_MODE_COUNT, "out-of-range result");
                if (keys[k] != SCOPE_FKEY_CHANNEL && invariant_ok((scope_focus_step_t){ f, m, false }))
                    CHECK(r.open_menu || r.focus != f || r.cursor_mode != m,
                          "key %u from focus %u mode %u changes nothing visible",
                          (unsigned)keys[k], f, m);
            }

    /* Out-of-range inputs are normalised, not propagated. */
    scope_focus_step_t r = scope_focus_step(99, 99, SCOPE_FKEY_CHANNEL, false);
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

static scope_focus_step_t step_no_mask(uint8_t focus, uint8_t mode, scope_focus_key_t key)
{
    return scope_focus_step(focus, mode, key, false);
}

/* The MENU arm as it was before the review: only TRIGGER gave back. */
static scope_focus_step_t step_old_menu(uint8_t focus, uint8_t mode, scope_focus_key_t key)
{
    scope_focus_step_t r = scope_focus_step(focus, mode, key, false);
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

    CHECK(menu_gives_back_everywhere(step_no_mask) == 0,
          "MENU must hand back every borrowed focus");
    CHECK(menu_gives_back_everywhere(step_old_menu) > 0,
          "negative control: the old MENU arm (cursors kept the arrows) must be caught");
}

/* The screen's view of the arrow owner, and who owns badge row 2, along
 * MOVE's whole cycle while a mask exists (2026-10-05 review: the mask
 * readout's own refresh painted over the cursors=Both dV readout, and a mask
 * cleared from the shell left the strip on the Mask sentence). */
static void test_effective_focus_and_row2(void)
{
    CHECK(scope_focus_effective(SCOPE_FOCUS_MASK, false) == SCOPE_FOCUS_BASE,
          "Mask focus with no mask reads as base");
    CHECK(scope_focus_effective(SCOPE_FOCUS_MASK, true) == SCOPE_FOCUS_MASK,
          "Mask focus with a mask stays Mask");
    for (uint8_t f = SCOPE_FOCUS_BASE; f < SCOPE_FOCUS_MASK; f++)
        CHECK(scope_focus_effective(f, false) == f && scope_focus_effective(f, true) == f,
              "focus %u passes through", (unsigned)f);
    CHECK(scope_focus_effective(42, true) == SCOPE_FOCUS_BASE, "garbage reads as base");

    /* MOVE from base with a mask: Time, Volts, Both own row 2 for the
     * cursor readouts; Mask (cursors off) gives it back to the badges and
     * the mask readout. */
    uint8_t focus = SCOPE_FOCUS_BASE, mode = CURSOR_OFF;
    int cursor_stages = 0, mask_stage = 0;
    for (int i = 0; i < 4; i++) {
        scope_focus_step_t r = scope_focus_step(focus, mode, SCOPE_FKEY_MOVE, true);
        focus = r.focus; mode = r.cursor_mode;
        if (focus == SCOPE_FOCUS_CURSOR) {
            cursor_stages++;
            CHECK(!scope_row2_is_badges(mode), "cursor stage %d (mode %u) owns row 2", i,
                  (unsigned)mode);
        } else if (focus == SCOPE_FOCUS_MASK) {
            mask_stage++;
            CHECK(scope_row2_is_badges(mode), "Mask stage: row 2 is the badges' again");
        }
    }
    CHECK(cursor_stages == 3 && mask_stage == 1, "MOVE x4 = Time, Volts, Both, Mask (%d, %d)",
          cursor_stages, mask_stage);
    CHECK(!scope_row2_is_badges(CURSOR_BOTH), "Both is never the badges' row");
}


/* ── Hold-to-accelerate (scope_keys.h, buttons.md) ─────────────────── */

static const uint8_t K[] = { 1, 2, 5, 10 };     /* button_accel_step() values */

/* The deltas before acceleration existed (input_handler.c, 2026-10-05):
 * a tap must still move exactly this. */
static int16_t old_cursor_delta(bool time_cursor, scope_arrow_t a)
{
    if (time_cursor)
        return (a == SCOPE_ARROW_RIGHT) ? 4 : (a == SCOPE_ARROW_LEFT) ? -4 : (a == SCOPE_ARROW_UP) ? 1 : -1;
    return (a == SCOPE_ARROW_UP) ? -4 : (a == SCOPE_ARROW_DOWN) ? 4 : (a == SCOPE_ARROW_RIGHT) ? -1 : 1;
}

static bool matching_axis(bool time_cursor, scope_arrow_t a)
{
    return time_cursor ? (a == SCOPE_ARROW_LEFT || a == SCOPE_ARROW_RIGHT)
                       : (a == SCOPE_ARROW_UP || a == SCOPE_ARROW_DOWN);
}

/* Does a cursor-delta function accelerate the matching pair by k and keep
 * the off-axis nudge at 1 px for every k? Returns violations. */
static int cursor_accel_violations(int16_t (*fn)(bool, scope_arrow_t, uint8_t))
{
    int bad = 0;
    for (int tc = 0; tc <= 1; tc++)
        for (int a = 0; a < 4; a++)
            for (unsigned i = 0; i < 4; i++) {
                const int16_t d = fn(tc != 0, (scope_arrow_t)a, K[i]);
                const int16_t tap = old_cursor_delta(tc != 0, (scope_arrow_t)a);
                const int16_t want = matching_axis(tc != 0, (scope_arrow_t)a)
                                     ? (int16_t)(tap * K[i]) : tap;
                if (d != want) bad++;
            }
    return bad;
}

/* Mutants. */
static int16_t nudge_accelerates(bool time_cursor, scope_arrow_t a, uint8_t k)
{
    return (int16_t)(old_cursor_delta(time_cursor, a) * scope_keys_k(k));
}
static int16_t cursor_never_accelerates(bool time_cursor, scope_arrow_t a, uint8_t k)
{
    (void)k;
    return old_cursor_delta(time_cursor, a);
}
static int level_uncapped(int dir, uint8_t k) { return dir * (int)scope_keys_k(k); }
static int ladder_accelerates(int dir, uint8_t k) { return dir * (int)scope_keys_k(k); }
static int tol_v_uncapped(int dir, uint8_t k) { return dir * 2 * (int)scope_keys_k(k); }

/* Trigger level through the real scope_adjust_trigger_level(): the largest
 * move per event and how often it left the menu's 41 rungs of 5. */
static void level_sweep(int (*rungs)(int, uint8_t), int *worst, int *off_ladder, int *tap)
{
    scope_state_t *ss = scope_state_get();
    scope_state_init(ss);
    *worst = 0; *off_ladder = 0;
    for (unsigned i = 0; i < 4; i++)
        for (int dir = -1; dir <= 1; dir += 2)
            for (int n = 0; n < 60; n++) {
                const int before = ss->trigger.level;
                scope_adjust_trigger_level(ss, rungs(dir, K[i]));
                int step = ss->trigger.level - before;
                if (step < 0) step = -step;
                if (step > *worst) *worst = step;
                if (ss->trigger.level % 5 != 0 || ss->trigger.level < -100 ||
                    ss->trigger.level > 100)
                    (*off_ladder)++;
            }
    ss->trigger.level = 0;
    scope_adjust_trigger_level(ss, rungs(+1, 1));
    *tap = ss->trigger.level;
}

static int ladder_violations(int (*fn)(int, uint8_t))
{
    int bad = 0;
    for (unsigned i = 0; i < 4; i++)
        for (int dir = -1; dir <= 1; dir += 2)
            if (fn(dir, K[i]) != dir) bad++;
    return bad;
}

/* Largest tol_v move per event: must be <= 10 counts (a sixth of the span). */
static int tol_v_worst(int (*fn)(int, uint8_t))
{
    int worst = 0;
    for (unsigned i = 0; i < 4; i++) {
        int d = fn(+1, K[i]);
        if (d > worst) worst = d;
    }
    return worst;
}

static void test_accel(void)
{
    /* Cursor. */
    CHECK(cursor_accel_violations(scope_keys_cursor_delta) == 0,
          "cursor deltas: tap unchanged, matching axis x k, nudge never");
    CHECK(cursor_accel_violations(nudge_accelerates) > 0,
          "negative control: an accelerated nudge must be caught");
    CHECK(cursor_accel_violations(cursor_never_accelerates) > 0,
          "negative control: a cursor that never accelerates must be caught");
    CHECK(scope_keys_cursor_delta(true, SCOPE_ARROW_RIGHT, 0) == 4,
          "k = 0 (out of contract) behaves as a tap");

    /* Trigger position: 4 px per tap, x k, clamped to 8..312 for every k. */
    CHECK(scope_keys_trig_x(160, +1, 1) == 164 && scope_keys_trig_x(160, -1, 10) == 120,
          "trigger position steps 4 px x k");
    for (unsigned i = 0; i < 4; i++) {
        int16_t x = 160;
        for (int n = 0; n < 200; n++) x = scope_keys_trig_x(x, +1, K[i]);
        CHECK(x == SCOPE_KEYS_TRIG_X_MAX, "held right (k %u) stops at %d, got %d", K[i],
              SCOPE_KEYS_TRIG_X_MAX, x);
        for (int n = 0; n < 200; n++) x = scope_keys_trig_x(x, -1, K[i]);
        CHECK(x == SCOPE_KEYS_TRIG_X_MIN, "held left (k %u) stops at %d, got %d", K[i],
              SCOPE_KEYS_TRIG_X_MIN, x);
    }

    /* Trigger level: held, at most 10 (two rungs) per event, always on the
     * menu's rungs of 5; a tap is one rung. */
    int worst, off, tap;
    level_sweep(scope_keys_level_rungs, &worst, &off, &tap);
    CHECK(worst == 10, "level: held max is 10 per event (got %d)", worst);
    CHECK(off == 0, "level left the 5-step ladder %d time(s)", off);
    CHECK(tap == 5, "a level tap is one rung of 5 (got %d)", tap);
    level_sweep(level_uncapped, &worst, &off, &tap);
    CHECK(worst > 10, "negative control: an uncapped x10 level (50/event) must exceed the bound");

    /* Mask tolerances: tap = 2 counts / 1 sample; held: <= 10 / 2. */
    CHECK(scope_keys_tol_v_delta(+1, 1) == 2 && scope_keys_tol_v_delta(-1, 1) == -2,
          "tol_v tap is 2 counts");
    CHECK(scope_keys_tol_v_delta(+1, 2) == 4 && scope_keys_tol_v_delta(+1, 5) == 10,
          "tol_v accelerates");
    CHECK(tol_v_worst(scope_keys_tol_v_delta) == 10, "tol_v held max 10 counts per event");
    CHECK(tol_v_worst(tol_v_uncapped) > 10, "negative control: an uncapped tol_v must be caught");
    CHECK(scope_keys_tol_h_delta(+1, 1) == 1 && scope_keys_tol_h_delta(-1, 10) == -2,
          "tol_h: 1 sample per tap, 2 held");

    /* The ladders never accelerate. */
    CHECK(ladder_violations(scope_keys_ladder_rungs) == 0, "V/div / time/div rungs accelerated");
    CHECK(ladder_violations(ladder_accelerates) > 0,
          "negative control: an accelerated V/div or time/div ladder must be caught");
}

int main(void)
{
    test_effective_focus_and_row2();
    test_trigger();
    test_move();
    test_menu_and_channel();
    test_mask_stage();
    test_properties_over_every_state();
    test_volts_cursor_stays_visible();
    test_negative_control();
    test_accel();

    if (failures == 0) {
        printf("test_scope_focus: all %d checks passed\n", checks);
        return 0;
    }
    printf("test_scope_focus: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
}
