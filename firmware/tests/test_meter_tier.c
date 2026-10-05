/*
 * meter tier host test -- what the meter screen may claim per function
 *
 * Build and run:
 *   make -C firmware test-meter-tier
 *
 * Compiles the SHIPPED src/ui/meter_tier.c. The tiers are a transcription of
 * the bench record (EXP-23/26/27/205/206/60, cited in meter_tier.c), so this
 * test pins two things a later edit could silently undo:
 *
 *  1. Functions nobody has checked against a known input are TAGGED, not
 *     shown bare: AC volts, the four current functions and temperature carry
 *     "UNVERIFIED"; diode, whose frames the decoder rejects, carries
 *     "NOT DECODED".
 *  2. A build that cannot select a function says so: with
 *     FPGA_WARM_HANDOFF_TEST && !FPGA_METER_SUBMODES every function but DC
 *     volts is "NOT IN BUILD" and not offered by the menu (the design doc's
 *     "no disponible en este build"), instead of a label that changes while
 *     the hardware stays in DC volts (EXP-23).
 *
 *  3. The continuity badge says only what the SoC said: OPEN on OL, SHORT on
 *     the stock marker, nothing on a plain number. The EXP-206 frames go
 *     through the shipped decoder: shorted leads are a NORMAL 0.17 Ohm, which
 *     the old badge drew as "OPEN".
 *  4. The function index reads "N/11" (it printed "N/10", and "10/10" for
 *     both Capacitance and Temperature).
 *  5. The function step skips what the build cannot select: without the
 *     selector, LEFT/RIGHT stay on DC volts instead of landing on functions
 *     the SoC never switches to (EXP-23).
 *  6. The function-key gate drops keys queued while the previous change
 *     blocked the input task. The busy flag is already clear when such a key
 *     is dequeued, so "refuse while busy" alone lets a held RIGHT turn into
 *     one ~1.5 s transition per auto-repeat (button_scan.c, 150 ms); the
 *     simulation below replays that queue. It also refuses during the AUTO
 *     scan and during another task's transition.
 *
 *  7. MENU into the meter waits for the AUTO scan and any running transition
 *     before running its own (meter_entry_step): never while either is on,
 *     long enough for the scan's transition plus its revert on a wake
 *     timeout, and bounded (a stuck flag gives up instead of hanging the
 *     input task). Replayed as a timeline polled every METER_ENTRY_POLL_MS.
 *
 * NEGATIVE CONTROL: two broken tier functions -- one that ignores the build
 * capability (every function looks available, today's behaviour) and one
 * that reports everything CHECKED (no tags) -- two broken badge rules (the
 * old "not short means OPEN", and "any number means SHORT"), a step that
 * ignores availability (the old modulo-11 wrap) and a gate that only checks
 * the busy flag must all be caught; so must three broken entry waits (one
 * that ignores the scan, one that ignores a running transition, one with no
 * bound).
 */

#include <stdio.h>
#include <string.h>

#include "meter_data.h"
#include "meter_tier.h"

typedef meter_tier_t (*tier_fn)(uint8_t, bool);

static int g_verbose;
static int g_fail;

#define CHECK(cond, ...) do { \
    if (!(cond)) { \
        g_fail++; \
        if (g_verbose) { \
            printf("    FAIL line %d: ", __LINE__); \
            printf(__VA_ARGS__); \
            printf("\n"); \
        } \
    } \
} while (0)

static meter_tier_t broken_ignores_build(uint8_t s, bool selectable)
{
    (void)selectable;
    return meter_submode_tier(s, true);
}

static meter_tier_t broken_all_checked(uint8_t s, bool selectable)
{
    (void)s;
    (void)selectable;
    return METER_TIER_CHECKED;
}

