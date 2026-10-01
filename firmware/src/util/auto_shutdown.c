/*
 * auto_shutdown.c — idle timer for "Auto power-off". See auto_shutdown.h.
 *
 * Six bytes of state. The option table and the labels are const (flash).
 */

#include "auto_shutdown.h"

#include <stddef.h>

static const uint8_t k_options[AUTO_SHUTDOWN_OPTION_COUNT] = { 0u, 5u, 15u, 30u, 60u };
static const char *const k_labels[AUTO_SHUTDOWN_OPTION_COUNT] = {
    "Off", "5 min", "15 min", "30 min", "60 min",
};

static uint32_t s_last_ms;   /* last activity, or the last tick that was Off / inhibited */
static uint8_t  s_minutes;   /* 0 = Off until settings_store applies the saved value     */
static bool     s_fired;     /* reported once; re-armed by activity                      */

/* Index of `minutes` in the option table, or -1 when it is not an option. */
static int option_index(uint8_t minutes)
{
    for (uint8_t i = 0; i < AUTO_SHUTDOWN_OPTION_COUNT; i++) {
        if (k_options[i] == minutes) return (int)i;
    }
    return -1;
}

uint8_t auto_shutdown_get_minutes(void)
{
    return s_minutes;
}

bool auto_shutdown_set_minutes(uint8_t minutes)
{
    if (option_index(minutes) < 0) {
        s_minutes = 0u;          /* unknown -> Off, never an unexpected power-off */
        return false;
    }
    s_minutes = minutes;
    return true;
}

uint8_t auto_shutdown_step(int dir)
{
    int i = option_index(s_minutes);
    if (i < 0) i = 0;
    if (dir > 0) {
        i = (i + 1) % (int)AUTO_SHUTDOWN_OPTION_COUNT;
    } else if (dir < 0) {
        i = (i + (int)AUTO_SHUTDOWN_OPTION_COUNT - 1) % (int)AUTO_SHUTDOWN_OPTION_COUNT;
    }
    s_minutes = k_options[i];
    return s_minutes;
}

uint8_t auto_shutdown_option(uint8_t i)
{
    return (i < AUTO_SHUTDOWN_OPTION_COUNT) ? k_options[i] : 0u;
}

bool auto_shutdown_parse(const char *s, uint8_t *minutes)
{
    if (s == NULL || minutes == NULL) return false;
    uint32_t v = 0;
    uint8_t n = 0;
    if (s[0] == 'o' && s[1] == 'f' && s[2] == 'f') {
        n = 3;                                   /* v stays 0: Off */
    } else {
        while (s[n] >= '0' && s[n] <= '9' && n < 3u) {
            v = v * 10u + (uint32_t)(s[n] - '0');
            n++;
        }
        if (n == 0u) return false;
    }
    if (s[n] != '\0' && s[n] != ' ') return false;
    if (v > 255u || option_index((uint8_t)v) < 0) return false;
    *minutes = (uint8_t)v;
    return true;
}

const char *auto_shutdown_label(uint8_t minutes)
{
    int i = option_index(minutes);
    return k_labels[(i < 0) ? 0 : i];
}

void auto_shutdown_activity(uint32_t now_ms)
{
    s_last_ms = now_ms;
    s_fired = false;
}

static uint32_t timeout_ms(void)
{
    return (uint32_t)s_minutes * 60000u;
}

bool auto_shutdown_tick(uint32_t now_ms, bool inhibited)
{
    if (s_minutes == 0u || inhibited) {
        /* Off or held off: the window restarts now, so enabling the timer or
         * clearing an inhibitor always buys the full timeout. */
        s_last_ms = now_ms;
        return false;
    }
    if (s_fired) {
        return false;
    }
    if ((uint32_t)(now_ms - s_last_ms) >= timeout_ms()) {
        s_fired = true;
        return true;
    }
    return false;
}

uint32_t auto_shutdown_remaining_ms(uint32_t now_ms)
{
    if (s_minutes == 0u) return UINT32_MAX;
    if (s_fired) return 0u;
    uint32_t idle = (uint32_t)(now_ms - s_last_ms);
    uint32_t t = timeout_ms();
    return (idle >= t) ? 0u : t - idle;
}
