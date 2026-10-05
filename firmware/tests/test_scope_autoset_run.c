/*
 * Host tests for the AUTO key's session (src/ui/scope_autoset_run.c): the
 * two-task recipe of docs/ux-phase-1/scope-logic.md ("Binding"), driven with
 * fake hardware, a fake clock and a scripted decision step — plus one run
 * through the REAL scope_autoset_begin/_step on flat records.
 *
 * What is pinned:
 *   1. Who writes: the display tick never calls a hardware writer (each fake
 *      writer counts calls made while the "display task" is running).
 *   2. Phases: START -> MEASURE only on the display side, MEASURE -> APPLY
 *      only on a FRESH record (>= 4 generations after the stamp, even), the
 *      input side applies and moves on.
 *   3. The epoch: a cancel + restart that lands while the display task is
 *      inside begin() must not let the old begin stand (stale saved ranges).
 *   4. At most one pausing write (timebase OR trigger level) per input tick.
 *   5. Endings: cancel / timeout (6000 ms, 16-bit wrap) / a mode change /
 *      a refused timebase all restore ranges, timebase, trigger mode and
 *      RUN/STOP; NO_SIGNAL restores; DONE keeps the result; the "stay in AUTO"
 *      exception for NORMAL/SINGLE when the level was not placed (CH2 source,
 *      clamped, refused, UNSETTLED).
 *   6. Every popup fits the 200-px popup box (font_medium <= 192 px; the box
 *      falls back from font_large to font_medium).
 *
 * NEGATIVE CONTROLS: the writer-from-display detector, the one-pause checker
 * and the restore checker are each run against a deliberately wrong trace
 * and must flag it. Source mutants of scope_autoset_run.c (run on scratch
 * copies, not in this binary) are listed in the binding's commit message.
 */

#include "../src/ui/scope_autoset_run.h"
#include "../src/ui/scope_why.h"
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
 * Fakes
 * ═══════════════════════════════════════════════════════════════════ */

static struct {
    uint8_t  range[3];          /* [1], [2]: relay range in force              */
    uint8_t  code;              /* reg 0x01 in force                           */
    int      level;             /* last level written                          */
    uint32_t gen;               /* frame generation                            */
    bool     refuse_tb, refuse_level;
    int      vdiv_calls, tb_calls, level_calls;
    int      writes_from_display;
    bool     in_display;
    int      crit_depth, crit_bad;
    /* scripted step */
    scope_autoset_out_t script[8];
    int      n_script, next;
    int      begin_calls;
    uint8_t  begin_r1, begin_r2, begin_tb;
    void   (*during_begin)(void);  /* simulates the input task preempting */
} F;

static bool f_vdiv(uint8_t ch, uint8_t idx)
{
    F.vdiv_calls++;
    if (F.in_display) F.writes_from_display++;
    if (ch < 1 || ch > 2) return false;
    F.range[ch] = idx;
    return true;
}
static bool f_tb(uint8_t code)
{
    F.tb_calls++;
    if (F.in_display) F.writes_from_display++;
    if (F.refuse_tb) return false;
    F.code = code;
    return true;
}
static bool f_level(int level)
{
    F.level_calls++;
    if (F.in_display) F.writes_from_display++;
    if (F.refuse_level) return false;
    F.level = level;
    return true;
}
/* fpga.c's map: 128 + level*256/206, saturating at 4..252. */
static uint8_t f_code_from_level(int level)
{
    int c = 128 + level * 256 / 206;
    if (c < 0) c = 0;
    if (c > 255) c = 255;
    return (uint8_t)c;
}
static uint8_t  f_rate(void) { return F.code; }
static uint32_t f_gen(void)  { return F.gen; }
static bool f_measure(const scope_state_t *ss, scope_autoset_in_t *in)
{
    in->ch[0].enabled = ss->ch1.enabled;
    in->ch[1].enabled = ss->ch2.enabled;
    in->ch[0].range_idx = ss->ch1.vdiv_idx;
    in->ch[1].range_idx = ss->ch2.vdiv_idx;
    return true;
}
static void f_enter(void) { F.crit_depth++; if (F.crit_depth != 1) F.crit_bad++; }
static void f_exit(void)  { F.crit_depth--; if (F.crit_depth != 0) F.crit_bad++; }

