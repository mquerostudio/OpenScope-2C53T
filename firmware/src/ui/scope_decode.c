/*
 * OpenScope 2C53T - Protocol decode of the frozen scope record. See
 * scope_decode.h. HOST-VERIFIED ONLY: not yet checked against a real bus.
 */

#include "scope_decode.h"

#include "decode_uart.h"
#include "decode_i2c.h"
#include "decode_spi.h"
#include "decode_can.h"
#include "shared_mem.h"

#include <stdio.h>
#include <string.h>

_Static_assert(sizeof(sdec_work_t) <= SHMEM_NEED_DECODE,
               "decode work area larger than its shared-pool budget");

static const uint32_t k_uart[SDEC_UART_RATES] = {
    1200u, 2400u, 4800u, 9600u, 19200u, 38400u, 57600u, 115200u
};
static const uint32_t k_can[SDEC_CAN_RATES] = { 125000u, 250000u, 500000u, 1000000u };
static const char *const k_name[SDEC_PROTO_COUNT] = { "Off", "UART", "I2C", "SPI", "CAN" };

/* Logic levels the decoders see; their threshold is 0. */
#define SDEC_HI   16384
#define SDEC_LO  (-16384)

bool sdec_pool_takeable(uint8_t owner)
{
    return owner == (uint8_t)SHMEM_OWNER_NONE || owner == (uint8_t)SHMEM_OWNER_DECODE ||
           owner == (uint8_t)SHMEM_OWNER_DISPLAY;
}

const char *sdec_proto_name(uint8_t proto)
{
    return (proto < SDEC_PROTO_COUNT) ? k_name[proto] : "?";
}

uint32_t sdec_uart_baud(uint8_t idx)
{
    return k_uart[(idx < SDEC_UART_RATES) ? idx : SDEC_UART_DEFAULT];
}

uint32_t sdec_can_rate(uint8_t idx)
{
    return k_can[(idx < SDEC_CAN_RATES) ? idx : SDEC_CAN_DEFAULT];
}

static bool bit_timed(uint8_t proto)
{
    return proto == SDEC_UART || proto == SDEC_CAN;
}

static uint32_t bit_rate(const sdec_cfg_t *c)
{
    return (c->proto == SDEC_CAN) ? sdec_can_rate(c->can_idx) : sdec_uart_baud(c->uart_idx);
}

const char *sdec_rate_label(uint8_t proto, uint8_t idx, char *buf, size_t n)
{
    if (buf == NULL || n == 0u) return "";
    if (proto == SDEC_CAN) {
        const uint32_t r = sdec_can_rate(idx);
        if (r >= 1000000u) snprintf(buf, n, "%luM", (unsigned long)(r / 1000000u));
        else               snprintf(buf, n, "%luk", (unsigned long)(r / 1000u));
    } else if (proto == SDEC_UART) {
        snprintf(buf, n, "%lu", (unsigned long)sdec_uart_baud(idx));
    } else {
        snprintf(buf, n, "n/a");
    }
    return buf;
}

const char *sdec_rate_refusal(uint8_t proto)
{
    switch (proto) {
    case SDEC_UART: case SDEC_CAN: return NULL;
    case SDEC_OFF:                 return "Decode is off";
    default:                       return "Clocked bus: no rate to set";
    }
}

const char *sdec_wiring(uint8_t proto)
{
    switch (proto) {
    case SDEC_UART: return "CH1=line, 8N1. Decodes in STOP";
    case SDEC_I2C:  return "CH1=SDA CH2=SCL. Decodes in STOP";
    case SDEC_SPI:  return "CH1=MOSI CH2=CLK, mode 0, no CS";
    case SDEC_CAN:  return "CH1=CAN_L or RXD. Decodes in STOP";
    default:        return "STOP freezes a record to decode";
    }
}

/* Span of the valid body, for the flat test. */
static uint8_t body_span(const uint8_t *rec, uint8_t *mn_out, uint8_t *mx_out)
{
    uint8_t mn = 255u, mx = 0u;
    for (uint32_t i = SDEC_HEAD; i < SDEC_RECORD_N; i++) {
        if (rec[i] < mn) mn = rec[i];
        if (rec[i] > mx) mx = rec[i];
    }
    if (mn_out) *mn_out = mn;
    if (mx_out) *mx_out = mx;
    return (uint8_t)(mx - mn);
}

