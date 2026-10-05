/*
 * Host tests for decoding the frozen scope record (src/ui/scope_decode.c,
 * UX phase 1 piece 21), through the real decoders (src/decode/) and the real
 * measured sample rates (scope_timebase.c).
 *
 * The records are SYNTHETIC: 8-bit, 1024 samples, levels 50/180 with a small
 * deterministic noise, and the first 128 samples zeroed the way a real record's
 * head is (scope_record.h). Passing here says the glue is right; it says
 * nothing yet about a real bus on the unit (UNVERIFIED on the screen).
 *
 *   1. DECODES. UART 9600 @ 0x0D and 115200 @ 0x0B, I2C ~100 kHz @ 0x0A,
 *      SPI mode 0 without CS @ 0x0A, CAN 250k @ 0x09: the bytes sent come
 *      back, in order, at record indices past the invalid head.
 *   2. REFUSALS, each with its own status and text: RUN, no capture, CH1
 *      off, a two-wire bus with CH2 off, no measured rate, a flat record,
 *      too few samples per bit, a record shorter than one frame, no pool.
 *   3. TEXT. Every status line, for every protocol and rate, fits the
 *      316-px line in font_small; a success says UNVERIFIED.
 *   4. COLUMNS. A frame maps to the STOP view's columns through the same
 *      scope_stopview mapping the trace uses (x1 and x2), clipped, or not at
 *      all when outside the window.
 *   5. POOL. The decode takes the pool only from nobody, itself or the
 *      meter's tile.
 *
 * NEGATIVE CONTROLS: a logic conversion that keeps the zeroed head (it must
 * produce a frame inside the head), a precheck without the samples-per-bit
 * rule (it must let 115200 @ 0x0E through), and a column mapping that ignores
 * the zoom (it must put an x2 label in the wrong place).
 */

#include "scope_decode.h"
#include "decode_uart.h"
#include "scope_timebase.h"
#include "shared_mem.h"
#include "font_px.h"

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

#define N    SDEC_RECORD_N
#define HI   180u
#define LO   50u

static uint8_t r1[N], r2[N];
static sdec_work_t W;
static uint32_t lcg = 1u;

static uint8_t noisy(uint8_t level)
{
    lcg = lcg * 1103515245u + 12345u;
    return (uint8_t)((int)level + (int)((lcg >> 16) % 7u) - 3);
}

/* level(i) for every body sample; head zeroed. */
static void paint(uint8_t *rec, const uint8_t *bits)
{
    for (uint32_t i = 0; i < N; i++)
        rec[i] = (i < SDEC_HEAD) ? 0u : noisy(bits[i] ? HI : LO);
}

/* ── generators (logic arrays, 1 = high) ─────────────────────────────── */
static uint8_t L1[N], L2[N];

static void fill(uint8_t *l, double from, double to, uint8_t v)
{
    for (int i = (int)from; i < (int)to && i < (int)N; i++)
        if (i >= 0) l[i] = v;
}

static double gen_uart(uint8_t *l, double pos, uint8_t byte, double spb)
{
    fill(l, pos, pos + spb, 0);                                  /* start */
    pos += spb;
    for (int b = 0; b < 8; b++, pos += spb)
        fill(l, pos, pos + spb, (byte >> b) & 1u);               /* LSB first */
    fill(l, pos, pos + spb, 1);                                  /* stop */
    return pos + spb;
}

static void gen_i2c(double t, uint8_t addr_byte, uint8_t data)
{
    memset(L1, 1, N); memset(L2, 1, N);
    double p = 140.0, h = t / 2.0;
    fill(L1, p + h, p + t, 0);                 /* START: SDA falls, SCL high */
    p += t;
    const uint8_t bytes[2] = { addr_byte, data };
    for (int k = 0; k < 2; k++) {
        for (int b = 0; b < 9; b++, p += t) {
            const uint8_t bit = (b < 8) ? ((bytes[k] >> (7 - b)) & 1u) : 0u;   /* 9th: ACK */
            fill(L1, p, p + t, bit);
            fill(L2, p, p + h, 0);
            fill(L2, p + h, p + t, 1);
        }
    }
    fill(L2, p, p + h, 0); fill(L1, p, p + h, 0);              /* STOP */
    p += h;
    fill(L1, p, p + h, 0);
    fill(L1, p + h, N, 1);
}

