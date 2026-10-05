/*
 * OpenScope 2C53T - Menu row values and texts. See menu_values.h.
 *
 * Pure: host-linked by tests/test_menu.c together with the leaves it reads
 * (auto_shutdown.c, sound_light.c).
 */

#include "menu_values.h"

#include "auto_shutdown.h"
#include "sound_light.h"

#include <stdio.h>
#include <string.h>

/* ═══════════════════════════════════════════════════════════════════
 * Literals (flash). One table, so the width test sees every one.
 * ═══════════════════════════════════════════════════════════════════ */

enum {
    T_RESET_OK = 0, T_RESET_NO_STORAGE, T_RESET_WRITES_OFF, T_RESET_ERASE_FAILED,
    T_RESET_UNKNOWN,
    T_BATT_NONE, T_BATT_USB, T_BATT_USB_NOTE,
    T_NOTE_SOUND, T_NOTE_BRIGHT, T_NOTE_AUTOOFF, T_NOTE_RESET, T_NOTE_MODE,
    T_COUNT
};

static const char *const k_text[T_COUNT] = {
    /* settings_store.h settings_reset_result_t, said as what the user has
     * now: are the defaults live, and were they saved. */
    [T_RESET_OK]           = "Reset done: defaults loaded",
    [T_RESET_NO_STORAGE]   = "Defaults loaded, NOT saved: no storage",
    [T_RESET_WRITES_OFF]   = "Defaults loaded, NOT saved: writes off",
    [T_RESET_ERASE_FAILED] = "Reset FAILED (erase): settings kept",
    [T_RESET_UNKNOWN]      = "Reset: unknown result",

    [T_BATT_NONE]          = "no reading yet",
    /* battery.c: above 4.3 V the ADC reads the charger rail, and the cell
     * average only takes non-charging readings, so there is no cell number
     * to print while USB powers the unit. */
    [T_BATT_USB]           = "on USB: not measured",
    [T_BATT_USB_NOTE]      = "Unplug USB to read the cell",

    [T_NOTE_SOUND]         = "Buzzer: continuity beep only",
    /* backlight.h: 100% is PB8 solid HIGH; below it TMR10 PWM, unbenched. */
    [T_NOTE_BRIGHT]        = "Below 100%: PWM dimming, unverified on unit",
    /* power_off.h holds: charging, an enumerated USB host, an install, a
     * debugger, a modal. */
    [T_NOTE_AUTOOFF]       = "Held while on USB or charging",
    [T_NOTE_RESET]         = "Defaults for every setting, saved",
    [T_NOTE_MODE]          = "Applies when the menu closes",
};

unsigned menu_values_all_texts(const char *const **out)
{
    if (out) *out = k_text;
    return T_COUNT;
}

const char *menu_note(menu_note_t which)
{
    switch (which) {
    case MENU_NOTE_SOUND:    return k_text[T_NOTE_SOUND];
    case MENU_NOTE_BRIGHT:   return k_text[T_NOTE_BRIGHT];
    case MENU_NOTE_AUTOOFF:  return k_text[T_NOTE_AUTOOFF];
    case MENU_NOTE_RESET:    return k_text[T_NOTE_RESET];
    case MENU_NOTE_MODE:     return k_text[T_NOTE_MODE];
    default:                 return "";
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * System rows
 * ═══════════════════════════════════════════════════════════════════ */

uint8_t menu_option_index(uint8_t value, uint8_t (*option)(uint8_t), uint8_t count,
                          uint8_t fallback)
{
    if (option == NULL) return fallback;
    for (uint8_t i = 0; i < count; i++)
        if (option(i) == value) return i;
    return fallback;
}

uint8_t menu_autooff_index(uint8_t minutes)
{
    return menu_option_index(minutes, auto_shutdown_option, AUTO_SHUTDOWN_OPTION_COUNT, 0u);
}

uint8_t menu_autooff_minutes(uint8_t index)
{
    return auto_shutdown_option(index);          /* 0 = Off out of range */
}

const char *menu_autooff_label(uint8_t index)
{
    return auto_shutdown_label(auto_shutdown_option(index));
}

uint8_t menu_bright_index(uint8_t percent)
{
    return menu_option_index(percent, sound_light_brightness_level,
                             SOUND_LIGHT_BRIGHTNESS_LEVELS,
                             (uint8_t)(SOUND_LIGHT_BRIGHTNESS_LEVELS - 1u));
}

uint8_t menu_bright_percent(uint8_t index)
{
    return sound_light_brightness_level(index);  /* 100 out of range */
}

const char *menu_bright_label(uint8_t index)
{
    return sound_light_brightness_label(sound_light_brightness_level(index));
}

const char *menu_reset_footer(settings_reset_result_t r)
{
    switch (r) {
    case SETTINGS_RESET_OK:              return k_text[T_RESET_OK];
    case SETTINGS_RESET_NO_STORAGE:      return k_text[T_RESET_NO_STORAGE];
    case SETTINGS_RESET_WRITES_DISABLED: return k_text[T_RESET_WRITES_OFF];
    case SETTINGS_RESET_ERASE_FAILED:    return k_text[T_RESET_ERASE_FAILED];
    default:                             break;
    }
    return k_text[T_RESET_UNKNOWN];
}

const char *menu_mode_option_refusal(uint8_t mode)
{
    return (mode < MENU_MODE_COUNT) ? NULL : "No such mode";
}

const char *menu_battery_value(uint16_t mv, bool on_usb, uint8_t percent,
                               char *buf, size_t n)
{
    /* USB first: battery.c can report "charging" before its cell average has
     * a single sample, and then mv is the rail, not "no reading". */
    if (on_usb) return k_text[T_BATT_USB];
    if (mv == 0u || buf == NULL || n == 0u) return k_text[T_BATT_NONE];
    snprintf(buf, n, "%u%%  %u.%02uV", (unsigned)percent,
             (unsigned)(mv / 1000u), (unsigned)((mv % 1000u) / 10u));
    return buf;
}

const char *menu_battery_note(bool on_usb)
{
    return on_usb ? k_text[T_BATT_USB_NOTE] : NULL;
}
