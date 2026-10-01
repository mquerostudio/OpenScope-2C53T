/*
 * OpenScope 2C53T - per-submode evidence tier for the multimeter
 *
 * What the meter screen (and the menu) may claim about each function, decided
 * by what is on record, not by what the code can reach. Pure: no LCD, no
 * FreeRTOS, no AT32 headers, so the host test links the same object the
 * firmware does (make test-meter-tier).
 *
 * The table and its citations live in meter_tier.c. Change a tier only with
 * an experiment write-up to point at.
 */

#ifndef METER_TIER_H
#define METER_TIER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "meter_data.h"

typedef enum {
    /* A reading decoded by this firmware matched a known input on at least
     * one bench unit. Not a calibration claim: no reference DMM has been
     * across any of these loads (spec meter-in-the-scope-build, S2). */
    METER_TIER_CHECKED = 0,
    /* The meter SoC accepts the function word and answers with that
     * function's frame, but no reading has ever been checked against a known
     * input. The screen shows the number with an UNVERIFIED tag. */
    METER_TIER_UNVERIFIED,
    /* The SoC accepts the function, and this firmware's decoder rejects its
     * frames, so the reading is always "---". */
    METER_TIER_NOT_DECODED,
    /* This build cannot select the function at all: a warm-handoff build
     * without FPGA_METER_SUBMODES no-ops fpga_set_meter_mode(), so the SoC
     * stays in its power-on auto mode and only DC volts are measured
     * (EXP-23). */
    METER_TIER_NOT_IN_BUILD,
} meter_tier_t;

/*
 * Tier of one submode. `submodes_selectable` is the build capability
 * (fpga_meter_submodes_selectable() on the device). Out-of-range submodes
 * report NOT_IN_BUILD.
 */
meter_tier_t meter_submode_tier(uint8_t submode, bool submodes_selectable);

/* Short on-screen tag: "" for CHECKED, else "UNVERIFIED" / "NOT DECODED" /
 * "NOT IN BUILD". Never NULL. */
const char *meter_tier_tag(meter_tier_t tier);

/* One line (<= 40 chars) saying why, for a "why?" popup or the menu. Never
 * NULL. */
const char *meter_submode_why(uint8_t submode, bool submodes_selectable);

/* Whether the menu should offer the function as selectable. */
bool meter_submode_available(uint8_t submode, bool submodes_selectable);

/*
 * REL (relative) is meaningless where the SoC decides the answer itself:
 * Continuity (short/open) and Diode (forward drop). False there and for
 * out-of-range submodes.
 */
bool meter_submode_rel_allowed(uint8_t submode);

/* "N/total" for the function index on the Full layout ("1/11".."11/11").
 * Until 2026-10-02 the screen printed "N/10" over eleven functions and both
 * Capacitance and Temperature as "10/10". Writes "" if it does not fit. */
void meter_submode_index_text(char *out, size_t n, uint8_t submode,
                              uint8_t total);

/*
 * Continuity badge, decided only by what the SoC said:
 *   SHORT  the stock continuity marker / METER_RESULT_CONTINUITY (the caller
 *          passes its latched result as `short_marker`);
 *   OPEN   OL, the SoC's own above-threshold answer (2.2 kOhm -> " 0L ",
 *          EXP-205 5d, EXP-206);
 *   NONE   anything else, including a plain number: shorted leads decode as
 *          a NORMAL 0.17 Ohm with no marker (EXP-206), and the SoC's beep
 *          threshold has never been measured. The old badge said OPEN here.
 */
typedef enum {
    METER_CONT_NONE = 0,
    METER_CONT_SHORT,
    METER_CONT_OPEN,
} meter_cont_badge_t;

meter_cont_badge_t meter_continuity_badge(const meter_reading_t *r,
                                          uint8_t submode, bool short_marker);

#endif /* METER_TIER_H */
