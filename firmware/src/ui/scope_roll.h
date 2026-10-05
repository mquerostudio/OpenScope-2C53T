/*
 * OpenScope 2C53T - Roll mode: where it would apply, and why this image
 * cannot do it (UX phase 1, piece 20).
 *
 * PURE, header-only: no HAL. menu_tree.c greys Menu > Display > Roll with
 * scope_roll_refusal(); tests/test_scope_roll.c pins the threshold against the
 * real measured timebase table.
 *
 * WHERE ROLL WOULD APPLY (the threshold, from the measured table)
 * ----------------------------------------------------------------
 * A triggered record is 1024 samples. At the slow end of the measured ladder
 * (scope_timebase.c) one record takes
 *
 *     0x12  2,494.9 S/s   0.41 s      0x13  1,250.4 S/s   0.82 s
 *     0x14    500.2 S/s   2.05 s
 *
 * to fill, before the FPGA's own ~189 ms hold and the wait for a crossing
 * (EXP-53). Past ~0.5 s per record the screen updates slower than twice a
 * second and a slow signal is better shown scrolling, which is what stock does
 * at its slow timebases (docs/bench_plan_2026-08-14.md, Step 2). So roll is
 * wanted where the record takes >= SCOPE_ROLL_MIN_RECORD_S to fill AND the
 * rate is MEASURED: a scroll speed is a rate, and a code without a measured
 * rate (0x00-0x05) cannot define one. Today: 0x13 and 0x14.
 *
 * WHY THIS IMAGE CANNOT FEED IT
 * ----------------------------
 * A rolling trace needs CONTIGUOUS samples. The warm-handoff acquisition loop
 * (fpga.c fpga_warmtest_acq_task, the only one guest-coldtrace* creates) reads
 * whole 1024-sample records with opcodes 0x04/0x05. Consecutive records are
 * separated by the FPGA's hold and trigger wait, by an unmeasured gap, so
 * appending them would draw a continuous line through time that was never
 * captured. The stock 5-byte roll read exists only as a stub in the other,
 * stock-shaped loop (fpga_acquisition_task, `case 2`: the bytes are read and
 * dropped, "TODO"), which this image does not create, and the register setup
 * that would put the FPGA in roll mode has never been validated here. One
 * candidate path, untested: poll the FPGA's rolling buffer (the reads that
 * find no PC0 strobe) and splice by overlap. Until one is measured, the row
 * is greyed with this reason rather than faked.
 *
 * src/ui/roll_mode.c (the circular buffer and its renderer) is kept for that
 * day; nothing instantiates its 1.3 KB roll_state_t.
 */

#ifndef SCOPE_ROLL_H
#define SCOPE_ROLL_H

#include <stdbool.h>
#include <stdint.h>

/* Seconds a record must take to fill before roll is the better display. */
#define SCOPE_ROLL_MIN_RECORD_S  0.5f
#define SCOPE_ROLL_RECORD_N      1024.0f

/* Does this build have a contiguous-sample feed for a rolling trace? */
#ifndef SCOPE_ROLL_FEED
#define SCOPE_ROLL_FEED 0
#endif

/* `rate` in S/s (0 = unknown) and whether it is MEASURED (not provisional). */
static inline bool scope_roll_wanted(float rate, bool measured)
{
    if (!measured || rate <= 0.0f) return false;
    return (SCOPE_ROLL_RECORD_N / rate) >= SCOPE_ROLL_MIN_RECORD_S;
}

/* Why Menu > Display > Roll cannot be switched on, or NULL. */
static inline const char *scope_roll_refusal(void)
{
#if SCOPE_ROLL_FEED
    return NULL;
#else
    return "No roll feed: records are not contiguous";
#endif
}

#endif /* SCOPE_ROLL_H */
