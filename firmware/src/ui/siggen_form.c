/*
 * OpenScope 2C53T - Signal generator form model (no drawing, host-testable).
 *
 * The focus row, the frequency digit being edited, the key map and the hint
 * text that describes it. Every action goes straight to the signal_gen.c
 * setters, which re-plan and refresh the DAC, so a row that changes on screen
 * has changed on the pin (when the output is on).
 */

#include "siggen_ui.h"
#include "signal_gen.h"

#include <stddef.h>

static uint8_t g_row   = SIGGEN_ROW_FREQ;
static int8_t  g_digit = 3;                 /* 1 kHz digit */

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

/* ── Key map (UX phase 1 binding, 2026-10-05) ────────────────────────────
 *
 * UP/DOWN pick the field, LEFT/RIGHT change it: the single menu grammar
 * (design doc 1.3, docs/ux-phase-1/siggen.md section 5), so the stacked rows
 * move with the vertical keys here as in the menu. The two cases marked
 * FIELD and VALUE below hold the whole choice; tests/test_siggen.c checks the
 * hint against whichever map is compiled in, and its broken_swapped control
 * proves the check catches the reverse map (L/R field, UP/DN value). */

static siggen_key_plan_t plan(uint8_t what, int delta, const char *why)
{
    siggen_key_plan_t p = { what, (int8_t)delta, why };
    return p;
}

/* Rows whose value sits on a fine grid accelerate when held (x1/x2/x5/x10,
 * button_accel_step). The waveform list and the 10 % duty ladder are rungs:
 * one press, one step (docs/ux-phase-1/buttons.md "must not accelerate"). */
bool siggen_row_accelerates(siggen_row_t row)
{
    return row == SIGGEN_ROW_FREQ || row == SIGGEN_ROW_AMPL || row == SIGGEN_ROW_OFFSET;
}

siggen_key_plan_t siggen_key_plan(button_id_t b, siggen_row_t row, uint8_t accel)
{
    const int k = (accel == 0u) ? 1 : (int)accel;
    switch (b) {
    case BTN_MENU:
        return plan(SIGGEN_DO_MENU, 0, NULL);
    case BTN_UP:                                       /* FIELD */
        return plan(SIGGEN_DO_ROW, -1, NULL);
    case BTN_DOWN:
        return plan(SIGGEN_DO_ROW, +1, NULL);
    case BTN_LEFT:                                     /* VALUE */
    case BTN_RIGHT: {
        const int dir = (b == BTN_RIGHT) ? 1 : -1;
        return plan(SIGGEN_DO_ADJUST, siggen_row_accelerates(row) ? dir * k : dir, NULL);
    }
    case BTN_SELECT:
        /* The digit cursor is drawn on the Freq row only; moving it from
         * another row would change nothing visible. */
        if (row == SIGGEN_ROW_FREQ) return plan(SIGGEN_DO_DIGIT, +1, NULL);
        return plan(SIGGEN_DO_REFUSE, 0, "SEL: Freq digit only");
    case BTN_OK:
        return plan(SIGGEN_DO_OUTPUT, 0, NULL);
    case BTN_PRM:
        return plan(SIGGEN_DO_PRESET, 0, NULL);
    case BTN_CH1:
    case BTN_CH2:
        /* The channel keys belong to the scope; say where it is. */
        return plan(SIGGEN_DO_REFUSE, 0, "Scope: MENU > Mode");
    case BTN_SAVE:
        /* The screenshot writer is reached from the scope only
         * (input_handler.c scope_save_key); `screen save` saves any screen. */
        return plan(SIGGEN_DO_REFUSE, 0, "SAVE: scope only");
    case BTN_MOVE:
    case BTN_TRIGGER:
    case BTN_AUTO:
        return plan(SIGGEN_DO_REFUSE, 0, "Not used here");
    default:
        /* POWER (and BTN_NONE): input_handler.c's general switch. */
        return plan(SIGGEN_DO_NONE, 0, NULL);
    }
}

siggen_key_result_t siggen_ui_key(button_id_t b, uint8_t accel, const char **popup)
{
    const siggen_key_plan_t p = siggen_key_plan(b, siggen_ui_row(), accel);
    if (popup) *popup = NULL;
    switch (p.what) {
    case SIGGEN_DO_MENU:   return SIGGEN_KEY_MENU;
    case SIGGEN_DO_ROW:    siggen_ui_row_step(p.delta);   return SIGGEN_KEY_DRAW;
    case SIGGEN_DO_ADJUST: siggen_ui_adjust(p.delta);     return SIGGEN_KEY_DRAW;
    case SIGGEN_DO_DIGIT:  siggen_ui_digit_step(p.delta); return SIGGEN_KEY_DRAW;
    case SIGGEN_DO_PRESET: siggen_ui_freq_preset_next();  return SIGGEN_KEY_DRAW;
    case SIGGEN_DO_OUTPUT: {
        const bool was_on = siggen_get_config()->output_enabled;
        siggen_ui_toggle_output();
        if (!was_on && !siggen_get_config()->output_enabled) {
            /* Asked for ON and it stayed off: say why, rather than leave
             * "OUTPUT OFF" looking like a missed key. */
            if (popup) *popup = siggen_output_available() ? "Output: no rate plan"
                                                          : "Output off in build";
            return SIGGEN_KEY_POPUP;
        }
        return SIGGEN_KEY_DRAW;     /* OUTPUT ON / OFF is the panel's own line */
    }
    case SIGGEN_DO_REFUSE:
        if (popup) *popup = p.why;
        return SIGGEN_KEY_POPUP;
    default:
        return SIGGEN_KEY_NOT_MINE;
    }
}

/* The hint line, drawn in font_small from x = 4 inside the panel: at most
 * SIGGEN_HINT_MAX_PX so the last glyph ends by x = 318 (font.c drops a glyph
 * that crosses the edge). Each one names only keys that act on that row:
 * tests/test_siggen.c parses every "KEY:" token and checks it against
 * siggen_key_plan(), and checks that every acting key of the row is named
 * (OK, PRM and MENU act everywhere and are named where room allows). */
#if SIGGEN_OUTPUT_ENABLE
#define HINT_OK  "OK:Output"
#else
#define HINT_OK  "OK:none"
#endif

const char *siggen_ui_hint(void)
{
    switch (siggen_ui_row()) {
    case SIGGEN_ROW_WAVE:   return "UP/DN:Field  L/R:Wave  PRM:Preset  " HINT_OK;
    case SIGGEN_ROW_FREQ:   return "UP/DN:Field  L/R:Digit  SEL:Next digit  " HINT_OK;
    case SIGGEN_ROW_AMPL:   return "UP/DN:Field  L/R:Ampl 0.1V  PRM:Preset  " HINT_OK;
    case SIGGEN_ROW_OFFSET: return "UP/DN:Field  L/R:Offs 0.05V  PRM:Preset  " HINT_OK;
    case SIGGEN_ROW_DUTY:   return "UP/DN:Field  L/R:Duty 10%  PRM:Preset  " HINT_OK;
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
         | ((uint32_t)(uint8_t)(g_digit + 1) << 8);
}
