/*
 * OpenScope 2C53T - Input Handler
 *
 * Processes debounced button presses and dispatches actions
 * based on current device mode. Extracted from main.c to keep
 * the input task thin and the button logic testable.
 */

#ifndef INPUT_HANDLER_H
#define INPUT_HANDLER_H

#include "ui.h"
#include "FreeRTOS.h"
#include "queue.h"

/*
 * Handle a debounced button press.
 *
 * Reads the current device mode, scope state, and settings state
 * to determine the appropriate action. Sends display commands
 * via the provided queue.
 *
 * Returns the display command sent (or 0 if none).
 */
uint8_t input_handle_button(button_id_t button, QueueHandle_t display_queue);

/*
 * AUTO (autoset) in the scope time view runs over several records, split
 * across two tasks (src/ui/scope_autoset_run.h, docs/ux-phase-1/scope-logic.md):
 *
 *   input_autoset_display_service()  DISPLAY task, once per loop: measures
 *       the committed records and runs the decision step. Never writes the
 *       FPGA or scope_state.
 *   input_autoset_idle_service(dq)   INPUT task, every pass of its loop
 *       (<= 100 ms): applies a finished pass with the keys' own writers,
 *       ends the session, or times out a pass that waited too long.
 *
 * Both return at once while no AUTO is running.
 */
void input_autoset_display_service(void);
void input_autoset_idle_service(QueueHandle_t display_queue);

/* True while an AUTO session runs (the hint strip says "any key:Cancel"). */
bool input_autoset_active(void);

#endif /* INPUT_HANDLER_H */
