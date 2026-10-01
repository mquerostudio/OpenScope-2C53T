/*
 * meter REL host test -- what the meter may print once REL is on
 *
 * Build and run:
 *   make -C firmware test-meter-rel
 *
 * Compiles the SHIPPED src/ui/meter_rel.c and src/ui/meter_tier.c, and the
 * shipped decoder (src/drivers/meter_data.c), so the end-to-end cases run
 * live frame bytes from the bench write-ups through the same code the
 * firmware links: frame -> meter_reading_t -> view -> REL -> text.
 *
 * What is asserted, and why:
 *
 *  1. REL refuses to arm without a live number of the current function. The
 *     old meter_toggle_relative() took 0.0 as the reference when there was no
 *     reading, then drew "REL" over what was really the raw reading.
 *  2. The reference keeps its unit. The SoC autoranges (EXP-206: 0.17 Ohm and
 *     9.929 kOhm come out of the same function), and reading.value is in the
 *     unit of reading.unit_suffix, so nulling the leads in Ohm and then
 *     measuring in kOhm must convert, not subtract 0.17 from 9.929.
 *  3. The difference is printed at the reading's own resolution, rounded.
 *     The old path printed fmt_float(..., 2), which truncates: a 0.1 mV
 *     drift on a 1.6144 V cell read "0.00".
 *  4. Function changes, OL, and refused frames drop back to the reading.
 *  5. Only a NORMAL reading is a number. The decoder gives the stock
 *     continuity marker (digits 12/0A/5) the unit "Ohm" and a value; without
 *     the result-class guard in meter_view_from_reading() that frame would
 *     count as a live number for REL, MIN/MAX, HOLD and the bar.
 *  6. The bar and the fuse tester take the reading in their own unit. A
 *     2.168 kOhm reading fills the 20 kOhm bar to 0.1084 and shorted leads
 *     (0.17 Ohm) leave it empty; the base code (the decoder's bar_fraction,
 *     meter_data.c, and the REL/HOLD path in meter_ui.c) divided
 *     reading.value by a fixed number whatever its unit, so 0.17 Ohm filled
 *     it as if it were 0.17 kOhm. The fuse tester gets 1.4977 V as
 *     1497.7 mV, and nothing from a Resistance reading.
 *
 * NEGATIVE CONTROL: the same battery runs against three deliberately broken
 * implementations, one per defect above (zero reference without a reading;
 * subtract across units; fixed two truncated decimals), and items 5 and 6
 * have one broken variant each (no result-class guard; the raw value over the
 * bar scale; the raw value as mV). The test passes only if every broken
 * variant is caught -- an assertion that cannot fail has not been tested
 * either (CONTRIBUTING.md, "Prove the test can fail").
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "meter_data.h"
#include "meter_rel.h"

/* ── The operations under test, swappable for the negative control ──── */

typedef struct {
    const char *name;
    meter_rel_result_t (*capture)(meter_rel_t *, const meter_view_t *, uint8_t);
    bool (*delta)(const meter_rel_t *, const meter_view_t *, uint8_t,
                  meter_view_t *);
    bool (*format)(char *, size_t, float, uint8_t);
} rel_ops_t;

static const rel_ops_t real_ops = {
    "shipped", meter_rel_capture, meter_rel_delta, meter_format_fixed,
};

/* Broken A: the pre-2026-10-02 capture -- no reading, reference 0.0, armed. */
static meter_rel_result_t broken_capture_zero(meter_rel_t *rel,
                                              const meter_view_t *now,
                                              uint8_t submode)
{
    if (now != NULL && now->numeric) return meter_rel_capture(rel, now, submode);
    rel->ref_value = 0.0f;
    rel->ref_unit = (meter_unit_t){ METER_UNIT_FAMILY_VOLT, 0 };
    rel->submode = submode;
    rel->active = true;
    return METER_REL_ARMED;
}

/* Broken B: subtract the raw numbers, ignoring the units they are in. */
static bool broken_delta_ignores_unit(const meter_rel_t *rel,
                                      const meter_view_t *now, uint8_t submode,
                                      meter_view_t *delta)
{
    if (!rel->active || !now->numeric || rel->submode != submode) return false;
    delta->value = now->value - rel->ref_value;
    delta->unit = now->unit;
    delta->decimals = now->decimals;
    delta->numeric = true;
    return true;
}

