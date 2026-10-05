/*
 * OpenScope 2C53T - Oscilloscope Runtime State
 *
 * Live state for the oscilloscope mode: channel config, trigger,
 * timebase, and display options. This is the single source of truth
 * that button handlers modify and UI screens read.
 *
 * Separate from config.h (which is for save/load persistence).
 * On boot, scope_state is initialized from config; on save, it's
 * written back.
 */

#ifndef SCOPE_STATE_H
#define SCOPE_STATE_H

#include <stdint.h>
#include <stdbool.h>

/* ═══════════════════════════════════════════════════════════════════
 * Enums
 * ═══════════════════════════════════════════════════════════════════ */

typedef enum {
    COUPLING_DC = 0,
    COUPLING_AC,
    COUPLING_GND,
    COUPLING_COUNT
} coupling_t;

typedef enum {
    PROBE_1X = 0,
    PROBE_10X,
    PROBE_COUNT
} probe_t;

typedef enum {
    TRIG_AUTO = 0,
    TRIG_NORMAL,
    TRIG_SINGLE,
    TRIG_COUNT
} trigger_mode_t;

typedef enum {
    TRIG_RISING = 0,
    TRIG_FALLING,
    TRIG_EDGE_COUNT
} trigger_edge_t;

typedef enum {
    TRIG_SRC_CH1 = 0,
    TRIG_SRC_CH2,
    TRIG_SRC_COUNT
} trigger_source_t;

/* Who owns the arrow keys in the scope time view (UX proposal 2026-10-02,
 * section 2). One visible state instead of the old invisible MOVE cycle:
 * the bottom bar boxes the owner and the hint strip names it. */
typedef enum {
    SCOPE_FOCUS_BASE = 0,   /* UP/DN = V/div of the active channel, L/R = time/div */
    SCOPE_FOCUS_TRIGGER,    /* TRIGGER borrowed them: UP/DN level, L/R position    */
    SCOPE_FOCUS_CURSOR,     /* MOVE borrowed them: they move the active cursor     */
    SCOPE_FOCUS_MASK,       /* MOVE's last stage, only while a pass/fail mask
                             * exists: UP/DN tol_v, L/R tol_h, SEL stop-on-fail
                             * (upstream's MOVE "Mask" stage, scope_mask.h)     */
} scope_focus_t;

/* ═══════════════════════════════════════════════════════════════════
 * Volts/div and timebase tables
 * ═══════════════════════════════════════════════════════════════════ */

#define VDIV_COUNT      10
#define TIMEBASE_COUNT  21

/* Per-channel configuration */
typedef struct {
    bool            enabled;
    uint8_t         vdiv_idx;       /* Frontend range index, 0..VDIV_COUNT-1.
                                     * Written straight to the attenuator bank;
                                     * calibrated in scope_cal.c. */
    coupling_t      coupling;
    probe_t         probe;
    bool            bw_limit;       /* 20MHz bandwidth limit */
    int16_t         position;       /* Vertical position offset (pixels) */
} channel_state_t;

/* Trigger configuration */
typedef struct {
    trigger_mode_t  mode;
    trigger_edge_t  edge;
    trigger_source_t source;
    int16_t         level;          /* Trigger level (pixel offset from center) */
} trigger_state_t;

/* ═══════════════════════════════════════════════════════════════════
 * Cursor measurement types
 * ═══════════════════════════════════════════════════════════════════ */

/* Scope waveform area boundaries (for cursor clamping). BOT is the last
 * VISIBLE plot row: the upper badge row starts at 184 (scope_ui.c
 * BADGE_ROW2_Y, asserted there), and a volts cursor moved below it used to
 * vanish under the badges while its dV kept changing. */
#define CURSOR_SCOPE_TOP       18
#define CURSOR_SCOPE_BOT       183
#define CURSOR_SCOPE_LEFT      0
#define CURSOR_SCOPE_RIGHT     319
#define CURSOR_SCOPE_HEIGHT    (CURSOR_SCOPE_BOT - CURSOR_SCOPE_TOP)
#define CURSOR_SCOPE_WIDTH     (CURSOR_SCOPE_RIGHT - CURSOR_SCOPE_LEFT + 1)

typedef enum {
    CURSOR_OFF = 0,
    CURSOR_VERTICAL,
    CURSOR_HORIZONTAL,
    CURSOR_BOTH,
    CURSOR_MODE_COUNT
} cursor_mode_t;

typedef enum {
    CURSOR_SEL_V1 = 0,
    CURSOR_SEL_V2,
    CURSOR_SEL_H1,
    CURSOR_SEL_H2,
} cursor_sel_t;

