/*
 * OpenScope 2C53T - Oscilloscope Runtime State
 */

#include "scope_state.h"

/* ═══════════════════════════════════════════════════════════════════
 * Lookup tables
 * ═══════════════════════════════════════════════════════════════════ */

/*
 * REMOVED 2026-08-18 — the nominal vdiv_table ("5mV", "10mV" ... "5V").
 *
 * Nothing ever derived those labels from a measurement, and the 2026-08-17
 * bench sweep showed they were 2.7x-3.5x out on the three ranges we have
 * cross-validated: the range labelled "2V" ruled a 2.8 V division. They are
 * deleted rather than left unused because an unused table of plausible
 * numbers is an invitation to wire it back up.
 *
 * Volts/div now comes from scope_cal.c, per channel as well as per range,
 * derived as (measured mV/count) x (the renderer's counts per division).
 * VDIV_COUNT survives as the range-index count and is still the bound on
 * ch->vdiv_idx.
 */

/*
 * REMOVED 2026-08-18 — the nominal timebase_table ("5ns" ... "20ms").
 *
 * Unlike vdiv_table, this one was NOT invented: on every code we have
 * measured its labels are a CONSTANT 2.12-2.15x away from what our grid
 * means, and at 16 samples per division they land within 6-8%. That is the
 * signature of a real table belonging to a design that draws 16 samples per
 * division, where ours draws 32. So it was right about the hardware and wrong
 * about this renderer.
 *
 * It is removed rather than kept because a label that does not match the grid
 * in front of it is the same defect either way, and an unused table of
 * plausible numbers is an invitation to wire it back up. Time/div now comes
 * from scope_timebase.c, derived as (samples per division) / (measured sample
 * rate). TIMEBASE_COUNT survives as the code count and the bound on
 * timebase_idx.
 */

const char *coupling_labels[COUPLING_COUNT] = { "DC", "AC", "GND" };
const char *probe_labels[PROBE_COUNT] = { "1X", "10X" };
const char *trigger_mode_labels[TRIG_COUNT] = { "Auto", "Normal", "Single" };
const char *trigger_edge_labels[TRIG_EDGE_COUNT] = { "Rising", "Falling" };
const char *trigger_source_labels[TRIG_SRC_COUNT] = { "CH1", "CH2" };

/* ═══════════════════════════════════════════════════════════════════
 * Global singleton
 * ═══════════════════════════════════════════════════════════════════ */

static scope_state_t g_scope;

void scope_state_init(scope_state_t *s)
{
    /* CH1: enabled, 2V/div, DC coupling, 1X probe */
    s->ch1.enabled   = true;
    s->ch1.vdiv_idx  = 8;     /* 2V */
    s->ch1.coupling  = COUPLING_DC;
    s->ch1.probe     = PROBE_1X;
    s->ch1.bw_limit  = false;
    s->ch1.position  = 0;

    /* CH2: enabled, 200mV/div, DC coupling, 1X probe */
    s->ch2.enabled   = true;
    s->ch2.vdiv_idx  = 5;     /* 200mV */
    s->ch2.coupling  = COUPLING_DC;
    s->ch2.probe     = PROBE_1X;
    s->ch2.bw_limit  = false;
    s->ch2.position  = 0;

    /* Trigger: auto, rising edge, CH1, center level */
    s->trigger.mode   = TRIG_AUTO;
    s->trigger.edge   = TRIG_RISING;
    s->trigger.source = TRIG_SRC_CH1;
    s->trigger.level  = 0;

    /* Timebase: 50us/div */
    s->timebase_idx = 12;     /* 50us */

    /* Running */
    s->running = true;

    /* Graticule: autofit by default (see scope_state.h). True scale is opt-in
     * from the shell because it needs a centred baseline first. */
    s->true_scale = false;
    s->soft_trigger = true;
    s->trig_x = 160;
    s->badge_hide = 0u;   /* every measurement badge shown */
    s->focus = SCOPE_FOCUS_BASE;

    /* Cursor defaults */
    s->cursor.mode   = CURSOR_OFF;
    s->cursor.active = CURSOR_SEL_V1;
    s->cursor.v1_x = CURSOR_SCOPE_LEFT + CURSOR_SCOPE_WIDTH / 3;
    s->cursor.v2_x = CURSOR_SCOPE_LEFT + (CURSOR_SCOPE_WIDTH * 2) / 3;
    s->cursor.h1_y = CURSOR_SCOPE_TOP + CURSOR_SCOPE_HEIGHT / 3;
    s->cursor.h2_y = CURSOR_SCOPE_TOP + (CURSOR_SCOPE_HEIGHT * 2) / 3;
    /*
     * No cursor scale factors are initialised here any more, and that is the
     * point — see cursor_state_t. The two that used to live here (10 ms
     * across the screen, 8 V down it) were never updated by anything, so the
     * cursor readout was a function of the cursor positions alone. Seconds
     * now come from scope_timebase.c and volts from scope_cal.c, read at
     * draw time by scope_cursor.c, which refuses to print a unit when
     * neither table has an entry.
     */
}

