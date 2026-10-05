/*
 * OpenScope 2C53T - the multimeter's key map. See meter_keys.h.
 *
 * Every hint names only keys whose plan acts on that layout/page, and every
 * key that acts is reachable from some hint or is a global one (MENU);
 * tests/test_meter_keys.c checks both directions token by token.
 */

#include "meter_keys.h"

#include <stddef.h>
#include <string.h>

static meter_key_plan_t plan(uint8_t what, int dir, const char *why)
{
    meter_key_plan_t p = { what, (int8_t)dir, why };
    return p;
}

meter_key_plan_t meter_key_plan(button_id_t b, uint8_t layout, uint8_t fuse_view)
{
    const bool fuse = (layout == METER_LAYOUT_FUSE);

    switch (b) {
    case BTN_MENU:
        return plan(METER_DO_MENU, 0, NULL);
    case BTN_OK:
        return plan(METER_DO_VIEW, 0, NULL);

    case BTN_LEFT:
    case BTN_RIGHT: {
        const int dir = (b == BTN_RIGHT) ? 1 : -1;
        return plan(fuse ? METER_DO_FUSE_TYPE : METER_DO_FUNCTION, dir, NULL);
    }

    case BTN_UP:
    case BTN_DOWN:
        if (!fuse) return plan(METER_DO_REFUSE, 0, "Not used here");
        if (fuse_view == FUSE_VIEW_SCAN) {
            /* The threshold is a number: UP raises it. The old binding
             * called fuse_prev_rating() on UP here, which LOWERED it
             * (ui-map 2026-10-02, section 2). */
            return plan(METER_DO_FUSE_RATING, (b == BTN_UP) ? 1 : -1, NULL);
        }
        /* A list on screen: UP goes to the previous (higher) entry, as the
         * old binding did. */
        return plan(METER_DO_FUSE_RATING, (b == BTN_UP) ? -1 : 1, NULL);

    case BTN_SELECT:
        return plan(fuse ? METER_DO_FUSE_PAGE : METER_DO_CLEAR, 0, NULL);

    case BTN_PRM:
        /* REL (meter.md section 4: PRM did nothing in the meter). The fuse
         * tester reads the live millivolts, never a REL difference. */
        return fuse ? plan(METER_DO_REFUSE, 0, "Not in Fuse view")
                    : plan(METER_DO_REL, 0, NULL);
    case BTN_TRIGGER:
        /* HOLD, as before (design doc section 5: "HOLD como hoy"). The fuse
         * tester draws no held value. */
        return fuse ? plan(METER_DO_REFUSE, 0, "Not in Fuse view")
                    : plan(METER_DO_HOLD, 0, NULL);

    case BTN_CH1:
    case BTN_CH2:
        return plan(METER_DO_REFUSE, 0, "Scope: MENU > Mode");
    case BTN_MOVE:
        return plan(METER_DO_REFUSE, 0, "Not used here");

    default:
        /* AUTO (function scan), SAVE (debug overlay), POWER: the general
         * switch in input_handler.c. */
        return plan(METER_DO_NONE, 0, NULL);
    }
}

const char *meter_key_hint(uint8_t layout, uint8_t fuse_view)
{
    if (layout == METER_LAYOUT_FUSE) {
        return (fuse_view == FUSE_VIEW_SCAN)
               ? "L/R:Type UP/DN:Thresh SEL:Page OK:View"
               : "L/R:Type UP/DN:Rating SEL:Page OK:View";
    }
    return "L/R:Func OK:View PRM:Rel TRIG:Hold SEL:Clr";
}

uint8_t meter_next_layout(uint8_t layout)
{
    if (layout >= METER_LAYOUT_COUNT) return METER_LAYOUT_FULL;
    return (uint8_t)((layout + 1u) % METER_LAYOUT_COUNT);
}

size_t meter_why_line(char *out, size_t n, const char *tag, const char *why)
{
    if (out == NULL || n == 0u) return 0u;
    out[0] = '\0';
    if (tag == NULL || tag[0] == '\0' || why == NULL) return 0u;
    const size_t lt = strlen(tag), lw = strlen(why);
    if (lt + 2u + lw + 1u > n) return 0u;
    memcpy(out, tag, lt);
    out[lt] = ':';
    out[lt + 1u] = ' ';
    memcpy(out + lt + 2u, why, lw + 1u);
    return lt + 2u + lw;
}
