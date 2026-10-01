/*
 * power_off.c — the decisions around an orderly power-off. See power_off.h.
 *
 * No state of its own: the tail state lives on the caller's stack.
 */

#include "power_off.h"

bool power_off_auto_held(const power_off_holds_t *h)
{
    return h->external_power || h->usb_host || h->fw_install || h->debugger || h->modal;
}

void power_off_tail_begin(power_off_tail_t *t, power_off_cause_t cause, uint32_t now_ms)
{
    t->since_ms = now_ms;
    t->released = false;
    t->cause = (uint8_t)cause;
}

power_off_action_t power_off_tail_step(power_off_tail_t *t, uint32_t now_ms,
                                       bool power_key_down)
{
    if (!t->released) {
        /* The key holds the rail up on battery: nothing is decided while it
         * is down, up to the stuck-key limit. */
        if (power_key_down && (uint32_t)(now_ms - t->since_ms) < POWER_OFF_KEY_WAIT_MAX_MS) {
            return POWER_OFF_WAIT;
        }
        t->released = true;
        t->since_ms = now_ms;            /* the grace runs from the release */
    }
    if ((uint32_t)(now_ms - t->since_ms) < POWER_OFF_RAIL_GRACE_MS) {
        return POWER_OFF_WAIT;
    }
    return (t->cause == (uint8_t)POWER_OFF_BY_KEY) ? POWER_OFF_RESET : POWER_OFF_RESUME;
}
