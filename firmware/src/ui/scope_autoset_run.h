/*
 * OpenScope 2C53T - The AUTO key's session: who runs which half of AUTOSET,
 * on which task, and how a press ends (UX phase 1 item 8, binding).
 *
 * scope_autoset.c is the pure DECISION (one pass: measure -> new ranges,
 * timebase, trigger). This file is the pure SESSION around it, implementing
 * the concurrency recipe of docs/ux-phase-1/scope-logic.md ("Binding",
 * rewritten after review). Hardware, time and the critical section come in
 * through scope_as_ops_t, so tests/test_scope_autoset_run.c drives the very
 * state machine the device runs, against fakes.
 *
 * WHO DOES WHAT
 *   Display task (prio 1): scope_as_display_tick() — begin the session, wait
 *     for a fresh record, measure it (scope_freq's 12 KB scratch is not
 *     reentrant and the Freq badge already runs it on this task), call the
 *     decision step, hand the result over. It never calls an fpga_apply_*
 *     and never writes scope_state.
 *   Input task (prio 4): scope_as_start(), scope_as_cancel(),
 *     scope_as_input_tick() — every hardware write (fpga_apply_vdiv /
 *     _timebase / _trigger_level, the same single writers the keys use) and
 *     every scope_state field AUTO changes. The acquisition pause handshake
 *     is one request/ack flag pair, not a counted lock, so a second UI task
 *     pausing would corrupt it; with this split the UI never pauses twice.
 *   At most ONE pausing write per pass: an AGAIN pass moves relays (GPIO,
 *     no pause) and at most the timebase; a terminal pass moves only the
 *     trigger register (its timebase equals the one in force).
 *
 * PHASES
 *   IDLE -> START (input: press) -> MEASURE (display: begun) -> APPLY
 *   (display: a step result is ready) -> MEASURE again (input: AGAIN applied)
 *   or IDLE (input: terminal / cancel / timeout / NOT SET).
 *   The display moves only START->MEASURE and MEASURE->APPLY, each inside the
 *   critical section and only if the phase AND the epoch are still the ones
 *   it read; the input task bumps the epoch on every start and cancel, so a
 *   result computed for a cancelled session is dropped even if a new session
 *   reached the same phase meanwhile.
 *
 * ENDINGS
 *   - any key (scope_as_cancel, called by input_handle_button before the
 *     key's own action; POWER is cancelled AND keeps its meaning), a mode or
 *     view change, a pass that waits more than SCOPE_AS_PASS_TIMEOUT_MS for a
 *     record (the frame generation stays 0 when the staging alloc failed, so
 *     the freshness test alone could wait forever), or a refused timebase
 *     write: the user's ranges, timebase, trigger mode and RUN/STOP come back;
 *   - NO_SIGNAL: the decision step's output already restores ranges and
 *     timebase; the trigger mode comes back too;
 *   - DONE / CLIPPED / UNSETTLED: the result stays. The trigger mode the user
 *     had comes back, EXCEPT NORMAL/SINGLE when the level was not placed on
 *     this signal (CH2 source, unreachable code, refused write, UNSETTLED):
 *     that would hold the screen on a pre-AUTO record, so the mode stays AUTO
 *     and the popup says "Trig Auto".
 *
 * RAM: one scope_as_run_t (about 48 B on the target, padding included).
 */

#ifndef SCOPE_AUTOSET_RUN_H
#define SCOPE_AUTOSET_RUN_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "scope_autoset.h"
#include "scope_state.h"

#define SCOPE_AS_PASS_TIMEOUT_MS  6000u   /* 2 records at the slowest code (0x14,
                                           * 2.05 s each) + the ~189 ms hold,
                                           * with margin (scope-logic.md step 5) */
#define SCOPE_AS_FRESH_GENS       4u      /* two commits after the stamp: the
                                           * first may have straddled the apply */

typedef enum {
    SCOPE_AS_IDLE = 0,
    SCOPE_AS_START,
    SCOPE_AS_MEASURE,
    SCOPE_AS_APPLY,
} scope_as_phase_t;