/* Broken C: the old fmt_float(buf, n, v, 2) -- two places, truncated. */
static bool broken_format_two_truncated(char *out, size_t n, float v,
                                        uint8_t decimals)
{
    (void)decimals;
    char tmp[24];
    int i = 0;
    if (v < 0.0f) { tmp[i++] = '-'; v = -v; }
    unsigned ip = (unsigned)v;
    float frac = v - (float)ip;
    i += snprintf(tmp + i, sizeof(tmp) - (size_t)i, "%u.", ip);
    for (int d = 0; d < 2; d++) {
        frac *= 10.0f;
        int digit = (int)frac;
        tmp[i++] = (char)('0' + digit);
        frac -= (float)digit;
    }
    tmp[i] = '\0';
    if ((size_t)i + 1 > n) return false;
    memcpy(out, tmp, (size_t)i + 1);
    return true;
}

static const rel_ops_t broken_ops[] = {
    { "A: arms on 0.0 with no reading", broken_capture_zero,
      meter_rel_delta, meter_format_fixed },
    { "B: subtracts across units", meter_rel_capture,
      broken_delta_ignores_unit, meter_format_fixed },
    { "C: two truncated decimals", meter_rel_capture,
      meter_rel_delta, broken_format_two_truncated },
};

/* ── Check plumbing: quiet for broken variants, loud for the real one ── */

static int g_verbose;
static int g_fail;

#define CHECK(cond, ...) do { \
    if (!(cond)) { \
        g_fail++; \
        if (g_verbose) { \
            printf("    FAIL line %d: ", __LINE__); \
            printf(__VA_ARGS__); \
            printf("\n"); \
        } \
    } \
} while (0)

static void raw_frame(uint8_t frame[12], const char *hex24)
{
    for (int i = 0; i < 12; i++) {
        unsigned v = 0;
        sscanf(hex24 + 2 * i, "%2x", &v);
        frame[i] = (uint8_t)v;
    }
}

/* Decode one live frame through the shipped decoder and return its view. */
static meter_view_t view_of_frame(const char *hex24, uint8_t submode)
{
    uint8_t f[12];
    meter_reading_t snap;
    meter_view_t v;

    raw_frame(f, hex24);
    meter_data_process_frame((const volatile uint8_t *)f, submode);
    (void)meter_data_snapshot(&snap);
    meter_view_from_reading(&snap, submode, &v);
    return v;
}

/* What the screen prints with REL on: the delta text, or the reading's own
 * text when REL does not apply ("" if neither). */
static void rel_text(const rel_ops_t *ops, const meter_rel_t *rel,
                     const meter_view_t *now, uint8_t submode,
                     char *out, size_t n)
{
    meter_view_t d;
    out[0] = '\0';
    if (ops->delta(rel, now, submode, &d)) {
        if (!ops->format(out, n, d.value, d.decimals)) strcpy(out, "OVER");
    }
}

/* Frames from the write-ups (EXP-205/206 unit #2; DCV from test_meter_data). */
#define F_OHM_SHORT   "5AA504E01B8A0A2000000131"  /* " 0.17"  Ohm   */
#define F_OHM_10K     "5AA5C4DFAF4D4E200000012F"  /* "9.924"  kOhm  */
#define F_OHM_2K2     "5AA5A40DEAE74F208000012E"  /* "2168" -> 2.168 kOhm */
#define F_OHM_OPEN    "5AA504F06B0100240000010B"  /* " 0L "  -> OL  */
#define F_CAP_10NF    "5AA5C4FFA78D2F100000013A"  /* "9.623"  nF    */
#define F_CAP_10UF    "5AA5C4FFC78F1A100000013A"  /* "9.697"  uF    */
#define F_DCV_1V4977  "5AA54ECE8F8A0A0082000173"  /* "1.4977" V     */
#define F_CONT_SHORT  "5AA500E01B8A0A2800000132"  /* " 0.17" in Continuity */

