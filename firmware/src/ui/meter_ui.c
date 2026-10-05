/*
 * OpenScope 2C53T - Multimeter UI
 *
 * 11 local sub-modes mapped onto the recovered stock DMM selector families.
 * Current ranges and the capacitance/temperature split are local UI policy
 * over shared stock slots until additional stock/runtime evidence proves a
 * narrower hardware selector. uA is intentionally absent from this UI/submode
 * surface: no recovered stock selector, formatter path, or safe live trace
 * proves a microamp frontend/range yet.
 *   0: DC Voltage      1: AC Voltage      2: DC mA
 *   3: DC A            4: AC mA           5: AC A
 *   6: Resistance      7: Continuity      8: Diode
 *   9: Capacitance     10: Temperature
 *
 * 4 switchable layouts (OK to cycle today; the key is the binding's choice):
 *   Full  — Large digits with bar graph and min/max/avg (classic DMM)
 *   Chart — Reading on top, scrolling strip chart below
 *   Stats — Reading + histogram + min/max/avg/count statistics
 *   Fuse  — Fuse current tester, fed by the DC volts reading (fuse_ui.c)
 *
 * What the screen may claim per function (UNVERIFIED / NOT DECODED / NOT IN
 * BUILD tags) comes from meter_tier.c, which cites the bench record. REL is
 * the pure model in meter_rel.c and MIN/MAX/AVG the one in meter_stats.c;
 * this file owns one instance of each and draws them. The bar fill, the fuse
 * tester's input, the function step and the function-key gate are pure too
 * (meter_rel.c, meter_tier.c), all host-tested; what is left here is glue and
 * drawing. The API the key/menu binding calls is in meter_ui.h; intended call
 * sites are in docs/ux-phase-1/meter.md.
 */

#include "ui.h"
#include "lcd.h"
#include "font.h"
#include "theme.h"
#include "icons.h"
#include "meter_data.h"
#include "fpga.h"
#include "meter_voltage_wave.h"
#include "meter_autoselect.h"
#include "meter_rel.h"
#include "meter_stats.h"
#include "meter_tier.h"
#include "meter_ui.h"
#include "meter_keys.h"
#include "shared_mem.h"
#include "watchdog.h"
#include "at32f403a_407.h"
#include "FreeRTOS.h"
#include "task.h"
#include <string.h>

/* Layout constants */
#define METER_TOP       18          /* Below status bar */
#define METER_BOTTOM    (LCD_HEIGHT - 18)  /* Above info bar */
#define MAIN_READING_Y  30          /* Main digits vertical position */
#define UNIT_X          248         /* Right side for units */
#define BAR_Y           90          /* Bar graph vertical position */
#define BAR_X           16
#define BAR_W           288
#define BAR_H           10
#define SECONDARY_Y     115         /* Min/Max/Avg start */

/* Strip chart constants */
#define CHART_X         10
#define CHART_Y         80
#define CHART_W         300
#define CHART_H         120
#define CHART_SAMPLES   300         /* One sample per pixel column */

/* ═══════════════════════════════════════════════════════════════════
 * Meter mode descriptor table
 * ═══════════════════════════════════════════════════════════════════ */

typedef struct {
    const char *name;           /* Short name for status bar */
    const char *unit;           /* Display unit before the first frame */
    const char *ac_dc;          /* "DC", "AC", or "" */
    const char *range_text;     /* "Auto", or NULL where there is no range */
    float       bar_fs;         /* Bar full scale, in bar_unit */
    const char *bar_unit;       /* Unit of bar_fs (a meter_rel.c unit name) */
    const char *bar_max_label;  /* Label at right end of bar: bar_fs bar_unit */
    const char *symbol;         /* Extra symbol (e.g., "~" for AC, diode) */
} meter_mode_info_t;

/*
 * range_text: "Auto" is a statement about this firmware, not a guess about the
 * SoC. No range word exists in the function table (fpga_meter_plan.c; the
 * twelve words of #15 select functions only) and nothing here commands one, so
 * whatever range the SoC is in, it chose it. The SoC visibly does choose:
 * the same Resistance function returns 0.17 Ohm, 2.169 kOhm and 297.8 kOhm
 * bands (EXP-206), and Capacitance both nF and uF. Continuity, Diode and
 * Temperature have no range to speak of, so they print none. The old labels
 * ("Auto 20kOhm", "Auto 200mA", "200 Ohm", "Thermo") named ranges nobody had
 * observed; the old demo_value / demo_bar_pct columns were unused fake
 * readings and are gone.
 *
 * bar_fs / bar_max_label: the bar is a fixed-scale analog bar, so its label is
 * its scale. Until 2026-10-02 DC and AC volts printed "Auto" here while the
 * fraction came from a 20 V / 200 V full scale. DC volts' bar is 10 V, not
 * 20 V: nothing above 10 V has been read against a known source
 * (docs/specs/README.md lists "DCV >10 V" as known-wrong; meter_tier.c), so
 * the scale does not advertise that range. A reading above 10 V pegs it.
 */
static const meter_mode_info_t meter_modes[METER_SUBMODE_COUNT] = {
    /* 0: DC Voltage */
    { "DC Voltage",  "V",    "DC", "Auto", 10.0f,  "V",    "10V",    ""  },
    /* 1: AC Voltage */
    { "AC Voltage",  "V",    "AC", "Auto", 200.0f, "V",    "200V",   "~" },
    /* 2: DC Current (small) */
    { "DC mA",       "mA",   "DC", "Auto", 200.0f, "mA",   "200mA",  ""  },
    /* 3: DC Current (large) */
    { "DC Current",  "A",    "DC", "Auto", 10.0f,  "A",    "10A",    ""  },
    /* 4: AC Current (small) */
    { "AC mA",       "mA",   "AC", "Auto", 200.0f, "mA",   "200mA",  "~" },
    /* 5: AC Current (large) */
    { "AC Current",  "A",    "AC", "Auto", 10.0f,  "A",    "10A",    "~" },
    /* 6: Resistance */
    { "Resistance",  "kOhm", "",   "Auto", 20.0f,  "kOhm", "20kOhm", ""  },
    /* 7: Continuity */
    { "Continuity",  "Ohm",  "",   NULL,   200.0f, "Ohm",  "200Ohm", ""  },
    /* 8: Diode */
    { "Diode",       "V",    "",   NULL,   2.0f,   "V",    "2V",     ""  },
    /* 9: Capacitance */
    { "Capacitance", "nF",   "",   "Auto", 200.0f, "nF",   "200nF",  ""  },
    /* 10: Temperature */
    { "Temperature", "C",    "",   NULL,   100.0f, "C",    "100C",   ""  },
};

/* ═══════════════════════════════════════════════════════════════════
 * Min / Max / Avg tracking state
 * ═══════════════════════════════════════════════════════════════════ */

/*
 * MIN/MAX/AVG/P-P: the pure model in meter_stats.c (units across the SoC's
 * autorange, live numbers only, each statistic at the resolution of the
 * readings behind it; host-tested). Only live numbers reach it.
 *
 * The strip chart and the HOLD stability check work in chart_unit, the unit
 * of the first reading after a reset (valid while meter_stats.valid), with
 * every later reading converted into it. The histogram bins in the family's
 * base unit, like the statistics.
 */
static meter_stats_t meter_stats;
static meter_unit_t  chart_unit;

/* HOLD keeps the reading it locked on with its own unit and resolution, so a
 * held 1.6144 V is shown as 1.6144 V and not re-labelled by whatever unit the
 * live frames move to. meter_hold_value (main.c) holds the number. */
static meter_unit_t meter_hold_unit;
static uint8_t meter_hold_decimals;

/* The one REL instance. Written by the input task (meter_ui_rel_*), read by
 * the display task (draw_meter_screen); every access is a critical section,
 * so a key press can never be half-applied under a redraw. main.c's
 * meter_rel_enabled / meter_rel_reference are kept as a mirror for any
 * reader of the old globals; nothing in the tree reads them today. */
static meter_rel_t meter_rel_state;

/* A transient banner (SWITCHING / AUTO SCAN) was drawn last frame: ask main.c
 * for the 1 s heartbeat so it is erased even if no new reading arrives. */
static bool meter_transient_shown;

/* When the last function change (meter_ui_change_function, or a transition
 * the binding reports with meter_ui_transition_done) finished: keys queued
 * while it blocked are dropped (meter_fn_key_gate, METER_FN_KEY_STALE). */
static TickType_t meter_fn_change_done_tick;
static bool       meter_fn_change_done_valid;

/* FPGA frame debug overlay toggle. Default off in release builds.
 * Flip to true from the debugger, a future settings entry, or a
 * button handler to re-enable the three-line RX frame / BCD / f6
 * history strip at the bottom of the meter screen. Used during
 * the low-Ω band-interpretation reverse engineering session
 * (2026-04-04) — see meter_data.c for the band override story. */
static bool meter_debug_overlay = false;

volatile uint32_t meter_screen_draw_count;
volatile uint32_t meter_screen_full_clear_count;
volatile uint32_t meter_screen_partial_clear_count;
volatile uint32_t meter_screen_last_draw_us;
volatile uint32_t meter_screen_max_draw_us;
volatile uint32_t meter_screen_over_budget_count;
volatile uint32_t meter_screen_last_reading_display_update;
volatile uint8_t  meter_screen_last_full_clear;
volatile uint8_t  meter_screen_last_live;
volatile uint8_t  meter_screen_last_continuity_flash;

static bool       meter_screen_retained_valid;
static uint8_t    meter_screen_last_mode;
static uint8_t    meter_screen_last_layout;
static theme_id_t meter_screen_last_theme;
static bool       meter_screen_last_rel_enabled;
static bool       meter_screen_last_hold_enabled;
static bool       meter_screen_last_hold_locked;
static bool       meter_screen_last_debug_overlay;

#define METER_LCD_FRAME_BUDGET_US 16667U

static uint32_t meter_draw_cycles_now(void)
{
#ifdef EMULATOR_BUILD
    return 0;
#else
    static bool dwt_ready;

    if (!dwt_ready) {
        CoreDebug->DEMCR |= CoreDebug_DEMCR_TRCENA_Msk;
        DWT->CYCCNT = 0;
        DWT->CTRL |= DWT_CTRL_CYCCNTENA_Msk;
        dwt_ready = true;
    }
    return DWT->CYCCNT;
#endif
}

