/*
 * OpenScope 2C53T - Signal generator screen: drawing + form model.
 *
 * Key handling stays in input_handler.c. This file only exposes what a key
 * binding calls; docs/ux-phase-1/siggen.md lists the intended call sites.
 *
 * Two key maps are supported, so the on-screen hint never describes keys that
 * do something else:
 *   - legacy (default): the base input_handler.c bindings -- UP/DN amplitude
 *     presets, LEFT/RIGHT duty, SELECT waveform, PRM frequency presets,
 *     OK output. The hint says exactly that and no focus is drawn.
 *   - form (siggen_ui_use_form_keys(true)): UP/DOWN pick a row, LEFT/RIGHT
 *     change it, SELECT moves the frequency digit, PRM presets, OK output.
 */

#ifndef SIGGEN_UI_H
#define SIGGEN_UI_H

#include <stdint.h>
#include <stdbool.h>

typedef enum {
    SIGGEN_ROW_WAVE = 0,
    SIGGEN_ROW_FREQ,
    SIGGEN_ROW_AMPL,
    SIGGEN_ROW_OFFSET,
    SIGGEN_ROW_DUTY,         /* skipped unless the waveform has a duty cycle */
    SIGGEN_ROW_COUNT
} siggen_row_t;

/* Draw the generator panel (rows 16..223; the status and info bars are
 * status_bar.c's). Declared in ui.h too. */
void draw_siggen_screen(uint32_t frame);

/* Select the key map the hint describes (see above). */
void siggen_ui_use_form_keys(bool on);
bool siggen_ui_form_keys(void);

/* Form actions. Each returns nothing and is safe in any state. */
void siggen_ui_row_step(int delta);      /* UP = -1, DOWN = +1 */
void siggen_ui_adjust(int delta);        /* LEFT = -1, RIGHT = +1 */
void siggen_ui_digit_step(int delta);    /* +1 = one digit to the right (finer), wraps */
void siggen_ui_toggle_output(void);      /* OK */
void siggen_ui_freq_preset_next(void);   /* PRM: 1, 10, 100, 1k, 10k, 25k Hz, wrap */

siggen_row_t siggen_ui_row(void);
int          siggen_ui_digit(void);      /* exp10 of the edited digit, -1..4 */

/* The hint line as it is drawn now (for tests and for a remote client). */
const char *siggen_ui_hint(void);

/* The small note beside OUTPUT ON/OFF: where the signal goes when ON, and
 * that the jack is NOT at 0 V when OFF (it idles at a high DC level; see
 * siggen_form.c for the measurements). */
const char *siggen_ui_output_note(void);

/* Hash of the screen state that is NOT in siggen_config_t (focus row, digit,
 * key map). main.c's siggen_ui_epoch() must mix this in, or a focus move is
 * gated out as "nothing changed" -- see the integration note. */
uint32_t siggen_ui_view_epoch(void);

#endif /* SIGGEN_UI_H */
