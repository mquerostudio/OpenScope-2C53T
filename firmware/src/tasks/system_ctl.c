/*
 * system_ctl.c — orderly power-off, auto power-off tick, backlight level,
 * and the hardware half of "Reset settings".
 * See system_ctl.h.
 */

#include "system_ctl.h"
#include "screenshot_store.h"

#include "auto_shutdown.h"
#include "sound_light.h"
#include "backlight.h"
#include "settings_store.h"
#include "config.h"
#include "theme.h"
#include "lcd.h"
#include "font.h"
#include "ui.h"
#include "usb_debug.h"
#include "fw_loader.h"
#include "rtt.h"
#include "fpga.h"
#include "meter_ui.h"
#include "battery.h"
#include "watchdog.h"
#include "power_off.h"
#include "scope_state.h"
#include "coupling_row.h"
#include "at32f403a_407.h"

#include "FreeRTOS.h"
#include "task.h"
#include "queue.h"

/* The FreeRTOS tick is 1 kHz (configTICK_RATE_HZ), so ticks are milliseconds;
 * same clock the settings store's settle window runs on. */
static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

/* PC8 is the POWER key, active LOW (input_handler.c's countdown reads it the
 * same way). */
static bool power_key_down(void)
{
    return (GPIOC->idt & (1U << 8)) == 0u;
}

/* The tail below runs for seconds without passing the input task's loop, where
 * it normally checks in. Where a watchdog is armed (non-GUEST builds) the
 * health monitor would starve it and reset the MCU mid-tail — while POWER may
 * still be held, which boots the unit straight back on. The input task's slot
 * is static in main.c, so find it by task handle. */
static void health_checkin_self(void)
{
    const TaskHandle_t me = xTaskGetCurrentTaskHandle();
    const task_health_t *t = health_get_tasks();
    for (int i = 0; i < health_get_count(); i++) {
        if (t[i].handle == me) {
            health_checkin(i);
            return;
        }
    }
}

/* config.c's hook, after each sector of a whole-log erase (a reset, or a
 * compaction): those run on the input task and can take 6.4 s worst case
 * (config.h), so keep its health check-in alive between sectors. */
void config_erase_progress(void)
{
    health_checkin_self();
}

/* The orderly power-off, both causes. Returns only for POWER_OFF_BY_IDLE when
 * external power kept the unit running (power_off.h, question 2). */
static void power_off_sequence(power_off_cause_t cause, QueueHandle_t dq)
{
    const theme_t *th = theme_get();
    const uint16_t bg = 0x0010;          /* the POWER overlay's dark background */

    /* The POWER hold arrives here holding both the screenshot store and a
     * screen reference (input_handler.c takes them before its countdown).
     * Auto power-off takes its own: a save in flight finishes before the
     * rail can drop (volume "2:" must never be left mid-rewrite, and the save
     * streams the very shadow the overlay draws into), and a modal reference
     * makes the display task drop all rendering so the overlay is not
     * overdrawn; the delay lets a frame already in flight finish. Both are
     * given back if external power makes the unit resume. */
    bool store_locked = false;
    bool took_modal   = false;
    if (cause == POWER_OFF_BY_IDLE) {
        store_locked = screenshot_store_lock(SCREENSHOT_LOCK_TIMEOUT_MS);
        ui_modal_take();
        took_modal = true;
        vTaskDelay(pdMS_TO_TICKS(120));
    }

    lcd_fill_rect(60, 80, 200, 80, bg);
    font_draw_string_center(160, 110, "Goodbye!", th->success, bg, &font_large);
    vTaskDelay(pdMS_TO_TICKS(500));

    /* Last chance to persist: an orderly power-off is the one place we KNOW
     * the settings are about to stop existing in RAM. Runs behind the
     * "Goodbye!" frame so its SPI2 traffic is invisible to the user, and
     * before the rail drops. */
    (void)settings_store_flush(now_ms());

    /* Drop PC9 LOW. On battery the rail collapses — at once, or at the POWER
     * release while the key is held (power_off.h). */
    GPIOC->clr = (1U << 9);

    /* Still running: the key or external power holds the rail. Poll with
     * vTaskDelay, so the USB, FPGA and display tasks keep running (the old
     * bare spin here starved every lower-priority task for good). */
    power_off_tail_t tail;
    power_off_tail_begin(&tail, cause, now_ms());
    for (;;) {
        vTaskDelay(pdMS_TO_TICKS(50));
        health_checkin_self();
        switch (power_off_tail_step(&tail, now_ms(), power_key_down())) {
        case POWER_OFF_WAIT:
            break;
        case POWER_OFF_RESET:
            /* A POWER hold on external power: restart, the nearest thing to
             * "off" the rail allows. The settings were flushed above. The
             * POWER path already holds the screenshot store; the zero-wait
             * try only matters if its bounded wait had timed out and a save
             * has since finished (then it takes the store, so nothing new
             * starts under the reset). */
            (void)screenshot_store_lock(0);
            __DSB();
            NVIC_SystemReset();
            for (;;) { }
        case POWER_OFF_RESUME:
            /* Auto power-off on external power: undo it. PC9 HIGH again
             * first, so a later unplug does not cut the unit. */
            GPIOC->scr = (1U << 9);
            if (took_modal) ui_modal_release();
            if (store_locked) screenshot_store_unlock();
            if (dq != NULL) {
                const uint8_t cmd = DCMD_REDRAW_ALL;
                (void)xQueueSend(dq, &cmd, 0);
            }
            return;
        }
    }
}

