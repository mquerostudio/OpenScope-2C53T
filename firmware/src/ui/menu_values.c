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
    T_MASK_NONE, T_MASK_NOT_SET, T_MASK_TEACHING, T_MASK_CANCELLED, T_MASK_CLEARED,
    T_MASK_TOL_NOT_SET, T_MASK_STOP_NOT_SET,
    T_MASK_R_CH2, T_MASK_R_HEAP, T_MASK_R_CHAN, T_MASK_R_OTHER,
    T_NOTE_MASK_STATUS, T_NOTE_MASK_TEACH, T_NOTE_MASK_CLEAR, T_NOTE_MASK_TOL,
    T_NOTE_MASK_STOP, T_NOTE_MASK_NO_ACQ, T_NOTE_MASK_EMPTY, T_NOTE_MASK_TEACHING,
    T_NOTE_MASK_NOT_SCOPE, T_NOTE_MASK_STOPPED,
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

    /* Tools > Mask (docs/specs/scope/mask-pass-fail.md). */
    [T_MASK_NONE]          = "none",
    [T_MASK_NOT_SET]       = "Mask NOT SET: no reply from capture",
    [T_MASK_TEACHING]      = "Teaching: close the menu to watch it",
    [T_MASK_CANCELLED]     = "Teach cancelled",
    [T_MASK_CLEARED]       = "Mask cleared",
    [T_MASK_TOL_NOT_SET]   = "Mask tolerance NOT SET",
    [T_MASK_STOP_NOT_SET]  = "Stop on fail NOT SET",
    /* scope_mask.c start_teach() refusals, said as what to do. */
    [T_MASK_R_CH2]         = "Refused: masks need Trigger > Source CH1",
    [T_MASK_R_HEAP]        = "Refused: no memory for the mask",
    [T_MASK_R_CHAN]        = "Refused: no channel enabled",
    [T_MASK_R_OTHER]       = "Teach refused",
    [T_NOTE_MASK_STATUS]   = "Pass/fail vs a taught trace; updates on a key",
    [T_NOTE_MASK_TEACH]    = "Learns the next 8 good records",
    [T_NOTE_MASK_CLEAR]    = "Drops the mask (or stops a teach)",
    [T_NOTE_MASK_TOL]      = "Applied by capture; shows its reply",
    [T_NOTE_MASK_STOP]     = "Holds the failing record; OK resumes",
    /* fpga.c: scope_mask_service() runs only in the warm-handoff acquisition
     * loop; elsewhere no request is ever acknowledged. */
    [T_NOTE_MASK_NO_ACQ]   = "Needs live capture: not in this build",
    [T_NOTE_MASK_EMPTY]    = "No mask to clear",
    [T_NOTE_MASK_TEACHING] = "Teaching now: Clear cancels it",
    /* The records come from the scope's capture, and the teach is watched
     * on the scope screen: from the meter or the generator it would learn
     * whatever the stopped-looking capture holds, unseen. */
    [T_NOTE_MASK_NOT_SCOPE] = "Teach from the scope",
    /* STOP holds the acquisition loop (fpga.c, UX piece 6): no record is
     * committed, so a teach started now would wait for ever. */
    [T_NOTE_MASK_STOPPED]  = "STOP: teaching needs RUN (OK)",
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
    case MENU_NOTE_MASK_STATUS:   return k_text[T_NOTE_MASK_STATUS];
    case MENU_NOTE_MASK_TEACH:    return k_text[T_NOTE_MASK_TEACH];
    case MENU_NOTE_MASK_CLEAR:    return k_text[T_NOTE_MASK_CLEAR];
    case MENU_NOTE_MASK_TOL:      return k_text[T_NOTE_MASK_TOL];
    case MENU_NOTE_MASK_STOP:     return k_text[T_NOTE_MASK_STOP];
    case MENU_NOTE_MASK_NO_ACQ:   return k_text[T_NOTE_MASK_NO_ACQ];
    case MENU_NOTE_MASK_EMPTY:    return k_text[T_NOTE_MASK_EMPTY];
    case MENU_NOTE_MASK_TEACHING: return k_text[T_NOTE_MASK_TEACHING];
    case MENU_NOTE_MASK_NOT_SCOPE: return k_text[T_NOTE_MASK_NOT_SCOPE];
    default:                 return "";
    }
}

