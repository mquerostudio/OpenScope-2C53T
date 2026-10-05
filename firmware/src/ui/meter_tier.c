/*
 * OpenScope 2C53T - per-submode evidence tier for the multimeter
 *
 * Evidence, per submode (docs/experiments/, all with the AA 55 header and the
 * measured word table of #33 unless noted):
 *
 *   0 DC Voltage   CHECKED.  Unit #1: 1.6158 V auto mode vs a 1.61 V cell
 *                  (EXP-23) and 1.6144 V commanded (EXP-26). Unit #2: Li cell
 *                  3.862 V through this decoder (EXP-205 5d). Unit #3: 3.292 V
 *                  on a 3V3 rail (EXP-60, read on the unit itself). Cells, not
 *                  a reference. So the checked band is 1.6-3.9 V and the
 *                  reason text says so. Open: >10 V (docs/specs/README.md
 *                  lists "DCV >10 V | S1 (known-wrong)"; the only decode above
 *                  10 V on record is a host fixture, test_meter_data.c
 *                  dcv_live_32v, with no known source cited) and the 0.2 V
 *                  class (a 0.200 V source decoded 0.4366 V on unit #1,
 *                  live_dmm_visual_validation_2026_06_05.md; that frame now
 *                  fails closed to "---", test_meter_data.c
 *                  dcv_live_0200_bare_class_bit_fails_closed).
 *   1 AC Voltage   UNVERIFIED. Word 050D accepted, frame signature seen
 *                  (EXP-205 5c); no AC source was ever applied (EXP-205 6.2).
 *                  With a DC source the decoder refuses (MISSING_AC_EVIDENCE).
 *   2..5 currents  UNVERIFIED. Words 0511/0510/0516/0515 accepted, frame
 *                  signatures seen (EXP-205 5c); no current source ever
 *                  (EXP-205 6.2, EXP-206 6.2).
 *   6 Resistance   CHECKED.  Unit #2 through this decoder: 0.17 Ohm short,
 *                  2.169 kOhm, 9.929 kOhm, 297.8 kOhm (EXP-206). Unit #1,
 *                  hand-decoded: 0.014 Ohm short, 10k -> 9.775 kOhm (EXP-27).
 *                  +-5 % parts only.
 *   7 Continuity   CHECKED, one unit. Unit #2: shorted leads 0.17 Ohm, 2.2 kOhm
 *                  -> OL (EXP-206). The SoC's beep threshold is not measured.
 *   8 Diode        NOT DECODED. Word 050E accepted (EXP-205 5c); the decoder's
 *                  family model rejects the frame (reject=1, EXP-206 4) and
 *                  the screen can only show "---".
 *   9 Capacitance  CHECKED, one unit. Unit #2: 10 nF -> 9.64 nF, 10 uF ->
 *                  9.70 uF (EXP-206). mF never on the bench (refused).
 *  10 Temperature  UNVERIFIED. Word 0512 accepted; open probes read 28-30 C,
 *                  which is the SoC's internal sensor (EXP-205 5c, EXP-206 4).
 *                  No thermocouple has ever been attached.
 */

#include "meter_tier.h"

#define METER_TIER_SUBMODE_COUNT 11u

typedef struct {
    uint8_t     tier;     /* meter_tier_t, kept narrow for flash */
    const char *why;
} meter_tier_row_t;

static const meter_tier_row_t meter_tier_rows[METER_TIER_SUBMODE_COUNT] = {
    /* 0  DCV  */ { METER_TIER_CHECKED,     "Checked 1.6-3.9V cells only; no ref DMM" },
    /* 1  ACV  */ { METER_TIER_UNVERIFIED,  "No AC source ever applied" },
    /* 2  DCmA */ { METER_TIER_UNVERIFIED,  "No current source ever applied" },
    /* 3  DCA  */ { METER_TIER_UNVERIFIED,  "No current source ever applied" },
    /* 4  ACmA */ { METER_TIER_UNVERIFIED,  "No current source ever applied" },
    /* 5  ACA  */ { METER_TIER_UNVERIFIED,  "No current source ever applied" },
    /* 6  Ohm  */ { METER_TIER_CHECKED,     "Checked on 5% resistors, units 1-2" },
    /* 7  Cont */ { METER_TIER_CHECKED,     "Short/open checked on unit 2 only" },
    /* 8  Diod */ { METER_TIER_NOT_DECODED, "Decoder rejects the diode frames" },
    /* 9  Cap  */ { METER_TIER_CHECKED,     "10nF/10uF checked on unit 2 only" },
    /* 10 Temp */ { METER_TIER_UNVERIFIED,  "No thermocouple ever attached" },
};

static const char meter_tier_why_not_in_build[] =
    "This build cannot select the function";

