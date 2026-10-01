/*
 * Host tests for scope_frontend_map.c — the decisions behind UX piece 18
 * (channel coupling relay, software GND, 20 MHz limit request).
 *
 * The hardware facts are not testable here; what is tested is that the code
 * says exactly what the evidence says, so a later "fix" that drifts from the
 * evidence goes red:
 *
 *   1. Relay polarity is STOCK's: stock writes GPIOD BSRR (HIGH) when its
 *      coupling byte is non-zero = DC, BRR (LOW) when zero = AC
 *      (0x0800C846..0x0800C93E, 0x0802E24E..0x0802E272). Transcribed below
 *      independently of the implementation.
 *   2. CH1 is PD12 and CH2 is PD13; channel 0 is a refusal, not CH1.
 *   3. GND is software and holds the relay at DC (never LOW).
 *   4. Only a general-purpose push-pull output nibble counts as "the write can
 *      reach the relay". 0xB (AF push-pull, EXMC A17) is exactly the
 *      configuration that swallowed every write until 2026-08-15.
 *   5. The legacy 0x1E param never carries the GND code 2 and only ever sets
 *      bits 0, 2, 4, 5.
 *   6. Tiers: CH1 DC/AC MEASURED, CH2 DC/AC PROVISIONAL, GND and 20M NONE.
 *   7. The in-force record (fpga.c keeps one byte per channel): 0 = never
 *      applied, coupling + 1 otherwise; a never-applied or junk record is
 *      never a soft GND.
 *   8. The record is believed only while the pin still says so: CFGHR nibble
 *      still a GP push-pull output, ODT still at the level the recorded
 *      coupling drives. A strap, the shell gpio writer or an AF re-posture
 *      makes it "unknown" (review finding 2026-10-02: stale record).
 *   9. The label view draws what is IN FORCE, never the request, and flags
 *      every disagreement (review finding 2026-10-02: persisted GND in a build
 *      that cannot drive the relay must not read as GND).
 *
 * Teeth: scripts/test_scope_frontend_map.py copies scope_frontend_map.c,
 * applies one mutation at a time (inverted polarity, GND->AC, CH2 on PD12,
 * ch0 accepted, AF nibble accepted, open-drain accepted, GND packed as 2,
 * wrong CH2 shift, swapped 20M bits, CH2 claimed MEASURED, GND claimed
 * MEASURED, 20M claimed PROVISIONAL, never-applied flagged soft GND, record
 * encode/decode broken, CFGHR nibble off by one pin, stale record believed
 * after a latch move or a re-posture, label showing the request) and
 * requires this suite to fail.
 */

#include "../src/drivers/scope_frontend_map.h"

#include <stdio.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        if (!(cond)) {                                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                       \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
            failures++;                                                       \
        }                                                                     \
    } while (0)

/* Stock's coupling byte ms[0]/ms[1]: 0 = AC, 1 = DC (desk sweep 2026-08-15 §4;
 * label table 0x0804C7C4 = {"AC","DC"}). Stock has no GND value. */
static int stock_ms_byte(coupling_t c)
{
    return (c == COUPLING_AC) ? 0 : 1;
}

static void test_enum_matches_persisted_codes(void)
{
    /* config.h stores coupling as 0=DC, 1=AC, 2=GND and settings_store.c
     * casts it straight back; a reordered enum would restore the wrong relay. */
    CHECK(COUPLING_DC == 0 && COUPLING_AC == 1 && COUPLING_GND == 2,
          "coupling_t must stay 0=DC 1=AC 2=GND (persisted as raw bytes)");
}

static void test_relay_polarity_is_stocks(void)
{
    CHECK(scope_fe_coupling_relay_high(COUPLING_DC) == (stock_ms_byte(COUPLING_DC) != 0),
          "DC must drive the relay HIGH (stock BSRR)");
    CHECK(scope_fe_coupling_relay_high(COUPLING_AC) == (stock_ms_byte(COUPLING_AC) != 0),
          "AC must drive the relay LOW (stock BRR)");
    CHECK(scope_fe_coupling_relay_high(COUPLING_DC) == true, "DC -> HIGH");
    CHECK(scope_fe_coupling_relay_high(COUPLING_AC) == false, "AC -> LOW");
}

