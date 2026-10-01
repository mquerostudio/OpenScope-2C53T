/*
 * OpenScope 2C53T - The device menu: tree, values, actions. See menu_tree.h.
 *
 * RULE FOR EVERY ROW (UX proposal 2026-10-02, "regla de oro"): a row either
 * moves something real or says why it cannot. Rows whose control does not
 * reach hardware yet are present, greyed, and carry the reason
 * (ui_menu_row_disabled); rows that work but do less than their label might
 * suggest say so in a note (ui_menu_row_note); synthetic data is labelled
 * DEMO. Nothing here prints a number it did not read from the device.
 *
 * RAM: the whole tree is `static const` (flash). Run-time state is the
 * navigator (16 B) plus four bytes below.
 */

#include "menu_tree.h"
#include "menu_keys.h"
#include "menu_values.h"

#include "scope_state.h"
#include "theme.h"
#include "math_channel.h"
#include "component_test.h"
#include "persistence.h"
#include "settings_store.h"
#include "dfu_boot.h"
#include "screenshot_store.h"
#include "battery.h"
#include "fpga.h"
#include "meter_autoselect.h"
#include "meter_ui.h"
#include "system_ctl.h"
#include "auto_shutdown.h"
#include "sound_light.h"
#include "at32f403a_407.h"
#include "FreeRTOS.h"
#include "task.h"
#include "scope_view_pool.h"
#ifdef FEATURE_FFT
#include "fft.h"
#define SVP_SAME(a, b) ((int)(a) == (int)(b))
_Static_assert(SVP_SAME(SVP_VIEW_TIME, SCOPE_VIEW_TIME) && SVP_SAME(SVP_VIEW_FFT, SCOPE_VIEW_FFT) &&
               SVP_SAME(SVP_VIEW_SPLIT, SCOPE_VIEW_SPLIT) &&
               SVP_SAME(SVP_VIEW_WATERFALL, SCOPE_VIEW_WATERFALL) &&
               SVP_SAME(SVP_VIEW_XY, SCOPE_VIEW_XY) && SVP_SAME(SVP_VIEW_COUNT, SCOPE_VIEW_COUNT),
               "scope_view_pool.h view ids must mirror ui.h scope_view_t");
#endif

#include <stdio.h>

/* ═══════════════════════════════════════════════════════════════════
 * State
 * ═══════════════════════════════════════════════════════════════════ */

static menu_nav_t g_nav;
static uint8_t    g_screen;        /* ui_menu_screen_t                      */
static uint8_t    g_return_mode;   /* device_mode_t the menu closes into    */
static uint8_t    g_opened_from;   /* device_mode_t it was opened from      */
static bool       g_level_ok = true;  /* last menu write of reg 0x08 landed */
/* Why the last key was refused, shown in the footer until the next key. A
 * refused OPTION (a value of an otherwise usable row) has no other place to
 * say why: the footer shows the row's note, and that is not the reason.
 * Also carries what the last ACTION reported (Reset settings: OK or which
 * error; a coupling "NOT SET"), with the same lifetime. Always a literal. */
static const char *g_refusal;

static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

/* ═══════════════════════════════════════════════════════════════════
 * Row ids
 * ═══════════════════════════════════════════════════════════════════ */

enum {
    R_MODE = 1,
    R_CH1, R_CH2, R_TRIG, R_MEAS, R_DISP, R_TOOLS, R_SYS,      /* submenus */

    R_CH1_EN, R_CH1_PROBE, R_CH1_COUP, R_CH1_BW,
    R_CH2_EN, R_CH2_PROBE, R_CH2_COUP, R_CH2_BW,

    R_TRIG_MODE, R_TRIG_EDGE, R_TRIG_SRC, R_TRIG_LEVEL,

    R_M_FREQ, R_M_VPP, R_M_VRMS, R_M_DUTY, R_M_PER, R_M_CH2PP,   /* in SCOPE_BADGE_* order */
    R_CURSORS,

    R_VIEW, R_SCALE, R_PERSIST, R_MATH, R_THEME,

    R_T_COMP, R_T_RES, R_T_BODE,

    R_SYS_SOUND, R_SYS_BRIGHT, R_SYS_AUTOOFF,
    R_SYS_STARTUP, R_SYS_FWUPD, R_SYS_RESET, R_SYS_ABOUT, R_SYS_BATT,
};

/* Trigger level as an ENUM: -100..+100 in the existing step of 5 (scope_state.c
 * scope_adjust_trigger_level), i.e. 41 values. */
#define TRIG_LEVEL_STEP   5
#define TRIG_LEVEL_MIN    (-100)
#define TRIG_LEVEL_VALUES 41u

/* ═══════════════════════════════════════════════════════════════════
 * The tree (flash)
 * ═══════════════════════════════════════════════════════════════════ */

#define SUB(lbl, id, page)        { lbl, MENU_ROW_SUBMENU, id, 0, page, NULL }
#define ENUMR(lbl, id)            { lbl, MENU_ROW_ENUM,    id, 0, NULL, NULL }
#define ENUMC(lbl, id)            { lbl, MENU_ROW_ENUM,    id, MENU_F_CLAMP, NULL, NULL }
#define ACT(lbl, id)              { lbl, MENU_ROW_ACTION,  id, 0, NULL, NULL }
#define CONF(lbl, id, what)       { lbl, MENU_ROW_CONFIRM, id, 0, NULL, what }
#define INFO(lbl, id)             { lbl, MENU_ROW_INFO,    id, 0, NULL, NULL }

