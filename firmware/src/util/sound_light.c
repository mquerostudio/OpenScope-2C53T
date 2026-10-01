/*
 * sound_light.c — buzzer on/off and backlight level. See sound_light.h.
 *
 * Two bytes of state; the level table and labels are const (flash).
 */

#include "sound_light.h"

static const uint8_t k_levels[SOUND_LIGHT_BRIGHTNESS_LEVELS] = { 25u, 50u, 75u, 100u };
static const char *const k_labels[SOUND_LIGHT_BRIGHTNESS_LEVELS] = {
    "25%", "50%", "75%", "100%",
};

static bool    s_muted;                                   /* zero = on */
static uint8_t s_brightness = SOUND_LIGHT_BRIGHTNESS_FULL;

static int level_index(uint8_t percent)
{
    for (uint8_t i = 0; i < SOUND_LIGHT_BRIGHTNESS_LEVELS; i++) {
        if (k_levels[i] == percent) return (int)i;
    }
    return -1;
}

bool sound_light_buzzer_enabled(void)
{
    return !s_muted;
}

void sound_light_set_buzzer(bool on)
{
    s_muted = !on;
}

bool sound_light_toggle_buzzer(void)
{
    s_muted = !s_muted;
    return !s_muted;
}

uint8_t sound_light_get_brightness(void)
{
    return s_brightness;
}

bool sound_light_set_brightness(uint8_t percent)
{
    if (level_index(percent) < 0) {
        s_brightness = SOUND_LIGHT_BRIGHTNESS_FULL;   /* unknown -> never dimmer */
        return false;
    }
    s_brightness = percent;
    return true;
}

uint8_t sound_light_step_brightness(int dir)
{
    int i = level_index(s_brightness);
    if (i < 0) i = (int)SOUND_LIGHT_BRIGHTNESS_LEVELS - 1;
    if (dir > 0 && i < (int)SOUND_LIGHT_BRIGHTNESS_LEVELS - 1) i++;
    if (dir < 0 && i > 0) i--;
    s_brightness = k_levels[i];
    return s_brightness;
}

uint8_t sound_light_brightness_level(uint8_t i)
{
    return (i < SOUND_LIGHT_BRIGHTNESS_LEVELS) ? k_levels[i] : SOUND_LIGHT_BRIGHTNESS_FULL;
}

const char *sound_light_brightness_label(uint8_t percent)
{
    int i = level_index(percent);
    return k_labels[(i < 0) ? (int)SOUND_LIGHT_BRIGHTNESS_LEVELS - 1 : i];
}

uint16_t sound_light_duty_counts(uint8_t percent, uint16_t period_counts)
{
    if (percent == 0u) return 0u;
    if (percent >= 100u) return period_counts;
    /* <= 65535 * 99 + 50: fits 32 bits, no 64-bit division pulled in. */
    return (uint16_t)(((uint32_t)period_counts * percent + 50u) / 100u);
}