static void test_soft_gnd_holds_dc(void)
{
    CHECK(scope_fe_coupling_is_soft_gnd(COUPLING_GND), "GND must be flagged software");
    CHECK(!scope_fe_coupling_is_soft_gnd(COUPLING_DC), "DC is not a soft GND");
    CHECK(!scope_fe_coupling_is_soft_gnd(COUPLING_AC), "AC is not a soft GND");
    CHECK(scope_fe_coupling_relay_high(COUPLING_GND) == true,
          "soft GND must hold the relay at DC (HIGH), not AC");
    CHECK(scope_fe_coupling_relay_high((coupling_t)7) == true,
          "an out-of-range coupling value must hold DC");
    /* Review 2026-10-02: a never-applied channel (every channel on a build
     * that refuses) flagged as soft GND would have its measurements
     * suppressed and its trace flattened for nothing. */
    CHECK(!scope_fe_coupling_is_soft_gnd(COUPLING_COUNT),
          "never applied (COUPLING_COUNT) is not a soft GND");
    CHECK(!scope_fe_coupling_is_soft_gnd((coupling_t)7),
          "an out-of-range coupling value is not a soft GND");
}

static void test_in_force_record(void)
{
    CHECK(scope_fe_in_force_encode(COUPLING_DC) == 1, "DC records as 1");
    CHECK(scope_fe_in_force_encode(COUPLING_AC) == 2, "AC records as 2");
    CHECK(scope_fe_in_force_encode(COUPLING_GND) == 3, "GND records as 3");
    CHECK(scope_fe_in_force_encode(COUPLING_COUNT) == 0,
          "COUPLING_COUNT must encode as 0 (never applied), not as a value");
    CHECK(scope_fe_in_force_encode((coupling_t)7) == 0, "junk encodes as 0");

    CHECK(scope_fe_in_force_decode(0) == COUPLING_COUNT, "0 = never applied");
    CHECK(scope_fe_in_force_decode(1) == COUPLING_DC, "1 = DC");
    CHECK(scope_fe_in_force_decode(2) == COUPLING_AC, "2 = AC");
    CHECK(scope_fe_in_force_decode(3) == COUPLING_GND, "3 = GND");
    CHECK(scope_fe_in_force_decode(4) == COUPLING_COUNT, "4 is not a record");
    CHECK(scope_fe_in_force_decode(255) == COUPLING_COUNT, "255 is not a record");
    for (int c = 0; c < (int)COUPLING_COUNT; c++)
        CHECK(scope_fe_in_force_decode(scope_fe_in_force_encode((coupling_t)c)) == (coupling_t)c,
              "round trip of %d", c);
    CHECK(!scope_fe_coupling_is_soft_gnd(scope_fe_in_force_decode(0)),
          "a never-applied record is not a soft GND");
}

/* GPIOD CFGHR values, by name. PD8..PD15 are nibbles 0..7; PD12 = 4, PD13 = 5. */
#define CRH(pd13, pd12, rest)  (((uint32_t)(pd13) << 20) | ((uint32_t)(pd12) << 16) | (rest))
#define ODT_PD12 (1u << 12)
#define ODT_PD13 (1u << 13)