typedef struct {
    cursor_mode_t mode;
    cursor_sel_t  active;

    uint16_t v1_x;
    uint16_t v2_x;
    uint16_t h1_y;
    uint16_t h2_y;

    /*
     * NO SCALE FIELDS HERE, DELIBERATELY (2026-09-12).
     *
     * This struct used to carry `time_per_pixel` and `volts_per_pixel`,
     * seeded once with 10 ms across the screen and 8 V down it and updated by
     * nothing — so every dt and dV the instrument printed was a function of
     * the cursor positions alone. They were zeroed in August, which made the
     * readout honest but left it disconnected from the measured tables.
     *
     * The readout now derives from scope_timebase.c (seconds per sample) and
     * scope_cal.c (volts per ADC count) at draw time, via scope_cursor.c.
     * Caching either here would be a second copy of a measured number, which
     * is how the first one came to be wrong. Do not add them back.
     */
} cursor_state_t;

/* Full oscilloscope state */
typedef struct {
    channel_state_t ch1;
    channel_state_t ch2;
    trigger_state_t trigger;
    uint8_t         timebase_idx;   /* SPI reg 0x01 timebase code, written
                                     * straight to the FPGA; calibrated in
                                     * scope_timebase.c. */
    bool            running;        /* Acquisition running/stopped */
    cursor_state_t  cursor;         /* Cursor measurement state */

    /* Vertical graticule mode. false (default) = AUTOFIT: each channel's trace
     * is scaled from its own min/max to fill the band, so the grid is a
     * position reference, not a volts reference. true = TRUE SCALE: the trace
     * is drawn at a FIXED SCOPE_CAL_COUNTS_PER_DIV counts per division, so one
     * grid division means exactly the volts/div the status bar prints — but
     * only on ranges scope_cal calls usable; a NONE range always autofits.
     *
     * Off by default because true scale needs the baseline centred (DAC1/PA4
     * for CH1, TMR13/PA6 for CH2, via `fpga scope center`); uncentred, a
     * DC-offset trace sits off-screen, which is honest but surprising. Toggle
     * on the bench with `fpga scope graticule true`. */
    bool            true_scale;

    /* Software display trigger. true (default) = each frame's render window is
     * shifted to start on the trigger source's level crossing (edge/level/source
     * from `trigger`), so a periodic trace stands still instead of free-running.
     * false = draw from sample 0 every frame (the old free-run "dancing"). When
     * no crossing is found the render free-runs regardless, which is AUTO-mode
     * behaviour. Toggle on the bench with `fpga scope softtrig`. */
    bool            soft_trigger;

    /* Horizontal position (2026-09-22): the screen column (0..319) where the
     * trigger point is drawn. Default 160 = mid-screen, so half the window is
     * pre-trigger. The record holds 512 samples each side of the hardware
     * trigger once it is time-ordered (EXP-53, dev plan 2.3), so any column
     * is reachable at 1 sample per pixel. Not persisted. */
    int16_t         trig_x;

    /* Measurement badges the user has switched OFF (Menu > Measurements),
     * one SCOPE_BADGE_* bit each. Stored as "hidden" rather than "shown" so
     * that zero means today's behaviour: every badge visible. That is also
     * what a settings record written before this field existed decodes to
     * (config.h, scope_badge_hide). Persisted. */
    uint8_t         badge_hide;

    /* scope_focus_t: who owns the arrows. Session state, not persisted. */
    uint8_t         focus;
} scope_state_t;

/* Bits of scope_state_t.badge_hide, in the order the badges are laid out. */
#define SCOPE_BADGE_FREQ    0x01u
#define SCOPE_BADGE_VPP     0x02u
#define SCOPE_BADGE_VRMS    0x04u
#define SCOPE_BADGE_DUTY    0x08u
#define SCOPE_BADGE_PERIOD  0x10u
#define SCOPE_BADGE_CH2PP   0x20u
#define SCOPE_BADGE_COUNT   6u
#define SCOPE_BADGE_ALL     0x3Fu

/* ═══════════════════════════════════════════════════════════════════
 * Lookup tables (defined in scope_state.c)
 * ═══════════════════════════════════════════════════════════════════ */

/* vdiv_entry_t / vdiv_table removed 2026-08-18 — volts/div is measured, not
 * nominal. See scope_cal.h and the note in scope_state.c. */

/* timebase_entry_t / timebase_table removed 2026-08-18 — time/div is derived
 * from the measured sample rate. See scope_timebase.h and scope_state.c. */


extern const char *coupling_labels[COUPLING_COUNT];
extern const char *probe_labels[PROBE_COUNT];
extern const char *trigger_mode_labels[TRIG_COUNT];
extern const char *trigger_edge_labels[TRIG_EDGE_COUNT];
extern const char *trigger_source_labels[TRIG_SRC_COUNT];