static void f_begin(scope_autoset_session_t *s, uint8_t r1, uint8_t r2, uint8_t tb)
{
    memset(s, 0, sizeof *s);
    F.begin_calls++;
    F.begin_r1 = r1; F.begin_r2 = r2; F.begin_tb = tb;
    if (F.during_begin) { void (*fn)(void) = F.during_begin; F.during_begin = NULL; fn(); }
}
static scope_autoset_status_t f_step(scope_autoset_session_t *s, const scope_autoset_in_t *in,
                                     scope_autoset_out_t *out)
{
    (void)in;
    s->pass++;
    if (F.next < F.n_script) *out = F.script[F.next++];
    else { memset(out, 0, sizeof *out); out->status = SCOPE_AUTOSET_UNSETTLED; }
    return out->status;
}

static const scope_as_ops_t OPS = {
    f_vdiv, f_tb, f_level, f_code_from_level, f_rate, f_gen, f_measure,
    f_enter, f_exit, f_begin, f_step,
};

static scope_state_t SS;
static scope_as_run_t R;
static char POP[SCOPE_AS_POPUP_MAX];

static void reset_world(void)
{
    memset(&F, 0, sizeof F);
    memset(&R, 0, sizeof R);
    memset(&SS, 0, sizeof SS);
    SS.ch1.enabled = true; SS.ch2.enabled = true;
    SS.ch1.vdiv_idx = 5;   SS.ch2.vdiv_idx = 6;
    F.range[1] = 5;        F.range[2] = 6;
    SS.timebase_idx = 0x08; F.code = 0x08;
    SS.trigger.mode = TRIG_NORMAL;
    SS.trigger.level = 0;
    SS.running = false;
    F.gen = 100;
}

static scope_autoset_out_t out_of(scope_autoset_status_t st, uint8_t r1, uint8_t r2, uint8_t tb)
{
    scope_autoset_out_t o;
    memset(&o, 0, sizeof o);
    o.status = st;
    o.range_idx[0] = r1; o.range_idx[1] = r2; o.tb_code = tb;
    return o;
}

static scope_autoset_out_t done_ch1(uint8_t r1, uint8_t r2, uint8_t tb, uint8_t record_mid)
{
    scope_autoset_out_t o = out_of(SCOPE_AUTOSET_DONE, r1, r2, tb);
    o.trig_valid = true;
    o.trig_source = TRIG_SRC_CH1;
    o.trig_record_code = record_mid;
    /* As the step does: reg = mid + 28, saturating at 255 with the flag. */
    const int reg = record_mid + SCOPE_AUTOSET_TRIG_OFFSET_CODES;
    o.trig_reg_code = (uint8_t)(reg > 255 ? 255 : reg);
    if (reg > 255) o.flags |= SCOPE_AUTOSET_F_TRIG_CLAMPED;
    return o;
}

static void display_tick(void)
{
    F.in_display = true;
    scope_as_display_tick(&R, &SS, &OPS);
    F.in_display = false;
}

static void input_tick(uint32_t now, bool valid)
{
    scope_as_input_tick(&R, &SS, &OPS, now, valid, POP, sizeof POP);
}

/* Run passes until idle or a guard; returns the max pausing writes seen in
 * any one input tick. */
static int run_to_end(uint32_t *now)
{
    int max_pauses = 0;
    for (int guard = 0; guard < 64 && scope_as_busy(&R); guard++) {
        display_tick();                 /* START -> MEASURE, or waits    */
        F.gen += 4;                     /* two fresh commits             */
        display_tick();                 /* MEASURE -> APPLY              */
        const int before = F.tb_calls + F.level_calls;
        input_tick(*now, true);
        const int p = F.tb_calls + F.level_calls - before;
        if (p > max_pauses) max_pauses = p;
        *now += 300;
    }
    return max_pauses;
}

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
/* scope_ui.c draw_popup_box: font_large if <= POPUP_W - 8 (192), else
 * font_medium, which must then fit too. */