static void test_cfg_nibble_from_register(void)
{
    const uint32_t ours  = 0xBB4BBBBBu;            /* 2026-08-15 bench read */
    const uint32_t stock = CRH(0x1, 0x1, 0xBB00BBBBu);
    CHECK(scope_fe_coupling_cfg_nibble(1, ours) == 0xB, "PD12 nibble of 0xBB4BBBBB is 0xB");
    CHECK(scope_fe_coupling_cfg_nibble(2, ours) == 0x4, "PD13 nibble of 0xBB4BBBBB is 0x4");
    CHECK(scope_fe_coupling_cfg_nibble(1, stock) == 0x1, "stock PD12 nibble 0x1");
    CHECK(scope_fe_coupling_cfg_nibble(2, stock) == 0x1, "stock PD13 nibble 0x1");
    CHECK(!scope_fe_coupling_pin_drivable(1, ours) && !scope_fe_coupling_pin_drivable(2, ours),
          "our 2026-08-15 CFGHR must refuse both relays");
    CHECK(scope_fe_coupling_pin_drivable(1, stock) && scope_fe_coupling_pin_drivable(2, stock),
          "stock's CFGHR must allow both relays");
    /* Neighbours as outputs, the relay pins AF: an off-by-one-pin shift
     * would read PD11 (bits 15:12) or PD14 (bits 27:24) and say yes. */
    const uint32_t neighbours = 0x01BB1000u;
    CHECK(!scope_fe_coupling_pin_drivable(1, neighbours), "PD12 AF with PD11 output: refuse");
    CHECK(!scope_fe_coupling_pin_drivable(2, neighbours), "PD13 AF with PD14 output: refuse");
    /* One channel taken, the other not: each reads its own nibble. */
    const uint32_t only12 = CRH(0xB, 0x1, 0u);
    CHECK(scope_fe_coupling_pin_drivable(1, only12) && !scope_fe_coupling_pin_drivable(2, only12),
          "PD12 output / PD13 AF: CH1 only");
    const uint32_t only13 = CRH(0x1, 0xB, 0u);
    CHECK(!scope_fe_coupling_pin_drivable(1, only13) && scope_fe_coupling_pin_drivable(2, only13),
          "PD12 AF / PD13 output: CH2 only");
    /* A bad channel reads as the reset input nibble and is never drivable. */
    CHECK(scope_fe_coupling_cfg_nibble(0, 0x11111111u) == 0x4, "ch0 nibble reads as input");
    CHECK(scope_fe_coupling_cfg_nibble(3, 0x11111111u) == 0x4, "ch3 nibble reads as input");
    CHECK(!scope_fe_coupling_pin_drivable(0, 0x11111111u), "ch0 never drivable");
    CHECK(!scope_fe_coupling_pin_drivable(3, 0x11111111u), "ch3 never drivable");
}

static void test_in_force_verified_against_pin(void)
{
    const uint32_t out  = CRH(0x1, 0x1, 0u);       /* both GP push-pull outputs */
    const uint8_t  rDC  = scope_fe_in_force_encode(COUPLING_DC);
    const uint8_t  rAC  = scope_fe_in_force_encode(COUPLING_AC);
    const uint8_t  rGND = scope_fe_in_force_encode(COUPLING_GND);

    /* Consistent record and pin: believed. */
    CHECK(scope_fe_coupling_in_force(1, rDC,  out, ODT_PD12) == COUPLING_DC,  "CH1 DC, latch HIGH");
    CHECK(scope_fe_coupling_in_force(1, rAC,  out, 0u)       == COUPLING_AC,  "CH1 AC, latch LOW");
    CHECK(scope_fe_coupling_in_force(1, rGND, out, ODT_PD12) == COUPLING_GND, "CH1 GND, latch HIGH");
    CHECK(scope_fe_coupling_in_force(2, rDC,  out, ODT_PD13) == COUPLING_DC,  "CH2 DC, latch HIGH");
    CHECK(scope_fe_coupling_in_force(2, rAC,  out, 0u)       == COUPLING_AC,  "CH2 AC, latch LOW");

    /* Latch moved by another writer since the apply: unknown. */
    CHECK(scope_fe_coupling_in_force(1, rDC,  out, 0u)       == COUPLING_COUNT, "DC record, latch LOW");
    CHECK(scope_fe_coupling_in_force(1, rAC,  out, ODT_PD12) == COUPLING_COUNT, "AC record, latch HIGH");
    CHECK(scope_fe_coupling_in_force(1, rGND, out, 0u)       == COUPLING_COUNT,
          "GND record, latch LOW: the relay is in AC, not the soft GND's DC");
    CHECK(!scope_fe_coupling_is_soft_gnd(scope_fe_coupling_in_force(1, rGND, out, 0u)),
          "a stale GND record must not keep the trace flattened");
    /* `fpga reinit strap_pd1213=2` holds both LOW: a DC record on either is stale. */
    CHECK(scope_fe_coupling_in_force(1, rDC, out, 0u) == COUPLING_COUNT &&
          scope_fe_coupling_in_force(2, rDC, out, 0u) == COUPLING_COUNT,
          "strap LOW makes both DC records unknown");

    /* Each channel reads its own ODT bit. */
    CHECK(scope_fe_coupling_in_force(2, rDC, out, ODT_PD12) == COUPLING_COUNT,
          "CH2 must read PD13, not PD12");
    CHECK(scope_fe_coupling_in_force(1, rDC, out, ODT_PD13) == COUPLING_COUNT,
          "CH1 must read PD12, not PD13");

    /* Re-postured since the apply (AF / input / open-drain): unknown, whatever the latch says. */
    CHECK(scope_fe_coupling_in_force(1, rDC, CRH(0x1, 0xB, 0u), ODT_PD12) == COUPLING_COUNT,
          "PD12 back to AF (EXMC A17): unknown");
    CHECK(scope_fe_coupling_in_force(2, rDC, CRH(0x4, 0x1, 0u), ODT_PD13) == COUPLING_COUNT,
          "PD13 back to input: unknown");
    CHECK(scope_fe_coupling_in_force(1, rAC, CRH(0x1, 0x5, 0u), 0u) == COUPLING_COUNT,
          "PD12 open-drain: unknown");

    /* No record, junk record, bad channel. */
    CHECK(scope_fe_coupling_in_force(1, 0u, out, ODT_PD12) == COUPLING_COUNT, "never applied");
    CHECK(scope_fe_coupling_in_force(1, 9u, out, ODT_PD12) == COUPLING_COUNT, "junk record");
    CHECK(scope_fe_coupling_in_force(0, rDC, 0x11111111u, 0xFFFFu) == COUPLING_COUNT, "ch0");
    CHECK(scope_fe_coupling_in_force(3, rDC, 0x11111111u, 0xFFFFu) == COUPLING_COUNT, "ch3");
}

