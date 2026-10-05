/*
 * OpenScope 2C53T - How far one arrow event moves a scope control, with
 * hold-to-accelerate (UX phase 1 piece 9; docs/ux-phase-1/buttons.md).
 *
 * PURE, header-only: no HAL, no ui.h. input_handler.c's scope time-view key
 * map calls these; tests/test_scope_focus.c pins them.
 *
 * `k` is button_accel_step(button_event_repeats(button)), read once at the top
 * of input_handle_button(): 1 for a tap (and for EVERY remote/injected press —
 * the protocol has no "hold", so an agent moves exactly one step per press),
 * then 2, 5, 10 as a person keeps an arrow held (about 1/2/3 s at a 500 Hz
 * scan; the scan rate itself is unmeasured, buttons.md).
 *
 * WHAT ACCELERATES, AND WHAT MUST NOT (buttons.md "Must NOT accelerate"):
 *   - cursors, along their own axis (the matching arrow pair): 4 px x k;
 *   - the trigger position: 4 px x k (it was 16 px per press, a fixed coarse
 *     step; a tap is now finer and a hold faster);
 *   - the trigger level: 5 x min(k, 2) on the -100..+100 scale. Capped, not
 *     x10: the ladder is only 41 rungs of 5 (Menu > Trigger > Level is an
 *     ENUM of exactly those rungs and prints them, so the level must stay a
 *     multiple of 5), and x10 would be a quarter of the span per event. Each
 *     event is still ONE fpga_apply_trigger_level() (one acquisition pause);
 *   - the mask tolerances in MOVE's Mask stage: tol_v 2 counts x min(k, 5)
 *     (0..64, so x10 would be a third of the span per event), tol_h 1 sample
 *     x min(k, 2) (0..16). Each event is still ONE acknowledged request;
 *   - NOT the V/div or time/div ladders (one press = one rung, auto-repeat
 *     only), NOT menu navigation or menu values (menu.c sees no k), and NOT
 *     the cursors' off-axis 1 px nudge — the hint strip says "UP/DN:1px" and
 *     a held nudge must stay what it says.
 */

#ifndef SCOPE_KEYS_H
#define SCOPE_KEYS_H

#include <stdint.h>
#include <stdbool.h>

typedef enum { SCOPE_ARROW_UP = 0, SCOPE_ARROW_DOWN, SCOPE_ARROW_LEFT, SCOPE_ARROW_RIGHT } scope_arrow_t;

#define SCOPE_KEYS_CURSOR_STEP_PX   4    /* matching axis, per tap (unchanged)  */
#define SCOPE_KEYS_CURSOR_NUDGE_PX  1    /* off axis, never accelerated        */
#define SCOPE_KEYS_TRIG_X_STEP_PX   4    /* trigger position, per tap          */
#define SCOPE_KEYS_TRIG_X_MIN       8
#define SCOPE_KEYS_TRIG_X_MAX       312
#define SCOPE_KEYS_LEVEL_MULT_MAX   2    /* trigger level: 5, then 10 per event */
#define SCOPE_KEYS_TOL_V_STEP       2    /* mask tol_v counts per tap (1/16 div) */
#define SCOPE_KEYS_TOL_V_MULT_MAX   5    /* ... at most 10 counts per event      */
#define SCOPE_KEYS_TOL_H_MULT_MAX   2    /* mask tol_h: 1, then 2 samples        */

static inline uint8_t scope_keys_k(uint8_t k)
{
    return (k == 0u) ? 1u : k;           /* an out-of-contract 0 is a tap */
}

/* Cursor delta in px for one arrow event. A TIME cursor (V1/V2, a vertical
 * line) moves along x: RIGHT/LEFT by 4 px x k, UP/DOWN by a 1 px nudge
 * (UP = right). A VOLTS cursor (H1/H2) moves along y, and screen y grows
 * downward: UP/DOWN by 4 px x k (UP = -), RIGHT/LEFT by a 1 px nudge
 * (RIGHT = up). Same signs as before acceleration existed. */
static inline int16_t scope_keys_cursor_delta(bool time_cursor, scope_arrow_t a, uint8_t k)
{
    const int16_t big = (int16_t)(SCOPE_KEYS_CURSOR_STEP_PX * scope_keys_k(k));
    const int16_t fine = SCOPE_KEYS_CURSOR_NUDGE_PX;
    if (time_cursor) {
        switch (a) {
        case SCOPE_ARROW_RIGHT: return big;
        case SCOPE_ARROW_LEFT:  return (int16_t)-big;
        case SCOPE_ARROW_UP:    return fine;
        default:                return (int16_t)-fine;
        }
    }
    switch (a) {
    case SCOPE_ARROW_UP:    return (int16_t)-big;
    case SCOPE_ARROW_DOWN:  return big;
    case SCOPE_ARROW_RIGHT: return (int16_t)-fine;
    default:                return fine;
    }
}

/* Trigger position after one LEFT (dir -1) / RIGHT (+1) event, clamped. */
static inline int16_t scope_keys_trig_x(int16_t tx, int dir, uint8_t k)
{
    int v = (int)tx + dir * SCOPE_KEYS_TRIG_X_STEP_PX * (int)scope_keys_k(k);
    if (v < SCOPE_KEYS_TRIG_X_MIN) v = SCOPE_KEYS_TRIG_X_MIN;
    if (v > SCOPE_KEYS_TRIG_X_MAX) v = SCOPE_KEYS_TRIG_X_MAX;
    return (int16_t)v;
}

/* Rungs of 5 for one UP (+1) / DOWN (-1) trigger-level event: the argument
 * for scope_adjust_trigger_level(), which multiplies by 5 and clamps. */
static inline int scope_keys_level_rungs(int dir, uint8_t k)
{
    uint8_t m = scope_keys_k(k);
    if (m > SCOPE_KEYS_LEVEL_MULT_MAX) m = SCOPE_KEYS_LEVEL_MULT_MAX;
    return dir * (int)m;
}

/* Mask tolerance deltas for one UP/RIGHT (+1) or DOWN/LEFT (-1) event in
 * MOVE's Mask stage; the caller clamps to the mask's range (0..64, 0..16). */
static inline int scope_keys_tol_v_delta(int dir, uint8_t k)
{
    uint8_t m = scope_keys_k(k);
    if (m > SCOPE_KEYS_TOL_V_MULT_MAX) m = SCOPE_KEYS_TOL_V_MULT_MAX;
    return dir * SCOPE_KEYS_TOL_V_STEP * (int)m;
}

static inline int scope_keys_tol_h_delta(int dir, uint8_t k)
{
    uint8_t m = scope_keys_k(k);
    if (m > SCOPE_KEYS_TOL_H_MULT_MAX) m = SCOPE_KEYS_TOL_H_MULT_MAX;
    return dir * (int)m;
}

/* The ladder steps that must never accelerate: V/div (UP/DOWN) and time/div
 * (LEFT/RIGHT) in the base focus. One event = one rung, whatever k is. */
static inline int scope_keys_ladder_rungs(int dir, uint8_t k)
{
    (void)k;
    return dir;
}

#endif /* SCOPE_KEYS_H */
