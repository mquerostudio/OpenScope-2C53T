/*
 * Host test for the button debounce / auto-repeat state machine and the
 * hold-to-accelerate helper (UX phase 1, piece 9).
 *
 * WHAT THIS PROVES, AND WHAT IT DOES NOT
 * --------------------------------------
 * It compiles drivers/button_scan.c with -DBUTTON_SCAN_HOST_TEST, which
 * leaves exactly the functions the TMR3 ISR calls (button_debounce_tick)
 * and the consumer helpers (button_accel_step, button_event_repeats).
 * Nothing here is a copy of the code under test, except the ORACLE below,
 * which is the PRE-change ISR loop transcribed verbatim from
 * button_scan.c @ 79fc800, so the "existing consumers receive exactly the
 * same events at the same ticks" claim is checked tick by tick, not read
 * off a diff.
 *
 * Expected numbers (70, 320, 75, the 5/11/18 accelerator thresholds, the
 * displacement table) are typed in by hand from the spec, never derived
 * from the driver's macros, so changing a constant in the driver turns
 * this red.
 *
 * It does NOT prove: the GPIO matrix scan (matrix_scan() is compiled out),
 * the TMR3 tick RATE (500 Hz vs 1 kHz is unmeasured, see button_scan.c
 * "Scan tick rate"), queue delivery, that the ISR writes the latch before
 * the send (reviewed, not executed), or anything a consumer does with the
 * step. Those need the unit.
 *
 * Negative controls: every check runs again against deliberately broken
 * state machines and accelerators (`mutants`), and the test FAILS if any
 * mutant gets through. The unbroken model (MUT_NONE) must pass, so a
 * caught mutant is caught for its one defect, not for a broken model.
 *
 * Build/run:  make -C firmware test-button-scan
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdbool.h>
#include <stdint.h>

#include "button_scan.h"

/* ═══════════════════════════════════════════════════════════════════
 * Harness
 * ═══════════════════════════════════════════════════════════════════ */

static int checks_run = 0;
static int checks_failed = 0;
static bool expect_failures = false;   /* mutant pass: failures are the point */
static int failures_in_pass = 0;

