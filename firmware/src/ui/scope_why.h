/*
 * OpenScope 2C53T — "why not?": the reason behind every refused or qualified
 * value on the scope screen
 *
 * WHAT THIS IS
 * ------------
 * The scope prints "--" when it refuses a quantity, a leading "~" when the
 * table row behind a number is PROVISIONAL, and "cnt" / "smp" / "px" when it
 * can only state the raw quantity. Each of those is honest, and none of them
 * says WHY (docs/specs/README.md, Freq badge S4: "refusal states could say
 * why"; UX proposal item 10: OK on a refused value explains it). This module
 * is the explanation: pure classifiers that look at exactly the state the
 * renderer used, and return a cause; and a const table that turns a cause
 * into at most two lines of at most SCOPE_WHY_LINE_MAX characters.
 *
 * WHERE EACH MARKER COMES FROM (base 79fc800; every one has a cause here)
 * -----------------------------------------------------------------------
 *   V/div label "--" / "~"        scope_cal_range_label (status bar, popups)
 *                                 -> scope_why_vdiv()
 *   H= label "--" / "~"           scope_timebase_label -> scope_why_timebase()
 *   Freq badge "--"               scope_ui.c:536-565: no capture, rate NONE,
 *                                 scope_freq refused (flat / not sharp /
 *                                 below MIN_BIN) -> scope_why_freq()
 *   Per "--" / "Nsmp"             scope_ui.c:605-624 -> scope_why_period()
 *   Vpp / Vrms / CH2pp "--" / "cnt"  scope_ui.c:569-633 -> scope_why_amplitude()
 *   Duty "--"                     scope_ui.c:590-598 (flat) -> scope_why_duty()
 *   cursor dt "smp", 1/dt "--", dV "cnt" / "px", "~"
 *                                 scope_cursor.c -> scope_why_cursor()
 *   FFT "pk bin N  --", axis "--" scope_ui.c:2382-2388, 2606 -> scope_why_fft()
 *   "SPI3:-- n"                   scope_ui.c:2087 -> SCOPE_WHY_SPI3_TIMEOUT
 *   "NOT SET" popups              input_handler.c:568/643 (level), 588/663
 *                                 (V/div), 758/837 (timebase): a write the
 *                                 hardware path refused (the acquisition
 *                                 task would not park, fpga.c:3711-3737)
 *                                 -> SCOPE_WHY_NOT_APPLIED
 *   "Trig %+d code %u"            a level in ADC codes: no 0 V reference is
 *                                 calibrated -> SCOPE_WHY_NO_OFFSET_CAL
 *   "DEMO"                        no capture yet -> SCOPE_WHY_DEMO
 *   AUTO results                  scope_autoset.h -> scope_why_autoset()
 * Meter "---" / "OL" / "ERR" belong to the meter screen and are out of scope.
 *
 * RULES (tests/test_scope_why.c)
 * ------------------------------
 *   - A classifier answers for the string the screen actually shows: the test
 *     renders the value through the real formatter (scope_probe, scope_cal,
 *     scope_timebase, scope_cursor, scope_freq) and checks that "--", "~",
 *     "cnt", "smp", "px" each map to a cause that explains that marker, and
 *     that a plain value maps to SCOPE_WHY_OK (or to the one caveat a plain
 *     value carries, SCOPE_WHY_PROBE_RATIO at x10).
 *   - Every text is ASCII 32..126 (the fonts have nothing else), at most two
 *     lines of at most SCOPE_WHY_LINE_MAX characters, and fits 316 px in
 *     font_small; every cause has its own text.
 *
 * No hardware, no RTOS, no RAM: the table is const (flash), the classifiers
 * are pure. A binding that wants "why" on the Freq badge after the hold has
 * expired needs ONE byte to remember the last refusal's cause.
 */

#ifndef SCOPE_WHY_H
#define SCOPE_WHY_H

#include <stdint.h>
#include <stdbool.h>

#include "scope_autoset.h"
#include "scope_cursor.h"
#include "scope_freq.h"
#include "scope_measure.h"
#include "scope_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* ~8 px per character on a 320 px screen, with a 2 px margin each side. */
#define SCOPE_WHY_LINE_MAX   38u