static int popup_fits(const char *t)
{
    return width_px(t, &font_large) <= 192u || width_px(t, &font_medium) <= 192u;
}

/* ═══════════════════════════════════════════════════════════════════
 * Tests
 * ═══════════════════════════════════════════════════════════════════ */

static void test_happy_path(void)
{
    reset_world();
    F.script[0] = out_of(SCOPE_AUTOSET_AGAIN, 7, 6, 0x0D);
    F.script[1] = done_ch1(7, 6, 0x0D, 120);
    F.n_script = 2;
    uint32_t now = 1000;

    scope_as_start(&R, &SS, &OPS, now, POP, sizeof POP);
    CHECK(R.phase == SCOPE_AS_START, "start -> START");
    CHECK(strcmp(POP, "AUTO...") == 0, "start popup: \"%s\"", POP);
    CHECK(SS.trigger.mode == TRIG_AUTO && SS.running, "AUTO forces trigger AUTO and RUN");
    CHECK(R.saved_r1 == 5 && R.saved_r2 == 6 && R.saved_tb == 0x08, "saved user settings");

    display_tick();
    CHECK(R.phase == SCOPE_AS_MEASURE && F.begin_calls == 1 &&
          F.begin_r1 == 5 && F.begin_r2 == 6 && F.begin_tb == 0x08, "display begins the session");

    display_tick();
    CHECK(R.phase == SCOPE_AS_MEASURE, "no fresh record: still MEASURE");
    F.gen += 2;  display_tick();
    CHECK(R.phase == SCOPE_AS_MEASURE, "one commit is not enough (may straddle the apply)");
    F.gen += 1;  display_tick();
    CHECK(R.phase == SCOPE_AS_MEASURE, "odd generation = commit in progress");
    F.gen += 1;  display_tick();
    CHECK(R.phase == SCOPE_AS_APPLY, "two commits after the stamp: APPLY");

    input_tick(now + 100, true);
    CHECK(F.range[1] == 7 && SS.ch1.vdiv_idx == 7, "range applied then stored");
    CHECK(F.code == 0x0D && SS.timebase_idx == 0x0D, "timebase applied then stored");
    CHECK(R.phase == SCOPE_AS_MEASURE, "AGAIN -> MEASURE");
    CHECK(strcmp(POP, "AUTO 1/8") == 0, "pass popup: \"%s\"", POP);

    F.gen += 4; display_tick();
    const int tb_before = F.tb_calls;
    input_tick(now + 400, true);
    CHECK(F.tb_calls == tb_before, "terminal pass: timebase already in force, no write");
    CHECK(F.level_calls == 1, "terminal pass: one level write");
    CHECK(SS.trigger.level == F.level && SS.trigger.source == TRIG_SRC_CH1, "level and source stored");
    CHECK(f_code_from_level(SS.trigger.level) >= 120 + 28 - 1 &&
          f_code_from_level(SS.trigger.level) <= 120 + 28 + 1, "level reaches mid + 28");
    CHECK(SS.trigger.mode == TRIG_NORMAL, "level placed: the user's NORMAL comes back");
    CHECK(SS.running, "a result keeps RUN");
    CHECK(R.phase == SCOPE_AS_IDLE && strcmp(POP, "AUTO done") == 0, "done: \"%s\"", POP);
    CHECK(F.writes_from_display == 0, "the display task wrote hardware %d time(s)", F.writes_from_display);
    CHECK(F.crit_bad == 0 && F.crit_depth == 0, "critical sections balanced");
}

/* 3. The epoch: input cancels and restarts (new saved ranges) while the
 * display is inside begin(); the display must not move that stale begin to
 * MEASURE, and must begin again with the NEW values. */
static void restart_during_begin(void)
{
    char pb[SCOPE_AS_POPUP_MAX];
    scope_as_cancel(&R, &SS, &OPS, scope_as_txt_cancel, pb, sizeof pb);
    SS.ch1.vdiv_idx = 4; F.range[1] = 4;
    scope_as_start(&R, &SS, &OPS, 2000, pb, sizeof pb);
}

