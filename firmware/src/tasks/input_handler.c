/*
 * OpenScope 2C53T - Input Handler
 *
 * All button-to-action mapping logic lives here.
 * The input task (in main.c) handles GPIO polling and debounce,
 * then calls input_handle_button() for the actual logic.
 *
 * Who gets a key, in order:
 *   1. POWER, always (power-off countdown; MENU+POWER -> factory IAP).
 *   2. The menu, while it is open (current_mode == MODE_SETTINGS):
 *      menu_tree.c.
 *   3. The scope TIME view: scope_time_key() below, the key map of the UX
 *      proposal 2026-10-02, section 2 (arrows = V/div and time/div unless a
 *      function key borrowed them; the bottom bar and the hint strip say who
 *      has them).
 *   4. The signal generator and the meter: siggen_key() / meter_key() below,
 *      which run the pure key maps of siggen_form.c and meter_keys.c. Keys
 *      they do not own (POWER; AUTO and SAVE in the meter) fall through.
 *   5. Everything else (spectrum/XY views): the switch.
 * Before all of them: while AUTO (autoset) runs, ANY key cancels it and
 * restores the user's settings (scope_autoset_run.h); POWER then keeps its
 * meaning, every other key does nothing else.
 */

#include "../ui/scope_mask.h"
#include "input_handler.h"
#include "ui.h"
#include "lcd.h"
#include "font.h"
#include "scope_state.h"
#include "scope_cal.h"
#include "../ui/scope_timebase.h"
#include "signal_gen.h"
#include "siggen_ui.h"
#include "meter_ui.h"
#include "meter_keys.h"
#include "theme.h"
#include "math_channel.h"
#include "component_test.h"
#include "persistence.h"
#include "shared_mem.h"
#ifdef FEATURE_FFT
#include "fft_live.h"
#endif
#include "fpga.h"
#include "meter_autoselect.h"
#include "at32f403a_407.h"
#include "button_scan.h"
#include "settings_store.h"
#include "system_ctl.h"
#include "screenshot_store.h"
#include "menu_tree.h"
#include "scope_keys.h"
#include "scope_autoset_run.h"
#include "task.h"
#include <stdio.h>
#include <string.h>

/* MENU is bit 9 in the raw button-scan state (button_scan.c). */
#define BTN_SCAN_MENU_MASK  0x0200u

/* ── Settings persistence hooks ──────────────────────────────────────
 * The input task is the only thing that changes settings, so it is also what
 * decides when they are written. See settings_store.h for the policy; the
 * short version is "debounced settle, plus a flush at deliberate boundaries".
 * The FreeRTOS tick is 1 kHz (configTICK_RATE_HZ), so ticks are milliseconds. */
static uint32_t settings_now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

#ifdef FEATURE_FFT
#include "fft.h"
#include "fft_test_signals.h"
#endif

/* ═══════════════════════════════════════════════════════════════════
 * Helper: send a display command
 * ═══════════════════════════════════════════════════════════════════ */

static void send_cmd(QueueHandle_t q, uint8_t cmd)
{
    xQueueSend(q, &cmd, 0);
}

/* ═══════════════════════════════════════════════════════════════════
 * Scope: shared pieces
 * ═══════════════════════════════════════════════════════════════════ */

static bool scope_in_time_view(void)
{
#ifdef FEATURE_FFT
    return scope_view == SCOPE_VIEW_TIME;
#else
    return true;
#endif
}

/* The spectrum views (FFT / Split / Waterfall) — the ones whose arrows,
 * SELECT and AUTO drive the FFT engine. X-Y is not one of them. */
static bool scope_in_spectrum_view(void)
{
#ifdef FEATURE_FFT
    return scope_view == SCOPE_VIEW_FFT || scope_view == SCOPE_VIEW_SPLIT ||
           scope_view == SCOPE_VIEW_WATERFALL;
#else
    return false;
#endif
}

/* Open the menu over the scope; a deliberate boundary like any MENU press. */
static void open_menu_at(ui_menu_entry_t where)
{
    (void)settings_store_flush(settings_now_ms());
    ui_menu_open(where);
}

/* ── AUTO (autoset) session: the device side of scope_autoset_run.h ────
 * docs/ux-phase-1/scope-logic.md, "Binding": the display task measures
 * (input_autoset_display_service), this task writes (the AUTO key, the
 * cancel at the top of input_handle_button, input_autoset_idle_service).
 * RAM: one scope_as_run_t. */
_Static_assert((int)FPGA_ADC_OFFSET == -SCOPE_AUTOSET_TRIG_OFFSET_CODES,
               "AUTOSET's reg 0x08 = record code + 28 must match the ADC offset");

static scope_as_run_t g_autoset;

static void as_crit_enter(void) { taskENTER_CRITICAL(); }
static void as_crit_exit(void)  { taskEXIT_CRITICAL(); }

/* Display task only: both channels' committed records, the way the Freq
 * badge reads them -- a generation-checked pass, retried when a commit
 * landed mid-read (after three, the result is accepted rather than spin).
 * The casts drop `volatile`: the generation check is what detects a
 * concurrent write. */
static bool as_measure(const scope_state_t *ss, scope_autoset_in_t *in)
{
    const volatile uint8_t *b1 = fpga_get_ch1_buf();
    const volatile uint8_t *b2 = fpga_get_ch2_buf();
    if (!fpga_data_ready() || b1 == NULL || b2 == NULL) return false;
    const float fs = scope_timebase_sample_rate(fpga_acq_rate_idx_get());
    for (int attempt = 0; attempt < 3; attempt++) {
        const uint32_t g0 = fpga_acq_frame_generation();
        scope_autoset_chan_from_record((const uint8_t *)b1, FPGA_ADC_BUF_SIZE, ss->ch1.enabled,
                                       ss->ch1.vdiv_idx, fs, &in->ch[0]);
        scope_autoset_chan_from_record((const uint8_t *)b2, FPGA_ADC_BUF_SIZE, ss->ch2.enabled,
                                       ss->ch2.vdiv_idx, fs, &in->ch[1]);
        if ((g0 & 1u) == 0u && fpga_acq_frame_generation() == g0) break;
    }
    return true;
}