/*
 * The stock continuity marker: digit codes (0, 0x12, 0x0A, 5), the glyph
 * stock's buzzer keys on (FPGA_TASK_ANALYSIS.md section 8). SYNTHETIC: no
 * bench capture of it exists (EXP-206's short read a plain 0.17 Ohm), so it
 * is packed here with the same segment table and byte layout as
 * test_meter_data.c (segment_nibble_for_code / build_segment_frame), whose
 * test shows the decoder classes it METER_RESULT_CONTINUITY in submode 7.
 */
static uint8_t seg_nibble(uint8_t code)
{
    switch (code) {
    case 0:    return 0xEB;
    case 5:    return 0xC7;
    case 0x0A: return 0xEE;  /* OL high / continuity marker */
    case 0x12: return 0xEC;  /* continuity */
    default:   return 0x01;
    }
}

static void build_marker_frame(uint8_t f[12])
{
    uint8_t n0 = seg_nibble(0), n1 = seg_nibble(0x12);
    uint8_t n2 = seg_nibble(0x0A), n3 = seg_nibble(5);

    memset(f, 0, 12);
    f[0] = 0x5A;
    f[1] = 0xA5;
    f[2] = n0 & 0xF0;
    f[3] = (n1 & 0xF0) | (n0 & 0x0F);
    f[4] = (n2 & 0xF0) | (n1 & 0x0F);
    f[5] = (n3 & 0xF0) | (n2 & 0x0F);
    f[6] = (n3 & 0x0F);
}

/* ── Item 5: only a NORMAL reading is a number ──────────────────────── */

typedef void (*view_fn)(const meter_reading_t *, uint8_t, meter_view_t *);

/* Broken: meter_view_from_reading() without the result-class guard. */
static void broken_view_no_class_guard(const meter_reading_t *r, uint8_t submode,
                                       meter_view_t *out)
{
    memset(out, 0, sizeof(*out));
    if (!r->valid || r->submode != submode) return;
    if (!meter_unit_parse(r->unit_suffix, &out->unit)) return;
    out->value = r->value;
    out->decimals = meter_display_decimals(r->display_str);
    out->numeric = true;
}

static void view_battery(view_fn view)
{
    uint8_t f[12];
    meter_reading_t r;
    meter_view_t v;

    build_marker_frame(f);
    meter_data_init();
    meter_data_process_frame((const volatile uint8_t *)f, 7);
    (void)meter_data_snapshot(&r);
    CHECK(r.valid && r.result_class == METER_RESULT_CONTINUITY &&
          r.unit_suffix != NULL && strcmp(r.unit_suffix, "Ohm") == 0,
          "precondition: the marker decodes as CONTINUITY with unit Ohm");
    view(&r, 7, &v);
    CHECK(!v.numeric, "the continuity marker is not a number");

    /* An overload that carries a unit (struct-built: no bench OL frame with
     * a unit is on record; the decoder's OL frames carry ""). */
    memset(&r, 0, sizeof r);
    r.valid = true;
    r.submode = 0;
    r.result_class = METER_RESULT_OVERLOAD;
    r.unit_suffix = "V";
    strcpy(r.display_str, "OL");
    view(&r, 0, &v);
    CHECK(!v.numeric, "an overload with a unit is not a number");

    /* And the control: a NORMAL reading is one. */
    r.result_class = METER_RESULT_NORMAL;
    r.value = 1.5f;
    strcpy(r.display_str, "1.500");
    view(&r, 0, &v);
    CHECK(v.numeric && v.decimals == 3, "a NORMAL 1.500 V is a number");
}

/* ── Item 6: bar and fuse take the reading in their own unit ────────── */

typedef float (*bar_fn)(const meter_view_t *, bool, float, const char *);
typedef bool (*fuse_fn)(uint8_t, const meter_view_t *, float *);

/* Broken: the old bar, reading.value over the scale whatever its unit. */
static float broken_bar_raw(const meter_view_t *v, bool overload, float fs,
                            const char *unit)
{
    (void)unit;
    if (!v->numeric) return overload ? 1.0f : 0.0f;
    float x = fabsf(v->value) / fs;
    return x > 1.0f ? 1.0f : x;
}