static void test_epoch(void)
{
    reset_world();
    scope_as_start(&R, &SS, &OPS, 1000, POP, sizeof POP);
    F.during_begin = restart_during_begin;
    display_tick();
    CHECK(R.phase == SCOPE_AS_START, "stale begin must not reach MEASURE (phase %u)", R.phase);
    display_tick();
    CHECK(R.phase == SCOPE_AS_MEASURE && F.begin_calls == 2 && F.begin_r1 == 4,
          "the new session is begun with the new saved range (calls %d, r1 %u)",
          F.begin_calls, F.begin_r1);

    /* A step result computed for a cancelled session is dropped. */
    reset_world();
    F.script[0] = out_of(SCOPE_AUTOSET_AGAIN, 9, 9, 0x10);
    F.n_script = 1;
    scope_as_start(&R, &SS, &OPS, 1000, POP, sizeof POP);
    display_tick();
    F.gen += 4;
    const uint8_t ep = R.epoch;
    scope_as_cancel(&R, &SS, &OPS, scope_as_txt_cancel, POP, sizeof POP);
    CHECK(R.epoch != ep, "cancel bumps the epoch");
    display_tick();
    CHECK(R.phase == SCOPE_AS_IDLE && F.range[1] == 5, "cancelled: nothing applied");
}

/* 5. Restores. */
static int user_settings_back(void)
{
    return SS.ch1.vdiv_idx == 5 && SS.ch2.vdiv_idx == 6 && F.range[1] == 5 && F.range[2] == 6 &&
           F.code == 0x08 && SS.timebase_idx == 0x08 &&
           SS.trigger.mode == TRIG_NORMAL && !SS.running;
}

static void one_again_pass(uint32_t now)
{
    F.script[0] = out_of(SCOPE_AUTOSET_AGAIN, 8, 9, 0x10);
    F.n_script = 1;
    scope_as_start(&R, &SS, &OPS, now, POP, sizeof POP);
    display_tick();
    F.gen += 4; display_tick();
    input_tick(now + 50, true);
}