typedef struct {
    scope_autoset_session_t as;   /* display task only (begin, step)          */
    scope_autoset_out_t     out;  /* display writes it at MEASURE->APPLY;
                                   * input reads it in APPLY only             */
    uint16_t t0;                  /* input: ms (low 16 bits) the pass began   */
    uint8_t  saved_r1, saved_r2;  /* input at start: the user's ranges        */
    uint8_t  saved_tb;            /* the reg-0x01 code IN FORCE at start      */
    uint8_t  saved_mode;          /* trigger_mode_t | SCOPE_AS_SAVED_RUNNING  */
    volatile uint8_t phase;       /* scope_as_phase_t                         */
    volatile uint8_t epoch;       /* input: ++ on every start and cancel      */
    uint8_t  gen;                 /* frame generation (low byte) at the stamp */
} scope_as_run_t;

#define SCOPE_AS_SAVED_RUNNING  0x80u

typedef struct {
    /* Hardware writers: input task only. Same contracts as fpga.h. */
    bool     (*apply_vdiv)(uint8_t ch, uint8_t idx);
    bool     (*apply_timebase)(uint8_t code);
    bool     (*apply_trigger_level)(int level);
    uint8_t  (*code_from_level)(int level);
    /* Reads, any task. */
    uint8_t  (*rate_in_force)(void);          /* fpga_acq_rate_idx_get        */
    uint32_t (*frame_gen)(void);              /* fpga_acq_frame_generation    */
    /* Display task: fill in->ch[0..1] from the committed records (enabled,
     * range, statistics, frequency). False = no usable record now, try on a
     * later loop. */
    bool     (*measure)(const scope_state_t *ss, scope_autoset_in_t *in);
    void     (*crit_enter)(void);
    void     (*crit_exit)(void);
    /* The decision module (scope_autoset_begin / _step); tests inject. */
    void     (*begin)(scope_autoset_session_t *s, uint8_t r1, uint8_t r2, uint8_t tb);
    scope_autoset_status_t (*step)(scope_autoset_session_t *s, const scope_autoset_in_t *in,
                                   scope_autoset_out_t *out);
} scope_as_ops_t;

/* Popup texts the session produces (also for the width test). */
#define SCOPE_AS_POPUP_MAX  32u    /* scope_ui.c popup_text[32] */
extern const char scope_as_txt_cancel[];     /* "AUTO cancelled"   */
extern const char scope_as_txt_timeout[];    /* "AUTO: no capture" */
extern const char scope_as_txt_not_set[];    /* "AUTO: NOT SET"    */
extern const char scope_as_txt_level[];      /* "AUTO: level NOT SET" */
/* Why AUTO did not start (input_handler.c checks these before scope_as_start):
 * a held mask failure freezes acquisition, a mask teach would learn records
 * taken at moving ranges, and with no capture yet there is nothing to measure. */
extern const char scope_as_txt_mask_held[];  /* "AUTO: OK resumes first" */
extern const char scope_as_txt_mask_teach[]; /* "AUTO: mask teaching"    */
extern const char scope_as_txt_no_capture[]; /* "AUTO: no capture yet"   */

static inline bool scope_as_busy(const scope_as_run_t *r)
{
    return r->phase != SCOPE_AS_IDLE;
}

/* AUTO pressed in the time view while idle (input task). Saves the user's
 * ranges, the timebase IN FORCE, the trigger mode and RUN/STOP; forces
 * trigger AUTO (NORMAL with a level for the previous range could starve the
 * next pass of a record) and RUN (the decision needs live records). Writes
 * the "AUTO..." popup into popup[n]. No-op if already busy. */
void scope_as_start(scope_as_run_t *r, scope_state_t *ss, const scope_as_ops_t *ops,
                    uint32_t now_ms, char *popup, size_t n);

/* End the session and restore the user's settings (input task). `text` is
 * the popup (scope_as_txt_cancel / _timeout). One timebase write at most; if
 * it is refused the label is set to the code in force. No-op when idle. */
void scope_as_cancel(scope_as_run_t *r, scope_state_t *ss, const scope_as_ops_t *ops,
                     const char *text, char *popup, size_t n);

/* Display task, every loop. `ss` is read only (enabled, ranges). */
void scope_as_display_tick(scope_as_run_t *r, const scope_state_t *ss, const scope_as_ops_t *ops);

/* Input task, every pass of its loop (<= 100 ms apart). `still_valid` is
 * false when the scope time view is no longer what is shown (mode or view
 * changed under the session: cancel). Applies a ready pass, or times out a
 * pass that waited too long. Writes a popup into popup[n] (popup[0] == 0:
 * none). */
void scope_as_input_tick(scope_as_run_t *r, scope_state_t *ss, const scope_as_ops_t *ops,
                         uint32_t now_ms, bool still_valid, char *popup, size_t n);

#endif /* SCOPE_AUTOSET_RUN_H */
