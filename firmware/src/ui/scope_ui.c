/*
 * OpenScope 2C53T - Oscilloscope UI
 *
 * Waveform display with:
 *   - Trigger level arrow + dotted line
 *   - Ground reference markers (CH1/CH2 zero-volt arrows)
 *   - Trigger status badge (Auto/Trig'd/Ready/Stop)
 *   - Run/Stop indicator
 *   - Auto-measurement badges (Freq, Vpp, Vrms, Duty, Period, Rise)
 *   - Quick-change popup overlay
 */

#include "ui.h"
#include "lcd.h"
#include "font.h"
#include "theme.h"
#include "icons.h"
#include "scope_state.h"
#include "scope_measure.h"
#include "scope_cal.h"
#include "scope_timebase.h"
#include "scope_cursor.h"
#include "scope_freq.h"
#include "scope_record.h"
#include "math_channel.h"
#include "persistence.h"
#include "fpga.h"
#include "FreeRTOS.h"   /* pvPortMalloc — the X-Y snapshot buffers */
#include "scope_trigger.h"
#include "trig_edge.h"
#include "scope_mask.h"
#include "scope_plot.h"
#include "scope_probe.h"
#include "scope_why.h"
#include "scope_readout.h"
#include "scope_stopview.h"
#include "scope_decode.h"
#include "shared_mem.h"
#ifdef FEATURE_FFT
#include "fft_live.h"
#include "fft_test_signals.h"
#endif
#include "at32f403a_407.h"  /* GPIO port reads in the debug overlay */
#include <stdio.h>
#include <math.h>
#include <string.h>

/* ═══════════════════════════════════════════════════════════════════
 * Layout constants: scope_plot.h (SCOPE_TOP/BOT/H/MID_Y, the badge rows,
 * SCOPE_PLOT_BOT = the visible plot bottom, TRIG_MARK_BOT), shared with the
 * host tests.
 * ═══════════════════════════════════════════════════════════════════ */

_Static_assert(BADGE_ROW_Y + BADGE_H <= SCOPE_BAR_TOP,
               "badge row 1 must end above the bottom bar");
_Static_assert(TRIG_MARK_BOT + 2 < SCOPE_PLOT_BOT,
               "the trigger marker's arrow must end inside the visible plot");
#ifndef SCOPE_DEBUG_OVERLAY
_Static_assert(CURSOR_SCOPE_BOT == SCOPE_PLOT_BOT - 1,
               "volts cursors must clamp to the last visible plot row (scope_state.h)");
#endif

/*
 * How many consecutive refusals the Freq badge holds its last reading for.
 * At the measured ~46% refusal rate a hold of 8 frames makes a dropout
 * visible only when the signal genuinely goes away, while still expiring
 * fast enough that a removed probe blanks the badge within a second.
 */
#define FREQ_HOLD_FRAMES  8u

/* Quick-change popup */
#define POPUP_W         200
#define POPUP_H         36
#define POPUP_X         ((LCD_WIDTH - POPUP_W) / 2)
#define POPUP_Y         ((LCD_HEIGHT - POPUP_H) / 2)

/* ═══════════════════════════════════════════════════════════════════
 * Quick-change popup state (shared with main.c via extern)
 * ═══════════════════════════════════════════════════════════════════ */

static char popup_text[32] = "";
static uint8_t popup_frames = 0;  /* Countdown: show for N frames then dismiss */

/* Has the box been painted for THIS popup? The incremental path paints it
 * once and then leaves it alone (see draw_scope_live_frame's hole); the full
 * path repaints it every frame anyway. Without this, every live frame would
 * repaint the box and the text would strobe at the capture rate. */
static bool popup_painted = false;

#define POPUP_DURATION 10  /* ~500ms at 20fps */

void scope_show_popup(const char *text)
{
    int i = 0;
    while (text[i] && i < (int)sizeof(popup_text) - 1) {
        popup_text[i] = text[i];
        i++;
    }
    popup_text[i] = '\0';
    popup_frames = POPUP_DURATION;
    popup_painted = false;
}

bool scope_popup_active(void)
{
    return popup_frames > 0;
}

/* ═══════════════════════════════════════════════════════════════════
 * Grid
 * ═══════════════════════════════════════════════════════════════════ */

void draw_scope_grid(void)
{
    const theme_t *th = theme_get();
    uint16_t x, y;

    /* Vertical grid lines (dotted) */
    for (x = 0; x < LCD_WIDTH; x += 32) {
        for (y = SCOPE_TOP; y < SCOPE_PLOT_BOT; y += 2)
            lcd_set_pixel(x, y, th->grid);
    }
    /* Horizontal grid lines (dotted) */
    for (y = SCOPE_TOP; y < SCOPE_PLOT_BOT; y += 26) {
        for (x = 0; x < LCD_WIDTH; x += 2)
            lcd_set_pixel(x, y, th->grid);
    }

    /* Center crosshair (solid) */
    for (x = 0; x < LCD_WIDTH; x++)
        lcd_set_pixel(x, SCOPE_MID_Y, th->grid_center);
    for (y = SCOPE_TOP; y < SCOPE_PLOT_BOT; y++)
        lcd_set_pixel(LCD_WIDTH / 2, y, th->grid_center);
}

/* ═══════════════════════════════════════════════════════════════════
 * Trigger level indicator
 * ═══════════════════════════════════════════════════════════════════ */

/* trig_y comes from trigger_marker_y_*() below: the row where the HARDWARE
 * fires, not `level` pixels above centre (which is what this drew until
 * 2026-09-22, unrelated to an autofit trace). */