static void gen_spi(double t, const uint8_t *bytes, int nb)
{
    memset(L1, 0, N); memset(L2, 0, N);        /* CPOL 0: clock idles low */
    double p = 150.0, h = t / 2.0;
    for (int k = 0; k < nb; k++) {
        for (int b = 0; b < 8; b++, p += t) {
            fill(L1, p, p + t, (bytes[k] >> (7 - b)) & 1u);
            fill(L2, p + h, p + t, 1);         /* rising edge mid-bit */
        }
        p += 2 * t;
    }
}

static void gen_can(double spb, uint16_t id, uint8_t data)
{
    memset(L1, 1, N);
    uint8_t bits[128]; int n = 0;
    bits[n++] = 0;                                             /* SOF */
    for (int i = 10; i >= 0; i--) bits[n++] = (id >> i) & 1u;
    bits[n++] = 0; bits[n++] = 0; bits[n++] = 0;               /* RTR IDE r0 */
    for (int i = 3; i >= 0; i--) bits[n++] = (1u >> i) & 1u;   /* DLC 1 */
    for (int i = 7; i >= 0; i--) bits[n++] = (data >> i) & 1u;
    for (int i = 0; i < 15; i++) bits[n++] = 0;                /* CRC (unchecked) */
    /* stuff SOF..CRC */
    uint8_t st[160]; int m = 0, run = 0, last = -1;
    for (int i = 0; i < n; i++) {
        st[m++] = bits[i];
        run = (bits[i] == last) ? run + 1 : 1;
        last = bits[i];
        if (run == 5) { st[m++] = (uint8_t)!bits[i]; last = !bits[i]; run = 1; }
    }
    st[m++] = 1; st[m++] = 0; st[m++] = 1;                     /* CRC del, ACK, ACK del */
    for (int i = 0; i < 7; i++) st[m++] = 1;                   /* EOF */
    double p = 150.0;
    for (int i = 0; i < m; i++, p += spb) fill(L1, p, p + spb, st[i]);
}

static float rate(uint8_t code) { return scope_timebase_sample_rate(code); }

static sdec_input_t input(uint8_t code, bool two)
{
    sdec_input_t in;
    memset(&in, 0, sizeof in);
    in.have_capture = true;
    in.ch1_on = true;
    in.ch2_on = two;
    in.fs = rate(code);
    in.fs_provisional = (scope_timebase_get_tier(code) == SCOPE_TB_PROVISIONAL);
    in.ch1 = r1;
    in.ch2 = r2;
    return in;
}

static int frames_with_byte(const decode_result_t *r, uint8_t b)
{
    int c = 0;
    for (uint16_t i = 0; i < r->num_frames; i++)
        for (uint8_t k = 0; k < r->frames[i].data_len; k++)
            if (r->frames[i].data[k] == b) c++;
    return c;
}

static uint16_t first_start(const decode_result_t *r)
{
    uint16_t m = 0xFFFF;
    for (uint16_t i = 0; i < r->num_frames; i++)
        if (r->frames[i].start_sample < m) m = (uint16_t)r->frames[i].start_sample;
    return m;
}