static void test_label_view(void)
{
    scope_fe_coupling_view_t v;

    v = scope_fe_coupling_view(1, COUPLING_DC, COUPLING_DC);
    CHECK(v.shown == COUPLING_DC && !v.not_set && v.tier == SCOPE_FE_TIER_MEASURED,
          "CH1 DC requested and in force");
    v = scope_fe_coupling_view(2, COUPLING_AC, COUPLING_AC);
    CHECK(v.shown == COUPLING_AC && !v.not_set && v.tier == SCOPE_FE_TIER_PROVISIONAL,
          "CH2 AC requested and in force: provisional");
    v = scope_fe_coupling_view(1, COUPLING_GND, COUPLING_GND);
    CHECK(v.shown == COUPLING_GND && !v.not_set && v.tier == SCOPE_FE_TIER_NONE,
          "GND in force: shown, tier NONE (software)");

    /* Boot with FPGA_COUPLING_BOOT_RESTORE=0 and a persisted AC label. */
    v = scope_fe_coupling_view(1, COUPLING_AC, COUPLING_DC);
    CHECK(v.shown == COUPLING_DC && v.not_set,
          "AC requested, DC in force: show DC and flag it, never AC");
    /* Persisted GND on a build that cannot drive the relay (review 2026-10-02). */
    v = scope_fe_coupling_view(1, COUPLING_GND, COUPLING_COUNT);
    CHECK(v.shown == COUPLING_COUNT && v.not_set && v.tier == SCOPE_FE_TIER_NONE,
          "GND requested, nothing in force: unknown, flagged, NONE -- not GND");
    /* GND requested but DC in force: the tier is DC's, not the request's. */
    v = scope_fe_coupling_view(1, COUPLING_GND, COUPLING_DC);
    CHECK(v.shown == COUPLING_DC && v.not_set && v.tier == SCOPE_FE_TIER_MEASURED,
          "GND requested, DC in force: DC's tier");
    /* Unknown in force is never "set", even against a junk request. */
    v = scope_fe_coupling_view(1, COUPLING_COUNT, COUPLING_COUNT);
    CHECK(v.shown == COUPLING_COUNT && v.not_set, "unknown is never set");
    v = scope_fe_coupling_view(1, COUPLING_DC, (coupling_t)7);
    CHECK(v.shown == COUPLING_COUNT && v.not_set, "junk in force reads as unknown");
}