typedef enum {
    SCOPE_WHY_OK = 0,              /* shown as measured: nothing to explain */

    /* No data */
    SCOPE_WHY_NO_CAPTURE,          /* no record from the FPGA yet            */
    SCOPE_WHY_CH_OFF,              /* the channel is disabled                */
    SCOPE_WHY_DEMO,                /* the synthetic placeholder trace         */
    SCOPE_WHY_SPI3_TIMEOUT,        /* "SPI3:--": reads timing out            */

    /* Vertical */
    SCOPE_WHY_CAL_NONE,            /* range has no gain: "--" / "cnt"        */
    SCOPE_WHY_CAL_PROVISIONAL,     /* "~": the channels disagree on the row   */
    SCOPE_WHY_PROBE_RATIO,         /* x10 is nominal: 1 MOhm input assumed    */
    SCOPE_WHY_CLIPPED,             /* record at an ADC rail: swing understated */
    SCOPE_WHY_TOO_SMALL,           /* < SCOPE_MEASURE_MIN_PP counts          */
    SCOPE_WHY_NO_OFFSET_CAL,       /* absolute level: no 0 V reference       */

    /* Horizontal */
    SCOPE_WHY_RATE_NONE,           /* code has no measured rate: "--"/"smp"  */
    SCOPE_WHY_RATE_PROVISIONAL,    /* "~": rate not fold-tested              */
    SCOPE_WHY_RATE_MISMATCH,       /* display code != reg 0x01 in force      */
    SCOPE_WHY_FREQ_NO_PEAK,        /* scope_freq: flat, no spectral peak     */
    SCOPE_WHY_FREQ_FEW_PERIODS,    /* scope_freq: peak below MIN_BIN         */
    SCOPE_WHY_FREQ_NOT_SHARP,      /* scope_freq: torn / not one tone        */
    SCOPE_WHY_FEW_CROSSINGS,       /* < 2 mid-level crossings: no period     */

    /* Cursors */
    SCOPE_WHY_CURSOR_SAME_COL,     /* 1/dt with dx == 0                      */
    SCOPE_WHY_CURSOR_NO_SCALE,     /* "px": no trace scale under both cursors */

    /* Controls */
    SCOPE_WHY_NOT_APPLIED,         /* "NOT SET": the hardware write was refused */

    /* AUTO (scope_autoset) */
    SCOPE_WHY_AUTO_RUNNING,
    SCOPE_WHY_AUTO_NO_SIGNAL,
    SCOPE_WHY_AUTO_NO_CHANNEL,
    SCOPE_WHY_AUTO_TOO_BIG,
    SCOPE_WHY_AUTO_OFF_CENTRE,
    SCOPE_WHY_AUTO_UNSETTLED,
    SCOPE_WHY_AUTO_RANGE_NONE,
    SCOPE_WHY_AUTO_AMP_SMALL,
    SCOPE_WHY_AUTO_RANGE_OSC,
    SCOPE_WHY_AUTO_TB_ROUGH,
    SCOPE_WHY_AUTO_TB_SLOW,
    SCOPE_WHY_AUTO_TB_FAST,
    SCOPE_WHY_AUTO_TB_BAND,
    SCOPE_WHY_AUTO_TB_BOUNCE,
    SCOPE_WHY_AUTO_TB_UNVERIFIED,
    SCOPE_WHY_AUTO_ALIAS,
    SCOPE_WHY_AUTO_TRIG_SOFT,
    SCOPE_WHY_AUTO_TRIG_CLAMPED,

    SCOPE_WHY_COUNT
} scope_why_t;

/* Line 0 or 1 of a cause's text. Never NULL: "" for an absent second line,
 * for SCOPE_WHY_OK, and for an out-of-range cause or line. */
const char *scope_why_line(scope_why_t why, unsigned line);

/* ── classifiers: give each exactly what the renderer used ───────────────── */

/* Volts/div label (status bar, V/div popup): "--" -> CAL_NONE, "~" ->
 * CAL_PROVISIONAL, a plain x10 label -> PROBE_RATIO, else OK. */
scope_why_t scope_why_vdiv(uint8_t ch, uint8_t range_idx, probe_t probe);

/* H= label: "--" -> RATE_NONE, "~" -> RATE_PROVISIONAL, else OK. */
scope_why_t scope_why_timebase(uint8_t code);

/* Vpp / Vrms / CH2pp. `have_capture` is the renderer's fpga_data_ready();
 * `clipped` from scope_why_record_clipped() on the same record. Order: no
 * data, then "cnt" (CAL_NONE), then CLIPPED (a volts figure that is a lower
 * bound), then PROVISIONAL, then the x10 caveat. */
scope_why_t scope_why_amplitude(bool have_capture, bool ch_enabled,
                                uint8_t ch, uint8_t range_idx, probe_t probe,
                                bool clipped);

/* Freq badge / any spectral Hz. `answered` and `*fr` are scope_freq's return
 * and diagnostics for that record (fr may be NULL when it was not run);
 * `display_code` labels the axis, `fpga_code` is fpga_acq_rate_idx_get(). */
scope_why_t scope_why_freq(bool have_capture, bool ch_enabled,
                           uint8_t display_code, uint8_t fpga_code,
                           bool answered, const scope_freq_t *fr);

/* Per badge. Seconds need Freq; "Nsmp" carries freq_why (why no Hz); "--"
 * means no period at all. */
scope_why_t scope_why_period(bool have_capture, bool ch_enabled,
                             bool freq_answered, scope_why_t freq_why,
                             const scope_measure_t *m);

/* Duty badge: "--" on a flat record (level_valid false). */
scope_why_t scope_why_duty(bool have_capture, bool ch_enabled,
                           const scope_measure_t *m);

/* A cursor readout as scope_cursor computed it. dx_px is the column delta
 * (for 1/dt); `probe` the channel's probe for a dV in volts. */
scope_why_t scope_why_cursor(const scope_cursor_reading_t *r, int32_t dx_px,
                             probe_t probe);

/* FFT frequency axis / peak header: Hz only on a measured code in force. */
scope_why_t scope_why_fft(uint8_t display_code, uint8_t fpga_code);

/* The most useful single reason for an AUTO result (status + flags). */
scope_why_t scope_why_autoset(const scope_autoset_out_t *out);

/* Popup title for an AUTO status, e.g. "AUTO done"; fits the 200 px popup in
 * font_large. */
const char *scope_why_autoset_title(scope_autoset_status_t st);

/* Clip test shared with AUTOSET: >= SCOPE_AUTOSET_CLIP_MIN body samples (after
 * SCOPE_RECORD_HEAD_SKIP) at <= SCOPE_AUTOSET_RAIL_LO or >= ..._RAIL_HI. */
bool scope_why_record_clipped(const uint8_t *rec, uint16_t n);

#ifdef __cplusplus
}
#endif

#endif /* SCOPE_WHY_H */
