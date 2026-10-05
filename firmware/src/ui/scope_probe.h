/*
 * OpenScope 2C53T — probe attenuation (x1 / x10) applied to displayed volts
 *
 * WHAT THIS IS
 * ------------
 * The one place a displayed voltage picks up the probe factor. Everything the
 * scope prints in volts — the volts/div label, Vpp / Vrms badges, cursor dV,
 * any future level or offset readout — is
 *
 *     ADC counts  x  scope_cal volts-per-count (channel, range)  x  probe factor
 *
 * and this module owns the last term. It owns NO calibration of its own: the
 * gain and its tier come from scope_cal.c unchanged, so the probe can never
 * make an uncalibrated range look calibrated.
 *
 * WHY IT EXISTS
 * -------------
 * scope_state_t has carried `probe` since the start, the settings store
 * persists it (settings_store.c:76/82/110/116) and the Oscilloscope sub-menu
 * cycles it — but until this module nothing that prints a volt read it. A
 * user who set x10 got x1 numbers with no hint that the control was inert:
 * the decorative-control defect (structural audit P1.1). The only place the
 * field reached anything was fpga.c:2121, which ORs 0x10 into the USART gain
 * byte; that path is compiled out of every coldtrace image
 * (fpga_scope_reinit() returns first under FPGA_WARM_HANDOFF_TEST,
 * fpga.c:6410-6416) and its effect on the FPGA in other builds is unknown.
 * So today the probe is a DISPLAY-SIDE factor and nothing else, and this
 * module is that factor.
 *
 * THE RULES (each one is a host test in tests/test_scope_probe.c)
 * ---------------------------------------------------------------
 *   1. At x1 every output is byte-identical to what the instrument printed
 *      before this module existed (scope_cal_range_label for every table
 *      entry). Switching a call site to this module changes nothing until the
 *      user selects x10.
 *   2. The factor multiplies VOLTS only. A range with no calibration stays
 *      "--" / raw ADC counts at x10: counts are measured at the ADC, after the
 *      probe, and multiplying them by 10 would invent a unit.
 *   3. The tier never changes with the probe. '~' means "this range's two
 *      channels disagree" (scope_cal.h); it is present at x10 exactly when it
 *      is present at x1. The probe's own uncertainty is a different statement
 *      and lives in the WHY-NOT text (scope_why.h), not in the tier.
 *   4. An out-of-domain probe value refuses (factor 0 -> no volts), the same
 *      refuse-don't-clamp rule scope_cal applies to channels.
 *
 * WHAT x10 ASSUMES (NOT MEASURED HERE)
 * ------------------------------------
 * A 10:1 probe divides by ten only into the input impedance it was designed
 * for (1 MOhm by convention). This repo has no measurement of the 2C53T's
 * input impedance, so "x10 means exactly ten" is the probe's nominal ratio,
 * not a bench fact. It is applied unmarked because the user declared the
 * probe, and the gap is stated where a user asks why (SCOPE_WHY_PROBE_RATIO).
 * Bench check: same signal through the probe at 1X and at 10X with the
 * matching setting; prediction: the two readings agree within the probe's
 * ratio tolerance (~3%).
 *
 * WHAT CANNOT BE IN VOLTS AT ALL
 * ------------------------------
 * scope_cal is GAIN ONLY ("Not offset", scope_cal.h). The ADC count that
 * means 0 V is wherever DAC1 (CH1) / TMR13 (CH2) last centred it, per range
 * and per unit, and is not calibrated. So an ABSOLUTE trigger level or
 * vertical offset in volts would be invented. What is honest is a count
 * DIFFERENCE (cursor dV, Vpp, a level relative to a reference the caller names
 * and labels, e.g. the record mean): pass that difference to
 * scope_probe_format_counts(). Absolute levels stay in counts until an offset
 * calibration exists.
 *
 * Host-testable: no hardware, no RTOS. See tests/test_scope_probe.c.
 */

#ifndef SCOPE_PROBE_H
#define SCOPE_PROBE_H

#include <stdint.h>

#include "scope_cal.h"
#include "scope_state.h"

