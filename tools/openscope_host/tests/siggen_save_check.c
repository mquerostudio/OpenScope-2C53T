/* Premise 3, generator half (test_gate_premises.py): SAVE in siggen mode
 * writes nothing. The MCP gate lets SAVE through in siggen mode
 * (mcp_server.py SAVE_HARMLESS_MODES) only while the generator's own key map,
 * siggen_form.c siggen_key_plan(), refuses BTN_SAVE on every row and at every
 * hold multiplier, and siggen_ui_key() runs that refusal as a popup that
 * changes nothing. Compiled against the firmware's own siggen_form.c (or a
 * mutated copy, from the Python side). Exit status = number of failures. */
#include <stdio.h>
#include <string.h>
#include "siggen_ui.h"
#include "signal_gen.h"

int main(void)
{
    int bad = 0;
    for (int row = 0; row < SIGGEN_ROW_COUNT; row++) {
        for (unsigned k = 0; k <= 10u; k++) {
            const siggen_key_plan_t p = siggen_key_plan(BTN_SAVE, (siggen_row_t)row, (uint8_t)k);
            if (p.what != SIGGEN_DO_REFUSE || p.why == NULL ||
                strcmp(p.why, "SAVE: scope only") != 0) {
                printf("row %d x%u: SAVE plan is %u (%s), not the refusal\n",
                       row, k, (unsigned)p.what, p.why ? p.why : "NULL");
                bad++;
            }
        }
    }
    const bool on_before = siggen_get_config()->output_enabled;
    const char *popup = NULL;
    const siggen_key_result_t r = siggen_ui_key(BTN_SAVE, 1, &popup);
    if (r != SIGGEN_KEY_POPUP || popup == NULL) {
        printf("siggen_ui_key(SAVE) = %d, popup %s: not handled as a refusal\n",
               (int)r, popup ? popup : "NULL");
        bad++;
    }
    if (siggen_get_config()->output_enabled != on_before) {
        printf("SAVE changed the output state\n");
        bad++;
    }
    printf("%s\n", bad ? "FAIL" : "OK");
    return bad;
}