bool sdec_to_logic(const uint8_t *rec, int16_t *out)
{
    if (rec == NULL || out == NULL) return false;
    uint8_t mn, mx;
    if (body_span(rec, &mn, &mx) < SDEC_MIN_SPAN) return false;
    const int mid = ((int)mn + (int)mx) / 2;
    const int band = ((int)mx - (int)mn) / 8;
    /* Schmitt: leave a state only past the far edge of the band. */
    int state = ((int)rec[SDEC_HEAD] >= mid) ? 1 : 0;
    for (uint32_t i = SDEC_HEAD; i < SDEC_RECORD_N; i++) {
        const int v = rec[i];
        if (state && v < mid - band) state = 0;
        else if (!state && v > mid + band) state = 1;
        out[i] = state ? SDEC_HI : SDEC_LO;
    }
    /* The invalid head holds the first valid level: no edge can come from it. */
    for (uint32_t i = 0; i < SDEC_HEAD; i++)
        out[i] = out[SDEC_HEAD];
    return true;
}

sdec_status_t sdec_precheck(const sdec_cfg_t *cfg, const sdec_input_t *in, bool w_ok)
{
    if (cfg == NULL || cfg->proto == SDEC_OFF || cfg->proto >= SDEC_PROTO_COUNT)
        return SDEC_ST_OFF;
    if (in == NULL) return SDEC_ST_NO_CAPTURE;
    if (in->running) return SDEC_ST_RUNNING;
    if (!in->have_capture || in->ch1 == NULL) return SDEC_ST_NO_CAPTURE;
    const bool two = (cfg->proto == SDEC_I2C || cfg->proto == SDEC_SPI);
    if (two && (!in->ch1_on || !in->ch2_on || in->ch2 == NULL)) return SDEC_ST_NEED_BOTH;
    if (!two && !in->ch1_on) return SDEC_ST_NEED_CH1;
    if (bit_timed(cfg->proto)) {
        if (in->fs <= 0.0f) return SDEC_ST_NO_RATE;
        const float spb = in->fs / (float)bit_rate(cfg);
        if (spb < SDEC_MIN_SPB) return SDEC_ST_FEW_SPB;
        /* One UART byte is 10 bits (8N1); the shortest CAN data frame is
         * 44 bits before stuffing (SOF..EOF with DLC 0). */
        const float frame_bits = (cfg->proto == SDEC_CAN) ? 44.0f : 10.0f;
        if (frame_bits * spb > (float)(SDEC_RECORD_N - SDEC_HEAD)) return SDEC_ST_SHORT;
    }
    if (body_span(in->ch1, NULL, NULL) < SDEC_MIN_SPAN) return SDEC_ST_FLAT;
    if (two && body_span(in->ch2, NULL, NULL) < SDEC_MIN_SPAN) return SDEC_ST_FLAT;
    if (!w_ok) return SDEC_ST_NO_MEMORY;
    return SDEC_ST_OK;
}

sdec_status_t sdec_run(const sdec_cfg_t *cfg, const sdec_input_t *in, sdec_work_t *w)
{
    const sdec_status_t pre = sdec_precheck(cfg, in, w != NULL);
    if (pre != SDEC_ST_OK) return pre;

    memset(&w->res, 0, sizeof w->res);
    if (!sdec_to_logic(in->ch1, w->a)) return SDEC_ST_FLAT;
    const float fs = (in->fs > 0.0f) ? in->fs : 1.0f;   /* clocked: unused */

    switch (cfg->proto) {
    case SDEC_UART: {
        uart_config_t u = { sdec_uart_baud(cfg->uart_idx), 8u, 0u, 1u, 0 };
        decode_uart(w->a, SDEC_RECORD_N, fs, &u, &w->res);
        break;
    }
    case SDEC_CAN: {
        can_config_t c = { sdec_can_rate(cfg->can_idx), 0 };
        decode_can(w->a, SDEC_RECORD_N, fs, &c, &w->res);
        break;
    }
    case SDEC_I2C: {
        if (!sdec_to_logic(in->ch2, w->b)) return SDEC_ST_FLAT;
        i2c_config_t c = { 0, 0 };
        decode_i2c(w->a, w->b, SDEC_RECORD_N, fs, &c, &w->res);
        break;
    }
    case SDEC_SPI: {
        if (!sdec_to_logic(in->ch2, w->b)) return SDEC_ST_FLAT;
        /* No CS line: pass the clock stream as "CS" with a threshold no
         * logic level reaches, so CS reads low (active) for the whole record. */
        spi_config_t c = { 0, 0, (int16_t)32767, 0u, 0u, 0u };
        decode_spi(w->a, w->b, w->b, SDEC_RECORD_N, fs, &c, &w->res);
        break;
    }
    default:
        return SDEC_ST_OFF;
    }
    return (w->res.num_frames > 0u) ? SDEC_ST_OK : SDEC_ST_NONE_FOUND;
}