meter_tier_t meter_submode_tier(uint8_t submode, bool submodes_selectable)
{
    if (submode >= METER_TIER_SUBMODE_COUNT) {
        return METER_TIER_NOT_IN_BUILD;
    }
    /* DC volts is the SoC's power-on auto mode, so it reads even when the
     * build cannot command a function (EXP-23). Everything else needs the
     * selector to reach the SoC. */
    if (!submodes_selectable && submode != 0u) {
        return METER_TIER_NOT_IN_BUILD;
    }
    return (meter_tier_t)meter_tier_rows[submode].tier;
}

const char *meter_tier_tag(meter_tier_t tier)
{
    switch (tier) {
    case METER_TIER_CHECKED:      return "";
    case METER_TIER_UNVERIFIED:   return "UNVERIFIED";
    case METER_TIER_NOT_DECODED:  return "NOT DECODED";
    case METER_TIER_NOT_IN_BUILD: return "NOT IN BUILD";
    default:                      return "NOT IN BUILD";
    }
}

const char *meter_submode_why(uint8_t submode, bool submodes_selectable)
{
    if (meter_submode_tier(submode, submodes_selectable) ==
        METER_TIER_NOT_IN_BUILD) {
        return meter_tier_why_not_in_build;
    }
    return meter_tier_rows[submode].why;
}

bool meter_submode_available(uint8_t submode, bool submodes_selectable)
{
    return meter_submode_tier(submode, submodes_selectable) !=
           METER_TIER_NOT_IN_BUILD;
}

bool meter_submode_rel_allowed(uint8_t submode)
{
    return submode < METER_TIER_SUBMODE_COUNT && submode != 7u && submode != 8u;
}

uint8_t meter_submode_step(uint8_t from, int8_t dir, bool submodes_selectable)
{
    uint8_t s = from < METER_TIER_SUBMODE_COUNT ? from : 0u;
    uint8_t start = s;

    for (unsigned i = 0; i < METER_TIER_SUBMODE_COUNT; i++) {
        if (dir < 0) {
            s = (s == 0u) ? (uint8_t)(METER_TIER_SUBMODE_COUNT - 1u)
                          : (uint8_t)(s - 1u);
        } else {
            s = (uint8_t)((s + 1u) % METER_TIER_SUBMODE_COUNT);
        }
        if (s == start) break;
        if (meter_submode_available(s, submodes_selectable)) return s;
    }
    return start;
}

meter_fn_key_t meter_fn_key_gate(bool transition_busy, bool autoscan_running,
                                 bool have_last_change, uint32_t now_ms,
                                 uint32_t last_change_done_ms)
{
    if (autoscan_running) return METER_FN_KEY_AUTO_RUNNING;
    if (transition_busy) return METER_FN_KEY_BUSY;
    if (have_last_change &&
        (uint32_t)(now_ms - last_change_done_ms) < METER_FN_KEY_STALE_MS) {
        return METER_FN_KEY_STALE;
    }
    return METER_FN_KEY_ACCEPT;
}

meter_entry_step_t meter_entry_step(bool autoscan_running, bool transition_busy,
                                    uint32_t waited_ms)
{
    if (!autoscan_running && !transition_busy) return METER_ENTRY_GO;
    if (waited_ms >= METER_ENTRY_TIMEOUT_MS) return METER_ENTRY_TIMEOUT;
    return METER_ENTRY_WAIT;
}

const char *meter_fn_key_text(meter_fn_key_t result)
{
    switch (result) {
    case METER_FN_KEY_AUTO_RUNNING: return "AUTO scan on";
    case METER_FN_KEY_BUSY:         return "Switching...";
    case METER_FN_KEY_NO_OTHER:     return "Only DCV built";
    case METER_FN_KEY_ACCEPT:
    case METER_FN_KEY_STALE:
    default:                        return "";
    }
}

void meter_submode_index_text(char *out, size_t n, uint8_t submode,
                              uint8_t total)
{
    char b[8];
    size_t i = 0;
    unsigned k = (unsigned)submode + 1u;

    if (out == NULL || n == 0) return;
    out[0] = '\0';
    if (k >= 100u || total >= 100u) return;
    if (k >= 10u) b[i++] = (char)('0' + k / 10u);
    b[i++] = (char)('0' + k % 10u);
    b[i++] = '/';
    if (total >= 10u) b[i++] = (char)('0' + total / 10u);
    b[i++] = (char)('0' + total % 10u);
    b[i] = '\0';
    if (i + 1u > n) return;
    for (size_t j = 0; j <= i; j++) out[j] = b[j];
}

meter_cont_badge_t meter_continuity_badge(const meter_reading_t *r,
                                          uint8_t submode, bool short_marker)
{
    if (submode != 7u || r == NULL) return METER_CONT_NONE;
    if (short_marker) return METER_CONT_SHORT;
    if (r->valid && r->submode == submode &&
        r->result_class == METER_RESULT_OVERLOAD) {
        return METER_CONT_OPEN;
    }
    return METER_CONT_NONE;
}