/* Broken: the old fuse input, reading.value as mV whatever its unit and
 * function. */
static bool broken_fuse_raw(uint8_t submode, const meter_view_t *v, float *mv)
{
    (void)submode;
    *mv = v->value;
    return true;
}

static void bar_fuse_battery(bar_fn bar, fuse_fn fuse)
{
    meter_data_init();
    meter_view_t two_k2 = view_of_frame(F_OHM_2K2, 6);
    meter_view_t shorted = view_of_frame(F_OHM_SHORT, 6);
    meter_data_init();
    meter_view_t cell = view_of_frame(F_DCV_1V4977, 0);
    meter_view_t none = { 0 };
    float mv = -1.0f;

    /* 2.168 kOhm on the Resistance bar (20 kOhm). */
    float b = bar(&two_k2, false, 20.0f, "kOhm");
    CHECK(fabsf(b - 0.1084f) < 1e-4f, "2.168 kOhm on 20 kOhm: %g, want 0.1084",
          (double)b);
    /* 0.17 Ohm on the same bar. */
    b = bar(&shorted, false, 20.0f, "kOhm");
    CHECK(b < 1e-4f, "0.17 Ohm on 20 kOhm is ~0: %g", (double)b);
    /* 0.17 Ohm on the Continuity bar (200 Ohm). */
    b = bar(&shorted, false, 200.0f, "Ohm");
    CHECK(fabsf(b - 0.00085f) < 1e-5f, "0.17 Ohm on 200 Ohm: %g", (double)b);
    /* OL pegs the bar; "---" leaves it empty. */
    CHECK(bar(&none, true, 20.0f, "kOhm") == 1.0f, "OL fills the bar");
    CHECK(bar(&none, false, 20.0f, "kOhm") == 0.0f, "no reading, no fill");
    /* A unit of another family fills nothing. */
    CHECK(bar(&cell, false, 20.0f, "kOhm") == 0.0f, "volts on an Ohm bar");

    /* The fuse tester: 1.4977 V -> 1497.7 mV; nothing else. */
    CHECK(fuse(0, &cell, &mv) && fabsf(mv - 1497.7f) < 0.05f,
          "1.4977 V -> %g mV, want 1497.7", (double)mv);
    CHECK(!fuse(6, &shorted, &mv), "a Resistance reading is not a fuse drop");
    /* Volts, but not DC volts: an AC Voltage (or Diode) reading is in V too,
     * and is not a DC drop across a fuse. */
    CHECK(!fuse(1, &cell, &mv), "an AC Voltage reading is not a fuse drop");
    CHECK(!fuse(8, &cell, &mv), "a Diode reading is not a fuse drop");
    CHECK(!fuse(0, &none, &mv), "no reading, no fuse input");
}

/* ── The battery ────────────────────────────────────────────────────── */