static const menu_row_t ch1_rows[] = {
    ENUMR("Enabled",      R_CH1_EN),
    ENUMR("Probe",        R_CH1_PROBE),
    ENUMR("Coupling",     R_CH1_COUP),
    ENUMR("20 MHz limit", R_CH1_BW),
};
static const menu_row_t ch2_rows[] = {
    ENUMR("Enabled",      R_CH2_EN),
    ENUMR("Probe",        R_CH2_PROBE),
    ENUMR("Coupling",     R_CH2_COUP),
    ENUMR("20 MHz limit", R_CH2_BW),
};
static const menu_row_t trig_rows[] = {
    ENUMR("Mode",   R_TRIG_MODE),
    ENUMR("Edge",   R_TRIG_EDGE),
    ENUMR("Source", R_TRIG_SRC),
    ENUMC("Level",  R_TRIG_LEVEL),
};
static const menu_row_t meas_rows[] = {
    ENUMR("Frequency", R_M_FREQ),
    ENUMR("Vpp",       R_M_VPP),
    ENUMR("Vrms",      R_M_VRMS),
    ENUMR("Duty",      R_M_DUTY),
    ENUMR("Period",    R_M_PER),
    ENUMR("CH2 Vpp",   R_M_CH2PP),
    ENUMR("Cursors",   R_CURSORS),
};
static const menu_row_t disp_rows[] = {
    ENUMR("View",        R_VIEW),
    ENUMR("Scale",       R_SCALE),
    ENUMR("Persistence", R_PERSIST),
    ENUMR("Math",        R_MATH),
    ENUMR("Theme",       R_THEME),
};
static const menu_row_t tools_rows[] = {
    ACT("Component tester", R_T_COMP),
    ACT("Resistor calc",    R_T_RES),
    ACT("Bode plot",        R_T_BODE),
};

#if defined(GUEST_BUILD)
/* A guest image runs under the factory IAP, which ignores our bootloader's RAM
 * magic: dfu_request_reboot() is a plain reboot there (input_handler.c, the
 * MENU+POWER note). So the row is what it does — "Reboot" — and its
 * consequence says where the updater really is, rather than a "Firmware
 * update" label promising an update mode this build cannot enter. */
#define FWUPD_LABEL       "Reboot"
#define FWUPD_CONSEQUENCE "Restarts. Updater: hold MENU, press POWER"
#else
#define FWUPD_LABEL       "Firmware update"
#define FWUPD_CONSEQUENCE "Reboots into the update bootloader"
#endif

/* Order of the UX proposal, section 3: sound and light, auto power-off, the
 * three rows that need a confirmation, About, Battery. Eight rows: the list
 * scrolls (and draws its scroll bar) past the seventh. */
static const menu_row_t sys_rows[] = {
    /* Persisted through the ordinary settings save (settings_store capture/
     * apply already carry sound_enabled, display_brightness and
     * auto_shutdown_mins): the input task's settle timer writes them. */
    ENUMR("Sound",           R_SYS_SOUND),
    { "Brightness",     MENU_ROW_ENUM, R_SYS_BRIGHT,  MENU_SYS_BRIGHT_FLAGS,  NULL, NULL },
    { "Auto power-off", MENU_ROW_ENUM, R_SYS_AUTOOFF, MENU_SYS_AUTOOFF_FLAGS, NULL, NULL },
    /* Consequence text chosen at run time: it names the mode it switches TO
     * (ui_menu_row_consequence). */
    CONF("Startup on boot",  R_SYS_STARTUP, "Writes MCU flash"),
    CONF(FWUPD_LABEL,        R_SYS_FWUPD,   FWUPD_CONSEQUENCE),
    CONF("Reset settings",   R_SYS_RESET,   "Erases saved settings, back to defaults"),
    ACT("About",             R_SYS_ABOUT),
    INFO("Battery",          R_SYS_BATT),
};

#define PAGE(title, rows) { title, rows, (uint8_t)(sizeof(rows) / sizeof((rows)[0])) }
static const menu_page_t ch1_page   = PAGE("Channel 1",    ch1_rows);
static const menu_page_t ch2_page   = PAGE("Channel 2",    ch2_rows);
static const menu_page_t trig_page  = PAGE("Trigger",      trig_rows);
static const menu_page_t meas_page  = PAGE("Measurements", meas_rows);
static const menu_page_t disp_page  = PAGE("Display",      disp_rows);
static const menu_page_t tools_page = PAGE("Tools",        tools_rows);
static const menu_page_t sys_page   = PAGE("System",       sys_rows);

/* Row order here is the order of ui_menu_entry_t's submenus (see open_row). */
static const menu_row_t root_rows[] = {
    ENUMR("Mode",       R_MODE),
    SUB("Channel 1",    R_CH1,   &ch1_page),
    SUB("Channel 2",    R_CH2,   &ch2_page),
    SUB("Trigger",      R_TRIG,  &trig_page),
    SUB("Measurements", R_MEAS,  &meas_page),
    SUB("Display",      R_DISP,  &disp_page),
    SUB("Tools",        R_TOOLS, &tools_page),
    SUB("System",       R_SYS,   &sys_page),
};
static const menu_page_t root_page = PAGE("Menu", root_rows);

/* ═══════════════════════════════════════════════════════════════════
 * Values
 * ═══════════════════════════════════════════════════════════════════ */

static const char *const mode_labels[]    = { "Scope", "Meter", "Signal gen" };
_Static_assert(sizeof(mode_labels) / sizeof(mode_labels[0]) == MENU_MODE_COUNT &&
               (int)MODE_SIGNAL_GEN == 2 && (int)MODE_SETTINGS == MENU_MODE_COUNT,
               "Mode row values are device_mode_t 0..2");
