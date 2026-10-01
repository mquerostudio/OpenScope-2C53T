/*
 * power_off.h — the decisions around an orderly power-off, pure (host-tested
 * in tests/test_power_off.c). tasks/system_ctl.c owns the device side: it
 * samples the hardware, passes it in, and does what these functions answer.
 *
 * Two questions:
 *
 * 1. MAY AUTO POWER-OFF RUN NOW? (power_off_auto_held)
 *    Auto power-off exists to save the battery. With external power present
 *    it saves nothing, and it cannot even work: PC9 LOW only cuts a battery
 *    rail, so the unit stays up on "Goodbye!". It is therefore held off while:
 *      - the cell reads as charging (battery_is_charging(): five 1 Hz
 *        readings above 4300 mV, the level only USB power produces);
 *      - a USB host has enumerated the device (usb_debug_connected(): the
 *        CDC device is CONFIGURED, so VBUS is up). This also covers every
 *        host-driven session — the openscope CLI that closes the port between
 *        commands, the remote protocol, a staged firmware image waiting for
 *        fwapply — because all of them arrive over that USB link;
 *      - a firmware image is streaming in (fw_loader_active());
 *      - an SWD/RTT debugger has attached (rtt_host_attached(), latched);
 *      - a modal overlay owns the screen (ui_modal_active).
 *    UNVERIFIED ON HARDWARE: whether battery_is_charging() stays true on a
 *    wall charger after the charger terminates on a full cell (the cell
 *    voltage may sag below 4300 mV while VBUS is still present). That case is
 *    why question 2 does not assume the rail went away.
 *
 * 2. PC9 IS LOW AND WE ARE STILL RUNNING: WHAT NOW? (power_off_tail_*)
 *    On battery the rail collapses when PC9 drops — except while POWER is
 *    held: the key itself keeps the rail up, and it drops at the release
 *    (docs/experiments/2026-10-01-65-usb-evidence-reset-rehearsal-unit3.md,
 *    step 3: "the rails drop at the POWER release"). So the tail first waits
 *    for the key to be released (at most POWER_OFF_KEY_WAIT_MAX_MS), then
 *    gives the rail POWER_OFF_RAIL_GRACE_MS to go. Still running after that
 *    means external power holds the rail, and then:
 *      - after a POWER hold: reset the MCU. The person asked for "off"; the
 *        nearest thing on USB is a clean restart, and it never leaves a unit
 *        wedged on "Goodbye!" with its USB console dead (no watchdog is armed
 *        in GUEST_BUILD, so nothing else would ever end it);
 *      - after auto power-off: resume. Nobody asked for anything; PC9 goes
 *        back HIGH (so a later unplug does not cut the unit), the screen is
 *        handed back, and the session state is kept. The timer stays fired
 *        until the next press, so it does not cycle.
 *    Resetting while POWER is still held would be wrong on battery: the
 *    reboot raises PC9 again first thing in main() and the unit comes back
 *    on under the person's finger.
 */
#ifndef POWER_OFF_H
#define POWER_OFF_H

#include <stdint.h>
#include <stdbool.h>

/* ── 1. What holds auto power-off off ───────────────────────────────── */

typedef struct {
    bool external_power;   /* battery_is_charging()      */
    bool usb_host;         /* usb_debug_connected()      */
    bool fw_install;       /* fw_loader_active()         */
    bool debugger;         /* rtt_host_attached()        */
    bool modal;            /* ui_modal_active            */
} power_off_holds_t;

/* True when any hold is set: auto power-off must not run now. */
bool power_off_auto_held(const power_off_holds_t *h);

/* ── 2. The tail after PC9 LOW ──────────────────────────────────────── */

/* How long the rail gets to collapse once POWER is up. Far longer than any
 * decay of the board's bulk capacitance under the MCU + LCD load; short
 * enough that a unit on USB is back within a few seconds. */
#define POWER_OFF_RAIL_GRACE_MS    2000u

/* How long the tail waits for POWER to be released before it stops waiting
 * (a stuck key must not keep the unit on "Goodbye!" for ever). */
#define POWER_OFF_KEY_WAIT_MAX_MS  10000u

typedef enum {
    POWER_OFF_BY_KEY = 0,   /* the POWER hold                */
    POWER_OFF_BY_IDLE,      /* auto power-off (idle timeout) */
} power_off_cause_t;

typedef enum {
    POWER_OFF_WAIT = 0,     /* keep waiting: the rail may still be going      */
    POWER_OFF_RESET,        /* still running after a POWER hold: reset the MCU */
    POWER_OFF_RESUME,       /* still running after auto power-off: PC9 HIGH,
                             * hand the screen back, carry on                 */
} power_off_action_t;

typedef struct {
    uint32_t since_ms;      /* PC9 LOW, then (once released) the POWER release */
    bool     released;
    uint8_t  cause;         /* power_off_cause_t */
} power_off_tail_t;

/* Call right after PC9 goes LOW. */
void power_off_tail_begin(power_off_tail_t *t, power_off_cause_t cause, uint32_t now_ms);

/* Call periodically (the device polls every 50 ms) with the POWER key's
 * level. Unsigned-difference time, so the tick counter wrapping is harmless. */
power_off_action_t power_off_tail_step(power_off_tail_t *t, uint32_t now_ms,
                                       bool power_key_down);

#endif /* POWER_OFF_H */