static void battery(tier_fn tier)
{
    static const meter_tier_t want[11] = {
        METER_TIER_CHECKED,      /* 0  DC Voltage  EXP-23/26/205/60 */
        METER_TIER_UNVERIFIED,   /* 1  AC Voltage  no AC source     */
        METER_TIER_UNVERIFIED,   /* 2  DC mA       no current source */
        METER_TIER_UNVERIFIED,   /* 3  DC A                          */
        METER_TIER_UNVERIFIED,   /* 4  AC mA                         */
        METER_TIER_UNVERIFIED,   /* 5  AC A                          */
        METER_TIER_CHECKED,      /* 6  Resistance  EXP-27/206        */
        METER_TIER_CHECKED,      /* 7  Continuity  EXP-206           */
        METER_TIER_NOT_DECODED,  /* 8  Diode       reject=1          */
        METER_TIER_CHECKED,      /* 9  Capacitance EXP-206           */
        METER_TIER_UNVERIFIED,   /* 10 Temperature no thermocouple   */
    };

    for (uint8_t s = 0; s < 11; s++) {
        CHECK(tier(s, true) == want[s], "submode %u, selectable build: tier %d, want %d",
              s, (int)tier(s, true), (int)want[s]);
    }

    /* Warm-handoff build without the flag: only DC volts is real. */
    CHECK(tier(0, false) == METER_TIER_CHECKED, "DCV reads in every build (EXP-23)");
    for (uint8_t s = 1; s < 11; s++) {
        CHECK(tier(s, false) == METER_TIER_NOT_IN_BUILD,
              "submode %u must be NOT_IN_BUILD when the build cannot select it", s);
    }

    /* Out of range is never a function. */
    CHECK(tier(11, true) == METER_TIER_NOT_IN_BUILD, "submode 11");
    CHECK(tier(255, true) == METER_TIER_NOT_IN_BUILD, "submode 255");
}

/* ── Continuity badge ───────────────────────────────────────────────── */

typedef meter_cont_badge_t (*badge_fn)(const meter_reading_t *, uint8_t, bool);

/* The pre-2026-10-02 rule: if it is not a short, it is open. */
static meter_cont_badge_t broken_badge_not_short_is_open(const meter_reading_t *r,
                                                         uint8_t s, bool m)
{
    (void)r;
    if (s != 7) return METER_CONT_NONE;
    return m ? METER_CONT_SHORT : METER_CONT_OPEN;
}

/* An invented threshold: any number in Continuity is a short. */
static meter_cont_badge_t broken_badge_number_is_short(const meter_reading_t *r,
                                                       uint8_t s, bool m)
{
    if (s != 7) return METER_CONT_NONE;
    if (m || (r->valid && r->result_class == METER_RESULT_NORMAL)) return METER_CONT_SHORT;
    if (r->valid && r->result_class == METER_RESULT_OVERLOAD) return METER_CONT_OPEN;
    return METER_CONT_NONE;
}

static void raw_frame(uint8_t frame[12], const char *hex24)
{
    for (int i = 0; i < 12; i++) {
        unsigned v = 0;
        sscanf(hex24 + 2 * i, "%2x", &v);
        frame[i] = (uint8_t)v;
    }
}

static meter_reading_t decode(const char *hex24, uint8_t submode)
{
    uint8_t f[12];
    meter_reading_t r;
    raw_frame(f, hex24);
    meter_data_init();
    meter_data_process_frame((const volatile uint8_t *)f, submode);
    (void)meter_data_snapshot(&r);
    return r;
}

static void badge_battery(badge_fn badge)
{
    /* EXP-206, unit #2, Continuity: shorted leads " 0.17", 2.2 kOhm " 0L ". */
    meter_reading_t shorted = decode("5AA500E01B8A0A2800000132", 7);
    meter_reading_t open = decode("5AA500E07B0100280000012F", 7);

    CHECK(shorted.valid && shorted.result_class == METER_RESULT_NORMAL &&
          !shorted.continuity_beep,
          "precondition: shorted leads decode as a plain NORMAL number");
    CHECK(badge(&shorted, 7, false) == METER_CONT_NONE,
          "a plain 0.17 Ohm must not be drawn OPEN (or SHORT): got %d",
          (int)badge(&shorted, 7, false));
    CHECK(badge(&open, 7, false) == METER_CONT_OPEN, "OL is OPEN");
    CHECK(badge(&shorted, 7, true) == METER_CONT_SHORT, "the marker is SHORT");

    meter_reading_t none;
    memset(&none, 0, sizeof none);
    CHECK(badge(&none, 7, false) == METER_CONT_NONE, "no reading, no badge");
    CHECK(badge(&open, 6, false) == METER_CONT_NONE, "no badge outside Continuity");
}