static void battery(const rel_ops_t *ops)
{
    meter_rel_t rel;
    meter_view_t none = { 0 };
    char txt[16];

    /* 1. No live reading: refuse, and leave REL off. */
    meter_rel_clear(&rel);
    meter_data_init();
    CHECK(ops->capture(&rel, &none, 0) == METER_REL_NO_READING,
          "capture with no reading must refuse (NO_READING)");
    CHECK(!rel.active, "a refused capture must leave REL off");

    /* ... nor on OL: a reading, but not a number. */
    meter_rel_clear(&rel);
    meter_data_init();
    meter_view_t open = view_of_frame(F_OHM_OPEN, 6);
    CHECK(!open.numeric, "OL is not a number to zero against");
    CHECK(ops->capture(&rel, &open, 6) == METER_REL_NO_READING,
          "capture on OL must refuse");
    CHECK(!rel.active, "capture on OL must leave REL off");

    /* ... nor in a function where REL has no meaning. */
    meter_rel_clear(&rel);
    meter_data_init();
    meter_view_t cont = view_of_frame(F_CONT_SHORT, 7);
    CHECK(cont.numeric, "continuity short decodes to 0.17 Ohm (EXP-206)");
    CHECK(ops->capture(&rel, &cont, 7) == METER_REL_NOT_HERE,
          "REL in Continuity must refuse (NOT_HERE)");
    CHECK(!rel.active, "refused in Continuity -> REL off");

    /* 2. Null the leads in Ohm, measure in kOhm (the SoC autoranged). */
    meter_rel_clear(&rel);
    meter_data_init();
    meter_view_t shorted = view_of_frame(F_OHM_SHORT, 6);
    CHECK(shorted.numeric && shorted.decimals == 2,
          "short decodes as a 2-decimal number");
    CHECK(ops->capture(&rel, &shorted, 6) == METER_REL_ARMED, "arm on 0.17 Ohm");
    rel_text(ops, &rel, &shorted, 6, txt, sizeof txt);
    CHECK(strcmp(txt, "0.00") == 0, "REL on its own reference reads 0.00, got '%s'", txt);

    meter_view_t ten_k = view_of_frame(F_OHM_10K, 6);
    rel_text(ops, &rel, &ten_k, 6, txt, sizeof txt);
    /* 9.924 kOhm - 0.00017 kOhm = 9.92383 -> 9.924 at the reading's 3 dp */
    CHECK(strcmp(txt, "9.924") == 0,
          "9.924 kOhm minus 0.17 Ohm must print 9.924, got '%s'", txt);

    meter_view_t two_k2 = view_of_frame(F_OHM_2K2, 6);
    rel_text(ops, &rel, &two_k2, 6, txt, sizeof txt);
    /* 2.168 kOhm - 0.00017 = 2.16783 -> 2.168 */
    CHECK(strcmp(txt, "2.168") == 0,
          "2.168 kOhm minus 0.17 Ohm must print 2.168, got '%s'", txt);

    /* Reference in kOhm, reading back in Ohm: the other direction. */
    CHECK(ops->capture(&rel, &ten_k, 6) == METER_REL_ARMED, "re-zero on 9.924 kOhm");
    rel_text(ops, &rel, &shorted, 6, txt, sizeof txt);
    CHECK(strcmp(txt, "-9923.83") == 0,
          "0.17 Ohm minus 9.924 kOhm must print -9923.83 (Ohm), got '%s'", txt);

    /* Capacitance across nF/uF. */
    meter_rel_clear(&rel);
    meter_data_init();
    meter_view_t c10n = view_of_frame(F_CAP_10NF, 9);
    CHECK(ops->capture(&rel, &c10n, 9) == METER_REL_ARMED, "arm on 9.623 nF");
    meter_view_t c10u = view_of_frame(F_CAP_10UF, 9);
    rel_text(ops, &rel, &c10u, 9, txt, sizeof txt);
    /* 9.697 uF - 0.009623 uF = 9.687377 -> 9.687 */
    CHECK(strcmp(txt, "9.687") == 0,
          "9.697 uF minus 9.623 nF must print 9.687, got '%s'", txt);

    /* 3. Resolution: a 0.1 mV drift on a cell is the whole point of REL. */
    meter_rel_clear(&rel);
    meter_data_init();
    meter_view_t cell = view_of_frame(F_DCV_1V4977, 0);
    CHECK(cell.numeric && cell.decimals == 4, "1.4977 V decodes at 4 dp");
    CHECK(ops->capture(&rel, &cell, 0) == METER_REL_ARMED, "arm on the cell");
    meter_view_t drift = cell;
    drift.value = 1.4978f;                      /* the next reading */
    rel_text(ops, &rel, &drift, 0, txt, sizeof txt);
    CHECK(strcmp(txt, "0.0001") == 0,
          "0.1 mV drift must print 0.0001, got '%s'", txt);
    drift.value = 1.4975f;
    rel_text(ops, &rel, &drift, 0, txt, sizeof txt);
    CHECK(strcmp(txt, "-0.0002") == 0,
          "-0.2 mV drift must print -0.0002, got '%s'", txt);

    /* 4. Drop back to the reading where REL cannot apply. */
    meter_view_t ol = open;
    rel_text(ops, &rel, &ol, 0, txt, sizeof txt);
    CHECK(txt[0] == '\0', "OL with REL on shows the reading, not a delta");
    rel_text(ops, &rel, &cell, 6, txt, sizeof txt);
    CHECK(txt[0] == '\0', "a reference from DCV must not apply in Resistance");
    meter_view_t hz = cell;
    hz.unit = (meter_unit_t){ METER_UNIT_FAMILY_HERTZ, 0 };
    rel_text(ops, &rel, &hz, 0, txt, sizeof txt);
    CHECK(txt[0] == '\0', "a volt reference must not be subtracted from Hz");
}

