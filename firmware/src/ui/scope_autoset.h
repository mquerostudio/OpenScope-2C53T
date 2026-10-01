/*
 * OpenScope 2C53T — AUTOSET as a pure, iterative decision module
 *
 * WHAT THIS IS
 * ------------
 * The arithmetic behind the AUTO key in scope mode (UX phase 1 item 8): from
 * what the last capture record actually showed, decide a volts/div range per
 * channel, a timebase code and a trigger level — and say honestly when it
 * could not. It calls NO hardware. The caller (the binding in the scope
 * screen) applies the outputs with the same single writers the buttons use
 * (fpga_apply_vdiv, fpga_apply_timebase, fpga_apply_trigger_level), waits for
 * a fresh record, measures it and calls again, until the status is terminal.
 *
 * WHY ITERATIVE
 * -------------
 * Changing the range changes the counts the next record will hold, and the
 * only way to know the new counts is to look. One prediction from the table
 * ratio gets close on the MEASURED rows (5/6/7 agree to 6%), but the
 * PROVISIONAL rows are off by up to 25-48% between channels (scope_cal.c), the
 * offset is not re-centred when the relays move (fpga.c:3739-3751), and a
 * clipped record hides its own amplitude. So every move is verified by the
 * next record, and the number of passes is bounded (SCOPE_AUTOSET_MAX_PASSES):
 * an autoset that cannot settle says so instead of hunting forever.
 *
 * THE POLICY (each rule is a host test in tests/test_scope_autoset.c)
 * --------------------------------------------------------------------
 * Vertical, per enabled channel:
 *   - a range whose cal tier is NONE is never chosen while any other range
 *     exists; if the table offers nothing else the range is kept and the
 *     channel is flagged SCOPE_AUTOSET_CF_RANGE_NONE;
 *   - clipped (>= SCOPE_AUTOSET_CLIP_MIN samples at a rail, rails as EXP-11
 *     counted them: <= 1 or >= 254, docs/experiments/2026-08-18-11-low-ranges.md:61):
 *     that range and every more sensitive one are struck off for the session
 *     and the next less sensitive range is tried (two steps if both rails);
 *   - flat (pp_robust < SCOPE_MEASURE_MIN_PP): one jump to the most sensitive
 *     allowed range; still flat there means NO SIGNAL for that channel;
 *   - otherwise the amplitude in mV (pp x this range's gain) predicts the
 *     counts on every allowed range; the most sensitive range predicted to
 *     stay <= 6 divisions (192 counts of 256) wins, aiming at 5-6 div. A
 *     PROVISIONAL winner yields to a MEASURED range that still gives >= 2
 *     divisions; otherwise it is kept and flagged.
 * Horizontal, from the trigger-source channel:
 *   - target 2-4 periods on the 320-sample screen (one sample per column,
 *     scope_cursor.h), i.e. fs = 80..160 x f. A MEASURED code inside that band
 *     beats a PROVISIONAL one; outside it the closest code wins and the result
 *     is flagged. NONE codes have no rate and are never chosen;
 *   - a frequency that changes when the code changes, or a choice that
 *     bounces A -> B -> A, is treated as an alias: it is re-measured once at
 *     the fastest MEASURED code; a second bounce keeps the current code and
 *     says so;
 *   - a frequency is not settled on until it has been seen at two codes:
 *     an alias can sit in band at one (100 kHz is 80 Hz at 0x10). If the
 *     passes so far never measured it elsewhere, one look from the next
 *     slower MEASURED code; from there the code is chosen afresh (the one it
 *     came from, unless another of the same or better tier is nearer 3
 *     periods, as hysteresis no longer applies once it has moved);
 *   - all channels flat: after the range search, one look at a slow code
 *     (~2.5 kS/s) before NO SIGNAL — a slow square is flat in a fast record;
 *   - frequency comes from scope_freq (the Freq badge's estimator). When it
 *     refuses, the mid-level crossing count of scope_measure is used as a
 *     COARSE hint only (EXP-13: 5-50% out) and flagged; fewer than two
 *     crossings means "slower", a period under 8 samples means "faster",
 *     about a decade per pass.
 * Trigger (terminal passes only, from the final record): source = the channel
 * the timebase was set from; level at its mid-level, through
 * scope_autoset_trigger_level(), which says when the control cannot reach it.
 * Mode: the binding's — see scope_autoset_out_t.
 *
 * WHAT IT DOES NOT CLAIM
 * ----------------------
 * - No volts for the DC level or the trigger level: the zero-volt count is
 *   not calibrated (scope_cal.h, "Not offset"). Mid-level is in ADC counts.
 * - A one-rail clip with a small swing is most likely the offset reference
 *   sitting near a rail, which no button can re-centre today (only the shell's
 *   `fpga scope center`). It is reported as SCOPE_AUTOSET_CF_OFF_CENTRE, not
 *   "fixed" by hunting ranges.
 * - Nothing here has run against a live signal. See the integration note
 *   (docs/ux-phase-1/scope-logic.md) for the bench predictions.
 *
 * RAM: the module has no state of its own. The caller owns one
 * scope_autoset_session_t for the length of one AUTO press: 20 bytes on the
 * target (scope_autoset_out_t is 16 and scope_autoset_in_t 64, both fine on a
 * stack). Pure, host-testable; tests/test_scope_autoset.c closes the loop
 * against a simulated front end.
 */

