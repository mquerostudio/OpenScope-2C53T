/*
 * OpenScope 2C53T - scope front-end control map (coupling, 20 MHz limit)
 *
 * Pure decisions behind UX piece 18: which GPIOD bit is a channel's AC/DC
 * relay, which level each coupling choice drives, whether GND is real, what
 * the legacy 0x1E USART word carries, and how much evidence stands behind each
 * control. No register access here: fpga.c applies these decisions to the pins
 * and tests/test_scope_frontend_map.c checks them on the host.
 *
 * Hardware source of truth (flash convention, stock app linked at 0x08007000;
 * full citations in reverse_engineering/analysis_v120/
 * stock_channel_menu_coupling_bw_2026-10-02.md):
 *
 *   COUPLING   PD12 = CH1, PD13 = CH2, HIGH = DC, LOW = AC. Stock's channel
 *              menu row 2 toggles ms[0]/ms[1] with a boolean NOT (clz/lsrs at
 *              0x0800C83C) and writes GPIOD BSRR/BRR (0x0800C846..0x0800C93E);
 *              boot restores them at 0x0802E24E/0x0802E262. CH1 bench-measured
 *              2026-08-15 in both states (fpga.c, AC/DC COUPLING RELAYS block):
 *              DC passes a 300 mV -> 3 V step, AC shows the ~9 Hz high-pass.
 *              CH2 is the stock decode only — never measured on a unit.
 *
 *   GND        Does not exist in hardware. Stock's coupling is two-state: its
 *              label table at 0x0804C7C4 holds only "AC","DC". PC12/PA15 are
 *              input-PATH selects, not disconnects (bench 2026-08-15: ~30x
 *              attenuation, not silence). So GND here is SOFTWARE: the relay
 *              is held at DC (the boot default, the state with the most bench
 *              evidence) and the UI draws a flat line at the channel zero and
 *              suppresses measurements. The trace data is NOT grounded.
 *
 *   20M LIMIT  No hardware path known. Stock's menu row 4 ("20M Limit:") is
 *              ms[8]/ms[9], toggled at 0x0800C826 with no GPIO, SPI3 or USART
 *              write; the only readers recovered are the config save/restore.
 *              The "config_bitfield_a bit 3/7 = BW limit" in
 *              FPGA_PROTOCOL_COMPLETE.md §9 is a misreading of the AT32 HAL
 *              timer input-capture setup (0x08040734: CCTRL CxP/CxCP polarity
 *              bits). The SPI3 runtime opcodes (01..09, +0A) carry none of it
 *              (spi3_runtime_dispatch_2026-08-15.md). Tier NONE until a bench
 *              measurement says otherwise (EXP-69).
 */

#ifndef SCOPE_FRONTEND_MAP_H
#define SCOPE_FRONTEND_MAP_H

#include <stdbool.h>
#include <stdint.h>

#include "scope_state.h"   /* coupling_t */

/* How much evidence stands behind a control reaching the hardware. Same
 * three-step vocabulary as scope_cal / scope_timebase. */
typedef enum {
    SCOPE_FE_TIER_NONE = 0,     /* no hardware path: the request reaches nothing  */
    SCOPE_FE_TIER_PROVISIONAL,  /* path from the stock decode, not bench-measured */
    SCOPE_FE_TIER_MEASURED,     /* bench-measured on a unit                       */
} scope_fe_tier_t;

#define SCOPE_FE_CH1_COUPLING_PIN  12u   /* PD12 */
#define SCOPE_FE_CH2_COUPLING_PIN  13u   /* PD13 */

/* GPIOD pin number of channel ch's coupling relay (ch 1 or 2), or 0xFF for any
 * other ch. 1-based like every channel argument in this firmware. */
uint8_t scope_fe_coupling_pin(uint8_t ch);

/* GPIOD bit mask for that pin, or 0 for a bad channel. */
uint32_t scope_fe_coupling_pin_mask(uint8_t ch);

/* Relay level for a coupling choice: true = HIGH = DC path. DC and the
 * software GND both hold DC; AC is LOW. An out-of-range value holds DC. */
bool scope_fe_coupling_relay_high(coupling_t c);

/* True only for the software GND: the binding must draw a flat line at the
 * channel's zero and suppress that channel's measurements. */
bool scope_fe_coupling_is_soft_gnd(coupling_t c);

