/*
 * OpenScope 2C53T - The AUTO key's session. See scope_autoset_run.h.
 *
 * Pure: no HAL, no RTOS. The firmware binds the ops to fpga.c and FreeRTOS
 * (input_handler.c); tests/test_scope_autoset_run.c binds them to fakes.
 */

#include "scope_autoset_run.h"
#include "scope_why.h"

#include <stdio.h>
#include <string.h>

const char scope_as_txt_cancel[]   = "AUTO cancelled";
const char scope_as_txt_timeout[]  = "AUTO: no capture";
const char scope_as_txt_not_set[]  = "AUTO: NOT SET";
const char scope_as_txt_level[]    = "AUTO: level NOT SET";
const char scope_as_txt_mask_held[]  = "AUTO: OK resumes first";
const char scope_as_txt_mask_teach[] = "AUTO: mask teaching";
const char scope_as_txt_no_capture[] = "AUTO: no capture yet";

static void put(char *popup, size_t n, const char *text)
{
    if (popup == NULL || n == 0u) return;
    snprintf(popup, n, "%s", text ? text : "");
}

/* Set the phase from the input task. The critical section is the compiler
 * and CPU barrier that publishes every field written before it (the saved
 * settings, the stamp) to the display task, which reads them only after it
 * has seen the new phase. */
static void set_phase(scope_as_run_t *r, const scope_as_ops_t *ops,
                      scope_as_phase_t ph, bool new_epoch)
{
    ops->crit_enter();
    if (new_epoch) r->epoch = (uint8_t)(r->epoch + 1u);
    r->phase = (uint8_t)ph;
    ops->crit_exit();
}

static void stamp(scope_as_run_t *r, const scope_as_ops_t *ops, uint32_t now_ms)
{
    r->gen = (uint8_t)ops->frame_gen();
    r->t0  = (uint16_t)now_ms;
}

/* Put one channel's range back to the user's (relays: plain GPIO). */
static void restore_range(channel_state_t *cs, uint8_t ch, uint8_t want,
                          const scope_as_ops_t *ops)
{
    if (cs->vdiv_idx != want && ops->apply_vdiv(ch, want))
        cs->vdiv_idx = want;
}

static void restore_mode(scope_as_run_t *r, scope_state_t *ss)
{
    ss->trigger.mode = (trigger_mode_t)(r->saved_mode & 0x7Fu);
    ss->running      = (r->saved_mode & SCOPE_AS_SAVED_RUNNING) != 0u;
}

void scope_as_start(scope_as_run_t *r, scope_state_t *ss, const scope_as_ops_t *ops,
                    uint32_t now_ms, char *popup, size_t n)
{
    put(popup, n, "");
    if (scope_as_busy(r)) return;

    r->saved_r1   = ss->ch1.vdiv_idx;
    r->saved_r2   = ss->ch2.vdiv_idx;
    r->saved_tb   = ops->rate_in_force();
    r->saved_mode = (uint8_t)((uint8_t)ss->trigger.mode & 0x7Fu) |
                    (ss->running ? SCOPE_AS_SAVED_RUNNING : 0u);

    /* The acquisition task reads trigger.mode directly (fpga.c), so AUTO
     * needs no register write. RUN: STOP only stops the periodic redraw, and
     * the passes need the screen to follow. */
    ss->trigger.mode = TRIG_AUTO;
    ss->running      = true;

    stamp(r, ops, now_ms);
    set_phase(r, ops, SCOPE_AS_START, true);
    put(popup, n, scope_why_autoset_title(SCOPE_AUTOSET_AGAIN));
}

void scope_as_cancel(scope_as_run_t *r, scope_state_t *ss, const scope_as_ops_t *ops,
                     const char *text, char *popup, size_t n)
{
    put(popup, n, "");
    if (!scope_as_busy(r)) return;

    /* First: no display result may land from here on. */
    set_phase(r, ops, SCOPE_AS_IDLE, true);

    restore_range(&ss->ch1, 1u, r->saved_r1, ops);
    restore_range(&ss->ch2, 2u, r->saved_r2, ops);

    bool not_set = false;
    if (ops->rate_in_force() != r->saved_tb) {
        if (ops->apply_timebase(r->saved_tb)) {
            ss->timebase_idx = r->saved_tb;
        } else {
            /* The label must name the code in force (EXP-17 shape). */
            ss->timebase_idx = ops->rate_in_force();
            not_set = true;
        }
    } else {
        ss->timebase_idx = r->saved_tb;
    }
    restore_mode(r, ss);
    put(popup, n, not_set ? scope_as_txt_not_set : text);
}

void scope_as_display_tick(scope_as_run_t *r, const scope_state_t *ss, const scope_as_ops_t *ops)
{
    const uint8_t ph = r->phase;
    const uint8_t ep = r->epoch;

    if (ph == SCOPE_AS_START) {
        /* The session struct is this task's alone: begin it here, so a
         * restart can never re-initialise it under a running step. */
        ops->begin(&r->as, r->saved_r1, r->saved_r2, r->saved_tb);
        ops->crit_enter();
        if (r->phase == SCOPE_AS_START && r->epoch == ep)
            r->phase = SCOPE_AS_MEASURE;
        ops->crit_exit();
        return;
    }
    if (ph != SCOPE_AS_MEASURE) return;

    /* Fresh: two commits after the stamp, and not mid-commit (odd). */
    const uint32_t g = ops->frame_gen();
    if ((g & 1u) != 0u || (uint8_t)((uint8_t)g - r->gen) < SCOPE_AS_FRESH_GENS)
        return;

    scope_autoset_in_t in;
    memset(&in, 0, sizeof in);
    if (!ops->measure(ss, &in)) return;
    in.tb_code = ops->rate_in_force();
    in.tables  = NULL;

    scope_autoset_out_t tmp;
    (void)ops->step(&r->as, &in, &tmp);

    ops->crit_enter();
    if (r->phase == SCOPE_AS_MEASURE && r->epoch == ep) {
        r->out   = tmp;
        r->phase = SCOPE_AS_APPLY;
    }
    ops->crit_exit();
}