#ifndef SCOPE_AUTOSET_H
#define SCOPE_AUTOSET_H

#include <stdint.h>
#include <stdbool.h>

#include "scope_cal.h"
#include "scope_timebase.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Bounded iteration: at most this many scope_autoset_step() calls per press.
 * The slowest legitimate case (a 1 Hz signal found from the fastest measured
 * code) needs five: four decade steps and one confirming look. */
#define SCOPE_AUTOSET_MAX_PASSES    8u

/* Rails, in record counts, as EXP-11 counted railed samples. */
#define SCOPE_AUTOSET_RAIL_LO       1u
#define SCOPE_AUTOSET_RAIL_HI       254u
/* A record is "clipped" when at least this many body samples sit at a rail.
 * Two, not one: a single sample at 254 is a noise tail, two in one record is
 * a waveform touching the rail. */
#define SCOPE_AUTOSET_CLIP_MIN      2u

/* Vertical targets in counts, from the renderer's 32 counts/div
 * (SCOPE_CAL_COUNTS_PER_DIV): never predict above 6 div; a MEASURED range
 * must give at least 2 div to beat a more sensitive PROVISIONAL one. */
#define SCOPE_AUTOSET_PP_MAX        (6.0f * SCOPE_CAL_COUNTS_PER_DIV)
#define SCOPE_AUTOSET_PP_MIN_OK     (2.0f * SCOPE_CAL_COUNTS_PER_DIV)

/* Horizontal target: periods across the 320-sample screen. */
#define SCOPE_AUTOSET_SCREEN_SAMPLES (10.0f * SCOPE_TIMEBASE_SAMPLES_PER_DIV)
#define SCOPE_AUTOSET_PERIODS_LO    2.0f
#define SCOPE_AUTOSET_PERIODS_HI    4.0f
#define SCOPE_AUTOSET_PERIODS_AIM   3.0f

/* A flat record at a fast code is looked at once more at the MEASURED code
 * nearest this rate (0x12, 2,495 S/s: a 0.41 s record) before NO SIGNAL. */
#define SCOPE_AUTOSET_SLOW_PROBE_HZ  2500.0f

/* Two frequency estimates at different codes that disagree by more than this
 * are treated as an alias (|f - k fs| moves with fs; a tone does not). */
#define SCOPE_AUTOSET_ALIAS_TOL      0.10f

/* The FPGA fires on a crossing of (reg 0x08 - 28) in record units (EXP-55/56,
 * scope_ui.c:821-823, FPGA_ADC_OFFSET in fpga.h:157 is -28). A level wanted at
 * record count M therefore needs reg 0x08 = M + 28. The binding should
 * _Static_assert((int)FPGA_ADC_OFFSET == -SCOPE_AUTOSET_TRIG_OFFSET_CODES). */