static void test_pin_map(void)
{
    CHECK(scope_fe_coupling_pin(1) == 12, "CH1 is PD12, got %u", scope_fe_coupling_pin(1));
    CHECK(scope_fe_coupling_pin(2) == 13, "CH2 is PD13, got %u", scope_fe_coupling_pin(2));
    CHECK(scope_fe_coupling_pin_mask(1) == (1u << 12), "CH1 mask");
    CHECK(scope_fe_coupling_pin_mask(2) == (1u << 13), "CH2 mask");
    /* 0 is the trap: the range hook is 0-based, the shell 1-based. */
    CHECK(scope_fe_coupling_pin(0) == 0xFF && scope_fe_coupling_pin_mask(0) == 0,
          "channel 0 must be refused, not mapped to CH1");
    CHECK(scope_fe_coupling_pin(3) == 0xFF && scope_fe_coupling_pin_mask(3) == 0,
          "channel 3 must be refused");
    CHECK(scope_fe_coupling_pin(255) == 0xFF && scope_fe_coupling_pin_mask(255) == 0,
          "channel 255 must be refused");
}

static void test_output_nibble(void)
{
    /* Exhaustive: CNF[1:0]:MODE[1:0]. True only for CNF=00 (GP push-pull)
     * with MODE != 00 (an output speed). */
    for (uint32_t n = 0; n < 16u; n++) {
        bool want = (n == 0x1u || n == 0x2u || n == 0x3u);
        CHECK(scope_fe_nibble_is_gp_pushpull_output(n) == want,
              "nibble 0x%X: want %d", (unsigned)n, (int)want);
    }
    /* The bench readings, by name. Ours on 2026-08-15: GPIOD CFGHR =
     * 0xBB4BBBBB -> PD12 nibble 0xB (AF, EXMC A17), PD13 nibble 0x4 (input).
     * Stock (Exp E SWD dump): PD12 = PD13 = 0x1. */
    const uint32_t ours_crh = 0xBB4BBBBBu;
    CHECK(!scope_fe_nibble_is_gp_pushpull_output(ours_crh >> 16),
          "PD12 in EXMC AF (0xB) must NOT count as drivable");
    CHECK(!scope_fe_nibble_is_gp_pushpull_output(ours_crh >> 20),
          "PD13 as floating input (0x4) must NOT count as drivable");
    CHECK(scope_fe_nibble_is_gp_pushpull_output(0x1u),
          "stock's PD12/PD13 nibble 0x1 must count as drivable");
    /* Upper bits are ignored (the caller shifts a whole register). */
    CHECK(scope_fe_nibble_is_gp_pushpull_output(0xABCD1u),
          "only the low nibble may decide");
}

static void test_word_param(void)
{
    struct { coupling_t c1; bool b1; coupling_t c2; bool b2; uint8_t want; } v[] = {
        { COUPLING_DC,  false, COUPLING_DC,  false, 0x00 },
        { COUPLING_AC,  false, COUPLING_DC,  false, 0x01 },
        { COUPLING_DC,  false, COUPLING_AC,  false, 0x04 },
        { COUPLING_AC,  false, COUPLING_AC,  false, 0x05 },
        { COUPLING_DC,  true,  COUPLING_DC,  false, 0x10 },
        { COUPLING_DC,  false, COUPLING_DC,  true,  0x20 },
        { COUPLING_AC,  true,  COUPLING_AC,  true,  0x35 },
        { COUPLING_GND, false, COUPLING_DC,  false, 0x00 },   /* GND packs as DC */
        { COUPLING_DC,  false, COUPLING_GND, false, 0x00 },
        { COUPLING_GND, true,  COUPLING_GND, true,  0x30 },
        { (coupling_t)7, false, (coupling_t)9, false, 0x00 }, /* junk packs as DC */
    };
    for (size_t i = 0; i < sizeof v / sizeof v[0]; i++) {
        uint8_t got = scope_fe_coupling_word_param(v[i].c1, v[i].b1, v[i].c2, v[i].b2);
        CHECK(got == v[i].want, "vector %u: want 0x%02X got 0x%02X",
              (unsigned)i, v[i].want, got);
    }
    for (int c1 = 0; c1 < 3; c1++)
        for (int c2 = 0; c2 < 3; c2++)
            for (int b = 0; b < 4; b++) {
                uint8_t p = scope_fe_coupling_word_param((coupling_t)c1, b & 1,
                                                         (coupling_t)c2, (b >> 1) & 1);
                CHECK((p & ~0x35u) == 0, "param 0x%02X sets a bit outside 0,2,4,5", p);
                CHECK((p & 0x03u) != 0x02u && (p & 0x0Cu) != 0x08u,
                      "param 0x%02X carries the GND code 2", p);
            }
}

