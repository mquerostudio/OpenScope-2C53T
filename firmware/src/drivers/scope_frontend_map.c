/*
 * OpenScope 2C53T - scope front-end control map (coupling, 20 MHz limit)
 *
 * See scope_frontend_map.h for the hardware evidence. Everything here is a
 * pure function of its arguments so the host test can pin it down; fpga.c
 * owns the registers.
 */

#include "scope_frontend_map.h"

uint8_t scope_fe_coupling_pin(uint8_t ch)
{
    if (ch == 1u) return SCOPE_FE_CH1_COUPLING_PIN;
    if (ch == 2u) return SCOPE_FE_CH2_COUPLING_PIN;
    return 0xFFu;
}

uint32_t scope_fe_coupling_pin_mask(uint8_t ch)
{
    uint8_t pin = scope_fe_coupling_pin(ch);
    return (pin < 16u) ? (1u << pin) : 0u;
}

/* Stock polarity: ms[ch] != 0 (DC) -> GPIOD BSRR (set), 0 (AC) -> BRR
 * (0x0800C846..0x0800C93E, 0x0802E24E..0x0802E272). The software GND holds
 * DC: it is the boot default and the state with the most bench evidence, and
 * GND<->DC then never clicks the relay. */
bool scope_fe_coupling_relay_high(coupling_t c)
{
    return c != COUPLING_AC;
}

bool scope_fe_coupling_is_soft_gnd(coupling_t c)
{
    return c == COUPLING_GND;
}

/* CFGxR nibble = CNF[1:0]:MODE[1:0]. MODE 00 = input; CNF 00 with MODE != 00
 * = general-purpose push-pull output. Stock's own PD12/PD13 nibble is 0x1
 * (Exp E SWD dump); our reset/LCD default for PD12 was 0xB (AF push-pull,
 * EXMC A17), in which ODT writes are ignored. */
bool scope_fe_nibble_is_gp_pushpull_output(uint32_t nibble)
{
    nibble &= 0xFu;
    return (nibble & 0x3u) != 0u && (nibble & 0xCu) == 0u;
}

uint32_t scope_fe_coupling_cfg_nibble(uint8_t ch, uint32_t cfghr)
{
    const uint8_t pin = scope_fe_coupling_pin(ch);

    if (pin < 8u || pin > 15u)
        return 0x4u;                            /* reset floating input */
    return (cfghr >> ((pin - 8u) * 4u)) & 0xFu;
}

bool scope_fe_coupling_pin_drivable(uint8_t ch, uint32_t cfghr)
{
    return scope_fe_coupling_pin_mask(ch) != 0u &&
           scope_fe_nibble_is_gp_pushpull_output(scope_fe_coupling_cfg_nibble(ch, cfghr));
}

uint8_t scope_fe_in_force_encode(coupling_t c)
{
    if ((unsigned)c >= (unsigned)COUPLING_COUNT)
        return 0u;
    return (uint8_t)((unsigned)c + 1u);
}

coupling_t scope_fe_in_force_decode(uint8_t rec)
{
    if (rec == 0u || rec > (uint8_t)COUPLING_COUNT)
        return COUPLING_COUNT;
    return (coupling_t)(rec - 1u);
}

/* Believe the record only while the pin still says so. The latch level is
 * the one fpga_apply_coupling() drove for that coupling (HIGH for DC and the
 * soft GND, LOW for AC), so a mismatch can only come from another writer. */
coupling_t scope_fe_coupling_in_force(uint8_t ch, uint8_t rec,
                                      uint32_t cfghr, uint32_t odt)
{
    const coupling_t c    = scope_fe_in_force_decode(rec);
    const uint32_t   mask = scope_fe_coupling_pin_mask(ch);

    if (c == COUPLING_COUNT || mask == 0u)
        return COUPLING_COUNT;
    if (!scope_fe_coupling_pin_drivable(ch, cfghr))
        return COUPLING_COUNT;                  /* re-postured: AF, input, OD */
    if (((odt & mask) != 0u) != scope_fe_coupling_relay_high(c))
        return COUPLING_COUNT;                  /* latch moved by someone else */
    return c;
}

scope_fe_coupling_view_t scope_fe_coupling_view(uint8_t ch, coupling_t requested,
                                                coupling_t in_force)
{
    scope_fe_coupling_view_t v;

    v.shown   = ((unsigned)in_force < (unsigned)COUPLING_COUNT) ? in_force
                                                                : COUPLING_COUNT;
    v.not_set = (v.shown == COUPLING_COUNT) || (requested != v.shown);
    v.tier    = scope_fe_coupling_tier(ch, v.shown);
    return v;
}

scope_fe_tier_t scope_fe_coupling_tier(uint8_t ch, coupling_t c)
{
    if (scope_fe_coupling_pin(ch) == 0xFFu)
        return SCOPE_FE_TIER_NONE;
    if (c != COUPLING_DC && c != COUPLING_AC)
        return SCOPE_FE_TIER_NONE;              /* GND is software */
    return (ch == 1u) ? SCOPE_FE_TIER_MEASURED  /* bench 2026-08-15, both states */
                      : SCOPE_FE_TIER_PROVISIONAL; /* stock decode only */
}

scope_fe_tier_t scope_fe_bw_limit_tier(void)
{
    return SCOPE_FE_TIER_NONE;
}

static uint8_t scope_fe_coupling_code(coupling_t c)
{
    return (c == COUPLING_AC) ? 1u : 0u;        /* GND and junk pack as DC */
}

uint8_t scope_fe_coupling_word_param(coupling_t c1, bool bw1,
                                     coupling_t c2, bool bw2)
{
    uint8_t param = 0;

    param |= scope_fe_coupling_code(c1);
    param |= (uint8_t)(scope_fe_coupling_code(c2) << 2);
    if (bw1) param |= 0x10u;
    if (bw2) param |= 0x20u;
    return param;
}

const char *scope_fe_tier_tag(scope_fe_tier_t t)
{
    switch (t) {
    case SCOPE_FE_TIER_MEASURED:    return "";
    case SCOPE_FE_TIER_PROVISIONAL: return "~";
    case SCOPE_FE_TIER_NONE:
    default:                        return "no hw";
    }
}