#ifdef __cplusplus
extern "C" {
#endif

/* Nominal attenuation of the probe setting: 1.0f for PROBE_1X, 10.0f for
 * PROBE_10X, 0.0f for anything else (refuse rather than clamp). */
float scope_probe_factor(probe_t probe);

/* ── ONE application point (merge with upstream EXP-70, 2026-10-05) ─────
 * Upstream applies the probe factor INSIDE scope_cal_volts_per_count() (and
 * so in scope_cal_volts_per_div / scope_cal_range_label, which the state
 * line, the V/div popups, the badges and scope_cursor_delta_v() all use),
 * reading it through a registered source. That source is
 * scope_probe_state_factor() below -- main.c registers it -- so the factor
 * table above is the only one, and scope_state's probe setting its only home.
 *
 * The helpers that take an EXPLICIT probe (volts_per_count/per_div, tier,
 * range_label, format_counts) therefore start from the BNC-referred gain
 * (scope_cal_mv_per_count(), which the probe never touches) and multiply by
 * THEIR argument once. Building them on scope_cal_volts_per_count() would
 * multiply twice once a source is registered (x100 at x10); the end-to-end
 * test in tests/test_scope_probe.c pins "exactly once" from both sides. */

/* scope_cal's probe source: channel ch's (1 or 2) probe setting in
 * scope_state, as scope_probe_factor() says (1.0f for a channel number
 * outside 1..2). Registered by main.c with scope_cal_set_probe_source(). */
float scope_probe_state_factor(uint8_t ch);

/* BNC volts per count (scope_cal_mv_per_count() / 1000) x the probe factor
 * of `probe`. 0.0f when the range has no calibration or the probe value is
 * out of domain — callers MUST then show counts, exactly as they do for
 * scope_cal. Equal to scope_cal_volts_per_count() whenever `probe` is the
 * channel's own setting and the source is registered. */
float scope_probe_volts_per_count(uint8_t ch, uint8_t range_idx, probe_t probe);

/* Volts per screen division at the probe tip. 0.0f as above. */
float scope_probe_volts_per_div(uint8_t ch, uint8_t range_idx, probe_t probe);

/* The cal tier, unchanged by the probe (rule 3). SCOPE_CAL_NONE when the
 * probe value is out of domain, because no volts can be printed then. */
scope_cal_tier_t scope_probe_tier(uint8_t ch, uint8_t range_idx, probe_t probe);

/*
 * Format a voltage, mV/V ranged, rounded ONCE at the printed resolution:
 *   |v| < 1 V      "643mV"     (whole mV)
 *   |v| < 100 V    "6.43V"     (two decimals; "12.51V")
 *   |v| < 1000 V   "125.1V"    (one decimal)
 *   otherwise      "1234V"
 * Negative values get a leading '-'. The unit switch is decided on the ROUNDED
 * value, so 0.9996 V reads "1.00V", never "1000mV". NaN and |v| >= 1e6 print
 * "--". Integer formatting only (newlib-nano has no float printf). 10 bytes
 * hold every output this instrument can produce.
 */
void scope_probe_format_volts(float v, char *out, uint32_t n);

/*
 * Volts/div label at the probe tip: "643mV", "6.43V" (x10), "~82.15V"
 * (provisional range, leading '~'), or "--" (no calibration — never "0mV",
 * whatever the probe). At x1 identical to scope_cal_range_label() for every
 * table entry. 10 bytes are enough.
 */
void scope_probe_range_label(uint8_t ch, uint8_t range_idx, probe_t probe,
                             char *out, uint32_t n);

/*
 * A signed quantity measured in ADC COUNTS (Vpp, Vrms, a cursor dV, a level
 * relative to a named reference) rendered at the probe tip:
 *   calibrated range   volts, '~' leading on a PROVISIONAL range
 *                      ("1.26V", "~-415mV")
 *   no calibration     the counts themselves, rounded, NOT scaled by the
 *                      probe ("37cnt", "-12cnt")
 * The '~' leads the sign, as in scope_cursor_format(). 12 bytes are enough.
 */
void scope_probe_format_counts(uint8_t ch, uint8_t range_idx, probe_t probe,
                               float counts, char *out, uint32_t n);

#ifdef __cplusplus
}
#endif

#endif /* SCOPE_PROBE_H */