/* Deterministic pieces that do not depend on the swappable ops. */
static void fixed_checks(void)
{
    meter_unit_t u, v;
    float x = 0.0f;
    char buf[16];

    CHECK(meter_unit_parse("kOhm", &u) && u.family == METER_UNIT_FAMILY_OHM &&
          u.exp10 == 3, "kOhm parses as Ohm x 10^3");
    CHECK(meter_unit_parse("nF", &u) && u.exp10 == -9, "nF parses as F x 10^-9");
    CHECK(!meter_unit_parse("", &u), "empty suffix is not a unit");
    CHECK(!meter_unit_parse(NULL, &u), "NULL suffix is not a unit");
    CHECK(!meter_unit_parse("furlong", &u), "unknown suffix is not a unit");
    CHECK(strcmp(meter_unit_name((meter_unit_t){ METER_UNIT_FAMILY_VOLT, -3 }), "mV") == 0,
          "inverse of mV");
    CHECK(meter_unit_parse("mV", &u) && meter_unit_parse("V", &v) &&
          meter_unit_convert(1500.0f, u, v, &x) && fabsf(x - 1.5f) < 1e-6f,
          "1500 mV = 1.5 V, got %g", (double)x);
    CHECK(meter_unit_parse("A", &u) && !meter_unit_convert(1.0f, u, v, &x),
          "A -> V must refuse");

    CHECK(meter_display_decimals("1.6144") == 4, "decimals of 1.6144");
    CHECK(meter_display_decimals("2168") == 0, "decimals of 2168");
    CHECK(meter_display_decimals("-0.03") == 2, "decimals of -0.03");
    CHECK(meter_display_decimals("297.8") == 1, "decimals of 297.8");
    CHECK(meter_display_decimals("OL") == 0, "decimals of OL");

    struct { float v; uint8_t d; const char *want; } fmt[] = {
        { 1.6144f,     4, "1.6144"  },
        { 0.00009999f, 4, "0.0001"  },  /* truncation prints 0.0000 */
        { -0.00004f,   4, "0.0000"  },  /* never "-0.0000" */
        { -0.0012f,    4, "-0.0012" },
        { 9.9996f,     3, "10.000"  },  /* carry into the integer part */
        { 2168.0f,     0, "2168"    },
        { 12.5f,       0, "13"      },  /* half away from zero */
        { -12.5f,      0, "-13"     },
        { 1.234567f,   9, "1.2346"  },  /* decimals capped at 4 */
    };
    for (size_t i = 0; i < sizeof fmt / sizeof fmt[0]; i++) {
        bool ok = meter_format_fixed(buf, sizeof buf, fmt[i].v, fmt[i].d);
        CHECK(ok && strcmp(buf, fmt[i].want) == 0,
              "format(%g, %u) -> '%s', want '%s'", (double)fmt[i].v,
              (unsigned)fmt[i].d, buf, fmt[i].want);
    }
    CHECK(!meter_format_fixed(buf, sizeof buf, 1.0e7f, 2) && buf[0] == '\0',
          "1e7 is refused");
    CHECK(!meter_format_fixed(buf, sizeof buf, NAN, 2) && buf[0] == '\0',
          "NaN is refused");
    CHECK(!meter_format_fixed(buf, 6, 123.45f, 2) && buf[0] == '\0',
          "123.45 does not fit in 6 bytes");
    CHECK(meter_format_fixed(buf, 7, 123.45f, 2), "123.45 fits in 7 bytes");

    /* Function change under an armed reference clears it. */
    meter_rel_t rel;
    meter_view_t now = { 1.0f, { METER_UNIT_FAMILY_VOLT, 0 }, 3, true };
    meter_rel_clear(&rel);
    CHECK(meter_rel_toggle(&rel, &now, 0) == METER_REL_ARMED, "toggle arms");
    CHECK(!meter_rel_follow_submode(&rel, 0) && rel.active,
          "same function keeps the reference");
    CHECK(meter_rel_follow_submode(&rel, 1) && !rel.active,
          "a new function clears the reference");
    CHECK(meter_rel_toggle(&rel, &now, 0) == METER_REL_ARMED, "re-arm");
    CHECK(meter_rel_toggle(&rel, &now, 0) == METER_REL_CLEARED && !rel.active,
          "toggle while armed clears");
    CHECK(meter_rel_capture(&rel, &now, 8) == METER_REL_NOT_HERE,
          "Diode refuses REL");
    CHECK(strlen(meter_rel_result_text(METER_REL_NO_READING)) <= 16,
          "popup text fits");

    /* A stale reading (another function's frame) is not a view. */
    meter_reading_t r;
    memset(&r, 0, sizeof r);
    r.valid = true;
    r.submode = 0;
    r.result_class = METER_RESULT_NORMAL;
    r.value = 1.5f;
    r.unit_suffix = "V";
    strcpy(r.display_str, "1.500");
    meter_view_t vw;
    meter_view_from_reading(&r, 0, &vw);
    CHECK(vw.numeric && vw.decimals == 3, "live DCV reading is a view");
    meter_view_from_reading(&r, 6, &vw);
    CHECK(!vw.numeric, "a DCV frame is not a Resistance view");
    r.unit_suffix = "";
    meter_view_from_reading(&r, 0, &vw);
    CHECK(!vw.numeric, "no unit, no view");
}