void sdec_status_text(const sdec_cfg_t *cfg, const sdec_input_t *in, sdec_status_t st,
                      uint16_t frames, char *buf, size_t n)
{
    if (buf == NULL || n == 0u) return;
    if (cfg == NULL || st == SDEC_ST_OFF) { buf[0] = '\0'; return; }

    char head[20], rb[12];
    if (bit_timed(cfg->proto))
        snprintf(head, sizeof head, "%s %s", sdec_proto_name(cfg->proto),
                 sdec_rate_label(cfg->proto, (cfg->proto == SDEC_CAN) ? cfg->can_idx
                                                                     : cfg->uart_idx,
                                 rb, sizeof rb));
    else
        snprintf(head, sizeof head, "%s", sdec_proto_name(cfg->proto));
    const bool prov = (in != NULL && in->fs_provisional);

    switch (st) {
    case SDEC_ST_OK:
        snprintf(buf, n, "%s%s: %u frame%s  UNVERIFIED", prov ? "~" : "", head,
                 (unsigned)frames, (frames == 1u) ? "" : "s");
        break;
    case SDEC_ST_NONE_FOUND:
        snprintf(buf, n, "%s: nothing decoded in this record", head);
        break;
    case SDEC_ST_RUNNING:
        snprintf(buf, n, "%s: STOP (OK) decodes the record", head);
        break;
    case SDEC_ST_NO_CAPTURE:
        snprintf(buf, n, "%s: needs a capture", head);
        break;
    case SDEC_ST_NEED_CH1:
        snprintf(buf, n, "%s: needs CH1 on", head);
        break;
    case SDEC_ST_NEED_BOTH:
        snprintf(buf, n, "%s: needs CH1 and CH2 on", head);
        break;
    case SDEC_ST_NO_MEMORY:
        snprintf(buf, n, "%s: memory in use, try again", head);
        break;
    case SDEC_ST_NO_RATE:
        snprintf(buf, n, "%s: H=-- has no measured rate", head);
        break;
    case SDEC_ST_FLAT:
        snprintf(buf, n, "%s: no edges in the record", head);
        break;
    case SDEC_ST_FEW_SPB: {
        const float spb = (in && in->fs > 0.0f) ? in->fs / (float)bit_rate(cfg) : 0.0f;
        const unsigned t = (unsigned)(spb * 10.0f + 0.5f);
        snprintf(buf, n, "%s: %u.%u smp/bit, need 4: faster H", head, t / 10u, t % 10u);
        break;
    }
    case SDEC_ST_SHORT:
        snprintf(buf, n, "%s: record < 1 frame: slower H", head);
        break;
    default:
        buf[0] = '\0';
        break;
    }
}

bool sdec_frame_cols(const scope_stopview_t *v, const decode_frame_t *f,
                     uint16_t *x0, uint16_t *x1)
{
    if (f == NULL) return false;
    const int w = (int)ssv_width(v);
    const int s = (v != NULL && v->active) ? (int)v->start : 0;
    int a = (int)f->start_sample;
    int b = (f->end_sample > f->start_sample) ? (int)f->end_sample - 1 : a;
    if (b < s || a >= s + w) return false;            /* outside the window */
    if (a < s) a = s;
    if (b >= s + w) b = s + w - 1;
    const int ca = ssv_sample_to_col(v, a);
    int cb = ssv_sample_to_col(v, b);
    if (ca < 0 || cb < 0) return false;
    /* The LAST column that still shows sample b: zoomed in, several do. */
    if (b + 1 >= s + w) {
        cb = (int)SSV_COLS - 1;
    } else {
        const int next = ssv_sample_to_col(v, b + 1) - 1;
        if (next > cb) cb = next;
    }
    if (x0) *x0 = (uint16_t)ca;
    if (x1) *x1 = (uint16_t)cb;
    return true;
}

const char *sdec_frame_label(const decode_frame_t *f, char *buf, size_t n)
{
    if (f == NULL || buf == NULL || n == 0u) return "";
    const char *l = f->label;
    if (l[0] == '0' && l[1] == 'x' && l[2] != '\0' && l[3] != '\0' && l[4] == '\0')
        l += 2;                                       /* "0x48" -> "48" */
    snprintf(buf, n, "%s", l);
    return buf;
}