static void test_cancel_timeout_invalid(void)
{
    reset_world();
    one_again_pass(1000);
    CHECK(F.range[1] == 8 && F.code == 0x10, "setup: a pass was applied");
    scope_as_cancel(&R, &SS, &OPS, scope_as_txt_cancel, POP, sizeof POP);
    CHECK(user_settings_back(), "cancel restores ranges, timebase, mode, STOP");
    CHECK(strcmp(POP, "AUTO cancelled") == 0, "cancel popup: \"%s\"", POP);

    /* A refused timebase restore: the label must name the code in force. */
    reset_world();
    one_again_pass(1000);
    F.refuse_tb = true;
    scope_as_cancel(&R, &SS, &OPS, scope_as_txt_cancel, POP, sizeof POP);
    CHECK(SS.timebase_idx == F.code && F.code == 0x10, "refused restore: label = code in force");
    CHECK(strcmp(POP, "AUTO: NOT SET") == 0, "refused restore popup: \"%s\"", POP);

    /* Timeout: > 6000 ms without a fresh record; exactly 6000 is not yet. */
    reset_world();
    scope_as_start(&R, &SS, &OPS, 1000, POP, sizeof POP);
    display_tick();
    input_tick(1000 + SCOPE_AS_PASS_TIMEOUT_MS, true);
    CHECK(R.phase == SCOPE_AS_MEASURE, "6000 ms is not a timeout yet");
    input_tick(1000 + SCOPE_AS_PASS_TIMEOUT_MS + 1, true);
    CHECK(R.phase == SCOPE_AS_IDLE && user_settings_back(), "timeout ends and restores");
    CHECK(strcmp(POP, "AUTO: no capture") == 0, "timeout popup: \"%s\"", POP);

    /* The stamp is 16 bits: a start just before the wrap still times out. */
    reset_world();
    scope_as_start(&R, &SS, &OPS, 65000u, POP, sizeof POP);
    input_tick(65000u + 3000u, true);
    CHECK(R.phase == SCOPE_AS_START, "3 s across the 16-bit wrap is not a timeout");
    input_tick(65000u + SCOPE_AS_PASS_TIMEOUT_MS + 1u, true);
    CHECK(R.phase == SCOPE_AS_IDLE, "timeout across the 16-bit wrap");

    /* Generation stuck at 0 (staging alloc failed): only the timeout ends it. */
    reset_world();
    F.gen = 0;
    scope_as_start(&R, &SS, &OPS, 0, POP, sizeof POP);
    for (uint32_t t = 0; t <= 6000; t += 100) { display_tick(); input_tick(t, true); }
    CHECK(R.phase == SCOPE_AS_MEASURE, "stuck generation: waits");
    input_tick(6200, true);
    CHECK(R.phase == SCOPE_AS_IDLE, "stuck generation: the timeout ends it");

    /* The view or mode changed under it. */
    reset_world();
    one_again_pass(1000);
    input_tick(1200, false);
    CHECK(R.phase == SCOPE_AS_IDLE && user_settings_back(), "mode/view change cancels and restores");

    /* A refused timebase on an AGAIN pass ends the session, no second
     * pausing write in that tick, settings back. */
    reset_world();
    F.script[0] = out_of(SCOPE_AUTOSET_AGAIN, 8, 9, 0x10);
    F.n_script = 1;
    F.refuse_tb = true;
    scope_as_start(&R, &SS, &OPS, 1000, POP, sizeof POP);
    display_tick(); F.gen += 4; display_tick();
    input_tick(1100, true);
    CHECK(R.phase == SCOPE_AS_IDLE, "refused timebase ends the session");
    CHECK(F.tb_calls == 1 && F.level_calls == 0, "one pausing write in that tick (tb %d, lvl %d)",
          F.tb_calls, F.level_calls);
    CHECK(SS.timebase_idx == F.code && SS.ch1.vdiv_idx == 5 && SS.ch2.vdiv_idx == 6 &&
          SS.trigger.mode == TRIG_NORMAL, "refused timebase: label in force, ranges and mode back");
    CHECK(strcmp(POP, "AUTO: NOT SET") == 0, "popup: \"%s\"", POP);

    /* Idle: cancel and ticks are no-ops. */
    reset_world();
    scope_as_cancel(&R, &SS, &OPS, scope_as_txt_cancel, POP, sizeof POP);
    input_tick(5, true);
    CHECK(POP[0] == '\0' && F.vdiv_calls == 0 && F.tb_calls == 0, "idle session does nothing");
}

/* The "stay in AUTO" exception and the other terminal statuses. */
static void terminal_with(scope_autoset_out_t o, trigger_mode_t user_mode)
{
    reset_world();
    SS.trigger.mode = user_mode;
    F.script[0] = o;
    F.n_script = 1;
    scope_as_start(&R, &SS, &OPS, 1000, POP, sizeof POP);
    display_tick(); F.gen += 4; display_tick();
    input_tick(1100, true);
}