#define CHECK(cond, fmt, ...)                                                \
    do {                                                                     \
        checks_run++;                                                        \
        if (!(cond)) {                                                       \
            failures_in_pass++;                                              \
            if (!expect_failures) {                                          \
                checks_failed++;                                             \
                printf("  FAIL: " fmt "\n", ##__VA_ARGS__);                  \
            }                                                                \
        }                                                                    \
    } while (0)

#define KEYS 15
#define BIT_UP     10
#define BIT_DOWN   11
#define BIT_LEFT   12
#define BIT_RIGHT  13
#define ARROWS ((1u << BIT_UP) | (1u << BIT_DOWN) | (1u << BIT_LEFT) | (1u << BIT_RIGHT))

typedef uint16_t (*tick_fn_t)(uint16_t down, uint8_t *debounce,
                              uint16_t *repeat, uint8_t *ordinal);
typedef uint8_t (*accel_fn_t)(uint8_t repeats);

/* ═══════════════════════════════════════════════════════════════════
 * ORACLE — the pre-UX TMR3 ISR loop, button_scan.c @ 79fc800, verbatim
 * except: the state arrays come from a struct, and each
 *     button_id_t btn = bit_to_button[i];
 *     xQueueSendFromISR(s_button_queue, &btn, &any_woken);
 * is replaced by `sent |= mask;`. Sends happened in ascending bit order
 * within a tick then and now, so a per-tick mask is a faithful record.
 * ═══════════════════════════════════════════════════════════════════ */

#define DEBOUNCE_CONFIRM  70   /* 140ms at 500Hz — short press */
#define REPEAT_INITIAL   250   /* 500ms after confirm before first repeat */
#define REPEAT_INTERVAL   75   /* 150ms between repeats (~6.7/sec) */
#define NUM_BUTTONS       15

static const uint16_t repeat_mask =
    (1 << 10) |  /* BTN_UP */
    (1 << 11) |  /* BTN_DOWN */
    (1 << 12) |  /* BTN_LEFT */
    (1 << 13);   /* BTN_RIGHT */

typedef struct {
    uint8_t  s_debounce[NUM_BUTTONS];
    uint16_t s_repeat[NUM_BUTTONS];
} oracle_t;

static uint16_t oracle_tick(oracle_t *o, uint16_t events)
{
    uint8_t  *s_debounce = o->s_debounce;
    uint16_t *s_repeat = o->s_repeat;
    uint16_t sent = 0;

    for (int i = 0; i < NUM_BUTTONS; i++) {
        uint16_t mask = (1 << i);
        if (events & mask) {
            if (s_debounce[i] < 0xFF) s_debounce[i]++;
            if (s_debounce[i] == DEBOUNCE_CONFIRM) {
                /* Confirmed press — send to queue from ISR */
                sent |= mask;
                s_repeat[i] = 0;
            } else if (s_debounce[i] > DEBOUNCE_CONFIRM && (repeat_mask & mask)) {
                /* Auto-repeat for directional buttons */
                if (s_repeat[i] < 0xFFFE) s_repeat[i]++;
                if (s_repeat[i] == REPEAT_INITIAL ||
                    (s_repeat[i] > REPEAT_INITIAL &&
                     (s_repeat[i] - REPEAT_INITIAL) % REPEAT_INTERVAL == 0)) {
                    sent |= mask;
                }
            }
        } else {
            s_debounce[i] = 0;
            s_repeat[i] = 0;
        }
    }
    return sent;
}

/* ═══════════════════════════════════════════════════════════════════
 * MUTANTS — one model state machine with one switchable defect each.
 * MUT_NONE is the model unbroken and must pass every check.
 * ═══════════════════════════════════════════════════════════════════ */

typedef enum {
    MUT_NONE = 0,
    MUT_CONFIRM_GE,          /* `>=` confirm: fires every tick after 70 */
    MUT_NO_DEBOUNCE_SAT,     /* debounce wraps at 256: re-press while held */
    MUT_REPEAT_CARRIES,      /* repeat counter never reset: release forgotten */
    MUT_INTERVAL_76,         /* cadence off by one tick */
    MUT_DELAY_FROM_CONTACT,  /* 1st repeat timed from contact, not confirm */
    MUT_ORDINAL_FROM_ZERO,   /* 1st repeat reported as ordinal 0 */
    MUT_ORDINAL_WRAPS,       /* ordinal truncates instead of saturating */
    MUT_ALL_KEYS_REPEAT,     /* every key auto-repeats, not just arrows */
    MUT_COUNT
} mutant_t;

static const char *const mutant_names[MUT_COUNT] = {
    "none (model)", "confirm uses >=", "debounce not saturated",
    "repeat count not reset", "interval 76 ticks", "delay from contact",
    "1st repeat ordinal 0", "ordinal wraps at 256", "all keys repeat",
};

static mutant_t g_mut = MUT_NONE;

static uint16_t model_tick(uint16_t down, uint8_t *deb, uint16_t *rep,
                           uint8_t *ordinal)
{
    const uint16_t rmask = (g_mut == MUT_ALL_KEYS_REPEAT) ? 0x7FFFu : (uint16_t)ARROWS;
    const unsigned interval = (g_mut == MUT_INTERVAL_76) ? 76u : 75u;
    uint16_t emit = 0;

    for (int i = 0; i < KEYS; i++) {
        uint16_t m = (uint16_t)(1u << i);
        if (!(down & m)) {
            deb[i] = 0;
            if (g_mut != MUT_REPEAT_CARRIES) rep[i] = 0;
            continue;
        }
        if (g_mut == MUT_NO_DEBOUNCE_SAT || deb[i] < 0xFF) deb[i]++;
        if (g_mut == MUT_DELAY_FROM_CONTACT && (rmask & m) && rep[i] < 0xFFFE) rep[i]++;

        bool confirm = (g_mut == MUT_CONFIRM_GE) ? (deb[i] >= 70) : (deb[i] == 70);
        if (confirm) {
            emit |= m;
            ordinal[i] = 0;
            if (g_mut != MUT_REPEAT_CARRIES && g_mut != MUT_DELAY_FROM_CONTACT) rep[i] = 0;
        } else if (deb[i] > 70 && (rmask & m)) {
            if (g_mut != MUT_DELAY_FROM_CONTACT && rep[i] < 0xFFFE) rep[i]++;
            if (rep[i] >= 250 && (rep[i] - 250u) % interval == 0) {
                unsigned n = (rep[i] - 250u) / interval + 1u;
                if (g_mut == MUT_ORDINAL_FROM_ZERO) n -= 1u;
                emit |= m;
                ordinal[i] = (g_mut == MUT_ORDINAL_WRAPS) ? (uint8_t)n
                           : (n > 255u ? 255u : (uint8_t)n);
            }
        }
    }
    return emit;
}

typedef enum { ACC_REAL = 0, ACC_X2_FROM_4, ACC_X5_FROM_12, ACC_NO_X10, ACC_COUNT } acc_mut_t;
static const char *const acc_names[ACC_COUNT] = {
    "real", "x2 from ordinal 4", "x5 from ordinal 12", "never x10",
};
static acc_mut_t g_acc = ACC_REAL;

static uint8_t mutant_accel(uint8_t n)
{
    switch (g_acc) {
    case ACC_X2_FROM_4:  return n >= 18 ? 10 : n >= 11 ? 5 : n >= 4 ? 2 : 1;
    case ACC_X5_FROM_12: return n >= 18 ? 10 : n >= 12 ? 5 : n >= 5 ? 2 : 1;
    case ACC_NO_X10:     return n >= 11 ? 5 : n >= 5 ? 2 : 1;
    default:             return button_accel_step(n);
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Driver: feed a press pattern to one implementation, record events
 * ═══════════════════════════════════════════════════════════════════ */

typedef struct {
    uint8_t  debounce[KEYS];
    uint16_t repeat[KEYS];
    uint8_t  ordinal[KEYS];
    uint32_t tick;           /* ticks fed so far */
} sm_t;

typedef struct { uint32_t tick; uint8_t bit; uint8_t ordinal; } event_t;

#define MAX_EV 4096
static event_t ev[MAX_EV];
static int n_ev;

static void sm_reset(sm_t *s) { memset(s, 0, sizeof *s); n_ev = 0; }

/* Feed `ticks` ticks with `down` held; record every emitted (tick, bit,
 * ordinal). Ticks are numbered from 1 so "the 70th pressed tick" reads
 * as tick 70. */
static void feed(tick_fn_t fn, sm_t *s, uint16_t down, uint32_t ticks)
{
    for (uint32_t k = 0; k < ticks; k++) {
        s->tick++;
        uint16_t e = fn(down, s->debounce, s->repeat, s->ordinal);
        for (int b = 0; b < KEYS; b++) {
            if ((e & (1u << b)) && n_ev < MAX_EV) {
                ev[n_ev].tick = s->tick;
                ev[n_ev].bit = (uint8_t)b;
                ev[n_ev].ordinal = s->ordinal[b];
                n_ev++;
            }
        }
    }
}

static int count_bit(int bit)
{
    int c = 0;
    for (int i = 0; i < n_ev; i++) if (ev[i].bit == bit) c++;
    return c;
}

/* ═══════════════════════════════════════════════════════════════════
 * Checks
 * ═══════════════════════════════════════════════════════════════════ */

/* A. Debounce: 70 consecutive pressed ticks, for every key. */
static void check_debounce(tick_fn_t fn)
{
    sm_t s;
    for (int b = 0; b < KEYS; b++) {
        uint16_t m = (uint16_t)(1u << b);

        sm_reset(&s);
        feed(fn, &s, m, 69);
        feed(fn, &s, 0, 10);
        CHECK(n_ev == 0, "bit %d: 69-tick tap produced %d events (want 0)", b, n_ev);

        sm_reset(&s);
        feed(fn, &s, m, 70);
        CHECK(n_ev == 1 && ev[0].tick == 70 && ev[0].ordinal == 0,
              "bit %d: press not confirmed exactly at tick 70 (n=%d t=%u ord=%u)",
              b, n_ev, n_ev ? ev[0].tick : 0, n_ev ? ev[0].ordinal : 0);

        /* A one-tick dropout restarts the count (inherited behaviour). */
        sm_reset(&s);
        feed(fn, &s, m, 40);
        feed(fn, &s, 0, 1);
        feed(fn, &s, m, 100);
        CHECK(n_ev == 1 && ev[0].tick == 41 + 70,
              "bit %d: bounce did not restart debounce (n=%d t=%u, want t=111)",
              b, n_ev, n_ev ? ev[0].tick : 0);
    }
}

/* B. Only the four arrows auto-repeat. */
static void check_non_arrows_never_repeat(tick_fn_t fn)
{
    sm_t s;
    for (int b = 0; b < KEYS; b++) {
        if (ARROWS & (1u << b)) continue;
        sm_reset(&s);
        feed(fn, &s, (uint16_t)(1u << b), 20000);
        CHECK(n_ev == 1 && ev[0].ordinal == 0,
              "bit %d (not an arrow) held 20000 ticks: %d events (want exactly 1)",
              b, n_ev);
    }
}

/* C. Arrow cadence and ordinals: press at 70, repeats at 320 + 75*(n-1). */
static void check_repeat_cadence(tick_fn_t fn)
{
    static const int arrows[4] = { BIT_UP, BIT_DOWN, BIT_LEFT, BIT_RIGHT };
    sm_t s;
    for (int a = 0; a < 4; a++) {
        int b = arrows[a];
        sm_reset(&s);
        feed(fn, &s, (uint16_t)(1u << b), 320 + 75 * 30);   /* press + 31 repeats */
        bool ok = (n_ev == 32);
        for (int i = 0; ok && i < n_ev; i++) {
            uint32_t want_t = (i == 0) ? 70u : 320u + 75u * (uint32_t)(i - 1);
            ok = ev[i].bit == b && ev[i].tick == want_t && ev[i].ordinal == i;
        }
        CHECK(ok, "bit %d: cadence/ordinals wrong (n=%d, want 32 events at "
              "70, 320, 395, ... with ordinals 0, 1, 2, ...)", b, n_ev);
        if (n_ev >= 3)
            CHECK(ev[1].tick == 320 && ev[2].tick == 395,
                  "bit %d: first repeats at %u, %u (want 320, 395)",
                  b, ev[1].tick, ev[2].tick);
    }
}

/* D. Release resets the repeat count: the next press starts at 0. */
static void check_reset_on_release(tick_fn_t fn)
{
    sm_t s;
    const uint16_t m = (uint16_t)(1u << BIT_RIGHT);
    sm_reset(&s);
    feed(fn, &s, m, 320 + 75 * 19);          /* up to ordinal 20 */
    CHECK(n_ev == 21 && ev[20].ordinal == 20,
          "setup: expected ordinal 20 after 1745 ticks (n=%d)", n_ev);
    feed(fn, &s, 0, 1);                      /* one released tick */
    CHECK(s.debounce[BIT_RIGHT] == 0 && s.repeat[BIT_RIGHT] == 0,
          "state not cleared by release (debounce=%u repeat=%u)",
          s.debounce[BIT_RIGHT], s.repeat[BIT_RIGHT]);
    int before = n_ev;
    uint32_t t0 = s.tick;
    feed(fn, &s, m, 395);
    CHECK(n_ev - before == 3, "re-press: %d events in 395 ticks (want 3)", n_ev - before);
    if (n_ev - before == 3) {
        CHECK(ev[before].tick - t0 == 70 && ev[before].ordinal == 0,
              "re-press: first event +%u ord %u (want +70 ord 0)",
              ev[before].tick - t0, ev[before].ordinal);
        CHECK(ev[before + 1].tick - t0 == 320 && ev[before + 1].ordinal == 1,
              "re-press: first repeat +%u ord %u (want +320 ord 1)",
              ev[before + 1].tick - t0, ev[before + 1].ordinal);
        CHECK(ev[before + 2].tick - t0 == 395 && ev[before + 2].ordinal == 2,
              "re-press: second repeat +%u ord %u (want +395 ord 2)",
              ev[before + 2].tick - t0, ev[before + 2].ordinal);
    }
}

/* E. Two arrows held together keep independent clocks and ordinals. */
static void check_independent_keys(tick_fn_t fn)
{
    sm_t s;
    const uint16_t up = (uint16_t)(1u << BIT_UP), right = (uint16_t)(1u << BIT_RIGHT);
    sm_reset(&s);
    feed(fn, &s, right, 10);
    feed(fn, &s, (uint16_t)(right | up), 390);
    /* 400 ticks in all. RIGHT pressed from tick 1: events at 70, 320, 395.
     * UP pressed from tick 11: 80, 330 (its next, 405, is past the end). */
    int r = count_bit(BIT_RIGHT), u = count_bit(BIT_UP);
    CHECK(r == 3 && u == 2, "two arrows: RIGHT %d events (want 3), UP %d (want 2)", r, u);
    bool ok = true;
    for (int i = 0; i < n_ev; i++) {
        if (ev[i].bit == BIT_UP)
            ok = ok && (ev[i].tick == 80 || ev[i].tick == 330) &&
                 ev[i].ordinal == (ev[i].tick == 80 ? 0 : 1);
    }
    CHECK(ok, "UP's events not on its own clock (want 80/ord0, 330/ord1)");
}

/* F. The ordinal saturates at 255 and never wraps back to 0 (a wrap
 * would drop a 40 s hold back to the x1 step). */
static void check_ordinal_saturates(tick_fn_t fn)
{
    sm_t s;
    sm_reset(&s);
    feed(fn, &s, (uint16_t)(1u << BIT_LEFT), 320 + 75 * 299);  /* 300 repeats */
    bool ok = (n_ev == 301);
    for (int i = 1; ok && i < n_ev; i++)
        ok = ev[i].ordinal == (i > 255 ? 255 : i);
    CHECK(ok, "ordinals past 255 not saturated (n=%d last=%u)",
          n_ev, n_ev ? ev[n_ev - 1].ordinal : 0);
}

/* G. Bit-exact equivalence with the pre-UX ISR. */
static uint32_t rng_state = 0x2C53Du;
static uint32_t rng(void)
{
    uint32_t x = rng_state;
    x ^= x << 13; x ^= x >> 17; x ^= x << 5;
    return rng_state = x;
}
static uint32_t urange(uint32_t lo, uint32_t hi) { return lo + rng() % (hi - lo + 1u); }

static uint32_t pick_press_len(void)
{
    uint32_t r = rng() % 100u;
    if (r < 30) return urange(1, 69);          /* bounce, never confirms */
    if (r < 70) return urange(70, 400);        /* tap / short hold */
    if (r < 95) return urange(400, 5000);      /* held, accelerating */
    return urange(5000, 80000);                /* past every saturation */
}

typedef struct { uint32_t ticks, events, repeats, mismatches, first_bad; } eq_t;

static eq_t run_equivalence(tick_fn_t fn, uint32_t total, uint32_t seed)
{
    oracle_t o; sm_t s;
    memset(&o, 0, sizeof o); sm_reset(&s);
    rng_state = seed;
    uint32_t remain[KEYS]; bool pressed[KEYS];
    for (int b = 0; b < KEYS; b++) { pressed[b] = false; remain[b] = urange(1, 300); }

    eq_t r = {0, 0, 0, 0, 0};
    for (uint32_t t = 1; t <= total; t++) {
        uint16_t down = 0;
        for (int b = 0; b < KEYS; b++) {
            if (remain[b] == 0) {
                pressed[b] = !pressed[b];
                remain[b] = pressed[b] ? pick_press_len() : urange(1, 300);
            }
            remain[b]--;
            if (pressed[b]) down |= (uint16_t)(1u << b);
        }
        uint16_t want = oracle_tick(&o, down);
        uint16_t got = fn(down, s.debounce, s.repeat, s.ordinal);
        if (want != got) {
            if (r.mismatches == 0) r.first_bad = t;
            r.mismatches++;
        }
        for (int b = 0; b < KEYS; b++) {
            if (want & (1u << b)) {
                r.events++;
                if (o.s_debounce[b] > 70) r.repeats++;
            }
        }
    }
    r.ticks = total;
    return r;
}

static void check_equivalence(tick_fn_t fn, bool verbose)
{
    /* Deterministic corners first: one arrow held 70,000 ticks (past the
     * 0xFFFE repeat saturation, where the old ISR stops repeating), all 15
     * keys held 300 ticks (past the 0xFF debounce saturation). */
    {
        oracle_t o; sm_t s;
        memset(&o, 0, sizeof o); sm_reset(&s);
        uint32_t bad = 0, last_rep = 0, n = 0;
        for (uint32_t t = 1; t <= 70000; t++) {
            uint16_t down = (uint16_t)(1u << BIT_DOWN);
            uint16_t w = oracle_tick(&o, down);
            uint16_t g = fn(down, s.debounce, s.repeat, s.ordinal);
            if (w != g) bad++;
            if (w) { n++; last_rep = t; }
        }
        CHECK(bad == 0, "70000-tick hold: %u ticks differ from the pre-UX ISR", bad);
        if (verbose)
            printf("  70000-tick DOWN hold: old ISR emits %u events, last at tick %u "
                   "(repeat stops at the 0xFFFE saturation; preserved)\n", n, last_rep);

        memset(&o, 0, sizeof o); sm_reset(&s);
        bad = 0;
        for (uint32_t t = 1; t <= 300; t++) {
            uint16_t w = oracle_tick(&o, 0x7FFF);
            uint16_t g = fn(0x7FFF, s.debounce, s.repeat, s.ordinal);
            if (w != g) bad++;
        }
        CHECK(bad == 0, "all-keys 300-tick hold: %u ticks differ from the pre-UX ISR", bad);
    }

    static const uint32_t seeds[3] = { 0x2C53Du, 0xF00D5u, 0x0C0FFEEu };
    for (int k = 0; k < 3; k++) {
        eq_t r = run_equivalence(fn, 1000000u, seeds[k]);
        CHECK(r.mismatches == 0,
              "seed %#x: %u of %u ticks differ from the pre-UX ISR (first at %u)",
              (unsigned)seeds[k], r.mismatches, r.ticks, r.first_bad);
        /* Coverage floor, so a trace that never repeats cannot pass vacuously. */
        CHECK(r.events > 5000 && r.repeats > 5000,
              "seed %#x: trace too thin (%u events, %u repeats)",
              (unsigned)seeds[k], r.events, r.repeats);
        if (verbose)
            printf("  seed %#9x: %u ticks, %u events (%u repeats), %u mismatches\n",
                   (unsigned)seeds[k], r.ticks, r.events, r.repeats, r.mismatches);
    }
}

/* H. Accelerator thresholds, and the time table in button_scan.h. */
static void check_accel(accel_fn_t acc, bool verbose)
{
    int bad = 0, first_bad = -1;
    for (int n = 0; n <= 255; n++) {
        uint8_t want = n >= 18 ? 10 : n >= 11 ? 5 : n >= 5 ? 2 : 1;
        if (acc((uint8_t)n) != want) { bad++; if (first_bad < 0) first_bad = n; }
    }
    CHECK(bad == 0, "accel: %d ordinals wrong (first: ordinal %d -> %u)",
          bad, first_bad, first_bad >= 0 ? acc((uint8_t)first_bad) : 0);

    /* Time of each threshold after the confirmed press: ordinal n is queued
     * (250 + 75*(n-1)) ticks after it. The header documents these. */
    int first_ord[3] = { -1, -1, -1 };      /* first ordinal at x2, x5, x10 */
    static const uint8_t steps[3] = { 2, 5, 10 };
    for (int n = 0; n <= 255; n++)
        for (int j = 0; j < 3; j++)
            if (first_ord[j] < 0 && acc((uint8_t)n) == steps[j]) first_ord[j] = n;
    static const int doc_ms_500[3] = { 1100, 2000, 3050 };
    static const int doc_ms_1k[3]  = {  550, 1000, 1525 };
    for (int j = 0; j < 3; j++) {
        int ticks = first_ord[j] > 0 ? 250 + 75 * (first_ord[j] - 1) : -1;
        CHECK(ticks * 2 == doc_ms_500[j] && ticks == doc_ms_1k[j],
              "accel x%u starts %d ticks after the press (header says %d ms @500 Hz, "
              "%d ms @1 kHz)", steps[j], ticks, doc_ms_500[j], doc_ms_1k[j]);
    }

    /* Displacement in step units while holding RIGHT for H ticks from first
     * contact, summed over the real state machine's events. Values typed in
     * from an independent model; they are the bench predictions in
     * docs/ux-phase-1/buttons.md. */
    static const struct { uint32_t h; int events, units; } table[] = {
        {   69,  0,   0 }, {   70,  1,   1 }, {  320,  2,   2 }, {  395,  3,   3 },
        {  500,  4,   4 },   /* 1 s @500 Hz, 0.5 s @1 kHz */
        { 1000, 11,  17 },   /* 2 s @500 Hz, 1 s @1 kHz   */
        { 1500, 17,  47 },   /* 3 s @500 Hz               */
        { 2000, 24, 112 },   /* 4 s @500 Hz, 2 s @1 kHz   */
        { 2500, 31, 182 },   /* 5 s @500 Hz               */
        { 3000, 37, 242 },   /*              3 s @1 kHz   */
        { 5000, 64, 512 },   /*              5 s @1 kHz   */
    };
    for (size_t k = 0; k < sizeof table / sizeof table[0]; k++) {
        sm_t s;
        sm_reset(&s);
        feed(button_debounce_tick, &s, (uint16_t)(1u << BIT_RIGHT), table[k].h);
        int units = 0;
        for (int i = 0; i < n_ev; i++) units += acc(ev[i].ordinal);
        CHECK(n_ev == table[k].events && units == table[k].units,
              "hold %u ticks: %d events / %d units (want %d / %d)",
              table[k].h, n_ev, units, table[k].events, table[k].units);
        if (verbose)
            printf("  hold %5u ticks (%4.2f s @500 Hz, %4.2f s @1 kHz): "
                   "%2d events, %3d units\n", table[k].h, table[k].h / 500.0,
                   table[k].h / 1000.0, n_ev, units);
    }
}

/* I. The consumer accessor never indexes out of bounds. */
static void check_accessor_bounds(void)
{
    CHECK(button_event_repeats((button_id_t)16) == 0, "id 16 not refused");
    CHECK(button_event_repeats((button_id_t)255) == 0, "id 255 not refused");
    /* Nothing writes the latch on the host (the ISR and inject are
     * compiled out), so every valid id reads its zero initial value. */
    bool ok = true;
    for (int id = 0; id <= (int)BTN_POWER; id++) ok = ok && button_event_repeats((button_id_t)id) == 0;
    CHECK(ok, "latch not zero-initialised");
}

static int run_state_checks(tick_fn_t fn, bool verbose)
{
    int before = failures_in_pass;
    check_debounce(fn);
    check_non_arrows_never_repeat(fn);
    check_repeat_cadence(fn);
    check_reset_on_release(fn);
    check_independent_keys(fn);
    check_ordinal_saturates(fn);
    check_equivalence(fn, verbose);
    return failures_in_pass - before;
}

int main(void)
{
    printf("button scan — debounce, auto-repeat, hold-to-accelerate\n");
    printf("================================================================\n");

    printf("\nreal state machine (drivers/button_scan.c):\n");
    failures_in_pass = 0;
    (void)run_state_checks(button_debounce_tick, true);
    printf("\naccelerator (button_accel_step):\n");
    check_accel(button_accel_step, true);
    check_accessor_bounds();
    int real = failures_in_pass;
    printf("  %s\n", real == 0 ? "ok" : "FAILED");

    printf("\nnegative controls — each broken variant must be caught:\n");
    for (int m = 0; m < MUT_COUNT; m++) {
        g_mut = (mutant_t)m;
        expect_failures = (m != MUT_NONE);
        failures_in_pass = 0;
        int f = run_state_checks(model_tick, false);
        expect_failures = false;
        if (m == MUT_NONE) {
            checks_run++;
            if (f != 0) {
                checks_failed++;
                printf("  FAIL: the unbroken model fails %d checks, so the mutants "
                       "below prove nothing\n", f);
            } else {
                printf("  ok: unbroken model passes every check\n");
            }
            continue;
        }
        checks_run++;
        if (f == 0) {
            checks_failed++;
            printf("  FAIL: mutant '%s' was NOT caught\n", mutant_names[m]);
        } else {
            printf("  caught mutant: %-26s (%d checks fired)\n", mutant_names[m], f);
        }
    }
    g_mut = MUT_NONE;

    for (int a = ACC_X2_FROM_4; a < ACC_COUNT; a++) {
        g_acc = (acc_mut_t)a;
        expect_failures = true;
        failures_in_pass = 0;
        check_accel(mutant_accel, false);
        int f = failures_in_pass;
        expect_failures = false;
        checks_run++;
        if (f == 0) {
            checks_failed++;
            printf("  FAIL: accel mutant '%s' was NOT caught\n", acc_names[a]);
        } else {
            printf("  caught accel mutant: %-20s (%d checks fired)\n", acc_names[a], f);
        }
    }
    g_acc = ACC_REAL;

    printf("\n================================================================\n");
    if (checks_failed == 0) {
        printf("PASS — %d checks\n", checks_run);
        return 0;
    }
    printf("FAIL — %d of %d checks failed\n", checks_failed, checks_run);
    return 1;
}