static void check_uart(void)
{
    printf("1a. UART\n");
    sdec_cfg_t c = { SDEC_UART, 3u, SDEC_CAN_DEFAULT };            /* 9600 */
    const double spb = rate(0x0D) / 9600.0;
    memset(L1, 1, N);
    double p = 140.0;
    const char *msg = "Hi!";
    for (int i = 0; msg[i]; i++) p = gen_uart(L1, p, (uint8_t)msg[i], spb);
    paint(r1, L1);
    sdec_input_t in = input(0x0D, false);
    sdec_status_t st = sdec_run(&c, &in, &W);
    CHECK(st == SDEC_ST_OK && W.res.num_frames == 3, "9600 @0x0D: status %d, %u frames",
          (int)st, W.res.num_frames);
    if (W.res.num_frames == 3)
        CHECK(W.res.frames[0].data[0] == 'H' && W.res.frames[1].data[0] == 'i' &&
              W.res.frames[2].data[0] == '!', "bytes in order");
    CHECK(first_start(&W.res) >= SDEC_HEAD, "no frame in the invalid head");
    char t[64];
    sdec_status_text(&c, &in, st, W.res.num_frames, t, sizeof t);
    printf("   \"%s\"\n", t);
    CHECK(strstr(t, "3 frames") && strstr(t, "UNVERIFIED"), "summary \"%s\"", t);

    /* 115200 at 0x0B: 4.3 samples per bit, the floor. */
    c.uart_idx = 7u;
    const double spb2 = rate(0x0B) / 115200.0;
    memset(L1, 1, N);
    p = 140.0;
    const uint8_t bs[] = { 0x55, 0xA5, 0x0F, 0xC3, 0x3C };
    for (unsigned i = 0; i < sizeof bs; i++) p = gen_uart(L1, p + spb2, bs[i], spb2);
    paint(r1, L1);
    in = input(0x0B, false);
    st = sdec_run(&c, &in, &W);
    int ok = 0;
    for (unsigned i = 0; i < sizeof bs && i < W.res.num_frames; i++)
        ok += (W.res.frames[i].data[0] == bs[i]);
    CHECK(st == SDEC_ST_OK && ok == (int)sizeof bs, "115200 @0x0B (%.2f smp/bit): %d/%u bytes",
          spb2, ok, (unsigned)sizeof bs);

    /* NEGATIVE CONTROL: keep the zeroed head as data. */
    memset(L1, 1, N);
    p = gen_uart(L1, 300.0, 'Z', spb);
    paint(r1, L1);
    int16_t raw[N];
    for (uint32_t i = 0; i < N; i++) raw[i] = (r1[i] >= 115u) ? 16384 : -16384;
    decode_result_t bad;
    uart_config_t u = { 9600u, 8u, 0u, 1u, 0 };
    memset(&bad, 0, sizeof bad);
    decode_uart(raw, N, rate(0x0D), &u, &bad);
    CHECK(bad.num_frames > 0 && first_start(&bad) < SDEC_HEAD,
          "negative control: a raw head must fake a frame (first at %u)", first_start(&bad));
    in = input(0x0D, false);
    c.uart_idx = 3u;
    st = sdec_run(&c, &in, &W);
    CHECK(st == SDEC_ST_OK && W.res.num_frames == 1 && W.res.frames[0].data[0] == 'Z' &&
          first_start(&W.res) >= SDEC_HEAD, "the real conversion: one 'Z' past the head");
}

static void check_i2c_spi_can(void)
{
    printf("1b. I2C, SPI, CAN\n");
    char t[64];
    sdec_cfg_t c = { SDEC_I2C, SDEC_UART_DEFAULT, SDEC_CAN_DEFAULT };
    gen_i2c(12.0, 0x90, 0xA5);                  /* 0x48 write, data A5 @ ~104 kHz */
    paint(r1, L1); paint(r2, L2);
    sdec_input_t in = input(0x0A, true);
    sdec_status_t st = sdec_run(&c, &in, &W);
    int addr = 0, acks = 0;
    for (uint16_t i = 0; i < W.res.num_frames; i++) {
        if (strcmp(W.res.frames[i].label, "0x48 W") == 0) addr++;
        if (strcmp(W.res.frames[i].label, "ACK") == 0) acks++;
    }
    sdec_status_text(&c, &in, st, W.res.num_frames, t, sizeof t);
    printf("   I2C: \"%s\"\n", t);
    CHECK(st == SDEC_ST_OK && addr == 1 && frames_with_byte(&W.res, 0xA5) >= 1 && acks == 2,
          "I2C: addr %d, A5 %d, ACK %d", addr, frames_with_byte(&W.res, 0xA5), acks);

    c.proto = SDEC_SPI;
    const uint8_t sb[] = { 0xA5, 0x3C, 0x81 };
    gen_spi(12.0, sb, 3);
    paint(r1, L1); paint(r2, L2);
    st = sdec_run(&c, &in, &W);
    sdec_status_text(&c, &in, st, W.res.num_frames, t, sizeof t);
    printf("   SPI: \"%s\"\n", t);
    CHECK(st == SDEC_ST_OK && W.res.num_frames == 3 && W.res.frames[0].data[0] == 0xA5 &&
          W.res.frames[1].data[0] == 0x3C && W.res.frames[2].data[0] == 0x81,
          "SPI without CS: %u frames", W.res.num_frames);

    c.proto = SDEC_CAN;
    c.can_idx = 1u;                             /* 250k */
    gen_can(rate(0x09) / 250000.0, 0x123, 0x42);
    paint(r1, L1);
    in = input(0x09, false);
    st = sdec_run(&c, &in, &W);
    sdec_status_text(&c, &in, st, W.res.num_frames, t, sizeof t);
    printf("   CAN: \"%s\" label \"%s\"\n", t, W.res.num_frames ? W.res.frames[0].label : "");
    CHECK(st == SDEC_ST_OK && W.res.num_frames >= 1 && strcmp(W.res.frames[0].label, "ID:123") == 0 &&
          W.res.frames[0].data_len == 1 && W.res.frames[0].data[0] == 0x42,
          "CAN 0x123 [1] 42 (%u frames)", W.res.num_frames);
}