static void test_trigger_mode_endings(void)
{
    terminal_with(done_ch1(5, 6, 0x08, 100), TRIG_SINGLE);
    CHECK(SS.trigger.mode == TRIG_SINGLE && strcmp(POP, "AUTO done") == 0,
          "placed level: SINGLE comes back (\"%s\")", POP);

    scope_autoset_out_t ch2 = done_ch1(5, 6, 0x08, 100);
    ch2.trig_source = TRIG_SRC_CH2;
    ch2.flags |= SCOPE_AUTOSET_F_TRIG_SOFT_ONLY;
    terminal_with(ch2, TRIG_NORMAL);
    CHECK(F.level_calls == 0 && SS.trigger.level == 0, "CH2 source: reg 0x08 untouched");
    CHECK(SS.trigger.source == TRIG_SRC_CH2, "CH2 source: the software source is set");
    CHECK(SS.trigger.mode == TRIG_AUTO && strstr(POP, "Trig Auto"), "CH2 source keeps AUTO: \"%s\"", POP);

    terminal_with(ch2, TRIG_AUTO);
    CHECK(SS.trigger.mode == TRIG_AUTO && strstr(POP, "Trig Auto") == NULL,
          "user was on AUTO: nothing to say (\"%s\")", POP);

    terminal_with(done_ch1(5, 6, 0x08, 240), TRIG_NORMAL);     /* reg 268 -> 255, flagged */
    CHECK(SS.trigger.mode == TRIG_AUTO, "saturated level (clamped): stays AUTO");
    terminal_with(done_ch1(5, 6, 0x08, 226), TRIG_NORMAL);     /* reg 254: control tops at 252 */
    CHECK(SS.trigger.mode == TRIG_AUTO && F.level_calls == 1,
          "unreachable code: the nearest level is written, the mode stays AUTO");

    reset_world();
    F.refuse_level = true;
    SS.trigger.mode = TRIG_NORMAL;
    F.script[0] = done_ch1(5, 6, 0x08, 100);
    F.n_script = 1;
    scope_as_start(&R, &SS, &OPS, 1000, POP, sizeof POP);
    display_tick(); F.gen += 4; display_tick();
    input_tick(1100, true);
    CHECK(SS.trigger.level == 0 && SS.trigger.mode == TRIG_AUTO, "refused level: kept, AUTO");
    CHECK(strcmp(POP, "AUTO: level NOT SET") == 0, "refused level popup: \"%s\"", POP);

    terminal_with(out_of(SCOPE_AUTOSET_UNSETTLED, 5, 6, 0x08), TRIG_NORMAL);
    CHECK(SS.trigger.mode == TRIG_AUTO && strstr(POP, "unsettled"), "UNSETTLED keeps AUTO: \"%s\"", POP);
    CHECK(F.level_calls == 0, "UNSETTLED writes no level");

    /* NO_SIGNAL: the step's output carries the user's ranges/timebase; the
     * mode and RUN/STOP come back too. */
    terminal_with(out_of(SCOPE_AUTOSET_NO_SIGNAL, 5, 6, 0x08), TRIG_NORMAL);
    CHECK(user_settings_back(), "NO_SIGNAL restores everything");
    CHECK(strcmp(POP, "AUTO: no signal") == 0, "popup: \"%s\"", POP);
}

/* 4. One pausing write per input tick, over a longer scripted run. */
static void test_one_pause_per_tick(void)
{
    reset_world();
    F.script[0] = out_of(SCOPE_AUTOSET_AGAIN, 7, 6, 0x0D);
    F.script[1] = out_of(SCOPE_AUTOSET_AGAIN, 7, 7, 0x0B);
    F.script[2] = out_of(SCOPE_AUTOSET_AGAIN, 6, 7, 0x0C);
    F.script[3] = done_ch1(6, 7, 0x0C, 128);
    F.n_script = 4;
    uint32_t now = 1000;
    scope_as_start(&R, &SS, &OPS, now, POP, sizeof POP);
    const int max_pauses = run_to_end(&now);
    CHECK(!scope_as_busy(&R), "run ended");
    CHECK(max_pauses == 1, "at most one pausing write per tick (saw %d)", max_pauses);
    CHECK(F.writes_from_display == 0, "display wrote hardware");
}

/* The real decision module on flat records: NO SIGNAL, settings back. */
static uint8_t flat_rec[1024];
static bool real_measure(const scope_state_t *ss, scope_autoset_in_t *in)
{
    memset(flat_rec, 128, sizeof flat_rec);
    scope_autoset_chan_from_record(flat_rec, sizeof flat_rec, ss->ch1.enabled, ss->ch1.vdiv_idx,
                                   scope_timebase_sample_rate(F.code), &in->ch[0]);
    scope_autoset_chan_from_record(flat_rec, sizeof flat_rec, ss->ch2.enabled, ss->ch2.vdiv_idx,
                                   scope_timebase_sample_rate(F.code), &in->ch[1]);
    return true;
}