static void meter_record_draw_time(uint32_t start_cycles, bool full_clear)
{
#ifdef EMULATOR_BUILD
    (void)start_cycles;
    (void)full_clear;
#else
    uint32_t elapsed_cycles = DWT->CYCCNT - start_cycles;
    uint32_t cycles_per_us = system_core_clock / 1000000U;
    if (cycles_per_us == 0U) cycles_per_us = 1U;

    uint32_t elapsed_us = elapsed_cycles / cycles_per_us;
    meter_screen_last_draw_us = elapsed_us;
    if (elapsed_us > meter_screen_max_draw_us) {
        meter_screen_max_draw_us = elapsed_us;
    }
    if (elapsed_us > METER_LCD_FRAME_BUDGET_US) {
        meter_screen_over_budget_count++;
    }
    meter_screen_last_full_clear = full_clear ? 1U : 0U;
#endif
}

void meter_toggle_debug_overlay(void)
{
    meter_debug_overlay = !meter_debug_overlay;
}

/* Strip chart ring buffer */
static float chart_buf[CHART_SAMPLES];
static uint16_t chart_head;         /* Next write position */
static uint16_t chart_count;        /* Number of samples stored */
static float chart_min;             /* Auto-scale range */
static float chart_max;

/* Histogram for stats view (20 bins) */
#define HIST_BINS       20
static uint32_t hist_bins[HIST_BINS];
static float hist_min_val;
static float hist_max_val;
static uint32_t hist_total;

/* Auto-hold stability tracking */
#define HOLD_STABLE_COUNT   5       /* Consecutive stable readings to lock */
#define HOLD_THRESHOLD      0.005f  /* Stability threshold (0.5% of reading) */
static float hold_prev_value;
static uint8_t hold_stable_count;

static void meter_chart_hist_reset(void)
{
    /* Reset chart */
    chart_head = 0;
    chart_count = 0;
    chart_min = 0.0f;
    chart_max = 0.0f;

    /* Reset histogram */
    memset(hist_bins, 0, sizeof(hist_bins));
    hist_total = 0;
}

void meter_reset_minmaxavg(void)
{
    meter_stats_reset(&meter_stats);
    meter_chart_hist_reset();

    /* Reset hold stability tracking */
    hold_stable_count = 0;
    meter_hold_locked = false;
}

