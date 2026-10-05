/*
 * OpenScope 2C53T - The coupling control above the relay writer.
 *
 * Upstream EXP-70 made fpga_apply_coupling() the ONE writer of the PD12/PD13
 * AC/DC relays, with readback. This is the piece every caller that changes a
 * channel's coupling LABEL goes through (Menu > Channel > Coupling, and the
 * bench shell's `fpga scope coupling-set`), so the rule lives in one place:
 * the label moves only when the relay did; a refusal is remembered and the
 * row reports it ("DC  AC NOT SET": the relay, then the refused intent).
 *
 * Also the 20 MHz limit row's fixed answer: upstream EXP-70 found no hardware
 * path, so the row is greyed with this reason and reads "n/a".
 *
 * PURE C (scope_state.h only), host-tested by tests/test_coupling_row.c with
 * a stub writer. Channel index ci is 0-based (0 = CH1), like
 * fpga_apply_coupling() and unlike fpga_apply_vdiv().
 */

#ifndef COUPLING_ROW_H
#define COUPLING_ROW_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

/* DC and AC only: the relay is two-state and no ground path for the input
 * is known (upstream EXP-70), so GND is never offered nor written. */
#define COUPLING_ROW_OPTIONS    2u

#define COUPLING_ROW_BW_REASON  "No hardware path known (EXP-70)"
#define COUPLING_ROW_BW_VALUE   "n/a"

/* Declared in drivers/fpga.h (the firmware's definition). Repeated here so
 * this file links on the host against a stub; menu_tree.c includes both
 * headers, so the compiler checks the two declarations agree. */
bool fpga_apply_coupling(uint8_t ch, uint8_t coupling);

/* Ask for coupling v (a coupling_t) on channel ci. Calls the relay writer
 * (never for GND or an out-of-range value); on success sets the channel's
 * coupling label and clears the refusal, otherwise leaves the label alone
 * and records the refusal. Returns whether the relay took it. */
bool coupling_row_set(uint8_t ci, uint8_t v);

/* The row's value text for label v of channel ci: the label, plus
 * "  <asked> NOT SET" while the last request for that channel was refused.
 * Returns a literal or buf. */
const char *coupling_row_label(uint8_t ci, uint8_t v, char *buf, size_t n);

/* The refused value + 1 for channel ci, 0 = none (tests, shell). */
uint8_t coupling_row_refused(uint8_t ci);

#endif /* COUPLING_ROW_H */