static void test_real_module_no_signal(void)
{
    reset_world();
    scope_as_ops_t ops = OPS;
    ops.measure = real_measure;
    ops.begin   = scope_autoset_begin;
    ops.step    = scope_autoset_step;
    uint32_t now = 1000;
    scope_as_start(&R, &SS, &ops, now, POP, sizeof POP);
    int ticks = 0;
    for (; ticks < 40 && scope_as_busy(&R); ticks++) {
        F.in_display = true;  scope_as_display_tick(&R, &SS, &ops);  F.in_display = false;
        F.gen += 4;
        F.in_display = true;  scope_as_display_tick(&R, &SS, &ops);  F.in_display = false;
        scope_as_input_tick(&R, &SS, &ops, now, true, POP, sizeof POP);
        now += 300;
    }
    CHECK(!scope_as_busy(&R), "real module did not end in %d ticks", ticks);
    CHECK(strcmp(POP, "AUTO: no signal") == 0, "flat records end NO SIGNAL (\"%s\")", POP);
    CHECK(user_settings_back(), "NO SIGNAL put the user's settings back");
    CHECK(F.writes_from_display == 0, "display wrote hardware");
}

static void test_popups_fit(void)
{
    const char *fixed[] = { scope_as_txt_cancel, scope_as_txt_timeout, scope_as_txt_not_set,
                            scope_as_txt_level, scope_as_txt_mask_held, scope_as_txt_mask_teach,
                            scope_as_txt_no_capture, "AUTO 8/8" };
    for (unsigned i = 0; i < sizeof fixed / sizeof fixed[0]; i++)
        CHECK(popup_fits(fixed[i]), "\"%s\" does not fit the popup", fixed[i]);
    const scope_autoset_status_t st[] = { SCOPE_AUTOSET_AGAIN, SCOPE_AUTOSET_DONE, SCOPE_AUTOSET_NO_SIGNAL,
                                          SCOPE_AUTOSET_CLIPPED, SCOPE_AUTOSET_UNSETTLED };
    for (unsigned i = 0; i < 5; i++) {
        char t[SCOPE_AS_POPUP_MAX];
        snprintf(t, sizeof t, "%s, Trig Auto", scope_why_autoset_title(st[i]));
        CHECK(popup_fits(scope_why_autoset_title(st[i])) && popup_fits(t), "\"%s\" does not fit", t);
        CHECK(strlen(t) < SCOPE_AS_POPUP_MAX, "\"%s\" truncated", t);
    }
}

static void test_negative_controls(void)
{
    /* The writer detector: a "display" that writes a relay must be seen. */
    reset_world();
    F.in_display = true;
    (void)f_vdiv(1, 3);
    F.in_display = false;
    CHECK(F.writes_from_display == 1, "negative control: a display-side write must be counted");

    /* The one-pause checker: a tick that writes timebase AND level. */
    reset_world();
    const int before = F.tb_calls + F.level_calls;
    (void)f_tb(0x0B); (void)f_level(10);
    CHECK(F.tb_calls + F.level_calls - before == 2,
          "negative control: two pausing writes in one tick must be visible");

    /* The restore checker: settings left at the pass's values. */
    reset_world();
    one_again_pass(1000);
    CHECK(!user_settings_back(), "negative control: un-restored settings must be flagged");

    /* The popup checker rejects a line wider than the box. */
    CHECK(!popup_fits("AUTO: timebase set from edge count"),
          "negative control: an over-wide popup must be rejected");
}

/* Body of the test, run once per font family (main below). */
static int test_body(void)
{
    test_happy_path();
    test_epoch();
    test_cancel_timeout_invalid();
    test_trigger_mode_endings();
    test_one_pause_per_tick();
    test_real_module_no_signal();
    test_popups_fit();
    test_negative_controls();

    if (failures == 0) {
        printf("test_scope_autoset_run: all %d checks passed\n", checks);
        return 0;
    }
    printf("test_scope_autoset_run: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
}

int main(void)
{
    return font_test_each_family(test_body);
}