static const scope_as_ops_t g_as_ops = {
    .apply_vdiv          = fpga_apply_vdiv,
    .apply_timebase      = fpga_apply_timebase,
    .apply_trigger_level = fpga_apply_trigger_level,
    .code_from_level     = fpga_trigger_code_from_level,
    .rate_in_force       = fpga_acq_rate_idx_get,
    .frame_gen           = fpga_acq_frame_generation,
    .measure             = as_measure,
    .crit_enter          = as_crit_enter,
    .crit_exit           = as_crit_exit,
    .begin               = scope_autoset_begin,
    .step                = scope_autoset_step,
};

bool input_autoset_active(void)
{
    return scope_as_busy(&g_autoset);
}

void input_autoset_display_service(void)
{
    if (current_mode == MODE_OSCILLOSCOPE && scope_as_busy(&g_autoset))
        scope_as_display_tick(&g_autoset, scope_state_get(), &g_as_ops);
}

void input_autoset_idle_service(QueueHandle_t dq)
{
    if (!scope_as_busy(&g_autoset)) return;
    char pb[SCOPE_AS_POPUP_MAX];
    const uint32_t now = settings_now_ms();
    const bool valid = (current_mode == MODE_OSCILLOSCOPE) && scope_in_time_view();
    scope_as_input_tick(&g_autoset, scope_state_get(), &g_as_ops, now, valid, pb, sizeof pb);
    if (pb[0] != '\0') {
        /* A pass was applied or the session ended: show it, repaint the bars
         * (ranges / timebase / trigger moved), and let the settings store see
         * the change like any key's. */
        scope_show_popup(pb);
        send_cmd(dq, DCMD_REDRAW_ALL);
        settings_store_note_change(now);
        (void)settings_store_service(now);
    }
}

/* AUTO in the time view: start an autoset, or say why it cannot.
 * - A held mask failure freezes acquisition, so the passes would starve and
 *   time out: OK resumes first (the hint strip says so).
 * - A teach in progress would take records taken at moving ranges: wait, or
 *   cancel it from Menu > Tools > Mask.
 * - No capture yet (the latch scope_ui.c sets on the first real frame; never
 *   in the emulator): nothing to measure. */
static void scope_auto_key(scope_state_t *ss)
{
    if (scope_mask_hold_active()) {
        scope_show_popup(scope_as_txt_mask_held);
        return;
    }
    if (scope_mask_state() == MASK_PF_TEACHING) {
        scope_show_popup(scope_as_txt_mask_teach);
        return;
    }
    if (!scope_acquisition_ready()) {
        scope_show_popup(scope_as_txt_no_capture);
        return;
    }
    char pb[SCOPE_AS_POPUP_MAX];
    scope_as_start(&g_autoset, ss, &g_as_ops, settings_now_ms(), pb, sizeof pb);
    if (pb[0] != '\0') scope_show_popup(pb);
}

/* SAVE in scope mode, every view (the time view included -- until the merge
 * with upstream 2026-10-05 the time view's key map answered "Screenshot: via
 * USB only" and never reached the writer below, so the screenshot store was
 * unreachable from the key that owns it).
 *
 * Screenshot: the LCD shadow as SCRNnnnn.BMP in FAT volume "2:"
 * (util/screenshot_store.h). Queued, not called here: the display task runs
 * it — the flash write chain needs ~1.1 KB of stack plus a 104 B exception
 * frame, and this task has 384 words in all. Its popup reports what happened
 * ("Saved SCRN0007.BMP", "No space", "FAT not writable", "Busy", "Write
 * failed") and is never "Saved" without a file. One request at a time: a
 * second press while one is queued or running is "Busy", not a second file
 * of the same frame; a request the full queue refuses is given back and says
 * so.
 *
 * FPGA_BENCH_SAVE_PC12 (upstream c130d3c; only the guest-warmtest* bench
 * images define it): SAVE toggles the PC12 input-path relay for a live A/B
 * instead. The release image (guest-coldtrace*) never does -- in v0.4.0 it
 * did, through FPGA_WARM_HANDOFF_TEST, and left the volts/div calibration
 * wrong until the next range change. Elsewhere PC12 stays reachable from the
 * shell (`gpio set C12 0|1`). Returns the display command to send, 0 if the
 * screenshot request already queued its own. */
static uint8_t scope_save_key(QueueHandle_t dq)
{
#if defined(FPGA_BENCH_SAVE_PC12) && FPGA_BENCH_SAVE_PC12
    (void)dq;
    if (GPIOC->odt & (1U << 12)) {
        GPIOC->clr = (1U << 12);
        scope_show_popup("PC12: LOW");
    } else {
        GPIOC->scr = (1U << 12);
        scope_show_popup("PC12: HIGH");
    }
    return DCMD_REDRAW_ALL;
#else
    uint8_t sc = DCMD_SCREENSHOT;
    if (!screenshot_request()) {
        scope_show_popup("Busy");
        return DCMD_REDRAW_ALL;
    }
    if (xQueueSend(dq, &sc, 0) != pdTRUE) {
        screenshot_request_cancel();
        scope_show_popup("Busy");
        return DCMD_REDRAW_ALL;
    }
    return 0u;
#endif
}

/* CH1 / CH2 (every scope view). A press SELECTS the channel: the arrows'
 * V/div acts on it, and a function key that held the arrows gives them back
 * — the bottom bar's box moves, that is the feedback. Pressing the channel
 * that is already selected, with the arrows already on its V/div, opens its
 * submenu (Enabled, Probe, Coupling, 20 MHz), which is also where a channel
 * that reads "off" is turned on.
 *
 * Until 2026-10-02 every press also cycled that channel's coupling
 * DC -> AC -> GND with a popup, while no coupling relay was driven: a control
 * that moved a label. */
