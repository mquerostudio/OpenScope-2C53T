/*
 * OpenScope 2C53T - Signal generator form model (no drawing, host-testable).
 *
 * The focus row, the frequency digit being edited, which key map the hint
 * describes, and the hint text itself. Every action goes straight to the
 * signal_gen.c setters, which re-plan and refresh the DAC, so a row that
 * changes on screen has changed on the pin (when the output is on).
 */

#include "siggen_ui.h"
#include "signal_gen.h"

static uint8_t g_row   = SIGGEN_ROW_FREQ;
static int8_t  g_digit = 3;                 /* 1 kHz digit */
static bool    g_form_keys = false;

static bool has_duty(void)
{
    siggen_waveform_t w = siggen_get_config()->waveform;
    return w == SIGGEN_SQUARE || w == SIGGEN_PULSE;
}

/* Keep the focus off the Duty row when the waveform has no duty cycle (it
 * can lose it under the cursor when the waveform changes). */
static void normalise_row(void)
{
    if (g_row >= SIGGEN_ROW_COUNT) g_row = SIGGEN_ROW_FREQ;
    if (g_row == SIGGEN_ROW_DUTY && !has_duty()) g_row = SIGGEN_ROW_OFFSET;
}

void siggen_ui_use_form_keys(bool on) { g_form_keys = on; }
bool siggen_ui_form_keys(void)        { return g_form_keys; }

siggen_row_t siggen_ui_row(void)
{
    normalise_row();
    return (siggen_row_t)g_row;
}

int siggen_ui_digit(void) { return g_digit; }

void siggen_ui_row_step(int delta)
{
    int rows = has_duty() ? SIGGEN_ROW_COUNT : SIGGEN_ROW_DUTY;
    int r = ((int)siggen_ui_row() + delta) % rows;
    if (r < 0) r += rows;
    g_row = (uint8_t)r;
}

void siggen_ui_digit_step(int delta)
{
    /* +1 moves right on screen, i.e. to a finer digit: 4 .. -1, wrapping. */
    int d = (int)g_digit - delta;
    while (d < -1) d += 6;
    while (d > 4)  d -= 6;
    g_digit = (int8_t)d;
}

void siggen_ui_adjust(int delta)
{
    switch (siggen_ui_row()) {
    case SIGGEN_ROW_WAVE:   (void)siggen_step_waveform(delta);        break;
    case SIGGEN_ROW_FREQ:   siggen_step_freq_digit(g_digit, delta);   break;
    case SIGGEN_ROW_AMPL:   (void)siggen_step_amplitude(delta);       break;
    case SIGGEN_ROW_OFFSET: (void)siggen_step_offset(delta);          break;
    case SIGGEN_ROW_DUTY:   (void)siggen_step_duty(delta);            break;
    default:                                                          break;
    }
    normalise_row();
}

void siggen_ui_toggle_output(void)
{
    siggen_enable(!siggen_get_config()->output_enabled);
}

void siggen_ui_freq_preset_next(void)
{
    /* The base PRM cycle, 1 -> 10 -> 100 -> 1k -> 10k -> 25k -> 1 Hz,
     * on the deci-hertz grid. */
    static const uint32_t presets_dhz[] = { 10u, 100u, 1000u, 10000u, 100000u, 250000u };
    const unsigned n = sizeof presets_dhz / sizeof presets_dhz[0];
    uint32_t now = siggen_get_freq_dhz();
    uint32_t next = presets_dhz[0];
    for (unsigned i = 0; i < n; i++) {
        if (presets_dhz[i] > now) { next = presets_dhz[i]; break; }
    }
    siggen_set_freq_dhz(next);
}

/* Measured in font_small (12 px): the longest hint is 298 px of the 316
 * available from x = 4. */
#if SIGGEN_OUTPUT_ENABLE
#define HINT_OK        "OK out on/off"
#define HINT_OK_SHORT  "OK out"
#else
#define HINT_OK        "OK: no output"
#define HINT_OK_SHORT  "OK: none"
#endif

const char *siggen_ui_hint(void)
{
    if (!g_form_keys) {
        /* What the base input_handler.c actually binds in siggen mode. */
        return "UP/DN amp  L/R duty  SEL wave  PRM freq  " HINT_OK_SHORT;
    }
    switch (siggen_ui_row()) {
    case SIGGEN_ROW_WAVE:   return "UP/DN row  L/R wave  PRM freq  " HINT_OK;
    case SIGGEN_ROW_FREQ:   return "UP/DN row  L/R digit  SEL next digit  " HINT_OK;
    case SIGGEN_ROW_AMPL:   return "UP/DN row  L/R amp 0.1V  " HINT_OK;
    case SIGGEN_ROW_OFFSET: return "UP/DN row  L/R offset 0.05V  " HINT_OK;
    case SIGGEN_ROW_DUTY:   return "UP/DN row  L/R duty 10%  " HINT_OK;
    default:                return HINT_OK;
    }
}

/* OFF is not 0 V at the jack. OFF (and boot) leave DAC2 disabled and PA5 a
 * floating input, and in that state GEN sits at a high DC level:
 *   - unit 2, 2026-06-13, meter on the GEN jack: "a fixed ~3.245 VDC
 *     regardless of DAC code", DAC2 never enabled by that firmware
 *     (reverse_engineering/analysis_v120/trig_dac_bench_2026-06-13.md:20-22);
 *   - unit #3, 2026-10-02, CH2 on GEN: 196.35 counts with DAC2 disabled,
 *     against 135.63 / 156.24 / 176.96 at DAC2 codes 1024 / 2048 / 3072, i.e.
 *     about the code-4030 level, ~3.25 V in DAC-pin terms
 *     (docs/ux-phase-1/siggen-gen-output-probe-2026-10-02.log, part B).
 * Two units, two instruments, one answer: about 3.2 V. "~" because it tracks
 * the analog supply and was not measured on every unit. When ON the useful
 * fact is where the signal comes from. Widths in font_small (12 px), drawn
 * from x = 170 with 150 px available: 98 px ON, 107 px OFF, 80 px N/A
 * (tests/test_siggen.c and test_siggen_nooutput.c check these). */
const char *siggen_ui_output_note(void)
{
    if (!siggen_output_available()) return "off in this build";
    return siggen_get_config()->output_enabled ? "GEN = DAC2/PA5" : "GEN idles ~3.2V DC";
}

uint32_t siggen_ui_view_epoch(void)
{
    return (uint32_t)siggen_ui_row()
         | ((uint32_t)(uint8_t)(g_digit + 1) << 8)
         | ((uint32_t)g_form_keys << 16);
}
