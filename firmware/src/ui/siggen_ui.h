/*
 * OpenScope 2C53T - Signal generator screen: drawing + form model.
 *
 * The key map (UX phase 1 binding, 2026-10-05):
 *   UP/DOWN     previous / next field (Wave, Freq, Ampl, Offset, Duty; Duty
 *               only for square and pulse) -- the menu's grammar, design 1.3
 *   LEFT/RIGHT  change the field; held, Freq, Ampl and Offset accelerate
 *               x2/x5/x10 (button_scan.h); Wave and Duty move one rung
 *   SELECT      next frequency digit (finer, wraps), on the Freq row
 *   OK          output on/off, for real (DAC2/PA5)
 *   PRM         frequency preset 1, 10, 100, 1k, 10k, 25k Hz
 *   MENU        the menu
 *   others      a popup saying why nothing happened
 * siggen_key_plan() is that map as a pure function, siggen_ui_key() runs it,
 * siggen_ui_hint() describes it row by row; tests/test_siggen.c checks the
 * three against each other. input_handler.c only routes the key here and
 * turns the result into a display command or a popup.
 */

#ifndef SIGGEN_UI_H
#define SIGGEN_UI_H

#include <stdint.h>
#include <stdbool.h>

#include "ui.h"          /* button_id_t */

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

/* Form actions. Each returns nothing and is safe in any state. */
void siggen_ui_row_step(int delta);      /* UP = -1, DOWN = +1 */
void siggen_ui_adjust(int delta);        /* LEFT = -1, RIGHT = +1 (x k held) */
void siggen_ui_digit_step(int delta);    /* +1 = one digit to the right (finer), wraps */
void siggen_ui_toggle_output(void);      /* OK */
void siggen_ui_freq_preset_next(void);   /* PRM: 1, 10, 100, 1k, 10k, 25k Hz, wrap */

siggen_row_t siggen_ui_row(void);
int          siggen_ui_digit(void);      /* exp10 of the edited digit, -1..4 */

/* ── The key map ──────────────────────────────────────────────────────── */

typedef enum {
    SIGGEN_DO_NONE = 0,  /* not the generator's key (POWER): input_handler.c's
                          * general switch keeps it                         */
    SIGGEN_DO_MENU,      /* open the menu                                   */
    SIGGEN_DO_ROW,       /* siggen_ui_row_step(delta): UP -1, DOWN +1       */
    SIGGEN_DO_ADJUST,    /* siggen_ui_adjust(delta): RIGHT +k, LEFT -k      */
    SIGGEN_DO_DIGIT,     /* siggen_ui_digit_step(+1), on the Freq row       */
    SIGGEN_DO_OUTPUT,    /* siggen_ui_toggle_output()                       */
    SIGGEN_DO_PRESET,    /* siggen_ui_freq_preset_next()                    */
    SIGGEN_DO_REFUSE,    /* nothing changes; `why` is the popup             */
} siggen_do_t;

typedef struct {
    uint8_t     what;    /* siggen_do_t                                     */
    int8_t      delta;   /* ROW / ADJUST / DIGIT                            */
    const char *why;     /* REFUSE only, else NULL                          */
} siggen_key_plan_t;

/* Whether a held UP/DOWN multiplies the step on this row (Freq, Ampl,
 * Offset); Wave and Duty are rungs. */
bool siggen_row_accelerates(siggen_row_t row);

/*
 * What key `b` does with the focus on `row`. `accel` is the hold multiplier,
 * button_accel_step(button_event_repeats(b)): 1, 2, 5 or 10 (0 reads as 1).
 * A remote/injected press always reads 1.
 */
siggen_key_plan_t siggen_key_plan(button_id_t b, siggen_row_t row, uint8_t accel);

typedef enum {
    SIGGEN_KEY_NOT_MINE = 0,  /* route to the general switch                */
    SIGGEN_KEY_MENU,          /* open the menu                              */
    SIGGEN_KEY_DRAW,          /* the panel changed: DCMD_DRAW_SIGGEN        */
    SIGGEN_KEY_POPUP,         /* nothing changed; show *popup               */
} siggen_key_result_t;

/* Run siggen_key_plan() for the current row. On SIGGEN_KEY_POPUP, *popup is a
 * string literal (<= 24 chars) saying why nothing changed: a refused key, or
 * OK that could not start the output. Never touches the LCD. */
siggen_key_result_t siggen_ui_key(button_id_t b, uint8_t accel, const char **popup);

/* Usable width of the panel's hint line in font_small: x = 4 .. 318. */
#define SIGGEN_HINT_MAX_PX  314u

/* The hint line as it is drawn now (for tests and for a remote client). */
const char *siggen_ui_hint(void);

/* The small note beside OUTPUT ON/OFF: where the signal goes when ON, and
 * that the jack is NOT at 0 V when OFF (it idles at a high DC level; see
 * siggen_form.c for the measurements). */
const char *siggen_ui_output_note(void);

/* Hash of the screen state that is NOT in siggen_config_t (focus row and
 * frequency digit). main.c's siggen_ui_epoch() mixes this in, or a field or
 * digit move would be gated out as "nothing changed". */
uint32_t siggen_ui_view_epoch(void);

#endif /* SIGGEN_UI_H */