static uint8_t scope_channel_key(scope_state_t *ss, uint8_t ch_idx)
{
    if (active_channel == ch_idx && ss->focus == SCOPE_FOCUS_BASE) {
        open_menu_at(ch_idx == 0 ? UI_MENU_AT_CH1 : UI_MENU_AT_CH2);
        return DCMD_REDRAW_ALL;
    }
    active_channel = ch_idx;
    ss->focus = scope_focus_step(ss->focus, (uint8_t)ss->cursor.mode,
                                 SCOPE_FKEY_CHANNEL,
                                 scope_mask_state() != MASK_PF_EMPTY).focus;
    return DCMD_REDRAW_ALL;
}

/* ═══════════════════════════════════════════════════════════════════
 * Scope TIME view key map
 * ═══════════════════════════════════════════════════════════════════ */

/* V/div of the active channel. The bar shows the new value (same derived
 * label, scope_cal.h); a popup only when the relays refused it. */
static void scope_step_vdiv(scope_state_t *ss, int dir)
{
    channel_state_t *ch = (active_channel == 0) ? &ss->ch1 : &ss->ch2;
    if (!ch->enabled) {
        /* The bar shows only "CH2 off" for a disabled channel, so a V/div
         * step (and the relay write behind it) would be invisible. Refuse
         * and say how to turn it on: pressing the selected channel's key
         * again opens its menu, Enabled first (scope_channel_key). */
        scope_show_popup(active_channel == 0 ? "CH1 off: CH1 opens its menu"
                                             : "CH2 off: CH2 opens its menu");
        return;
    }
    scope_adjust_vdiv(ch, dir);
    /* Push it to the RELAYS. Before 2026-08-20 (EXP-19) this line did
     * not exist and the button only changed the label and the
     * counts->volts k while the frontend stayed at the boot range —
     * the decorative-timebase-button bug (EXP-17), on the axis where
     * it prints a confidently wrong VOLTAGE. */
    const bool vd_ok = fpga_apply_vdiv((uint8_t)(active_channel + 1), ch->vdiv_idx);
    if (!vd_ok) {
        char vd[12], pb[32];
        scope_cal_range_label((uint8_t)(active_channel + 1), ch->vdiv_idx, vd, sizeof(vd));
        snprintf(pb, sizeof(pb), "CH%d %s NOT SET", active_channel + 1, vd);
        scope_show_popup(pb);
    }
}

/* Time/div. As above: the bar shows H=, a popup only on a refused write. */
static void scope_step_timebase(scope_state_t *ss, int dir)
{
    scope_adjust_timebase(ss, dir);
    /* Push it to the FPGA. Before 2026-08-19 this line did not exist
     * and the button only relabelled the axis while the hardware kept
     * sampling at whatever the arm block left in reg 0x01 — so the
     * derived s/div below was a confident, wrong number. If the write
     * fails the rate did NOT change, so say so rather than print a
     * label for a rate that is not in force. */
    const bool tb_ok = fpga_apply_timebase(ss->timebase_idx);
    if (!tb_ok) {
        char tb[12], pb[32];
        scope_timebase_label(ss->timebase_idx, tb, sizeof(tb));
        snprintf(pb, sizeof(pb), "H=%s NOT SET", tb);
        scope_show_popup(pb);
    }
}

/* Trigger level, TRIGGER focus. Through the ONE writer of reg 0x08, so the
 * register, the persisted level and the marker cannot diverge. The level is
 * not on the state line, so the popup stays: it shows the code the firmware
 * records as in force, not a recomputation (report the wire, not the
 * setter's intent). Held: 5, then 10 per event (scope_keys.h; the level
 * stays on Menu > Trigger > Level's rungs of 5), still one register write
 * per event. */
static void scope_step_trigger_level(scope_state_t *ss, int dir, uint8_t k)
{
    char pb[24];
    scope_adjust_trigger_level(ss, scope_keys_level_rungs(dir, k));
    const bool lv_ok = fpga_apply_trigger_level(ss->trigger.level);
    snprintf(pb, sizeof(pb), lv_ok ? "Trig %+d  code %u" : "Trig %+d  NOT SET",
             ss->trigger.level, (unsigned)fpga_acq_trig_code_get());
    scope_show_popup(pb);
}

/* Trigger position, TRIGGER focus: 4 px per tap, x2/x5/x10 while held
 * (scope_keys.h; it was a fixed 16 px). The popup reports the column it was
 * ASKED for; the marker at the top shows where it landed. */
static void scope_step_trigger_x(scope_state_t *ss, int dir, uint8_t k)
{
    char pb[24];
    ss->trig_x = scope_keys_trig_x(ss->trig_x, dir, k);
    snprintf(pb, sizeof(pb), "Trig at x=%d", (int)ss->trig_x);
    scope_show_popup(pb);
}

static scope_arrow_t arrow_of(button_id_t b)
{
    return (b == BTN_UP)   ? SCOPE_ARROW_UP   : (b == BTN_DOWN) ? SCOPE_ARROW_DOWN
         : (b == BTN_LEFT) ? SCOPE_ARROW_LEFT : SCOPE_ARROW_RIGHT;
}

/* Arrows with CURSOR focus. Both pairs move the active cursor ALONG ITS OWN
 * AXIS (a time cursor only ever moves left/right, a volts cursor up/down):
 * the pair that matches that axis by 4 px per tap, x2/x5/x10 while held
 * (scope_keys.h, buttons.md), the other pair by 1 px, never accelerated, as
 * the hint says ("L/R:Move  UP/DN:1px" for a time cursor). UP and RIGHT
 * always increase (a time cursor moves right, a volts cursor moves up). */
static void scope_cursor_arrow(const scope_state_t *ss, button_id_t b, uint8_t k)
{
    const bool time_cursor = (ss->cursor.active == CURSOR_SEL_V1 ||
                              ss->cursor.active == CURSOR_SEL_V2);
    scope_cursor_move(scope_keys_cursor_delta(time_cursor, arrow_of(b), k));
}