/* ── Function step and the function-key gate ────────────────────────── */

typedef uint8_t (*step_fn)(uint8_t, int8_t, bool);
typedef meter_fn_key_t (*gate_fn)(bool, bool, bool, uint32_t, uint32_t);

/* Broken: the old LEFT/RIGHT, a plain modulo-11 wrap. */
static uint8_t broken_step_wraps(uint8_t from, int8_t dir, bool selectable)
{
    (void)selectable;
    if (dir < 0) return from == 0 ? 10 : (uint8_t)(from - 1);
    return (uint8_t)((from + 1) % 11);
}

/* Broken: "drop or coalesce while fpga_meter_transition_busy()" only. */
static meter_fn_key_t broken_gate_busy_only(bool busy, bool autoscan, bool have,
                                            uint32_t now, uint32_t last)
{
    (void)have; (void)now; (void)last;
    if (autoscan) return METER_FN_KEY_AUTO_RUNNING;
    return busy ? METER_FN_KEY_BUSY : METER_FN_KEY_ACCEPT;
}

static void step_gate_battery(step_fn step, gate_fn gate)
{
    /* Step, with the selector. */
    CHECK(step(0, +1, true) == 1, "0 -> 1");
    CHECK(step(10, +1, true) == 0, "10 wraps to 0");
    CHECK(step(0, -1, true) == 10, "0 back to 10");
    CHECK(step(7, -1, true) == 6, "7 back to 6");
    /* Without it: DC volts only. */
    CHECK(step(0, +1, false) == 0, "no selector: RIGHT stays on DCV, got %u",
          (unsigned)step(0, +1, false));
    CHECK(step(0, -1, false) == 0, "no selector: LEFT stays on DCV, got %u",
          (unsigned)step(0, -1, false));
    CHECK(step(3, +1, false) == 0, "no selector: from DC A back to DCV, got %u",
          (unsigned)step(3, +1, false));

    /* Gate: the refusals. */
    CHECK(gate(false, false, false, 0, 0) == METER_FN_KEY_ACCEPT, "idle accepts");
    CHECK(gate(true, false, false, 0, 0) == METER_FN_KEY_BUSY, "busy refuses");
    CHECK(gate(true, true, false, 0, 0) == METER_FN_KEY_AUTO_RUNNING,
          "AUTO scan refuses, and says so even mid-transition");

    /* Held RIGHT: one change runs 0..1400 ms (EXP-205: 1380 ms); the key
     * auto-repeats at 500 ms then every 150 ms while it blocks, so seven keys
     * wait in the queue and are dequeued 1 ms apart once it returns. */
    unsigned accepted = 0;
    for (unsigned k = 0; k < 7; k++) {
        if (gate(false, false, true, 1401u + k, 1400u) == METER_FN_KEY_ACCEPT) {
            accepted++;
        }
    }
    CHECK(accepted == 0, "keys queued during the change must be dropped: %u accepted",
          accepted);
    CHECK(gate(false, false, true, 1550u, 1400u) == METER_FN_KEY_STALE,
          "a repeat 150 ms after the change is still stale");
    CHECK(gate(false, false, true, 1700u, 1400u) == METER_FN_KEY_ACCEPT,
          "300 ms after the change a key is taken");
    CHECK(gate(false, false, true, 0x00000010u, 0xFFFFFF00u) == METER_FN_KEY_STALE,
          "the clock wraps: 272 ms after is stale");
    CHECK(gate(false, false, true, 0x00000040u, 0xFFFFFF00u) == METER_FN_KEY_ACCEPT,
          "the clock wraps: 320 ms after is taken");
}

/* ── 7. MENU into the meter: the wait ──────────────────────────────── */

