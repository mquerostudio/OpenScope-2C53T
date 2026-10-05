/*
 * OpenScope 2C53T - The coupling control above the relay writer.
 * See coupling_row.h.
 */

#include "coupling_row.h"
#include "scope_state.h"

#include <stdio.h>

/* Per channel: the last coupling request the relay refused (the value asked
 * for + 1; 0 = none). Cleared by the next request that lands. */
static uint8_t g_refused[2];

static channel_state_t *chan(uint8_t ci)
{
    scope_state_t *ss = scope_state_get();
    return ci ? &ss->ch2 : &ss->ch1;
}

bool coupling_row_set(uint8_t ci, uint8_t v)
{
    if (ci > 1u) return false;
    /* GND (and anything past it) is refused here, before the writer: the
     * writer refuses it too, but this file must not depend on that. */
    if (v < COUPLING_ROW_OPTIONS && fpga_apply_coupling(ci, v)) {
        chan(ci)->coupling = (coupling_t)v;
        g_refused[ci] = 0u;
        return true;
    }
    g_refused[ci] = (uint8_t)((v < COUPLING_COUNT ? v : COUPLING_GND) + 1u);
    return false;
}

const char *coupling_row_label(uint8_t ci, uint8_t v, char *buf, size_t n)
{
    const char *now = (v < COUPLING_COUNT) ? coupling_labels[v] : "?";
    if (ci > 1u || g_refused[ci] == 0u || buf == NULL || n == 0u) return now;
    /* Report the relay, not the intent: the label kept its value. */
    snprintf(buf, n, "%s  %s NOT SET", now, coupling_labels[g_refused[ci] - 1u]);
    return buf;
}

uint8_t coupling_row_refused(uint8_t ci)
{
    return (ci > 1u) ? 0u : g_refused[ci];
}
