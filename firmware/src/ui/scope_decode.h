/*
 * OpenScope 2C53T - Protocol decode of the frozen scope record (UX phase 1,
 * piece 21: Menu > Display > Decode, off / UART / I2C / SPI / CAN).
 *
 * PURE: no HAL, no LCD, no RTOS. It turns the 8-bit record(s) into the
 * decoders' int16 logic streams (src/decode/), runs the chosen decoder, and
 * says, in one line, what it found or why it could not run. scope_ui.c draws
 * the result in STOP; tests/test_scope_decode.c runs this same code on
 * synthetic records at the real measured sample rates.
 *
 * HOST-VERIFIED ONLY. Nothing here has decoded a real bus on the unit yet
 * (no signal source since 2026-10-05): the on-screen summary carries
 * "UNVERIFIED" until a capture from a known source (the Kode Dot) agrees.
 *
 * WHEN IT RUNS: in STOP, on the frozen record (fpga.c holds the acquisition
 * loop in STOP, piece 6). Decoding the live stream would mean drawing labels
 * over the column compositor at the capture rate, i.e. the flashing the
 * compositor exists to remove; a scope with a 1024-sample record is read
 * stopped anyway. In RUN the row's note says "STOP (OK) decodes".
 *
 * WIRING (two channels, so the minimum each protocol needs):
 *   UART  CH1 = the line (TX or RX), idle high, 8N1, baud from the menu
 *   I2C   CH1 = SDA, CH2 = SCL (both on)
 *   SPI   CH1 = MOSI, CH2 = CLK (both on), mode 0, MSB first, NO chip
 *         select: CS is taken as active for the whole record
 *   CAN   CH1 = CAN_L or the transceiver's RXD (recessive high), bit rate
 *         from the menu. CAN_H is inverted and would not decode.
 *
 * LOGIC LEVELS: per channel, over the record's valid body
 * [SCOPE_RECORD_HEAD_SKIP, 1024): midpoint of min..max with a Schmitt band
 * of 1/8 of the span either side, so noise at the threshold does not make
 * edges. The invalid head (scope_record.h) is held at the first valid
 * sample's level: it cannot fake a start bit. Decoded sample indices are
 * RECORD indices, so a frame maps straight to the STOP view's columns.
 *
 * MEMORY: sdec_work_t (~7 KB) lives in the shared pool (SHMEM_OWNER_DECODE),
 * claimed for one decode and released after it (scope_ui.c). No BSS beyond
 * the three setting bytes.
 */

#ifndef SCOPE_DECODE_H
#define SCOPE_DECODE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "decoder.h"
#include "scope_stopview.h"

#define SDEC_RECORD_N   1024u   /* FPGA_ADC_BUF_SIZE (scope_ui.c asserts)      */
#define SDEC_HEAD       128u    /* SCOPE_RECORD_HEAD_SKIP (asserted likewise)  */
#define SDEC_MIN_SPAN   16u     /* counts: below this a channel is "flat"     */
#define SDEC_MIN_SPB    4.0f    /* samples per bit the bit-timed decoders need */

enum { SDEC_OFF = 0, SDEC_UART, SDEC_I2C, SDEC_SPI, SDEC_CAN, SDEC_PROTO_COUNT };

#define SDEC_UART_RATES 8u      /* 1200 .. 115200 */
#define SDEC_CAN_RATES  4u      /* 125k .. 1M     */
#define SDEC_UART_DEFAULT 3u    /* 9600           */
#define SDEC_CAN_DEFAULT  2u    /* 500k           */

typedef struct {
    uint8_t proto;              /* SDEC_*                                     */
    uint8_t uart_idx;           /* < SDEC_UART_RATES                          */
    uint8_t can_idx;            /* < SDEC_CAN_RATES                           */
} sdec_cfg_t;