/* ═══════════════════════════════════════════════════════════════════
 * API
 * ═══════════════════════════════════════════════════════════════════ */

/* Initialize scope state with defaults */
void scope_state_init(scope_state_t *s);

/* Get the global scope state (singleton, defined in scope_state.c) */
scope_state_t *scope_state_get(void);

/* Convenience: cycle through enum values with wrap */
void scope_cycle_trigger_mode(scope_state_t *s);
void scope_cycle_trigger_edge(scope_state_t *s);
void scope_cycle_trigger_source(scope_state_t *s);
void scope_cycle_coupling(channel_state_t *ch);
void scope_cycle_probe(channel_state_t *ch);
void scope_toggle_bw_limit(channel_state_t *ch);
void scope_toggle_channel(channel_state_t *ch);
void scope_adjust_vdiv(channel_state_t *ch, int direction);
void scope_adjust_timebase(scope_state_t *s, int direction);
void scope_adjust_trigger_level(scope_state_t *s, int direction);
void scope_toggle_running(scope_state_t *s);

/* ── Who owns the arrows: the one transition table (UX piece 3) ──────
 *
 * Pure: (focus, cursor mode, key) -> (focus, cursor mode, open the menu?).
 * input_handler.c applies the result; tests/test_scope_focus.c pins it.
 *
 *   TRIGGER  toggles TRIGGER focus (taking it from BASE or CURSOR; giving it
 *            back always lands in BASE — cursors stay drawn, MOVE retakes them).
 *   MOVE     with the arrows elsewhere: takes them for the cursors, turning
 *            cursors on (Time) if they were off. With the arrows already on
 *            the cursors: next cursor mode Time -> Volts -> Both -> Off; Off
 *            hands the arrows back to BASE -- or, while a pass/fail mask
 *            exists (mask_exists), to MASK (tolerances), and MOVE from MASK
 *            hands them back to BASE. Without a mask the MASK stage does not
 *            exist: a MASK focus is normalised to BASE on every step.
 *   MENU     while TRIGGER, the cursors or MASK own the arrows: gives them back
 *            to BASE, nothing else (cursors stay drawn; the hints say
 *            "TRIG/MENU:Done" and "MENU:Done"). In BASE: open the menu.
 *   CH       selecting another channel: the arrows go to its V/div (BASE).
 */
typedef enum {
    SCOPE_FKEY_TRIGGER = 0,
    SCOPE_FKEY_MOVE,
    SCOPE_FKEY_MENU,
    SCOPE_FKEY_CHANNEL,
} scope_focus_key_t;

typedef struct {
    uint8_t focus;        /* scope_focus_t after the key   */
    uint8_t cursor_mode;  /* cursor_mode_t after the key   */
    bool    open_menu;    /* the key is MENU's "open"      */
} scope_focus_step_t;

scope_focus_step_t scope_focus_step(uint8_t focus, uint8_t cursor_mode,
                                    scope_focus_key_t key, bool mask_exists);

/* The arrow owner the screen should show: a MASK focus left behind by a mask
 * cleared from outside the keys (`mask clear`) reads as BASE until the next
 * key normalises the stored value (input_handler.c scope_time_key). The hint
 * strip, the boxed state-line item and the boxed mask readout all use this,
 * so they cannot disagree with the keys. */
uint8_t scope_focus_effective(uint8_t focus, bool mask_exists);

/* Who owns badge row 2 (scope_ui.c): the cursor readouts while cursors are
 * on (cursors=Both draws dV at x=120 there), the measurement badges and the
 * legend / mask readout otherwise. Every row-2 writer asks this first. */
bool scope_row2_is_badges(uint8_t cursor_mode);

/* Cursor operations */
void scope_cursor_cycle_mode(void);
/* Set the cursor mode directly (Menu > Measurements > Cursors, MOVE),
 * selecting the first cursor of the new mode exactly as
 * scope_cursor_cycle_mode() does. Turning cursors OFF also hands a cursor
 * focus back to BASE, so no path can leave the arrows owned by cursors that
 * are not there. */
void scope_cursor_set_mode(cursor_mode_t mode);
void scope_cursor_next_sel(void);
void scope_cursor_move(int16_t delta);

/* Acquisition-ready latch.
 *
 * Starts false at boot and stays false until the scope has observed at
 * least one real ADC frame from the FPGA. The UI uses this to decide
 * whether to show the synthetic demo waveform (shipped as a "not
 * connected" placeholder) or to leave the grid empty.
 *
 * Phase 4 will flip this via scope_mark_acquisition_ready() as soon as
 * the SPI3 bringup is working. */
bool scope_acquisition_ready(void);
void scope_mark_acquisition_ready(void);

#endif /* SCOPE_STATE_H */