scope_state_t *scope_state_get(void)
{
    return &g_scope;
}

/* ═══════════════════════════════════════════════════════════════════
 * Mutators (cycle/adjust with bounds checking)
 * ═══════════════════════════════════════════════════════════════════ */

void scope_cycle_trigger_mode(scope_state_t *s)
{
    s->trigger.mode = (trigger_mode_t)((s->trigger.mode + 1) % TRIG_COUNT);
}

void scope_cycle_trigger_edge(scope_state_t *s)
{
    s->trigger.edge = (trigger_edge_t)((s->trigger.edge + 1) % TRIG_EDGE_COUNT);
}

void scope_cycle_trigger_source(scope_state_t *s)
{
    s->trigger.source = (trigger_source_t)((s->trigger.source + 1) % TRIG_SRC_COUNT);
}

void scope_cycle_coupling(channel_state_t *ch)
{
    ch->coupling = (coupling_t)((ch->coupling + 1) % COUPLING_COUNT);
}

void scope_cycle_probe(channel_state_t *ch)
{
    ch->probe = (probe_t)((ch->probe + 1) % PROBE_COUNT);
}

void scope_toggle_bw_limit(channel_state_t *ch)
{
    ch->bw_limit = !ch->bw_limit;
}

void scope_toggle_channel(channel_state_t *ch)
{
    ch->enabled = !ch->enabled;
}

void scope_adjust_vdiv(channel_state_t *ch, int direction)
{
    int idx = (int)ch->vdiv_idx + direction;
    if (idx < 0) idx = 0;
    if (idx >= VDIV_COUNT) idx = VDIV_COUNT - 1;
    ch->vdiv_idx = (uint8_t)idx;
}

void scope_adjust_timebase(scope_state_t *s, int direction)
{
    int idx = (int)s->timebase_idx + direction;
    if (idx < 0) idx = 0;
    if (idx >= TIMEBASE_COUNT) idx = TIMEBASE_COUNT - 1;
    s->timebase_idx = (uint8_t)idx;
}

void scope_adjust_trigger_level(scope_state_t *s, int direction)
{
    s->trigger.level += direction * 5;
    if (s->trigger.level < -100) s->trigger.level = -100;
    if (s->trigger.level > 100) s->trigger.level = 100;
}

void scope_toggle_running(scope_state_t *s)
{
    s->running = !s->running;
}

/* ═══════════════════════════════════════════════════════════════════
 * Cursor operations
 * ═══════════════════════════════════════════════════════════════════ */

void scope_cursor_cycle_mode(void)
{
    scope_cursor_set_mode((cursor_mode_t)((g_scope.cursor.mode + 1) % CURSOR_MODE_COUNT));
}

scope_focus_step_t scope_focus_step(uint8_t focus, uint8_t cursor_mode,
                                    scope_focus_key_t key, bool mask_exists)
{
    scope_focus_step_t r;
    r.focus       = (focus <= SCOPE_FOCUS_MASK) ? focus : (uint8_t)SCOPE_FOCUS_BASE;
    /* The MASK stage exists only while a mask does (cleared under us). */
    if (r.focus == SCOPE_FOCUS_MASK && !mask_exists) r.focus = SCOPE_FOCUS_BASE;
    r.cursor_mode = (cursor_mode < CURSOR_MODE_COUNT) ? cursor_mode : (uint8_t)CURSOR_OFF;
    r.open_menu   = false;

    switch (key) {
    case SCOPE_FKEY_TRIGGER:
        r.focus = (r.focus == SCOPE_FOCUS_TRIGGER) ? SCOPE_FOCUS_BASE : SCOPE_FOCUS_TRIGGER;
        break;
    case SCOPE_FKEY_MOVE:
        if (r.focus == SCOPE_FOCUS_MASK) {
            r.focus = SCOPE_FOCUS_BASE;             /* last stage: arrows back */
        } else if (r.focus != SCOPE_FOCUS_CURSOR) {
            if (r.cursor_mode == CURSOR_OFF) r.cursor_mode = CURSOR_VERTICAL;
            r.focus = SCOPE_FOCUS_CURSOR;
        } else {
            r.cursor_mode = (uint8_t)((r.cursor_mode + 1u) % CURSOR_MODE_COUNT);
            if (r.cursor_mode == CURSOR_OFF)
                r.focus = mask_exists ? SCOPE_FOCUS_MASK : SCOPE_FOCUS_BASE;
        }
        break;
    case SCOPE_FKEY_MENU:
        /* Borrowed arrows go back first, from either borrower — the hint
         * strip says "MENU:Done" for both. Only in BASE does MENU open the
         * menu. (Until 2026-10-02 the cursors kept the arrows and MENU opened
         * the menu, so the only hinted way back was MOVE all the way to Off,
         * which threw the cursors away.) */
        if (r.focus != SCOPE_FOCUS_BASE) r.focus = SCOPE_FOCUS_BASE;
        else                             r.open_menu = true;
        break;
    case SCOPE_FKEY_CHANNEL:
        r.focus = SCOPE_FOCUS_BASE;
        break;
    }
    /* Invariant: the arrows are never owned by cursors that are off. */
    if (r.focus == SCOPE_FOCUS_CURSOR && r.cursor_mode == CURSOR_OFF)
        r.focus = SCOPE_FOCUS_BASE;
    return r;
}