static void draw_trigger_indicator(const scope_state_t *ss, const theme_t *th,
                                   int16_t trig_y)
{
    if (trig_y < SCOPE_TOP + 2) trig_y = SCOPE_TOP + 2;
    if (trig_y > TRIG_MARK_BOT) trig_y = TRIG_MARK_BOT;   /* pinned at the edge */

    /* Right-edge arrow: small triangle pointing left */
    uint16_t ax = LCD_WIDTH - 1;
    lcd_set_pixel(ax,     (uint16_t)trig_y, th->trigger);
    lcd_set_pixel(ax - 1, (uint16_t)trig_y, th->trigger);
    lcd_set_pixel(ax - 2, (uint16_t)trig_y, th->trigger);
    lcd_set_pixel(ax - 3, (uint16_t)trig_y, th->trigger);
    lcd_set_pixel(ax - 4, (uint16_t)trig_y, th->trigger);
    lcd_set_pixel(ax - 1, (uint16_t)(trig_y - 1), th->trigger);
    lcd_set_pixel(ax - 2, (uint16_t)(trig_y - 2), th->trigger);
    lcd_set_pixel(ax - 1, (uint16_t)(trig_y + 1), th->trigger);
    lcd_set_pixel(ax - 2, (uint16_t)(trig_y + 2), th->trigger);

    /* Dotted horizontal line at trigger level; denser while UP/DOWN are
     * adjusting it, so the user can see which control the arrows own. */
    for (uint16_t x = 0; x < LCD_WIDTH - 6;
         x += (ss->focus == SCOPE_FOCUS_TRIGGER ? 2u : 4u))
        lcd_set_pixel(x, (uint16_t)trig_y, th->trigger);

    /* Trigger edge indicator (small arrow next to the trigger arrow) */
    if (ss->trigger.edge == TRIG_RISING) {
        /* Up arrow: rising edge */
        lcd_set_pixel(ax - 6, (uint16_t)(trig_y + 2), th->trigger);
        lcd_set_pixel(ax - 6, (uint16_t)(trig_y + 1), th->trigger);
        lcd_set_pixel(ax - 6, (uint16_t)trig_y,       th->trigger);
        lcd_set_pixel(ax - 6, (uint16_t)(trig_y - 1), th->trigger);
        lcd_set_pixel(ax - 7, (uint16_t)trig_y,       th->trigger);
        lcd_set_pixel(ax - 5, (uint16_t)trig_y,       th->trigger);
    } else {
        /* Down arrow: falling edge */
        lcd_set_pixel(ax - 6, (uint16_t)(trig_y - 2), th->trigger);
        lcd_set_pixel(ax - 6, (uint16_t)(trig_y - 1), th->trigger);
        lcd_set_pixel(ax - 6, (uint16_t)trig_y,       th->trigger);
        lcd_set_pixel(ax - 6, (uint16_t)(trig_y + 1), th->trigger);
        lcd_set_pixel(ax - 7, (uint16_t)trig_y,       th->trigger);
        lcd_set_pixel(ax - 5, (uint16_t)trig_y,       th->trigger);
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Ground reference markers (left edge)
 * ═══════════════════════════════════════════════════════════════════ */

static void draw_ground_markers(const scope_state_t *ss, const theme_t *th)
{
    /* CH1 ground marker — small right-pointing arrow with "1" */
    if (ss->ch1.enabled) {
        int16_t ch1_y = SCOPE_MID_Y - ss->ch1.position;
        if (ch1_y >= SCOPE_TOP + 2 && ch1_y <= SCOPE_PLOT_BOT - 3) {
            lcd_set_pixel(0, (uint16_t)ch1_y, th->ch1);
            lcd_set_pixel(1, (uint16_t)ch1_y, th->ch1);
            lcd_set_pixel(2, (uint16_t)ch1_y, th->ch1);
            lcd_set_pixel(3, (uint16_t)ch1_y, th->ch1);
            lcd_set_pixel(1, (uint16_t)(ch1_y - 1), th->ch1);
            lcd_set_pixel(2, (uint16_t)(ch1_y - 2), th->ch1);
            lcd_set_pixel(1, (uint16_t)(ch1_y + 1), th->ch1);
            lcd_set_pixel(2, (uint16_t)(ch1_y + 2), th->ch1);
            font_draw_string(5, (uint16_t)(ch1_y - 5), "1",
                             th->ch1, th->ch1, &font_small);
        }
    }

    /* CH2 ground marker */
    if (ss->ch2.enabled) {
        int16_t ch2_y = SCOPE_MID_Y - ss->ch2.position;
        if (ch2_y >= SCOPE_TOP + 2 && ch2_y <= SCOPE_PLOT_BOT - 3) {
            lcd_set_pixel(0, (uint16_t)ch2_y, th->ch2);
            lcd_set_pixel(1, (uint16_t)ch2_y, th->ch2);
            lcd_set_pixel(2, (uint16_t)ch2_y, th->ch2);
            lcd_set_pixel(3, (uint16_t)ch2_y, th->ch2);
            lcd_set_pixel(1, (uint16_t)(ch2_y - 1), th->ch2);
            lcd_set_pixel(2, (uint16_t)(ch2_y - 2), th->ch2);
            lcd_set_pixel(1, (uint16_t)(ch2_y + 1), th->ch2);
            lcd_set_pixel(2, (uint16_t)(ch2_y + 2), th->ch2);
            font_draw_string(5, (uint16_t)(ch2_y - 5), "2",
                             th->ch2, th->ch2, &font_small);
        }
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Trigger status badge
 * ═══════════════════════════════════════════════════════════════════ */

static void draw_trigger_status(const scope_state_t *ss, const theme_t *th)
{
    const char *label;
    uint16_t color;

    if (!ss->running) {
        label = "STOP";
        color = th->warning;
    } else if (ss->trigger.mode == TRIG_AUTO) {
        label = "Auto";
        color = th->success;
    } else if (ss->trigger.mode == TRIG_SINGLE) {
        label = "Ready";
        color = th->highlight;
    } else {
        label = "Trig'd";
        color = th->success;
    }

    /* Draw badge at top-right of waveform area. With icons (Menu > Display
     * > Icons) a play triangle or a stop square precedes the word, which
     * stays: "Auto" / "Trig'd" / "Ready" are not icons. Fits the 44-px box
     * in both font families (tests/test_icons.c, SCOPE_TRIG_BADGE_W). */
    uint16_t bw = SCOPE_TRIG_BADGE_W;
    uint16_t bx = LCD_WIDTH - bw - 2;
    uint16_t by = SCOPE_TOP + 2;
    lcd_fill_rect(bx, by, bw, 14, th->background);
    const uint16_t tw = font_draw_string_right(LCD_WIDTH - 4, by + 1, label,
                                               color, th->background, &font_small);
    if (icons_enabled()) {
        const icon_id_t ic = ss->running ? ICON_RUN : ICON_STOP;
        (void)icon_draw((uint16_t)(LCD_WIDTH - 4 - tw - SB_ICON_GAP - icon_width(ic)),
                        (uint16_t)(by + 1), (uint8_t)font_small.height, ic, color, color);
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Run/Stop indicator
 * ═══════════════════════════════════════════════════════════════════ */

static void draw_run_stop(const scope_state_t *ss, const theme_t *th)
{
    if (!ss->running) {
        /* Prominent STOP badge top-center */
        uint16_t bw = icons_enabled() ? SCOPE_STOP_BADGE_W_ICONS : SCOPE_STOP_BADGE_W;
        uint16_t bx = (LCD_WIDTH - bw) / 2;
        lcd_fill_rect(bx, SCOPE_TOP + 2, bw, 16, th->warning);
        if (icons_enabled()) {
            /* [square][gap]STOP, centred as one (tests/test_icons.c). */
            const uint16_t w = (uint16_t)(icon_width(ICON_STOP) + SB_ICON_GAP +
                                          font_string_width("STOP", &font_small));
            const uint16_t x0 = (uint16_t)(LCD_WIDTH / 2 - w / 2);
            (void)icon_draw(x0, SCOPE_TOP + 4, (uint8_t)font_small.height, ICON_STOP,
                            th->background, th->background);
            font_draw_string((uint16_t)(x0 + icon_width(ICON_STOP) + SB_ICON_GAP), SCOPE_TOP + 4,
                             "STOP", th->background, th->warning, &font_small);
        } else {
            font_draw_string_center(LCD_WIDTH / 2, SCOPE_TOP + 4, "STOP",
                                    th->background, th->warning, &font_small);
        }
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Measurement badges
 * ═══════════════════════════════════════════════════════════════════ */

/*
 * Measure one channel's live capture record.
 *
 * Returns false — and leaves *m zeroed — unless the FPGA has actually
 * delivered samples. fpga_data_ready() is the same gate the waveform plot
 * uses (see draw_demo_waveform), so the badges and the trace can never
 * disagree about whether what is on screen is real.
 */
static bool measure_live_channel(const volatile uint8_t *buf,
                                 scope_measure_t *m, bool *clipped)
{
    memset(m, 0, sizeof(*m));
    *clipped = false;
    if (!fpga_data_ready() || buf == NULL)
        return false;

    /* Tear-checked read (audit 2026-08-20, P0.2). fpga.c now stages each
     * capture and commits it in a ~10 µs window bracketed by the frame
     * generation counter (odd = commit in progress); a commit landing inside
     * our analysis pass would splice two frames through every statistic, so
     * re-run the pass when the generation moved. Commits arrive at ≤ ~34 Hz,
     * so the second attempt virtually always stands; after three, accept the
     * torn result (pre-fix behavior) rather than spin. The volatile cast is
     * safe because the generation check is what detects concurrent writes. */
    for (int attempt = 0; attempt < 3; attempt++) {
        uint32_t g0 = fpga_acq_frame_generation();
        scope_measure_record((const uint8_t *)buf, FPGA_ADC_BUF_SIZE, m);
        /* Inside the same window, so it describes the record the numbers
         * came from: a railed record's swing is a lower bound. */
        *clipped = scope_why_record_clipped((const uint8_t *)buf, FPGA_ADC_BUF_SIZE);
        if ((g0 & 1u) == 0u && fpga_acq_frame_generation() == g0)
            break;
    }
    return m->valid;
}

/* No float formatting: the firmware links newlib-nano without
 * -u _printf_float, so "%f" prints nothing. Tenths are assembled by hand
 * here; Hz and seconds in scope_readout.c, volts in scope_probe.c, the cursor
 * readout in scope_cursor.c. */
static void fmt_tenths(char *b, size_t n, float v, const char *unit)
{
    if (v < 0.0f) v = 0.0f;
    unsigned t = (unsigned)(v * 10.0f + 0.5f);
    snprintf(b, n, "%u.%u%s", t / 10u, t % 10u, unit);
}

/*
 * Opaque text that can be repainted IN PLACE without a flash.
 *
 * font_draw_char() writes a glyph's cell but not the gap to the next glyph
 * (advance - width), so redrawing a changed value used to need a fill of the
 * whole box first: a blank frame the panel can catch. This writes every
 * column of [x, x_end) exactly once with its final colour — glyph cells by
 * font_draw_char(), the gaps and the tail by fills — over rows
 * [y, y + f->height). The live path repaints the badge rows and the cursor
 * readouts this way. Returns the x after the text.
 */
static uint16_t text_inplace(uint16_t x, uint16_t y, const char *s, uint16_t fg,
                             uint16_t bg, const font_t *f, uint16_t x_end)
{
    if (x_end > LCD_WIDTH) x_end = LCD_WIDTH;
    for (; *s != '\0' && x < x_end; s++) {
        const uint8_t code = (uint8_t)*s;
        const uint8_t idx = (code < f->first_char || code > f->last_char)
                            ? 0xFFu : f->charmap[code - f->first_char];
        uint16_t adv = (uint16_t)(f->height / 3u), gw = 0u;
        if (idx != 0xFFu && idx < f->num_glyphs) {
            adv = f->advances[idx];
            gw  = f->widths[idx];
            if (x + gw > x_end) gw = 0u;              /* never past the slot */
            else (void)font_draw_char(x, y, (char)code, fg, bg, f);
        }
        if (gw < adv) {
            uint16_t gx = (uint16_t)(x + gw);
            uint16_t gwid = (uint16_t)(adv - gw);
            if (gx < x_end) {
                if (gx + gwid > x_end) gwid = (uint16_t)(x_end - gx);
                lcd_fill_rect(gx, y, gwid, f->height, bg);
            }
        }
        x = (uint16_t)(x + adv);
    }
    if (x < x_end)
        lcd_fill_rect(x, y, (uint16_t)(x_end - x), f->height, bg);
    return x;
}

/*
 * Vertical calibration now lives in scope_cal.c, per CHANNEL as well as per
 * range, because the two channels have different frontends and measure
 * different gains on the same range index.
 *
 * WITHDRAWN 2026-08-18 — what used to be here was a two-case switch:
 *     case 2: 1.0f/347.0f   ("20mV/div")
 *     case 8: 1.0f/154.0f   ("2V/div")
 * The five-amplitude sweep of 2026-08-17 contradicts both. Range 2 rails on
 * both channels and yields no span at all; range 8 measures 279 mV/count, not
 * 6.49. The full provenance and the reason the replacement is tiered rather
 * than a flat table is in scope_cal.h.
 *
 * The compile-time check below is what keeps the volts/div label honest.
 * SCOPE_CAL_COUNTS_PER_DIV is a claim about THIS renderer's geometry — the
 * 26-pixel grid pitch against a 206-pixel plot showing 256 counts. If either
 * changes, the label silently starts meaning something else, so make that a
 * build failure instead.
 */
_Static_assert((26 * 256 + SCOPE_H / 2) / SCOPE_H == (int)SCOPE_CAL_COUNTS_PER_DIV,
               "grid pitch no longer matches SCOPE_CAL_COUNTS_PER_DIV — "
               "the volts/div labels in the status bar would be wrong");

/* The cal table is indexed by the frontend range index, so its length and
 * the UI's range count are the same quantity counted twice. */
_Static_assert(SCOPE_CAL_RANGE_COUNT == VDIV_COUNT,
               "scope_cal range table length must match VDIV_COUNT");

/* The horizontal counterpart: one sample per screen column, vertical grid
 * every 32 px, so a division is 32 samples. If either changes, the seconds/div
 * label and every frequency silently start meaning something else. */
_Static_assert(SCOPE_TIMEBASE_SAMPLES_PER_DIV == 32.0f,
               "grid pitch no longer matches SCOPE_TIMEBASE_SAMPLES_PER_DIV");
_Static_assert(SCOPE_TIMEBASE_CODE_COUNT == TIMEBASE_COUNT,
               "timebase rate table length must match TIMEBASE_COUNT");

/* The cursor readout converts a pixel delta into a sample delta with this,
 * and it is true only because draw_channel_autofit()/draw_channel_fixed()
 * plot buf[x] at column x. Decimating or interpolating the plot without
 * changing this would silently rescale every cursor dt. */
_Static_assert(SCOPE_CURSOR_SAMPLES_PER_PIXEL == 1.0f,
               "the plot no longer draws one sample per column — "
               "cursor dt and 1/dt would be wrong");

/* ═══════════════════════════════════════════════════════════════════
 * STOP: zoom and pan of the frozen record (UX piece 6, scope_stopview.h)
 *
 * The live path above is ONE sample per column, and stays so: the assert
 * above still holds for it. In STOP the view may spread more or fewer
 * samples over the columns; every consumer of "column = sample" then goes
 * through g_ssv instead -- the trace (draw_channel_window), the trigger
 * marker and its level line, the cursor dt (ssv_dx_samples), the s/div label
 * (status_bar.c) -- and the mask overlay, whose verdict is per live column,
 * is not painted. RUN clears the view (stopview_sync).
 * ═══════════════════════════════════════════════════════════════════ */
_Static_assert(SSV_RECORD_N == FPGA_ADC_BUF_SIZE && SSV_HEAD == SCOPE_RECORD_HEAD_SKIP &&
               SSV_COLS == LCD_WIDTH, "scope_stopview.h geometry out of step");

static scope_stopview_t g_ssv;

/* Called by the time view's renderers with the live window start they just
 * computed. RUN: no view. STOP: set up on the first frame of a frozen record
 * (or when a late commit replaced it), and an untouched x1 view follows the
 * live start if the trigger position or level moved it. */
static void stopview_sync(const scope_state_t *ss, uint16_t live_toff)
{
    if (ss->running) {
        if (g_ssv.active) ssv_clear(&g_ssv);
        return;
    }
    const uint32_t gen = fpga_acq_frame_generation();
    if (!g_ssv.active || g_ssv.gen != gen ||
        (ssv_is_identity(&g_ssv) && g_ssv.live_start != live_toff))
        ssv_reset(&g_ssv, live_toff, gen);
}

const char *scope_ui_stopview_key(uint8_t arrow, uint8_t k)
{
    /* The view is set up by the first STOP render of a real record; with
     * none (demo trace) there is nothing to zoom, and the hint's promise
     * gets the same answer the decode summary gives. */
    if (!g_ssv.active)
        return fpga_data_ready() ? "STOP: view not ready" : "Zoom/pan: needs a capture";
    switch (arrow) {
    case 0: return ssv_zoom(&g_ssv, +1) ? NULL : "Zoom: x4 is the closest";
    case 1: return ssv_zoom(&g_ssv, -1) ? NULL : "Zoom: whole record shown";
    case 2: return ssv_pan(&g_ssv, -1, k) ? NULL : "Start of the record";
    default: return ssv_pan(&g_ssv, +1, k) ? NULL : "End of the record";
    }
}

bool scope_ui_stopview_identity(void)  { return ssv_is_identity(&g_ssv); }
bool scope_ui_stopview_active(void)    { return g_ssv.active != 0u; }
uint16_t scope_ui_stopview_width(void) { return ssv_width(&g_ssv); }
const char *scope_ui_stopview_label(void)
{
    return ssv_zoom_label(g_ssv.active ? g_ssv.zoom : (uint8_t)SSV_ZOOM_X1);
}
uint32_t scope_ui_stopview_epoch(void)
{
    return (uint32_t)g_ssv.start | ((uint32_t)g_ssv.zoom << 16) |
           ((uint32_t)g_ssv.active << 24);
}

/* ═══════════════════════════════════════════════════════════════════
 * Protocol decode of the frozen record (UX piece 21, scope_decode.h)
 *
 * Menu > Display > Decode / Bit rate set g_decode. In STOP the full path
 * decodes the frozen record in the shared pool (claimed for the decode,
 * released right after) and draws the frames over the bottom of the plot,
 * through the STOP view's column map, so zoom/pan move the labels with the
 * trace. In RUN nothing is drawn (labels over the 20 fps compositor would
 * flash); the row's note says STOP decodes. HOST-VERIFIED ONLY (synthetic
 * records, tests/test_scope_decode.c): the summary line says UNVERIFIED.
 * ═══════════════════════════════════════════════════════════════════ */
_Static_assert(SDEC_RECORD_N == FPGA_ADC_BUF_SIZE && SDEC_HEAD == SCOPE_RECORD_HEAD_SKIP,
               "scope_decode.h geometry out of step");

/* Zero-initialised (BSS, not .data) and given its defaults on first use. */
static sdec_cfg_t g_decode;
static bool       g_decode_init;

sdec_cfg_t *scope_ui_decode_cfg(void)
{
    if (!g_decode_init) {
        g_decode.proto    = SDEC_OFF;
        g_decode.uart_idx = SDEC_UART_DEFAULT;
        g_decode.can_idx  = SDEC_CAN_DEFAULT;
        g_decode_init = true;
    }
    return &g_decode;
}

bool scope_ui_decode_overlay_on(void)
{
    return g_decode.proto != SDEC_OFF && !scope_state_get()->running;
}

uint32_t scope_ui_decode_epoch(void)
{
    return (uint32_t)g_decode.proto | ((uint32_t)g_decode.uart_idx << 8) |
           ((uint32_t)g_decode.can_idx << 16);
}

#define DEC_LABEL_Y  (SCOPE_PLOT_BOT - 13)   /* label text row            */
#define DEC_BRACE_Y  (SCOPE_PLOT_BOT - 15)   /* the frame's extent         */
#define DEC_SUM_Y    (SCOPE_PLOT_BOT - 29)   /* one-line summary / refusal */

static void draw_decode_overlay(const scope_state_t *ss, const theme_t *th)
{
    (void)scope_ui_decode_cfg();             /* defaults on first use */
    if (g_decode.proto == SDEC_OFF || ss->running)
        return;

    sdec_input_t in;
    memset(&in, 0, sizeof in);
    in.running        = ss->running;
    in.have_capture   = fpga_data_ready();
    in.ch1_on         = ss->ch1.enabled;
    in.ch2_on         = ss->ch2.enabled;
    in.fs             = scope_timebase_sample_rate(ss->timebase_idx);
    in.fs_provisional = (scope_timebase_get_tier(ss->timebase_idx) == SCOPE_TB_PROVISIONAL);
    /* Frozen in STOP (fpga.c holds the loop), so a plain read is stable. */
    in.ch1 = (const uint8_t *)fpga_get_ch1_buf();
    in.ch2 = (const uint8_t *)fpga_get_ch2_buf();

    sdec_work_t *w = NULL;
    if (sdec_precheck(&g_decode, &in, true) == SDEC_ST_OK &&
        sdec_pool_takeable((uint8_t)shared_mem_owner()))
        w = (sdec_work_t *)shared_mem_acquire(SHMEM_OWNER_DECODE);
    const sdec_status_t st = sdec_run(&g_decode, &in, w);

    if (st == SDEC_ST_OK) {
        uint16_t next_free = 0;
        for (uint16_t i = 0; i < w->res.num_frames; i++) {
            const decode_frame_t *f = &w->res.frames[i];
            uint16_t x0, x1;
            if (!sdec_frame_cols(&g_ssv, f, &x0, &x1)) continue;
            const uint16_t c = (f->flags & DECODE_FLAG_ERROR) ? th->warning : th->highlight;
            lcd_fill_rect(x0, DEC_BRACE_Y, (uint16_t)(x1 - x0 + 1), 1, c);
            lcd_fill_rect(x0, DEC_BRACE_Y - 2, 1, 3, c);
            lcd_fill_rect(x1, DEC_BRACE_Y - 2, 1, 3, c);
            char lb[20];
            sdec_frame_label(f, lb, sizeof lb);
            const uint16_t lw = font_string_width(lb, &font_small);
            /* A label that would run into the previous one is left out; its
             * extent is still drawn, and zooming in (UP) makes room. */
            if (x0 >= next_free && x0 + lw <= LCD_WIDTH) {
                font_draw_string(x0, DEC_LABEL_Y, lb, c, th->background, &font_small);
                next_free = (uint16_t)(x0 + lw + 3u);
            }
        }
    }

    char sum[64];
    sdec_status_text(&g_decode, &in, st, (w != NULL) ? w->res.num_frames : 0u, sum, sizeof sum);
    if (sum[0] != '\0')
        font_draw_string(4, DEC_SUM_Y, sum,
                         (st == SDEC_ST_OK) ? th->success : th->warning,
                         th->background, &font_small);

    if (w != NULL)
        shared_mem_release();
}

/*
 * Mask readout: the third slot of badge row 2 (where the legend sits when no
 * mask exists). Below the live band, so the compositor never paints over it,
 * and refreshed on its own epoch from main.c (scope_ui_mask_slot_refresh) --
 * the measurement badges' "stale until the next full repaint" is exactly the
 * defect a pass/fail counter must not have. A SKIP is shown as such: a
 * frozen PASS count over records that are no longer being judged would be
 * the project's signature stable-plausible-wrong number.
 */
#define MASK_SLOT_X ((uint16_t)(2u + 2u * (BADGE_W + 2u)))

/* Where draw_measurement_badges() last put the legend (it follows the last
 * shown badge of row 2, so it moves when Display > Measurements hides some).
 * The mask readout's own refresh repaints the legend THERE when a mask is
 * cleared outside the keys (`mask clear` sends no full repaint). */
static uint16_t s_legend_x = MASK_SLOT_X;

static const char *mask_skip_short(mask_pf_reason_t r)
{
    switch (r) {
    case MASK_PF_R_STALE:       return "stale";
    case MASK_PF_R_UNTRIGGERED: return "free-run";
    case MASK_PF_R_NOT_ORDERED: return "no seam";
    case MASK_PF_R_NO_ANCHOR:   return "no trig";
    case MASK_PF_R_SETTINGS:    return "settings";
    case MASK_PF_R_SPAN:        return "span";
    case MASK_PF_R_CLIPPED:     return "clipped";
    default:                    return "?";
    }
}

/* The legend's "why not?" (UX item 10): the first blank badge in layout
 * order and its cause, as draw_measurement_badges() last found them; -1 =
 * none. Kept so the mask readout's refresh can put the same legend back. */
static int8_t  s_why_badge = -1;
static uint8_t s_why_cause;

static uint16_t small_w(const char *s)
{
    return font_string_width(s, &font_small);
}

/* Real or DEMO is a property of the CAPTURE, not of whether a channel
 * produced a badge: with both channels off there are no badges, but the
 * capture is still live and no demo trace is drawn -- the legend used to
 * claim "DEMO trace" there. draw_demo_waveform() keys on the same latch
 * (scope_acquisition_ready). x: the legend follows the last shown badge of
 * row 2 (all of row 2 when four or fewer badges are shown); MASK_SLOT_X is
 * where it sits with every badge shown.
 *
 * With a live capture it explains the FIRST blank badge ("--", "~", ">",
 * "cnt", "smp"): "Freq: < 4 periods", "Vpp: cal provisional". With nothing
 * blank it keeps the old key to the marks. Painted in place (no blank), so
 * the live badge refresh can repaint it every time. */
static void draw_legend_slot(const theme_t *th, uint16_t x)
{
    const uint16_t y = BADGE_ROW2_Y;
    const bool live = scope_acquisition_ready();
    char note[48];
    note[0] = '\0';
    if (live && s_why_badge >= 0 && s_why_badge < (int8_t)SCOPE_BADGE_COUNT)
        scope_rd_legend(scope_rd_badges[s_why_badge].label, (scope_why_t)s_why_cause,
                        (uint16_t)(LCD_WIDTH - x), small_w, note, sizeof note);
    if (note[0] == '\0') {
        const char *k = live ? "cnt=ADC raw  --=no tb/cal" : "DEMO trace - no capture";
        if (small_w(k) > LCD_WIDTH - x)
            k = live ? "--=no tb/cal" : "DEMO trace";
        snprintf(note, sizeof note, "%s", k);
    }
    lcd_fill_rect(x, y, (uint16_t)(LCD_WIDTH - x), 1, th->background);
    lcd_fill_rect(x, (uint16_t)(y + 13), (uint16_t)(LCD_WIDTH - x), (uint16_t)(BADGE_H - 13),
                  th->background);
    (void)text_inplace(x, (uint16_t)(y + 1), note, th->text_secondary, th->background,
                       &font_small, LCD_WIDTH);
}

static void draw_mask_slot(const theme_t *th)
{
    scope_mask_summary_t m;
    scope_mask_summary(&m);
    char b[32];
    uint16_t c = th->text_secondary;
    const uint16_t x = MASK_SLOT_X, y = BADGE_ROW2_Y;

    if (m.state == MASK_PF_TEACHING) {
        if (m.teach_last_reject != MASK_PF_R_OK)
            snprintf(b, sizeof(b), "MASK teach %u/%u %s", (unsigned)m.teach_got,
                     (unsigned)m.teach_target, mask_skip_short(m.teach_last_reject));
        else
            snprintf(b, sizeof(b), "MASK teach %u/%u", (unsigned)m.teach_got,
                     (unsigned)m.teach_target);
        c = th->highlight;
    } else if (m.hold) {
        snprintf(b, sizeof(b), "FAIL %lu/%lu HOLD-OK", (unsigned long)m.failed,
                 (unsigned long)m.tested);
        c = th->warning;
    } else if (m.last.verdict == MASK_PF_V_SKIP) {
        snprintf(b, sizeof(b), "MASK skip: %s", mask_skip_short(m.last.reason));
        c = th->highlight;
    } else if (m.tested == 0u) {
        snprintf(b, sizeof(b), "MASK ready");
        c = th->success;
    } else {
        snprintf(b, sizeof(b), "P%lu F%lu", (unsigned long)m.passed,
                 (unsigned long)m.failed);
        c = (m.last.verdict == MASK_PF_V_FAIL) ? th->warning : th->success;
    }
    /* Boxed while MOVE's Mask stage owns the arrows (principle 1.2: the
     * state lives where you look) -- the same inverted marker the state line
     * uses for the other owners. Every key that changes the focus sends a
     * full repaint, which redraws this slot. Painted in place (no clear
     * first): the live badge refresh repaints it several times a second. */
    const scope_state_t *ss = scope_state_get();
    const uint16_t bg = th->background;
    const uint16_t tail = (uint16_t)(LCD_WIDTH - x);
    if (scope_focus_effective(ss->focus, m.state != MASK_PF_EMPTY) == SCOPE_FOCUS_MASK) {
        /* The shared ownership box (accent + accent_text, status_bar.c
         * bar_item); the verdict is in the words while it is boxed. */
        const uint16_t box = th->accent;
        const uint16_t w = (uint16_t)(font_string_width(b, &font_small) + 4u);
        lcd_fill_rect(x, y, w, 1, box);
        lcd_fill_rect((uint16_t)(x + w), y, (uint16_t)(tail - w), 1, bg);
        lcd_fill_rect(x, (uint16_t)(y + 13), w, (uint16_t)(BADGE_H - 13), box);
        lcd_fill_rect((uint16_t)(x + w), (uint16_t)(y + 13), (uint16_t)(tail - w),
                      (uint16_t)(BADGE_H - 13), bg);
        lcd_fill_rect(x, (uint16_t)(y + 1), 2, 12, box);
        (void)text_inplace((uint16_t)(x + 2u), (uint16_t)(y + 1), b, th->accent_text, box,
                           &font_small, (uint16_t)(x + w));
        lcd_fill_rect((uint16_t)(x + w), (uint16_t)(y + 1), (uint16_t)(tail - w), 12, bg);
    } else {
        lcd_fill_rect(x, y, tail, 1, bg);
        lcd_fill_rect(x, (uint16_t)(y + 13), tail, (uint16_t)(BADGE_H - 13), bg);
        (void)text_inplace(x, (uint16_t)(y + 1), b, c, bg, &font_small, LCD_WIDTH);
    }
}

bool scope_ui_mask_slot_refresh(void)
{
    /* Row 2 is the cursor readouts' while cursors are on (cursors=Both puts
     * dV at x=120..220, across MASK_SLOT_X): the full repaint draws no badge
     * row then, and neither may this. Not drawn = the caller keeps its epoch
     * stale, and the repaint that turns the cursors off draws the slot. */
    if (!scope_row2_is_badges((uint8_t)scope_state_get()->cursor.mode))
        return false;
    /* The big counter owns the whole band when no mask exists: no slot to
     * paint (a mask switches the counter off, so its readout has room). */
    if (scope_mask_state() == MASK_PF_EMPTY &&
        scope_rd_counter_mode(scope_state_get()->badge_hide))
        return false;
    if (scope_mask_state() == MASK_PF_EMPTY)
        draw_legend_slot(theme_get(), s_legend_x);    /* mask just cleared */
    else
        draw_mask_slot(theme_get());
    return true;
}

/*
 * Measurement badges.
 *
 * Until 2026-08-13 this function printed the string literals "1.00kHz",
 * "707mV", "50.0%" and "1.00ms" — four numbers that had never touched an
 * ADC sample, on a screen a user reads as measurements. They are gone.
 *
 * What is printed now is measured from the live record, in the units this
 * instrument can actually defend (see scope_measure.h):
 *
 *   Vpp / Vrms   VOLTS wherever scope_cal.c has a bench-measured
 *                volts-per-count for that CHANNEL on that range: ranges 4-9,
 *                with 5/6/7 cross-validated three ways and 4/8/9 provisional.
 *                Ranges 0-3 rail on both channels and have no gain at all, so
 *                they still show honest ADC COUNTS ("Ncnt") rather than a
 *                plausible-but-invented voltage.
 *   Duty         a pure ratio; invariant under any affine counts->volts
 *                mapping, so it is already correct and stays correct once
 *                calibration lands. Asserted in tests/test_scope_measure.c.
 *   Freq         Hz from the SPECTRAL estimator (scope_freq.c) on measured
 *                timebase codes; declines rather than guess, with a short
 *                hold (see below). "--" on unmeasured codes.
 *   Per          SECONDS as 1/Freq while the spectral estimate stands;
 *                otherwise SAMPLES between mid-level crossings, never
 *                converted, because that crossing period is 5-50% out
 *                (EXP-13) and a bad number in real units reads as true.
 *
 * The wiring is Vpp = pp * k, Vrms = ac_rms * k, with k from
 * scope_cal_volts_per_count(ch, vdiv_idx), k == 0 meaning "show counts";
 * Hz needs the measured rate table in scope_timebase.c (EXP-17/18) and the
 * reg-0x01 code actually in force. `fpga scope measure` prints these same
 * quantities raw for the bench, from the same sources, so what EXP-19
 * validates is what the screen shows.
 */
/* One badge, computed before anything is painted. */
typedef struct {
    char     value[16];
    uint16_t color;
    uint8_t  cause;          /* scope_why_t */
} badge_cell_t;

/* Cell c of the 8 (packed: Menu > Measurements can hide any badge, and a
 * hidden one leaves no hole). Row 1 = cells 0-3 (lower), row 2 = 4-7. */
static void badge_cell_xy(uint8_t c, uint16_t *x, uint16_t *y)
{
    *x = (uint16_t)(2 + (c & 3u) * (BADGE_W + 2));
    *y = (c < 4u) ? BADGE_ROW_Y : BADGE_ROW2_Y;
}

/* One badge, flash-free: label (dim, left), value (bright, right). The long
 * label when it fits beside the value, else the short one, so the value is
 * never cut and never overprints the label (scope_readout.h). */
static void paint_badge(uint16_t x, uint16_t y, const scope_rd_badge_t *d,
                        const badge_cell_t *v, const theme_t *th)
{
    const uint16_t bg = th->background;
    const uint16_t wv = small_w(v->value);
    const char *label = scope_rd_badge_long_fits(small_w(d->label), wv)
                        ? d->label : d->short_label;
    const uint16_t vx = (uint16_t)(x + BADGE_W - BADGE_PAD - wv);
    lcd_fill_rect(x, y, BADGE_W, 1, bg);
    lcd_fill_rect(x, (uint16_t)(y + 13), BADGE_W, (uint16_t)(BADGE_H - 13), bg);
    lcd_fill_rect(x, (uint16_t)(y + 1), BADGE_PAD, 12, bg);
    (void)text_inplace((uint16_t)(x + BADGE_PAD), (uint16_t)(y + 1), label,
                       th->text_secondary, bg, &font_small, vx);
    (void)text_inplace(vx, (uint16_t)(y + 1), v->value, v->color, bg, &font_small,
                       (uint16_t)(x + BADGE_W));
}

/*
 * The big frequency counter (UX piece 7, no new View entry): Measurements
 * shows Frequency and hides everything else, so the badge band -- the same
 * 29 rows, the trace is not touched -- carries the one reading in font_large
 * with its tier ('~' on a provisional rate, "--" when refused). Beside it,
 * small: the period (1/Freq, same estimate) when there is a reading, else
 * the reason there is none. font_large (24 px) is the largest face that fits
 * the band; the proposal's 39 px would need plot rows. Painted in place.
 */
static void paint_freq_counter(const badge_cell_t *v, const char *note, const theme_t *th)
{
    const uint16_t bg  = th->background;
    const uint16_t top = BADGE_ROW2_Y;
    const uint16_t bot = (uint16_t)(BADGE_ROW_Y + BADGE_H);       /* exclusive */
    const uint16_t vy  = (uint16_t)(top + 3);                      /* font_large rows */
    const uint16_t sy  = (uint16_t)(vy + 10);                      /* font_small rows */
    const uint16_t lh  = font_large.height, sh = font_small.height;
    _Static_assert(BADGE_ROW_Y + BADGE_H - BADGE_ROW2_Y >= 3 + 24 + 1,
                   "the badge band no longer holds a font_large line");
    const scope_rd_counter_layout_t l =
        scope_rd_counter_layout(LCD_WIDTH, small_w("Freq"),
                                font_string_width(v->value, &font_large),
                                note ? small_w(note) : 0u);
    const uint16_t v_end = l.show_note ? l.x_note : LCD_WIDTH;

    lcd_fill_rect(0, top, LCD_WIDTH, (uint16_t)(vy - top), bg);
    lcd_fill_rect(0, (uint16_t)(vy + lh), LCD_WIDTH, (uint16_t)(bot - vy - lh), bg);
    /* left column: the small label, with the rows above/below it */
    lcd_fill_rect(0, vy, l.x_value, (uint16_t)(sy - vy), bg);
    lcd_fill_rect(0, (uint16_t)(sy + sh), l.x_value, (uint16_t)(vy + lh - sy - sh), bg);
    lcd_fill_rect(0, sy, l.x_label, sh, bg);
    (void)text_inplace(l.x_label, sy, "Freq", th->text_secondary, bg, &font_small, l.x_value);
    (void)text_inplace(l.x_value, vy, v->value, v->color, bg, &font_large, v_end);
    if (l.show_note) {
        lcd_fill_rect(l.x_note, vy, (uint16_t)(LCD_WIDTH - l.x_note), (uint16_t)(sy - vy), bg);
        lcd_fill_rect(l.x_note, (uint16_t)(sy + sh), (uint16_t)(LCD_WIDTH - l.x_note),
                      (uint16_t)(vy + lh - sy - sh), bg);
        (void)text_inplace(l.x_note, sy, note, th->text_secondary, bg, &font_small, LCD_WIDTH);
    }
}

/*
 * Both paths call this: the full repaint (layer 10) and, since 2026-10-05,
 * the live path every SCOPE_LIVE_BADGE_FRAMES (main.c, piece 11). Neither
 * clears the rows first: every pixel of the two badge rows is written once
 * with its final colour (cells and legend in place, gaps by fills), so a
 * refresh never shows a blank row. The full path no longer clears these rows
 * either (draw_scope_screen stops at SCOPE_PLOT_BOT).
 */
static void draw_measurement_badges(const scope_state_t *ss, const theme_t *th)
{
    scope_measure_t m1, m2;
    bool clip1 = false, clip2 = false;
    badge_cell_t cell[SCOPE_BADGE_COUNT];

    const bool have1 = ss->ch1.enabled &&
                       measure_live_channel(fpga_get_ch1_buf(), &m1, &clip1);
    const bool have2 = ss->ch2.enabled &&
                       measure_live_channel(fpga_get_ch2_buf(), &m2, &clip2);
    if (!ss->ch1.enabled) memset(&m1, 0, sizeof m1);
    if (!ss->ch2.enabled) memset(&m2, 0, sizeof m2);
    const uint16_t na = th->text_secondary;   /* dim: nothing to report */
    const uint8_t hide = ss->badge_hide;

    /*
     * Freq — spectral, not edge-counted, and it declines rather than guess.
     *
     * History, because it is the whole justification for the shape of this:
     * Freq = fs / period_samples was wired up on 2026-08-18 and removed the
     * same evening, measuring +1.6% to +112% against a known drive (EXP-13).
     * The sample rate was never the problem; the rising-crossing period
     * estimator found spurious crossings.
     *
     * EXP-16 then showed it was not the estimator either. Edge counting,
     * autocorrelation and a spectral peak all failed on the SAME bench records
     * and all succeeded on the same others: roughly a fifth to a half of
     * capture records are TORN, with their spectral energy smeared over ~6
     * bins. One record scored 0.380 coherence whole and 0.999 over its last
     * half. Tearing does not track signal amplitude, so it cannot be screened
     * out in advance — it has to be detected per record, which is exactly what
     * scope_freq does. Against 72 bench captures it answers 54% of the time,
     * is within 3.4% when it does, and is never wrong.
     *
     * The reading is HELD across a short run of refusals so the badge does not
     * strobe at the tearing rate; after FREQ_HOLD_FRAMES consecutive refusals
     * it blanks, because a stale number with no expiry is just a wrong number
     * that used to be right.
     *
     * Hz only from the code IN FORCE (2026-10-05, as the FFT does in
     * fft_live_rate_in_force, scope-logic.md "found on the way" 1): when a
     * timebase write fails, ss->timebase_idx has moved and the FPGA has not,
     * and Hz from the shown rate is a 2-2.5x error per step. Then Freq reads
     * "--" and the legend says the timebase was not applied. '~' marks a
     * PROVISIONAL rate, as the H= label does.
     */
    static float    freq_hz;
    static uint16_t freq_stale;
    static uint8_t  freq_why;      /* why there is no Hz, kept across the hold */
    const uint8_t code = ss->timebase_idx;
    const uint8_t code_fpga = fpga_acq_rate_idx_get();
    const bool rate_ok = (code == code_fpga);
    const bool tilde = (scope_timebase_get_tier(code) == SCOPE_TB_PROVISIONAL);
    {
        const float fs = rate_ok ? scope_timebase_sample_rate(code) : 0.0f;
        scope_freq_t fr;
        memset(&fr, 0, sizeof fr);

        /* The acquisition buffer is `volatile` because the acq task fills it;
         * the estimator only reads, and its coherence gate refuses torn
         * records anyway — so an MCU-side tear was never able to produce a
         * WRONG number here, only a refusal. The generation retry (P0.2)
         * recovers those refusals: a commit landing mid-estimate re-runs the
         * estimate on the settled frame instead of burning a hold frame. */
        _Static_assert(FPGA_ADC_BUF_SIZE == SCOPE_FREQ_MAX_N,
                       "estimator window must match the capture buffer");

        bool fe = false, ran = false;
        /* Per is 1/Freq, so the estimate runs while either badge is shown. */
        const bool want_hz = (hide & (SCOPE_BADGE_FREQ | SCOPE_BADGE_PERIOD))
                             != (SCOPE_BADGE_FREQ | SCOPE_BADGE_PERIOD);
        if (have1 && want_hz && fs > 0.0f) {
            ran = true;
            for (int attempt = 0; attempt < 3; attempt++) {
                uint32_t g0 = fpga_acq_frame_generation();
                fe = scope_freq_estimate((const uint8_t *)fpga_get_ch1_buf(),
                                         FPGA_ADC_BUF_SIZE, fs, &fr);
                if ((g0 & 1u) == 0u && fpga_acq_frame_generation() == g0)
                    break;
            }
        }
        /* The hold only advances while someone is reading it: with Freq and
         * Per both hidden no estimate runs, and counting those frames as
         * refusals would make a re-shown badge start from an expired hold. */
        if (!want_hz) {
            /* hold frozen */
        } else if (ran && fr.busy) {
            /* The USB shell held the estimator's scratch (scope_freq.h):
             * nothing was measured, so this frame neither refreshes nor ages
             * the reading, and the why-not below keeps its last cause. */
        } else if (fe) {
            freq_hz = fr.hz;
            freq_stale = 0u;
        } else if (freq_stale < FREQ_HOLD_FRAMES) {
            freq_stale++;
        } else {
            freq_hz = 0.0f;
        }
        if (want_hz && !(ran && fr.busy))
            freq_why = (uint8_t)scope_why_freq(have1, ss->ch1.enabled, code, code_fpga,
                                               fe, ran ? &fr : NULL);
    }
    /* No held reading of an off channel, nor across a timebase not applied. */
    const float hz = (rate_ok && ss->ch1.enabled) ? freq_hz : 0.0f;

    for (uint8_t b = 0; b < SCOPE_BADGE_COUNT; b++) {
        badge_cell_t *c = &cell[b];
        const uint8_t bit = scope_rd_badges[b].bit;
        const bool on2 = (bit == SCOPE_BADGE_CH2PP);
        const channel_state_t *cs = on2 ? &ss->ch2 : &ss->ch1;
        const bool have = on2 ? have2 : have1;
        const scope_measure_t *m = on2 ? &m2 : &m1;
        c->color = on2 ? th->ch2 : th->ch1;
        c->cause = (uint8_t)SCOPE_WHY_OK;

        /* A channel switched off in the menu reads "off", not "--": the
         * word explains itself. */
        if (!cs->enabled) {
            snprintf(c->value, sizeof c->value, "off");
            c->color = na;
            c->cause = (uint8_t)SCOPE_WHY_CH_OFF;
            continue;
        }
        switch (bit) {
        case SCOPE_BADGE_FREQ:
            if (hz > 0.0f) {
                scope_rd_format_hz(hz, tilde, c->value, sizeof c->value);
                if (tilde) c->cause = (uint8_t)SCOPE_WHY_RATE_PROVISIONAL;
            } else {
                snprintf(c->value, sizeof c->value, "--");
                c->cause = freq_why;
            }
            break;
        case SCOPE_BADGE_PERIOD:
            /*
             * SECONDS, derived as 1/Freq from the SPECTRAL estimate above — the
             * one estimator this project trusts (S3: held-out fixture, never
             * wrong on 72 bench records). NOT from period_samples: the
             * mid-level-crossing period is 5-50% out (EXP-13), which is why it
             * was never dressed in real units. Same hold/expiry as the Freq
             * badge, so the two can never disagree on the screen. Without Hz,
             * the crossing count in honest SAMPLES, never converted.
             */
            if (hz > 0.0f) {
                scope_rd_format_seconds(1.0f / hz, tilde, c->value, sizeof c->value);
                if (tilde) c->cause = (uint8_t)SCOPE_WHY_RATE_PROVISIONAL;
            } else {
                if (have && m->period_valid)
                    snprintf(c->value, sizeof c->value, "%usmp",
                             (unsigned)(m->period_samples + 0.5f));
                else
                    snprintf(c->value, sizeof c->value, "--");
                c->cause = (uint8_t)scope_why_period(have, true, false,
                                                     (scope_why_t)freq_why, m);
            }
            break;
        case SCOPE_BADGE_DUTY:
            /* Flat/near-flat record: the mid-level threshold would be sitting
             * inside the noise, so a duty figure would be measuring dither. */
            if (have && m->level_valid)
                fmt_tenths(c->value, sizeof c->value, m->duty_pct, "%");
            else
                snprintf(c->value, sizeof c->value, "--");
            c->cause = (uint8_t)scope_why_duty(have, true, m);
            break;
        default: {   /* Vpp, Vrms, CH2pp */
            const uint8_t ch = on2 ? 2u : 1u;
            const bool clip = on2 ? clip2 : clip1;
            if (have) {
                /* pp_robust, not pp: raw max-min is noise-inflated by +4..+10%
                 * of the commanded amplitude (EXP-19) — see scope_measure.h.
                 * Volts at the probe tip (scope_probe.h), '~' on a provisional
                 * range, raw "Ncnt" where the range has no gain, and '>' first
                 * when the record sat on an ADC rail: the swing is then a
                 * lower bound, and a plain number would read as the amplitude
                 * (scope-logic.md "found on the way" 2). */
                const float counts = (bit == SCOPE_BADGE_VRMS) ? m->ac_rms : (float)m->pp_robust;
                char v[14];
                scope_probe_format_counts(ch, cs->vdiv_idx, cs->probe, counts, v, sizeof v);
                scope_rd_clip_mark(v, clip, c->value, sizeof c->value);
            } else {
                snprintf(c->value, sizeof c->value, "--");
            }
            c->cause = (uint8_t)scope_why_amplitude(have, true, ch, cs->vdiv_idx,
                                                    cs->probe, clip);
            break;
        }
        }
        if (c->value[0] == '-' && c->value[1] == '-')
            c->color = na;
    }

    /* The first blank badge in layout order, for the legend. */
    s_why_badge = -1;
    for (uint8_t b = 0; b < SCOPE_BADGE_COUNT; b++) {
        if (hide & scope_rd_badges[b].bit) continue;
        if (!scope_rd_value_blank(cell[b].value)) continue;
        s_why_badge = (int8_t)b;
        s_why_cause = cell[b].cause;
        break;
    }

    /* The counter needs the whole band; a mask readout needs its slot, so a
     * mask keeps the normal badge layout. */
    if (scope_rd_counter_mode(hide) && scope_mask_state() == MASK_PF_EMPTY) {
        char note[40];
        const char *n = NULL;
        if (hz > 0.0f) {
            char per[16];
            scope_rd_format_seconds(1.0f / hz, tilde, per, sizeof per);
            snprintf(note, sizeof note, "T=%s", per);
            n = note;
        } else if (cell[0].value[0] == '-') {
            n = scope_rd_why_short((scope_why_t)cell[0].cause);
        }
        paint_freq_counter(&cell[0], n, th);
        return;
    }

    /* The one row between the two badge rows holds nothing (the counter
     * paints its digits through it, so only here). */
    lcd_fill_rect(0, (uint16_t)(BADGE_ROW2_Y + BADGE_H), LCD_WIDTH,
                  (uint16_t)(BADGE_ROW_Y - BADGE_ROW2_Y - BADGE_H), th->background);

    uint8_t used = 0u;
    for (uint8_t b = 0; b < SCOPE_BADGE_COUNT; b++) {
        if (hide & scope_rd_badges[b].bit) continue;
        uint16_t x, y;
        badge_cell_xy(used++, &x, &y);
        paint_badge(x, y, &scope_rd_badges[b], &cell[b], th);
    }
    for (uint8_t c = used; c < 4u; c++) {         /* empty cells of row 1 */
        uint16_t x, y;
        badge_cell_xy(c, &x, &y);
        lcd_fill_rect(x, y, BADGE_W, BADGE_H, th->background);
    }
    /* The 2-px gutters left of and between the cells, and row 1's tail. */
    for (uint8_t c = 0; c < 4u; c++) {
        const uint16_t gx = (uint16_t)(c * (BADGE_W + 2));
        lcd_fill_rect(gx, BADGE_ROW_Y, 2, BADGE_H, th->background);
        if (c + 4u <= used || c == 0u)   /* up to the legend */
            lcd_fill_rect(gx, BADGE_ROW2_Y, 2, BADGE_H, th->background);
    }
    lcd_fill_rect((uint16_t)(4u * (BADGE_W + 2)), BADGE_ROW_Y,
                  (uint16_t)(LCD_WIDTH - 4u * (BADGE_W + 2)), BADGE_H, th->background);

    /* The legend takes the rest of row 2, after the last shown badge there
     * (all of row 2 when four or fewer badges are shown). It is what makes
     * the "--" and the "cnt" suffix readable without the source. */
    const uint16_t x = (used <= 4u) ? 2u : (uint16_t)(2 + (used - 4u) * (BADGE_W + 2));
    s_legend_x = x;
    if (scope_mask_state() != MASK_PF_EMPTY)
        draw_mask_slot(th);        /* the mask readout takes the legend's slot */
    else
        draw_legend_slot(th, x);
}

/* ═══════════════════════════════════════════════════════════════════
 * Quick-change popup overlay
 * ═══════════════════════════════════════════════════════════════════ */

static void draw_popup_box(const theme_t *th)
{
    /* Panel box with an accent border (the overlay roles, theme.h) */
    lcd_fill_rect(POPUP_X, POPUP_Y, POPUP_W, POPUP_H, th->panel_bg);
    /* Top/bottom border */
    lcd_fill_rect(POPUP_X, POPUP_Y, POPUP_W, 1, th->accent);
    lcd_fill_rect(POPUP_X, POPUP_Y + POPUP_H - 1, POPUP_W, 1, th->accent);
    /* Left/right border */
    lcd_fill_rect(POPUP_X, POPUP_Y, 1, POPUP_H, th->accent);
    lcd_fill_rect(POPUP_X + POPUP_W - 1, POPUP_Y, 1, POPUP_H, th->accent);

    /* Centered text, in font_large when it fits the box and font_medium
     * otherwise. Glyphs past the box are not erased by the live compositor
     * (its hole is exactly the box), so an over-wide popup used to leave its
     * ends scribbled over the trace: "Trig +100  code 255" is 220 px and
     * "CH1 ~10.37V NOT SET" 242 px in font_large, against a 200 px box. */
    const font_t *f = (font_string_width(popup_text, &font_large) <= POPUP_W - 8)
                      ? &font_large : &font_medium;
    font_draw_string_center(LCD_WIDTH / 2, (f == &font_large) ? POPUP_Y + 6 : POPUP_Y + 10,
                            popup_text, th->text_primary, th->panel_bg, f);
    popup_painted = true;
}

static void draw_popup(const theme_t *th)
{
    if (popup_frames == 0) return;
    popup_frames--;
    draw_popup_box(th);
}

/*
 * Popup upkeep for the flicker-free path.
 *
 * Until 2026-08-19 an active popup set `q.force`, which pinned the renderer
 * to the full clear-then-redraw for the popup's whole ~500 ms life — so the
 * cost of showing a two-word box was ten full-screen blanks, and the box
 * itself strobed along with the trace. The popup was not flickering despite
 * the redraw; it was causing it.
 *
 * Now the compositor treats the popup rectangle as a hole (it is the one
 * layer it cannot recompute per pixel, because of the glyphs), paints the box
 * exactly once, and repaints the band underneath on the first frame after the
 * countdown expires. No full redraw is needed at either end.
 */
void scope_popup_overlay_tick(void)
{
    if (popup_frames == 0) return;
    if (!popup_painted)
        draw_popup_box(theme_get());
    popup_frames--;
}

/* ═══════════════════════════════════════════════════════════════════
 * Demo waveform (sine + square)
 * ═══════════════════════════════════════════════════════════════════ */

/* Render one channel's live ADC buffer into the vertical band [y_top, y_bot),
 * AUTO-FITTING the trace to that band from its own min/max (2026-08-14). This
 * makes any signal fill the screen centred, regardless of the frontend gain,
 * the DC offset (DAC1), or amplitude — no clipping, no manual centring. It is
 * a visualisation autoscale, NOT a volts reference; the Vpp/Vrms badges carry
 * the calibrated volts separately. Consecutive samples are connected with a
 * vertical span so the trace reads as a continuous line, not dots. */
/*
 * THE vertical transform. Both renderers go through this.
 *
 * They did not, until 2026-08-19. The full path autoscaled from the buffer's
 * own min/max while the compositor used a fixed (v-128)/256 about mid-screen,
 * over a shorter band, with the channel position offset applied in one and
 * ignored in the other. Same samples, two different places on the glass — so
 * the trace JUMPED whenever the renderer changed, which on the bench looked
 * like "the trace goes back to the bottom after the popup". It hid for a week
 * because a popup or a cursor forced the full path and everything else was
 * the demo waveform.
 *
 * Two copies of a transform that are supposed to agree will not stay agreeing.
 * One copy, two callers.
 */
/* autofit_t and the transform itself live in scope_plot.h (host-tested). */

/* mask_ch: the channel this band draws (0/1), or -1. When a finished mask
 * covers it, the fit also spans the mask's extent, so the bounds drawn over
 * the trace stay on the glass instead of clamping to the band edge. Every
 * caller passes the channel it draws -- trace, compositor, trigger marker --
 * so all three keep agreeing on the scale. The fit stops at SCOPE_PLOT_BOT
 * (scope_plot_autofit_prep), the visible bottom. */
static void autofit_prep(autofit_t *a, const volatile uint8_t *buf,
                         int16_t y_top, int16_t y_bot, int8_t mask_ch)
{
    uint16_t n = (LCD_WIDTH < 512u) ? (uint16_t)LCD_WIDTH : 512u;
    uint8_t mn = 255, mx = 0;
    for (uint16_t x = 0; x < n; x++) {
        uint8_t sv = buf[x];
        if (sv < mn) mn = sv;
        if (sv > mx) mx = sv;
    }
    uint8_t elo, ehi;
    if (mask_ch >= 0 && scope_mask_extent((uint8_t)mask_ch, &elo, &ehi)) {
        if (elo < mn) mn = elo;
        if (ehi > mx) mx = ehi;
    }
    scope_plot_autofit_prep(a, mn, mx, y_top, y_bot);
}

/* The true-scale variant (scope_plot_fixed_prep): centre and slope from the
 * geometric band, drawing clipped at SCOPE_PLOT_BOT. */
static void autofit_fixed_prep(autofit_t *a, int16_t y_top, int16_t y_bot,
                               uint8_t center)
{
    scope_plot_fixed_prep(a, y_top, y_bot, center);
}

static inline int16_t autofit_y(const autofit_t *a, uint8_t v)
{
    return scope_plot_y(a, v);
}

/* Min/max of the drawn window, for the true-scale off-band chevron. */
static uint8_t record_offband(const autofit_t *a, const volatile uint8_t *buf)
{
    if (!a->on || !a->fixed) return 0u;
    uint8_t mn = 255, mx = 0;
    for (uint16_t x = 0; x < LCD_WIDTH; x++) {
        uint8_t sv = buf[x];
        if (sv < mn) mn = sv;
        if (sv > mx) mx = sv;
    }
    return scope_plot_offband(a, mn, mx);
}

/* Full-path chevron (the compositor composites the same pixels). */
static void draw_offband_marker(const autofit_t *a, uint8_t flags, uint16_t color)
{
    if (flags == 0u) return;
    for (int y = a->y_top; y < a->y_clip; y++)
        for (int x = 0; x < SCOPE_OFFBAND_W; x++)
            if (scope_plot_offband_px(a, flags, x, y))
                lcd_set_pixel((uint16_t)x, (uint16_t)y, color);
}

/*
 * What the renderer ACTUALLY did to the vertical axis, recorded per band for
 * the cursor readout.
 *
 * The cursor cannot assume the fixed 256/SCOPE_H transform, because the
 * DEFAULT path is autofit and autofit's pixels-per-count is a property of the
 * frame that was drawn — it rescales from the record's own min/max, every
 * frame. Reading the scale off the drawing rather than off an assumption is
 * the same "one copy, two callers" rule that autofit_prep() itself exists to
 * enforce; the two-copies version of that bug (full path vs compositor)
 * already cost this project a week.
 *
 * on == false means "nothing was plotted in this band", which the cursor
 * reports as pixels rather than converting.
 */
typedef struct {
    bool    on;
    int16_t y_top, y_bot;
    float   counts_per_pixel;
    uint8_t channel;            /* 1 or 2 */
    uint8_t range_idx;
} vband_t;

static vband_t g_vband[2];

static void vband_clear(void)
{
    g_vband[0].on = false;
    g_vband[1].on = false;
}

static void vband_note(uint8_t slot, uint8_t channel, uint8_t range_idx,
                       int16_t y_top, int16_t y_bot, float counts_per_pixel)
{
    if (slot > 1u) return;
    g_vband[slot].on               = (counts_per_pixel > 0.0f);
    g_vband[slot].y_top            = y_top;
    g_vband[slot].y_bot            = y_bot;
    g_vband[slot].counts_per_pixel = counts_per_pixel;
    g_vband[slot].channel          = channel;
    g_vband[slot].range_idx        = range_idx;
}

/* autofit_y() maps counts to pixels with h/span, so its inverse — the number
 * of ADC counts one screen row is worth in THIS frame — is span/h. */
static float autofit_counts_per_pixel(const autofit_t *a)
{
    if (!a->on || a->h <= 0) return 0.0f;
    return (float)a->span / (float)a->h;
}

/*
 * Where the HARDWARE trigger fires, on the glass.
 *
 * The FPGA compares the ADC against reg 0x08 but the record carries ADC - 28,
 * so the crossing that fires sits at (code - 28) in record units: measured on
 * ranges 5 and 7 at six levels (EXP-55/56, median 28) and the same constant
 * as stock's FPGA_ADC_OFFSET. That record code is mapped through the SAME
 * autofit the trigger-source trace is drawn with, so the line sits on the
 * trace where NORMAL would fire. Outside the trace's span it clamps to the
 * band edge (autofit_y's clamp), which on screen reads as "level is above /
 * below the signal" -- exactly the case where NORMAL holds.
 *
 * The code is the one fpga.c records as written (fpga_acq_trig_code_get),
 * not recomputed from the UI level: report the wire, not the intent.
 *
 * True scale goes through the same autofit_t (its `fixed` variant), so the
 * marker sits on the true-scale trace too. A band with no data falls back to
 * the old pixel convention.
 */
static uint16_t scope_soft_trigger_offset(const scope_state_t *ss,
                                          const volatile uint8_t *src_buf);

static void window_prep(autofit_t *a, const volatile uint8_t *rec,
                        int16_t y_top, int16_t y_bot, bool fixed);

static int16_t trigger_marker_y(const scope_state_t *ss, const autofit_t *a)
{
    if (a == NULL || !a->on)
        return (int16_t)(SCOPE_MID_Y - ss->trigger.level);
    int rec = (int)fpga_acq_trig_code_get() + (int)FPGA_ADC_OFFSET;
    if (rec < 0)   rec = 0;
    if (rec > 255) rec = 255;
    return autofit_y(a, (uint8_t)rec);
}

/* Full-path variant: rebuild the trigger source's autofit exactly as
 * draw_demo_waveform() will (same soft-trigger offset, same band split). */
static int16_t trigger_marker_y_full(const scope_state_t *ss)
{
    const volatile uint8_t *b1 = fpga_get_ch1_buf();
    const volatile uint8_t *b2 = fpga_get_ch2_buf();
    if (!fpga_data_ready() || b1 == NULL || b2 == NULL)
        return trigger_marker_y(ss, NULL);
    const bool src2 = (ss->trigger.source == TRIG_SRC_CH2);
    const bool c1 = ss->ch1.enabled, c2 = ss->ch2.enabled;
    const volatile uint8_t *src = src2 ? b2 : b1;
    uint16_t toff = scope_soft_trigger_offset(ss, src);
    stopview_sync(ss, toff);                 /* STOP view: piece 6 */
    autofit_t a = AUTOFIT_OFF;
    const bool fx = ss->true_scale &&
                    scope_cal_true_scale_ok(src2 ? 2u : 1u,
                                            src2 ? ss->ch2.vdiv_idx : ss->ch1.vdiv_idx);
    int16_t yt = SCOPE_TOP, yb = SCOPE_BOT;
    if (c1 && c2) {
        yt = src2 ? (int16_t)(SCOPE_MID_Y + 1) : (int16_t)SCOPE_TOP;
        yb = src2 ? (int16_t)SCOPE_BOT : (int16_t)(SCOPE_MID_Y - 1);
    }
    if ((c1 && c2) || (src2 ? c2 : c1)) {
        if (!ssv_is_identity(&g_ssv)) window_prep(&a, src, yt, yb, fx);
        else if (fx) autofit_fixed_prep(&a, yt, yb, 128u);
        else    autofit_prep(&a, src + toff, yt, yb, src2 ? 1 : 0);
    }
    return trigger_marker_y(ss, &a);
}

/*
 * Mask pass/fail overlay (docs/specs/scope/mask-pass-fail.md).
 *
 * The verdict is computed in the acquisition task (scope_mask.c); this only
 * PAINTS it, per column, from the result already recorded -- no analysis on
 * the display path. Painted only when the window is on the HARDWARE anchor
 * (g_trig_anchor == 2: the alignment the mask was taught on) and only for the
 * frame generation that was actually judged; anything else draws as if there
 * were no mask, rather than colouring a frame the verdict does not describe.
 *
 *   trace   CH1/CH2 trace pixels turn th->warning on columns that were
 *           outside the mask in that record.
 *   strip   3 px at the bottom of the live band over the masked span:
 *           green = passed, red = this column failed, dotted red = the record
 *           failed elsewhere, dotted amber = refused (SKIP), amber = teaching.
 */
static uint8_t  g_trig_anchor = 0;        /* see scope_soft_trigger_offset() */
static int16_t  g_trig_x_actual = -1;
static bool     g_mask_ov_on;
static bool     g_mask_bounds_on;
static uint32_t g_mask_ov_gen;

static void mask_overlay_begin(void)
{
    g_mask_ov_on = (g_trig_anchor == 2u) && g_trig_x_actual >= 0 &&
                   scope_mask_state() != MASK_PF_EMPTY;
    /* The bounds depend on the alignment, not on which record was judged,
     * so they are not gated on the generation: gating them would blink them
     * off for the frame between a commit and its verdict. */
    g_mask_bounds_on = g_mask_ov_on && scope_mask_state() == MASK_PF_READY;
    g_mask_ov_gen = fpga_acq_frame_generation();
}

/* Mask bounds for screen column x of channel ch, as two y values through the
 * band's own transform (yfn). Dotted: every other column. */
#define MASK_BOUND_DOT(x) (((x) & 1u) == 0u)

static inline bool mask_px_fail(int8_t ch, int x)
{
    return g_mask_ov_on && ch >= 0 &&
           scope_mask_column((uint8_t)ch, x, g_trig_x_actual, g_mask_ov_gen) == SCOPE_MASK_COL_FAIL;
}

/* Strip colour for column x, or 0 for none; *dotted = paint every other px. */
static uint16_t mask_strip_color(int x, const theme_t *th, bool *dotted)
{
    *dotted = false;
    if (!g_mask_ov_on) return 0;
    scope_mask_col_t a = scope_mask_column(0, x, g_trig_x_actual, g_mask_ov_gen);
    scope_mask_col_t b = scope_mask_column(1, x, g_trig_x_actual, g_mask_ov_gen);
    scope_mask_col_t k = (a > b) ? a : b;        /* enum order = severity */
    switch (k) {
    case SCOPE_MASK_COL_PASS:       return th->success;
    case SCOPE_MASK_COL_FAIL:       return th->warning;
    case SCOPE_MASK_COL_FAIL_FRAME: *dotted = true; return th->warning;
    case SCOPE_MASK_COL_SKIP:       *dotted = true; return th->highlight;
    case SCOPE_MASK_COL_TEACH:      return th->highlight;
    default:                        return 0;
    }
}

#define MASK_STRIP_H 3u

/* Full-path strip (the compositor paints the same rows per pixel). */
static void draw_mask_strip(const theme_t *th, uint16_t band_bot)
{
    if (!g_mask_ov_on) return;
    for (int x = 0; x < LCD_WIDTH; x++) {
        bool dotted;
        uint16_t c = mask_strip_color(x, th, &dotted);
        if (!c) continue;
        for (uint16_t y = band_bot - MASK_STRIP_H; y < band_bot; y++)
            if (!dotted || ((x + y) & 1u) == 0u)
                lcd_set_pixel((uint16_t)x, y, c);
    }
}

/* Returns the ADC counts one screen row was worth in the frame it just drew,
 * for the cursor readout. */
static float draw_channel_autofit(const volatile uint8_t *buf, uint16_t color,
                                  int16_t y_top, int16_t y_bot, int8_t mask_ch)
{
    uint16_t n = (LCD_WIDTH < 512u) ? (uint16_t)LCD_WIDTH : 512u;
    autofit_t a;
    autofit_prep(&a, buf, y_top, y_bot, mask_ch);

    const uint16_t fail_c = theme_get()->warning;
    const uint16_t bnd_c  = theme_get()->text_secondary;
    int16_t prev_y = -1;
    for (uint16_t x = 0; x < n; x++) {
        int16_t y = autofit_y(&a, buf[x]);
        uint16_t cc = mask_px_fail(mask_ch, x) ? fail_c : color;
        uint8_t blo, bhi;
        if (g_mask_bounds_on && mask_ch >= 0 && MASK_BOUND_DOT(x) &&
            scope_mask_bound_at((uint8_t)mask_ch, x, g_trig_x_actual, &blo, &bhi)) {
            lcd_set_pixel(x, (uint16_t)autofit_y(&a, blo), bnd_c);
            lcd_set_pixel(x, (uint16_t)autofit_y(&a, bhi), bnd_c);
        }
        if (prev_y >= 0) {                  /* connect prev..cur vertically */
            int16_t a = prev_y < y ? prev_y : y;
            int16_t b = prev_y < y ? y : prev_y;
            for (int16_t v = a; v <= b; v++)
                lcd_set_pixel(x, (uint16_t)v, cc);
        } else {
            lcd_set_pixel(x, (uint16_t)y, cc);
        }
        prev_y = y;
    }

    return autofit_counts_per_pixel(&a);
}

/* Fixed-scale ("true volts/div") render — the graticule-honesty path (M3).
 *
 * Maps sample -> y at a CONSTANT 256/SCOPE_H counts per pixel, the exact
 * inverse of the geometry the grid and the status bar already assume:
 * SCOPE_CAL_COUNTS_PER_DIV counts per 26 px division (the _Static_assert below
 * ties the two together, so they cannot drift). Unlike autofit this does NOT
 * rescale to the band height, so one division on the glass is worth exactly the
 * volts/div scope_cal_volts_per_div() prints — that equality is the entire
 * point.
 *
 * The trace is positioned by the real ADC value about `center` (ADC mid-scale,
 * where `fpga scope center` parks a centred baseline). An uncentred DC offset
 * therefore shifts the whole trace and can push it past the band; that is the
 * honest behaviour of a real scope at a fixed volts/div, and it is why this
 * path is opt-in (scope_state.true_scale, default off) rather than the default.
 * In split (both-channel) mode the slope still uses the full SCOPE_H, so the
 * volts/div is identical to single-channel mode and a large signal clips at the
 * half-band edge exactly as it should. */
static float draw_channel_fixed(const volatile uint8_t *buf, uint16_t color,
                                int16_t y_top, int16_t y_bot, uint8_t center,
                                int8_t mask_ch)
{
    uint16_t n = (LCD_WIDTH < 512u) ? (uint16_t)LCD_WIDTH : 512u;
    const uint16_t fail_c = theme_get()->warning;
    /* The SAME transform the compositor and the trigger marker use
     * (scope_plot.h): until 2026-10-05 this function carried its own copy of
     * the fixed mapping and clamped at y_bot (224), under the badge rows,
     * while the compositor stopped at 184. Centre and slope still come from
     * the geometric band; the trace is clipped at the visible bottom and the
     * clip is flagged with a chevron, never drawn as a plausible flat line. */
    autofit_t a;
    autofit_fixed_prep(&a, y_top, y_bot, center);

    int16_t prev_y = -1;
    for (uint16_t x = 0; x < n; x++) {
        int16_t y = autofit_y(&a, buf[x]);
        uint16_t cc = mask_px_fail(mask_ch, x) ? fail_c : color;
        uint8_t blo, bhi;
        if (g_mask_bounds_on && mask_ch >= 0 && MASK_BOUND_DOT(x) &&
            scope_mask_bound_at((uint8_t)mask_ch, x, g_trig_x_actual, &blo, &bhi)) {
            lcd_set_pixel(x, (uint16_t)autofit_y(&a, blo), theme_get()->text_secondary);
            lcd_set_pixel(x, (uint16_t)autofit_y(&a, bhi), theme_get()->text_secondary);
        }
        if (prev_y >= 0) {
            int16_t lo = prev_y < y ? prev_y : y;
            int16_t hi = prev_y < y ? y : prev_y;
            for (int16_t v = lo; v <= hi; v++)
                lcd_set_pixel(x, (uint16_t)v, cc);
        } else {
            lcd_set_pixel(x, (uint16_t)y, cc);
        }
        prev_y = y;
    }
    draw_offband_marker(&a, record_offband(&a, buf), color);

    /* The inverse of the slope above, and the one the status bar's volts/div
     * already assumes. Returned rather than recomputed at the call site so
     * the cursor can never disagree with the plot. */
    return 256.0f / (float)SCOPE_H;
}

/* Min/max of the record samples the STOP view shows (all 320 columns). */
static void window_minmax(const volatile uint8_t *rec, uint8_t *mn_out, uint8_t *mx_out)
{
    uint16_t lo, hi, lo_end, hi_end;
    ssv_col_range(&g_ssv, 0u, &lo, &hi);
    ssv_col_range(&g_ssv, (uint16_t)(LCD_WIDTH - 1), &lo_end, &hi_end);
    uint8_t mn = 255, mx = 0;
    for (uint16_t i = lo; i < hi_end; i++) {
        uint8_t v = rec[i];
        if (v < mn) mn = v;
        if (v > mx) mx = v;
    }
    *mn_out = mn;
    *mx_out = mx;
}

/* The transform for one band of the STOP view: autofit over the samples the
 * window shows (not over a fixed 320 from its start), or true scale. */
static void window_prep(autofit_t *a, const volatile uint8_t *rec,
                        int16_t y_top, int16_t y_bot, bool fixed)
{
    if (fixed) {
        autofit_fixed_prep(a, y_top, y_bot, 128u);
        return;
    }
    uint8_t mn, mx;
    window_minmax(rec, &mn, &mx);
    scope_plot_autofit_prep(a, mn, mx, y_top, y_bot);
}

/* The STOP view's trace: column x spans the record samples [lo, hi) of
 * ssv_col_range() and is drawn as their min..max envelope, joined to the
 * previous sample where a new one starts, so zoomed out nothing narrower
 * than a column disappears and zoomed in a sample is a flat step (no values
 * that were never captured). `rec` is the WHOLE record (index 0). No mask
 * overlay here: its verdict is per live column. Returns the counts per pixel
 * for the cursor, exactly as the live renderers do. */
static float draw_channel_window(const volatile uint8_t *rec, uint16_t color,
                                 int16_t y_top, int16_t y_bot, bool fixed)
{
    autofit_t a;
    window_prep(&a, rec, y_top, y_bot, fixed);

    uint16_t prev_lo = 0xFFFFu;
    for (uint16_t x = 0; x < LCD_WIDTH; x++) {
        uint16_t lo, hi;
        ssv_col_range(&g_ssv, x, &lo, &hi);
        uint8_t mn = 255, mx = 0;
        /* Join to the sample before this column's first one, once per new
         * sample, the way the live path connects consecutive samples. */
        const uint16_t from = (lo != prev_lo && lo > 0u && x > 0u) ? (uint16_t)(lo - 1u) : lo;
        for (uint16_t i = from; i < hi; i++) {
            uint8_t v = rec[i];
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
        prev_lo = lo;
        int16_t ya = autofit_y(&a, mx), yb = autofit_y(&a, mn);
        if (ya > yb) { int16_t t = ya; ya = yb; yb = t; }
        for (int16_t y = ya; y <= yb; y++)
            lcd_set_pixel(x, (uint16_t)y, color);
    }
    if (fixed) {
        uint8_t mn, mx;
        window_minmax(rec, &mn, &mx);
        draw_offband_marker(&a, scope_plot_offband(&a, mn, mx), color);
        return 256.0f / (float)SCOPE_H;
    }
    return autofit_counts_per_pixel(&a);
}

/* Software display trigger — the fix for the free-running "dancing" trace.
 *
 * Real scopes hold a waveform still by starting every sweep at the same point
 * on the wave: the moment the signal crosses a chosen level going a chosen
 * direction. We do that in software here — find that crossing in the trigger
 * source buffer and return its index, so the render window starts on a
 * repeatable phase. The offset is applied to BOTH channels so they stay
 * time-aligned. It never distorts the samples: it only chooses WHERE the drawn
 * window begins, so amplitude and frequency are untouched.
 *
 * 0 = free-run (disabled, NULL buffer, or no crossing found). "No crossing" is
 * the normal outcome when the level sits outside the signal, and free-running
 * then is exactly AUTO-mode behaviour.
 */
/* Where the trigger point landed on the glass in the last computed window:
 * column 0..319, or -1 when free-running. g_trig_anchor: 0 none, 1 soft
 * (midline crossing), 2 hardware (the level crossing nearest index 512 of a
 * time-ordered record). Read by the position marker and by `spi3 frame`. */
/* g_trig_x_actual / g_trig_anchor are declared with the mask overlay above
 * (it reads them); they start at -1 / 0 via scope_soft_trigger_offset(). */

/* The hardware trigger point of a time-ordered record: the crossing of the
 * level (code - 28, EXP-55/56) in the chosen direction nearest index 512,
 * within +/-48 (EXP-53: 501..520). Schmitt-armed like the soft trigger.
 * Returns the index or -1. */
static int hw_trigger_anchor(const scope_state_t *ss, const volatile uint8_t *buf)
{
    /* Moved to trig_edge_anchor() 2026-10-03 so the mask test aligns on the
     * same crossing the glass does; behaviour unchanged. */
    int c = (int)fpga_acq_trig_code_get() + (int)FPGA_ADC_OFFSET;
    return trig_edge_anchor(buf, c, ss->trigger.edge == TRIG_RISING);
}

static uint16_t scope_soft_trigger_offset(const scope_state_t *ss,
                                          const volatile uint8_t *src_buf)
{
    g_trig_x_actual = -1;
    g_trig_anchor = 0;
    if (!ss->soft_trigger || src_buf == NULL)
        return 0;

    uint16_t draw_n = (LCD_WIDTH < 512u) ? (uint16_t)LCD_WIDTH : 512u;
    if (FPGA_ADC_BUF_SIZE <= draw_n)
        return 0;                                 /* no slack to slide */
    uint16_t max_start = (uint16_t)(FPGA_ADC_BUF_SIZE - draw_n);

    /* Horizontal position: the column the trigger point should land on. */
    int tx = ss->trig_x;
    if (tx < 8) tx = 8;
    if (tx > (int)draw_n - 8) tx = (int)draw_n - 8;

    /* 1. Hardware anchor (2026-09-22): a time-ordered record carries the
     *    hardware trigger at index 512, and the crossing nearest it IS the
     *    event that fired. CH1 only -- the level register was measured there.
     *    Tested on the trigger SOURCE, not the buffer address: `spi3 frame`
     *    passes a snapshot copy, and an address test made the bench check
     *    exercise the fallback while the screen used the anchor (v17). */
    if (ss->trigger.source != TRIG_SRC_CH2 && fpga_acq_record_time_ordered()) {
        int a = hw_trigger_anchor(ss, src_buf);
        if (a >= 0) {
            int start = a - tx;
            if (start < 0) start = 0;
            if (start > (int)max_start) start = (int)max_start;
            g_trig_x_actual = (int16_t)(a - start);
            g_trig_anchor = 2;
            return (uint16_t)start;
        }
    }

    /* SEAM GUARD (EXP-22, 2026-09-03): the acquisition record is NOT always
     * time-contiguous at its edges. Saved-frame analysis found ~9-14-sample
     * phase discontinuities clustered at indices 32..96 (a stale head —
     * residue roughly one read cadence old, the same defect family as the
     * "reads are off by one byte" finding) and 864..928. A trigger crossing
     * fabricated at such a seam locks the trace to an arbitrary phase — at
     * 500 Hz it showed as frames flipping 180 degrees, ~11-sample p95 jitter,
     * indistinguishable from free-run. Every frame whose seam fell OUTSIDE
     * the drawn window locked to <0.1 sample, so the algorithm is sound and
     * the guard just keeps it off the bad data: start the search at
     * SEAM_GUARD, which also keeps the window [off, off+draw_n] clear of the
     * late seams for any signal above ~35 Hz at the slow timebases. The
     * underlying acquisition defect is filed, not fixed, by this.
     * The number itself lives in scope_record.h so the spectrum views skip
     * the same head (2026-09-15). */
    const uint16_t SEAM_GUARD = SCOPE_RECORD_HEAD_SKIP;
    if (max_start <= SEAM_GUARD)
        return 0;

    /* Auto-level: base the threshold at the SIGNAL'S OWN midline, not a fixed
     * ADC 128. The capture is frequently not centred (e.g. mean 84, range
     * 34..136 on the bench), so a fixed 128 sits up near the peak where the
     * slope is shallow and the crossing jitters frame to frame — which reads on
     * screen as the trace dancing. The 50% level (min+max)/2 is the steep
     * mid-slope crossing and locks cleanly regardless of DC offset;
     * trigger.level then shifts it up/down from there (true-scale slope:
     * SCOPE_H px == 256 counts). Min/max over the guarded region only, so a
     * seam's glitch cannot skew the threshold either. */
    uint8_t mn = 255, mx = 0;
    for (uint16_t i = SEAM_GUARD; i < FPGA_ADC_BUF_SIZE; i++) {
        uint8_t s = src_buf[i];
        if (s < mn) mn = s;
        if (s > mx) mx = s;
    }
    if ((int)mx - (int)mn < 8)
        return 0;                                 /* ~flat: nothing to lock to */

    int thr = ((int)mn + (int)mx) / 2 + ((int)ss->trigger.level * 256) / SCOPE_H;
    if (thr < (int)mn + 1) thr = (int)mn + 1;     /* keep it inside the signal */
    if (thr > (int)mx - 1) thr = (int)mx - 1;

    /* 2. Soft anchor: the midline crossing, searched so that the window
     *    [crossing - tx, crossing - tx + draw_n) stays inside the record and
     *    clear of the guarded head. */
    int idx = scope_measure_find_trigger((const uint8_t *)src_buf + SEAM_GUARD + tx,
                                         (uint16_t)(max_start - SEAM_GUARD),
                                         (uint8_t)thr,
                                         ss->trigger.edge == TRIG_RISING, 3u);
    if (idx <= 0)
        return 0u;
    int a = idx + SEAM_GUARD + tx;
    g_trig_x_actual = (int16_t)tx;
    g_trig_anchor = 1;
    return (uint16_t)(a - tx);
}

int16_t scope_ui_trig_x_actual(void) { return g_trig_x_actual; }
uint8_t scope_ui_trig_anchor(void)   { return g_trig_anchor; }

/* Exported for bench validation (`spi3 frame`): the offset the renderer would
 * start the drawn window at for the CURRENT scope state. Exporting the real
 * function rather than letting the host re-implement it is deliberate — a
 * host replica passing while the on-screen algorithm fails is exactly the
 * class of stable-wrong-number this project keeps paying for. */
uint16_t scope_ui_soft_trigger_offset(const volatile uint8_t *src_buf)
{
    return scope_soft_trigger_offset(scope_state_get(), src_buf);
}

void draw_demo_waveform(uint32_t frame)
{
    const theme_t *th = theme_get();
    const scope_state_t *ss = scope_state_get();

    /* Forget last frame's vertical scales before anything is drawn. A band
     * that is not plotted this frame — no capture, channel off, or the demo
     * waveform below, whose amplitude is decorative — must leave the cursor
     * with NO transform, so it reports pixels instead of converting through a
     * scale that belongs to a trace no longer on the screen. */
    vband_clear();
    g_mask_ov_on = false;          /* re-armed by mask_overlay_begin() on live data */

    /* Freeze waveform when stopped — hold the last running frame */
    static uint32_t frozen_frame = 0;
    if (ss->running) {
        frozen_frame = frame;
    }
    uint32_t draw_frame = ss->running ? frame : frozen_frame;

    /*
     * If FPGA has delivered real ADC data, render from the sample buffers.
     * Each buffer holds 512 samples (normal mode) as unsigned 8-bit values
     * centered around 128 (after ADC offset calibration).
     * We map the 0-255 range into the waveform display area.
     */
    if (fpga_data_ready()) {
        /* Latch: once we've ever seen real ADC data, disable the
         * synthetic demo fallback permanently. */
        scope_mark_acquisition_ready();

        const volatile uint8_t *ch1_buf = fpga_get_ch1_buf();
        const volatile uint8_t *ch2_buf = fpga_get_ch2_buf();

        /* Re-triggering DISABLED — see note in demo waveform fallback.
         * TODO: re-enable once SPI3 protocol is confirmed working. */

        /* Auto-fit render. If both channels are live, split the scope area
         * into top (CH1) and bottom (CH2) bands so the traces don't overlap;
         * a single live channel gets the whole area. */
        bool c1 = ss->ch1.enabled && ch1_buf != NULL;
        bool c2 = ss->ch2.enabled && ch2_buf != NULL;

        /* Software trigger: find the phase on the trigger SOURCE channel and
         * shift both channels' render windows by the same offset, so the trace
         * stops free-running (dancing) while staying time-aligned. */
        const volatile uint8_t *trig_src =
            (ss->trigger.source == TRIG_SRC_CH2 && ch2_buf) ? ch2_buf :
            (ch1_buf ? ch1_buf : ch2_buf);
        uint16_t toff = scope_soft_trigger_offset(ss, trig_src);

        /* STOP with the record zoomed or panned (piece 6): the window path.
         * The trigger point is carried over to its column in the window (or
         * off the glass), and the mask overlay is not painted. */
        stopview_sync(ss, toff);
        if (!ssv_is_identity(&g_ssv)) {
            const int anchor = (g_trig_x_actual >= 0) ? (int)toff + (int)g_trig_x_actual : -1;
            g_trig_x_actual = (anchor >= 0) ? (int16_t)ssv_sample_to_col(&g_ssv, anchor) : -1;
            g_trig_anchor = 0u;
            g_mask_ov_on = false;
            g_mask_bounds_on = false;
            bool wx1 = ss->true_scale && scope_cal_true_scale_ok(1u, ss->ch1.vdiv_idx);
            bool wx2 = ss->true_scale && scope_cal_true_scale_ok(2u, ss->ch2.vdiv_idx);
            if (c1 && c2) {
                vband_note(0u, 1u, ss->ch1.vdiv_idx, SCOPE_TOP, SCOPE_MID_Y - 1,
                           draw_channel_window(ch1_buf, th->ch1, SCOPE_TOP, SCOPE_MID_Y - 1, wx1));
                vband_note(1u, 2u, ss->ch2.vdiv_idx, SCOPE_MID_Y + 1, SCOPE_PLOT_BOT,
                           draw_channel_window(ch2_buf, th->ch2, SCOPE_MID_Y + 1, SCOPE_BOT, wx2));
            } else if (c1) {
                vband_note(0u, 1u, ss->ch1.vdiv_idx, SCOPE_TOP, SCOPE_PLOT_BOT,
                           draw_channel_window(ch1_buf, th->ch1, SCOPE_TOP, SCOPE_BOT, wx1));
            } else if (c2) {
                vband_note(0u, 2u, ss->ch2.vdiv_idx, SCOPE_TOP, SCOPE_PLOT_BOT,
                           draw_channel_window(ch2_buf, th->ch2, SCOPE_TOP, SCOPE_BOT, wx2));
            }
            return;
        }

        mask_overlay_begin();
        const volatile uint8_t *b1 = (ch1_buf != NULL) ? ch1_buf + toff : NULL;
        const volatile uint8_t *b2 = (ch2_buf != NULL) ? ch2_buf + toff : NULL;

        /* True-scale only where the range has a real volts/div; a NONE range
         * always autofits (its grid has no volts meaning to honour). Default
         * ss->true_scale == false keeps every build on autofit unless toggled
         * from the shell. */
        bool fx1 = ss->true_scale && scope_cal_true_scale_ok(1u, ss->ch1.vdiv_idx);
        bool fx2 = ss->true_scale && scope_cal_true_scale_ok(2u, ss->ch2.vdiv_idx);

        /* Whatever transform each band ends up drawn with is recorded for the
         * cursor readout — see vband_note(). */
        if (c1 && c2) {
            vband_note(0u, 1u, ss->ch1.vdiv_idx, SCOPE_TOP, SCOPE_MID_Y - 1,
                       fx1 ? draw_channel_fixed(b1, th->ch1, SCOPE_TOP, SCOPE_MID_Y - 1, 128u, 0)
                           : draw_channel_autofit(b1, th->ch1, SCOPE_TOP, SCOPE_MID_Y - 1, 0));
            vband_note(1u, 2u, ss->ch2.vdiv_idx, SCOPE_MID_Y + 1, SCOPE_PLOT_BOT,
                       fx2 ? draw_channel_fixed(b2, th->ch2, SCOPE_MID_Y + 1, SCOPE_BOT, 128u, 1)
                           : draw_channel_autofit(b2, th->ch2, SCOPE_MID_Y + 1, SCOPE_BOT, 1));
        } else if (c1) {
            vband_note(0u, 1u, ss->ch1.vdiv_idx, SCOPE_TOP, SCOPE_PLOT_BOT,
                       fx1 ? draw_channel_fixed(b1, th->ch1, SCOPE_TOP, SCOPE_BOT, 128u, 0)
                           : draw_channel_autofit(b1, th->ch1, SCOPE_TOP, SCOPE_BOT, 0));
        } else if (c2) {
            vband_note(0u, 2u, ss->ch2.vdiv_idx, SCOPE_TOP, SCOPE_PLOT_BOT,
                       fx2 ? draw_channel_fixed(b2, th->ch2, SCOPE_TOP, SCOPE_BOT, 128u, 1)
                           : draw_channel_autofit(b2, th->ch2, SCOPE_TOP, SCOPE_BOT, 1));
        }
        return;
    }

    /* ── Fallback: synthetic demo waveform (no FPGA data yet) ──────
     *
     * Only rendered if acquisition has NEVER produced real data. Once
     * the latch flips, we leave the grid empty instead — otherwise a
     * transient FPGA stall would flash fake waveforms on top of a
     * stopped trace, which is worse than an empty screen. */
    if (scope_acquisition_ready()) {
        return;
    }

    /* SPI3 acquisition triggers are now fired from main.c display loop
     * with 500ms warmup delay and early-abort safety. See main.c and
     * fpga_acquisition_task() for the crash-protection logic. */

    /* Mark the trace as synthetic ON the trace. The badge legend says the
     * same thing at the bottom of the screen, but the waveform is what
     * catches the eye and it is the thing that is not real. */
    font_draw_string(4, SCOPE_TOP + 14, "DEMO", th->caution, th->caution,
                     &font_small);

    static const int8_t sin_lut[64] = {
         0, 10, 19, 29, 38, 47, 56, 63, 71, 77, 83, 88, 92, 96, 98, 99,
        100, 99, 98, 96, 92, 88, 83, 77, 71, 63, 56, 47, 38, 29, 19, 10,
         0,-10,-19,-29,-38,-47,-56,-63,-71,-77,-83,-88,-92,-96,-98,-99,
       -100,-99,-98,-96,-92,-88,-83,-77,-71,-63,-56,-47,-38,-29,-19,-10,
    };

    /* CH1: sine wave — scale based on vdiv index */
    if (ss->ch1.enabled) {
        int16_t ch1_center = SCOPE_MID_Y - ss->ch1.position;
        int16_t amplitude = 40 - (int16_t)(ss->ch1.vdiv_idx * 2);
        if (amplitude < 10) amplitude = 10;

        for (uint16_t x = 0; x < LCD_WIDTH; x++) {
            uint8_t idx = (uint8_t)((x * 4 + draw_frame) & 0x3F);
            int16_t y = ch1_center - (sin_lut[idx] * amplitude / 100);
            if (y >= SCOPE_TOP && y < SCOPE_PLOT_BOT) {
                lcd_set_pixel(x, (uint16_t)y, th->ch1);
                if (y + 1 < SCOPE_PLOT_BOT)
                    lcd_set_pixel(x, (uint16_t)(y + 1), th->ch1);
            }
        }
    }

    /* CH2: square wave */
    if (ss->ch2.enabled) {
        int16_t ch2_center = SCOPE_MID_Y + 50 - ss->ch2.position;

        for (uint16_t x = 0; x < LCD_WIDTH; x++) {
            uint8_t phase = (uint8_t)((x * 4 + draw_frame) & 0x3F);
            int16_t y = ch2_center + (phase < 32 ? -25 : 25);
            if (y >= SCOPE_TOP && y < SCOPE_PLOT_BOT)
                lcd_set_pixel(x, (uint16_t)y, th->ch2);

            /* Vertical edges */
            if (x > 0) {
                uint8_t prev = (uint8_t)(((x - 1) * 4 + draw_frame) & 0x3F);
                if ((prev < 32) != (phase < 32)) {
                    int16_t y1 = ch2_center - 25;
                    int16_t y2 = ch2_center + 25;
                    for (int16_t yy = y1; yy <= y2; yy++) {
                        if (yy >= SCOPE_TOP && yy < SCOPE_PLOT_BOT)
                            lcd_set_pixel(x, (uint16_t)yy, th->ch2);
                    }
                }
            }
        }
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Cursor measurement drawing
 * ═══════════════════════════════════════════════════════════════════ */

/* The cursor layer's inputs, read once per frame (scope_plot.h). */
static void cursor_px_ctx(const scope_state_t *ss, const theme_t *th, scope_cursor_px_t *c)
{
    c->mode       = (uint8_t)ss->cursor.mode;
    c->active     = (uint8_t)ss->cursor.active;
    c->v1_x       = ss->cursor.v1_x;
    c->v2_x       = ss->cursor.v2_x;
    c->h1_y       = ss->cursor.h1_y;
    c->h2_y       = ss->cursor.h2_y;
    c->c_active   = th->cursor;
    c->c_inactive = th->text_secondary;
    c->font       = &font_small;
}

/* Full-path cursor layer: the same per-pixel decision the compositor makes
 * (scope_cursor_px), plotted over what is already drawn. Lines and labels end
 * at SCOPE_PLOT_BOT - 1; they used to run to SCOPE_BOT, under the badges. */
static void draw_cursors(void)
{
    const scope_state_t *ss = scope_state_get();
    if (ss->cursor.mode == CURSOR_OFF) return;
    scope_cursor_px_t cur;
    cursor_px_ctx(ss, theme_get(), &cur);
    for (int x = 0; x < LCD_WIDTH; x++) {
        if (!scope_cursor_col(&cur, x)) continue;
        for (int y = SCOPE_TOP; y < SCOPE_PLOT_BOT; y++) {
            uint16_t c;
            if (scope_cursor_px(&cur, x, y, &c))
                lcd_set_pixel((uint16_t)x, (uint16_t)y, c);
        }
    }
}

/* Cursor readouts, drawn INTO the badge rows while cursors are on (layer 10
 * of draw_scope_screen picks either these or the measurement badges). They
 * used to sit at SCOPE_BOT-28 / -13, underneath the badges drawn after them,
 * i.e. invisible; the badge rows are the one band no layer paints over. The
 * mode tag is boxed while the cursors own the arrows (scope_state.h focus).
 *
 * Since 2026-10-05 (F1) they are computed first and painted IN PLACE (every
 * pixel of the two rows written once with its final colour, no blank), and
 * the live path repaints them only when the printed text moves: hashing the
 * strings, not the scale, because an autofit span jitters every frame while
 * the rounded readout mostly does not. */
typedef struct {
    char     dt[32], inv[32], dv[32], tag[16];
    uint16_t dv_x;          /* 4 (volts only) or 120 (both) */
    bool     boxed;
} cursor_readout_t;

static void cursor_readout_compute(const scope_state_t *ss, cursor_readout_t *r)
{
    const cursor_state_t *c = &ss->cursor;
    char buf[24];
    memset(r, 0, sizeof *r);
    r->dv_x = 4;

    /*
     * Delta readout.
     *
     * Nothing here converts anything itself. The pixel deltas are turned into
     * real units by scope_cursor.c, which reads the SAME measured tables the
     * status bar and the measurement badges read — scope_timebase.c for the
     * sample rate and scope_cal.c for the per-(channel,range) gain — and
     * refuses to name a unit when the table has no entry.
     *
     * What the axes are worth, and why each is exact:
     *
     *   horizontal — the plot draws buf[x] at column x, so dx pixels IS dx
     *                samples (asserted at the top of this file). Seconds need
     *                the reg-0x01 rate; without one the readout stays in
     *                samples.
     *   vertical   — pixels-per-count is whatever the renderer used for the
     *                band the cursors are in, recorded by vband_note() as it
     *                draws. It is NOT a constant: autofit, the default path,
     *                rescales from each record's own min/max. Volts then need
     *                the range's gain; without one the readout stays in
     *                counts, and without even a transform it stays in pixels.
     *
     * Until 2026-09-12 this read two floats in cursor_state_t that nothing
     * ever updated: 10 ms across the screen and 8 V down it, seeded once at
     * init. Every dt and dV the instrument had ever printed came from those
     * two numbers. They were zeroed in August, which made the readout honest
     * but left it disconnected from the tables that had just been measured.
     * The floats are gone; there is no second copy of either constant now.
     */
    if (c->mode == CURSOR_VERTICAL || c->mode == CURSOR_BOTH) {
        /* Columns -> record samples: 1:1 live; in STOP's zoomed view the
         * window's own scale (piece 6), so a zoomed dt is still exact. */
        const int32_t dx = ssv_dx_samples(&g_ssv, (int32_t)c->v2_x - (int32_t)c->v1_x);

        /* ss->timebase_idx IS the reg-0x01 code — the same field the status
         * bar labels and the Freq badge derive from, so the three cannot
         * disagree about what rate is in force. */
        scope_cursor_reading_t dt = scope_cursor_delta_t(ss->timebase_idx, dx);
        scope_cursor_format(&dt, buf, sizeof(buf));
        snprintf(r->dt, sizeof(r->dt), "dt=%s", buf);

        scope_cursor_reading_t f = scope_cursor_one_over_dt(ss->timebase_idx, dx);
        scope_cursor_format(&f, buf, sizeof(buf));
        snprintf(r->inv, sizeof(r->inv), "1/dt=%s", buf);
    }

    if (c->mode == CURSOR_HORIZONTAL || c->mode == CURSOR_BOTH) {
        /* Second cursor minus first, the same convention dt uses (v2 - v1).
         * Screen y grows downward while volts grow upward, so H2 minus H1 in
         * volts is h1_y minus h2_y in pixels. */
        const int32_t dy = (int32_t)c->h1_y - (int32_t)c->h2_y;

        /*
         * Only a band that contains BOTH cursors can convert this. In split
         * (two-channel) mode each band has its own autofit scale, so a delta
         * spanning the two is not a voltage in either channel — it falls back
         * to pixels rather than picking one scale and hoping.
         */
        scope_cursor_vmap_t vm = { 0.0f, 0u, 0u };
        for (uint8_t i = 0u; i < 2u; i++) {
            const vband_t *b = &g_vband[i];
            if (!b->on) continue;
            if ((int16_t)c->h1_y < b->y_top || (int16_t)c->h1_y > b->y_bot) continue;
            if ((int16_t)c->h2_y < b->y_top || (int16_t)c->h2_y > b->y_bot) continue;
            vm.counts_per_pixel = b->counts_per_pixel;
            vm.channel          = b->channel;
            vm.range_idx        = b->range_idx;
            break;
        }

        scope_cursor_reading_t dv = scope_cursor_delta_v(&vm, dy);
        scope_cursor_format(&dv, buf, sizeof(buf));

        /* Name the channel when the number is a voltage: with two channels on
         * two ranges, "dV=1.20V" alone does not say which frontend measured
         * it. */
        if (dv.unit == SCOPE_CURSOR_UNIT_VOLTS)
            snprintf(r->dv, sizeof(r->dv), "dV%u=%s", vm.channel, buf);
        else
            snprintf(r->dv, sizeof(r->dv), "dV=%s", buf);
        r->dv_x = (c->mode == CURSOR_BOTH) ? 120u : 4u;
    }

    /* Cursor mode and the cursor the arrows move ("CUR:TV H1"), boxed while
     * the cursors own the arrows — the same marker the bottom bar uses. */
    static const char *const sel_names[] = { "V1", "V2", "H1", "H2" };
    const char *mode_str;
    switch (c->mode) {
    case CURSOR_VERTICAL:    mode_str = "CUR:T"; break;
    case CURSOR_HORIZONTAL:  mode_str = "CUR:V"; break;
    case CURSOR_BOTH:        mode_str = "CUR:TV"; break;
    default:                 mode_str = ""; break;
    }
    snprintf(r->tag, sizeof(r->tag), "%s %s", mode_str,
             (c->active <= CURSOR_SEL_H2) ? sel_names[c->active] : "?");
    r->boxed = (ss->focus == SCOPE_FOCUS_CURSOR);
}

static uint32_t cursor_readout_hash(const cursor_readout_t *r)
{
    uint32_t h = 2166136261u;
    const uint8_t *p = (const uint8_t *)r;
    for (size_t i = 0; i < sizeof *r; i++) { h ^= p[i]; h *= 16777619u; }
    return h;
}

/* What the live path last painted (0 = nothing, repaint on the next call). */
static uint32_t s_readout_hash;

static void cursor_readout_paint(const cursor_readout_t *r, const theme_t *th)
{
    const uint16_t bg = th->background, fg = th->cursor;
    const uint16_t box = th->accent, box_fg = th->accent_text;
    const uint16_t y2 = BADGE_ROW2_Y, y1 = BADGE_ROW_Y;
    const uint16_t rows_end = (uint16_t)(BADGE_ROW_Y + BADGE_H);
    _Static_assert(BADGE_ROW2_Y + 1 + 12 <= BADGE_ROW_Y + 1,
                   "the two readout text lines must not overlap");

    /* The rows between and around the two text lines hold nothing. */
    lcd_fill_rect(0, y2, LCD_WIDTH, 1, bg);
    lcd_fill_rect(0, (uint16_t)(y2 + 13), LCD_WIDTH, (uint16_t)(y1 + 1 - (y2 + 13)), bg);
    lcd_fill_rect(0, (uint16_t)(y1 + 13), LCD_WIDTH, (uint16_t)(rows_end - (y1 + 13)), bg);

    /* Row 2: dt at x=4, dV at dv_x (or alone at 4). */
    lcd_fill_rect(0, (uint16_t)(y2 + 1), 4, 12, bg);
    if (r->dv[0] != '\0' && r->dv_x == 4u) {
        (void)text_inplace(4, (uint16_t)(y2 + 1), r->dv, fg, bg, &font_small, LCD_WIDTH);
    } else {
        uint16_t end = r->dv[0] ? r->dv_x : (uint16_t)LCD_WIDTH;
        (void)text_inplace(4, (uint16_t)(y2 + 1), r->dt, fg, bg, &font_small, end);
        if (r->dv[0])
            (void)text_inplace(r->dv_x, (uint16_t)(y2 + 1), r->dv, fg, bg, &font_small, LCD_WIDTH);
    }

    /* Row 1: 1/dt at x=4, the mode tag right-aligned (boxed when it owns the
     * arrows: the box is the tag's background, so no fill-then-text). */
    const uint16_t w  = font_string_width(r->tag, &font_small);
    const uint16_t tx = (uint16_t)(LCD_WIDTH - w - 8);
    lcd_fill_rect(0, (uint16_t)(y1 + 1), 4, 12, bg);
    (void)text_inplace(4, (uint16_t)(y1 + 1), r->inv, fg, bg, &font_small, tx);
    if (r->boxed) {
        /* The shared ownership box (accent + accent_text). */
        lcd_fill_rect(tx, y1, (uint16_t)(w + 6), 1, box);
        lcd_fill_rect(tx, (uint16_t)(y1 + 13), (uint16_t)(w + 6), 1, box);
        lcd_fill_rect(tx, (uint16_t)(y1 + 1), 3, 12, box);
        (void)text_inplace((uint16_t)(tx + 3), (uint16_t)(y1 + 1), r->tag, box_fg, box,
                           &font_small, (uint16_t)(tx + w + 6));
        lcd_fill_rect((uint16_t)(tx + w + 6), (uint16_t)(y1 + 1),
                      (uint16_t)(LCD_WIDTH - (tx + w + 6)), 12, bg);
    } else {
        lcd_fill_rect(tx, (uint16_t)(y1 + 1), 3, 12, bg);
        (void)text_inplace((uint16_t)(tx + 3), (uint16_t)(y1 + 1), r->tag, fg, bg,
                           &font_small, LCD_WIDTH);
    }
}

/* Full path: always paint. */
static void draw_cursor_readouts(void)
{
    const scope_state_t *ss = scope_state_get();
    if (ss->cursor.mode == CURSOR_OFF) return;
    cursor_readout_t r;
    cursor_readout_compute(ss, &r);
    cursor_readout_paint(&r, theme_get());
    s_readout_hash = cursor_readout_hash(&r) | 1u;
}

/* ═══════════════════════════════════════════════════════════════════
 * Persistence overlay
 * ═══════════════════════════════════════════════════════════════════ */

/* The persistence and math overlays below feed SYNTHETIC waveforms (a sine,
 * a sine x square), not the capture. They are drawn only while there is no
 * live capture — i.e. over the DEMO trace — and carry a DEMO tag there (UX
 * proposal sections 0 and 7). Over a live trace they were a fake signal
 * pasted onto a real one, untagged, flashing for one frame after each button
 * press (the live compositor draws neither). The menu refuses switching them
 * on while capture runs (menu_tree.c) and says why; a math setting restored
 * from flash stays set but is not drawn, and its row's note says so. */
static bool demo_overlays_allowed(void)
{
    return !scope_acquisition_ready();
}

static void draw_persistence_overlay(uint32_t frame)
{
    if (!persist_enabled || !demo_overlays_allowed()) return;
    /* The pool may have gone to another tenant since it was switched on (a
     * spectrum view's FFT, say): re-claim it rather than draw nothing. */
    if (!persist_is_initialized()) {
        persist_init();
        persist_set_mode(PERSIST_MEDIUM);
    }

    /* Feed demo waveform y-values into persistence buffer */
    static const int8_t sin_lut_p[64] = {
         0, 10, 19, 29, 38, 47, 56, 63, 71, 77, 83, 88, 92, 96, 98, 99,
        100, 99, 98, 96, 92, 88, 83, 77, 71, 63, 56, 47, 38, 29, 19, 10,
         0,-10,-19,-29,-38,-47,-56,-63,-71,-77,-83,-88,-92,-96,-98,-99,
       -100,-99,-98,-96,-92,-88,-83,-77,-71,-63,-56,-47,-38,-29,-19,-10,
    };

    uint16_t y_vals[PERSIST_WIDTH];
    uint16_t y_center = SCOPE_H / 2;
    for (uint16_t px = 0; px < PERSIST_WIDTH; px++) {
        uint8_t idx = (uint8_t)((px * 4 + frame) & 0x3F);
        int16_t yv = (int16_t)(y_center - (sin_lut_p[idx] * 40 / 100));
        if (yv < 0) yv = 0;
        if (yv >= PERSIST_HEIGHT) yv = PERSIST_HEIGHT - 1;
        y_vals[px] = (uint16_t)yv;
    }
    persist_add_trace(y_vals, 0);
    persist_decay();

    const uint8_t *buf = persist_get_buffer();
    if (!buf) return;

    for (uint16_t y = 0; y < PERSIST_HEIGHT && y + SCOPE_TOP < SCOPE_PLOT_BOT; y++) {
        for (uint16_t x = 0; x < PERSIST_WIDTH; x++) {
            uint8_t intensity = buf[y * PERSIST_WIDTH + x];
            if (intensity > 0) {
                uint16_t color = persist_intensity_to_color_ch1(intensity);
                if (color != 0x0000)
                    lcd_set_pixel(x, y + SCOPE_TOP, color);
            }
        }
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Math channel overlay
 * ═══════════════════════════════════════════════════════════════════ */

static void draw_math_waveform(uint32_t frame)
{
    if (!math_enabled || !demo_overlays_allowed()) return;

    const theme_t *th = theme_get();

    static const int8_t sin_lut_m[64] = {
         0, 10, 19, 29, 38, 47, 56, 63, 71, 77, 83, 88, 92, 96, 98, 99,
        100, 99, 98, 96, 92, 88, 83, 77, 71, 63, 56, 47, 38, 29, 19, 10,
         0,-10,-19,-29,-38,-47,-56,-63,-71,-77,-83,-88,-92,-96,-98,-99,
       -100,-99,-98,-96,-92,-88,-83,-77,-71,-63,-56,-47,-38,-29,-19,-10,
    };

    int16_t ch_a[LCD_WIDTH], ch_b[LCD_WIDTH], result[LCD_WIDTH];
    for (uint16_t x = 0; x < LCD_WIDTH; x++) {
        uint8_t idx = (uint8_t)((x * 4 + frame) & 0x3F);
        ch_a[x] = (int16_t)(sin_lut_m[idx] * 40);
        uint8_t phase = (uint8_t)((x * 4 + frame) & 0x3F);
        ch_b[x] = (int16_t)(phase < 32 ? -2500 : 2500);
    }

    math_config_t cfg;
    cfg.operation = (math_op_t)math_op;
    cfg.scale = 1.0f;
    math_channel_compute(ch_a, ch_b, result, LCD_WIDTH, &cfg);

    uint16_t y_center = SCOPE_MID_Y;
    for (uint16_t x = 0; x < LCD_WIDTH; x++) {
        int16_t y = (int16_t)(y_center - result[x] / 100);
        if (y >= SCOPE_TOP && y < SCOPE_PLOT_BOT)
            lcd_set_pixel(x, (uint16_t)y, th->warning);
    }

    const char *name = math_channel_name((math_op_t)math_op);
    font_draw_string(130, SCOPE_TOP, "MATH:", th->warning, th->warning, &font_small);
    font_draw_string(170, SCOPE_TOP, name, th->warning, th->warning, &font_small);
    /* Computed from a synthetic A and B, not from CH1/CH2. */
    ui_draw_demo_tag((uint16_t)(170 + font_string_width(name, &font_small) + 40), SCOPE_TOP);
}

/* The persistence layer is drawn under the grid, so its DEMO tag is drawn
 * here, on top, under the trigger-status badge (top right). */
static void draw_persistence_tag(const theme_t *th)
{
    if (!persist_enabled || !demo_overlays_allowed()) return;
    const uint16_t y = SCOPE_TOP + 18;
    ui_draw_demo_tag(LCD_WIDTH - 2, y);
    font_draw_string_right((uint16_t)(LCD_WIDTH - 2 - font_string_width("DEMO", &font_small) - 10),
                           y, "Persist", th->caution, th->background, &font_small);
}

/* ═══════════════════════════════════════════════════════════════════
 * Main scope screen compositor
 * ═══════════════════════════════════════════════════════════════════ */

/* ═══════════════════════════════════════════════════════════════════
 * SPI3 Debug Overlay
 * Shows raw acquisition status for diagnosing scope data pipeline.
 * Off by default. Enable with -DSCOPE_DEBUG_OVERLAY at build time.
 * ═══════════════════════════════════════════════════════════════════ */

#ifdef SCOPE_DEBUG_OVERLAY

/* SCOPE_DBG_Y is defined with the layout constants at the top of this file,
 * because the badge rows must be positioned relative to it. */
#define SCOPE_DBG_H   58

/*
 * GPIO pin scanner — REMOVED 2026-08-13.
 *
 * It accumulated per-port "this pin has toggled since boot" masks
 * (gpio_toggle_a..e) every frame, and NOTHING read them: the overlay line
 * that printed them was replaced during the config-entry experiments, and
 * the two derived counters (pb3/pb4_toggle_count) were assigned and never
 * used, which is why they showed up as unused statics in the build. An
 * instrument with no readout is not an instrument; this file has enough
 * history of numbers that could not mean what they appeared to mean.
 *
 * It is in git if it is ever wanted again: `git log -S gpio_toggle_a --
 * firmware/src/ui/scope_ui.c` (added in 5b7437a, last read before 134fa83).
 * Note the in-context MISO finder it once carried was already deleted in
 * 2026-04-06 because it drove SPI3 from the display task and corrupted the
 * acquisition task's transfers.
 */

/* Set by draw_scope_screen (whose full-area clear wipes 180-224) so the strip
 * background is refilled exactly when needed; the live incremental path never
 * dirties it, so per-frame text updates go straight over their own opaque
 * cells with no blank state — that blank-then-text sequence at frame rate was
 * half of the visible full-screen flashing. */
static uint8_t scope_dbg_strip_dirty = 1;

/* Pad to a fixed width so opaque redraw erases a previously-longer line
 * (counters shrink after a reset; P0 flips H/L width-stable but SS does not). */
static void dbg_pad(char *s, unsigned cap, unsigned width)
{
    unsigned l = 0;
    while (s[l] != '\0') l++;
    while (l < width && l + 1 < cap) s[l++] = ' ';
    s[l] = '\0';
}

static void draw_scope_debug(const theme_t *th)
{
    /* Dark background strip */
#if (defined(FPGA_PIN_SWEEP_BUILD) && FPGA_PIN_SWEEP_BUILD) || \
    (defined(FPGA_CFG_TRACE_BUILD) && FPGA_CFG_TRACE_BUILD) || \
    (defined(FPGA_IDCODE_PROBE) && FPGA_IDCODE_PROBE)
    /* Variant overlays draw variable-length content — keep the full refill. */
    lcd_fill_rect(0, SCOPE_DBG_Y, LCD_WIDTH, SCOPE_DBG_H, th->panel_bg);
#else
    if (scope_dbg_strip_dirty) {
        lcd_fill_rect(0, SCOPE_DBG_Y, LCD_WIDTH, SCOPE_DBG_H, th->panel_bg);
        scope_dbg_strip_dirty = 0;
    }
#endif

    char buf[64];

#if defined(FPGA_PIN_SWEEP_BUILD) && FPGA_PIN_SWEEP_BUILD
    /* ── RECONFIG_N pin sweep results ───────────────────────────────────────
     * Press SAVE in scope mode to run it. Read HIT first: it is the only line
     * that can say "we found something".
     *   HIT:-- H:0 AF:0  -> every candidate pulsed, nothing moved the STATUS
     *                       register. No MCU-owned pin stock drives is RECONFIG_N.
     *   HIT:PCn          -> that pin changed the status after CONFIG_ENABLE.
     *   AF non-zero      -> that many candidates failed the IDCODE anchor and
     *                       were DISCARDED, not counted as hits. Worth a look
     *                       anyway: a pin that CLOSES the config port would also
     *                       land here (Exp L behaviour). */
    {
        const char *st = (fpga.sweep_state == 0) ? "IDLE" :
                         (fpga.sweep_state == 1) ? "RUN"  : "DONE";
        snprintf(buf, sizeof(buf), "SWEEP:%s %u/%u", st,
                 (unsigned)fpga.sweep_tested, (unsigned)fpga.sweep_total);
        font_draw_string(2, SCOPE_DBG_Y + 2, buf, th->success, th->panel_bg, &font_small);

        snprintf(buf, sizeof(buf), "BASE:%08lX",
                 (unsigned long)fpga.sweep_baseline);
        font_draw_string(2, SCOPE_DBG_Y + 15, buf, th->ch2, th->panel_bg, &font_small);

        /* PH distinguishes two very different findings, which Exp O's single
         * snapshot could not tell apart:
         *   P = the PULSE ALONE moved the status — the pin triggered something
         *       on its own, which is what a real RECONFIG_N does (reload from NV).
         *   C = the status only moved after CONFIG_ENABLE — the pulse made 0x15
         *       land, i.e. it unlocked config entry. This is the jackpot. */
        const char *ph = (fpga.sweep_hit_phase == 1) ? "P" :
                         (fpga.sweep_hit_phase == 2) ? "C" : "-";
        snprintf(buf, sizeof(buf), "HIT:%s/%s %08lX",
                 fpga_sweep_pin_name(fpga.sweep_first_hit), ph,
                 (unsigned long)fpga.sweep_hit_status);
        font_draw_string(2, SCOPE_DBG_Y + 28, buf, th->ch1, th->panel_bg, &font_small);

        snprintf(buf, sizeof(buf), "H:%u AF:%u  press SAVE",
                 (unsigned)fpga.sweep_hits, (unsigned)fpga.sweep_anchor_fail);
        font_draw_string(2, SCOPE_DBG_Y + 41, buf, th->cursor, th->panel_bg, &font_small);
    }
    return;
#endif

#if defined(FPGA_CFG_TRACE_BUILD) && FPGA_CFG_TRACE_BUILD
    /* ── Step-resolved anchored status trace ────────────────────────────────
     * Six checkpoints through the config sequence, each anchored on the IDCODE.
     * Checked in this order before drawing any conclusion:
     *
     *   A: line     the anchor at each checkpoint. '0' = IDCODE found aligned,
     *               'x' = anchor FAILED and that Tn is NOT a measurement. An 'x'
     *               appearing partway through is itself the finding: the config
     *               port closed at that step (Exp L behaviour).
     *   T0..T5      anchor-corrected STATUS. FFFFFFFF means "not measured".
     *
     * All six identical => the part ignores every config command while still
     * answering reads. Any step where it MOVES is where the sequence first has
     * an effect, and is where to aim next. */
    {
        snprintf(buf, sizeof(buf), "T0:%08lX T1:%08lX",
                 (unsigned long)fpga.cfg_trace[0], (unsigned long)fpga.cfg_trace[1]);
        font_draw_string(2, SCOPE_DBG_Y + 2, buf, th->success, th->panel_bg, &font_small);

        snprintf(buf, sizeof(buf), "T2:%08lX T3:%08lX",
                 (unsigned long)fpga.cfg_trace[2], (unsigned long)fpga.cfg_trace[3]);
        font_draw_string(2, SCOPE_DBG_Y + 15, buf, th->ch2, th->panel_bg, &font_small);

        snprintf(buf, sizeof(buf), "T4:%08lX T5:%08lX",
                 (unsigned long)fpga.cfg_trace[4], (unsigned long)fpga.cfg_trace[5]);
        font_draw_string(2, SCOPE_DBG_Y + 28, buf, th->ch1, th->panel_bg, &font_small);

        char a[FPGA_CFG_TRACE_N + 1];
        for (unsigned i = 0; i < FPGA_CFG_TRACE_N; i++) {
            int8_t o = fpga.cfg_trace_anchor[i];
            a[i] = (o < 0) ? 'x' : (char)('0' + (o % 10));
        }
        a[FPGA_CFG_TRACE_N] = '\0';
        /* MV = the count of checkpoints whose status differs from T0. 0 means the
         * register never moved anywhere in the sequence. */
        unsigned moved = 0;
        for (unsigned i = 1; i < FPGA_CFG_TRACE_N; i++)
            if (fpga.cfg_trace[i] != fpga.cfg_trace[0]) moved++;
        snprintf(buf, sizeof(buf), "A:%s MV:%u H2:%c", a, moved,
                 fpga.h2_upload_done ? 'Y' : 'N');
        font_draw_string(2, SCOPE_DBG_Y + 41, buf, th->cursor, th->panel_bg, &font_small);
    }
    return;
#endif

#if defined(FPGA_IDCODE_PROBE) && FPGA_IDCODE_PROBE
    /* ── Experiment J overlay: the anchored opcode-discrimination probe ──────
     * Replaces the normal overlay entirely for this build. Four opcodes read at
     * /256 on a pristine bus before the prelude, 8 bytes each.
     *
     * READ IT LIKE THIS:
     *   ID / NP identical, and each showing a repeated 4-byte group
     *     => the FPGA free-runs a fixed pattern and ignores MOSI. Confirms the
     *        2026-06-13 conclusion on a valid measurement for the first time;
     *        SSPI cannot reach the config engine and JTAG is the route.
     *   ID differs from NP, ID@ >= 0
     *     => the FPGA DOES decode SSPI opcodes. The "not in config-receive mode"
     *        conclusion collapses and the config-entry search reopens.
     *   ID@ >= 0 but not 0
     *     => IDCODE present but phase-shifted by that many bits; the reply is
     *        real and our sampling alignment is off (see Exp I).
     */
    {
        const volatile uint8_t *p;

        p = fpga.probe_idcode;
        snprintf(buf, sizeof(buf), "ID:%02X%02X%02X%02X %02X%02X%02X%02X",
                 p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
        font_draw_string(2, SCOPE_DBG_Y + 2, buf, th->success, th->panel_bg, &font_small);

        p = fpga.probe_noop;
        snprintf(buf, sizeof(buf), "NP:%02X%02X%02X%02X %02X%02X%02X%02X",
                 p[0], p[1], p[2], p[3], p[4], p[5], p[6], p[7]);
        font_draw_string(2, SCOPE_DBG_Y + 15, buf, th->ch2, th->panel_bg, &font_small);

        snprintf(buf, sizeof(buf), "ST:%02X%02X%02X%02X US:%02X%02X%02X%02X",
                 fpga.probe_status[0], fpga.probe_status[1],
                 fpga.probe_status[2], fpga.probe_status[3],
                 fpga.probe_user[0], fpga.probe_user[1],
                 fpga.probe_user[2], fpga.probe_user[3]);
        font_draw_string(2, SCOPE_DBG_Y + 28, buf, th->ch1, th->panel_bg, &font_small);

        /* ID@ = bit offset where 0x0120681B was found, -1 = absent.
         * SM  = 0x11 and 0x00 returned identical bytes (Y => no opcode decode).
         * RP  = the 0x11 reply repeats every 4 bytes (Y => free-running pattern).
         * PO@ = same IDCODE search on the 0x11 read taken AFTER CONFIG_ENABLE.
         * CL@ = same again AFTER the full upload and the 0x3A close. Per Exp L a
         *       configured part stops answering 0x11, so CL@ >= 0 means the config
         *       port never closed => we are definitively NOT configured. */
        snprintf(buf, sizeof(buf), "ID@%d SM:%c RP:%c PO@%d CL@%d",
                 (int)fpga.probe_id_bit,
                 fpga.probe_all_same ? 'Y' : 'N',
                 fpga.probe_repeats  ? 'Y' : 'N',
                 (int)fpga.probe_id_bit_post,
                 (int)fpga.probe_id_bit_close);
        font_draw_string(2, SCOPE_DBG_Y + 41, buf, th->cursor, th->panel_bg, &font_small);
    }
    return;
#endif

    /* Line 1 (green): transport counters from the real FPGA path */
    /* Line 1 (green): post-upload scope-engine config readback.
     * SS = fpga.scope_status[] from the 0x03 status read — stock capture
     * returns 00 01 42 2E. CL = 0x3A close status — stock returns F8.
     * R  = first 4 raw CH1 bytes (pre-cal), to see if samples vary at all. */
    snprintf(buf, sizeof(buf), "SS:%02X%02X%02X%02X CL:%02X R:%02X%02X%02X%02X",
             fpga.scope_status[0], fpga.scope_status[1],
             fpga.scope_status[2], fpga.scope_status[3],
             fpga.h2_close_status,
             fpga.diag_ch1_raw[0], fpga.diag_ch1_raw[1],
             fpga.diag_ch1_raw[2], fpga.diag_ch1_raw[3]);
    dbg_pad(buf, sizeof(buf), 38);
    font_draw_string(2, SCOPE_DBG_Y + 2, buf,
                     th->success, th->panel_bg, &font_small);  /* success */

    /* Line 2 (cyan): acquisition state and critical control pins */
    snprintf(buf, sizeof(buf), "OK:%u TO:%u 1:%02X P0:%c P6:%c B:%c",
             (unsigned)fpga.spi3_ok_count,
             (unsigned)fpga.spi3_total_timeouts,
             fpga.spi3_first_byte,
             (GPIOC->idt & (1 << 0)) ? 'H' : 'L',
             (GPIOC->odt & (1 << 6)) ? 'H' : 'L',
             (GPIOB->odt & (1 << 11)) ? 'H' : 'L');
    dbg_pad(buf, sizeof(buf), 38);
    font_draw_string(2, SCOPE_DBG_Y + 15, buf,
                     th->ch2, th->panel_bg, &font_small);  /* ch2 */

    /* Line 3 (yellow): Init handshake responses + raw PB4 state
     * G1[0-3] = sync+0x05+pad, G2[4-6] = 0x12+pad, G3[7-10] = 0x15+pad+0x3B
     * PB4: raw GPIO read of the MISO pin (1=HIGH/floating, 0=driven LOW) */
    /* L/H = min/max across the whole CH1 acquisition buffer. If L==H the
     * samples are a stuck constant (analog/trigger problem); if they spread,
     * real signal is arriving and the fault is downstream in rendering. */
    {
        const volatile uint8_t *cb = fpga_get_ch1_buf();
        uint8_t lo = 0xFF, hi = 0x00;
        for (uint32_t i = 0; i < FPGA_ADC_BUF_SIZE; i++) {
            uint8_t v = cb[i];
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
        /* CFG = Gowin STATUS_REGISTER (opcode 0x41) read right after the 0x3A
         * close — the authoritative "did the upload take?" verdict. Read at a
         * forced /256 since 2026-07-28; every earlier value was clocked at /2
         * and slipped one bit (the persistent 80 01 C8 10 is 0x00039020 read
         * one bit early — see fpga.c [6b]).
         *
         * D = DONE_FINAL (bit 13) — 1 means configuration completed. This, not
         *     SYSTEM_EDIT_MODE, is the success signal (Exp H showed stock reads
         *     the same 0x00039020 at the config-enable instant that we do, so
         *     ED cannot discriminate).
         * E = the error nibble, bits 3..0 = TIMEOUT | ID_VERIFY_FAILED |
         *     BAD_COMMAND | CRC_ERROR. Non-zero means bytes DID reach the config
         *     engine and were rejected → a content/transport bug, localizable.
         *     Zero with D=0 means the engine never received anything at all. */
        uint32_t sr = ((uint32_t)fpga.cfg_status_reg[0] << 24) |
                      ((uint32_t)fpga.cfg_status_reg[1] << 16) |
                      ((uint32_t)fpga.cfg_status_reg[2] << 8)  |
                      ((uint32_t)fpga.cfg_status_reg[3]);
        /* A = the post-0x3A IDCODE anchor: the bit offset at which 0x0120681B was
         *     found in the read taken immediately before CFG, at the same clock.
         *     A>=0  -> CFG was read on a validated path AND the config port is
         *             still open, i.e. we are definitively NOT configured.
         *     A=-1  -> either the port closed (Exp L: what a successfully
         *             configured part does) or the bus is dead. CFG is then
         *             UNTRUSTWORTHY on its own — corroborate with a live trace. */
        snprintf(buf, sizeof(buf), "CFG:%08lX D%u E%X A%d L%u H%u",
                 (unsigned long)sr,
                 (unsigned)((sr >> 13) & 1u),
                 (unsigned)(sr & 0x0Fu),
                 (int)fpga.probe_id_bit_close,
                 (unsigned)lo, (unsigned)hi);
    }
    dbg_pad(buf, sizeof(buf), 38);
    font_draw_string(2, SCOPE_DBG_Y + 28, buf,
                     th->ch1, th->panel_bg, &font_small);  /* ch1 */

    /* Line 4 (magenta): SPI3 CTRL1 + the EDIT_MODE probe + H2 upload flag.
     * S1 = SPI3 CTRL1 as latched during the config frame. Bits[5:3] are BR, so
     *      0347 = /2 (stock, Exp F fidelity build) and 037F = /256. This is the
     *      on-device proof of which clock the config frame actually ran at.
     * ED = STATUS_REGISTER (0x41) read at /256 immediately after 0x15.
     *      SYSTEM_EDIT_MODE is bit 7 of the ASSEMBLED 32-bit word, i.e. bit 7 of
     *      ED[3] — NOT bit 7 of ED[0], as this comment and scripts/swd_fpga_status.sh
     *      both said until 2026-07-28. (Same verdict either way for 0x00039020:
     *      ED[3]=0x20, bit 7 clear. But the test was reading bit 31.)
     *      Exp H demoted this from "the wall" to a non-discriminator: stock reads
     *      the same 0x00039020 here and still configures. Compare CFG's D flag.
     * Dropped S2/ST here — CTRL2 and STS were static (0003 / 0002) across every
     * run so far, and ED is the number this experiment turns on.
     * H2T means bytes streamed, not recovered FPGA acceptance. */
    snprintf(buf, sizeof(buf), "S1:%04X ED:%02X%02X%02X%02X H2T:%c",
             (uint16_t)fpga.diag_spi_ctrl1,
             fpga.edit_mode_status[0], fpga.edit_mode_status[1],
             fpga.edit_mode_status[2], fpga.edit_mode_status[3],
             fpga.h2_upload_done ? 'Y' : 'N');
    dbg_pad(buf, sizeof(buf), 38);
    font_draw_string(2, SCOPE_DBG_Y + 41, buf,
                     th->cursor, th->panel_bg, &font_small);  /* cursor */
}

#endif /* SCOPE_DEBUG_OVERLAY */

/* ═══════════════════════════════════════════════════════════════════
 * X-Y (Lissajous) view — CH1 drives X, CH2 drives Y
 *
 * Plots the two ADC buffers against each other instead of against time:
 * op04 (CH1) -> horizontal, op05 (CH2) -> vertical. The buffers come from
 * one synchronised acquisition and were bench-confirmed time-aligned
 * (~20 deg phase spread, EXP-21 2026-08-21), so (ch1[i], ch2[i]) is a
 * single instant and a Lissajous figure renders coherently.
 *
 * CH2's readout is a dead buffer until its vertical-offset reference
 * (TMR13 CH1 PWM-DAC on PA6) is armed — the same thing `trig2 raw` does
 * from the shell — so this view arms it once on first entry. Square plot
 * area (side = SCOPE_H) so frequency ratios are not distorted.
 *
 * Reads the volatile buffers directly (no tear-check copy): a frame the
 * acq task is mid-updating just displaces a few points, cosmetically
 * negligible here. Consecutive samples are connected so the locus reads as
 * a continuous trace, the way an analog scope draws X-Y.
 * ═══════════════════════════════════════════════════════════════════ */

/* Bresenham segment written into the persistence buffer (buffer coords). */
static void xy_line_persist(int x0, int y0, int x1, int y1)
{
    int dx = x1 - x0, dy = y1 - y0;
    int sx = dx < 0 ? -1 : 1, sy = dy < 0 ? -1 : 1;
    if (dx < 0) dx = -dx;
    if (dy < 0) dy = -dy;
    int err = (dx > dy ? dx : -dy) / 2, e2;
    for (;;) {
        persist_add_point((uint16_t)x0, (uint16_t)y0);
        if (x0 == x1 && y0 == y1) break;
        e2 = err;
        if (e2 > -dx) { err -= dy; x0 += sx; }
        if (e2 <  dy) { err += dx; y0 += sy; }
    }
}

void draw_xy_screen(void)
{
    const theme_t *th = theme_get();
    const uint16_t side = SCOPE_H;                 /* square side, 206 px */
    const uint16_t x0   = (LCD_WIDTH - side) / 2;  /* centred: 57 */
    const uint16_t y0   = SCOPE_TOP;               /* 18 */
    const uint16_t cx   = x0 + side / 2;
    const uint16_t cy   = y0 + side / 2;

    /* One-time bring-up: offset DACs (CH1 DAC1 + CH2 TMR13/PA6). */
    static bool xy_init = false;
    static int  xy_dac1 = 2048, xy_dac2 = 2048;
    if (!xy_init) {
        scope_trigger_dac_init();
        scope_trigger_ch2_init();
        scope_trigger_dac_raw((uint16_t)xy_dac1);
        scope_trigger_ch2_raw((uint16_t)xy_dac2);
        xy_init = true;
    }
    /* EVERY frame: the shared persistence buffer, borrowed here for the
     * phosphor trail. It used to be claimed once, inside the block above, and
     * Menu > Display > Persistence Off (persist_deinit) or any other tenant of
     * the pool could take it away afterwards — the next persist_decay() then
     * cleared 65,920 bytes from address 0. persistence.c now refuses to touch
     * a buffer it does not own; this re-claims it so the trail comes back. */
    if (!persist_is_initialized()) {
        persist_init();
        persist_set_mode(PERSIST_LOW);             /* short phosphor tail */
        persist_clear();
    }

    /* Margins + title: background repaint of the strips either side of the
     * square (also wipes a prior view on entry). The square is streamed from
     * the persistence buffer below and never blanks, so there is no flash. */
    lcd_fill_rect(0, SCOPE_TOP, x0, SCOPE_H, th->background);
    lcd_fill_rect((uint16_t)(x0 + side), SCOPE_TOP,
                  (uint16_t)(LCD_WIDTH - (x0 + side)), SCOPE_H, th->background);
    font_draw_string(4, SCOPE_TOP + 2, "X-Y", th->text_secondary,
                     th->background, &font_small);

    const volatile uint8_t *xb = fpga_get_ch1_buf();
    const volatile uint8_t *yb = fpga_get_ch2_buf();
    bool have = fpga_data_ready() && xb != NULL && yb != NULL
                && persist_is_initialized();

    /* Snapshot buffers live on the FreeRTOS heap, not in .bss: these 2 KB
     * put the guest-flavour links over the RAM ceiling (make guest stopped
     * linking at 352 B over on main alone, before fw_loader's buffers even
     * joined it — #29). Allocated once, on first X-Y frame with data, and
     * kept; on this heap (32 KB, ~14 KB measured free) the failure path is
     * decorative, but it fails to "no snapshot", never to a null deref. */
    static uint8_t *xy_xs, *xy_ys;
    if (have && (xy_xs == NULL || xy_ys == NULL)) {
        if (xy_xs == NULL) xy_xs = pvPortMalloc(FPGA_ADC_BUF_SIZE);
        if (xy_ys == NULL) xy_ys = pvPortMalloc(FPGA_ADC_BUF_SIZE);
        if (xy_xs == NULL || xy_ys == NULL) have = false;
    }

    persist_decay();                     /* fade the whole buffer once per frame */

    if (have) {
        /* Coherent snapshot (odd generation = acq commit in progress). */
        uint8_t *const xs = xy_xs;
        uint8_t *const ys = xy_ys;
        for (int t = 0; t < 4; t++) {
            uint32_t g0 = fpga_acq_frame_generation();
            memcpy(xs, (const void *)xb, FPGA_ADC_BUF_SIZE);
            memcpy(ys, (const void *)yb, FPGA_ADC_BUF_SIZE);
            if ((g0 & 1u) == 0u && fpga_acq_frame_generation() == g0)
                break;
        }

        uint8_t xmin = 255, xmax = 0, ymin = 255, ymax = 0;
        for (uint16_t i = 0; i < FPGA_ADC_BUF_SIZE; i++) {
            if (xs[i] < xmin) xmin = xs[i];
            if (xs[i] > xmax) xmax = xs[i];
            if (ys[i] < ymin) ymin = ys[i];
            if (ys[i] > ymax) ymax = ys[i];
        }
        const int xmid_raw = (xmin + xmax) / 2;
        const int ymid_raw = (ymin + ymax) / 2;
        int rng_raw = (xmax - xmin) > (ymax - ymin) ? (xmax - xmin) : (ymax - ymin);
        if (rng_raw < 4) rng_raw = 4;

        /* Smoothed auto-scale: rounded EMA (alpha 1/8) of centre and span. */
        static int xmid = 128, ymid = 128, rng = 64;
        static bool seeded = false;
        if (!seeded) { xmid = xmid_raw; ymid = ymid_raw; rng = rng_raw; seeded = true; }
        else {
            xmid += ((xmid_raw - xmid) + (xmid_raw >= xmid ? 4 : -4)) / 8;
            ymid += ((ymid_raw - ymid) + (ymid_raw >= ymid ? 4 : -4)) / 8;
            rng  += ((rng_raw  - rng ) + (rng_raw  >= rng  ? 4 : -4)) / 8;
        }
        if (rng < 4) rng = 4;

        /* Auto-centre servo on the offset DACs (baseline -> ADC mid-scale). */
        int e1 = 128 - xmid_raw, e2 = 128 - ymid_raw;
        if (e1 > 4 || e1 < -4) {
            xy_dac1 += e1 * 5;
            if (xy_dac1 < 0) xy_dac1 = 0; else if (xy_dac1 > 4095) xy_dac1 = 4095;
            scope_trigger_dac_raw((uint16_t)xy_dac1);
        }
        if (e2 > 4 || e2 < -4) {
            xy_dac2 += e2 * 5;
            if (xy_dac2 < 0) xy_dac2 = 0; else if (xy_dac2 > 4095) xy_dac2 = 4095;
            scope_trigger_ch2_raw((uint16_t)xy_dac2);
        }

        /* Plot into the persistence buffer, buffer coords (x 0..319,
         * y 0..PERSIST_HEIGHT-1 = screen y - SCOPE_TOP). Y inverted. */
        const int half  = side / 2 - 6;
        const int chord = side / 3;
        const int xl = (int)x0, xh = (int)x0 + (int)side - 1;
        const int yl = 0,       yh = (int)side - 1;
        const int cyb = (int)cy - (int)SCOPE_TOP;
        int pbx = 0, pby = 0;
        for (uint16_t i = 0; i < FPGA_ADC_BUF_SIZE; i++) {
            int bx = (int)cx + ((int)xs[i] - xmid) * half * 2 / rng;
            int by = cyb - ((int)ys[i] - ymid) * half * 2 / rng;
            if (bx < xl) bx = xl; else if (bx > xh) bx = xh;
            if (by < yl) by = yl; else if (by > yh) by = yh;
            if (i > 0) {
                int adx = bx > pbx ? bx - pbx : pbx - bx;
                int ady = by > pby ? by - pby : pby - by;
                if (adx < chord && ady < chord)
                    xy_line_persist(pbx, pby, bx, by);
                else
                    persist_add_point((uint16_t)bx, (uint16_t)by);
            } else {
                persist_add_point((uint16_t)bx, (uint16_t)by);
            }
            pbx = bx; pby = by;
        }
    }

    /* Stream the square from the persistence buffer, compositing the centre
     * axes. Empty pixels -> background, so faded points erase cleanly and the
     * square is repainted with no blank phase (no flash). */
    const uint8_t *pb = persist_get_buffer();
    uint16_t xy_row[SCOPE_H];            /* stack, not BSS — one row of the square */
    const int cxr = (int)cx - (int)x0;      /* centre col within the square */
    const int cyr = (int)cy - (int)y0;      /* centre row within the square */
    for (int ry = 0; ry < (int)side; ry++) {
        for (int rx = 0; rx < (int)side; rx++) {
            uint8_t inten = pb ? pb[ry * PERSIST_WIDTH + (int)x0 + rx] : 0;
            uint16_t c;
            if (inten)
                c = persist_intensity_to_color_ch1(inten);
            else if (rx == cxr || ry == cyr)
                c = th->grid;
            else
                c = th->background;
            xy_row[rx] = c;
        }
        lcd_set_window(x0, (uint16_t)(y0 + ry), side, 1);
        lcd_write_pixels(xy_row, side);
    }

    if (!have)
        font_draw_string_center(LCD_WIDTH / 2, SCOPE_MID_Y, "X-Y: no signal",
                                th->warning, th->background, &font_small);
}

void draw_scope_screen(uint32_t frame)
{
    const theme_t *th = theme_get();
    const scope_state_t *ss = scope_state_get();

    /* Clear the VISIBLE plot only (F2/F1, 2026-10-05). Rows SCOPE_PLOT_BOT..
     * belong to the badge / cursor-readout painters (layer 10 fills its own
     * rows) and from SCOPE_BAR_TOP to the bottom bar (draw_info_bar, after
     * this returns). Clearing them here blanked the badges and the state line
     * for the length of every repaint, and a USB dump caught that blank.
     * Nothing below draws a plot pixel at or past SCOPE_PLOT_BOT. Debug
     * overlay builds keep the full clear: their strip sits in those rows. */
#ifdef SCOPE_DEBUG_OVERLAY
    lcd_fill_rect(0, SCOPE_TOP, LCD_WIDTH, SCOPE_H, th->background);
#else
    lcd_fill_rect(0, SCOPE_TOP, LCD_WIDTH, SCOPE_PLOT_BOT - SCOPE_TOP, th->background);
#endif

    /* Layer 1: Persistence overlay (under everything) */
    draw_persistence_overlay(frame);

    /* Layer 2: Grid */
    draw_scope_grid();

    /* Layer 3: Ground reference markers */
    draw_ground_markers(ss, th);

    /* Layer 4: Trigger level indicator */
    draw_trigger_indicator(ss, th, trigger_marker_y_full(ss));

    /* Layer 5: Waveform */
    draw_demo_waveform(frame);

    /* Mask strip at the bottom of the live band (the compositor paints the
     * same rows), only when draw_demo_waveform() armed the overlay. */
    draw_mask_strip(th, BADGE_ROW2_Y);

    /* Decoded frames over the bottom of the plot, STOP only (piece 21). */
    draw_decode_overlay(ss, th);

    /* STOP: where the shown window sits in the 1024-sample record (piece 6),
     * a 2-px bar on the plot's top rows -- dim track, the window bright.
     * Under the trigger-position triangle, which is drawn next. */
    if (!ss->running && g_ssv.active) {
        uint16_t bx0, bx1;
        ssv_position_bar(&g_ssv, &bx0, &bx1);
        lcd_fill_rect(0, SCOPE_TOP, LCD_WIDTH, 2, th->grid);
        lcd_fill_rect(bx0, SCOPE_TOP, (uint16_t)(bx1 - bx0), 2, th->highlight);
    }

    /* Trigger-position marker: a small down-pointing triangle at the top of
     * the scope area over the column where the trigger point actually landed
     * (not where it was asked to land -- the fallback may not honour it). */
    if (g_trig_x_actual >= 0) {
        for (int r = 0; r < 4; r++)
            for (int dx = -(3 - r); dx <= 3 - r; dx++) {
                int x = g_trig_x_actual + dx;
                if (x >= 0 && x < LCD_WIDTH)
                    lcd_set_pixel((uint16_t)x, (uint16_t)(SCOPE_TOP + r), th->trigger);
            }
    }

    /* Layer 6: Math channel overlay (DEMO; no live capture only) */
    draw_math_waveform(frame);
    draw_persistence_tag(th);

    /* Layer 7: Cursor lines */
    draw_cursors();

    /* Layer 8: Trigger status badge */
    draw_trigger_status(ss, th);

    /* Layer 9: Run/Stop */
    draw_run_stop(ss, th);

    /* Layer 10: the badge rows carry the cursor readouts while cursors are
     * on, the measurement badges otherwise. */
    if (!scope_row2_is_badges((uint8_t)ss->cursor.mode))
        draw_cursor_readouts();
    else
        draw_measurement_badges(ss, th);

    /* Layer 11: Quick-change popup (on top of everything) */
    draw_popup(th);

    /* Active channel indicator (top-left) */
    const char *ch_label = (active_channel == 0) ? "CH1" : "CH2";
    uint16_t ch_color = (active_channel == 0) ? th->ch1 : th->ch2;
    font_draw_string(4, SCOPE_TOP + 2, ch_label, ch_color, ch_color, &font_small);

#ifndef EMULATOR_BUILD
    /* SPI3 acquisition diagnostic — small text overlay top-center.
     * Shows probing status so we can see FPGA data flow without serial. */
    {
        char spi3_buf[24];
        uint16_t spi3_color;
        if (fpga.spi3_ok_count > 0) {
            snprintf(spi3_buf, sizeof(spi3_buf), "SPI3:OK %u",
                     (unsigned)fpga.spi3_ok_count);
            spi3_color = th->success;
        } else if (fpga.spi3_total_timeouts > 0) {
            snprintf(spi3_buf, sizeof(spi3_buf), "SPI3:-- %u [%02X]",
                     (unsigned)fpga.spi3_total_timeouts,
                     fpga.spi3_first_byte);
            spi3_color = th->warning;
        } else if (fpga.initialized) {
            snprintf(spi3_buf, sizeof(spi3_buf), "SPI3:wait");
            spi3_color = th->text_secondary;
        } else {
            snprintf(spi3_buf, sizeof(spi3_buf), "SPI3:off");
            spi3_color = th->text_secondary;
        }
        font_draw_string(40, SCOPE_TOP + 2, spi3_buf,
                         spi3_color, th->background, &font_small);
    }
#endif

#ifdef SCOPE_DEBUG_OVERLAY
    /* Layer 12: SPI3 debug overlay (bottom of screen) */
    scope_dbg_strip_dirty = 1;   /* the :1050-style full clear wiped 180-224 */
    draw_scope_debug(th);
#endif
}

/* ═══════════════════════════════════════════════════════════════════
 * Live incremental frame (2026-08-12 rendering pass)
 *
 * Flicker-free trace update for the real-data path: repaints the waveform
 * band column-by-column, compositing each pixel's FINAL color (trace over
 * trigger line over crosshair over grid over background) into one streamed
 * window write per column — the screen never holds a blank state, unlike
 * draw_scope_screen's clear-then-redraw, which is the visible flash. Grid
 * pixels are re-plotted arithmetically (there is no framebuffer to restore
 * from; pattern mirrors draw_scope_grid exactly). Cost: one lcd_set_window
 * (~13 us) per column + streamed pixel writes ≈ 6-8 ms per frame — 20 fps
 * capable, vs the full path's blank-flash at any rate.
 *
 * Cursors (lines and labels) and the true-scale off-band chevrons ARE
 * composited here, per pixel (scope_plot.h), since 2026-10-05 (F1): cursor
 * mode used to force the full clear-and-repaint at 5 Hz. The popup is a hole
 * this path steps around. Ground markers, the trigger arrow and the top-row
 * labels are not drawn here; button DCMDs that change them repaint fully.
 * The badge rows below the band are main.c's scope_ui_live_furniture().
 * ═══════════════════════════════════════════════════════════════════ */
void draw_scope_live_frame(void)
{
    const theme_t *th = theme_get();
    const scope_state_t *ss = scope_state_get();
    const volatile uint8_t *b1 = fpga_get_ch1_buf();
    const volatile uint8_t *b2 = fpga_get_ch2_buf();

    if (!b1 || !b2) return;

    /* Software trigger — THIS is the per-frame live path, so this is where the
     * free-run "dancing" actually happens. Shift both channels' render window
     * to the trigger source's crossing, using the same helper and offset as the
     * full path (draw_demo_waveform) so the two renderers stay in phase. Both
     * channels shift by the same amount to stay time-aligned. */
    {
        const volatile uint8_t *trig_src =
            (ss->trigger.source == TRIG_SRC_CH2) ? b2 : b1;
        uint16_t toff = scope_soft_trigger_offset(ss, trig_src);
        b1 += toff;
        b2 += toff;
    }
    mask_overlay_begin();          /* per-column mask colours, see draw_mask_strip */

    /* The live band stops where fixed furniture begins: the debug strip
     * (debug builds) or the measurement badge rows. Those regions repaint
     * themselves; streaming over them would z-fight at frame rate. */
    /* Always the badge rows: they are the topmost fixed furniture in BOTH
     * configurations. In overlay builds the badges now sit ABOVE the debug
     * strip (see BADGE_ROW_Y), so stopping at SCOPE_DBG_Y — as this did until
     * 2026-08-14 — streamed the waveform straight over them at frame rate.
     * That was the second occlusion bug in a row here: first the debug strip
     * painted over the badges, then moving the badges up put them inside the
     * live band. Anchor to the badges and both cases are covered. */
    const uint16_t band_bot = BADGE_ROW2_Y;
    const uint16_t band_h = band_bot - SCOPE_TOP;
    (void)band_h;


    /* Autofit exactly as the full path does, including its band split, so a
     * change of renderer never moves the trace. The bands are passed with
     * their geometric bottom (SCOPE_BOT); scope_plot.h fits autofit to the
     * visible rows (y_bot clamped to SCOPE_PLOT_BOT == band_bot) and clips
     * true scale there, the same for both renderers. Until 2026-10-05 the
     * autofit was anchored at SCOPE_BOT, so its lowest 40 rows sat behind the
     * badges and this path cut the trace at band_bot without a word (F2).
     *
     * The channel position offset is deliberately NOT applied. The full path
     * ignores it, and against an autoscaled trace it has no meaning — keeping
     * it here is what let the two paths disagree in the first place. */
    const bool en1 = ss->ch1.enabled;
    const bool en2 = ss->ch2.enabled;

    autofit_t a1 = AUTOFIT_OFF;
    autofit_t a2 = AUTOFIT_OFF;
    /* True scale exactly where the full path uses it (draw_demo_waveform):
     * only on ranges scope_cal calls usable; a NONE range always autofits. */
    const bool fx1 = ss->true_scale && scope_cal_true_scale_ok(1u, ss->ch1.vdiv_idx);
    const bool fx2 = ss->true_scale && scope_cal_true_scale_ok(2u, ss->ch2.vdiv_idx);
    if (en1 && en2) {
        if (fx1) autofit_fixed_prep(&a1, SCOPE_TOP, SCOPE_MID_Y - 1, 128u);
        else     autofit_prep(&a1, b1, SCOPE_TOP, SCOPE_MID_Y - 1, 0);
        if (fx2) autofit_fixed_prep(&a2, SCOPE_MID_Y + 1, SCOPE_BOT, 128u);
        else     autofit_prep(&a2, b2, SCOPE_MID_Y + 1, SCOPE_BOT, 1);
    } else if (en1) {
        if (fx1) autofit_fixed_prep(&a1, SCOPE_TOP, SCOPE_BOT, 128u);
        else     autofit_prep(&a1, b1, SCOPE_TOP, SCOPE_BOT, 0);
    } else if (en2) {
        if (fx2) autofit_fixed_prep(&a2, SCOPE_TOP, SCOPE_BOT, 128u);
        else     autofit_prep(&a2, b2, SCOPE_TOP, SCOPE_BOT, 1);
    }

    /* The scale each band was drawn with, for the cursor dV readout -- the
     * same slots and bands draw_demo_waveform() notes. Until 2026-10-05 only
     * the full path noted them, which is one reason cursors forced it: on
     * this path dV would have read pixels, or a stale frame's scale. */
    vband_clear();
    if (en1 && en2) {
        vband_note(0u, 1u, ss->ch1.vdiv_idx, SCOPE_TOP, SCOPE_MID_Y - 1, autofit_counts_per_pixel(&a1));
        vband_note(1u, 2u, ss->ch2.vdiv_idx, SCOPE_MID_Y + 1, SCOPE_PLOT_BOT, autofit_counts_per_pixel(&a2));
    } else if (en1) {
        vband_note(0u, 1u, ss->ch1.vdiv_idx, SCOPE_TOP, SCOPE_PLOT_BOT, autofit_counts_per_pixel(&a1));
    } else if (en2) {
        vband_note(0u, 2u, ss->ch2.vdiv_idx, SCOPE_TOP, SCOPE_PLOT_BOT, autofit_counts_per_pixel(&a2));
    }

    /* True scale: which way each trace leaves the visible band (chevrons). */
    const uint8_t ob1 = record_offband(&a1, b1);
    const uint8_t ob2 = record_offband(&a2, b2);

    /* Cursors (F1): a term of the per-pixel decision, not a layer on top, so
     * cursor mode no longer needs the clear-and-repaint path. */
    scope_cursor_px_t cur;
    cursor_px_ctx(ss, th, &cur);

    /* Trigger dotted line, placed exactly as the full path places it: on the
     * trigger source's autofit, at the record code where the hardware fires. */
    int16_t trig_y = trigger_marker_y(ss, (ss->trigger.source == TRIG_SRC_CH2) ? &a2 : &a1);
    if (trig_y < SCOPE_TOP + 2) trig_y = SCOPE_TOP + 2;
    if (trig_y > TRIG_MARK_BOT) trig_y = TRIG_MARK_BOT;   /* as the full path */
    const uint16_t trig_step = (ss->focus == SCOPE_FOCUS_TRIGGER) ? 1u : 3u;   /* dot mask */

    int16_t p1 = 0, p2 = 0;  /* previous column's y — vertical continuity */

    /* Popup hole, clamped into the band so a future move of either rectangle
     * cannot produce an inverted or out-of-band window. */
    bool     hole     = (popup_frames > 0);
    uint16_t hole_top = POPUP_Y;
    uint16_t hole_bot = POPUP_Y + POPUP_H;
    if (hole_top < SCOPE_TOP) hole_top = SCOPE_TOP;
    if (hole_bot > band_bot)  hole_bot = band_bot;
    if (hole_top >= hole_bot) hole = false;

    for (uint16_t x = 0; x < LCD_WIDTH; x++) {
        /* One transform, shared with the full path — see autofit_prep. */
        int16_t y1 = a1.on ? autofit_y(&a1, b1[x]) : (int16_t)SCOPE_MID_Y;
        int16_t y2 = a2.on ? autofit_y(&a2, b2[x]) : (int16_t)SCOPE_MID_Y;

        /* 2-px dot plus a span to the previous sample, so steep edges draw
         * as connected verticals instead of the full path's dotted gaps. */
        int16_t lo1 = y1, hi1 = y1 + 1, lo2 = y2, hi2 = y2 + 1;
        if (x > 0) {
            if (p1 < lo1) lo1 = p1;
            if (p1 > hi1) hi1 = p1;
            if (p2 < lo2) lo2 = p2;
            if (p2 > hi2) hi2 = p2;
        }
        p1 = y1;
        p2 = y2;

        /* Mask overlay for this column: the strip colour and whether either
         * trace is painted as outside the mask. */
        bool     mdot = false;
        uint16_t mstrip = mask_strip_color((int)x, th, &mdot);
        uint16_t tc1 = mask_px_fail(0, (int)x) ? th->warning : th->ch1;
        uint16_t tc2 = mask_px_fail(1, (int)x) ? th->warning : th->ch2;
        /* Mask bounds (dotted, every other column), through each band's own
         * autofit -- the one transform, as everywhere else. -1 = none. */
        int16_t bl1 = -1, bh1 = -1, bl2 = -1, bh2 = -1;
        if (g_mask_bounds_on && MASK_BOUND_DOT(x)) {
            uint8_t lo, hi;
            if (a1.on && scope_mask_bound_at(0, (int)x, g_trig_x_actual, &lo, &hi)) {
                bl1 = autofit_y(&a1, lo); bh1 = autofit_y(&a1, hi);
            }
            if (a2.on && scope_mask_bound_at(1, (int)x, g_trig_x_actual, &lo, &hi)) {
                bl2 = autofit_y(&a2, lo); bh2 = autofit_y(&a2, hi);
            }
        }

        /* The popup is a HOLE in the live band, not a layer: its glyphs are
         * the one thing this compositor cannot recompute per pixel, so the
         * column is emitted as up to two segments that step around the box.
         * When the countdown ends the hole closes and the very next live
         * frame paints the band back over it — no full repaint at either
         * end, which is the whole point of the change. */
        uint16_t seg_top[2], seg_bot[2];
        uint8_t  nseg = 1;
        seg_top[0] = SCOPE_TOP;
        seg_bot[0] = band_bot;
        if (hole && x >= POPUP_X && x < POPUP_X + POPUP_W) {
            seg_bot[0] = hole_top;
            seg_top[1] = hole_bot;
            seg_bot[1] = band_bot;
            nseg = 2;
        }

        const bool ccol = scope_cursor_col(&cur, (int)x);
        const bool ocol = (x < SCOPE_OFFBAND_W) && (ob1 | ob2);

        for (uint8_t sg = 0; sg < nseg; sg++) {
        if (seg_bot[sg] <= seg_top[sg]) continue;
        lcd_set_window(x, seg_top[sg], 1, (uint16_t)(seg_bot[sg] - seg_top[sg]));
        for (uint16_t y = seg_top[sg]; y < seg_bot[sg]; y++) {
            uint16_t c;
            /* Z-order matches the full path: cursors (layer 7) over the
             * trigger-position marker and the traces; CH2 painted after CH1
             * there, so CH2 wins here; trace over trigger line over grid. */
            int mr = (int)y - (int)SCOPE_TOP;          /* trigger-position marker */
            int mdx = (int)x - (int)g_trig_x_actual; if (mdx < 0) mdx = -mdx;
            if (ccol && scope_cursor_px(&cur, (int)x, (int)y, &c))
                ;   /* c set */
            else if (g_trig_x_actual >= 0 && mr >= 0 && mr < 4 && mdx <= 3 - mr)
                c = th->trigger;
            else if (ocol && scope_plot_offband_px(&a2, ob2, (int)x, (int)y))
                c = th->ch2;
            else if (ocol && scope_plot_offband_px(&a1, ob1, (int)x, (int)y))
                c = th->ch1;
            else if (mstrip && y >= band_bot - MASK_STRIP_H &&
                     (!mdot || ((x + y) & 1u) == 0u))
                c = mstrip;
            else if (a2.on && (int16_t)y >= lo2 && (int16_t)y <= hi2)
                c = tc2;
            else if (a1.on && (int16_t)y >= lo1 && (int16_t)y <= hi1)
                c = tc1;
            else if ((int16_t)y == bl1 || (int16_t)y == bh1 ||
                     (int16_t)y == bl2 || (int16_t)y == bh2)
                c = th->text_secondary;
            else if ((int16_t)y == trig_y && (x & trig_step) == 0 && x < LCD_WIDTH - 6)
                c = th->trigger;
            else if (y == SCOPE_MID_Y || x == LCD_WIDTH / 2)
                c = th->grid_center;
            else if (((x & 31u) == 0 && (y & 1u) == 0) ||
                     (((y - SCOPE_TOP) % 26u) == 0 && (x & 1u) == 0))
                c = th->grid;
            else
                c = th->background;
            lcd_write_data(c);
        }
        }
    }

    /* ⚠ Measurement badges are NOT refreshed here — REVERTED 2026-08-14.
     * DO NOT CALL draw_measurement_badges() FROM THIS FUNCTION.
     *
     * Calling draw_measurement_badges() from this function KILLED ACQUISITION
     * on the bench: OK: reached exactly 20 and stopped, TO: climbed forever,
     * and it survived two full FPGA power cycles and a pinhole reset.
     * Reproduced on BOTH guest-persist and guest-coldtrace, so it was not the
     * settings-persistence work. Before the edit, OK: ran past 191,000.
     *
     * Why: the measurement passes read 1024 samples from BOTH channel buffers,
     * three times each, from the DISPLAY task — at the capture rate, while the
     * acquisition task was writing those same buffers over SPI3.
     *
     * What changed since (2026-10-05, UX piece 11, live badges): the badges are
     * refreshed from main.c's incremental branch (scope_ui_live_furniture),
     * NOT from here, and at most every SCOPE_LIVE_BADGE_FRAMES ticks (5 Hz):
     *   - since 2026-08-20 (audit P0.2) fpga.c stages each capture and commits
     *     it in a ~10 us window bracketed by the frame generation, so a reader
     *     no longer shares the SPI3 destination with the writer;
     *   - the full path has run exactly these passes at up to 5 Hz whenever
     *     cursors were on (gate arm 4, SCOPE_FULL_MIN_FRAMES) and on every key
     *     since then, so 5 Hz is the rate the bench has already lived with.
     * Not measured on hardware for the live cadence itself: the bench check
     * is OK: still climbing with badges live for minutes (report, 2026-10-05). */

#ifdef SCOPE_DEBUG_OVERLAY
    /* Keep the counters moving; opaque fixed-width lines, no strip refill. */
    draw_scope_debug(th);
#endif
}

/*
 * The badge rows on the incremental path (F1 + piece 11): one dispatcher, so
 * the rows have one painter at a time. Cursors on: the cursor readouts,
 * repainted only when their printed text changes. Cursors off: the
 * measurement badges, when main.c says their cadence is due. Called after
 * draw_scope_live_frame(), which has just noted the bands' scales. Returns
 * whether the badges were painted (main.c restarts the cadence).
 */
bool scope_ui_live_furniture(bool badges_due)
{
    const scope_state_t *ss = scope_state_get();
    const theme_t *th = theme_get();
    if (!scope_row2_is_badges((uint8_t)ss->cursor.mode)) {
        cursor_readout_t r;
        cursor_readout_compute(ss, &r);
        const uint32_t h = cursor_readout_hash(&r) | 1u;
        if (h != s_readout_hash) {
            cursor_readout_paint(&r, th);
            s_readout_hash = h;
        }
        return false;
    }
    s_readout_hash = 0u;          /* the readouts' next appearance repaints */
    if (!badges_due) return false;
    draw_measurement_badges(ss, th);
    return true;
}

/* The popup in the spectrum, split, waterfall and X-Y views (UX §7: popups
 * in every view). scope_render() returns before draw_scope_screen() for them,
 * so a popup raised there was never drawn -- and, since only draw_popup()
 * counts it down, never expired either: main.c forces a full repaint every
 * tick while a popup is up and the compositor is unavailable, so the view
 * repainted at 20 Hz for good. Each of those views repaints its whole band
 * every frame, which erases the box once the countdown ends. */
void scope_ui_draw_view_popup(void)
{
    draw_popup(theme_get());
}

/* ═══════════════════════════════════════════════════════════════════
 * FFT views (unchanged — reference scope_state for consistency)
 * ═══════════════════════════════════════════════════════════════════ */

#ifdef FEATURE_FFT

/* ── Display reference auto-ranging ─────────────────────────────────
 *
 * fft_process() reports magnitude in dB relative to ONE ADC COUNT
 * (20*log10(|X| * 2/N), |X| in counts) — not dBFS. A full-scale signal
 * therefore peaks near 20*log10(32767) = 90 dB, and the configured default
 * ref_level_db = 0.0 puts the top of the display ~90 dB BELOW the signal:
 * every populated bin clamps to normalized = 0, i.e. the top colour of the
 * ramp. Measured on the host with the same synthetic 1 kHz square the UI
 * feeds itself (scratch probe, 2026-08-13): peak = 84.4 dB, and 318 of the
 * 320 waterfall columns land in the RED band. That is the "hot red field
 * with thin nulls" seen on the bench the same day.
 *
 * Fix: track the observed peak instead of hard-coding a magic 90. The
 * reference follows frame_max + headroom, moving up immediately (so a
 * growing signal never clips against the top) and easing down slowly
 * through a dead band (so a jittering peak does not make the colours
 * breathe). cfg->ref_level_db is preserved as a USER TRIM applied on top,
 * which keeps fft_adjust_ref_level() meaningful.
 *
 * Known limit, stated rather than hidden: this ranges off the peak only. A
 * spectrum with no dynamic range (broadband noise and nothing else) has its
 * mean within ~10-15 dB of its peak and will still render as a flat, fairly
 * hot field. That is a true statement about such a signal; distinguishing it
 * would need a floor estimator as well, which is not warranted until real
 * captured data (rather than the synthetic square below) drives this view.
 */
#define FFT_REF_HEADROOM_DB   6.0f   /* keep the peak just below the top    */
#define FFT_REF_DEAD_BAND_DB  3.0f   /* ignore downward wobble below this   */
#define FFT_REF_DECAY         0.10f  /* per-frame fraction on the way down  */

static float fft_ref_tracked = 0.0f;
static bool  fft_ref_primed  = false;

/* ── Where the spectrum views get their samples ──────────────────────
 *
 * Until 2026-08-13 every FFT view — spectrum, split and waterfall — called
 * test_signal_generate() unconditionally and analysed a synthetic 1 kHz
 * square. Cold-boot capture started working that same day and none of them
 * lit up, because none of them was ever connected to the ADC. Worse, the
 * views did not say so: a user could not tell the spectrum of their probe
 * from the spectrum of a constant compiled into the firmware.
 *
 * Since then: the live CH1 record if there is one, and the view is LABELLED
 * with what it got. Same gate as the trace (fpga_data_ready()), same
 * tear-check as the measurement badges (frame generation counter).
 *
 * 2026-09-15 (FFT-live S1):
 *  - The record's invalid head is skipped (SCOPE_RECORD_HEAD_SKIP, the
 *    trace's SEAM_GUARD): 896 samples of static body go into the transform,
 *    windowed over the record rather than over the transform length
 *    (fft.c FFT_WINDOW_AT).
 *  - The frequency axis is REAL on measured timebase codes: the rate comes
 *    from scope_timebase_sample_rate() for the code in force, and is
 *    refused (0 -> bins, "--") when the code is unmeasured OR when the
 *    display's code and the FPGA's reg-0x01 code disagree — the same rule
 *    `fpga scope freq` applies. A confident wrong number is the failure
 *    mode this project keeps finding; "--" is not.
 *  - In the live-capture builds (FPGA_WARM_HANDOFF_TEST) the synthetic
 *    source is compiled OUT: with no capture yet the views say so and draw
 *    nothing, so the demo signal is unreachable there by construction
 *    (spec S1). Plain `guest` and `emu` keep the demo, labelled DEMO.
 */
typedef enum {
    FFT_SRC_NONE = 0,   /* live build, no capture yet: nothing to analyse */
    FFT_SRC_DEMO,       /* synthetic 1 kHz square at FFT_DEMO_SAMPLE_RATE_HZ */
    FFT_SRC_LIVE        /* CH1 acquisition record, head skipped */
} fft_src_t;

#define FFT_DEMO_SAMPLE_RATE_HZ  44100.0f

#if defined(FPGA_WARM_HANDOFF_TEST) && FPGA_WARM_HANDOFF_TEST
#define FFT_DEMO_REACHABLE 0
#else
#define FFT_DEMO_REACHABLE 1
#endif

/* Sample rate the live spectrum may claim, 0 when it may not. */
static float fft_live_rate_in_force(void)
{
    const scope_state_t *ss = scope_state_get();
    if (fpga_acq_rate_idx_get() != ss->timebase_idx)
        return 0.0f;                         /* display and hardware disagree */
    return scope_timebase_sample_rate(ss->timebase_idx);
}

static fft_src_t fft_prepare_input(int16_t *sbuf, uint16_t *n_out,
                                   float *fs_out)
{
    const volatile uint8_t *b = fpga_get_ch1_buf();
    *n_out = 0;
    *fs_out = 0.0f;

    if (fpga_data_ready() && b != NULL) {
        uint16_t n = 0;
        for (int attempt = 0; attempt < 3; attempt++) {
            uint32_t g0 = fpga_acq_frame_generation();
            n = fft_live_prepare((const uint8_t *)b, FPGA_ADC_BUF_SIZE,
                                 sbuf, FFT_SIZE);
            if ((g0 & 1u) == 0u && fpga_acq_frame_generation() == g0)
                break;
        }
        *fs_out = fft_live_rate_in_force();
        fft_set_sample_rate(*fs_out);
        *n_out = n;
        return FFT_SRC_LIVE;
    }

#if FFT_DEMO_REACHABLE
    fft_set_sample_rate(FFT_DEMO_SAMPLE_RATE_HZ);
    test_signal_generate(TEST_SIG_SQUARE, sbuf,
                         FFT_SIZE, FFT_DEMO_SAMPLE_RATE_HZ,
                         1000.0f, 0.0f, 0.8f);
    *fs_out = FFT_DEMO_SAMPLE_RATE_HZ;
    *n_out = FFT_SIZE;
    return FFT_SRC_DEMO;
#else
    return FFT_SRC_NONE;
#endif
}

/* Frequency-axis end labels for the visible bin span: hertz on a measured
 * code, "--" otherwise. Drawn along the bottom edge of the region. */
static void draw_fft_axis_labels(uint16_t y_bot, float fs,
                                 uint16_t zoom_start, uint16_t zoom_end)
{
    char lbl[12];
    const theme_t *th = theme_get();
    fft_live_axis_label(fs, FFT_SIZE, zoom_start, lbl, sizeof(lbl));
    /* Opaque on black: the bars fill the bottom of the region, and grey
     * transparent text on amber bars was invisible on the bench (FFT-live
     * S2, 2026-09-22). fg == bg means transparent in font_draw_char(). */
    font_draw_string(2, y_bot - 10, lbl, th->text_primary, th->background, &font_small);
    fft_live_axis_label(fs, FFT_SIZE, zoom_end, lbl, sizeof(lbl));
    font_draw_string_right(LCD_WIDTH - 2, y_bot - 10, lbl,
                           th->text_primary, th->background, &font_small);
}

static float fft_display_ref(const fft_config_t *cfg, const float *data,
                             uint16_t start_bin, uint16_t end_bin)
{
    if (end_bin >= FFT_BINS) end_bin = FFT_BINS - 1;
    if (start_bin > end_bin) start_bin = end_bin;

    float peak = data[start_bin];
    uint16_t b;
    for (b = (uint16_t)(start_bin + 1); b <= end_bin; b++)
        if (data[b] > peak) peak = data[b];

    float target = peak + FFT_REF_HEADROOM_DB;

    if (!fft_ref_primed) {
        fft_ref_tracked = target;
        fft_ref_primed = true;
    } else if (target > fft_ref_tracked) {
        fft_ref_tracked = target;                       /* attack: immediate */
    } else if (fft_ref_tracked - target > FFT_REF_DEAD_BAND_DB) {
        fft_ref_tracked += (target - fft_ref_tracked) * FFT_REF_DECAY;
    }

    return fft_ref_tracked + cfg->ref_level_db;
}

static void draw_fft_region(uint16_t y_top, uint16_t height)
{
    const theme_t *th = theme_get();
    const fft_config_t *cfg = fft_get_config();
    uint16_t y_bot = y_top + height;

    int16_t *sbuf = fft_get_sample_buf();
    if (!sbuf) {
        /* The FFT does not hold the shared pool (scope_view_pool.h says it
         * always should in a spectrum view). Say so instead of a blank plot,
         * and name the tenant that has it. */
        char why[40];
        snprintf(why, sizeof(why), "FFT: no memory (pool: %s)", shared_mem_owner_name());
        font_draw_string(4, y_top + 2, why, th->text_secondary, th->text_secondary, &font_small);
        return;
    }
    uint16_t nsamp = 0;
    float fs = 0.0f;
    fft_src_t src = fft_prepare_input(sbuf, &nsamp, &fs);
    if (src == FFT_SRC_NONE || nsamp == 0) {
        font_draw_string(4, y_top + 2, "FFT: waiting for capture",
                         th->text_secondary, th->text_secondary, &font_small);
        return;
    }
    bool live = (src == FFT_SRC_LIVE);
    fft_process(sbuf, nsamp, &fft_result);

    const float *draw_data = (fft_result.avg_db != NULL)
                             ? fft_result.avg_db : fft_result.level_db;

    uint16_t zoom_start = cfg->zoom_start_bin;
    uint16_t zoom_end = cfg->zoom_end_bin;
    uint16_t zoom_span = zoom_end - zoom_start;
    uint16_t x;

    /* Same auto-ranged reference the waterfall uses: with the configured
     * ref_level_db = 0 every bar pinned to full height, because the dB scale
     * is relative to one count, not to full scale. See fft_display_ref(). */
    float ref_db = fft_display_ref(cfg, draw_data, zoom_start, zoom_end);
    float range_db = cfg->db_range;

    for (x = 0; x < LCD_WIDTH; x++) {
        uint16_t bin = zoom_start + (uint16_t)((uint32_t)x * zoom_span / LCD_WIDTH);
        if (bin >= FFT_BINS) bin = FFT_BINS - 1;

        float db = draw_data[bin];
        float normalized = (ref_db - db) / range_db;
        if (normalized < 0.0f) normalized = 0.0f;
        if (normalized > 1.0f) normalized = 1.0f;

        uint16_t bar_top = y_top + (uint16_t)(normalized * (float)height);
        if (bar_top < y_bot) {
            uint16_t color;
            /* Level bands in theme roles: CH1 is the source, so the
             * strongest band is its colour, then two steps down to grid. */
            if (normalized < 0.25f) color = th->ch1;
            else if (normalized < 0.5f) color = th->success;
            else if (normalized < 0.75f) color = th->ch2;
            else color = th->grid_center;
            lcd_fill_rect(x, bar_top, 1, y_bot - bar_top, color);
        }

        if (fft_result.max_hold_db != NULL) {
            float mh_norm = (ref_db - fft_result.max_hold_db[bin]) / range_db;
            if (mh_norm >= 0.0f && mh_norm <= 1.0f) {
                uint16_t mh_y = y_top + (uint16_t)(mh_norm * (float)height);
                if (mh_y >= y_top && mh_y < y_bot && (x & 1) == 0)
                    lcd_set_pixel(x, mh_y, th->warning);
            }
        }
    }

    /* Horizontal grid lines (every 10dB) */
    float db;
    for (db = ref_db; db > ref_db - range_db; db -= 10.0f) {
        float normalized = (ref_db - db) / range_db;
        uint16_t y = y_top + (uint16_t)(normalized * (float)height);
        if (y > y_top && y < y_bot)
            for (x = 0; x < LCD_WIDTH; x += 4)
                lcd_set_pixel(x, y, th->grid);
    }

    if (height > 80) {
        for (db = ref_db; db > ref_db - range_db; db -= 20.0f) {
            float normalized = (ref_db - db) / range_db;
            uint16_t y = y_top + (uint16_t)(normalized * (float)height);
            if (y > y_top + 8 && y < y_bot - 8) {
                int db_int = (int)db;
                char label[8];
                int pos = 0;
                if (db_int < 0) { label[pos++] = '-'; db_int = -db_int; }
                if (db_int >= 100) label[pos++] = (char)('0' + db_int / 100);
                if (db_int >= 10)  label[pos++] = (char)('0' + (db_int / 10) % 10);
                label[pos++] = (char)('0' + db_int % 10);
                label[pos] = '\0';
                font_draw_string(2, y - 5, label, th->text_secondary, th->background, &font_small);  /* opaque: see draw_fft_axis_labels */
            }
        }
    }

    uint8_t p;
    for (p = 0; p < fft_result.num_peaks && p < 3; p++) {
        uint16_t peak_bin = fft_result.peaks[p].bin;
        if (peak_bin < zoom_start || peak_bin > zoom_end) continue;

        uint16_t peak_x = (uint16_t)((uint32_t)(peak_bin - zoom_start)
                          * LCD_WIDTH / zoom_span);
        float norm = (ref_db - fft_result.peaks[p].level_db) / range_db;
        if (norm < 0.0f) norm = 0.0f;
        uint16_t peak_y = y_top + (uint16_t)(norm * (float)height);

        if (peak_y >= y_top + 4 && peak_x > 2 && peak_x < LCD_WIDTH - 2) {
            lcd_set_pixel(peak_x, peak_y - 3, th->warning);
            lcd_set_pixel(peak_x - 1, peak_y - 2, th->warning);
            lcd_set_pixel(peak_x, peak_y - 2, th->warning);
            lcd_set_pixel(peak_x + 1, peak_y - 2, th->warning);
        }

        /* The per-peak harmonic tags ("Fund", "H2", ...) are RATIOS between
         * bins, so they stay true whatever the sample rate turns out to be —
         * unlike an absolute Hz figure, which is why one is drawn here and
         * the other is not. */
        if (fft_result.peaks[p].label[0] != '\0' && peak_x > 8 && peak_x < LCD_WIDTH - 30) {
            /* Keep the tag below the source/peak header, which occupies
             * y_top + 2 .. y_top + 2 + font height. The tallest peak reaches
             * the headroom line just under the header, so its tag sat on top
             * of "LIVE CH1 pk ..." on the bench (2026-09-22). */
            int16_t tag_y = (int16_t)peak_y - 12;
            int16_t tag_min = (int16_t)y_top + 2 + (int16_t)font_small.height + 1;
            if (tag_y < tag_min) tag_y = tag_min;
            font_draw_string(peak_x - 8, (uint16_t)tag_y,
                             fft_result.peaks[p].label, th->highlight, th->highlight, &font_small);
        }
    }

    /* Source + peak header. The peak is quoted in Hz only when the sample
     * rate is known — the demo signal's by construction, the live record's
     * when the timebase code in force is a measured one (fft_live_axis_known).
     * Otherwise it is quoted as a bin index, which needs no rate to be true. */
    {
        char hdr[40];
        char freq_str[16];
        uint16_t color = live ? th->text_primary : th->caution;
        const char *tag = live ? "LIVE CH1" : "DEMO sq";
        if (fft_result.num_peaks == 0) {
            snprintf(hdr, sizeof(hdr), "%s", live ? "LIVE CH1" : "DEMO SIGNAL");
        } else if (fft_live_axis_known(fs)) {
            fft_live_format_hz(fft_result.peaks[0].freq_hz, freq_str,
                               sizeof(freq_str));
            snprintf(hdr, sizeof(hdr), "%s  pk %s", tag, freq_str);
        } else {
            snprintf(hdr, sizeof(hdr), "%s  pk bin %u  --", tag,
                     (unsigned)fft_result.peaks[0].bin);
        }
        font_draw_string(4, y_top + 2, hdr, color, color, &font_small);
    }

    if (height > 80)
        draw_fft_axis_labels(y_bot, fs, zoom_start, zoom_end);

    const char *win_names[] = { "Rect", "Hann", "Hamm", "BHar", "Flat" };
    const char *win_name = (cfg->window < FFT_WINDOW_COUNT)
                           ? win_names[cfg->window] : "?";
    font_draw_string_right(LCD_WIDTH - 4, y_top + 2, win_name,
                           th->text_secondary, th->text_secondary, &font_small);
}

void draw_fft_screen(void)
{
    lcd_fill_rect(0, SCOPE_TOP, LCD_WIDTH, SCOPE_H, theme_get()->background);
    draw_fft_region(SCOPE_TOP + 2, SCOPE_H - 4);
}

void draw_split_screen(uint32_t frame)
{
    const theme_t *th = theme_get();
    lcd_fill_rect(0, SCOPE_TOP, LCD_WIDTH, SCOPE_H, th->background);

    uint16_t scope_top = SCOPE_TOP;
    uint16_t scope_bot = SCOPE_TOP + SCOPE_H / 2 - 1;
    uint16_t scope_mid = (scope_top + scope_bot) / 2;
    uint16_t x;

    for (x = 0; x < LCD_WIDTH; x += 32)
        for (uint16_t y = scope_top; y < scope_bot; y += 2)
            lcd_set_pixel(x, y, th->grid);
    for (x = 0; x < LCD_WIDTH; x++)
        lcd_set_pixel(x, scope_mid, th->grid_center);

    /* Top half: the real CH1 record when there is one. Half-height, so the
     * same y-transform as the full trace with SCOPE_H replaced by the band
     * height — one screen column is still one sample. */
    const volatile uint8_t *b1 = fpga_get_ch1_buf();
    bool trace_live = fpga_data_ready() && b1 != NULL;

    if (trace_live) {
        uint16_t band_h = (uint16_t)(scope_bot - scope_top);
        /* Start past the invalid head (scope_record.h), like the trace. */
        for (x = 0; x < LCD_WIDTH && x + SCOPE_RECORD_HEAD_SKIP < FPGA_ADC_BUF_SIZE; x++) {
            int16_t wy = (int16_t)scope_mid -
                         (int16_t)(((int16_t)b1[x + SCOPE_RECORD_HEAD_SKIP] - 128) * band_h / 256);
            if (wy >= (int16_t)scope_top && wy < (int16_t)scope_bot)
                lcd_set_pixel(x, (uint16_t)wy, th->ch1);
        }
    } else {
        static const int8_t sin_lut[64] = {
             0, 10, 19, 29, 38, 47, 56, 63, 71, 77, 83, 88, 92, 96, 98, 99,
            100, 99, 98, 96, 92, 88, 83, 77, 71, 63, 56, 47, 38, 29, 19, 10,
             0,-10,-19,-29,-38,-47,-56,-63,-71,-77,-83,-88,-92,-96,-98,-99,
           -100,-99,-98,-96,-92,-88,-83,-77,-71,-63,-56,-47,-38,-29,-19,-10,
        };
        for (x = 0; x < LCD_WIDTH; x++) {
            uint8_t idx = (uint8_t)((x * 4 + frame) & 0x3F);
            int16_t wy = scope_mid - (sin_lut[idx] * 25 / 100);
            if (wy >= (int16_t)scope_top && wy < (int16_t)scope_bot)
                lcd_set_pixel(x, (uint16_t)wy, th->ch1);
        }
        /* An animated sine that no probe produced. Say so. */
        font_draw_string(4, scope_top + 2, "DEMO TRACE",
                         th->caution, th->caution, &font_small);
    }

    uint16_t divider_y = SCOPE_TOP + SCOPE_H / 2;
    for (x = 0; x < LCD_WIDTH; x++)
        lcd_set_pixel(x, divider_y, th->grid_center);

    draw_fft_region(divider_y + 1, SCOPE_H / 2 - 2);
}

/* Waterfall
 *
 * The 20 KB history buffer lives in the shared pool as a sub-tenant of the
 * FFT region (see SHMEM_FFT_WATERFALL_OFFSET) rather than in .bss. It cannot
 * be a pool owner of its own: this function calls fft_process(), so it only
 * ever runs while SHMEM_OWNER_FFT holds the pool, and claiming it separately
 * would evict the FFT it depends on.
 *
 * Only waterfall_row_idx, the generation counter and one assembled screen
 * line stay static — 645 bytes instead of 20,480.
 */
#define WATERFALL_ROWS  SHMEM_FFT_WATERFALL_ROWS
#define WATERFALL_COLS  SHMEM_FFT_WATERFALL_COLS
static uint8_t waterfall_row_idx = 0;
static uint32_t waterfall_pool_generation = 0;

/* The row blit below sets one window across the full plot width per history
 * row and streams into it, so a history row must be exactly one screen line
 * wide. */
_Static_assert(WATERFALL_COLS == LCD_WIDTH,
               "waterfall row blit assumes one history column per screen pixel");

/*
 * One assembled screen line, 640 bytes. Colours are converted once per
 * history row and pushed row_height times, instead of being recomputed for
 * every sub-row. It is deliberately NOT the 20 KB history buffer's problem:
 * that lives in the shared pool (see shared_mem.h) precisely because it is
 * large, whereas one line is small enough that the pool's ownership
 * lifetime rules would cost more than they save.
 */
static uint16_t waterfall_line[WATERFALL_COLS];

/*
 * Intensity -> colour, with a BLACK floor.
 *
 * intensity 0 = at/above the display reference, 255 = at/below the floor
 * (reference - db_range). The old ramp ended at pure blue, so the noise
 * floor painted the plot solid blue and only the very top 20% of the scale
 * was red; combined with the reference bug (see fft_display_ref) that made
 * the whole plot one flat colour. This one runs black -> blue -> cyan ->
 * yellow -> red in four equal 64-step segments, which is the conventional
 * spectrogram ordering and puts "nothing here" at black.
 */
static uint16_t intensity_to_color(uint8_t intensity)
{
    uint16_t level = (uint16_t)(255u - intensity);   /* 0 = floor, 255 = hot */
    uint8_t  t = (uint8_t)((level & 63u) * 4u);      /* position in segment  */

    if (level < 64)  return RGB565(0, 0, t);                        /* black->blue  */
    if (level < 128) return RGB565(0, t, 255);                      /* blue ->cyan  */
    if (level < 192) return RGB565(t, 255, (uint8_t)(255 - t));     /* cyan ->yellow*/
    return RGB565(255, (uint8_t)(255 - t), 0);                      /* yellow->red  */
}

void draw_waterfall_screen(void)
{
    const fft_config_t *cfg = fft_get_config();

    int16_t *sbuf = fft_get_sample_buf();
    if (!sbuf) {
        /* As draw_fft_region(): say why there is no waterfall. */
        char why[40];
        snprintf(why, sizeof(why), "WFALL: no memory (pool: %s)", shared_mem_owner_name());
        lcd_fill_rect(0, SCOPE_TOP, LCD_WIDTH, SCOPE_H, theme_get()->background);
        font_draw_string(4, SCOPE_TOP + 2, why, theme_get()->text_secondary,
                         theme_get()->text_secondary, &font_small);
        return;
    }
    uint16_t nsamp = 0;
    float fs = 0.0f;
    fft_src_t src = fft_prepare_input(sbuf, &nsamp, &fs);
    if (src == FFT_SRC_NONE || nsamp == 0) {
        lcd_fill_rect(0, SCOPE_TOP, LCD_WIDTH, SCOPE_H, theme_get()->background);
        font_draw_string(4, SCOPE_TOP + 2, "WFALL: waiting for capture",
                         theme_get()->text_secondary, theme_get()->text_secondary,
                         &font_small);
        return;
    }
    bool live = (src == FFT_SRC_LIVE);
    fft_process(sbuf, nsamp, &fft_result);

    /* Resolve the history buffer out of the FFT's pool tenancy. Returns NULL
     * if FFT no longer owns the pool, in which case there is nothing valid to
     * draw into — bail rather than scribble over another owner's data. This is
     * a stricter check than the fft_get_sample_buf() guard above, which only
     * proves the FFT was initialised at some point. */
    uint8_t *wf_pool = shared_mem_get(SHMEM_OWNER_FFT);
    if (!wf_pool) return;
    uint8_t (*waterfall_buf)[WATERFALL_COLS] =
        (uint8_t (*)[WATERFALL_COLS])(wf_pool + SHMEM_FFT_WATERFALL_OFFSET);

    /* shared_mem_acquire() zeroes the pool whenever the owner changes, so a
     * round trip through screenshot/persistence wipes the history. Detect that
     * and restart from row 0 instead of scrolling through a zeroed tail.
     *
     * Refill with 0xFF rather than leaving the pool's zeros: intensity 0 maps
     * to the top of the ramp (red = at the display reference), so zeroed rows
     * would render as maximum signal. 0xFF is the other end of the ramp
     * (black = reference - db_range = the noise floor), which is what "no data
     * yet" should look like. Bench 2026-08-13: with the zero fill, entering
     * WFALL painted the whole plot red and the history grew downward
     * through it. */
    uint32_t pool_generation = shared_mem_transition_count();
    if (pool_generation != waterfall_pool_generation) {
        waterfall_pool_generation = pool_generation;
        waterfall_row_idx = 0;
        memset(waterfall_buf, 0xFF, SHMEM_FFT_WATERFALL_SIZE);
    }

    const float *draw_data = (fft_result.avg_db != NULL)
                             ? fft_result.avg_db : fft_result.level_db;

    uint16_t zoom_start = cfg->zoom_start_bin;
    uint16_t zoom_end = cfg->zoom_end_bin;
    uint16_t zoom_span = zoom_end - zoom_start;
    if (zoom_span == 0) zoom_span = 1;

    float ref_db = fft_display_ref(cfg, draw_data, zoom_start, zoom_end);

    uint16_t x;
    for (x = 0; x < WATERFALL_COLS; x++) {
        uint16_t bin = zoom_start + (uint16_t)((uint32_t)x * zoom_span / WATERFALL_COLS);
        if (bin >= FFT_BINS) bin = FFT_BINS - 1;
        float db = draw_data[bin];
        float normalized = (ref_db - db) / cfg->db_range;
        if (normalized < 0.0f) normalized = 0.0f;
        if (normalized > 1.0f) normalized = 1.0f;
        waterfall_buf[waterfall_row_idx][x] = (uint8_t)(normalized * 255.0f);
    }

    uint8_t newest_row = waterfall_row_idx;
    waterfall_row_idx = (uint8_t)((waterfall_row_idx + 1) % WATERFALL_ROWS);

    /* ── Blit ───────────────────────────────────────────────────────
     *
     * This used to clear the whole plot and then draw every pixel column as
     * its own 1 x row_height lcd_fill_rect: 20,481 fill_rects and therefore
     * 20,481 lcd_set_window() calls per frame, each one 3 commands + 8 byte
     * writes with a bus delay after every single one — ~225,000 delayed bus
     * transactions to paint 61,440 pixels. Bench 2026-08-13: the plot
     * visibly rastered left-to-right, top-to-bottom over seconds.
     *
     * Now: one window per history row, and each row is converted once into
     * waterfall_line and streamed row_height times. 65 set_windows and 192
     * lcd_write_pixels() calls per frame, with the same pixels at the same
     * coordinates.
     *
     * One window for the WHOLE block would cost 2 set_windows instead of 65,
     * but the window is global driver state and vInputTask runs at priority 4
     * against the display task's 1: its power-off countdown overlay
     * (input_handler.c) calls lcd_fill_rect() and so re-points the window
     * from under a stream in progress. Per-row windows bound that to one
     * corrupted row for one frame — the same blast radius the per-column
     * version had — for ~700 extra bus transactions out of 66,000.
     *
     * The clear is gone too: the block covers every pixel it draws over, so
     * the only part of the plot that still needs clearing is the residual
     * strip left when SCOPE_H is not a multiple of WATERFALL_ROWS (14 rows
     * at the current 206/64). That halves the pixel writes as well.
     *
     * Why not scroll-and-append, which would be O(1 row)? The history
     * scrolls by exactly one row per frame, so 63 of 64 rows are unchanged
     * in CONTENT — but they all MOVE, and with no framebuffer on this side
     * of the bus there is nothing to shift; the ST7789's own vertical
     * scroll works on panel rows, which MADCTL = 0xA0 (MV = 1) maps to
     * screen COLUMNS, i.e. it would scroll the waterfall sideways. An
     * O(1)-per-frame waterfall needs either a RAM framebuffer (the shared
     * pool is already spoken for by the FFT here) or a different history
     * layout that lets the newest row wrap in place instead of the image
     * scrolling — which changes what is drawn, so it is a design decision,
     * not a speedup. */
    uint16_t row_height = SCOPE_H / WATERFALL_ROWS;
    if (row_height < 1) row_height = 1;

    uint16_t rows_drawn = WATERFALL_ROWS;
    if ((uint32_t)rows_drawn * row_height > SCOPE_H)
        rows_drawn = (uint16_t)(SCOPE_H / row_height);
    uint16_t block_h = (uint16_t)(rows_drawn * row_height);

    if (block_h < SCOPE_H)
        lcd_fill_rect(0, (uint16_t)(SCOPE_TOP + block_h), LCD_WIDTH,
                      (uint16_t)(SCOPE_H - block_h), COLOR_BLACK);

    uint16_t r;
    for (r = 0; r < rows_drawn; r++) {
        const uint8_t *src =
            waterfall_buf[(newest_row + WATERFALL_ROWS - r) % WATERFALL_ROWS];
        for (x = 0; x < WATERFALL_COLS; x++)
            waterfall_line[x] = intensity_to_color(src[x]);

        lcd_set_window(0, (uint16_t)(SCOPE_TOP + r * row_height),
                       WATERFALL_COLS, row_height);

        uint16_t rep;
        for (rep = 0; rep < row_height; rep++)
            lcd_write_pixels(waterfall_line, WATERFALL_COLS);
    }

    /* Say which signal built this history. A waterfall of a compiled-in test
     * tone looks exactly like a waterfall of a probe. These labels, the rows
     * under the history and intensity_to_color() keep FIXED colours in every
     * theme: they sit on the heat map, whose black-blue-cyan-yellow-red ramp
     * is a data scale, not a theme role (a light theme's dark text would
     * vanish into its blue end). */
    if (live)
        font_draw_string(4, SCOPE_TOP + 2, "WFALL LIVE CH1",
                         COLOR_WHITE, COLOR_WHITE, &font_small);
    else
        font_draw_string(4, SCOPE_TOP + 2, "WFALL DEMO SIGNAL",
                         COLOR_ORANGE, COLOR_ORANGE, &font_small);
    draw_fft_axis_labels(SCOPE_TOP + SCOPE_H, fs, zoom_start, zoom_end);
}

#endif /* FEATURE_FFT */