static const char *const off_on[]         = { "Off", "On" };
static const char *const cursor_labels[]  = { "Off", "Time", "Volts", "Both" };
static const char *const scale_labels[]   = { "Autofit", "True" };
#ifdef FEATURE_FFT
static const char *const view_labels[]    = { "Time", "FFT", "Split", "Waterfall", "XY" };
#endif

static channel_state_t *chan_of(uint8_t id)
{
    scope_state_t *ss = scope_state_get();
    return (id >= R_CH2_EN && id <= R_CH2_BW) ? &ss->ch2 : &ss->ch1;
}

/* The 1-based channel number of a Channel N row (fpga_apply_* take it). */
static uint8_t chan_num(uint8_t id)
{
    return (id >= R_CH2_EN && id <= R_CH2_BW) ? 2u : 1u;
}

static uint8_t badge_bit(uint8_t id)
{
    return (uint8_t)(1u << (id - R_M_FREQ));
}

static uint8_t ops_count(uint8_t id)
{
    switch (id) {
    case R_MODE:                             return MENU_MODE_COUNT;
    case R_CH1_EN: case R_CH2_EN:            return 2u;
    case R_CH1_PROBE: case R_CH2_PROBE:      return PROBE_COUNT;
    case R_CH1_COUP: case R_CH2_COUP:        return COUPLING_COUNT;
    case R_CH1_BW: case R_CH2_BW:            return 2u;
    case R_TRIG_MODE:                        return TRIG_COUNT;
    case R_TRIG_EDGE:                        return TRIG_EDGE_COUNT;
    case R_TRIG_SRC:                         return TRIG_SRC_COUNT;
    case R_TRIG_LEVEL:                       return TRIG_LEVEL_VALUES;
    case R_M_FREQ: case R_M_VPP: case R_M_VRMS:
    case R_M_DUTY: case R_M_PER: case R_M_CH2PP:
                                             return 2u;
    case R_CURSORS:                          return CURSOR_MODE_COUNT;
#ifdef FEATURE_FFT
    case R_VIEW:                             return SCOPE_VIEW_COUNT;
#endif
    case R_SCALE:                            return 2u;
    case R_PERSIST:                          return 2u;
    case R_MATH:                             return (uint8_t)(MATH_COUNT + 1);
    case R_THEME:                            return THEME_COUNT;
    case R_SYS_SOUND:                        return 2u;
    case R_SYS_BRIGHT:                       return SOUND_LIGHT_BRIGHTNESS_LEVELS;
    case R_SYS_AUTOOFF:                      return AUTO_SHUTDOWN_OPTION_COUNT;
    default:                                 return 0u;
    }
}

static uint8_t ops_get(uint8_t id)
{
    const scope_state_t *ss = scope_state_get();
    switch (id) {
    case R_MODE:                         return g_return_mode;
    case R_CH1_EN: case R_CH2_EN:        return chan_of(id)->enabled ? 1u : 0u;
    case R_CH1_PROBE: case R_CH2_PROBE:  return (uint8_t)chan_of(id)->probe;
    case R_CH1_COUP: case R_CH2_COUP:    return (uint8_t)chan_of(id)->coupling;
    case R_CH1_BW: case R_CH2_BW:        return chan_of(id)->bw_limit ? 1u : 0u;
    case R_TRIG_MODE:                    return (uint8_t)ss->trigger.mode;
    case R_TRIG_EDGE:                    return (uint8_t)ss->trigger.edge;
    case R_TRIG_SRC:                     return (uint8_t)ss->trigger.source;
    case R_TRIG_LEVEL: {
        int v = (ss->trigger.level - TRIG_LEVEL_MIN + TRIG_LEVEL_STEP / 2) / TRIG_LEVEL_STEP;
        if (v < 0) v = 0;
        if (v >= (int)TRIG_LEVEL_VALUES) v = (int)TRIG_LEVEL_VALUES - 1;
        return (uint8_t)v;
    }
    case R_M_FREQ: case R_M_VPP: case R_M_VRMS:
    case R_M_DUTY: case R_M_PER: case R_M_CH2PP:
        return (ss->badge_hide & badge_bit(id)) ? 0u : 1u;
    case R_CURSORS:                      return (uint8_t)ss->cursor.mode;
#ifdef FEATURE_FFT
    case R_VIEW:                         return (uint8_t)scope_view;
#endif
    case R_SCALE:                        return ss->true_scale ? 1u : 0u;
    case R_PERSIST:                      return persist_enabled ? 1u : 0u;
    case R_MATH:                         return math_enabled ? (uint8_t)(math_op + 1u) : 0u;
    case R_THEME:                        return (uint8_t)theme_get_id();
    case R_SYS_SOUND:                    return sound_light_buzzer_enabled() ? 1u : 0u;
    case R_SYS_BRIGHT:                   return menu_bright_index(sound_light_get_brightness());
    case R_SYS_AUTOOFF:                  return menu_autooff_index(auto_shutdown_get_minutes());
    default:                             return 0u;
    }
}

