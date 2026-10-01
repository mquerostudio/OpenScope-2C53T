/*
 * OpenScope 2C53T - Menu row values, texts and apply rules. See menu_values.h.
 *
 * Pure: host-linked by tests/test_menu.c together with the leaves it reads
 * (auto_shutdown.c, sound_light.c, scope_frontend_map.c, scope_state.c).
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
    T_COUP_REFUSED_1, T_COUP_REFUSED_2,
    T_BW_REFUSED_1, T_BW_REFUSED_2,
    T_COUP_UNKNOWN, T_COUP_NOT_SET, T_COUP_SOFT_GND, T_COUP_CH1, T_COUP_CH2,
    T_BW_OFF, T_BW_ON, T_BW_NOTE,
    T_NOTE_SOUND, T_NOTE_BRIGHT, T_NOTE_AUTOOFF, T_NOTE_PROBE, T_NOTE_MODE,
    T_NOTE_COUP_NO_PIN,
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

    [T_COUP_REFUSED_1]     = "CH1 coupling NOT SET",
    [T_COUP_REFUSED_2]     = "CH2 coupling NOT SET",
    [T_BW_REFUSED_1]       = "CH1 20M NOT SET",
    [T_BW_REFUSED_2]       = "CH2 20M NOT SET",

    /* fpga_coupling_in_force() could not confirm the record: never applied
     * in this build, or another writer (shell strap, gpio writer) moved the
     * pin since. */
    [T_COUP_UNKNOWN]       = "?: relay state unknown (moved outside menu)",
    [T_COUP_NOT_SET]       = "!: relay is not in the requested state",
    /* fpga.h: GND holds the relay at DC; the binding flattens the trace. */
    [T_COUP_SOFT_GND]      = "Software GND: relay held at DC",
    [T_COUP_CH1]           = "Relay PD12. GND is software (relay DC)",
    /* scope_frontend_map.h: CH2's PD13 is from the stock decode only. */
    [T_COUP_CH2]           = "~: PD13 relay unverified. GND is software",

    [T_BW_OFF]             = "Off",
    [T_BW_ON]              = "On no hw",
    /* frontend.md: stock's "20M Limit" row writes nothing recoverable; the
     * legacy 0x1E word is queued (only with USART2 up) and never obeyed. */
    [T_BW_NOTE]            = "Unverified on hardware: no known 20M filter",

    [T_NOTE_SOUND]         = "Buzzer: continuity beep only",
    /* backlight.h: 100% is PB8 solid HIGH; below it TMR10 PWM, unbenched. */
    [T_NOTE_BRIGHT]        = "Below 100%: PWM dimming, unverified on unit",
    /* power_off.h holds: charging, an enumerated USB host, an install, a
     * debugger, a modal. */
    [T_NOTE_AUTOOFF]       = "Held while USB or charging",
    /* scope_probe.h: x10 multiplies volts (V/div, badges, cursor dV). */
    [T_NOTE_PROBE]         = "Scales every reading",
    [T_NOTE_MODE]          = "Applies when the menu closes",
    /* fpga_apply_coupling() refuses every value outside the warm-handoff
     * builds, where PD12 may still be EXMC A17 (frontend.md). */
    [T_NOTE_COUP_NO_PIN]   = "Relay pins not driven in this build",
};

unsigned menu_values_all_texts(const char *const **out)
{
    if (out) *out = k_text;
    return T_COUNT;
}

const char *menu_note(menu_note_t which)
{
    switch (which) {
    case MENU_NOTE_SOUND:        return k_text[T_NOTE_SOUND];
    case MENU_NOTE_BRIGHT:       return k_text[T_NOTE_BRIGHT];
    case MENU_NOTE_AUTOOFF:      return k_text[T_NOTE_AUTOOFF];
    case MENU_NOTE_PROBE:        return k_text[T_NOTE_PROBE];
    case MENU_NOTE_MODE:         return k_text[T_NOTE_MODE];
    case MENU_NOTE_COUP_NO_PIN:  return k_text[T_NOTE_COUP_NO_PIN];
    default:                     return "";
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
    }
    return k_text[T_RESET_UNKNOWN];
}

const char *menu_mode_option_refusal(uint8_t mode)
{
    return (mode < MENU_MODE_COUNT) ? NULL : "No such mode";
}

/* ═══════════════════════════════════════════════════════════════════
 * Channel rows
 * ═══════════════════════════════════════════════════════════════════ */

const char *menu_coupling_value(uint8_t ch, coupling_t requested, coupling_t in_force,
                                char *buf, size_t n)
{
    if (buf == NULL || n == 0u) return "";
    const scope_fe_coupling_view_t v = scope_fe_coupling_view(ch, requested, in_force);
    const char *bang = v.not_set ? "!" : "";
    if (v.shown >= COUPLING_COUNT) {
        /* Unknown: no label may be claimed. The tier of "nothing known" is
         * NONE, whose tag is "no hw". */
        snprintf(buf, n, "?%s%s", scope_fe_tier_tag(v.tier), bang);
    } else if (v.shown == COUPLING_GND) {
        /* Software ground (tier NONE by definition): "sw", not "no hw" —
         * the relay IS driven, to DC. */
        snprintf(buf, n, "GND sw%s", bang);
    } else {
        /* "~" leads, the scope_cal / timebase convention ("~415mV"). */
        snprintf(buf, n, "%s%s%s", (v.tier == SCOPE_FE_TIER_PROVISIONAL) ? "~" : "",
                 coupling_labels[v.shown], bang);
    }
    return buf;
}

const char *menu_coupling_note(uint8_t ch, coupling_t requested, coupling_t in_force)
{
    const scope_fe_coupling_view_t v = scope_fe_coupling_view(ch, requested, in_force);
    if (v.shown >= COUPLING_COUNT) return k_text[T_COUP_UNKNOWN];
    if (v.not_set)                 return k_text[T_COUP_NOT_SET];
    if (v.shown == COUPLING_GND)   return k_text[T_COUP_SOFT_GND];
    return (ch == 2u) ? k_text[T_COUP_CH2] : k_text[T_COUP_CH1];
}

const char *menu_coupling_apply(channel_state_t *cs, uint8_t ch, coupling_t v,
                                bool (*apply)(uint8_t ch, coupling_t c))
{
    const char *refused = (ch == 2u) ? k_text[T_COUP_REFUSED_2] : k_text[T_COUP_REFUSED_1];
    if (cs == NULL || apply == NULL || v >= COUPLING_COUNT) return refused;
    if (!apply(ch, v)) return refused;     /* relay untouched or unknown: keep the request */
    cs->coupling = v;
    return NULL;
}

const char *menu_bw_value(bool on)
{
    return on ? k_text[T_BW_ON] : k_text[T_BW_OFF];
}

const char *menu_bw_note(void)
{
    return k_text[T_BW_NOTE];
}

const char *menu_bw_apply(channel_state_t *cs, uint8_t ch, bool on,
                          bool (*apply)(uint8_t ch, bool on))
{
    const char *refused = (ch == 2u) ? k_text[T_BW_REFUSED_2] : k_text[T_BW_REFUSED_1];
    if (cs == NULL || apply == NULL) return refused;
    if (!apply(ch, on)) return refused;
    cs->bw_limit = on;
    return NULL;
}