typedef meter_entry_step_t (*entry_fn)(bool, bool, uint32_t);

/* Broken: the order meter.md replaced -- wait only for a transition already
 * running, as if MENU's cancel stopped the scan at once. */
static meter_entry_step_t broken_entry_ignores_scan(bool scan, bool busy, uint32_t w)
{
    (void)scan;
    if (!busy) return METER_ENTRY_GO;
    return (w >= METER_ENTRY_TIMEOUT_MS) ? METER_ENTRY_TIMEOUT : METER_ENTRY_WAIT;
}

/* Broken: wait for the scan only (the shell's transition runs alongside). */
static meter_entry_step_t broken_entry_ignores_busy(bool scan, bool busy, uint32_t w)
{
    (void)busy;
    if (!scan) return METER_ENTRY_GO;
    return (w >= METER_ENTRY_TIMEOUT_MS) ? METER_ENTRY_TIMEOUT : METER_ENTRY_WAIT;
}

/* Broken: the doc's sketch taken literally, `while (busy) vTaskDelay(20)`. */
static meter_entry_step_t broken_entry_unbounded(bool scan, bool busy, uint32_t w)
{
    (void)w;
    return (scan || busy) ? METER_ENTRY_WAIT : METER_ENTRY_GO;
}

/* One timeline: the scan runs over [0, scan_end) ms, a transition holds the
 * busy flag over [busy_from, busy_end). Poll as the device does and return
 * the step taken and when (ms). Gives up as "unbounded" past 60 s. */
static meter_entry_step_t entry_replay(entry_fn fn, uint32_t scan_end, uint32_t busy_from,
                                       uint32_t busy_end, uint32_t *at_ms)
{
    uint32_t waited = 0;
    for (;;) {
        const bool scan = waited < scan_end;
        const bool busy = waited >= busy_from && waited < busy_end;
        const meter_entry_step_t st = fn(scan, busy, waited);
        if (st != METER_ENTRY_WAIT || waited > 60000u) {
            *at_ms = waited;
            return st;
        }
        waited += METER_ENTRY_POLL_MS;
    }
}

static void entry_battery(entry_fn fn)
{
    uint32_t at = 0;
    meter_entry_step_t st;

    CHECK(fn(false, false, 0) == METER_ENTRY_GO, "idle: go at once");
    CHECK(fn(true, false, 0) == METER_ENTRY_WAIT, "scan running: wait");
    CHECK(fn(false, true, 0) == METER_ENTRY_WAIT, "transition running: wait");

    /* MENU out of the meter mid-scan and straight back in: the scan's
     * candidate transition (busy 0..1400) then, the cancel seen, its revert
     * (busy 1500..2900); the scan ends at 2950. */
    st = entry_replay(fn, 2950u, 0u, 2900u, &at);
    CHECK(st == METER_ENTRY_GO && at >= 2950u,
          "scan + revert: go only after both end (step %d at %u ms)", (int)st, (unsigned)at);

    /* The shell's transition, no scan. */
    st = entry_replay(fn, 0u, 0u, 1400u, &at);
    CHECK(st == METER_ENTRY_GO && at >= 1400u,
          "another task's transition: go after it (step %d at %u ms)", (int)st, (unsigned)at);

    /* Worst case: both transitions on a wake timeout, plus a cancel poll. */
    const uint32_t worst = 2u * METER_ENTRY_TRANSITION_MAX_MS + 100u;
    st = entry_replay(fn, worst, 0u, worst, &at);
    CHECK(st == METER_ENTRY_GO && at >= worst,
          "worst case (%u ms) is waited out, not given up on (step %d at %u ms)",
          (unsigned)worst, (int)st, (unsigned)at);

    /* A flag that never clears: give up, bounded. */
    st = entry_replay(fn, 0u, 0u, 0xFFFFFFFFu, &at);
    CHECK(st == METER_ENTRY_TIMEOUT && at <= METER_ENTRY_TIMEOUT_MS + METER_ENTRY_POLL_MS,
          "a stuck busy flag times out by %u ms (step %d at %u ms)",
          (unsigned)METER_ENTRY_TIMEOUT_MS, (int)st, (unsigned)at);
    st = entry_replay(fn, 0xFFFFFFFFu, 0u, 0u, &at);
    CHECK(st == METER_ENTRY_TIMEOUT && at <= METER_ENTRY_TIMEOUT_MS + METER_ENTRY_POLL_MS,
          "a scan that never ends times out (step %d at %u ms)", (int)st, (unsigned)at);

    /* The poll is the check-in interval: far inside the 2 s health deadline. */
    CHECK(METER_ENTRY_POLL_MS <= 100u, "poll %u ms", (unsigned)METER_ENTRY_POLL_MS);
}

