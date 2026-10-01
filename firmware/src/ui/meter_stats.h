/*
 * OpenScope 2C53T - meter MIN / MAX / AVG / P-P model
 *
 * Pure: no LCD, no FreeRTOS, no AT32 headers (make test-meter-stats links the
 * same object the firmware does). meter_ui.c owns the one instance.
 *
 * The SoC autoranges inside one function (EXP-206: shorted leads read
 * 0.17 Ohm and a resistor 9.924 kOhm in the same Resistance function; nF and
 * uF in Capacitance), and meter_reading_t.value is in the unit of its
 * unit_suffix. Three rules follow, each one a defect the screen had:
 *
 *   1. Readings are accumulated in the family's base unit (Ohm, F, V, ...),
 *      so a session that moves between Ohm and kOhm compares like with like.
 *      Until 2026-10-02 values were accumulated raw: 0.17 Ohm then 9.924 kOhm
 *      gave "MIN 0.17 kOhm".
 *   2. Only live numbers count. OL, "---" and ERR carry value 0.0 and used to
 *      drag MIN to zero (wishlist T1 #3, the stock defect being repeated).
 *   3. Every statistic prints in ONE unit (one label per layout) at the
 *      resolution of the reading(s) behind it, never finer:
 *        - the display unit is the unit of the finest-resolution reading
 *          seen, stepped up the family's table only if a value would not
 *          fit (|x| >= 1e6 in that unit);
 *        - MIN and MAX print at the resolution of the reading that set them;
 *        - P-P at the coarser of those two;
 *        - AVG at the finest resolution seen.
 *      A first-reading rule (the 2026-10-02 interim fix) lost the short
 *      entirely when the session started on the resistor: 0.17 Ohm became
 *      "0.000 kOhm".
 *
 * A reading's resolution is its quantum q = unit.exp10 - decimals: 9.924 kOhm
 * has q = 3 - 3 = 0 (1 Ohm), 0.17 Ohm has q = 0 - 2 = -2 (0.01 Ohm).
 */

#ifndef METER_STATS_H
#define METER_STATS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "meter_rel.h"

typedef struct {
    float    min_base;    /* family base unit (exp10 0) */
    float    max_base;
    float    mean_base;   /* running mean: no re-normalisation, no overflow */
    uint32_t count;
    uint8_t  family;      /* meter_unit_family_t of every reading counted */
    int8_t   q_min;       /* quantum of the reading that set MIN */
    int8_t   q_max;       /* quantum of the reading that set MAX */
    int8_t   q_finest;    /* finest quantum seen */
    int8_t   exp_finest;  /* unit exp10 of the finest-quantum reading */
    bool     valid;
} meter_stats_t;

typedef enum {
    METER_STAT_MIN = 0,
    METER_STAT_MAX,
    METER_STAT_AVG,
    METER_STAT_PP,
} meter_stat_t;

void meter_stats_reset(meter_stats_t *s);

/*
 * Count one reading. False, and nothing counted, when `v` is not a live
 * number. A reading of another unit family than the session's (a DC volts
 * frame that carries Hz) starts the session over from this reading; the
 * result is still true. *restarted (optional) says whether that happened.
 */
bool meter_stats_add(meter_stats_t *s, const meter_view_t *v, bool *restarted);

/* The unit every statistic prints in ("Ohm", "kOhm", ...); "" before the
 * first reading. */
meter_unit_t meter_stats_display_unit(const meter_stats_t *s);
const char *meter_stats_unit_name(const meter_stats_t *s);

/* One statistic in the display unit. False before the first reading. */
bool meter_stats_value(const meter_stats_t *s, meter_stat_t which, float *out);

/* Decimals that statistic prints at in the display unit (0..4). */
uint8_t meter_stats_decimals(const meter_stats_t *s, meter_stat_t which);

/*
 * One statistic as text, in the display unit at its own resolution (rule 3).
 * Writes "---" and returns false before the first reading, and when the
 * number does not fit (meter_format_fixed refuses |x| >= 1e7).
 */
bool meter_stats_text(const meter_stats_t *s, meter_stat_t which,
                      char *out, size_t n);

#endif /* METER_STATS_H */
