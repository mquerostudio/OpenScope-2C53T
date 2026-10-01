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
 *
 * Teeth: scripts/test_scope_frontend_map.py copies scope_frontend_map.c,
 * applies one mutation at a time (inverted polarity, GND->AC, CH2 on PD12,
 * ch0 accepted, AF nibble accepted, open-drain accepted, GND packed as 2,
 * wrong CH2 shift, swapped 20M bits, CH2 claimed MEASURED, GND claimed
 * MEASURED, 20M claimed PROVISIONAL) and requires this suite to fail.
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