static void fixed_checks(void)
{
    CHECK(strcmp(meter_tier_tag(METER_TIER_CHECKED), "") == 0, "CHECKED has no tag");
    CHECK(strcmp(meter_tier_tag(METER_TIER_UNVERIFIED), "UNVERIFIED") == 0, "tag");
    CHECK(strcmp(meter_tier_tag(METER_TIER_NOT_DECODED), "NOT DECODED") == 0, "tag");
    CHECK(strcmp(meter_tier_tag(METER_TIER_NOT_IN_BUILD), "NOT IN BUILD") == 0, "tag");

    for (uint8_t s = 0; s < 12; s++) {
        for (int b = 0; b < 2; b++) {
            const char *why = meter_submode_why(s, b != 0);
            CHECK(why != NULL && why[0] != '\0' && strlen(why) <= 40,
                  "why(%u, %d) must be 1..40 chars: '%s'", s, b, why ? why : "(null)");
            const char *tag = meter_tier_tag(meter_submode_tier(s, b != 0));
            CHECK(strlen(tag) <= 12, "tag '%s' fits the indicator row", tag);
        }
    }
    CHECK(strcmp(meter_submode_why(3, false), "This build cannot select the function") == 0,
          "NOT IN BUILD explains itself");
    /* DC volts names the band that was checked (cells 1.6-3.9 V, EXP-23/26,
     * 205, 60): >10 V is open (docs/specs/README.md), and the screen must not
     * read as if the whole range were. */
    CHECK(strstr(meter_submode_why(0, true), "1.6-3.9V") != NULL,
          "DCV why names the checked band: '%s'", meter_submode_why(0, true));

    for (int r = METER_FN_KEY_ACCEPT; r <= METER_FN_KEY_NO_OTHER; r++) {
        const char *t = meter_fn_key_text((meter_fn_key_t)r);
        CHECK(t != NULL && strlen(t) <= 16, "fn-key text %d fits a popup", r);
    }
    CHECK(meter_fn_key_text(METER_FN_KEY_STALE)[0] == '\0',
          "a dropped repeat raises no popup");
    CHECK(meter_fn_key_text(METER_FN_KEY_AUTO_RUNNING)[0] != '\0',
          "a key refused during AUTO says why");

    CHECK(meter_submode_available(0, false), "DCV is offered in every build");
    CHECK(!meter_submode_available(6, false), "Resistance is not offered without the selector");
    CHECK(meter_submode_available(6, true), "Resistance is offered with the selector");
    CHECK(meter_submode_available(8, true), "Diode is selectable (it is tagged, not hidden)");

    for (uint8_t s = 0; s < 11; s++) {
        bool want = (s != 7 && s != 8);
        CHECK(meter_submode_rel_allowed(s) == want, "REL allowed in %u: %d", s, want);
    }
    CHECK(!meter_submode_rel_allowed(11), "REL in submode 11");

    char idx[8];
    meter_submode_index_text(idx, sizeof idx, 0, 11);
    CHECK(strcmp(idx, "1/11") == 0, "index of DCV: '%s'", idx);
    meter_submode_index_text(idx, sizeof idx, 9, 11);
    CHECK(strcmp(idx, "10/11") == 0, "index of Capacitance: '%s'", idx);
    meter_submode_index_text(idx, sizeof idx, 10, 11);
    CHECK(strcmp(idx, "11/11") == 0, "index of Temperature: '%s'", idx);
    meter_submode_index_text(idx, 5, 10, 11);
    CHECK(idx[0] == '\0', "'11/11' does not fit in 5 bytes");
}

