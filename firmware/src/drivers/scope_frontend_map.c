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