#define SCOPE_AUTOSET_TRIG_OFFSET_CODES  28

/* The calibration the decisions read. NULL in scope_autoset_in_t means the
 * shipped tables (scope_cal.c, scope_timebase.c); tests inject others. */
typedef struct {
    float            (*mv_per_count)(uint8_t ch, uint8_t range_idx);
    scope_cal_tier_t (*cal_tier)(uint8_t ch, uint8_t range_idx);
    float            (*sample_rate)(uint8_t code);
    scope_tb_tier_t  (*tb_tier)(uint8_t code);
    uint8_t           range_count;   /* <= 16 */
    uint8_t           code_count;
} scope_autoset_tables_t;

extern const scope_autoset_tables_t scope_autoset_default_tables;

/* What one channel's last record showed. Fill it with
 * scope_autoset_chan_from_record(), or by hand in tests. */
typedef struct {
    bool     enabled;          /* displayed; a disabled channel is left alone   */
    bool     have_record;      /* a committed live record was measured          */
    uint8_t  range_idx;        /* the range that record was taken on            */
    uint8_t  min, max;         /* body extremes, record counts                  */
    uint8_t  pp_robust;        /* scope_measure's trimmed peak-to-peak          */
    float    mean;
    uint16_t rail_lo, rail_hi; /* body samples <= RAIL_LO / >= RAIL_HI          */
    uint16_t cycles;           /* scope_measure rising mid-level crossings      */
    float    period_samples;   /* scope_measure, 0 when not valid               */
    float    freq_hz;          /* scope_freq answer, 0 when it declined         */
} scope_autoset_chan_t;

typedef struct {
    scope_autoset_chan_t ch[2];
    uint8_t tb_code;           /* reg-0x01 code IN FORCE when the records were
                                * taken (fpga_acq_rate_idx_get(), not just the
                                * display's timebase_idx)                      */
    const scope_autoset_tables_t *tables;   /* NULL = shipped tables */
} scope_autoset_in_t;

typedef enum {
    SCOPE_AUTOSET_AGAIN = 0,   /* apply, capture a fresh record, call again    */
    SCOPE_AUTOSET_DONE,        /* settled; flags say what was not ideal        */
    SCOPE_AUTOSET_NO_SIGNAL,   /* nothing to scale; originals restored         */
    SCOPE_AUTOSET_CLIPPED,     /* still clipped on the least sensitive range,
                                * or off-centre                                */
    SCOPE_AUTOSET_UNSETTLED,   /* pass budget spent while still moving; the
                                * last MEASURED configuration is kept          */
} scope_autoset_status_t;

/* Per-channel outcome. */
typedef enum {
    SCOPE_AUTOSET_CH_OFF = 0,  /* disabled, untouched                          */
    SCOPE_AUTOSET_CH_OK,       /* signal, range final                          */
    SCOPE_AUTOSET_CH_MOVING,   /* range changed this pass, to be verified      */
    SCOPE_AUTOSET_CH_SEARCHING,/* flat: trying the most sensitive range        */
    SCOPE_AUTOSET_CH_NO_SIGNAL,
    SCOPE_AUTOSET_CH_CLIPPED,
    SCOPE_AUTOSET_CH_NO_CAPTURE,
} scope_autoset_ch_state_t;

/* Per-channel flags (out->ch_flags). */
#define SCOPE_AUTOSET_CF_RANGE_PROVISIONAL 0x0001u /* chosen range's cal is PROVISIONAL */
#define SCOPE_AUTOSET_CF_RANGE_NONE        0x0002u /* no calibrated range exists: kept a NONE one */
#define SCOPE_AUTOSET_CF_AMP_SMALL         0x0004u /* < 2 div even on the most sensitive range */
#define SCOPE_AUTOSET_CF_AMP_BIG           0x0008u /* > 6 div / clipped on the least sensitive */
#define SCOPE_AUTOSET_CF_OFF_CENTRE        0x0010u /* one rail, small swing: offset, not amplitude */
#define SCOPE_AUTOSET_CF_FROM_NONE_RANGE   0x0020u /* started on a NONE range, jumped off it */
#define SCOPE_AUTOSET_CF_OSCILLATION       0x0040u /* A->B->A predicted: stayed on B */