const char *menu_mask_teach_disabled(uint8_t return_mode, mask_pf_state_t st,
                                     bool stopped)
{
    if (return_mode != 0u) return k_text[T_NOTE_MASK_NOT_SCOPE];
    if (st == MASK_PF_TEACHING) return k_text[T_NOTE_MASK_TEACHING];
    if (stopped) return k_text[T_NOTE_MASK_STOPPED];
    return NULL;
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

/* ═══════════════════════════════════════════════════════════════════
 * Tools > Mask
 * ═══════════════════════════════════════════════════════════════════ */

uint8_t menu_mask_tol_v_index(uint8_t tol_v)
{
    if (tol_v >= MENU_MASK_TOL_V_MAX) return (uint8_t)(MENU_MASK_TOL_V_VALUES - 1u);
    return (uint8_t)(tol_v / MENU_MASK_TOL_V_STEP);
}

uint8_t menu_mask_tol_v_counts(uint8_t index)
{
    if (index >= MENU_MASK_TOL_V_VALUES) index = (uint8_t)(MENU_MASK_TOL_V_VALUES - 1u);
    return (uint8_t)(index * MENU_MASK_TOL_V_STEP);
}

uint8_t menu_mask_tol_h_index(uint8_t tol_h)
{
    return (tol_h > MASK_PF_HMAX) ? (uint8_t)MASK_PF_HMAX : tol_h;
}

const char *menu_mask_tol_v_label(uint8_t tol_v, char *buf, size_t n)
{
    if (buf == NULL || n == 0u) return "";
    snprintf(buf, n, "%u cnt", (unsigned)tol_v);
    return buf;
}

const char *menu_mask_tol_h_label(uint8_t tol_h, char *buf, size_t n)
{
    if (buf == NULL || n == 0u) return "";
    snprintf(buf, n, "%u smp", (unsigned)tol_h);
    return buf;
}

const char *menu_mask_status_value(mask_pf_state_t st, uint16_t got, uint16_t target,
                                   bool hold, uint32_t failed, char *buf, size_t n)
{
    if (st == MASK_PF_EMPTY || buf == NULL || n == 0u) return k_text[T_MASK_NONE];
    if (st == MASK_PF_TEACHING) {
        snprintf(buf, n, "teach %u/%u", (unsigned)got, (unsigned)target);
        return buf;
    }
    if (failed > 9999u) failed = 9999u;          /* keep the row's width bounded */
    snprintf(buf, n, "%s  %lu fail", hold ? "HELD" : "ready", (unsigned long)failed);
    return buf;
}

static unsigned refusal_kind(const char *refusal)
{
    /* The texts of scope_mask.c start_teach(); anything else is "refused". */
    if (strstr(refusal, "CH2"))     return 0u;
    if (strstr(refusal, "heap"))    return 1u;
    if (strstr(refusal, "channel")) return 2u;
    return 3u;
}

const char *menu_mask_teach_footer(bool acked, const char *refusal)
{
    if (!acked) return k_text[T_MASK_NOT_SET];
    if (refusal != NULL) return k_text[T_MASK_R_CH2 + refusal_kind(refusal)];
    return k_text[T_MASK_TEACHING];
}

const char *menu_mask_clear_footer(bool acked, mask_pf_state_t was)
{
    if (!acked) return k_text[T_MASK_NOT_SET];
    return (was == MASK_PF_TEACHING) ? k_text[T_MASK_CANCELLED] : k_text[T_MASK_CLEARED];
}

const char *menu_mask_set_footer(bool acked, bool tolerance)
{
    if (acked) return NULL;
    return tolerance ? k_text[T_MASK_TOL_NOT_SET] : k_text[T_MASK_STOP_NOT_SET];
}
