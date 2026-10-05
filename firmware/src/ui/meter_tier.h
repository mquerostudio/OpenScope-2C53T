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

/*
 * Next (dir > 0) or previous (dir < 0) function from `from` that
 * meter_submode_available() offers, wrapping; `from` itself when there is
 * none (a build without the selector: only DC volts). An out-of-range `from`
 * steps from 0.
 */
uint8_t meter_submode_step(uint8_t from, int8_t dir, bool submodes_selectable);

/*
 * The function keys (LEFT/RIGHT in the meter today) and the transition they
 * start. With FPGA_METER_SUBMODES a function change is a real transition: it
 * restarts the meter SoC and waits for it, blocking the calling task about
 * 1.4 s (1380 ms on unit #2, EXP-205 5a) and up to about 5 s on a wake
 * timeout (3000 ms wait + 200 ms settle + 5 x 300 ms selector tries + the
 * 20 ms settles, fpga.c fpga_apply_meter_transition). Three things must not
 * start another one:
 *
 *   AUTO_RUNNING  the AUTO scan owns the function: its task runs its own
 *                 transitions (meter_autoselect.c), and the transition is not
 *                 re-entrant (a plain busy flag; transport suspend/resume
 *                 would interleave).
 *   BUSY          a transition is running in another task (AUTO, the shell).
 *   STALE         the key was queued while the PREVIOUS change blocked the
 *                 input task. The key queue carries no timestamps, and the
 *                 busy flag is already clear when such a key is dequeued, so
 *                 "refuse while busy" never catches it: auto-repeat keeps
 *                 queueing every 150 ms (button_scan.c) and each stale key
 *                 would become one more ~1.5 s transition. A key that arrives
 *                 within METER_FN_KEY_STALE_MS of the previous change's end is
 *                 taken as queued during it and dropped. Held, the key still
 *                 steps, about once per transition + 0.3 s; released, it
 *                 stops after the change in progress.
 *
 * Pure: the caller passes the times (ms, any wrapping uint32 clock).
 */
#define METER_FN_KEY_STALE_MS 300u   /* 2 x the 150 ms auto-repeat interval */

typedef enum {
    METER_FN_KEY_ACCEPT = 0,
    METER_FN_KEY_AUTO_RUNNING,
    METER_FN_KEY_BUSY,
    METER_FN_KEY_STALE,
    METER_FN_KEY_NO_OTHER,     /* step found no other available function */
} meter_fn_key_t;

meter_fn_key_t meter_fn_key_gate(bool transition_busy, bool autoscan_running,
                                 bool have_last_change, uint32_t now_ms,
                                 uint32_t last_change_done_ms);

/*
 * Entering the meter from the menu (and a settings reset while in it) runs a
 * transition of its own. Before it, wait until nothing else is transitioning
 * -- the transition is not re-entrant (a plain busy flag; the transport
 * suspend/resume would interleave):
 *   - an AUTO scan left mid-way: MENU's cancel is cooperative
 *     (meter_autoselect_cancel() only sets a flag, polled every 100 ms between
 *     steps and never inside a transition), and on a cancel with the meter
 *     current again the scan runs one more transition back to the original
 *     function;
 *   - a transition already running in another task (the scan, the shell).
 * Worst case: the scan's transition plus its revert, each up to ~4.7 s on a
 * SoC wake timeout, plus one 100 ms cancel poll. Past METER_ENTRY_TIMEOUT_MS
 * the caller gives up and runs no transition (never two at once); the other
 * owner's transition sets the function it chose.
 *
 * Pure: the caller polls every METER_ENTRY_POLL_MS (checking in with the
 * health monitor, whose deadline is 2 s) and passes the time waited so far.
 */
#define METER_ENTRY_POLL_MS          20u
#define METER_ENTRY_TRANSITION_MAX_MS 4700u  /* 3000 wake + 200 + 5 x 300 */
#define METER_ENTRY_TIMEOUT_MS       12000u

typedef enum {
    METER_ENTRY_GO = 0,      /* nothing else is transitioning: run it now   */
    METER_ENTRY_WAIT,        /* poll again after METER_ENTRY_POLL_MS        */
    METER_ENTRY_TIMEOUT,     /* still busy after the bound: run nothing     */
} meter_entry_step_t;

meter_entry_step_t meter_entry_step(bool autoscan_running, bool transition_busy,
                                    uint32_t waited_ms);

/* Popup text for a refused function key (<= 16 chars); "" for ACCEPT and
 * STALE (a dropped repeat says nothing). Never NULL. */
const char *meter_fn_key_text(meter_fn_key_t result);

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