static void test_tiers(void)
{
    CHECK(scope_fe_coupling_tier(1, COUPLING_DC) == SCOPE_FE_TIER_MEASURED, "CH1 DC MEASURED");
    CHECK(scope_fe_coupling_tier(1, COUPLING_AC) == SCOPE_FE_TIER_MEASURED, "CH1 AC MEASURED");
    CHECK(scope_fe_coupling_tier(2, COUPLING_DC) == SCOPE_FE_TIER_PROVISIONAL,
          "CH2 DC is stock-decode only: PROVISIONAL");
    CHECK(scope_fe_coupling_tier(2, COUPLING_AC) == SCOPE_FE_TIER_PROVISIONAL,
          "CH2 AC is stock-decode only: PROVISIONAL");
    CHECK(scope_fe_coupling_tier(1, COUPLING_GND) == SCOPE_FE_TIER_NONE,
          "GND has no hardware: NONE");
    CHECK(scope_fe_coupling_tier(2, COUPLING_GND) == SCOPE_FE_TIER_NONE, "CH2 GND NONE");
    CHECK(scope_fe_coupling_tier(1, COUPLING_COUNT) == SCOPE_FE_TIER_NONE,
          "never-applied (COUPLING_COUNT) must be NONE");
    CHECK(scope_fe_coupling_tier(0, COUPLING_DC) == SCOPE_FE_TIER_NONE, "ch0 NONE");
    CHECK(scope_fe_coupling_tier(3, COUPLING_DC) == SCOPE_FE_TIER_NONE, "ch3 NONE");
    CHECK(scope_fe_bw_limit_tier() == SCOPE_FE_TIER_NONE,
          "20M has no known hardware path: NONE");
}

static void test_tags(void)
{
    CHECK(strcmp(scope_fe_tier_tag(SCOPE_FE_TIER_MEASURED), "") == 0, "MEASURED tag empty");
    CHECK(strcmp(scope_fe_tier_tag(SCOPE_FE_TIER_PROVISIONAL), "~") == 0,
          "PROVISIONAL tag is the scope_cal tilde");
    CHECK(strcmp(scope_fe_tier_tag(SCOPE_FE_TIER_NONE), "no hw") == 0, "NONE tag");
    CHECK(scope_fe_tier_tag((scope_fe_tier_t)42) != NULL &&
          strcmp(scope_fe_tier_tag((scope_fe_tier_t)42), "no hw") == 0,
          "an unknown tier must read as no hw, never NULL");
    CHECK(strlen(scope_fe_tier_tag(SCOPE_FE_TIER_NONE)) <= 6, "tags stay short (8 px font)");
}

int main(void)
{
    test_enum_matches_persisted_codes();
    test_relay_polarity_is_stocks();
    test_soft_gnd_holds_dc();
    test_in_force_record();
    test_cfg_nibble_from_register();
    test_in_force_verified_against_pin();
    test_label_view();
    test_pin_map();
    test_output_nibble();
    test_word_param();
    test_tiers();
    test_tags();

    if (failures) {
        printf("test_scope_frontend_map: %d FAILURE(S)\n", failures);
        return 1;
    }
    printf("test_scope_frontend_map: all checks passed\n");
    return 0;
}
