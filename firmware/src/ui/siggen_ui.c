/*
 * OpenScope 2C53T - Signal Generator screen (drawing only).
 *
 * The form state and the hint text live in siggen_form.c; the settings, the
 * rate plan and the DAC in signal_gen.c. Everything drawn here is read back
 * from those, so the screen reports what the hardware is programmed to do:
 * the frequency shown under "out" is the exact output of the timer registers,
 * the preview plots the very codes the DMA buffer holds, and the OUTPUT line
 * follows the DAC driver's running flag.
 *
 * Volts carry a "~": they are nominal DAC-pin volts (PA5, VREF 3.3 V), and
 * the GEN connector sits behind an output stage whose gain, polarity and
 * offset are uncalibrated (signal_gen.h). The frequency carries no "~": it is
 * exact against the timer clock, whose derivation is PROVISIONAL until the
 * bench check in docs/ux-phase-1/siggen.md. Its only failure mode is a whole
 * factor (exactly 2x or 0.5x if the APB1 timer-clock rule is wrong), which
 * bench step B1 decides at a glance, not a calibration spread that "~"
 * would describe; siggen.md section 3 records that decision.
 *
 * Layout (the panel owns rows 16..223; status bar above, info bar below):
 *    20..75   preview, 2.5 cycles, scaled 0 V (bottom) .. VREF (top)
 *    82..170  rows: Wave, Freq, Ampl, Offset, Duty (18 px pitch)
 *   172..183  plan line: samples per cycle and DAC update rate
 *   186..209  OUTPUT ON/OFF + where it goes and the volts legend
 *   211..222  hint line (font.c drops any glyph that crosses y = 240, which
 *             is why the old hint at y = 232 never appeared)
 */

#include "ui.h"
#include "siggen_ui.h"
#include "lcd.h"
#include "font.h"
#include "theme.h"
#include "signal_gen.h"

#include <math.h>
#include <stdio.h>

#define PV_X      20u
#define PV_W      280u
#define PV_TOP    20u
#define PV_BOT    75u
#define ROW_Y0    82u
#define ROW_PITCH 18u
#define LABEL_X   10u
#define VALUE_X   70u
#define NOTE_X    160u
#define PLAN_Y    172u
#define OUT_Y     186u
#define HINT_Y    211u

static uint16_t row_y(siggen_row_t r) { return (uint16_t)(ROW_Y0 + ROW_PITCH * (unsigned)r); }

static void draw_preview(const theme_t *th, uint16_t n)
{
    /* Guide lines at VREF (top) and 0 V (bottom). */
    lcd_fill_rect(PV_X, PV_TOP, PV_W, 1, th->grid);
    lcd_fill_rect(PV_X, PV_BOT, PV_W, 1, th->grid);

    const uint32_t span = PV_BOT - PV_TOP;
    int prev_y = -1;
    for (uint32_t x = 0; x < PV_W; x++) {
        /* 2.5 cycles across the box: sample index floor(2.5 * N * x / W). */
        uint32_t idx = (x * (uint32_t)n * 25u) / (PV_W * 10u);
        uint16_t code = siggen_cycle_code((uint16_t)(idx % n), n);
        int y = (int)PV_BOT - (int)((code * span + 2047u) / 4095u);
        int y0 = (prev_y < 0) ? y : prev_y;
        int lo = (y < y0) ? y : y0;
        int hi = (y < y0) ? y0 : y;
        lcd_fill_rect((uint16_t)(PV_X + x), (uint16_t)lo, 1, (uint16_t)(hi - lo + 1), th->ch1);
        prev_y = y;
    }
}

static void draw_label(const theme_t *th, siggen_row_t r, const char *text)
{
    bool focus = siggen_ui_form_keys() && siggen_ui_row() == r;
    uint16_t y = (uint16_t)(row_y(r) + 2u);
    if (focus) font_draw_string(2, y, ">", th->highlight, th->background, &font_small);
    font_draw_string(LABEL_X, y, text, focus ? th->highlight : th->text_secondary,
                     th->background, &font_small);
}

