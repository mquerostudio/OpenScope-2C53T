/*
 * OpenScope 2C53T - Button Matrix Scan Driver
 *
 * Hardware-verified bidirectional 4x3 GPIO matrix scan for the
 * FNIRSI 2C53T's 15 physical buttons. Runs in the TMR3 ISR with a
 * 70-tick debounce, the stock firmware's 0x46 threshold. The tick RATE
 * is not measured (500 Hz or 1 kHz, see "Scan tick rate" in
 * button_scan.c), so everything below is stated in ticks first.
 *
 * Matrix pins:
 *   Rows: PA7, PB0, PC5, PE2
 *   Cols: PA8, PC10, PE3
 *   Passive: PC8 (POWER), PB7 (PRM), PC13 (UP)
 *
 * Usage:
 *   button_scan_init(queue_handle);  // configure before starting scheduler
 *   button_scan_start();             // enable TMR3 ISR from a task
 *
 * Host tests compile button_scan.c with -DBUTTON_SCAN_HOST_TEST, which
 * leaves only the pure debounce/repeat/acceleration logic (no HAL, no
 * FreeRTOS). See tests/test_button_scan.c.
 */

#ifndef BUTTON_SCAN_H
#define BUTTON_SCAN_H

#include <stdbool.h>
#include <stdint.h>
#ifndef BUTTON_SCAN_HOST_TEST
#include "at32f403a_407.h"
#include "FreeRTOS.h"
#include "queue.h"
#endif
#include "ui.h"  /* for button_id_t */

/* Keys scanned per tick, in the bit order of button_scan_get_raw(). */
#define BUTTON_SCAN_KEYS  15

#ifndef BUTTON_SCAN_HOST_TEST
/*
 * Initialize TMR3 and configure GPIO for matrix scanning.
 * Confirmed button presses are sent as button_id_t values to the
 * provided FreeRTOS queue.
 */
void button_scan_init(QueueHandle_t button_queue);
void button_scan_start(void);

/* Inject a debounced press (button_id_t 1..15) from task context.
 * Returns false if the queue is missing or full (never blocks).
 * An injected press always has repeat ordinal 0 (see below). */
bool button_scan_inject(uint8_t id);

/*
 * Get the raw 15-bit scan state (for debug display).
 * Each bit corresponds to a button position (see button_map_confirmed.md).
 */
uint16_t button_scan_get_raw(void);
#endif /* !BUTTON_SCAN_HOST_TEST */

/* ═══════════════════════════════════════════════════════════════════
 * Hold-to-accelerate (UX phase 1, piece 9)
 *
 * The queue still carries a bare button_id_t, exactly as before: every
 * consumer receives the same events at the same ticks. What is new is a
 * side value per key, the REPEAT ORDINAL of the event most recently
 * queued for that key:
 *
 *   0   the confirmed press (also every injected/remote press)
 *   n   the n-th auto-repeat of a held UP/DOWN/LEFT/RIGHT (1, 2, ...),
 *       saturating at 255. Other keys never repeat, so they always read 0.
 *
 * The ISR stores the ordinal immediately BEFORE it queues the event, and
 * button_scan_inject() stores 0 before it queues, so the input task, when
 * it calls button_event_repeats(id) while handling a dequeued `id`, reads
 * that event's ordinal. The one inexact case: if the consumer lags a full
 * repeat interval and a newer event for the same key is already queued,
 * it reads the newer (larger) ordinal of the same hold. It never reads a
 * value from a different hold except 0 (a fresh press), so the error is
 * at most "one repeat ahead". Byte stores/loads are single-copy atomic on
 * the Cortex-M4, so no critical section is needed on either side.
 *
 * Whether to accelerate is the CONSUMER's decision. Cursors, trigger
 * level/position, siggen frequency and offsets may; the V/div and
 * time/div ladders must not (one press = one ladder rung).
 * ═══════════════════════════════════════════════════════════════════ */

/* Repeat ordinal of the most recent event queued for `id` (see above).
 * Out-of-range ids read 0. Safe to call from task context at any time. */
uint8_t button_event_repeats(button_id_t id);

/*
 * Suggested step multiplier for a held key: 1, 2, 5 or 10.
 *
 * Thresholds are in repeat ordinals, because that is what the ISR counts.
 * Ordinal n is queued (250 + 75*(n-1)) scan ticks after the confirmed
 * press. The tick rate is PROVISIONAL (500 Hz per the TMR3 register
 * comment, 1 kHz if the AT32 doubles the APB1 timer clock; unmeasured),
 * so the time column is given for both:
 *
 *   ordinal    step   after the press @500 Hz   @1 kHz
 *   0..4        x1     0 .. 0.95 s               0 .. 0.475 s
 *   5..10       x2     1.10 .. 1.85 s            0.55 .. 0.925 s
 *   11..17      x5     2.00 .. 2.90 s            1.00 .. 1.45 s
 *   18..255     x10    3.05 s ..                 1.525 s ..
 *
 * (The press itself is confirmed 70 ticks after first contact:
 * 140 ms @500 Hz, 70 ms @1 kHz.)
 */
uint8_t button_accel_step(uint8_t repeats);

/*
 * The per-tick debounce + auto-repeat state machine, pure (no globals, no
 * HAL), so the ISR and the host test run the same code.
 *
 * One call = one scan tick for all BUTTON_SCAN_KEYS keys. `down` has bit i
 * set while key i reads pressed this tick. `debounce` and `repeat` are the
 * per-key state, owned by the caller (the ISR keeps them static, zeroed).
 * Returns the mask of keys that emit an event this tick; for each one,
 * `ordinal[i]` receives its repeat ordinal (0 = the confirmed press).
 * Entries of keys that do not emit are left untouched.
 */
uint16_t button_debounce_tick(uint16_t down,
                              uint8_t debounce[BUTTON_SCAN_KEYS],
                              uint16_t repeat[BUTTON_SCAN_KEYS],
                              uint8_t ordinal[BUTTON_SCAN_KEYS]);

#endif /* BUTTON_SCAN_H */