/* NEGATIVE CONTROL: the precheck without the samples-per-bit rule. */
static sdec_status_t precheck_no_spb(const sdec_cfg_t *cfg, const sdec_input_t *in, bool w_ok)
{
    sdec_input_t fake = *in;
    fake.fs = 1e9f;                             /* every bit rate looks fine */
    return sdec_precheck(cfg, &fake, w_ok);
}

static void check_refusals(void)
{
    printf("2. refusals\n");
    sdec_cfg_t c = { SDEC_UART, 3u, SDEC_CAN_DEFAULT };
    memset(L1, 1, N);
    gen_uart(L1, 140.0, 'A', rate(0x0D) / 9600.0);
    paint(r1, L1);
    memcpy(r2, r1, N);
    struct { sdec_input_t in; sdec_cfg_t c; bool pool; sdec_status_t want; const char *say; } k[12];
    int n = 0;
#define CASE(mod, cfgmod, pool_, want_, say_) do { k[n].in = input(0x0D, false); k[n].c = c; \
        mod; cfgmod; k[n].pool = pool_; k[n].want = want_; k[n].say = say_; n++; } while (0)
    CASE(k[n].in.running = true, (void)0, true, SDEC_ST_RUNNING, "STOP (OK)");
    CASE(k[n].in.have_capture = false, (void)0, true, SDEC_ST_NO_CAPTURE, "needs a capture");
    CASE(k[n].in.ch1_on = false, (void)0, true, SDEC_ST_NEED_CH1, "CH1 on");
    CASE(k[n].in.ch2_on = false, k[n].c.proto = SDEC_I2C, true, SDEC_ST_NEED_BOTH, "CH1 and CH2");
    CASE(k[n].in.fs = 0.0f, (void)0, true, SDEC_ST_NO_RATE, "no measured rate");
    CASE(k[n].in.ch1 = (const uint8_t *)"", (void)0, true, SDEC_ST_FLAT, "no edges");
    CASE(k[n].in.fs = rate(0x0E), k[n].c.uart_idx = 7u, true, SDEC_ST_FEW_SPB, "need 4");
    CASE((void)0, k[n].c.uart_idx = 0u, true, SDEC_ST_SHORT, "record < 1 frame");
    CASE((void)0, (void)0, false, SDEC_ST_NO_MEMORY, "memory");
    CASE((void)0, k[n].c.proto = SDEC_OFF, true, SDEC_ST_OFF, "");
#undef CASE
    /* the flat case needs a real flat record, not a short string */
    static uint8_t flat[N];
    memset(flat, 120, N);
    k[5].in.ch1 = flat;
    for (int i = 0; i < n; i++) {
        sdec_status_t st = sdec_run(&k[i].c, &k[i].in, k[i].pool ? &W : NULL);
        char t[64];
        sdec_status_text(&k[i].c, &k[i].in, st, 0, t, sizeof t);
        CHECK(st == k[i].want && strstr(t, k[i].say) != NULL,
              "case %d: status %d (want %d) \"%s\"", i, (int)st, (int)k[i].want, t);
        if (k[i].say[0]) printf("   \"%s\"\n", t);
    }
    sdec_input_t in = input(0x0E, false);
    c.uart_idx = 7u;
    CHECK(sdec_precheck(&c, &in, true) == SDEC_ST_FEW_SPB &&
          precheck_no_spb(&c, &in, true) != SDEC_ST_FEW_SPB,
          "negative control: a precheck without the smp/bit rule must let 115200 @0x0E through");
}