uint8_t scope_focus_effective(uint8_t focus, bool mask_exists)
{
    if (focus > SCOPE_FOCUS_MASK) return SCOPE_FOCUS_BASE;
    if (focus == SCOPE_FOCUS_MASK && !mask_exists) return SCOPE_FOCUS_BASE;
    return focus;
}

bool scope_row2_is_badges(uint8_t cursor_mode)
{
    return cursor_mode == CURSOR_OFF;
}

void scope_cursor_set_mode(cursor_mode_t mode)
{
    cursor_state_t *c = &g_scope.cursor;
    c->mode = (mode < CURSOR_MODE_COUNT) ? mode : CURSOR_OFF;
    if (c->mode == CURSOR_OFF && g_scope.focus == SCOPE_FOCUS_CURSOR)
        g_scope.focus = SCOPE_FOCUS_BASE;

    switch (c->mode) {
    case CURSOR_VERTICAL:    c->active = CURSOR_SEL_V1; break;
    case CURSOR_HORIZONTAL:  c->active = CURSOR_SEL_H1; break;
    case CURSOR_BOTH:        c->active = CURSOR_SEL_V1; break;
    default:                 c->active = CURSOR_SEL_V1; break;
    }
}

void scope_cursor_next_sel(void)
{
    cursor_state_t *c = &g_scope.cursor;

    switch (c->mode) {
    case CURSOR_VERTICAL:
        c->active = (c->active == CURSOR_SEL_V1) ? CURSOR_SEL_V2 : CURSOR_SEL_V1;
        break;
    case CURSOR_HORIZONTAL:
        c->active = (c->active == CURSOR_SEL_H1) ? CURSOR_SEL_H2 : CURSOR_SEL_H1;
        break;
    case CURSOR_BOTH:
        if (c->active == CURSOR_SEL_V1) c->active = CURSOR_SEL_V2;
        else if (c->active == CURSOR_SEL_V2) c->active = CURSOR_SEL_H1;
        else if (c->active == CURSOR_SEL_H1) c->active = CURSOR_SEL_H2;
        else c->active = CURSOR_SEL_V1;
        break;
    default:
        break;
    }
}

void scope_cursor_move(int16_t delta)
{
    cursor_state_t *c = &g_scope.cursor;
    int16_t pos;

    switch (c->active) {
    case CURSOR_SEL_V1:
        pos = (int16_t)c->v1_x + delta;
        if (pos < (int16_t)CURSOR_SCOPE_LEFT) pos = CURSOR_SCOPE_LEFT;
        if (pos > (int16_t)CURSOR_SCOPE_RIGHT) pos = CURSOR_SCOPE_RIGHT;
        c->v1_x = (uint16_t)pos;
        break;
    case CURSOR_SEL_V2:
        pos = (int16_t)c->v2_x + delta;
        if (pos < (int16_t)CURSOR_SCOPE_LEFT) pos = CURSOR_SCOPE_LEFT;
        if (pos > (int16_t)CURSOR_SCOPE_RIGHT) pos = CURSOR_SCOPE_RIGHT;
        c->v2_x = (uint16_t)pos;
        break;
    case CURSOR_SEL_H1:
        pos = (int16_t)c->h1_y + delta;
        if (pos < (int16_t)CURSOR_SCOPE_TOP) pos = CURSOR_SCOPE_TOP;
        if (pos > (int16_t)CURSOR_SCOPE_BOT) pos = CURSOR_SCOPE_BOT;
        c->h1_y = (uint16_t)pos;
        break;
    case CURSOR_SEL_H2:
        pos = (int16_t)c->h2_y + delta;
        if (pos < (int16_t)CURSOR_SCOPE_TOP) pos = CURSOR_SCOPE_TOP;
        if (pos > (int16_t)CURSOR_SCOPE_BOT) pos = CURSOR_SCOPE_BOT;
        c->h2_y = (uint16_t)pos;
        break;
    }
}

static bool g_scope_acquisition_ready = false;

bool scope_acquisition_ready(void)
{
    return g_scope_acquisition_ready;
}

void scope_mark_acquisition_ready(void)
{
    g_scope_acquisition_ready = true;
}
