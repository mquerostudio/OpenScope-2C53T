/*
 * system_ctl.h — device side of the System menu's features: the orderly
 * power-off, the auto power-off tick, the backlight following its level, and
 * the hardware half of "Reset settings".
 *
 * The decisions live in pure, host-tested modules (util/auto_shutdown.c,
 * util/sound_light.c, util/settings_store.c); this file is the glue that
 * touches FreeRTOS, the LCD, PC9, PB8 and the inhibitors, so it is not linked
 * into host tests.
 *
 * Everything here runs on the INPUT task: it is the only task that changes
 * settings, so it is the one allowed to flush them (settings_store.h), and its
 * queue wait already wakes it every 100 ms.
 */
#ifndef SYSTEM_CTL_H
#define SYSTEM_CTL_H

#include "settings_store.h"   /* settings_reset_result_t */

/* The orderly power-off — the tail of the POWER hold, shared with auto
 * power-off so the two can never drift apart:
 *   claim the screen (ui_modal_active; the POWER hold has already done it),
 *   "Goodbye!", 500 ms, flush the settings, PC9 LOW.
 * Never returns. On battery the rail drops with PC9. With USB attached the
 * rail stays up and this spins with "Goodbye!" on screen until the watchdog
 * (the input task stops checking in) resets the MCU — today's POWER-hold
 * behaviour, unchanged. Input task only. */
void system_power_off(void) __attribute__((noreturn));

/* A button press reached the input task (physical, or a remote BUTTON — both
 * come through the same queue). Call after the press has been handled, so a
 * handler that ran for a long time (the FPGA scanner) counts as activity up to
 * its end. */
void system_note_activity(void);

/* Call on every pass of the input task loop (<= 100 ms apart). Pushes the
 * backlight level (sound_light_get_brightness()) to PB8 when it changed, and
 * a reset's scope defaults to the FPGA once the scope is the current mode
 * (system_settings_reset()); powers off via system_power_off() when the auto
 * power-off timeout has run out with nothing holding it off:
 *   - a host holds the USB port open (DTR, usb_debug_host_port_open());
 *   - a firmware install is streaming (fw_loader_active());
 *   - an SWD/RTT debugger has attached (rtt_host_attached(), latched);
 *   - a modal overlay owns the screen (ui_modal_active).
 * The FPGA scanner needs no flag: it runs synchronously inside the input task,
 * so this is not called while it runs, and the press that started it is
 * noted as activity when it returns. */
void system_idle_service(void);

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