void system_power_off(void)
{
    power_off_sequence(POWER_OFF_BY_KEY, NULL);
    /* Not reached: after a POWER hold the tail only ever resets. Should it
     * ever be, the store is already held by the POWER path; a zero-wait try
     * keeps a save that somehow started meanwhile from being cut. */
    (void)screenshot_store_lock(0);
    __DSB();
    NVIC_SystemReset();
    for (;;) { }
}

void system_note_activity(void)
{
    auto_shutdown_activity(now_ms());
}

/* Set by system_settings_reset(): scope_state holds defaults the FPGA and the
 * relays have not been given yet. */
static bool s_scope_hw_stale;

/* The writes the buttons make (input_handler.c), for every scope setting a
 * reset can change. One attempt, like a button press. The relays (range and
 * coupling) are plain GPIO and always land; the two FPGA registers need the acquisition task to
 * park, which can take up to 1 s to refuse — so when the timebase is refused
 * the trigger level is not tried, keeping a stuck acquisition task from
 * costing the input task 2 s (its health deadline). */
static void push_scope_hw(void)
{
    const scope_state_t *ss = scope_state_get();
    (void)fpga_apply_vdiv(1u, ss->ch1.vdiv_idx);
    (void)fpga_apply_vdiv(2u, ss->ch2.vdiv_idx);
    /* The AC/DC relays too (upstream EXP-70: the label changes only when the
     * relay did). The reset put the labels back to their defaults; without
     * this a relay left on AC would sit under a DC label. Through the menu
     * row's setter (coupling_row.c -> fpga_apply_coupling(), the one writer):
     * a landing clears any stale NOT SET on the row, and a refusal (only on a
     * build whose PD12/PD13 are not GPIO outputs) leaves the row reading
     * "<label>  <asked> NOT SET" instead of claiming the relay moved.
     * 0-based channel, unlike fpga_apply_vdiv. */
    (void)coupling_row_set(0u, (uint8_t)ss->ch1.coupling);
    (void)coupling_row_set(1u, (uint8_t)ss->ch2.coupling);
    if (fpga_apply_timebase(ss->timebase_idx)) {
        (void)fpga_apply_trigger_level(ss->trigger.level);
    }
}

/* Make the hardware match the settings: the backlight level, and the scope
 * after a reset (only while the scope is the current mode). */
static void sync_hw(void)
{
    /* A menu change shows on the pass right after the press, the level
     * restored at boot on the first pass. Comparing first means the pin is
     * touched only when the level moves. */
    const uint8_t want = sound_light_get_brightness();
    if (backlight_get_percent() != want) {
        backlight_set_percent(want);
    }
    backlight_reassert();

    if (s_scope_hw_stale && current_mode == MODE_OSCILLOSCOPE) {
        s_scope_hw_stale = false;
        push_scope_hw();
    }
}

settings_reset_result_t system_settings_reset(void)
{
    settings_reset_result_t r = settings_factory_reset();
    if (r == SETTINGS_RESET_ERASE_FAILED) {
        return r;
    }
    s_scope_hw_stale = true;
    if (current_mode == MODE_MULTIMETER) {
        /* Waits for a scan / another transition, runs it, then marks keys
         * queued meanwhile STALE (meter_ui.h). From the menu current_mode is
         * MODE_SETTINGS here and the menu's close runs the same entry. */
        (void)meter_ui_enter_function();
    }
    sync_hw();
    return r;
}

static bool power_off_inhibited(void)
{
    const power_off_holds_t holds = {
        .external_power = battery_is_charging() != 0u,
        .usb_host       = usb_debug_connected(),
        .fw_install     = fw_loader_active(),
        .debugger       = rtt_host_attached(),
        .modal          = ui_modal_active,
    };
    return power_off_auto_held(&holds);
}

void system_idle_service(QueueHandle_t dq)
{
    sync_hw();

    if (auto_shutdown_tick(now_ms(), power_off_inhibited())) {
        power_off_sequence(POWER_OFF_BY_IDLE, dq);
    }
}