/* The terminal pass: trigger, mode, popup. */
static void finish(scope_as_run_t *r, scope_state_t *ss, const scope_as_ops_t *ops,
                   scope_autoset_out_t *o, char *popup, size_t n)
{
    bool placed = false, level_refused = false;

    if (o->status == SCOPE_AUTOSET_DONE || o->status == SCOPE_AUTOSET_CLIPPED) {
        if (o->trig_valid)
            ss->trigger.source = (trigger_source_t)o->trig_source;
        int16_t lv;
        /* The only way to the level: it ORs F_TRIG_CLAMPED into o->flags
         * when the control cannot reach the code, and refuses a CH2 source
         * (reg 0x08 is measured on CH1 only). */
        if (scope_autoset_trigger_level(o, ops->code_from_level, &lv)) {
            if (ops->apply_trigger_level(lv)) {
                ss->trigger.level = lv;
                placed = (o->flags & SCOPE_AUTOSET_F_TRIG_CLAMPED) == 0u;
            } else {
                level_refused = true;    /* the register kept the old level */
            }
        }
        /* A CH2 source: trigger.source only, the level stays — the software
         * trigger thresholds at the record's own midline plus the offset. */
    }

    const trigger_mode_t saved = (trigger_mode_t)(r->saved_mode & 0x7Fu);
    bool kept_auto = false;
    if (o->status == SCOPE_AUTOSET_NO_SIGNAL || placed || saved == TRIG_AUTO) {
        ss->trigger.mode = saved;
    } else {
        ss->trigger.mode = TRIG_AUTO;     /* see the header: ENDINGS */
        kept_auto = true;
    }
    /* RUN stays on for a result (it is what the user asked to see); only a
     * no-signal ending gives the user's RUN/STOP back with the rest. */
    if (o->status == SCOPE_AUTOSET_NO_SIGNAL)
        ss->running = (r->saved_mode & SCOPE_AS_SAVED_RUNNING) != 0u;

    set_phase(r, ops, SCOPE_AS_IDLE, false);

    if (level_refused) {
        put(popup, n, scope_as_txt_level);
    } else if (kept_auto) {
        char t[SCOPE_AS_POPUP_MAX];
        snprintf(t, sizeof t, "%s, Trig Auto", scope_why_autoset_title(o->status));
        put(popup, n, t);
    } else {
        put(popup, n, scope_why_autoset_title(o->status));
    }
}

void scope_as_input_tick(scope_as_run_t *r, scope_state_t *ss, const scope_as_ops_t *ops,
                         uint32_t now_ms, bool still_valid, char *popup, size_t n)
{
    put(popup, n, "");
    const uint8_t ph = r->phase;
    if (ph == SCOPE_AS_IDLE) return;

    if (!still_valid) {
        scope_as_cancel(r, ss, ops, scope_as_txt_cancel, popup, n);
        return;
    }
    if (ph == SCOPE_AS_START || ph == SCOPE_AS_MEASURE) {
        if ((uint16_t)((uint16_t)now_ms - r->t0) > SCOPE_AS_PASS_TIMEOUT_MS)
            scope_as_cancel(r, ss, ops, scope_as_txt_timeout, popup, n);
        return;
    }

    /* APPLY: the display task is done with r->out until we leave APPLY. */
    scope_autoset_out_t o = r->out;

    /* Ranges: relays, plain GPIO, no pause. */
    if (o.range_idx[0] != ss->ch1.vdiv_idx && ops->apply_vdiv(1u, o.range_idx[0]))
        ss->ch1.vdiv_idx = o.range_idx[0];
    if (o.range_idx[1] != ss->ch2.vdiv_idx && ops->apply_vdiv(2u, o.range_idx[1]))
        ss->ch2.vdiv_idx = o.range_idx[1];

    /* Timebase: compared with the code IN FORCE, not the display label. One
     * pause; if refused, end now without a second write this tick (another
     * pause could reach the input task's 2 s health deadline). */
    if (o.tb_code != ops->rate_in_force()) {
        if (ops->apply_timebase(o.tb_code)) {
            ss->timebase_idx = o.tb_code;
        } else {
            set_phase(r, ops, SCOPE_AS_IDLE, true);
            ss->timebase_idx = ops->rate_in_force();
            restore_range(&ss->ch1, 1u, r->saved_r1, ops);
            restore_range(&ss->ch2, 2u, r->saved_r2, ops);
            restore_mode(r, ss);
            put(popup, n, scope_as_txt_not_set);
            return;
        }
    }

    if (o.status == SCOPE_AUTOSET_AGAIN) {
        stamp(r, ops, now_ms);
        const uint8_t pass = r->as.pass;          /* display is parked in APPLY */
        set_phase(r, ops, SCOPE_AS_MEASURE, false);
        char t[SCOPE_AS_POPUP_MAX];
        snprintf(t, sizeof t, "AUTO %u/%u", (unsigned)pass, (unsigned)SCOPE_AUTOSET_MAX_PASSES);
        put(popup, n, t);
        return;
    }
    finish(r, ss, ops, &o, popup, n);
}
