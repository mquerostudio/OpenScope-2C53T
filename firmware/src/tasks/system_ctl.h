/*
 * system_ctl.h — device side of the System menu's features: the orderly
 * power-off, the auto power-off tick, the backlight following its level, and
 * the hardware half of "Reset settings".
 *
 * The decisions live in pure, host-tested modules (util/auto_shutdown.c,
 * util/power_off.c, util/sound_light.c, util/settings_store.c); this file is
 * the glue that touches FreeRTOS, the LCD, PC9, PC8, PB8 and the drivers the
 * holds come from, so it is not linked into host tests
 * (scripts/test_system_settings.py checks its power-off tail as text).
 *
 * Everything here runs on the INPUT task: it is the only task that changes
 * settings, so it is the one allowed to flush them (settings_store.h), and its
 * queue wait already wakes it every 100 ms.
 */
#ifndef SYSTEM_CTL_H
#define SYSTEM_CTL_H

#include "settings_store.h"   /* settings_reset_result_t */
#include "FreeRTOS.h"
#include "queue.h"            /* QueueHandle_t */

/* The orderly power-off — the tail of the POWER hold, shared with auto
 * power-off so the two can never drift apart:
 *   claim the screen (ui_modal_active; the POWER hold has already done it),
 *   "Goodbye!", 500 ms, flush the settings, PC9 LOW.
 * On battery the rail drops with PC9, or at the POWER release while the key
 * is held. If the MCU is still running once POWER is up and the rail has had
 * POWER_OFF_RAIL_GRACE_MS to go (util/power_off.h), external power holds the
 * rail and the MCU resets (NVIC_SystemReset) — in every build: GUEST_BUILD
 * arms no watchdog, so before 2026-10-02 this ended in a bare spin with the
 * USB console dead until the cable was pulled. Never returns. Input task
 * only. */
void system_power_off(void) __attribute__((noreturn));

/* A button press reached the input task (physical, or a remote BUTTON — both
 * come through the same queue). Call after the press has been handled, so a
 * handler that ran for a long time (the FPGA scanner) counts as activity up to
 * its end. */
void system_note_activity(void);

/* Call on every pass of the input task loop (<= 100 ms apart), with the
 * display queue. Pushes the backlight level (sound_light_get_brightness()) to
 * PB8 when it changed, and a reset's scope defaults to the FPGA once the scope
 * is the current mode (system_settings_reset()); runs the orderly power-off
 * when the auto power-off timeout has run out with nothing holding it off
 * (util/power_off.h lists the holds: charging, an enumerated USB host, a
 * firmware install, a debugger, a modal overlay). Auto power-off is Off by
 * default (util/auto_shutdown.h).
 *
 * Unlike the POWER hold, an auto power-off that finds the rail still up after
 * the grace (external power the holds did not see) does not reset: PC9 goes
 * back HIGH, the screen is handed back with DCMD_REDRAW_ALL on `dq`, and this
 * returns; the timer stays fired until the next press.
 *
 * The FPGA scanner needs no hold: it runs synchronously inside the input
 * task, so this is not called while it runs, and the press that started it is
 * noted as activity when it returns. */
void system_idle_service(QueueHandle_t dq);

/* "Reset settings" for the menu row (after its own confirmation):
 * settings_factory_reset() — erase the log, defaults live — and then the
 * hardware follows the defaults the way the buttons make it follow a change:
 *   - the scope's timebase, both vdiv relay banks and the trigger level are
 *     pushed with fpga_apply_* on the first idle pass in scope mode (now, if
 *     the scope is the current mode; otherwise when it next is, so a reset
 *     made from the meter never moves relays the meter is using). One
 *     attempt, like a button press: if the acquisition task will not park,
 *     the FPGA keeps its previous rate/level, as after a "NOT SET" press;
 *   - in meter mode the meter submode is re-sent (fpga_set_meter_mode);
 *   - the backlight follows on the next idle pass (sound_light.h).
 * Not on ERASE_FAILED: the live settings were kept, nothing to push.
 * The caller still redraws (the theme may have changed): send
 * DCMD_REDRAW_ALL. Input task only. */
settings_reset_result_t system_settings_reset(void);

#endif /* SYSTEM_CTL_H */