/* True when an AT32/STM32F1 GPIO CFGLR/CFGHR nibble is a general-purpose
 * push-pull OUTPUT (CNF = 00, MODE != 00): the only configuration in which an
 * ODT write reaches the relay. An AF nibble (e.g. 0xB, EXMC A17 — the 2026-08-15
 * "writes did nothing" trap), an input, or open-drain all return false. */
bool scope_fe_nibble_is_gp_pushpull_output(uint32_t nibble);

/* Channel ch's relay nibble out of a whole GPIOD CFGHR value (PD8..PD15 live
 * in CFGHR, four bits each: PD12 = bits 19:16, PD13 = bits 23:20). A bad
 * channel returns 0x4, the reset "floating input" nibble, so it can never
 * read as drivable. */
uint32_t scope_fe_coupling_cfg_nibble(uint8_t ch, uint32_t cfghr);

/* Valid channel AND its relay pin is a general-purpose push-pull output in
 * this CFGHR: the precondition fpga_apply_coupling() refuses without. */
bool scope_fe_coupling_pin_drivable(uint8_t ch, uint32_t cfghr);

/* ── The in-force record ────────────────────────────────────────────────
 * fpga.c keeps one byte per channel: 0 = never applied, otherwise the
 * coupling_t + 1. Encode returns 0 for anything that is not DC/AC/GND;
 * decode returns COUPLING_COUNT for 0 and for any byte it did not encode. */
uint8_t    scope_fe_in_force_encode(coupling_t c);
coupling_t scope_fe_in_force_decode(uint8_t rec);

/* What is in force on channel ch, given the record and what the pin shows
 * NOW (the whole GPIOD CFGHR and ODT values). The record is believed only
 * while the pin is still a GP push-pull output AND its output latch holds the
 * level the recorded coupling drives. Anything else means another writer has
 * moved or re-postured the pin since the apply (`fpga reinit strap_pd1213`,
 * the shell gpio writer, a bench init) and returns COUPLING_COUNT = unknown.
 * ODT cannot tell DC from the software GND (both HIGH): that distinction is
 * the record's alone. Also the readback fpga_apply_coupling() requires after
 * its write. */
coupling_t scope_fe_coupling_in_force(uint8_t ch, uint8_t rec,
                                      uint32_t cfghr, uint32_t odt);

/* What a coupling label may claim. THE SCREEN DRAWS WHAT IS IN FORCE, NEVER
 * THE REQUEST (scope_state's chX.coupling): a label that shows the request
 * while the relay does something else is the 2026-08-15 trap. */
typedef struct {
    coupling_t      shown;    /* in-force value; COUPLING_COUNT = unknown ("?") */
    bool            not_set;  /* request != in force: mark it (popup "NOT SET")  */
    scope_fe_tier_t tier;     /* tier of `shown`; NONE when unknown or GND       */
} scope_fe_coupling_view_t;

scope_fe_coupling_view_t scope_fe_coupling_view(uint8_t ch, coupling_t requested,
                                                coupling_t in_force);

/* Evidence tier for channel ch's coupling relay in state c. CH1 DC/AC is
 * MEASURED, CH2 DC/AC PROVISIONAL, GND NONE (it is software), bad ch NONE. */
scope_fe_tier_t scope_fe_coupling_tier(uint8_t ch, coupling_t c);

/* Evidence tier for the 20 MHz bandwidth limit. NONE: see the header. */
scope_fe_tier_t scope_fe_bw_limit_tier(void);

/* cmd_hi of the legacy scope word cmd_lo = 0x1E (FPGA_CMD_COUPLING), as this
 * firmware has always packed it: bits[1:0] CH1 coupling, bits[3:2] CH2
 * coupling (0 = DC, 1 = AC), bit 4 CH1 20M, bit 5 CH2 20M. The packing is the
 * project's own guess, never recovered from stock. The software GND packs as
 * DC because that is what the relay is doing. */
uint8_t scope_fe_coupling_word_param(coupling_t c1, bool bw1,
                                     coupling_t c2, bool bw2);

/* Short UI tag for a tier, for the binding to append to a value:
 * MEASURED "", PROVISIONAL "~" (the scope_cal/timebase convention),
 * NONE "no hw". Never NULL. */
const char *scope_fe_tier_tag(scope_fe_tier_t t);

#endif /* SCOPE_FRONTEND_MAP_H */