typedef enum {
    SDEC_ST_OFF = 0,
    SDEC_ST_OK,                 /* frames decoded                              */
    SDEC_ST_NONE_FOUND,         /* ran, nothing decoded                        */
    SDEC_ST_RUNNING,            /* RUN: decode works on STOP's frozen record   */
    SDEC_ST_NO_CAPTURE,         /* no record from the FPGA yet                 */
    SDEC_ST_NEED_CH1,           /* UART/CAN: CH1 is off                        */
    SDEC_ST_NEED_BOTH,          /* I2C/SPI: CH1 and CH2 must both be on        */
    SDEC_ST_NO_MEMORY,          /* the shared pool is held by another feature  */
    SDEC_ST_NO_RATE,            /* UART/CAN at a timebase with no measured rate*/
    SDEC_ST_FLAT,               /* a needed channel has no edges               */
    SDEC_ST_FEW_SPB,            /* UART/CAN: < SDEC_MIN_SPB samples per bit    */
    SDEC_ST_SHORT,              /* UART/CAN: one frame is longer than the record */
} sdec_status_t;

/* Where the decoders work: in the shared pool, never on a task stack. */
typedef struct {
    int16_t         a[SDEC_RECORD_N];   /* UART/CAN line, I2C SDA, SPI MOSI */
    int16_t         b[SDEC_RECORD_N];   /* I2C SCL, SPI CLK                  */
    decode_result_t res;
} sdec_work_t;

typedef struct {
    bool           running;
    bool           have_capture;
    bool           ch1_on, ch2_on;
    float          fs;                  /* S/s, 0 = no measured rate          */
    bool           fs_provisional;      /* the "~" tier of scope_timebase.h   */
    const uint8_t *ch1, *ch2;           /* whole records, index 0             */
} sdec_input_t;

const char *sdec_proto_name(uint8_t proto);         /* "Off" "UART" ...      */
uint32_t    sdec_uart_baud(uint8_t idx);
uint32_t    sdec_can_rate(uint8_t idx);
/* "9600" / "500k" for the protocol's rate row. */
const char *sdec_rate_label(uint8_t proto, uint8_t idx, char *buf, size_t n);
/* Why the rate row cannot be used for this protocol, or NULL. */
const char *sdec_rate_refusal(uint8_t proto);
/* The menu note for the Decode row: the wiring of the chosen protocol. */
const char *sdec_wiring(uint8_t proto);

/* Everything that can refuse BEFORE decoding (no memory needed). `w_ok`
 * says whether the shared pool could be had. Returns SDEC_ST_OK when the
 * decode may run. */
sdec_status_t sdec_precheck(const sdec_cfg_t *cfg, const sdec_input_t *in, bool w_ok);

/* Precheck, then convert and decode into w->res. w may be NULL (no pool). */
sdec_status_t sdec_run(const sdec_cfg_t *cfg, const sdec_input_t *in, sdec_work_t *w);

/* One line for the screen: "UART 9600: 5 frames  UNVERIFIED", or the
 * refusal: "UART: needs a capture", "UART 115200: 2.1 smp/bit, need 4". */
void sdec_status_text(const sdec_cfg_t *cfg, const sdec_input_t *in, sdec_status_t st,
                      uint16_t frames, char *buf, size_t n);

/* Columns [*x0, *x1] of the STOP view a frame covers, clipped to the glass;
 * false when it is entirely outside the window. */
bool sdec_frame_cols(const scope_stopview_t *v, const decode_frame_t *f,
                     uint16_t *x0, uint16_t *x1);

/* The label drawn over a frame: the decoder's own, with "0x" dropped from a
 * plain byte ("0x48" -> "48") so more of them fit. */
const char *sdec_frame_label(const decode_frame_t *f, char *buf, size_t n);

/* May the decode take the shared pool from its current owner (a
 * shmem_owner_t)? Free, its own, or the meter's opportunistic waveform tile
 * (SHMEM_OWNER_DISPLAY: meter_ui.c re-takes the pool only when it is free and
 * draws directly otherwise). Never from the FFT, persistence, a screenshot,
 * a tool or a module: those hold live data. */
bool sdec_pool_takeable(uint8_t owner);

/* The firmware's one copy of the settings, edited by Menu > Display >
 * Decode / Bit rate (menu_tree.c) and read by the STOP overlay. Defined in
 * scope_ui.c; not part of the pure module (host tests do not link it). */
sdec_cfg_t *scope_ui_decode_cfg(void);

/* Exposed for the negative-control tests: the logic conversion of one
 * channel. Returns false (and writes nothing) when the channel is flat. */
bool sdec_to_logic(const uint8_t *rec, int16_t *out);

#endif /* SCOPE_DECODE_H */