/* Global flags (out->flags). */
#define SCOPE_AUTOSET_F_TB_PROVISIONAL     0x0001u /* chosen code's rate is PROVISIONAL */
#define SCOPE_AUTOSET_F_TB_OUT_OF_BAND     0x0002u /* no code gives 2-4 periods */
#define SCOPE_AUTOSET_F_TB_ROUGH           0x0004u /* chosen from crossings, scope_freq declined */
#define SCOPE_AUTOSET_F_TB_FROM_NONE       0x0008u /* started on a code with no rate */
#define SCOPE_AUTOSET_F_TB_LIMIT_SLOW      0x0010u /* wants slower than the slowest rated code */
#define SCOPE_AUTOSET_F_TB_LIMIT_FAST      0x0020u /* wants faster than the fastest rated code */
#define SCOPE_AUTOSET_F_TB_NONE_ONLY       0x0040u /* no code has a rate: timebase kept */
#define SCOPE_AUTOSET_F_NO_FREQ            0x0080u /* terminal, and scope_freq never answered */
#define SCOPE_AUTOSET_F_NO_CHANNEL         0x0100u /* both channels disabled */
#define SCOPE_AUTOSET_F_NO_CAPTURE         0x0200u /* no record on any enabled channel */
#define SCOPE_AUTOSET_F_PASS_LIMIT         0x0400u /* stopped by SCOPE_AUTOSET_MAX_PASSES */
#define SCOPE_AUTOSET_F_TRIG_CLAMPED       0x0800u /* the level control cannot reach mid + 28:
                                                    * set by the step when > 255, and by
                                                    * scope_autoset_trigger_level() whenever
                                                    * the nearest reachable code is > 1 away */
#define SCOPE_AUTOSET_F_ALIAS              0x1000u /* frequency moved with the code: re-measured fast */
#define SCOPE_AUTOSET_F_TB_BOUNCE          0x2000u /* choice alternated between two codes: kept this one */
#define SCOPE_AUTOSET_F_TB_UNVERIFIED      0x4000u /* frequency seen at one code only (no neighbour) */
#define SCOPE_AUTOSET_F_TRIG_SOFT_ONLY     0x8000u /* CH2 source: set trigger.source only, do NOT
                                                    * write reg 0x08 (measured on CH1 only) */

typedef struct {
    scope_autoset_status_t status;
    uint8_t  range_idx[2];     /* apply with fpga_apply_vdiv(ch+1, ...) if changed */
    uint8_t  tb_code;          /* apply with fpga_apply_timebase() if changed      */
    uint8_t  ch_state[2];      /* scope_autoset_ch_state_t                         */
    uint16_t ch_flags[2];      /* flags describe THIS pass only: OR them   */
    uint16_t flags;            /* across passes to keep the history        */
    /* Trigger: valid on DONE and CLIPPED only, computed from the record the
     * final settings produced. Get the UI level to apply from
     * scope_autoset_trigger_level(), never from trig_reg_code directly. The
     * mode is the binding's (docs/ux-phase-1/scope-logic.md, "Trigger mode"):
     * AUTO during the passes, because NORMAL with a level computed for the
     * previous range could hold the acquisition and starve the next pass of a
     * record. */
    bool     trig_valid;
    uint8_t  trig_source;      /* trigger_source_t: 0 = CH1, 1 = CH2           */
    uint8_t  trig_record_code; /* mid-level of the source record (record units) */
    uint8_t  trig_reg_code;    /* reg 0x08 value: record code + 28, clamped    */
} scope_autoset_out_t;