int main(void)
{
    int total_fail = 0;

    printf("meter tier host test\n");
    g_verbose = 1;
    g_fail = 0;
    fixed_checks();
    printf("  fixed checks (tags, reasons, REL policy): %s\n", g_fail ? "FAIL" : "PASS");
    total_fail += g_fail;

    g_fail = 0;
    battery(meter_submode_tier);
    printf("  battery, shipped tiers:                  %s\n", g_fail ? "FAIL" : "PASS");
    total_fail += g_fail;

    g_fail = 0;
    badge_battery(meter_continuity_badge);
    printf("  continuity badge, EXP-206 frames:        %s\n", g_fail ? "FAIL" : "PASS");
    total_fail += g_fail;

    g_fail = 0;
    step_gate_battery(meter_submode_step, meter_fn_key_gate);
    printf("  function step and key gate:              %s\n", g_fail ? "FAIL" : "PASS");
    total_fail += g_fail;

    g_fail = 0;
    entry_battery(meter_entry_step);
    printf("  MENU into the meter: the wait:           %s\n", g_fail ? "FAIL" : "PASS");
    total_fail += g_fail;

    printf("negative controls -- each broken variant must be caught:\n");
    g_verbose = 0;
    struct { const char *name; tier_fn fn; } broken[] = {
        { "ignores the build capability", broken_ignores_build },
        { "reports every function CHECKED", broken_all_checked },
    };
    for (size_t i = 0; i < sizeof broken / sizeof broken[0]; i++) {
        g_fail = 0;
        battery(broken[i].fn);
        printf("  %-40s %s (%d checks failed)\n", broken[i].name,
               g_fail ? "caught" : "NOT CAUGHT", g_fail);
        if (!g_fail) total_fail++;
    }
    struct { const char *name; badge_fn fn; } broken_badges[] = {
        { "badge: not short means OPEN (old rule)", broken_badge_not_short_is_open },
        { "badge: any number means SHORT", broken_badge_number_is_short },
    };
    for (size_t i = 0; i < sizeof broken_badges / sizeof broken_badges[0]; i++) {
        g_fail = 0;
        badge_battery(broken_badges[i].fn);
        printf("  %-40s %s (%d checks failed)\n", broken_badges[i].name,
               g_fail ? "caught" : "NOT CAUGHT", g_fail);
        if (!g_fail) total_fail++;
    }
    g_fail = 0;
    step_gate_battery(broken_step_wraps, meter_fn_key_gate);
    printf("  %-40s %s (%d checks failed)\n", "step: modulo-11 wrap (old LEFT/RIGHT)",
           g_fail ? "caught" : "NOT CAUGHT", g_fail);
    if (!g_fail) total_fail++;
    g_fail = 0;
    step_gate_battery(meter_submode_step, broken_gate_busy_only);
    printf("  %-40s %s (%d checks failed)\n", "gate: refuse only while busy",
           g_fail ? "caught" : "NOT CAUGHT", g_fail);
    if (!g_fail) total_fail++;

    struct { const char *name; entry_fn fn; } broken_entries[] = {
        { "entry: ignores the AUTO scan", broken_entry_ignores_scan },
        { "entry: ignores a running transition", broken_entry_ignores_busy },
        { "entry: waits without a bound", broken_entry_unbounded },
    };
    for (size_t i = 0; i < sizeof broken_entries / sizeof broken_entries[0]; i++) {
        g_fail = 0;
        entry_battery(broken_entries[i].fn);
        printf("  %-40s %s (%d checks failed)\n", broken_entries[i].name,
               g_fail ? "caught" : "NOT CAUGHT", g_fail);
        if (!g_fail) total_fail++;
    }

    if (total_fail) {
        printf("FAILED (%d)\n", total_fail);
        return 1;
    }
    printf("OK\n");
    return 0;
}