/* STOP: the arrows zoom and pan the frozen record (UX phase 1, piece 6;
 * propuesta section 2). The acquisition loop holds in STOP (fpga.c), so the
 * record cannot change under the view; scope_stopview.h has the ladder and
 * the bounds. Reached only with the arrows in the base focus: TRIGGER, the
 * cursors and the mask stage keep borrowing them in STOP as in RUN. UP/DOWN
 * zoom one rung per event (a ladder, never accelerated); LEFT/RIGHT pan by
 * an eighth of the window, times the hold multiplier. The key is always
 * consumed in STOP -- V/div and time/div would relabel a record captured at
 * the old setting -- and a move that cannot happen says why in a popup.
 * The state line boxes the zoomed H= item and the hint strip says
 * "UP/DN:Zoom  L/R:Pan" (status_bar.c, hints.c). */
static bool scope_stop_navigate(scope_state_t *ss, button_id_t b, uint8_t k)
{
    (void)ss;
    const scope_arrow_t a = arrow_of(b);
    const uint8_t arrow = (a == SCOPE_ARROW_UP) ? 0u : (a == SCOPE_ARROW_DOWN) ? 1u
                        : (a == SCOPE_ARROW_LEFT) ? 2u : 3u;
    const char *why = scope_ui_stopview_key(arrow, (arrow >= 2u) ? k : 1u);
    if (why != NULL) scope_show_popup(why);
    return true;
}

/* ── Mask pass/fail from the buttons (docs/specs/scope/mask-pass-fail.md) ──
 *
 * Every change is a request the acquisition task applies (scope_mask.h). The
 * popup reports what the mask says AFTER the acknowledgement -- the applied
 * tolerance, not the one asked for -- and says NOT SET when no ack arrives
 * (the inert-controls lesson: report the wire, not the setter's intent).
 * The wait is bounded at ~100 ms; the acquisition loop services requests
 * every poll (~30 ms). */
static bool mask_req(scope_mask_req_t k, uint8_t a, uint8_t b, uint16_t n)
{
    uint32_t seq = scope_mask_post(k, a, b, n);
    for (int i = 0; i < 20; i++) {
        if (scope_mask_acked(seq)) return true;
        vTaskDelay(pdMS_TO_TICKS(5));
    }
    return false;
}

/* tol_v steps of 2 counts (1/16 division), tol_h steps of 1 sample, per tap;
 * faster while held (scope_keys.h). The popup shows the tolerance the mask
 * reports after the ack. */
static void mask_adjust_tol(int dv, int dh, char *pb, size_t n)
{
    scope_mask_summary_t m;
    scope_mask_summary(&m);
    int v = (int)m.tol_v + dv, h = (int)m.tol_h + dh;
    if (v < 0) v = 0;
    if (v > 64) v = 64;
    if (h < 0) h = 0;
    if (h > (int)MASK_PF_HMAX) h = (int)MASK_PF_HMAX;
    if (!mask_req(SCOPE_MASK_REQ_TOL, (uint8_t)v, (uint8_t)h, 0)) {
        snprintf(pb, n, "Mask tol NOT SET");
        return;
    }
    scope_mask_summary(&m);
    snprintf(pb, n, "Mask V%u H%u", (unsigned)m.tol_v, (unsigned)m.tol_h);
}

/* Toggle stop-on-fail (SELECT in the MASK focus). */
static void mask_toggle_stop(char *pb, size_t n)
{
    scope_mask_summary_t m;
    scope_mask_summary(&m);
    bool ok = mask_req(SCOPE_MASK_REQ_STOPFAIL, m.stop_on_fail ? 0u : 1u, 0, 0);
    scope_mask_summary(&m);
    snprintf(pb, n, ok ? "Mask stop-on-fail %s" : "Mask stop NOT SET",
             m.stop_on_fail ? "ON" : "OFF");
}

/* Is there a mask for MOVE's mask stage to adjust? */
static bool mask_exists(void)
{
    return scope_mask_state() != MASK_PF_EMPTY;
}

/* One key of the scope time view. `k` is the hold multiplier of this event
 * (button_accel_step, read first in input_handle_button; 1 for a tap and for
 * every remote/injected press). */