/* Caller-owned state for one AUTO press. */
typedef struct {
    uint8_t  pass;             /* scope_autoset_step() calls so far            */
    uint8_t  orig_range[2];
    uint8_t  orig_tb;
    uint8_t  prev_range[2];    /* range before the last move (0xFF = none)     */
    uint8_t  searched;         /* bit c: channel c already jumped to sensitive */
    uint8_t  probed;           /* bit 0: the slow-code look was made;
                                * bit 1: the fastest code was consulted;
                                * bit 2: the frequency agreed at two codes     */
    uint8_t  last_code;        /* code of the last frequency estimate          */
    uint8_t  prev_tb;          /* code before the last timebase move           */
    uint8_t  verify_from;      /* candidate code left for a second look        */
    uint16_t forbidden[2];     /* bit r: range r clipped (or is more sensitive
                                * than one that did) this session             */
    float    last_f;           /* last frequency estimate, 0 = none            */
} scope_autoset_session_t;

/* Start a press: remembers the settings to restore on NO SIGNAL. */
void scope_autoset_begin(scope_autoset_session_t *s,
                         uint8_t ch1_range, uint8_t ch2_range, uint8_t tb_code);

/* One pass. Fills *out completely; returns out->status. Calling again after a
 * terminal status, or more than SCOPE_AUTOSET_MAX_PASSES times, returns
 * UNSETTLED with the inputs echoed (changes nothing). */
scope_autoset_status_t scope_autoset_step(scope_autoset_session_t *s,
                                          const scope_autoset_in_t *in,
                                          scope_autoset_out_t *out);

/*
 * Measure one channel's record for the step above: body statistics after
 * SCOPE_RECORD_HEAD_SKIP via scope_measure_record(), rail counts, and the
 * frequency via scope_freq_estimate() over the whole record exactly as the
 * Freq badge does (sample_rate_hz from scope_timebase_sample_rate() of the
 * code IN FORCE; 0 makes it decline).
 *
 * THREADING: scope_freq keeps ~12 KB of static scratch and is not reentrant
 * (scope_freq.c:16-21); its only caller today is the display task (the Freq
 * badge). Call this from the display task too, never from the input task.
 */
void scope_autoset_chan_from_record(const uint8_t *rec, uint16_t n,
                                    bool enabled, uint8_t range_idx,
                                    float sample_rate_hz,
                                    scope_autoset_chan_t *out);

/*
 * The UI trigger level (-100..100) whose reg-0x08 code is closest to
 * `reg_code`, through the caller's own level->code map — pass
 * fpga_trigger_code_from_level so the mapping exists once, in fpga.c. Ties go
 * to the smaller |level|. *exact (may be NULL) is set when the code is reached
 * within +/-1 count. The search primitive; the binding uses the next one.
 */
int16_t scope_autoset_level_for_code(uint8_t reg_code,
                                     uint8_t (*code_from_level)(int level),
                                     bool *exact);

/*
 * The register level for a terminal pass, and the flag that goes with it.
 * Returns true, with *level set, when there is a reg-0x08 level to apply:
 * out->trig_valid, and not SCOPE_AUTOSET_F_TRIG_SOFT_ONLY (a CH2 source never
 * writes reg 0x08). Whenever the control cannot reach out->trig_reg_code within
 * +/-1 code it ORs SCOPE_AUTOSET_F_TRIG_CLAMPED into out->flags, so
 * scope_why_autoset(out) explains it with no state kept by the binding. The
 * control spans codes 4..252 (fpga_trigger_code_from_level, fpga.c:3666-3674:
 * 128 + level*256/206), so a record mid-level above 225 (reg > 253) is out of
 * reach. Returns false, changing nothing, when there is nothing to apply or
 * any pointer is NULL. Call it before scope_why_autoset().
 */
bool scope_autoset_trigger_level(scope_autoset_out_t *out,
                                 uint8_t (*code_from_level)(int level),
                                 int16_t *level);

/* Short ASCII name of a status, for logs and the shell. */
const char *scope_autoset_status_name(scope_autoset_status_t st);

#ifdef __cplusplus
}
#endif

#endif /* SCOPE_AUTOSET_H */
