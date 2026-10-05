/*
 * Host tests for the Coupling and 20M rows of Menu > Channel
 * (src/ui/coupling_row.c, used by menu_tree.c and the bench shell's
 * `fpga scope coupling-set`).
 *
 * Upstream EXP-70 found the coupling control INERT: a label that cycled while
 * the relay stayed DC. Its fix made fpga_apply_coupling() the one writer of
 * PD12/PD13, verified by readback. What is pinned here, against a stub writer
 * that can be told to refuse:
 *
 *   1. Only DC and AC are offered; GND is never passed to the writer.
 *   2. The label moves only when the writer says the relay did.
 *   3. A refusal reads "<label>  <asked> NOT SET" until a request lands, per
 *      channel, and the writer gets the 0-based channel index.
 *   4. The 20M row's reason and value are upstream's: greyed, "n/a".
 *
 * NEGATIVE CONTROL: a setter that relabels before asking the writer (the
 * pre-EXP-70 shape) must fail check 2.
 */

#include "../src/ui/coupling_row.h"
#include "../src/ui/scope_state.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;
static int checks = 0;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        checks++;                                                             \
        if (!(cond)) {                                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                       \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
            failures++;                                                       \
        }                                                                     \
    } while (0)

/* Stub relay writer: records every call, lands only when told to. */
static bool    g_accept = true;
static int     g_calls;
static uint8_t g_last_ch, g_last_v;
static bool    g_saw_gnd;

bool fpga_apply_coupling(uint8_t ch, uint8_t coupling)
{
    g_calls++;
    g_last_ch = ch;
    g_last_v = coupling;
    if (coupling == COUPLING_GND) g_saw_gnd = true;
    return g_accept && coupling != COUPLING_GND;
}

/* The pre-EXP-70 shape: relabel, then (maybe) drive. */
static bool bad_set(uint8_t ci, uint8_t v)
{
    channel_state_t *c = ci ? &scope_state_get()->ch2 : &scope_state_get()->ch1;
    c->coupling = (coupling_t)v;
    return fpga_apply_coupling(ci, v);
}

typedef bool (*setter_t)(uint8_t, uint8_t);

/* Check 2 for a given setter; returns the number of violations. */
static int label_follows_relay(setter_t set)
{
    int bad = 0;
    scope_state_t *ss = scope_state_get();
    ss->ch1.coupling = COUPLING_DC;
    g_accept = false;
    (void)set(0, COUPLING_AC);
    if (ss->ch1.coupling != COUPLING_DC) bad++;
    g_accept = true;
    (void)set(0, COUPLING_AC);
    if (ss->ch1.coupling != COUPLING_AC) bad++;
    (void)set(0, COUPLING_DC);
    return bad;
}

static void test_options(void)
{
    CHECK(COUPLING_ROW_OPTIONS == 2u, "DC and AC only (got %u)", COUPLING_ROW_OPTIONS);
    CHECK(strcmp(coupling_labels[0], "DC") == 0 && strcmp(coupling_labels[1], "AC") == 0,
          "options 0/1 are DC/AC");

    scope_state_t *ss = scope_state_get();
    ss->ch1.coupling = COUPLING_DC;
    g_accept = true;
    g_calls = 0;
    g_saw_gnd = false;
    CHECK(!coupling_row_set(0, COUPLING_GND), "GND refused");
    CHECK(!coupling_row_set(0, 7u), "out-of-range refused");
    CHECK(g_calls == 0 && !g_saw_gnd, "GND / out of range never reach the writer (%d calls)",
          g_calls);
    CHECK(ss->ch1.coupling == COUPLING_DC, "label kept after a GND request");
    (void)coupling_row_set(0, COUPLING_DC);
}

static void test_label_follows_relay(void)
{
    CHECK(label_follows_relay(coupling_row_set) == 0, "label moves only when the relay did");

    scope_state_t *ss = scope_state_get();
    g_accept = true;
    CHECK(coupling_row_set(1, COUPLING_AC) && g_last_ch == 1u && g_last_v == COUPLING_AC,
          "CH2 -> writer channel 1 (0-based), value AC");
    CHECK(ss->ch2.coupling == COUPLING_AC && ss->ch1.coupling == COUPLING_DC,
          "only CH2's label moved");
    (void)coupling_row_set(1, COUPLING_DC);
}

static void test_refusal_text(void)
{
    char buf[32];
    scope_state_t *ss = scope_state_get();
    g_accept = true;
    (void)coupling_row_set(0, COUPLING_DC);
    (void)coupling_row_set(1, COUPLING_DC);

    const char *t = coupling_row_label(0, ss->ch1.coupling, buf, sizeof buf);
    CHECK(strcmp(t, "DC") == 0, "landed: plain label (got \"%s\")", t);

    g_accept = false;
    CHECK(!coupling_row_set(0, COUPLING_AC), "refused request returns false");
    t = coupling_row_label(0, ss->ch1.coupling, buf, sizeof buf);
    CHECK(strcmp(t, "DC  AC NOT SET") == 0, "refusal shows relay then intent (got \"%s\")", t);
    CHECK(coupling_row_refused(0) == COUPLING_AC + 1u, "refusal recorded for CH1");
    t = coupling_row_label(1, ss->ch2.coupling, buf, sizeof buf);
    CHECK(strcmp(t, "DC") == 0, "CH2 untouched by CH1's refusal (got \"%s\")", t);

    (void)coupling_row_set(0, COUPLING_GND);
    t = coupling_row_label(0, ss->ch1.coupling, buf, sizeof buf);
    CHECK(strcmp(t, "DC  GND NOT SET") == 0, "GND request reads NOT SET (got \"%s\")", t);

    g_accept = true;
    CHECK(coupling_row_set(0, COUPLING_AC), "next request lands");
    t = coupling_row_label(0, ss->ch1.coupling, buf, sizeof buf);
    CHECK(strcmp(t, "AC") == 0 && coupling_row_refused(0) == 0u,
          "a landing clears the refusal (got \"%s\")", t);
    (void)coupling_row_set(0, COUPLING_DC);
}

static void test_bw_row(void)
{
    CHECK(strcmp(COUPLING_ROW_BW_VALUE, "n/a") == 0, "20M value reads n/a");
    CHECK(strcmp(COUPLING_ROW_BW_REASON, "No hardware path known (EXP-70)") == 0,
          "20M greyed with upstream's EXP-70 reason");
}

static void test_negative_control(void)
{
    CHECK(label_follows_relay(bad_set) > 0,
          "NEGATIVE CONTROL: relabel-before-write must be caught");
}

int main(void)
{
    scope_state_init(scope_state_get());
    test_options();
    test_label_follows_relay();
    test_refusal_text();
    test_bw_row();
    test_negative_control();
    printf("test_coupling_row: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
