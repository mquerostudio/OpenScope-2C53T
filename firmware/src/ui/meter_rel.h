/*
 * OpenScope 2C53T - meter REL (relative) model, units and fixed-point text
 *
 * REL zeroes the meter on the reading it shows now and then displays the
 * difference from it: null the test-lead resistance before measuring a small
 * resistor, watch a supply sag from where it started.
 *
 * Pure: no LCD, no FreeRTOS, no AT32 headers (make test-meter-rel links the
 * same object the firmware does). meter_ui.c owns the one instance and the
 * locking; the key binding calls meter_ui_rel_toggle() (see meter_ui.h).
 *
 * Three rules, each one a defect the previous REL had:
 *   1. It arms only on a live numeric reading of the current function. With
 *      nothing to zero against it refuses and says so (the old code silently
 *      took 0.0 as the reference and then showed "REL" over a raw reading).
 *   2. The reference keeps its unit. meter_reading_t.value is in the unit of
 *      unit_suffix ("9.924" kOhm, "0.17" Ohm), and the SoC autoranges, so a
 *      reference taken in Ohm must be converted before it is subtracted from
 *      a reading in kOhm.
 *   3. The difference is shown at the resolution of the reading it is
 *      computed from (its own decimals), rounded, never padded or cut to a
 *      fixed two places.
 */

#ifndef METER_REL_H
#define METER_REL_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "meter_data.h"

/* ── Units ──────────────────────────────────────────────────────────── */

typedef enum {
    METER_UNIT_FAMILY_NONE = 0,
    METER_UNIT_FAMILY_VOLT,
    METER_UNIT_FAMILY_AMP,
    METER_UNIT_FAMILY_OHM,
    METER_UNIT_FAMILY_FARAD,
    METER_UNIT_FAMILY_CELSIUS,
    METER_UNIT_FAMILY_HERTZ,
} meter_unit_family_t;

typedef struct {
    uint8_t family;   /* meter_unit_family_t */
    int8_t  exp10;    /* power of ten against the family's base unit */
} meter_unit_t;

/* Parse a decoder unit suffix ("mV", "kOhm", "uF", "C"...). False for "",
 * NULL or anything not in the table. */
bool meter_unit_parse(const char *suffix, meter_unit_t *out);

/* Inverse of meter_unit_parse(); "" when the pair is not in the table. */
const char *meter_unit_name(meter_unit_t unit);

/* Convert v from one unit to another of the same family. False (out left
 * untouched) when the families differ or either unit is unknown. */
bool meter_unit_convert(float v, meter_unit_t from, meter_unit_t to, float *out);

/* The next larger unit of the same family in the table ("Ohm" -> "kOhm",
 * "nF" -> "uF"). False when `unit` is already the largest one. */
bool meter_unit_next_larger(meter_unit_t unit, meter_unit_t *out);

/* ── Text ───────────────────────────────────────────────────────────── */

/* Digits after the decimal point in a display string ("1.6144" -> 4,
 * "2168" -> 0, "0.17" -> 2). */
uint8_t meter_display_decimals(const char *display_str);

/*
 * Fixed-point text with round-half-away-from-zero, no "-0.00", no exponent.
 * decimals is capped at 4. Returns false (out = "") when |v| >= 1e7, v is not
 * finite, or the text does not fit in n bytes.
 */
bool meter_format_fixed(char *out, size_t n, float v, uint8_t decimals);

/* ── A reading as the screen shows it ───────────────────────────────── */

typedef struct {
    float        value;     /* in `unit` */
    meter_unit_t unit;
    uint8_t      decimals;  /* resolution the meter printed it at */
    bool         numeric;   /* a live number; false for OL, ---, ERR, stale */
} meter_view_t;

/*
 * The live reading of `submode`, or numeric=false when there is none: the
 * reading must be valid, belong to `submode`, be METER_RESULT_NORMAL and
 * carry a known unit.
 */
void meter_view_from_reading(const meter_reading_t *r, uint8_t submode,
                             meter_view_t *out);

/* ── REL ────────────────────────────────────────────────────────────── */

typedef struct {
    float        ref_value;  /* in ref_unit */
    meter_unit_t ref_unit;
    uint8_t      submode;    /* function the reference belongs to */
    bool         active;
} meter_rel_t;

typedef enum {
    METER_REL_ARMED = 0,       /* reference taken, REL on */
    METER_REL_CLEARED,         /* REL off */
    METER_REL_NO_READING,      /* refused: no live number to zero against */
    METER_REL_NOT_HERE,        /* refused: Continuity / Diode */
} meter_rel_result_t;

void meter_rel_clear(meter_rel_t *rel);

/* Arm on `now` (re-zero if already armed). Leaves `rel` untouched when it
 * refuses. */
meter_rel_result_t meter_rel_capture(meter_rel_t *rel, const meter_view_t *now,
                                     uint8_t submode);

/* The REL key: clear when armed, otherwise capture. */
meter_rel_result_t meter_rel_toggle(meter_rel_t *rel, const meter_view_t *now,
                                    uint8_t submode);

/* Clear when the function changed under an armed reference. True if it
 * cleared. */
bool meter_rel_follow_submode(meter_rel_t *rel, uint8_t submode);

/*
 * now - reference, in now's unit and at now's decimals. False when REL is
 * off, `now` is not a live number, or the reference does not belong to
 * `submode` / now's unit family; the screen then shows the reading itself.
 */
bool meter_rel_delta(const meter_rel_t *rel, const meter_view_t *now,
                     uint8_t submode, meter_view_t *delta);

/* Popup text for a REL key press (<= 16 chars). Never NULL. */
const char *meter_rel_result_text(meter_rel_result_t result);

/* ── What other parts of the screen take from a reading ────────────── */

/*
 * Fill of a fixed-scale bar (0..1) for what the digits show: |v| converted
 * into bar_unit, over bar_fs, clamped. A non-number fills nothing, except
 * an overload (OL), which fills the bar. A reading of another unit family
 * than the bar's fills nothing. Until 2026-10-02 the screen divided
 * reading.value by bar_fs whatever the reading's unit: 2.168 kOhm on a
 * 20 kOhm bar was taken as 2168 and pegged the bar.
 */
float meter_bar_fraction(const meter_view_t *v, bool overload, float bar_fs,
                         const char *bar_unit);

/*
 * The fuse tester's input (fuse_ui.c takes millivolts): a live DC Voltage
 * reading, converted to mV. False for anything else -- another function, OL,
 * "---" -- and the screen then says what it needs. Until 2026-10-02 it was
 * handed reading.value whatever its unit or function: 0.0123 V went in as
 * 0.0123 mV, and a Resistance reading went in as a voltage drop.
 */
bool meter_fuse_input_mv(uint8_t submode, const meter_view_t *v, float *mv);

#endif /* METER_REL_H */