/* "01000.0 Hz" with dim leading zeros and, in form mode, the edited digit
 * underlined. Digit positions are fixed so the cursor never jumps. */
static void draw_freq_value(const theme_t *th)
{
    uint32_t dhz = siggen_get_freq_dhz();
    char digits[7];                               /* 5 integer + 1 decimal */
    uint32_t v = dhz;
    for (int i = 5; i >= 0; i--) { digits[i] = (char)('0' + v % 10u); v /= 10u; }
    digits[6] = '\0';

    bool cursor = siggen_ui_form_keys() && siggen_ui_row() == SIGGEN_ROW_FREQ;
    int sel = 4 - siggen_ui_digit();             /* exp10 4 -> index 0 ... -1 -> 5 */
    uint16_t x = VALUE_X, y = row_y(SIGGEN_ROW_FREQ);
    bool leading = true;
    for (int i = 0; i < 6; i++) {
        if (i == 5) x += font_draw_char(x, y, '.', th->text_primary, th->background, &font_medium);
        if (digits[i] != '0' || i >= 4) leading = false;
        uint16_t fg = leading ? th->text_secondary : th->text_primary;
        uint8_t adv = font_draw_char(x, y, digits[i], fg, th->background, &font_medium);
        if (cursor && i == sel) lcd_fill_rect(x, (uint16_t)(y + 16u), (uint16_t)(adv - 1u), 2, th->highlight);
        x += adv;
    }
    font_draw_string((uint16_t)(x + 4u), y, "Hz", th->text_primary, th->background, &font_medium);

    char out[24], f[16];
    if (siggen_plan_ok() && siggen_format_mhz(f, (int)sizeof f, siggen_actual_mhz()) > 0) {
        snprintf(out, sizeof out, "out %s Hz", f);
    } else {
        snprintf(out, sizeof out, "out: no plan");
    }
    font_draw_string(NOTE_X, (uint16_t)(y + 2u), out, th->text_secondary, th->background, &font_small);
}

/* "~" + volts with two decimals, from a float (no %f in this libc). The "~"
 * is the project's PROVISIONAL mark: DAC-pin volts, output stage uncalibrated. */
static void fmt_volts(char *buf, size_t len, float v, bool sign, const char *unit)
{
    long cv = lroundf(v * 100.0f);
    char s = (cv < 0) ? '-' : '+';
    if (cv < 0) cv = -cv;
    if (sign) snprintf(buf, len, "~%c%ld.%02ld %s", s, cv / 100, cv % 100, unit);
    else      snprintf(buf, len, "~%ld.%02ld %s", cv / 100, cv % 100, unit);
}