int main(void)
{
    int total_fail = 0;

    printf("meter REL host test\n");

    g_verbose = 1;
    g_fail = 0;
    fixed_checks();
    printf("  fixed checks (units, text, state): %s\n", g_fail ? "FAIL" : "PASS");
    total_fail += g_fail;

    g_fail = 0;
    battery(&real_ops);
    printf("  battery, %-34s %s\n", real_ops.name, g_fail ? "FAIL" : "PASS");
    total_fail += g_fail;

    g_fail = 0;
    view_battery(meter_view_from_reading);
    printf("  marker / overload are not numbers:     %s\n", g_fail ? "FAIL" : "PASS");
    total_fail += g_fail;

    g_fail = 0;
    bar_fuse_battery(meter_bar_fraction, meter_fuse_input_mv);
    printf("  bar and fuse in their own unit:        %s\n", g_fail ? "FAIL" : "PASS");
    total_fail += g_fail;

    printf("negative controls -- each broken variant must be caught:\n");
    g_verbose = 0;
    for (size_t i = 0; i < sizeof broken_ops / sizeof broken_ops[0]; i++) {
        g_fail = 0;
        battery(&broken_ops[i]);
        bool caught = g_fail > 0;
        printf("  %-40s %s (%d checks failed)\n", broken_ops[i].name,
               caught ? "caught" : "NOT CAUGHT", g_fail);
        if (!caught) total_fail++;
    }
    struct { const char *name; int which; } more[] = {
        { "view: no result-class guard", 0 },
        { "bar: raw value over the scale", 1 },
        { "fuse: raw value taken as mV", 2 },
    };
    for (size_t i = 0; i < sizeof more / sizeof more[0]; i++) {
        g_fail = 0;
        if (more[i].which == 0) view_battery(broken_view_no_class_guard);
        if (more[i].which == 1) bar_fuse_battery(broken_bar_raw, meter_fuse_input_mv);
        if (more[i].which == 2) bar_fuse_battery(meter_bar_fraction, broken_fuse_raw);
        bool caught = g_fail > 0;
        printf("  %-40s %s (%d checks failed)\n", more[i].name,
               caught ? "caught" : "NOT CAUGHT", g_fail);
        if (!caught) total_fail++;
    }

    if (total_fail) {
        printf("FAILED (%d)\n", total_fail);
        return 1;
    }
    printf("OK\n");
    return 0;
}