/* Label of value `v` of an ENUM row. */
static const char *option_label(uint8_t id, uint8_t v, char *buf, size_t n)
{
    switch (id) {
    case R_MODE:                         return (v < MENU_MODE_COUNT) ? mode_labels[v] : "?";
    case R_CH1_EN: case R_CH2_EN:
    case R_SYS_SOUND:
    case R_PERSIST:                      return off_on[v ? 1 : 0];
    /* 20M: "On no hw" — no hardware path is known (menu_values.h). */
    case R_CH1_BW: case R_CH2_BW:        return menu_bw_value(v != 0u);
    case R_SYS_BRIGHT:                   return menu_bright_label(v);
    case R_SYS_AUTOOFF:                  return menu_autooff_label(v);
    case R_SCALE:                        return (v < 2u) ? scale_labels[v] : "?";
    case R_CH1_PROBE: case R_CH2_PROBE:  return (v < PROBE_COUNT) ? probe_labels[v] : "?";
    case R_CH1_COUP: case R_CH2_COUP:
        /* THE LABEL RULE (frontend.md item 0): what is IN FORCE on the relay,
         * verified against the pin, never the stored request `v`. */
        return menu_coupling_value(chan_num(id), chan_of(id)->coupling,
                                   fpga_coupling_in_force(chan_num(id)), buf, n);
    case R_TRIG_MODE:                    return (v < TRIG_COUNT) ? trigger_mode_labels[v] : "?";
    case R_TRIG_EDGE:                    return (v < TRIG_EDGE_COUNT) ? trigger_edge_labels[v] : "?";
    case R_TRIG_SRC:                     return (v < TRIG_SRC_COUNT) ? trigger_source_labels[v] : "?";
    case R_TRIG_LEVEL: {
        /* Report the wire, not the intent: the code fpga.c records as written
         * to reg 0x08 (the same number the old level popup showed). */
        const int level = TRIG_LEVEL_MIN + (int)v * TRIG_LEVEL_STEP;
        if (g_level_ok)
            snprintf(buf, n, "%+d  code %u", level, (unsigned)fpga_acq_trig_code_get());
        else
            snprintf(buf, n, "%+d  NOT SET", level);
        return buf;
    }
    case R_M_FREQ: case R_M_VPP: case R_M_VRMS:
    case R_M_DUTY: case R_M_PER: case R_M_CH2PP:
        return v ? "Shown" : "Hidden";
    case R_CURSORS:                      return (v < CURSOR_MODE_COUNT) ? cursor_labels[v] : "?";
#ifdef FEATURE_FFT
    case R_VIEW:                         return (v < SCOPE_VIEW_COUNT) ? view_labels[v] : "?";
#endif
    case R_MATH:                         return v ? math_channel_name((math_op_t)(v - 1u)) : "Off";
    case R_THEME:                        return theme_name((theme_id_t)v);
    default:                             return NULL;
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Availability — why a row or a value cannot be used
 * ═══════════════════════════════════════════════════════════════════ */

#if defined(FPGA_WARM_HANDOFF_TEST) && FPGA_WARM_HANDOFF_TEST
#define BUILD_WARM_HANDOFF 1
#else
#define BUILD_WARM_HANDOFF 0
#endif

static const char *ops_disabled(uint8_t id)
{
    switch (id) {
    /* Coupling drives the PD12/PD13 relays through fpga_apply_coupling().
     * Only the warm-handoff family takes those pins as GP outputs; every
     * other build may still have PD12 as EXMC A17, and the apply refuses
     * every value there (docs/ux-phase-1/frontend.md), so the row says so
     * instead of offering values that can never land. The 20 MHz row stays
     * live everywhere: it records the request (and may queue the legacy
     * word), and its value and note say there is no known hardware path. */
    case R_CH1_COUP: case R_CH2_COUP:
#if BUILD_WARM_HANDOFF
        return NULL;
#else
        return menu_note(MENU_NOTE_COUP_NO_PIN);
#endif
    /* trigger-modes.md D2/D4: the renderer's software trigger reads the
     * source, but no path sets it in the FPGA. Not offered as a trigger
     * control until one exists. */
    case R_TRIG_SRC:
        return "No hardware path yet (spec D2)";
#ifndef FEATURE_FFT
    case R_VIEW:
        return "FFT views not in this build";
#endif
    case R_SYS_STARTUP:
#if BUILD_WARM_HANDOFF
        /* main.c forces scope at boot in this build, so writing the record
         * would be a flash write with no effect. */
        return "This build always boots Scope";
#else
        return NULL;
#endif
    default:
        return NULL;
    }
}

/* The view the scope shows now, as a scope_view_pool.h id. */
static uint8_t current_view_id(void)
{
#ifdef FEATURE_FFT
    return (uint8_t)scope_view;
#else
    return SVP_VIEW_TIME;
#endif
}

static const char *ops_option_disabled(uint8_t id, uint8_t v)
{
    /* Every mode is offered in every build. Signal gen used to be refused in
     * the warm-handoff family, whose generator was inert (it drove DAC1, the
     * CH1 offset reference). It now drives DAC2/PA5 and really outputs there
     * (docs/ux-phase-1/siggen.md); in a SIGGEN_OUTPUT_ENABLE=0 build its own
     * screen says "OUTPUT N/A", so the mode is still worth entering. */
    if (id == R_MODE)
        return menu_mode_option_refusal(v);
    /* Math and persistence draw SYNTHETIC waveforms (scope_ui.c): never over
     * a live trace, so they cannot be switched on while capture runs. And
     * switching persistence ON claims the shared pool: outside the time view
     * that would evict the FFT from under a spectrum view (whose next SELECT
     * then wrote through a NULL window table — a HardFault) or fight X-Y for
     * the phosphor buffer. OFF is always allowed. scope_view_pool.h. */
    if (id == R_MATH || id == R_PERSIST)
        return scope_overlay_refusal(id == R_PERSIST, v, scope_acquisition_ready(),
                                     current_view_id());
    return NULL;
}

static const menu_ops_t g_ops = {
    ops_disabled, ops_count, ops_get, ops_option_disabled,
};

/* ═══════════════════════════════════════════════════════════════════
 * Read side
 * ═══════════════════════════════════════════════════════════════════ */

uint8_t           ui_menu_screen(void)      { return g_screen; }
const char       *ui_menu_refusal(void)     { return g_refusal; }
const menu_nav_t *ui_menu_nav(void)         { return &g_nav; }
device_mode_t     ui_menu_return_mode(void) { return (device_mode_t)g_return_mode; }

const char *ui_menu_row_disabled(const menu_row_t *r)
{
    return (r != NULL) ? ops_disabled(r->id) : NULL;
}

const char *ui_menu_row_value(const menu_row_t *r, char *buf, size_t n)
{
    if (r == NULL) return NULL;
    switch (r->kind) {
    case MENU_ROW_ENUM:
        return option_label(r->id, ops_get(r->id), buf, n);
    case MENU_ROW_ACTION:
        /* Synthetic data says so before you open it. */
        if (r->id == R_T_COMP || r->id == R_T_BODE) return "DEMO";
        return NULL;
    case MENU_ROW_CONFIRM:
        if (r->id == R_SYS_STARTUP)
            /* Greyed in this build (ops_disabled): show what it really does
             * at boot, not the stored record's mode that it would contradict. */
            return BUILD_WARM_HANDOFF ? "Scope (fixed)" : startup_mode_name(startup_mode);
        return NULL;
    case MENU_ROW_INFO:
        if (r->id == R_SYS_BATT) {
            const uint16_t mv = battery_read_mv();
            if (mv == 0u) return "no reading yet";
            if (battery_is_charging())
                snprintf(buf, n, "CHG  %u.%02uV", mv / 1000u, (mv % 1000u) / 10u);
            else
                snprintf(buf, n, "%u%%  %u.%02uV", (unsigned)battery_percent(),
                         mv / 1000u, (mv % 1000u) / 10u);
            return buf;
        }
        return NULL;
    default:
        return NULL;
    }
}

const char *ui_menu_row_note(const menu_row_t *r)
{
    if (r == NULL) return NULL;
    switch (r->id) {
    case R_MODE:
        return menu_note(MENU_NOTE_MODE);
    case R_CH1_EN: case R_CH2_EN:
        return "Hides the trace; its badges read \"off\"";
    case R_CH1_PROBE: case R_CH2_PROBE:
        /* scope_probe.h: V/div labels, badges and the cursor dV go through
         * the probe factor (binder B's scaling, piece 5). */
        return menu_note(MENU_NOTE_PROBE);
    case R_CH1_COUP: case R_CH2_COUP:
        return menu_coupling_note(chan_num(r->id), chan_of(r->id)->coupling,
                                  fpga_coupling_in_force(chan_num(r->id)));
    case R_CH1_BW: case R_CH2_BW:
        return menu_bw_note();
    case R_TRIG_EDGE:
        return "Software edge filter (FPGA fires on both)";
    case R_TRIG_LEVEL:
        return "Writes FPGA reg 0x08";
    case R_CURSORS:
        return "MOVE also cycles them";
    case R_SCALE:
        /* scope_cal_true_scale_ok(): ranges whose V/div reads "--" have no
         * gain, and True silently autofits there. */
        return "True: 1 div = V/div, calibrated ranges only (not --)";
    case R_M_FREQ: case R_M_VPP: case R_M_VRMS:
    case R_M_DUTY: case R_M_PER: case R_M_CH2PP:
        /* scope_ui.c layer 10: with cursors on, the badge rows carry the
         * cursor readouts instead, so "Shown" would show nothing. */
        return (scope_state_get()->cursor.mode != CURSOR_OFF)
               ? "Cursors on: their readouts replace the badges" : NULL;
    case R_PERSIST: case R_MATH:
        return scope_acquisition_ready() ? "DEMO overlay: hidden while capture runs"
                                         : "DEMO: synthetic overlay, not your signal";
    case R_T_RES:
        return "Real calculator. 'Measured' is DEMO";
    case R_SYS_ABOUT:
        return "Build, MCU, memory";
    case R_SYS_SOUND:
        return menu_note(MENU_NOTE_SOUND);
    case R_SYS_BRIGHT:
        return menu_note(MENU_NOTE_BRIGHT);
    case R_SYS_AUTOOFF:
        return menu_note(MENU_NOTE_AUTOOFF);
    default:
        return NULL;
    }
}

_Static_assert(STARTUP_COUNT == 2, "the Startup consequence names the one other mode");

const char *ui_menu_row_consequence(const menu_row_t *r)
{
    if (r == NULL || r->kind != MENU_ROW_CONFIRM) return NULL;
    if (r->id == R_SYS_STARTUP)      /* startup_mode_adjust(1) steps to the next */
        return (startup_mode == STARTUP_SCOPE) ? "Switches to Meter. Writes MCU flash"
                                               : "Switches to Scope. Writes MCU flash";
    return r->consequence;
}

/* ═══════════════════════════════════════════════════════════════════
 * Applying effects
 * ═══════════════════════════════════════════════════════════════════ */

#ifdef FEATURE_FFT
/* View change with the shared-pool lifecycle of scope_view_pool.h: the FFT
 * holds the pool exactly while a spectrum view (FFT / Split / Waterfall) is
 * shown. The View row can jump between any two views, so the decision is
 * "spectrum before vs spectrum after", not "time view or not" — the old rule
 * claimed the FFT for X-Y and kept an evicted claim on X-Y -> FFT. */
void ui_scope_set_view(uint8_t view)
{
    if (view >= SCOPE_VIEW_COUNT || view == (uint8_t)scope_view) return;
    const scope_view_t prev = scope_view;
    scope_view = (scope_view_t)view;
    /* Borrowed arrows (TRIGGER / cursors) are a time-view state: leaving it
     * hands them back, so nothing returns to the time view still borrowed
     * without the user having asked. */
    if (scope_view != SCOPE_VIEW_TIME)
        scope_state_get()->focus = SCOPE_FOCUS_BASE;

    if (scope_view_releases_phosphor((uint8_t)prev, (uint8_t)scope_view, persist_enabled))
        persist_deinit();            /* X-Y's borrowed pool back to free */

    const scope_view_pool_action_t act =
        scope_view_pool_action((uint8_t)prev, (uint8_t)scope_view);
    if (act == SVP_CLAIM_FFT) {
        fft_config_t fft_cfg;
        fft_cfg.window         = FFT_WINDOW_HANNING;
        fft_cfg.sample_rate_hz = 44100.0f;
        fft_cfg.ref_level_db   = 0.0f;
        fft_cfg.db_range       = 80.0f;
        fft_cfg.peak_count     = 4;
        fft_cfg.avg_count      = 0;
        fft_cfg.max_hold       = false;
        fft_cfg.zoom_start_bin = 1;
        fft_cfg.zoom_end_bin   = FFT_BINS - 1;
        fft_init(&fft_cfg);
    } else if (act == SVP_RELEASE_FFT) {
        fft_deinit();
    }
}
#endif

/* ON is only reachable in the time view (ops_option_disabled), where the FFT
 * holds no claim (scope_view_pool.h); the deinit stays as a belt. OFF releases
 * the pool only if persistence still owns it (persistence.c), and every
 * persistence consumer — this overlay and the X-Y view — re-claims it lazily
 * when it next draws, so turning it off can never leave a consumer writing
 * through a NULL buffer. */
static void set_persistence(bool on)
{
    if (on == persist_enabled) return;
    persist_enabled = on;
    if (on) {
#ifdef FEATURE_FFT
        if (fft_is_initialized())
            fft_deinit();
#endif
        persist_init();
        persist_set_mode(PERSIST_MEDIUM);
    } else {
        persist_deinit();
    }
}

/* fpga_apply_bw_limit() as menu_bw_apply() wants it: only a bad channel is a
 * refusal. NOT_SENT (USART2 dark) and QUEUED both record the request; neither
 * is a filter (tier NONE, the row's value and note say so). */
static bool bw_apply(uint8_t ch, bool on)
{
    return fpga_apply_bw_limit(ch, on) != FPGA_BW_REFUSED;
}

/* After a reset the scope_state holds the default coupling and 20M request;
 * make the relays follow now (plain GPIO, no acquisition pause — unlike the
 * vdiv/timebase/level push, which system_ctl.c defers to scope mode). A
 * refused apply shows as "!" / "?" through the label rule. */
static void push_frontend_defaults(void)
{
    const scope_state_t *ss = scope_state_get();
    (void)fpga_apply_coupling(1u, ss->ch1.coupling);
    (void)fpga_apply_coupling(2u, ss->ch2.coupling);
    (void)bw_apply(1u, ss->ch1.bw_limit);
    (void)bw_apply(2u, ss->ch2.bw_limit);
}

/* Returns the display command the change needs. */
static uint8_t apply_value(uint8_t id, uint8_t v)
{
    scope_state_t *ss = scope_state_get();

    switch (id) {
    case R_MODE:
        g_return_mode = v;           /* switched when the menu closes */
        break;
    case R_CH1_EN: case R_CH2_EN:       chan_of(id)->enabled  = (v != 0u);            break;
    case R_CH1_PROBE: case R_CH2_PROBE: chan_of(id)->probe    = (probe_t)v;           break;
    /* Coupling: the relay first, the request only if it took (the
     * fpga_apply_vdiv split). A refusal leaves the state alone and the
     * footer reads "CHn coupling NOT SET" until the next key. Every user
     * coupling change goes through here (or the shell's `fpga scope
     * coupling`, which applies too), which is what lets the boot restore
     * (FPGA_COUPLING_BOOT_RESTORE, Makefile) drive the persisted value. */
    case R_CH1_COUP: case R_CH2_COUP:
        g_refusal = menu_coupling_apply(chan_of(id), chan_num(id), (coupling_t)v,
                                        fpga_apply_coupling);
        break;
    case R_CH1_BW: case R_CH2_BW:
        g_refusal = menu_bw_apply(chan_of(id), chan_num(id), v != 0u, bw_apply);
        break;
    case R_TRIG_MODE:                   ss->trigger.mode      = (trigger_mode_t)v;    break;
    case R_TRIG_EDGE:                   ss->trigger.edge      = (trigger_edge_t)v;    break;
    case R_TRIG_LEVEL:
        ss->trigger.level = (int16_t)(TRIG_LEVEL_MIN + (int)v * TRIG_LEVEL_STEP);
        /* Through the ONE writer of reg 0x08 (input_handler.c's rule), so the
         * register, the persisted level and the marker cannot diverge. */
        g_level_ok = fpga_apply_trigger_level(ss->trigger.level);
        break;
    case R_M_FREQ: case R_M_VPP: case R_M_VRMS:
    case R_M_DUTY: case R_M_PER: case R_M_CH2PP:
        if (v) ss->badge_hide &= (uint8_t)~badge_bit(id);
        else   ss->badge_hide |= badge_bit(id);
        break;
    case R_CURSORS:
        scope_cursor_set_mode((cursor_mode_t)v);
        break;
#ifdef FEATURE_FFT
    case R_VIEW:
        ui_scope_set_view(v);
        break;
#endif
    case R_SCALE:   ss->true_scale = (v != 0u);  break;
    case R_PERSIST: set_persistence(v != 0u);    break;
    case R_MATH:
        if (v == 0u) { math_enabled = false; math_op = 0u; }
        else         { math_enabled = true;  math_op = (uint8_t)(v - 1u); }
        break;
    case R_THEME:
        theme_set((theme_id_t)v);
        status_bar_invalidate();
        return DCMD_REDRAW_ALL;      /* every colour on screen changed */
    /* System. The hardware follows on its own: the buzzer task reads
     * sound_light_buzzer_enabled() before each beep, and the input task's
     * idle pass right after this press (system_idle_service) pushes the
     * brightness to PB8. The auto power-off timer reads its timeout each
     * tick; this press is itself activity, so the window restarts. */
    case R_SYS_SOUND:   sound_light_set_buzzer(v != 0u);                         break;
    case R_SYS_BRIGHT:  (void)sound_light_set_brightness(menu_bright_percent(v)); break;
    case R_SYS_AUTOOFF: (void)auto_shutdown_set_minutes(menu_autooff_minutes(v)); break;
    default:
        break;
    }
    return DCMD_DRAW_SETTINGS;
}

static uint8_t open_screen(uint8_t screen)
{
    g_screen = screen;
    if (screen == UI_MENU_SCREEN_COMPONENT) comp_test_init();
    if (screen == UI_MENU_SCREEN_RESISTOR)  resistor_calc_init();
    return DCMD_REDRAW_ALL;          /* full screen + its own hint line */
}

static uint8_t run_action(uint8_t id)
{
    switch (id) {
    case R_T_COMP:    return open_screen(UI_MENU_SCREEN_COMPONENT);
    case R_T_RES:     return open_screen(UI_MENU_SCREEN_RESISTOR);
    case R_T_BODE:    return open_screen(UI_MENU_SCREEN_BODE);
    case R_SYS_ABOUT: return open_screen(UI_MENU_SCREEN_ABOUT);

    case R_SYS_STARTUP:
        startup_mode_adjust(1);      /* erases + programs MCU flash 0x080FF800 */
        return DCMD_DRAW_SETTINGS;

    case R_SYS_FWUPD:
        /* A save in flight finishes first: a reset mid-apply tears volume
         * "2:" metadata (screenshot_store_lock). Bounded; never given back,
         * we reset. Then the reboot boundary: anything still inside the
         * settle window would be lost, so flush (as the old Settings item
         * did). */
        (void)screenshot_store_lock(SCREENSHOT_LOCK_TIMEOUT_MS);
        (void)settings_store_flush(now_ms());
        dfu_request_reboot();
        return DCMD_REDRAW_ALL;      /* not reached */

    case R_SYS_RESET: {
        /* system_settings_reset() (tasks/system_ctl.h), not the bare
         * settings_factory_reset(): it also makes the hardware follow the
         * defaults the way the buttons do — vdiv relays, timebase and trigger
         * level on the first idle pass with the scope current (i.e. after the
         * menu closes back into it), the meter submode, the backlight. Blocks
         * this (input) task for the log erase, as the leaf documents. The
         * footer says what happened until the next key: OK, or which error. */
        const settings_reset_result_t r = system_settings_reset();
        if (r != SETTINGS_RESET_ERASE_FAILED)    /* failed: live settings kept */
            push_frontend_defaults();
        g_refusal = menu_reset_footer(r);
        status_bar_invalidate();
        return DCMD_REDRAW_ALL;      /* the theme may have changed */
    }

    default:
        return UI_MENU_NO_REDRAW;
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Open / close
 * ═══════════════════════════════════════════════════════════════════ */

/* The FPGA side of entering a mode — the hooks the old MENU cycle called.
 *
 * SIGNAL GENERATOR (docs/ux-phase-1/siggen.md section 6). Entering runs
 * fpga_enter_siggen_mode(): a no-op in the warm-handoff family (it would send
 * USART2 frames and re-posture PC11/PC12/PE4-6, which those builds must not;
 * the DAC2 generator needs none of it), the stock entry sequence elsewhere.
 * The output is NOT switched on by entering — OK on the generator screen does
 * that — and it is NOT switched off by leaving: in the warm-handoff family
 * fpga_enter_scope_mode() returns before its dac_output_stop(), so GEN keeps
 * running while the scope looks at it (the point of the feature). Two exits
 * do stop it, by their own hooks: the meter (fpga_set_meter_mode() stops the
 * DAC in FPGA_METER_SUBMODES builds) and, outside the warm-handoff family,
 * the scope. The generator model then reports OFF (signal_gen.c publishes
 * "requested AND running") and never restarts it by itself.
 *
 * METER (docs/ux-phase-1/meter.md section 4, "MENU into meter"): keys queued
 * while the transition blocked this task are dropped as STALE
 * (meter_ui_transition_done). The note's wait for a scan left mid-way is NOT
 * here: ui_menu_open() cancels the scan, and waiting for its revert on top of
 * the transition could hold the input task past its 2 s health deadline on
 * a wake timeout; that needs the bench numbers first. */
static void enter_mode_hooks(device_mode_t m)
{
    if (m == MODE_MULTIMETER) {
        fpga_set_meter_mode(meter_submode);
        meter_ui_transition_done();
    } else if (m == MODE_SIGNAL_GEN) {
        fpga_enter_siggen_mode();
    } else if (m == MODE_OSCILLOSCOPE) {
        fpga_enter_scope_mode();
    }
}

void ui_menu_open(ui_menu_entry_t where)
{
    if (current_mode == MODE_SETTINGS) return;

    g_opened_from = (uint8_t)current_mode;
    g_return_mode = (uint8_t)current_mode;
    g_screen      = UI_MENU_SCREEN_LIST;
    g_refusal     = NULL;

    /* ui_menu_entry_t values are root row indices (rows 1..5). Check the row
     * really is the submenu the shortcut names, so a reorder of root_rows[]
     * cannot silently send SELECT or PRM somewhere else: fall back to the top. */
    static const uint8_t want_id[] = { 0, R_CH1, R_CH2, R_TRIG, R_MEAS, R_DISP };
    if (where != UI_MENU_AT_TOP && (uint8_t)where < sizeof(want_id) &&
        (uint8_t)where < root_page.count &&
        root_rows[(uint8_t)where].id == want_id[(uint8_t)where])
        menu_open_at(&g_nav, &root_page, (uint8_t)where);
    else
        menu_open(&g_nav, &root_page);

    meter_autoselect_cancel();
    current_mode = MODE_SETTINGS;
    GPIOC->clr = (1U << 11);   /* PC11 LOW — meter MUX off, as Settings always did */
}

void ui_menu_force_close(void)
{
    menu_close(&g_nav);
    g_screen  = UI_MENU_SCREEN_LIST;
    g_refusal = NULL;
}

static void ui_menu_close(void)
{
    menu_close(&g_nav);
    g_screen = UI_MENU_SCREEN_LIST;

    const device_mode_t to = (device_mode_t)g_return_mode;
    current_mode = to;
    /* Re-run the FPGA entry hooks when the mode really changes, as the old
     * MENU cycle did on every step. Closing a menu back into the SCOPE skips
     * them: a scope re-init (outside the warm-handoff build) clears
     * data_ready and blanks the badges, and every scope setting the menu
     * touches is applied live by its own path above. Back into the METER they
     * run anyway — the menu dropped PC11 (meter MUX) while it was up, and the
     * submode command is what every entry into the meter has always sent.
     * PC11 itself follows current_mode in the display task. */
    if (to != (device_mode_t)g_opened_from || to == MODE_MULTIMETER)
        enter_mode_hooks(to);
    /* Leaving the menu is a deliberate boundary: commit now. */
    (void)settings_store_flush(now_ms());
}

/* ═══════════════════════════════════════════════════════════════════
 * Keys
 * ═══════════════════════════════════════════════════════════════════ */

static uint8_t tool_key(button_id_t b)
{
    switch (g_screen) {
    case UI_MENU_SCREEN_COMPONENT:
        if (b == BTN_SELECT) { comp_test_cycle_type(); return DCMD_DRAW_SETTINGS; }
        break;
    case UI_MENU_SCREEN_RESISTOR:
        switch (b) {
        case BTN_UP:     resistor_calc_change_color(1);   return DCMD_DRAW_SETTINGS;
        case BTN_DOWN:   resistor_calc_change_color(-1);  return DCMD_DRAW_SETTINGS;
        case BTN_LEFT:   resistor_calc_move_band(-1);     return DCMD_DRAW_SETTINGS;
        case BTN_RIGHT:  resistor_calc_move_band(1);      return DCMD_DRAW_SETTINGS;
        case BTN_SELECT: resistor_calc_simulate_measure(); return DCMD_DRAW_SETTINGS;
        default: break;
        }
        break;
    default:
        break;
    }
    /* OK and MENU leave every tool screen back to the list. */
    if (b == BTN_OK || b == BTN_MENU) {
        g_screen = UI_MENU_SCREEN_LIST;
        return DCMD_REDRAW_ALL;
    }
    return UI_MENU_NO_REDRAW;
}

uint8_t ui_menu_handle_key(button_id_t b)
{
    if (g_screen != UI_MENU_SCREEN_LIST)
        return tool_key(b);

    /* Every key reaches the navigator (menu_keys.h): a non-menu key must
     * still cancel a pending confirmation, as the hint promises — dropping it
     * here left "Firmware update" armed under "any other key:Cancel". */
    const menu_key_t k = menu_key_for_button(b);

    if (!menu_is_open(&g_nav))           /* opened by the shell, say */
        menu_open(&g_nav, &root_page);

    const menu_fx_t fx = menu_input(&g_nav, &g_ops, k);
    const char *was_refused = g_refusal;
    g_refusal = (fx.kind == MENU_FX_REFUSED) ? fx.reason : NULL;
    switch (fx.kind) {
    case MENU_FX_NONE:     /* the footer may still hold an old refusal */
                           return (was_refused != NULL) ? DCMD_DRAW_SETTINGS : UI_MENU_NO_REDRAW;
    case MENU_FX_VALUE:    return apply_value(fx.id, fx.value);
    case MENU_FX_ACTION:   return run_action(fx.id);
    case MENU_FX_CLOSE:    ui_menu_close(); return DCMD_REDRAW_ALL;
    case MENU_FX_REFUSED:  /* the footer shows fx.reason (ui_menu_refusal) */
    case MENU_FX_MOVED:
    case MENU_FX_ENTER:
    case MENU_FX_BACK:
    case MENU_FX_ARMED:
    case MENU_FX_CANCELLED:
    default:               return DCMD_DRAW_SETTINGS;
    }
}