void draw_siggen_screen(uint32_t frame)
{
    (void)frame;
    const theme_t *th = theme_get();
    lcd_fill_rect(0, 16, LCD_WIDTH, LCD_HEIGHT - 32, th->background);

    const siggen_config_t *cfg = siggen_get_config();
    const siggen_plan_t *plan = siggen_get_plan();
    uint16_t n = (siggen_plan_ok() && plan->samples) ? plan->samples : SIGGEN_MAX_SAMPLES;

    draw_preview(th, n);

    char buf[32];

    /* Wave */
    draw_label(th, SIGGEN_ROW_WAVE, "Wave");
    font_draw_string(VALUE_X, row_y(SIGGEN_ROW_WAVE), siggen_waveform_name(cfg->waveform),
                     th->text_primary, th->background, &font_medium);

    /* Freq: requested digits + exact output */
    draw_label(th, SIGGEN_ROW_FREQ, "Freq");
    draw_freq_value(th);

    /* Ampl */
    bool clip = siggen_is_clipped();
    draw_label(th, SIGGEN_ROW_AMPL, "Ampl");
    fmt_volts(buf, sizeof buf, cfg->amplitude_vpp, false, "Vpp");
    font_draw_string(VALUE_X, row_y(SIGGEN_ROW_AMPL), buf, th->text_primary, th->background,
                     &font_medium);
    if (clip) {
        font_draw_string(NOTE_X, (uint16_t)(row_y(SIGGEN_ROW_AMPL) + 2u), "CLIP: past 0..3.3V",
                         th->warning, th->background, &font_small);
    }

    /* Offset, plus the absolute DC centre it implies (nominal VREF). */
    draw_label(th, SIGGEN_ROW_OFFSET, "Offset");
    fmt_volts(buf, sizeof buf, cfg->offset_v, true, "V");
    font_draw_string(VALUE_X, row_y(SIGGEN_ROW_OFFSET), buf, th->text_primary, th->background,
                     &font_medium);
    fmt_volts(buf, sizeof buf, SIGGEN_VREF_V * 0.5f + cfg->offset_v, false, "V");
    {
        char note[sizeof buf + 4];
        snprintf(note, sizeof note, "DC %s", buf);   /* "DC ~1.65 V" */
        font_draw_string(NOTE_X, (uint16_t)(row_y(SIGGEN_ROW_OFFSET) + 2u), note,
                         th->text_secondary, th->background, &font_small);
    }

    /* Duty: only meaningful for square and pulse; shown greyed otherwise. */
    bool duty_live = (cfg->waveform == SIGGEN_SQUARE || cfg->waveform == SIGGEN_PULSE);
    draw_label(th, SIGGEN_ROW_DUTY, "Duty");
    if (duty_live) snprintf(buf, sizeof buf, "%u %%", (unsigned)cfg->duty_cycle_pct);
    else           snprintf(buf, sizeof buf, "--");
    font_draw_string(VALUE_X, row_y(SIGGEN_ROW_DUTY), buf,
                     duty_live ? th->text_primary : th->text_secondary, th->background,
                     &font_medium);

    /* Plan: how coarse the waveform is and how hard the DAC is driven. */
    if (siggen_plan_ok()) {
        uint32_t fs = (uint32_t)(((uint64_t)siggen_actual_mhz() * plan->samples + 500u) / 1000u);
        snprintf(buf, sizeof buf, "N %u  %lu S/s", (unsigned)plan->samples, (unsigned long)fs);
        font_draw_string(VALUE_X, PLAN_Y, buf, th->text_secondary, th->background, &font_small);
    }

    /* Output state, where it goes, and how sure we are of that. */
    if (!siggen_output_available()) {
        font_draw_string(8, OUT_Y, "OUTPUT N/A", th->text_secondary, th->background, &font_large);
        font_draw_string(NOTE_X + 10u, OUT_Y + 6u, siggen_ui_output_note(), th->text_secondary,
                         th->background, &font_small);
    } else {
        if (cfg->output_enabled) {
            font_draw_string(8, OUT_Y, "OUTPUT ON", th->success, th->background, &font_large);
        } else {
            font_draw_string(8, OUT_Y, "OUTPUT OFF", th->warning, th->background, &font_large);
        }
        /* ON: GEN <- DAC2/PA5 (MEASURED, static codes, unit #3, 2026-10-02).
         * OFF: the jack idles at ~3.2 V DC, not 0 V (siggen_form.c). The
         * volts legend stays until the output stage is calibrated. */
        font_draw_string(NOTE_X + 10u, OUT_Y + 1u, siggen_ui_output_note(), th->text_secondary,
                         th->background, &font_small);
        font_draw_string(NOTE_X + 10u, OUT_Y + 13u, "~V: pin, amp uncal", th->text_secondary,
                         th->background, &font_small);
    }

    /* Hint: the keys as they are bound right now. */
    font_draw_string(4, HINT_Y, siggen_ui_hint(), th->text_secondary, th->background, &font_small);
}