static void meter_update_stats(const meter_view_t *v)
{
    bool restarted = false;
    float value = v->value;

    if (!meter_stats_add(&meter_stats, v, &restarted)) {
        return;
    }
    if (restarted) {
        /* A different quantity under the same function (a DCV frame that
         * carries Hz): the model started over, so does the chart. */
        meter_chart_hist_reset();
    }
    if (meter_stats.count == 1u) {
        chart_unit = v->unit;
    } else if (!meter_unit_convert(v->value, v->unit, chart_unit, &value)) {
        value = v->value;   /* same family by construction; never taken */
    }

    /* Add to strip chart */
    chart_buf[chart_head] = value;
    chart_head = (chart_head + 1) % CHART_SAMPLES;
    if (chart_count < CHART_SAMPLES) chart_count++;

    /* Update chart auto-scale */
    if (chart_count == 1) {
        chart_min = value - 1.0f;
        chart_max = value + 1.0f;
    } else {
        if (value < chart_min) chart_min = value - (chart_max - chart_min) * 0.1f;
        if (value > chart_max) chart_max = value + (chart_max - chart_min) * 0.1f;
    }
    /* Prevent zero range */
    if (chart_max - chart_min < 0.01f) {
        chart_min -= 0.5f;
        chart_max += 0.5f;
    }

    /* Auto-hold stability detection, in chart_unit. |prev|: a negative
     * reading used to get the 0.001 floor instead of 0.5 %. */
    if (meter_hold_enabled && !meter_hold_locked) {
        float threshold = (hold_prev_value < 0.0f ? -hold_prev_value
                                                  : hold_prev_value) *
                          HOLD_THRESHOLD;
        if (threshold < 0.001f) threshold = 0.001f;
        float diff = value - hold_prev_value;
        if (diff < 0) diff = -diff;

        if (diff < threshold) {
            hold_stable_count++;
            if (hold_stable_count >= HOLD_STABLE_COUNT) {
                /* Lock on the reading as the meter printed it. */
                meter_hold_value = v->value;
                meter_hold_unit = v->unit;
                meter_hold_decimals = v->decimals;
                meter_hold_locked = true;
            }
        } else {
            hold_stable_count = 0;
        }
        hold_prev_value = value;
    }

    /* Update histogram, in the family's base unit like the statistics */
    float base;
    meter_unit_t base_unit = { v->unit.family, 0 };
    if (meter_stats.max_base > meter_stats.min_base &&
        meter_unit_convert(v->value, v->unit, base_unit, &base)) {
        float range = meter_stats.max_base - meter_stats.min_base;
        int bin = (int)((base - meter_stats.min_base) / range * (HIST_BINS - 1));
        if (bin < 0) bin = 0;
        if (bin >= HIST_BINS) bin = HIST_BINS - 1;
        hist_bins[bin]++;
        hist_total++;
        hist_min_val = meter_stats.min_base;
        hist_max_val = meter_stats.max_base;
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Helper: format float into buffer
 * ═══════════════════════════════════════════════════════════════════ */

static void fmt_float(char *buf, int buf_size, float val, int decimals)
{
    int i = 0;
    if (val < 0.0f) {
        buf[i++] = '-';
        val = -val;
    }

    uint32_t int_part = (uint32_t)val;
    float frac_part = val - (float)int_part;

    char tmp[12];
    int t = 0;
    if (int_part == 0) {
        tmp[t++] = '0';
    } else {
        while (int_part > 0 && t < 11) {
            tmp[t++] = '0' + (int_part % 10);
            int_part /= 10;
        }
    }
    for (int j = t - 1; j >= 0 && i < buf_size - 1; j--) {
        buf[i++] = tmp[j];
    }

    if (decimals > 0 && i < buf_size - 2) {
        buf[i++] = '.';
        for (int d = 0; d < decimals && i < buf_size - 1; d++) {
            frac_part *= 10.0f;
            int digit = (int)frac_part;
            if (digit > 9) digit = 9;
            buf[i++] = '0' + digit;
            frac_part -= (float)digit;
        }
    }
    buf[i] = '\0';
}

/* ═══════════════════════════════════════════════════════════════════
 * Shared drawing helpers
 * ═══════════════════════════════════════════════════════════════════ */

static void draw_bar_graph(uint16_t x, uint16_t y, uint16_t w, uint16_t h,
                           float fraction, uint16_t fg_color)
{
    const theme_t *th = theme_get();

    lcd_fill_rect(x, y, w, h, th->grid);

    uint16_t fill_w = (uint16_t)(fraction * w);
    if (fill_w > w) fill_w = w;
    if (fill_w > 0) {
        lcd_fill_rect(x, y, fill_w, h, fg_color);
    }

    for (int i = 1; i <= 3; i++) {
        uint16_t tick_x = x + (w * i) / 4;
        lcd_fill_rect(tick_x, y, 1, h, th->grid_center);
    }
}

static void panel_set_pixel(uint16_t *panel, uint16_t w, uint16_t h,
                            uint16_t x, uint16_t y, uint16_t color)
{
    if (x < w && y < h) {
        panel[(uint32_t)y * w + x] = color;
    }
}

static void panel_draw_meter_wave_line(uint16_t *panel, uint16_t w, uint16_t h,
                                       uint16_t x0, uint16_t y0,
                                       uint16_t x1, uint16_t y1,
                                       uint16_t color)
{
    uint16_t y_min = y0 < y1 ? y0 : y1;
    uint16_t y_max = y0 < y1 ? y1 : y0;

    panel_set_pixel(panel, w, h, x1, y1, color);
    for (uint16_t yy = y_min + 1; yy < y_max; yy++) {
        panel_set_pixel(panel, w, h, x0, yy, color);
    }
}

static void draw_meter_wave_line(uint16_t x0, uint16_t y0,
                                 uint16_t x1, uint16_t y1,
                                 uint16_t color)
{
    uint16_t y_min = y0 < y1 ? y0 : y1;
    uint16_t y_max = y0 < y1 ? y1 : y0;

    lcd_set_pixel(x1, y1, color);
    for (uint16_t yy = y_min + 1; yy < y_max; yy++) {
        lcd_set_pixel(x0, yy, color);
    }
}

static uint32_t meter_wave_snapshot_hash(const meter_voltage_wave_snapshot_t *snap)
{
    uint32_t h = 2166136261u;
    uint16_t count = snap->count;
    if (count > METER_VOLTAGE_WAVE_RENDER_POINTS) {
        count = METER_VOLTAGE_WAVE_RENDER_POINTS;
    }

    h ^= count; h *= 16777619u;
    for (uint16_t i = 0; i < count; i++) {
        h ^= snap->y[i]; h *= 16777619u;
        h ^= snap->env_min[i]; h *= 16777619u;
        h ^= snap->env_max[i]; h *= 16777619u;
    }
    return h;
}

static bool meter_wave_panel_retained;
static uint8_t meter_wave_last_mode;
static uint16_t meter_wave_last_w;
static uint16_t meter_wave_last_h;
static uint8_t meter_wave_last_raw_min;
static uint8_t meter_wave_last_raw_max;
static uint8_t meter_wave_last_raw_last;
static uint16_t meter_wave_last_peak_to_peak;
static int meter_wave_last_freq_i10;
static int meter_wave_last_current_mv;
static uint32_t meter_wave_last_hash;
static bool meter_wave_last_synced;

static void draw_voltage_wave_panel(uint16_t x, uint16_t y,
                                    uint16_t w, uint16_t h,
                                    uint8_t mode, float current_val,
                                    const char *current_unit,
                                    float aux_freq_hz,
                                    const theme_t *th,
                                    bool force_redraw)
{
    static meter_voltage_wave_snapshot_t snap;
    char buf[16];
    shmem_owner_t owner = shared_mem_owner();
    uint16_t *panel = NULL;
    uint32_t panel_pixels = (uint32_t)w * h;

    meter_voltage_wave_snapshot(&snap, w, aux_freq_hz);

    float current_volts = current_val;
    if (current_unit != NULL && strcmp(current_unit, "mV") == 0) {
        current_volts = current_val / 1000.0f;
    }
    meter_voltage_wave_scale_t scale =
        meter_voltage_wave_scale_from_dmm_rms(&snap, current_volts);
    int freq_i10 = (int)(snap.freq_hz * 10.0f + 0.5f);
    int current_mv = (int)(current_volts * 1000.0f + (current_volts >= 0.0f ? 0.5f : -0.5f));
    int scale_ref_mv = scale.valid ? current_mv : 0;
    uint32_t wave_hash = meter_wave_snapshot_hash(&snap);
    bool same_panel =
        !force_redraw && meter_wave_panel_retained &&
        meter_wave_last_mode == mode &&
        meter_wave_last_w == w &&
        meter_wave_last_h == h &&
        meter_wave_last_raw_min == snap.raw_min &&
        meter_wave_last_raw_max == snap.raw_max &&
        meter_wave_last_raw_last == snap.raw_last &&
        meter_wave_last_peak_to_peak == snap.peak_to_peak_raw &&
        meter_wave_last_freq_i10 == freq_i10 &&
        meter_wave_last_current_mv == scale_ref_mv &&
        meter_wave_last_hash == wave_hash &&
        meter_wave_last_synced == snap.synced;

    if (same_panel) {
        return;
    }

    lcd_fill_rect(x - 1, y - 1, w + 2, 1, th->grid_center);
    lcd_fill_rect(x - 1, y + h, w + 2, 1, th->grid_center);
    lcd_fill_rect(x - 1, y, 1, h, th->grid_center);
    lcd_fill_rect(x + w, y, 1, h, th->grid_center);

    if ((panel_pixels * sizeof(uint16_t)) <= shared_mem_size()) {
        if (owner == SHMEM_OWNER_DISPLAY) {
            panel = (uint16_t *)shared_mem_get(SHMEM_OWNER_DISPLAY);
        } else if (owner == SHMEM_OWNER_NONE) {
            panel = (uint16_t *)shared_mem_acquire(SHMEM_OWNER_DISPLAY);
        }
    }

    if (panel != NULL) {
        for (uint32_t i = 0; i < panel_pixels; i++) {
            panel[i] = th->background;
        }
    } else {
        lcd_fill_rect(x, y, w, h, th->background);
    }

    for (int g = 1; g < 4; g++) {
        uint16_t gy = (uint16_t)((h * g) / 4);
        for (uint16_t gx = 0; gx < w; gx += 4) {
            if (panel != NULL) {
                panel_set_pixel(panel, w, h, gx, gy, th->grid);
            } else {
                lcd_set_pixel(x + gx, y + gy, th->grid);
            }
        }
    }
    for (uint16_t gx = 0; gx < w; gx += 2) {
        if (panel != NULL) {
            panel_set_pixel(panel, w, h, gx, h / 2, th->grid_center);
        } else {
            lcd_set_pixel(x + gx, y + h / 2, th->grid_center);
        }
    }

    lcd_fill_rect(x, y - 13, w, 13, th->background);
    lcd_fill_rect(x, y + h + 2, 120, 13, th->background);
    /* User-facing title. It read "SPI3 meter ADC probe" until 2026-09-30 --
     * a developer label that the README screenshot then showed. */
    const bool wave_src = fpga_meter_wave_available();
    const char *panel_title = (snap.stuck_high || !wave_src) ? "DMM waveform unavailable"
                                                             : "DMM waveform";
    font_draw_string(x, y - 13, panel_title,
                     snap.stuck_high ? th->warning : th->text_secondary,
                     th->background, &font_small);

    if (snap.count < 2 || !snap.has_signal) {
        if (panel != NULL) {
            lcd_blit_rect(x, y, w, h, panel);
        }
        /* In builds without the sampler task the panel can never fill, so
         * "Waiting for DMM samples" promised data that was never coming
         * (seen in the v0.4.0 screenshots). Say what is true. */
        const char *msg = !wave_src ? "Not in this firmware build" :
                          snap.stuck_high ? "SPI3 probe flat FF" :
                          "Waiting for DMM samples";
        font_draw_string(x + 56, y + h / 2 - 6, msg,
                         (snap.stuck_high && wave_src) ? th->warning : th->text_secondary,
                         th->background, &font_small);
        meter_wave_panel_retained = true;
        meter_wave_last_mode = mode;
        meter_wave_last_w = w;
        meter_wave_last_h = h;
        meter_wave_last_raw_min = snap.raw_min;
        meter_wave_last_raw_max = snap.raw_max;
        meter_wave_last_raw_last = snap.raw_last;
        meter_wave_last_peak_to_peak = snap.peak_to_peak_raw;
        meter_wave_last_freq_i10 = freq_i10;
        meter_wave_last_current_mv = scale_ref_mv;
        meter_wave_last_hash = wave_hash;
        meter_wave_last_synced = snap.synced;
        return;
    }

    uint16_t prev_y = 0;
    for (uint16_t i = 0; i < snap.count && i < w; i++) {
        uint16_t py = h - 1 - (uint16_t)((uint32_t)snap.y[i] * (h - 2) / 255U);
        uint16_t ey_min = h - 1 - (uint16_t)((uint32_t)snap.env_min[i] * (h - 2) / 255U);
        uint16_t ey_max = h - 1 - (uint16_t)((uint32_t)snap.env_max[i] * (h - 2) / 255U);

        if (panel != NULL) {
            panel_draw_meter_wave_line(panel, w, h, i, ey_min, i, ey_max, th->grid_center);
            if (i > 0) {
                panel_draw_meter_wave_line(panel, w, h, i - 1, prev_y, i, py, th->ch1);
            } else {
                panel_set_pixel(panel, w, h, i, py, th->ch1);
            }
        } else {
            draw_meter_wave_line(x + i, y + ey_min, x + i, y + ey_max, th->grid_center);
            if (i > 0) {
                draw_meter_wave_line(x + i - 1, y + prev_y, x + i, y + py, th->ch1);
            } else {
                lcd_set_pixel(x + i, y + py, th->ch1);
            }
        }
        prev_y = py;
    }

    if (panel != NULL) {
        lcd_blit_rect(x, y, w, h, panel);
    }

    if (snap.freq_hz >= 1.0f) {
        fmt_float(buf, sizeof(buf), snap.freq_hz, 1);
        font_draw_string_right(x + w - 16, y - 13, buf,
                               snap.synced ? th->success : th->text_secondary,
                               th->background, &font_small);
        font_draw_string(x + w - 12, y - 13, "Hz",
                         snap.synced ? th->success : th->text_secondary,
                         th->background, &font_small);
    }

    if (mode == 1 && scale.valid) {
        float est_pp = meter_voltage_wave_peak_to_peak_volts(&snap, scale);
        const char *pp_unit = "V";
        if (est_pp < 1.0f) {
            est_pp *= 1000.0f;
            pp_unit = "mV";
        }
        fmt_float(buf, sizeof(buf), est_pp, est_pp < 10.0f ? 2 : 1);
        font_draw_string(x, y + h + 2, "P-P~",
                         th->text_secondary, th->background, &font_small);
        font_draw_string(x + 30, y + h + 2, buf,
                         th->text_secondary, th->background, &font_small);
        font_draw_string(x + 72, y + h + 2, pp_unit,
                         th->text_secondary, th->background, &font_small);
    } else {
        font_draw_string(x, y + h + 2, mode == 0 ? "ripple shape" : "shape only",
                         th->text_secondary, th->background, &font_small);
    }

    meter_wave_panel_retained = true;
    meter_wave_last_mode = mode;
    meter_wave_last_w = w;
    meter_wave_last_h = h;
    meter_wave_last_raw_min = snap.raw_min;
    meter_wave_last_raw_max = snap.raw_max;
    meter_wave_last_raw_last = snap.raw_last;
    meter_wave_last_peak_to_peak = snap.peak_to_peak_raw;
    meter_wave_last_freq_i10 = freq_i10;
    meter_wave_last_current_mv = scale_ref_mv;
    meter_wave_last_hash = wave_hash;
    meter_wave_last_synced = snap.synced;
}

static bool live_reading_for_mode(const meter_reading_t *reading, uint8_t mode)
{
    return reading->valid &&
           reading->submode == mode &&
           reading->result_class != METER_RESULT_NONE;
}

/* Live unit string: prefer the suffix decoded by meter_data from the
 * current frame only when that frame belongs to the displayed submode.
 * Otherwise stale voltage readings can be relabeled as amps/ohms/Hz while
 * the meter frontend is still settling after a mode change. */
static const char *live_unit(const meter_mode_info_t *m,
                             const meter_reading_t *reading,
                             uint8_t mode)
{
    if (live_reading_for_mode(reading, mode) &&
        reading->unit_suffix != NULL &&
        reading->unit_suffix[0] != '\0') {
        return reading->unit_suffix;
    }
    return m->unit;
}

static bool live_voltage_auto_ac(const meter_reading_t *reading, uint8_t mode)
{
    return mode == 0 &&
           live_reading_for_mode(reading, mode) &&
           reading->aux_freq_hz >= 1.0f;
}

static const char *live_ac_dc(const meter_mode_info_t *m,
                              const meter_reading_t *reading,
                              uint8_t mode)
{
    return live_voltage_auto_ac(reading, mode) ? "AC" : m->ac_dc;
}

static const char *live_symbol(const meter_mode_info_t *m,
                               const meter_reading_t *reading,
                               uint8_t mode)
{
    return live_voltage_auto_ac(reading, mode) ? "~" : m->symbol;
}

/* "Auto" where the SoC chooses the range, "" where the function has none
 * (see the meter_modes comment). */
static const char *range_text(const meter_mode_info_t *m)
{
    return m->range_text != NULL ? m->range_text : "";
}

/* Draw the main reading (shared by all layouts)
 * value_str: the string to display
 * unit_override: the held reading's unit while HOLD is locked, else NULL */
static void draw_main_reading(const meter_mode_info_t *m, const theme_t *th,
                              const meter_reading_t *reading,
                              uint8_t mode, uint16_t y, bool compact,
                              const char *value_str,
                              const char *unit_override)
{
    const char *unit_str = unit_override != NULL ? unit_override
                                                 : live_unit(m, reading, mode);
    /* Main reading
     *
     * font_xlarge only has the numeric subset 0-9, '.', '-', '+', ':', ' '
     * plus unit letters V/A/k/m/M/H/z/W/F/O. Special state strings like
     * "OL", "CONT", "ERR", "---" contain letters (L, N, T, R, -) that
     * aren't in the xlarge font — they silently drop and the user sees
     * a truncated display (for example "OL" becoming only "O").
     * Fall back to font_large for non-numeric state strings. */
    bool is_numeric = true;
    for (const char *p = value_str; *p; p++) {
        char c = *p;
        if (!((c >= '0' && c <= '9') || c == '.' || c == '-' || c == '+' || c == ' ')) {
            is_numeric = false;
            break;
        }
    }
    const font_t *main_font =
        compact        ? &font_large :
        is_numeric     ? &font_xlarge :
                         &font_large;
    /* A long REL difference ("-9899999.83" is 283 px in font_xlarge, against
     * 200 px for "-9923.83") does not fit
     * between the "<" arrow (x 4..11) and the unit column (x 240); glyphs past
     * the edge are dropped, not clipped (font.c), so step down a size instead
     * of losing digits. */
    if (main_font == &font_xlarge &&
        font_string_width(value_str, &font_xlarge) > 226U) {
        main_font = &font_large;
    }
    if (!compact) {
        lcd_fill_rect(0, y, 244, font_xlarge.height, th->background);
    }
    font_draw_string_right(240, y, value_str,
                           th->text_primary, th->background, main_font);

    /* Unit label — use the live suffix decoded by meter_data from the
     * current USART frame. Falls back to the static mode table string
     * before any data has arrived. */
    uint16_t unit_y = compact ? y + 2 : y + 4;
    if (!compact && (mode == 0 || mode == 1)) {
        lcd_fill_rect(UNIT_X, unit_y, LCD_WIDTH - UNIT_X, 44, th->background);
    }
    /* "MOhm" in font_large is 67 px and would run under the ">" arrow at
     * x 309..316; anything wider than the 60 px gap drops to font_medium. */
    const font_t *unit_font = compact ? &font_medium : &font_large;
    if (!compact && font_string_width(unit_str, &font_large) > 60U) {
        unit_font = &font_medium;
    }
    font_draw_string(UNIT_X, unit_y, unit_str,
                     th->ch1, th->background, unit_font);

    if (!compact) {
        /* Mode indicator arrows (show L/R navigation). Drawn AFTER the unit
         * area is cleared: in DC/AC volts that fill (UNIT_X..LCD_WIDTH, rows
         * unit_y..+44) used to erase most of the ">" that was drawn first
         * (v0.4.0 screenshot, ui-map section 3). */
        font_draw_string(4, y, "<",
                         th->text_secondary, th->background, &font_small);
        font_draw_string_right(LCD_WIDTH - 4, y, ">",
                               th->text_secondary, th->background, &font_small);
    }

    /* AC/DC indicator */
    const char *ac_dc = live_ac_dc(m, reading, mode);
    const char *symbol = live_symbol(m, reading, mode);
    if (ac_dc[0] != '\0') {
        uint16_t ac_y = compact ? y + 18 : y + 30;
        font_draw_string(UNIT_X, ac_y, ac_dc,
                         th->text_secondary, th->background, &font_small);
        if (symbol[0] == '~') {
            font_draw_string(UNIT_X + 20, ac_y, "~",
                             th->ch1, th->background, &font_small);
        }
    }
}

/*
 * Continuity badge: SHORT on the stock continuity marker (digit pattern
 * 12/0A/5, the glyph stock's buzzer keys on, FPGA_TASK_ANALYSIS.md section 8),
 * OPEN on OL, nothing on a plain number. The rule and its evidence are in
 * meter_continuity_badge() (meter_tier.c, host-tested on the EXP-206 frames).
 * Until 2026-10-02 shorted leads, which decode as a NORMAL 0.17 Ohm with no
 * marker, were drawn as "OPEN". Whether a number should also light SHORT (and
 * beep) needs the SoC's threshold measured: see docs/ux-phase-1/meter.md.
 */
static void draw_buzzer_indicator(uint16_t x, uint16_t y, const theme_t *th,
                                  meter_cont_badge_t state)
{
    if (state == METER_CONT_SHORT) {
        /* Large prominent continuity badge with green background. */
        uint16_t badge_w = 100;
        uint16_t badge_h = 28;
        lcd_fill_rect(x - 4, y - 2, badge_w, badge_h, th->success);
        font_draw_string(x + 4, y, "SHORT", th->background, th->success, &font_large);
    } else if (state == METER_CONT_OPEN) {
        font_draw_string(x, y, "OPEN", th->text_secondary, th->background, &font_large);
    }
}

static bool meter_continuity_short_active(const meter_reading_t *reading,
                                          bool has_live_reading,
                                          float current_val)
{
    static uint8_t continuity_latch_frames;

    if (!has_live_reading) {
        continuity_latch_frames = 0;
        return false;
    }

    if (reading->continuity_beep ||
        reading->result_class == METER_RESULT_CONTINUITY) {
        continuity_latch_frames = 8;
        return true;
    }

    if (reading->result_class == METER_RESULT_OVERLOAD ||
        reading->result_class == METER_RESULT_BLANK ||
        reading->result_class == METER_RESULT_NONE) {
        continuity_latch_frames = 0;
        return false;
    }

    /* The live meter sometimes emits one continuity marker followed by a few
     * invalid/ERR frames while settling. Let those coast an already-confirmed
     * short briefly, but never let ERR start or hold the green state forever. */
    if (reading->result_class == METER_RESULT_INVALID &&
        continuity_latch_frames > 0) {
        continuity_latch_frames--;
        return true;
    }

    continuity_latch_frames = 0;
    (void)current_val;
    return false;
}

static void draw_diode_indicator(uint16_t x, uint16_t y, const theme_t *th)
{
    font_draw_string(x, y, "|>|", th->ch1, th->background, &font_medium);
}

static void meter_clear_dynamic_areas(uint8_t layout, uint8_t mode,
                                      uint16_t clear_bg)
{
    /* Normal meter updates used to blank y=18..221 in one large write before
     * repainting the value. On the live ST7789 this visible blanking is the
     * flicker. Keep the static frame retained and only erase regions whose
     * contents change on ordinary sample updates. */
    bool full_voltage = (layout == METER_LAYOUT_FULL) && (mode == 0 || mode == 1);
    if (full_voltage) {
        lcd_fill_rect(0, METER_TOP, LCD_WIDTH, 14, clear_bg);
    } else {
        lcd_fill_rect(0, METER_TOP, LCD_WIDTH, 66, clear_bg);
    }

    switch (layout) {
    case METER_LAYOUT_CHART:
        lcd_fill_rect(CHART_X - 1, CHART_Y - 14,
                      CHART_W + 2, METER_BOTTOM - (CHART_Y - 14),
                      clear_bg);
        break;
    case METER_LAYOUT_STATS:
        lcd_fill_rect(0, METER_TOP + 42,
                      LCD_WIDTH, METER_BOTTOM - (METER_TOP + 42),
                      clear_bg);
        break;
    case METER_LAYOUT_FUSE:
        break;
    default:
        if (mode == 0 || mode == 1) {
            lcd_fill_rect(BAR_X, BAR_Y - 2, BAR_W, BAR_H + 6, clear_bg);
        } else {
            lcd_fill_rect(BAR_X, BAR_Y - 2, BAR_W, BAR_H + 18, clear_bg);
            lcd_fill_rect(0, SECONDARY_Y - 4,
                          LCD_WIDTH, 82, clear_bg);
        }
        break;
    }
}

/* Layout name for info display */
static const char *layout_names[METER_LAYOUT_COUNT] = {
    "Full", "Chart", "Stats", "Fuse"
};

const char *meter_submode_name(uint8_t submode)
{
    if (submode >= METER_SUBMODE_COUNT) return "???";
    return meter_modes[submode].name;
}

void meter_screen_invalidate(void)
{
    meter_screen_retained_valid = false;
    meter_wave_panel_retained = false;
}

bool meter_screen_needs_periodic_redraw(void)
{
    /* main.c turns true into a 1 s repaint. A SWITCHING / AUTO SCAN banner
     * has to be taken down even when the transition ends without a new
     * reading (a timed-out wake, a function whose frames are refused). A
     * flag left over from an earlier visit is harmless: the draw it causes
     * is a full repaint (see screen_untrusted in draw_meter_screen). */
    return meter_debug_overlay || (meter_hold_enabled && !meter_hold_locked) ||
           meter_transient_shown;
}

/* ═══════════════════════════════════════════════════════════════════
 * Layout 0: Full (classic DMM)
 * ═══════════════════════════════════════════════════════════════════ */

/* One statistic as text (meter_stats.h rule 3), or "---". */
static void stats_text(char *buf, size_t n, meter_stat_t which)
{
    (void)meter_stats_text(&meter_stats, which, buf, n);
}

/* Unit every statistic prints in; the live unit before any. */
static const char *stats_unit_name(const char *fallback)
{
    const char *u = meter_stats_unit_name(&meter_stats);
    return u[0] != '\0' ? u : fallback;
}

/* A chart axis value in chart_unit, one decimal, with the unit appended:
 * the chart keeps the first reading's unit, which can differ from the unit
 * the statistics print in. */
static void chart_axis_label(char *buf, size_t n, float v)
{
    fmt_float(buf, (int)n, v, 1);
    if (meter_stats.valid) {
        const char *u = meter_unit_name(chart_unit);
        size_t len = strlen(buf);
        if (u[0] != '\0' && len + 1u + strlen(u) + 1u <= n) {
            buf[len] = ' ';
            strcpy(buf + len + 1u, u);
        }
    }
}

/* A histogram edge (family base unit) in the statistics' unit, one decimal. */
static void hist_axis_label(char *buf, size_t n, float base)
{
    meter_unit_t base_unit = { meter_stats.family, 0 };
    float v = base;
    (void)meter_unit_convert(base, base_unit,
                             meter_stats_display_unit(&meter_stats), &v);
    fmt_float(buf, (int)n, v, 1);
}

/* "N/11" (meter_submode_index_text; it used to print "N/10" and "10/10"). */
static void draw_submode_index(uint16_t x, uint16_t y, uint8_t mode,
                               const theme_t *th)
{
    char b[8];
    meter_submode_index_text(b, sizeof(b), mode, METER_SUBMODE_COUNT);
    font_draw_string(x, y, b, th->text_secondary, th->background, &font_small);
}

static void draw_meter_full(const meter_mode_info_t *m, uint8_t mode,
                            const meter_reading_t *reading,
                            float current_val, const char *value_str,
                            const char *unit_override,
                            float bar_pct, bool continuity_short,
                            bool force_redraw)
{
    const theme_t *th = theme_get();
    const char *live_unit_str = live_unit(m, reading, mode);

    draw_main_reading(m, th, reading, mode, MAIN_READING_Y, false, value_str,
                      unit_override);

    /* Special indicators for continuity and diode modes */
    if (mode == 7) {
        draw_buzzer_indicator(170, SECONDARY_Y + 44, th,
                              meter_continuity_badge(reading, mode,
                                                     continuity_short));
    } else if (mode == 8) {
        draw_diode_indicator(170, SECONDARY_Y + 44, th);
    }

    /* Bar graph */
    draw_bar_graph(BAR_X, BAR_Y, BAR_W, BAR_H, bar_pct, th->success);

    font_draw_string(BAR_X, BAR_Y + BAR_H + 2, "0",
                     th->text_secondary, th->background, &font_small);
    font_draw_string_right(BAR_X + BAR_W, BAR_Y + BAR_H + 2, m->bar_max_label,
                           th->text_secondary, th->background, &font_small);

    if (mode == 0 || mode == 1) {
        /* y 128 (was 118): the panel title sits at y - 13, and at 118 it
         * overlapped the bar graph's "0" scale label (rows 102..114), which
         * showed as "S0I3" in the v0.4.0 screenshot. Height trimmed so the
         * bottom edge stays near where it was. The panel scales from the
         * LIVE reading, never from a REL difference or a held value. */
        draw_voltage_wave_panel(10, 128, 300, 70, mode, current_val,
                                live_unit_str, reading->aux_freq_hz, th,
                                force_redraw);
        font_draw_string(200, SECONDARY_Y, range_text(m),
                         th->ch1, th->background, &font_small);
        return;
    }

    /* Secondary readings: Min / Max / Avg, in the stats unit */
    char val_buf[16];
    const char *su = stats_unit_name(live_unit_str);

    font_draw_string(16, SECONDARY_Y, "MIN",
                     th->text_secondary, th->background, &font_small);
    stats_text(val_buf, sizeof(val_buf), METER_STAT_MIN);
    font_draw_string_right(120, SECONDARY_Y, val_buf,
                           th->text_primary, th->background, &font_medium);
    font_draw_string(122, SECONDARY_Y, su,
                     th->text_secondary, th->background, &font_small);

    font_draw_string(16, SECONDARY_Y + 22, "MAX",
                     th->text_secondary, th->background, &font_small);
    stats_text(val_buf, sizeof(val_buf), METER_STAT_MAX);
    font_draw_string_right(120, SECONDARY_Y + 22, val_buf,
                           th->text_primary, th->background, &font_medium);
    font_draw_string(122, SECONDARY_Y + 22, su,
                     th->text_secondary, th->background, &font_small);

    font_draw_string(16, SECONDARY_Y + 44, "AVG",
                     th->text_secondary, th->background, &font_small);
    stats_text(val_buf, sizeof(val_buf), METER_STAT_AVG);
    font_draw_string_right(120, SECONDARY_Y + 44, val_buf,
                           th->text_primary, th->background, &font_medium);
    font_draw_string(122, SECONDARY_Y + 44, su,
                     th->text_secondary, th->background, &font_small);

    /* Range info: only where the function has a range */
    if (m->range_text != NULL) {
        font_draw_string(200, SECONDARY_Y, "Range:",
                         th->text_secondary, th->background, &font_small);
        font_draw_string(200, SECONDARY_Y + 16, m->range_text,
                         th->ch1, th->background, &font_medium);
        draw_submode_index(200, SECONDARY_Y + 36, mode, th);
    } else {
        draw_submode_index(200, SECONDARY_Y, mode, th);
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Layout 1: Chart (reading + strip chart)
 * ═══════════════════════════════════════════════════════════════════ */

static void draw_meter_chart(const meter_mode_info_t *m, uint8_t mode,
                             const meter_reading_t *reading,
                             const meter_view_t *live, const char *value_str,
                             const char *unit_override)
{
    const theme_t *th = theme_get();
    char val_buf[16];

    /* Compact main reading at top */
    draw_main_reading(m, th, reading, mode, METER_TOP + 2, true, value_str,
                      unit_override);

    /* Range below the reading ("Auto", or nothing) */
    font_draw_string(16, METER_TOP + 40, range_text(m),
                     th->text_secondary, th->background, &font_small);

    /* Min/Max labels on right side of reading area, in the stats unit */
    if (meter_stats.valid) {
        stats_text(val_buf, sizeof(val_buf), METER_STAT_MIN);
        font_draw_string(16, METER_TOP + 54, "Min:",
                         th->text_secondary, th->background, &font_small);
        font_draw_string(44, METER_TOP + 54, val_buf,
                         th->ch2, th->background, &font_small);

        stats_text(val_buf, sizeof(val_buf), METER_STAT_MAX);
        font_draw_string(120, METER_TOP + 54, "Max:",
                         th->text_secondary, th->background, &font_small);
        font_draw_string(152, METER_TOP + 54, val_buf,
                         th->ch1, th->background, &font_small);
        font_draw_string(236, METER_TOP + 54,
                         stats_unit_name(live_unit(m, reading, mode)),
                         th->text_secondary, th->background, &font_small);
    }

    /* Draw chart area border */
    lcd_fill_rect(CHART_X - 1, CHART_Y - 1, CHART_W + 2, 1, th->grid_center);
    lcd_fill_rect(CHART_X - 1, CHART_Y + CHART_H, CHART_W + 2, 1, th->grid_center);
    lcd_fill_rect(CHART_X - 1, CHART_Y, 1, CHART_H, th->grid_center);
    lcd_fill_rect(CHART_X + CHART_W, CHART_Y, 1, CHART_H, th->grid_center);

    /* Clear chart interior */
    lcd_fill_rect(CHART_X, CHART_Y, CHART_W, CHART_H, th->background);

    /* Horizontal grid lines (4 divisions) */
    for (int i = 1; i < 4; i++) {
        uint16_t gy = CHART_Y + (CHART_H * i) / 4;
        for (int x = CHART_X; x < CHART_X + CHART_W; x += 4) {
            lcd_set_pixel(x, gy, th->grid);
        }
    }

    /* Center line (average or midpoint) */
    {
        uint16_t mid_y = CHART_Y + CHART_H / 2;
        for (int x = CHART_X; x < CHART_X + CHART_W; x += 2) {
            lcd_set_pixel(x, mid_y, th->grid_center);
        }
    }

    /* Draw chart trace */
    if (chart_count > 1) {
        float range = chart_max - chart_min;
        if (range < 0.01f) range = 0.01f;

        uint16_t prev_y = 0;
        uint16_t start_idx;

        if (chart_count >= CHART_W) {
            start_idx = chart_head;  /* Oldest sample */
        } else {
            start_idx = 0;
        }

        uint16_t num_draw = (chart_count < CHART_W) ? chart_count : CHART_W;

        for (uint16_t i = 0; i < num_draw; i++) {
            uint16_t buf_idx = (start_idx + i) % CHART_SAMPLES;
            float normalized = (chart_buf[buf_idx] - chart_min) / range;
            if (normalized < 0.0f) normalized = 0.0f;
            if (normalized > 1.0f) normalized = 1.0f;

            uint16_t py = CHART_Y + CHART_H - 1 -
                          (uint16_t)(normalized * (CHART_H - 2));

            uint16_t px = CHART_X + (CHART_W - num_draw) + i;

            lcd_set_pixel(px, py, th->ch1);

            /* Connect to previous point with vertical line */
            if (i > 0 && prev_y != py) {
                uint16_t y0 = prev_y < py ? prev_y : py;
                uint16_t y1 = prev_y < py ? py : prev_y;
                for (uint16_t fy = y0 + 1; fy < y1; fy++) {
                    lcd_set_pixel(px - 1, fy, th->ch1);
                }
            }
            prev_y = py;
        }

        /* Current value line (horizontal dotted), only for a live number,
         * converted into the chart's unit like every stored sample. */
        float current_val = 0.0f;
        if (live->numeric && meter_stats.valid &&
            meter_unit_convert(live->value, live->unit, chart_unit,
                               &current_val)) {
            float cur_norm = (current_val - chart_min) / range;
            if (cur_norm < 0.0f) cur_norm = 0.0f;
            if (cur_norm > 1.0f) cur_norm = 1.0f;
            uint16_t cur_y = CHART_Y + CHART_H - 1 -
                             (uint16_t)(cur_norm * (CHART_H - 2));
            for (int x = CHART_X; x < CHART_X + CHART_W; x += 6) {
                lcd_set_pixel(x, cur_y, th->highlight);
                lcd_set_pixel(x + 1, cur_y, th->highlight);
            }
        }
    }

    /* Y-axis scale labels, in the chart's own unit */
    char axis_buf[20];
    chart_axis_label(axis_buf, sizeof(axis_buf), chart_max);
    font_draw_string_right(CHART_X + CHART_W, CHART_Y - 1, axis_buf,
                           th->text_secondary, th->background, &font_small);
    chart_axis_label(axis_buf, sizeof(axis_buf), chart_min);
    font_draw_string_right(CHART_X + CHART_W, CHART_Y + CHART_H + 2, axis_buf,
                           th->text_secondary, th->background, &font_small);

    /* Sample count */
    {
        char cnt_buf[16];
        fmt_float(cnt_buf, sizeof(cnt_buf), (float)chart_count, 0);
        font_draw_string(CHART_X, CHART_Y + CHART_H + 2, cnt_buf,
                         th->text_secondary, th->background, &font_small);
        font_draw_string(CHART_X + 30, CHART_Y + CHART_H + 2, "samples",
                         th->text_secondary, th->background, &font_small);
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Layout 2: Stats (reading + histogram + detailed stats)
 * ═══════════════════════════════════════════════════════════════════ */

static void draw_meter_stats(const meter_mode_info_t *m, uint8_t mode,
                             const meter_reading_t *reading,
                             const char *value_str,
                             const char *unit_override)
{
    const theme_t *th = theme_get();
    char val_buf[16];

    /* Compact main reading at top */
    draw_main_reading(m, th, reading, mode, METER_TOP + 2, true, value_str,
                      unit_override);

    /* Statistics panel */
    uint16_t sy = METER_TOP + 42;
    uint16_t col1 = 16;
    uint16_t col2 = 170;

    font_draw_string(col1, sy, "MIN",
                     th->text_secondary, th->background, &font_small);
    font_draw_string(col2, sy, "MAX",
                     th->text_secondary, th->background, &font_small);
    sy += 14;

    if (meter_stats.valid) {
        stats_text(val_buf, sizeof(val_buf), METER_STAT_MIN);
        font_draw_string(col1, sy, val_buf,
                         th->ch2, th->background, &font_medium);
        stats_text(val_buf, sizeof(val_buf), METER_STAT_MAX);
        font_draw_string(col2, sy, val_buf,
                         th->ch1, th->background, &font_medium);
    } else {
        font_draw_string(col1, sy, "---", th->text_secondary,
                         th->background, &font_medium);
        font_draw_string(col2, sy, "---", th->text_secondary,
                         th->background, &font_medium);
    }
    sy += 22;

    font_draw_string(col1, sy, "AVG",
                     th->text_secondary, th->background, &font_small);
    font_draw_string(col2, sy, "P-P",
                     th->text_secondary, th->background, &font_small);
    sy += 14;

    if (meter_stats.valid) {
        stats_text(val_buf, sizeof(val_buf), METER_STAT_AVG);
        font_draw_string(col1, sy, val_buf,
                         th->highlight, th->background, &font_medium);
        stats_text(val_buf, sizeof(val_buf), METER_STAT_PP);
        font_draw_string(col2, sy, val_buf,
                         th->text_primary, th->background, &font_medium);
    } else {
        font_draw_string(col1, sy, "---", th->text_secondary,
                         th->background, &font_medium);
        font_draw_string(col2, sy, "---", th->text_secondary,
                         th->background, &font_medium);
    }
    sy += 22;

    /* Sample count */
    font_draw_string(col1, sy, "Samples:",
                     th->text_secondary, th->background, &font_small);
    fmt_float(val_buf, sizeof(val_buf), (float)meter_stats.count, 0);
    font_draw_string(col1 + 60, sy, val_buf,
                     th->text_primary, th->background, &font_small);

    /* Unit reminder: the unit the statistics are kept in */
    font_draw_string(col2, sy, stats_unit_name(live_unit(m, reading, mode)),
                     th->text_secondary, th->background, &font_small);
    sy += 18;

    /* Histogram */
    if (hist_total > 5) {
        uint16_t hist_x = 16;
        uint16_t hist_y = sy;
        uint16_t hist_w = 288;
        uint16_t hist_h = METER_BOTTOM - sy - 22;
        uint16_t bin_w = hist_w / HIST_BINS;

        /* Find max bin for scaling */
        uint32_t max_bin = 1;
        for (int i = 0; i < HIST_BINS; i++) {
            if (hist_bins[i] > max_bin) max_bin = hist_bins[i];
        }

        /* Draw bins */
        for (int i = 0; i < HIST_BINS; i++) {
            uint16_t bx = hist_x + i * bin_w;
            if (hist_bins[i] > 0) {
                uint16_t bh = (uint16_t)((uint32_t)hist_bins[i] * hist_h / max_bin);
                if (bh < 1) bh = 1;
                uint16_t by = hist_y + hist_h - bh;
                lcd_fill_rect(bx, by, bin_w - 1, bh, th->ch1);
            }
        }

        /* Baseline */
        lcd_fill_rect(hist_x, hist_y + hist_h, hist_w, 1, th->grid_center);

        /* Scale labels, in the statistics' unit (the reminder above) */
        hist_axis_label(val_buf, sizeof(val_buf), hist_min_val);
        font_draw_string(hist_x, hist_y + hist_h + 2, val_buf,
                         th->text_secondary, th->background, &font_small);
        hist_axis_label(val_buf, sizeof(val_buf), hist_max_val);
        font_draw_string_right(hist_x + hist_w, hist_y + hist_h + 2, val_buf,
                               th->text_secondary, th->background, &font_small);
    } else {
        font_draw_string(16, sy + 10, "Collecting data...",
                         th->text_secondary, th->background, &font_small);
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Main meter screen draw — dispatches by layout
 * ═══════════════════════════════════════════════════════════════════ */

/* ═══════════════════════════════════════════════════════════════════
 * REL and the per-function API for the key/menu binding (meter_ui.h)
 * ═══════════════════════════════════════════════════════════════════ */

static uint8_t meter_ui_current_submode(void)
{
    uint8_t mode = meter_submode;
    return mode < METER_SUBMODE_COUNT ? mode : 0;
}

/* Caller holds the critical section. */
static void meter_rel_mirror_globals(void)
{
    meter_rel_enabled = meter_rel_state.active;
    meter_rel_reference = meter_rel_state.active ? meter_rel_state.ref_value
                                                 : 0.0f;
}

static void meter_ui_live_view(uint8_t mode, meter_view_t *out)
{
    meter_reading_t r;
    if (!meter_data_snapshot(&r)) {
        memset(&r, 0, sizeof(r));
    }
    meter_view_from_reading(&r, mode, out);
}

meter_rel_result_t meter_ui_rel_toggle(void)
{
    uint8_t mode = meter_ui_current_submode();
    meter_view_t now;
    meter_rel_result_t res;

    meter_ui_live_view(mode, &now);
    taskENTER_CRITICAL();
    res = meter_rel_toggle(&meter_rel_state, &now, mode);
    meter_rel_mirror_globals();
    taskEXIT_CRITICAL();
    return res;
}

meter_rel_result_t meter_ui_rel_rezero(void)
{
    uint8_t mode = meter_ui_current_submode();
    meter_view_t now;
    meter_rel_result_t res;

    meter_ui_live_view(mode, &now);
    taskENTER_CRITICAL();
    res = meter_rel_capture(&meter_rel_state, &now, mode);
    meter_rel_mirror_globals();
    taskEXIT_CRITICAL();
    return res;
}

void meter_ui_rel_clear(void)
{
    taskENTER_CRITICAL();
    meter_rel_clear(&meter_rel_state);
    meter_rel_mirror_globals();
    taskEXIT_CRITICAL();
}

bool meter_ui_rel_active(void)
{
    bool active;
    taskENTER_CRITICAL();
    active = meter_rel_state.active;
    taskEXIT_CRITICAL();
    return active;
}

/* Kept for ui.h's existing declaration; it has no caller in the tree. */
void meter_toggle_relative(void)
{
    (void)meter_ui_rel_toggle();
}

meter_tier_t meter_ui_submode_tier(uint8_t submode)
{
    return meter_submode_tier(submode, fpga_meter_submodes_selectable());
}

bool meter_ui_submode_available(uint8_t submode)
{
    return meter_submode_available(submode, fpga_meter_submodes_selectable());
}

const char *meter_ui_submode_tag(uint8_t submode)
{
    return meter_tier_tag(meter_ui_submode_tier(submode));
}

const char *meter_ui_submode_why(uint8_t submode)
{
    return meter_submode_why(submode, fpga_meter_submodes_selectable());
}

const char *meter_ui_range_text(uint8_t submode)
{
    if (submode >= METER_SUBMODE_COUNT) return "";
    return range_text(&meter_modes[submode]);
}

uint8_t meter_ui_step_submode(uint8_t from, int8_t dir)
{
    return meter_submode_step(from, dir, fpga_meter_submodes_selectable());
}

void meter_ui_transition_done(void)
{
    taskENTER_CRITICAL();
    meter_fn_change_done_tick = xTaskGetTickCount();
    meter_fn_change_done_valid = true;
    taskEXIT_CRITICAL();
}

meter_fn_key_t meter_ui_change_function(int8_t dir)
{
    TickType_t now = xTaskGetTickCount();
    TickType_t done;
    bool have_done;

    taskENTER_CRITICAL();
    done = meter_fn_change_done_tick;
    have_done = meter_fn_change_done_valid;
    taskEXIT_CRITICAL();

    meter_fn_key_t gate = meter_fn_key_gate(
        fpga_meter_transition_busy(), meter_autoselect_is_running(), have_done,
        (uint32_t)now * (uint32_t)portTICK_PERIOD_MS,
        (uint32_t)done * (uint32_t)portTICK_PERIOD_MS);
    if (gate != METER_FN_KEY_ACCEPT) return gate;

    uint8_t from = meter_ui_current_submode();
    uint8_t next = meter_ui_step_submode(from, dir);
    if (next == from) return METER_FN_KEY_NO_OTHER;

    /* What LEFT/RIGHT did before (input_handler.c), on an available function:
     * REL follows on the next draw (meter_rel_follow_submode). */
    meter_submode = next;
    meter_reset_minmaxavg();
    fpga_set_meter_mode(next);          /* blocks for the transition */
    meter_ui_transition_done();
    return METER_FN_KEY_ACCEPT;
}

bool meter_ui_enter_function(void)
{
    uint32_t waited = 0;
    meter_entry_step_t st;

    for (;;) {
        st = meter_entry_step(meter_autoselect_is_running(),
                              fpga_meter_transition_busy(), waited);
        if (st != METER_ENTRY_WAIT) break;
        health_checkin_current();
        vTaskDelay(pdMS_TO_TICKS(METER_ENTRY_POLL_MS));
        waited += METER_ENTRY_POLL_MS;
    }
    health_checkin_current();

    bool ran = false;
    if (st == METER_ENTRY_GO && current_mode == MODE_MULTIMETER) {
        fpga_set_meter_mode(meter_submode);   /* blocks for the transition */
        ran = true;
    } else if (st == METER_ENTRY_TIMEOUT) {
        meter_autoselect_cancel();
    }
    meter_ui_transition_done();
    return ran;
}

/* Toggle auto-hold mode */
void meter_toggle_hold(void)
{
    meter_hold_enabled = !meter_hold_enabled;
    if (!meter_hold_enabled) {
        meter_hold_locked = false;
        hold_stable_count = 0;
    } else {
        meter_hold_locked = false;
        hold_stable_count = 0;
        hold_prev_value = 0.0f;
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Main meter screen draw — dispatches by layout
 * ═══════════════════════════════════════════════════════════════════ */

/* One indicator box in the small font; returns the next free x. */
static uint16_t draw_tag_icon(uint16_t x, uint16_t y, const char *text,
                              uint16_t fg, uint16_t bg, icon_id_t icon);

static uint16_t draw_tag(uint16_t x, uint16_t y, const char *text,
                         uint16_t fg, uint16_t bg)
{
    return draw_tag_icon(x, y, text, fg, bg, ICON_COUNT);
}

/* draw_tag() with an icon before the text when Menu > Display > Icons is On
 * (ICON_COUNT = none). The word stays: a padlock alone could be read as a
 * locked range, a warning sign alone says nothing about what is wrong. */
static uint16_t draw_tag_icon(uint16_t x, uint16_t y, const char *text,
                              uint16_t fg, uint16_t bg, icon_id_t icon)
{
    const bool ic = (icon < ICON_COUNT) && icons_enabled();
    const uint16_t iw = ic ? (uint16_t)(icon_width(icon) + 2U) : 0U;
    uint16_t w = (uint16_t)(font_string_width(text, &font_small) + 4U + iw);
    lcd_fill_rect(x, y, w, 13, bg);
    if (ic)
        (void)icon_draw((uint16_t)(x + 2), (uint16_t)(y + 1), (uint8_t)font_small.height,
                        icon, fg, fg);
    font_draw_string((uint16_t)(x + 2 + iw), y + 1, text, fg, bg, &font_small);
    return (uint16_t)(x + w + 4U);
}

/*
 * Indicator row: layout name, REL, HOLD, the function's evidence tag
 * (meter_tier.c) and a transient banner.
 *
 *   SWITCHING  fpga_meter_transition_busy(): the transition restarts the
 *              SoC and waits for it, 1380 ms on unit #2 (EXP-205 5a), during
 *              which the reading is "---".
 *   AUTO SCAN  meter_autoselect_is_running(): main.c suspends meter redraws
 *              for the whole scan, so this is painted once by the
 *              DCMD_DRAW_METER the AUTO key sends and stays up until the scan
 *              ends. The "AUTO DMM" popup it replaces was never visible
 *              outside the scope screen.
 *
 * Drawn after the layout so the layout's own fills cannot clip it. In the
 * compact layouts (Chart, Stats) the big reading occupies the top row right
 * of x ~150, so the tag and banner go on rows 45..57, the free band between
 * the compact reading (rows 20..44) and the first content row (Chart's range
 * text at 58, Stats' MIN/MAX labels at 60).
 */
static void draw_meter_indicators(const theme_t *th, uint8_t mode,
                                  bool rel_active)
{
    bool compact = (meter_layout == METER_LAYOUT_CHART ||
                    meter_layout == METER_LAYOUT_STATS);
    uint16_t x = 4;
    uint16_t y = METER_TOP + 1;

    font_draw_string_right(LCD_WIDTH - 4, METER_TOP + 2,
                           layout_names[meter_layout],
                           th->text_secondary, th->background, &font_small);

    if (rel_active) {
        x = draw_tag(x, y, "REL", th->background, th->highlight);
    }
    if (meter_hold_enabled) {
        /* Locked: a filled warning tag (text on a semantic fill is
         * `background`, theme.h). Waiting: a quiet panel tag. It used to be
         * `background` on grid_center, unreadable in the red theme. */
        if (meter_hold_locked)
            x = draw_tag_icon(x, y, "HOLD", th->background, th->warning, ICON_LOCK);
        else
            x = draw_tag(x, y, "hold", th->text_secondary, th->panel_bg);
    }

    if (compact) {
        x = 4;
        y = METER_TOP + 27;
    }

    const char *tag = meter_ui_submode_tag(mode);
    if (tag[0] != '\0') {
        x = draw_tag_icon(x, y, tag, th->background, th->warning, ICON_WARNING);
    }

    const char *banner = meter_autoselect_is_running() ? "AUTO SCAN" :
                         fpga_meter_transition_busy()   ? "SWITCHING" :
                                                          NULL;
    meter_transient_shown = (banner != NULL);
    if (banner != NULL) {
        (void)draw_tag(x, y, banner, th->text_primary, th->panel_bg);
    }
}

/*
 * "Why?" for a tagged function (design doc principle 4: a value the screen
 * does not vouch for says what is missing). The tag (UNVERIFIED / NOT
 * DECODED) sits in the indicator row; its reason, meter_tier.c's one line,
 * goes on the Full view's free bottom row, 209..220 (the voltage wave panel
 * ends at 198, MIN/MAX/AVG at ~177). It is static per function, so it is
 * drawn on a full clear only, and every function change is one (the mode
 * term of full_clear). Chart and Stats use that row for their axis labels,
 * so there it is the tag alone. The widest line is 276 px in font_small
 * ("NOT IN BUILD: ...", which no key can reach; the reachable widest is
 * "NOT DECODED: ...", 270 px), tests/test_meter_keys.c.
 */
static void draw_meter_why(const theme_t *th, uint8_t mode)
{
    char line[METER_WHY_LINE_MAX];
    if (meter_why_line(line, sizeof line, meter_ui_submode_tag(mode),
                       meter_ui_submode_why(mode)) > 0) {
        font_draw_string(4, METER_BOTTOM - 13, line, th->text_secondary,
                         th->background, &font_small);
    }
}

/*
 * Fuse layout. fuse_ui.c takes millivolts: meter_fuse_input_mv() (meter_rel.c,
 * host-tested) hands it the live DC volts reading in mV, and nothing else.
 * Otherwise the screen says what it needs instead of computing a current
 * from nothing.
 */
static void draw_meter_fuse(uint8_t mode, const meter_view_t *live,
                            const theme_t *th)
{
    float mv;

    if (meter_fuse_input_mv(mode, live, &mv)) {
        draw_fuse_screen(mv);
        return;
    }

    lcd_fill_rect(0, METER_TOP, LCD_WIDTH, METER_BOTTOM - METER_TOP,
                  th->background);
    font_draw_string_center(LCD_WIDTH / 2, 84, "FUSE TEST",
                            th->text_primary, th->background, &font_medium);
    font_draw_string_center(LCD_WIDTH / 2, 110,
                            "Needs a live DC Voltage reading",
                            th->text_secondary, th->background, &font_small);
    font_draw_string_center(LCD_WIDTH / 2, 128,
                            mode == 0 ? "No DC Voltage reading yet"
                                      : meter_submode_name(mode),
                            th->warning, th->background, &font_small);
}

void draw_meter_screen(void)
{
    uint32_t draw_start_cycles = meter_draw_cycles_now();
    const theme_t *th = theme_get();
    uint8_t mode = meter_ui_current_submode();

    const meter_mode_info_t *m = &meter_modes[mode];
    meter_reading_t reading;

    /* Meter IC polling is now handled by fpga_meter_poll_task at ~4 Hz.
     * Previously, this function called fpga_send_cmd(0x00, 0x09) on every
     * redraw to keep FPGA data frames flowing, which coupled the data
     * acquisition cadence to the UI refresh loop — stop redrawing and the
     * FPGA went silent within ~5 frames. The dedicated poll task decouples
     * the two. See fpga.c:fpga_meter_poll_task and
     * analysis_v120/usart2_isr_state_machine.md. */

    /* Use real FPGA meter data only when it belongs to the currently
     * displayed submode. Never relabel stale voltage data as current,
     * resistance, capacitance, etc. */
    float current_val;
    const char *value_str;
    char shown_str[16];

    meter_screen_draw_count++;

    if (!meter_data_snapshot(&reading)) {
        memset(&reading, 0, sizeof(reading));
        reading.display_str[0] = '-';
        reading.display_str[1] = '-';
        reading.display_str[2] = '-';
        reading.display_str[3] = '\0';
        reading.unit_suffix = "";
    }
    meter_screen_last_reading_display_update = reading.display_update_count;

    bool has_live_reading = live_reading_for_mode(&reading, mode);
    meter_screen_last_live = has_live_reading ? 1U : 0U;
    if (has_live_reading) {
        current_val = reading.value;
        value_str = reading.display_str;
    } else {
        current_val = 0.0f;
        value_str = "---";
    }

    /* The live NUMBER (not OL / --- / ERR) feeds statistics, HOLD and REL. */
    meter_view_t live;
    meter_view_from_reading(&reading, mode, &live);
    if (live.numeric) {
        meter_update_stats(&live);
    }

    /* REL: drop a reference that belongs to another function, then work on
     * a coherent copy (the input task may toggle it at any time). */
    meter_rel_t rel;
    taskENTER_CRITICAL();
    if (meter_rel_follow_submode(&meter_rel_state, mode)) {
        meter_rel_mirror_globals();
    }
    rel = meter_rel_state;
    taskEXIT_CRITICAL();

    /* What the big digits show: the held reading while HOLD is locked, else
     * the live one; with REL on, its difference from the reference, at its
     * own resolution and in its own unit (meter_rel.h). */
    meter_view_t shown = live;
    const char *unit_override = NULL;
    bool held = meter_hold_enabled && meter_hold_locked;
    if (held) {
        shown.value = meter_hold_value;
        shown.unit = meter_hold_unit;
        shown.decimals = meter_hold_decimals;
        shown.numeric = true;
        unit_override = meter_unit_name(meter_hold_unit);
        if (unit_override[0] == '\0') unit_override = NULL;
    }
    meter_view_t delta;
    if (meter_rel_delta(&rel, &shown, mode, &delta)) {
        shown = delta;
        if (!meter_format_fixed(shown_str, sizeof(shown_str),
                                shown.value, shown.decimals)) {
            strcpy(shown_str, "OVER");
        }
        value_str = shown_str;
    } else if (held) {
        if (!meter_format_fixed(shown_str, sizeof(shown_str),
                                shown.value, shown.decimals)) {
            strcpy(shown_str, "OVER");
        }
        value_str = shown_str;
    }

    float bar_pct = meter_bar_fraction(
        &shown,
        has_live_reading && reading.result_class == METER_RESULT_OVERLOAD,
        m->bar_fs, m->bar_unit);

    /* Continuity visual indicator: flash the entire background green on a
     * parser-confirmed continuity frame (see draw_buzzer_indicator for what
     * does and does not count). Evaluated once per draw: the latch inside
     * counts frames. */
    bool continuity_short = false;
    if (mode == 7) {
        continuity_short = meter_continuity_short_active(&reading,
                                                         has_live_reading,
                                                         current_val);
    }
    bool continuity_flash = continuity_short;
    uint8_t continuity_flash_u = continuity_flash ? 1U : 0U;

    /*
     * Repaint the whole content area, not just the dynamic parts, whenever
     * the LCD may not be showing this screen:
     *
     *  - during a transition. With FPGA_METER_SUBMODES, MENU into the meter
     *    runs the transition (about 1.4 s, input task blocked) BEFORE it
     *    sends DCMD_REDRAW_ALL, and the transition's meter_data_invalidate()
     *    bumps display_update_count (meter_data.c), so main.c draws the
     *    meter while the LCD still shows the mode we came from. Nothing tells
     *    this file that the user left the meter; until 2026-10-02 "painted in
     *    the last 1.5 s" stood in for "still on screen", and leaving and
     *    cycling MENU back within 1.5 s defeated it (review finding). Cost:
     *    a function change inside the meter, which already cleared fully
     *    once (mode changed), now also clears fully on the 1 s heartbeat
     *    during the transition and on the first draw after the banner: two
     *    more blanks per ~1.4 s change, about one per second on a 5 s wake
     *    timeout, of a screen that shows "---" and SWITCHING anyway.
     *  - right after a SWITCHING / AUTO SCAN banner. The banner has to go
     *    anyway, and a flag left from an earlier visit then makes the first
     *    draw of the next visit full, wherever main.c's heartbeat lands it.
     */
    bool screen_untrusted = fpga_meter_transition_busy() || meter_transient_shown;

    bool full_clear =
        screen_untrusted ||
        !meter_screen_retained_valid ||
        meter_screen_last_mode != mode ||
        meter_screen_last_layout != meter_layout ||
        meter_screen_last_theme != theme_get_id() ||
        meter_screen_last_rel_enabled != rel.active ||
        meter_screen_last_hold_enabled != meter_hold_enabled ||
        meter_screen_last_hold_locked != meter_hold_locked ||
        meter_screen_last_continuity_flash != continuity_flash_u ||
        meter_screen_last_debug_overlay != meter_debug_overlay;

    /* Clear content area (green flash for continuity, normal otherwise). Keep
     * the big visible blank only for structural changes; ordinary reading
     * updates retain the frame and erase just the dynamic regions. */
    uint16_t clear_bg = continuity_flash ? th->success : th->background;
    if (full_clear) {
        lcd_fill_rect(0, METER_TOP, LCD_WIDTH, METER_BOTTOM - METER_TOP, clear_bg);
        meter_screen_full_clear_count++;
    } else {
        meter_clear_dynamic_areas(meter_layout, mode, clear_bg);
        meter_screen_partial_clear_count++;
    }

    meter_screen_retained_valid = true;
    meter_screen_last_mode = mode;
    meter_screen_last_layout = meter_layout;
    meter_screen_last_theme = theme_get_id();
    meter_screen_last_rel_enabled = rel.active;
    meter_screen_last_hold_enabled = meter_hold_enabled;
    meter_screen_last_hold_locked = meter_hold_locked;
    meter_screen_last_continuity_flash = continuity_flash_u;
    meter_screen_last_debug_overlay = meter_debug_overlay;

    switch (meter_layout) {
    case METER_LAYOUT_CHART:
        draw_meter_chart(m, mode, &reading, &live, value_str, unit_override);
        break;
    case METER_LAYOUT_STATS:
        draw_meter_stats(m, mode, &reading, value_str, unit_override);
        break;
    case METER_LAYOUT_FUSE:
        draw_meter_fuse(mode, &live, th);
        break;
    default:
        draw_meter_full(m, mode, &reading, current_val, value_str,
                        unit_override, bar_pct, continuity_short,
                        full_clear);
        if (full_clear && !continuity_flash) draw_meter_why(th, mode);
        break;
    }

    if (meter_layout != METER_LAYOUT_FUSE) {
        draw_meter_indicators(th, mode, rel.active);
    } else {
        meter_transient_shown = false;
    }

    /* ── DEBUG OVERLAY — FPGA meter frame capture ──
     *
     * Used during reverse engineering to correlate the 12-byte RX
     * frame + parsed BCD + f6 history with known-input readings.
     * This is how we found the upper-nibble band-interpretation bug
     * (frame[6] = 0x0A/0x0B/0x0D/... all meant low-Ω).
     *
     * Disabled by default in release builds — the block is still
     * compiled in so it can be re-enabled from the debugger or a
     * future settings toggle without a rebuild. To enable, set
     * meter_debug_overlay = true via a breakpoint, a settings entry,
     * or a button handler.
     */
    if (meter_debug_overlay) {
        char dbg[64];
        const char *hex = "0123456789ABCDEF";
        uint16_t dy = LCD_HEIGHT - 48;
        uint16_t dbg_bg = th->panel_bg;
        lcd_fill_rect(0, dy, LCD_WIDTH, 30, dbg_bg);

        int i = 0;

        /* Short frame counter prefix so we can see updates */
        dbg[i++] = 'F';
        { uint16_t fc = fpga.frame_count; char tmp[6]; int t = 0;
          if (fc == 0) tmp[t++] = '0';
          else while (fc > 0 && t < 5) { tmp[t++] = '0' + (fc % 10); fc /= 10; }
          for (int j = t - 1; j >= 0; j--) dbg[i++] = tmp[j]; }
        dbg[i++] = ' ';

        /* All 12 frame bytes — fits in 64-char buffer with room to spare.
         * 12 bytes × 3 chars ("HH ") = 36 chars, plus ~8 prefix = ~44 total. */
        for (int b = 0; b < 12; b++) {
            uint8_t v = fpga.rx_frame[b];
            dbg[i++] = hex[(v >> 4) & 0xF];
            dbg[i++] = hex[v & 0xF];
            if (b < 11) dbg[i++] = ' ';
        }
        dbg[i] = '\0';

        font_draw_string(4, dy + 2, dbg, th->success, dbg_bg, &font_small);

        /* Second debug line: nibble pairs → digits, probe_type, bcd_value */
        {
            const char *hex = "0123456789ABCDEF";
            int j = 0;
            char db2[48];

            /* Nibble pairs (pre-lookup) */
            db2[j++] = 'N';
            for (int k = 0; k < 4; k++) {
                uint8_t n = reading.dbg_nibbles[k];
                db2[j++] = hex[(n >> 4) & 0xF];
                db2[j++] = hex[n & 0xF];
                db2[j++] = ' ';
            }

            /* Decoded digits (post-lookup) */
            db2[j++] = 'D';
            for (int k = 0; k < 4; k++) {
                uint8_t d = reading.dbg_raw_digits[k];
                db2[j++] = hex[(d >> 4) & 0xF];
                db2[j++] = hex[d & 0xF];
                db2[j++] = ' ';
            }

            /* Probe type and range */
            db2[j++] = 'P';
            db2[j++] = '0' + reading.probe_type;
            db2[j++] = ' ';
            db2[j++] = 'R';
            db2[j++] = '0' + reading.range_indicator;
            db2[j++] = ' ';

            /* Raw BCD */
            db2[j++] = '=';
            { int bcd = reading.bcd_value; char tmp[6]; int t = 0;
              if (bcd == 0) tmp[t++] = '0';
              else { int v = bcd; while (v > 0 && t < 5) { tmp[t++] = '0' + (v % 10); v /= 10; } }
              for (int q = t - 1; q >= 0; q--) db2[j++] = tmp[q]; }

            /* Decoder state — what dp and unit the parser chose for
             * the most recent frame. If this says "dp1 kOhm" but the
             * main reading still shows "32.30", we know the UI path
             * is ignoring it. If this says "dp2 Ohm", the decoder
             * didn't fire at all. */
            db2[j++] = ' ';
            db2[j++] = 'd';
            db2[j++] = 'p';
            db2[j++] = '0' + (reading.decimal_pos & 7);
            db2[j++] = ' ';
            const char *us = reading.unit_suffix;
            if (us != NULL) {
                while (*us && j < (int)sizeof(db2) - 1) db2[j++] = *us++;
            }

            db2[j] = '\0';
            font_draw_string(4, dy + 16, db2, th->ch1, dbg_bg, &font_small);
        }

        /* Third line: distinct frame[6] values seen since boot.
         * Reveals how many different frame types the FPGA is sending
         * per measurement — without this we can't distinguish real
         * range frames from coincidentally-matching spurious frames. */
        {
            const char *hex2 = "0123456789ABCDEF";
            char db3[64];
            int k = 0;
            db3[k++] = 'f';
            db3[k++] = '6';
            db3[k++] = ':';
            db3[k++] = ' ';
            for (int idx = 0; idx < meter_f6_history_count &&
                              k < (int)sizeof(db3) - 4; idx++) {
                uint8_t v = meter_f6_history[idx];
                db3[k++] = hex2[(v >> 4) & 0xF];
                db3[k++] = hex2[v & 0xF];
                db3[k++] = ' ';
            }
            db3[k] = '\0';
            /* Render in cyan, below the yellow line. */
            font_draw_string(4, dy + 30, db3, th->ch2, dbg_bg, &font_small);
        }
    }

    meter_record_draw_time(draw_start_cycles, full_clear);
}