static void check_text_widths(void)
{
    printf("3. every status line fits 316 px\n");
    unsigned widest = 0, lines = 0;
    char t[80];
    for (uint8_t p = 1; p < SDEC_PROTO_COUNT; p++)
        for (uint8_t r = 0; r < SDEC_UART_RATES; r++)
            for (int st = SDEC_ST_OK; st <= SDEC_ST_SHORT; st++) {
                sdec_cfg_t c = { p, r, (uint8_t)(r % SDEC_CAN_RATES) };
                sdec_input_t in = input(0x07, false);   /* provisional: "~" */
                in.fs = 3.9f * (float)sdec_uart_baud(r);
                sdec_status_text(&c, &in, (sdec_status_t)st, 64u, t, sizeof t);
                const unsigned w = font_px(t, &font_small);
                if (w > widest) widest = w;
                lines++;
                CHECK(4u + w <= 316u, "\"%s\" is %u px", t, w);
            }
    printf("   %u lines, widest %u px\n", lines, widest);
    CHECK(strlen(sdec_wiring(SDEC_SPI)) > 0 && font_px(sdec_wiring(SDEC_SPI), &font_small) + 16u <= 316u,
          "wiring note fits the menu footer");
    for (uint8_t p = 0; p < SDEC_PROTO_COUNT; p++)
        CHECK(font_px(sdec_wiring(p), &font_small) + 16u <= 316u, "wiring %u fits", p);
}

static void check_cols(void)
{
    printf("4. frame -> STOP-view columns\n");
    scope_stopview_t v;
    ssv_reset(&v, 300u, 1u);
    decode_frame_t f;
    memset(&f, 0, sizeof f);
    f.start_sample = 400u; f.end_sample = 420u;
    uint16_t x0 = 0, x1 = 0;
    CHECK(sdec_frame_cols(&v, &f, &x0, &x1) && x0 == 100u && x1 == 119u, "x1: [%u,%u]", x0, x1);
    ssv_zoom(&v, +1);                            /* x2: start 380 */
    CHECK(sdec_frame_cols(&v, &f, &x0, &x1) && x0 == 40u && x1 == 79u, "x2: [%u,%u]", x0, x1);
    /* NEGATIVE CONTROL: one sample per column regardless of zoom. */
    const uint16_t naive0 = (uint16_t)(f.start_sample - v.start);
    CHECK(naive0 != x0, "negative control: a mapping ignoring the zoom must disagree (%u)", naive0);
    f.start_sample = 100u; f.end_sample = 120u;
    CHECK(!sdec_frame_cols(&v, &f, &x0, &x1), "a frame outside the window is not drawn");
    f.start_sample = 370u; f.end_sample = 400u;
    CHECK(sdec_frame_cols(&v, &f, &x0, &x1) && x0 == 0u && x1 == 39u, "clipped at the left: [%u,%u]", x0, x1);

    char b[20];
    strcpy(f.label, "0x48");   CHECK(strcmp(sdec_frame_label(&f, b, sizeof b), "48") == 0, "0x48 -> 48");
    strcpy(f.label, "0x48 W"); CHECK(strcmp(sdec_frame_label(&f, b, sizeof b), "0x48 W") == 0, "addr kept");
    strcpy(f.label, "ACK");    CHECK(strcmp(sdec_frame_label(&f, b, sizeof b), "ACK") == 0, "ACK kept");
}

static void check_pool(void)
{
    printf("5. pool rule\n");
    int ok = 0;
    for (int o = 0; o < (int)SHMEM_OWNER_COUNT; o++) {
        const bool want = (o == SHMEM_OWNER_NONE || o == SHMEM_OWNER_DECODE || o == SHMEM_OWNER_DISPLAY);
        ok += (sdec_pool_takeable((uint8_t)o) == want);
    }
    CHECK(ok == (int)SHMEM_OWNER_COUNT, "takeable only from none/decode/meter tile");
    printf("   sdec_work_t %u B of %u\n", (unsigned)sizeof(sdec_work_t), (unsigned)SHMEM_NEED_DECODE);
}

/* Body of the test, run once per font family (main below). */
static int test_body(void)
{
    printf("test_scope_decode: decode of the frozen record (UX piece 21, synthetic)\n");
    check_uart();
    check_i2c_spi_can();
    check_refusals();
    check_text_widths();
    check_cols();
    check_pool();
    if (failures) {
        printf("test_scope_decode: %d of %d checks FAILED\n", failures, checks);
        return 1;
    }
    printf("test_scope_decode: all %d checks passed\n", checks);
    return 0;
}

int main(void)
{
    return font_test_each_family(test_body);
}