static uint8_t scope_time_key(button_id_t b, scope_state_t *ss, uint8_t k)
{
    char pb[24];

    /* The MASK stage exists only while a mask does: a mask cleared from the
     * shell (`mask clear`) or from Menu > Tools > Mask must not leave the
     * arrows on it. */
    if (ss->focus == SCOPE_FOCUS_MASK && !mask_exists())
        ss->focus = SCOPE_FOCUS_BASE;

    switch (b) {
    case BTN_CH1:
        return scope_channel_key(ss, 0);
    case BTN_CH2:
        return scope_channel_key(ss, 1);

    case BTN_TRIGGER:
    case BTN_MOVE:
    case BTN_MENU: {
        const scope_focus_key_t k = (b == BTN_TRIGGER) ? SCOPE_FKEY_TRIGGER
                                  : (b == BTN_MOVE)    ? SCOPE_FKEY_MOVE
                                                       : SCOPE_FKEY_MENU;
        const scope_focus_step_t r = scope_focus_step(ss->focus,
                                                      (uint8_t)ss->cursor.mode, k,
                                                      mask_exists());
        if (r.open_menu) {
            open_menu_at(UI_MENU_AT_TOP);
            return DCMD_REDRAW_ALL;
        }
        /* Focus first, then the mode: scope_cursor_set_mode() keeps its own
         * guard (cursors OFF never keep the arrows) live on this path too,
         * behind the step table's identical invariant. */
        ss->focus = r.focus;
        if (r.cursor_mode != (uint8_t)ss->cursor.mode)
            scope_cursor_set_mode((cursor_mode_t)r.cursor_mode);
        return DCMD_REDRAW_ALL;
    }

    case BTN_SELECT:
        if (ss->focus == SCOPE_FOCUS_MASK) {
            mask_toggle_stop(pb, sizeof(pb));
            scope_show_popup(pb);
            return DCMD_REDRAW_ALL;
        }
        open_menu_at(UI_MENU_AT_MEASURE);
        return DCMD_REDRAW_ALL;
    case BTN_PRM:
        open_menu_at(UI_MENU_AT_DISPLAY);
        return DCMD_REDRAW_ALL;

    case BTN_AUTO:
        /* AUTOSET (scope_autoset_run.h): V/div from the amplitude, time/div
         * from the frequency, trigger at mid-swing -- or it says why not
         * ("NO SIGNAL", "CLIPPED", ...). Runs over several records; any key
         * cancels it (input_handle_button) and gives the user's settings
         * back. Mask teach / clear moved to Menu > Tools > Mask (upstream's
         * AUTO did them until 2026-10-05). The FFT views keep their own
         * AUTO. */
        scope_auto_key(ss);
        return DCMD_REDRAW_ALL;

    /* BTN_SAVE never gets here: input_handle_button() routes it to
     * scope_save_key(), which needs the display queue. */

    case BTN_OK:
        if (scope_mask_hold_active()) {
            /* A mask failure is being held (stop-on-fail): OK resumes testing
             * rather than toggling RUN/STOP, which would leave acquisition
             * frozen behind a STOP the user never set. The hint strip says
             * "OK:Resume" in this state, from any focus. */
            (void)scope_mask_post(SCOPE_MASK_REQ_RELEASE, 0, 0, 0);
            scope_show_popup("MASK: RESUME");
        } else if (ss->focus == SCOPE_FOCUS_TRIGGER) {
            scope_cycle_trigger_mode(ss);       /* Auto -> Normal -> Single */
        } else if (ss->focus == SCOPE_FOCUS_CURSOR) {
            scope_cursor_next_sel();
            return DCMD_DRAW_SCOPE;
        } else {
            /* RUN/STOP: the bar prints STOP and the trace carries its badge,
             * so no popup. */
            scope_toggle_running(ss);
        }
        return DCMD_REDRAW_ALL;

    case BTN_UP:
    case BTN_DOWN:
    case BTN_LEFT:
    case BTN_RIGHT: {
        const int dir = (b == BTN_UP || b == BTN_RIGHT) ? 1 : -1;
        const bool vertical = (b == BTN_UP || b == BTN_DOWN);
        if (ss->focus == SCOPE_FOCUS_CURSOR && ss->cursor.mode != CURSOR_OFF) {
            scope_cursor_arrow(ss, b, k);
            return DCMD_DRAW_SCOPE;
        }
        if (ss->focus == SCOPE_FOCUS_TRIGGER) {
            if (vertical) scope_step_trigger_level(ss, dir, k);
            else          scope_step_trigger_x(ss, dir, k);
            return DCMD_REDRAW_ALL;
        }
        if (ss->focus == SCOPE_FOCUS_MASK) {
            /* tol_v in steps of 2 counts (1/16 div), tol_h in 1 sample, per
             * tap; held: up to 10 counts / 2 samples per event. */
            if (vertical) mask_adjust_tol(scope_keys_tol_v_delta(dir, k), 0, pb, sizeof(pb));
            else          mask_adjust_tol(0, scope_keys_tol_h_delta(dir, k), pb, sizeof(pb));
            scope_show_popup(pb);
            return DCMD_REDRAW_ALL;
        }
        if (!ss->running && scope_stop_navigate(ss, b, k))
            return DCMD_REDRAW_ALL;
        /* Base: UP = larger V/div (as before), RIGHT = slower timebase. One
         * rung per event however long the key is held (buttons.md: the
         * ladders never accelerate; auto-repeat still steps them). */
        if (vertical) scope_step_vdiv(ss, scope_keys_ladder_rungs(dir, k));
        else          scope_step_timebase(ss, scope_keys_ladder_rungs(dir, k));
        return DCMD_REDRAW_ALL;
    }

    default:
        return DCMD_REDRAW_ALL;
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Signal generator and meter key maps (UX phase 1 binding)
 * ═══════════════════════════════════════════════════════════════════ */

/* What siggen_key() / meter_key() return besides a display command. */
#define KEY_NOT_MINE   0xFEu   /* route to the general switch (POWER; the
                                * meter's AUTO and SAVE)                     */
#define KEY_NO_REDRAW  0xFFu   /* handled; nothing to repaint: a popup, which
                                * the display task ticks (mode_popup.h)      */

/* The generator: siggen_form.c's map. UP/DOWN field, LEFT/RIGHT value (held:
 * x2/x5/x10 on Freq, Ampl, Offset), SELECT frequency digit, OK output,
 * PRM frequency preset, MENU menu; every other key says why it does nothing. */
static uint8_t siggen_key(button_id_t b)
{
    /* The hold multiplier, read first: nothing between the dequeue and here
     * can block, so the latch still holds this event's ordinal
     * (button_scan.h). A remote/injected press reads 0, i.e. x1. */
    const uint8_t k = button_accel_step(button_event_repeats(b));
    const char *popup = NULL;

    switch (siggen_ui_key(b, k, &popup)) {
    case SIGGEN_KEY_MENU:
        open_menu_at(UI_MENU_AT_TOP);
        return DCMD_REDRAW_ALL;
    case SIGGEN_KEY_DRAW:
        /* DCMD_DRAW_SIGGEN, not DCMD_REDRAW_ALL: the panel owns rows
         * 16..223 and repaints them itself, and the display task gates it on
         * the settings (and the focus) actually moving. The info bar follows
         * through main.c's info_bar_epoch() (siggen_summary_epoch). */
        return DCMD_DRAW_SIGGEN;
    case SIGGEN_KEY_POPUP:
        if (popup != NULL) scope_show_popup(popup);
        return KEY_NO_REDRAW;
    default:
        return KEY_NOT_MINE;
    }
}

/* The meter: meter_keys.c's map. */
static uint8_t meter_key(button_id_t b)
{
    const meter_key_plan_t p = meter_key_plan(b, meter_layout, fuse_view);

    switch (p.what) {
    case METER_DO_MENU:
        open_menu_at(UI_MENU_AT_TOP);
        return DCMD_REDRAW_ALL;

    case METER_DO_FUNCTION: {
        /* Steps over the functions this build cannot select (NOT IN BUILD),
         * runs the transition and BLOCKS this task for it (~1.4 s, up to
         * ~5 s on a wake timeout); refuses during AUTO, during another
         * task's transition, and for keys queued during the previous change
         * (meter_ui.h, meter_fn_key_gate). A refusal says why, except a
         * dropped stale repeat, whose text is "". */
        const meter_fn_key_t r = meter_ui_change_function(p.dir);
        if (r == METER_FN_KEY_ACCEPT)
            return DCMD_DRAW_METER;
        const char *t = meter_fn_key_text(r);
        if (t[0] != '\0') scope_show_popup(t);
        return KEY_NO_REDRAW;
    }

    case METER_DO_FUSE_TYPE:
        if (p.dir > 0) fuse_next_type(); else fuse_prev_type();
        return DCMD_DRAW_METER;
    case METER_DO_FUSE_RATING:
        if (p.dir > 0) fuse_next_rating(); else fuse_prev_rating();
        return DCMD_DRAW_METER;
    case METER_DO_FUSE_PAGE:
        fuse_cycle_view();
        return DCMD_DRAW_METER;

    case METER_DO_REL:
        /* "REL on" / "REL off" / "REL: no reading" / "REL: n/a here"; the
         * REL tag on the screen is the lasting state. */
        scope_show_popup(meter_rel_result_text(meter_ui_rel_toggle()));
        return DCMD_DRAW_METER;
    case METER_DO_HOLD:
        meter_toggle_hold();           /* the HOLD tag on screen */
        return DCMD_DRAW_METER;
    case METER_DO_CLEAR:
        /* The Full view of DC/AC volts shows no MIN/MAX (the wave panel
         * takes their place), so say it happened. */
        meter_reset_minmaxavg();
        scope_show_popup("Stats cleared");
        return DCMD_DRAW_METER;
    case METER_DO_VIEW:
        meter_layout = meter_next_layout(meter_layout);
        return DCMD_DRAW_METER;

    case METER_DO_REFUSE:
        scope_show_popup(p.why);
        return KEY_NO_REDRAW;

    default:
        return KEY_NOT_MINE;
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Main button dispatcher
 * ═══════════════════════════════════════════════════════════════════ */

uint8_t input_handle_button(button_id_t button, QueueHandle_t dq)
{
    /* The hold multiplier of THIS event (buttons.md: read it first, before
     * anything that can block, or the ISR's latch may have moved on). 1 for
     * a tap and for every remote/injected press. Only the scope time view's
     * cursor, trigger and mask-tolerance arrows use it. */
    const uint8_t k = button_accel_step(button_event_repeats(button));
    scope_state_t *ss = scope_state_get();
    uint8_t cmd = DCMD_REDRAW_ALL;

    /* AUTO running: this key cancels it and restores the user's ranges,
     * timebase, trigger mode and RUN/STOP. It does nothing else -- AUTO
     * again and MENU included (the precedent is the meter's AUTO scan) --
     * except POWER, which keeps its global meaning after the cancel. */
    if (scope_as_busy(&g_autoset)) {
        char pb[SCOPE_AS_POPUP_MAX];
        scope_as_cancel(&g_autoset, ss, &g_as_ops, scope_as_txt_cancel, pb, sizeof pb);
        if (pb[0] != '\0') scope_show_popup(pb);
        send_cmd(dq, DCMD_REDRAW_ALL);
        if (button != BTN_POWER)
            goto persist;
    }

    /* The menu (MODE_SETTINGS) owns every key but POWER, which keeps its
     * global meaning (power-off countdown, MENU+POWER -> factory IAP). */
    if (current_mode == MODE_SETTINGS && button != BTN_POWER) {
        cmd = ui_menu_handle_key(button);
        if (cmd != UI_MENU_NO_REDRAW)
            send_cmd(dq, cmd);
        else
            cmd = 0;            /* "0 if none", as input_handler.h says */
        /* Closed into the meter: bars and screen are queued for repaint
         * above, now the transition (meter.md section 4: wait for a scan or
         * another task's transition, run it, mark keys queued meanwhile as
         * STALE). Blocks this task ~1.4 s, checking in. */
        if (ui_menu_take_meter_entry())
            (void)meter_ui_enter_function();
        goto persist;
    }

    /* The scope's time view has its own key map (above). */
    if (current_mode == MODE_OSCILLOSCOPE && scope_in_time_view() &&
        button != BTN_POWER) {
#if defined(FPGA_PIN_SWEEP_BUILD) && FPGA_PIN_SWEEP_BUILD
        /* Bench build: SAVE runs the RECONFIG_N candidate pin sweep instead of
         * its normal action. Gated to a button and run from here — NOT from
         * fpga_init — so a bad pulse costs a power-cycle rather than a failed
         * boot; three failed boots latch the bootloader into SAFE MODE, which
         * this unit has already done twice. Re-runnable without a reflash. */
        if (button == BTN_SAVE) {
            scope_show_popup("PIN SWEEP...");
            fpga_reconfig_pin_sweep();
            send_cmd(dq, cmd);
            goto persist;
        }
#endif
        if (button == BTN_SAVE) {
            cmd = scope_save_key(dq);
            if (cmd != 0u) send_cmd(dq, cmd);
            goto persist;
        }
        cmd = scope_time_key(button, ss, k);
        send_cmd(dq, cmd);
        goto persist;
    }

    /* The generator and the meter have their own key maps (above). */
    if (button != BTN_POWER &&
        (current_mode == MODE_SIGNAL_GEN || current_mode == MODE_MULTIMETER)) {
        const uint8_t r = (current_mode == MODE_SIGNAL_GEN) ? siggen_key(button)
                                                            : meter_key(button);
        if (r != KEY_NOT_MINE) {
            if (r == KEY_NO_REDRAW) {
                cmd = 0;                /* "0 if none", input_handler.h */
            } else {
                cmd = r;
                send_cmd(dq, cmd);
            }
            goto persist;
        }
    }

    switch (button) {

    /* -- Mode / Navigation ---------------------------------------- */

    case BTN_MENU:
        /* MENU opens the single menu from any mode (UX proposal 2026-10-02,
         * section 3). It no longer cycles modes: the mode is the first row of
         * the menu (MENU, RIGHT, MENU), and closing the menu returns to the
         * mode it was opened from. Opening is a deliberate boundary, as the
         * mode cycle was: commit pending settings now. */
        open_menu_at(UI_MENU_AT_TOP);
        send_cmd(dq, cmd);
        break;

    /* -- Channel buttons ------------------------------------------ */

    case BTN_CH1:
    case BTN_CH2:
        if (current_mode == MODE_OSCILLOSCOPE)
            cmd = scope_channel_key(ss, (button == BTN_CH1) ? 0u : 1u);
        send_cmd(dq, cmd);
        break;

    /* -- Trigger -------------------------------------------------- */

    case BTN_TRIGGER:
        /* Meter (HOLD) and generator: meter_key() / siggen_key(). Spectrum / X-Y views: nothing. It used to cycle the trigger mode
         * here with a popup only the time view draws — an invisible change.
         * The trigger lives in the time view and in Menu > Trigger. */
        break;

    case BTN_MOVE:
        /* Cursors are drawn in the time view only; in the spectrum and X-Y
         * views MOVE does nothing (it used to switch on cursors that then
         * hijacked their arrows — UI map section 8). Meter and generator:
         * meter_key() / siggen_key(). */
        break;

    /* -- Save (screenshot) ---------------------------------------- */

    case BTN_SAVE:
        /* Scope mode: scope_save_key() (screenshot; PC12 A/B only in the
         * FPGA_BENCH_SAVE_PC12 bench images). */
#if defined(FPGA_PIN_SWEEP_BUILD) && FPGA_PIN_SWEEP_BUILD
        /* Bench build: SAVE runs the RECONFIG_N candidate pin sweep instead of
         * its normal action. Gated to a button and run from here — NOT from
         * fpga_init — so a bad pulse costs a power-cycle rather than a failed
         * boot; three failed boots latch the bootloader into SAFE MODE, which
         * this unit has already done twice. Re-runnable without a reflash. */
        if (current_mode == MODE_OSCILLOSCOPE) {
            scope_show_popup("PIN SWEEP...");
            fpga_reconfig_pin_sweep();
            send_cmd(dq, cmd);
            break;
        }
#endif
        if (current_mode == MODE_MULTIMETER) {
            meter_toggle_debug_overlay();
            send_cmd(dq, cmd);
        } else if (current_mode == MODE_OSCILLOSCOPE) {
            cmd = scope_save_key(dq);
            if (cmd != 0u) send_cmd(dq, cmd);
        }
        /* Signal generator: siggen_key() answers "SAVE: scope only". The
         * menu owns its keys. `screen save` saves any screen from the
         * shell. */
        break;

    /* -- Auto ----------------------------------------------------- */

    case BTN_AUTO:
        if (current_mode == MODE_MULTIMETER) {
            meter_autoselect_status_t st;
            meter_autoselect_get_status(&st);
            if (st.state == METER_AUTOSELECT_RUNNING) {
                meter_autoselect_cancel();
                scope_show_popup("AUTO CANCEL");
            } else if (meter_autoselect_start(700U)) {
                scope_show_popup("AUTO DMM");
            } else {
                scope_show_popup("AUTO ERR");
            }
            cmd = DCMD_DRAW_METER;
            send_cmd(dq, cmd);
        } else if (current_mode == MODE_OSCILLOSCOPE && scope_in_spectrum_view()) {
#ifdef FEATURE_FFT
            /* Auto-configure the spectrum view on what it actually
             * analyses: the live CH1 record (head skipped, as the views
             * do) when there is one, the demo signal only otherwise —
             * and never in the live-capture builds, where the demo is
             * compiled out (scope_ui.c fft_prepare_input). */
            int16_t *sbuf = fft_get_sample_buf();
            const volatile uint8_t *b = fpga_get_ch1_buf();
            if (sbuf && fpga_data_ready() && b != NULL) {
                uint16_t n = fft_live_prepare((const uint8_t *)b,
                                              FPGA_ADC_BUF_SIZE,
                                              sbuf, FFT_SIZE);
                if (n > 0)
                    fft_auto_configure(sbuf, n);
            }
#if !(defined(FPGA_WARM_HANDOFF_TEST) && FPGA_WARM_HANDOFF_TEST)
            else if (sbuf) {
                test_signal_generate(TEST_SIG_SQUARE, sbuf,
                                     FFT_SIZE, fft_get_config()->sample_rate_hz,
                                     1000.0f, 0.0f, 0.8f);
                fft_auto_configure(sbuf, FFT_SIZE);
            }
#endif
#endif
            send_cmd(dq, cmd);
        }
        break;

    /* -- PRM / SELECT --------------------------------------------- */

    case BTN_PRM:
        if (current_mode == MODE_OSCILLOSCOPE) {
            /* Display settings, the view among them (Menu > Display). PRM
             * used to cycle the views blind. */
            open_menu_at(UI_MENU_AT_DISPLAY);
            send_cmd(dq, cmd);
        }
        /* Generator (preset) and meter (REL): siggen_key() / meter_key(). */
        break;

    case BTN_SELECT:
        /* Generator and meter: siggen_key() / meter_key(). */
#ifdef FEATURE_FFT
        if (current_mode == MODE_OSCILLOSCOPE && scope_in_spectrum_view()) {
            fft_cycle_window();             /* named on the bottom bar */
            send_cmd(dq, cmd);
        }
#endif
        break;

    /* -- UP / DOWN ------------------------------------------------ */

    case BTN_UP:
#ifdef FEATURE_FFT
        if (current_mode == MODE_OSCILLOSCOPE && scope_in_spectrum_view()) {
            fft_adjust_ref_level(5.0f);
            send_cmd(dq, cmd);
        }
#endif
        break;

    case BTN_DOWN:
#ifdef FEATURE_FFT
        if (current_mode == MODE_OSCILLOSCOPE && scope_in_spectrum_view()) {
            fft_adjust_ref_level(-5.0f);
            send_cmd(dq, cmd);
        }
#endif
        break;

    /* -- LEFT / RIGHT --------------------------------------------- */

    case BTN_LEFT:
        /* Meter (function / fuse type) and generator (value): meter_key() /
         * siggen_key(). */
#ifdef FEATURE_FFT
        if (current_mode == MODE_OSCILLOSCOPE && scope_in_spectrum_view()) {
            fft_zoom_in();
            send_cmd(dq, cmd);
        }
#endif
        break;

    case BTN_RIGHT:
#ifdef FEATURE_FFT
        if (current_mode == MODE_OSCILLOSCOPE && scope_in_spectrum_view()) {
            fft_zoom_out();
            send_cmd(dq, cmd);
        }
#endif
        break;

    /* -- OK ------------------------------------------------------- */

    case BTN_OK:
        /* Generator (output) and meter (view): siggen_key() / meter_key(). */
        if (current_mode == MODE_OSCILLOSCOPE) {
            /* RUN/STOP in the spectrum and X-Y views too; the bar there
             * shows STOP in place of the FFT window while stopped. A held
             * mask failure is released instead, as in the time view. */
            if (scope_mask_hold_active())
                (void)scope_mask_post(SCOPE_MASK_REQ_RELEASE, 0, 0, 0);
            else
                scope_toggle_running(ss);
            send_cmd(dq, cmd);
        }
        break;

    /* -- Power ---------------------------------------------------- */

    case BTN_POWER:
        {
            const theme_t *th = theme_get();
            uint16_t bg = 0x0010;  /* dark background */

            /* MENU + POWER → clean handoff to the factory IAP bootloader.
             * The FNIRSI bootloader at 0x08000000 checks the MENU key at
             * reset; the user is holding it, so a plain reset (NOT the DFU
             * magic-word path — that was for our retired HID bootloader)
             * lands in stock upgrade mode. Replaces the old behavior where
             * POWER alone hit the shutdown countdown and MENU+POWER froze.
             * The bootloader draws its own "firmware upgrade" screen, so no
             * delay/message here — reset immediately while MENU is still down. */
            if (button_scan_get_raw() & BTN_SCAN_MENU_MASK) {
                /* This is how the owner goes back to stock: whatever boots
                 * next may not be OpenScope, so it must not find volume "2:"
                 * mid-rewrite. A save in flight (1.5-8 s) finishes first;
                 * bounded, and the lock is never given back — we reset. If
                 * MENU was released meanwhile the factory bootloader starts
                 * the app instead of IAP mode: press MENU+POWER again. */
                (void)screenshot_store_lock(SCREENSHOT_LOCK_TIMEOUT_MS);
                /* Reboot boundary — same reasoning as the DFU entry above. */
                (void)settings_store_flush(settings_now_ms());
                __DSB();
                NVIC_SystemReset();
                while (1) { }
            }

            /* A save in flight finishes before the overlay is painted (the
             * save streams and verifies the shadow this overlay draws into)
             * and before the rail can drop. Waited silently — painting
             * "Saving..." would be the very write that spoils it. Holding
             * the store also keeps a shell `screen save` from starting under
             * the countdown. */
            bool store_locked = screenshot_store_lock(SCREENSHOT_LOCK_TIMEOUT_MS);

            /* Claim the screen. The display task keeps repainting live modes
             * every 50 ms tick, so an overlay drawn inline from this task was
             * overdrawn within one frame in scope mode ("flashing countdown",
             * 2026-08-20). A modal reference makes the display task drop all
             * rendering; the short delay lets a frame already in flight
             * finish before we paint over it. */
            ui_modal_take();
            vTaskDelay(pdMS_TO_TICKS(120));

            /* Countdown 3..2..1 while POWER button held. The full overlay is
             * repainted each second (cheap: one rect + two strings) so even a
             * frame that slipped past the modal claim heals within 1 s. */
            for (int countdown = 3; countdown > 0; countdown--) {
                char digit[2] = { '0' + countdown, '\0' };
                lcd_fill_rect(60, 80, 200, 80, bg);
                font_draw_string_center(160, 88, "Hold to power off",
                                        th->warning, bg, &font_medium);
                font_draw_string_center(160, 115, digit,
                                        th->text_primary, bg, &font_large);

                /* Wait 1 second, polling button every 50ms */
                for (int i = 0; i < 20; i++) {
                    vTaskDelay(pdMS_TO_TICKS(50));
                    /* PC8 active LOW — if released, cancel */
                    if (GPIOC->idt & (1U << 8)) {
                        /* Button released — cancel, hand the screen and
                         * the store back */
                        ui_modal_release();
                        if (store_locked) screenshot_store_unlock();
                        send_cmd(dq, DCMD_REDRAW_ALL);
                        goto power_done;
                    }
                }
            }

            /* Still held after 3 seconds — power off: "Goodbye!", settings
             * flush, PC9 LOW. Shared with auto power-off (system_ctl.c). */
            system_power_off();
        }
        power_done:
        break;

    default:
        break;
    }

persist:
    /* Settings persistence, once per button, after the handler has had its
     * effect. note_change() is a struct compare — no flash access at all when
     * nothing changed, which is the overwhelming majority of presses.
     * service() writes only once a change has been quiet for the settle
     * window, so holding an arrow key through ten values costs one record. */
    {
        uint32_t now = settings_now_ms();
        settings_store_note_change(now);
        (void)settings_store_service(now);
    }

    return cmd;
}
