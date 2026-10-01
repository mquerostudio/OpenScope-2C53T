/*
 * meter MIN/MAX/AVG host test -- what the statistics rows may print
 *
 * Build and run:
 *   make -C firmware test-meter-stats
 *
 * Compiles the SHIPPED src/ui/meter_stats.c (and meter_rel.c for units and
 * text) and the shipped decoder src/drivers/meter_data.c, so the sequences
 * run live frame bytes from the bench write-ups through the same code the
 * firmware links: frame -> meter_reading_t -> view -> statistics -> text.
 *
 * What is asserted, and why (meter_stats.h has the rules):
 *
 *  1. Units across the SoC's autorange. EXP-206 (unit #2, Resistance): the
 *     shorted leads read 0.17 Ohm and a 10 kOhm resistor 9.924 kOhm in the
 *     same function. Both orders must print MIN 0.17, MAX 9924, unit Ohm.
 *     The raw accumulator printed "MIN 0.17 kOhm" (short first); the
 *     first-reading-unit rule printed "MIN 0.000 kOhm" (resistor first).
 *  2. Only live numbers count: OL between them changes nothing.
 *  3. Each statistic at the resolution behind it: MAX 9924 (the resistor's
 *     1 Ohm), not "9924.00"; P-P at the coarser of MIN and MAX; AVG at the
 *     finest. 1.4977 V then 31.96 V: MAX "31.96", not "31.9600".
 *  4. A value too wide for the finest unit steps the unit up (0.17 Ohm and
 *     40 MOhm print in kOhm) instead of failing to print.
 *  5. A reading of another unit family starts the session over.
 *  6. AVG is a true mean past 10000 readings. The old accumulator
 *     re-normalised to one sample at 10000, after which the next reading
 *     weighed one half.
 *
 * NEGATIVE CONTROL: the same battery runs against two broken models -- the
 * pre-2026-10-02 raw accumulator, and the first-reading-unit rule of the
 * interim fix -- and passes only if both are caught (CONTRIBUTING.md, "Prove
 * the test can fail").
 */

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "meter_data.h"
#include "meter_rel.h"
#include "meter_stats.h"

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

/* ── The model under test, swappable for the negative control ────────── */

typedef struct {
    const char *name;
    void (*reset)(void);
    void (*add)(const meter_view_t *v);   /* every draw's view, live or not */
    void (*text)(meter_stat_t which, char *out, size_t n);
    const char *(*unit)(void);
    uint32_t (*count)(void);
} model_t;

/* Shipped. */
static meter_stats_t g_s;
static void real_reset(void) { meter_stats_reset(&g_s); }
static void real_add(const meter_view_t *v) { (void)meter_stats_add(&g_s, v, NULL); }
static void real_text(meter_stat_t w, char *o, size_t n) { (void)meter_stats_text(&g_s, w, o, n); }
static const char *real_unit(void) { return meter_stats_unit_name(&g_s); }
static uint32_t real_count(void) { return g_s.valid ? g_s.count : 0u; }

/* Broken models share this state. */
static struct {
    float        mn, mx, sum;
    uint32_t     n;
    meter_unit_t unit;
    uint8_t      dec;
    bool         valid;
} g_b;

static void broken_reset(void) { memset(&g_b, 0, sizeof g_b); }

static void broken_text(meter_stat_t w, char *o, size_t n)
{
    float v = 0.0f;
    if (!g_b.valid) { strcpy(o, "---"); return; }
    switch (w) {
    case METER_STAT_MIN: v = g_b.mn; break;
    case METER_STAT_MAX: v = g_b.mx; break;
    case METER_STAT_AVG: v = g_b.sum / (float)g_b.n; break;
    case METER_STAT_PP:  v = g_b.mx - g_b.mn; break;
    }
    if (!meter_format_fixed(o, n, v, g_b.dec)) strcpy(o, "---");
}
static const char *broken_unit(void) { return g_b.valid ? meter_unit_name(g_b.unit) : ""; }
static uint32_t broken_count(void) { return g_b.valid ? g_b.n : 0u; }

static void broken_accumulate(float v)
{
    if (!g_b.valid) {
        g_b.mn = g_b.mx = g_b.sum = v;
        g_b.n = 1;
        g_b.valid = true;
        return;
    }
    if (v < g_b.mn) g_b.mn = v;
    if (v > g_b.mx) g_b.mx = v;
    g_b.sum += v;
    g_b.n++;
    if (g_b.n > 10000) {                 /* the old re-normalisation */
        g_b.sum = g_b.sum / (float)g_b.n;
        g_b.n = 1;
    }
}

/* Broken A: before 2026-10-02 -- reading.value accumulated raw on every draw
 * (OL / "---" as 0.0), printed under the live unit. */
static void broken_raw_add(const meter_view_t *v)
{
    if (v->numeric) {
        g_b.unit = v->unit;
        g_b.dec = v->decimals;
    }
    broken_accumulate(v->numeric ? v->value : 0.0f);
}

/* Broken B: the interim fix -- the first reading's unit and decimals. */
static void broken_first_unit_add(const meter_view_t *v)
{
    float x;
    if (!v->numeric) return;
    if (!g_b.valid) {
        g_b.unit = v->unit;
        g_b.dec = v->decimals;
    }
    if (!meter_unit_convert(v->value, v->unit, g_b.unit, &x)) {
        broken_reset();
        g_b.unit = v->unit;
        g_b.dec = v->decimals;
        x = v->value;
    }
    broken_accumulate(x);
}

static const model_t real_model = {
    "shipped", real_reset, real_add, real_text, real_unit, real_count,
};
static const model_t broken_models[] = {
    { "A: raw values, OL as 0 (pre-2026-10-02)", broken_reset, broken_raw_add,
      broken_text, broken_unit, broken_count },
    { "B: first reading's unit and decimals", broken_reset, broken_first_unit_add,
      broken_text, broken_unit, broken_count },
};

/* ── Frames ─────────────────────────────────────────────────────────── */

static void raw_frame(uint8_t frame[12], const char *hex24)
{
    for (int i = 0; i < 12; i++) {
        unsigned v = 0;
        sscanf(hex24 + 2 * i, "%2x", &v);
        frame[i] = (uint8_t)v;
    }
}

static meter_view_t view_of_frame(const char *hex24, uint8_t submode)
{
    uint8_t f[12];
    meter_reading_t snap;
    meter_view_t v;

    raw_frame(f, hex24);
    meter_data_init();
    meter_data_process_frame((const volatile uint8_t *)f, submode);
    (void)meter_data_snapshot(&snap);
    meter_view_from_reading(&snap, submode, &v);
    return v;
}

/* EXP-206 (unit #2) and the decoder fixtures of test_meter_data.c. */
#define F_OHM_SHORT   "5AA504E01B8A0A2000000131"  /* " 0.17"  Ohm   */
#define F_OHM_10K     "5AA5C4DFAF4D4E200000012F"  /* "9.924"  kOhm  */
#define F_OHM_OPEN    "5AA504F06B0100240000010B"  /* " 0L "  -> OL  */
#define F_CAP_10NF    "5AA5C4FFA78D2F100000013A"  /* "9.623"  nF    */
#define F_CAP_10UF    "5AA5C4FFC78F1A100000013A"  /* "9.697"  uF    */
#define F_DCV_1V4977  "5AA54ECE8F8A0A0082000173"  /* "1.4977" V     */
#define F_DCV_31V96   "5AA5860FDAEF0700020003FF"  /* "31.96"  V (dcv_live_32v) */

static meter_view_t mk(float value, uint8_t family, int8_t exp10, uint8_t dec)
{
    meter_view_t v;
    memset(&v, 0, sizeof v);
    v.value = value;
    v.unit.family = family;
    v.unit.exp10 = exp10;
    v.decimals = dec;
    v.numeric = true;
    return v;
}

static void expect(const model_t *m, meter_stat_t w, const char *want,
                   const char *what)
{
    char buf[20];
    m->text(w, buf, sizeof buf);
    CHECK(strcmp(buf, want) == 0, "%s: got '%s', want '%s'", what, buf, want);
}

/* ── The battery ────────────────────────────────────────────────────── */

static void battery(const model_t *m)
{
    meter_view_t shorted = view_of_frame(F_OHM_SHORT, 6);
    meter_view_t ten_k = view_of_frame(F_OHM_10K, 6);
    meter_view_t open = view_of_frame(F_OHM_OPEN, 6);

    CHECK(shorted.numeric && shorted.decimals == 2 &&
          strcmp(meter_unit_name(shorted.unit), "Ohm") == 0,
          "precondition: the short decodes as 0.17 Ohm");
    CHECK(ten_k.numeric && ten_k.decimals == 3 &&
          strcmp(meter_unit_name(ten_k.unit), "kOhm") == 0,
          "precondition: the resistor decodes as 9.924 kOhm");
    CHECK(!open.numeric, "precondition: OL is not a number");

    /* 0. Nothing yet. */
    m->reset();
    expect(m, METER_STAT_MIN, "---", "no reading: MIN");
    CHECK(m->unit()[0] == '\0', "no reading: no unit");

    /* 1+2+3. Short, OL, resistor. */
    m->reset();
    m->add(&shorted);
    m->add(&open);
    m->add(&ten_k);
    expect(m, METER_STAT_MIN, "0.17", "short then 10k: MIN");
    expect(m, METER_STAT_MAX, "9924", "short then 10k: MAX");
    expect(m, METER_STAT_PP, "9924", "short then 10k: P-P at the coarser resolution");
    CHECK(strcmp(m->unit(), "Ohm") == 0, "short then 10k: unit '%s', want Ohm", m->unit());
    CHECK(m->count() == 2, "OL is not counted: count %u", (unsigned)m->count());

    /* The other order: the session starts on the resistor. */
    m->reset();
    m->add(&ten_k);
    m->add(&open);
    m->add(&shorted);
    expect(m, METER_STAT_MIN, "0.17", "10k then short: MIN");
    expect(m, METER_STAT_MAX, "9924", "10k then short: MAX");
    CHECK(strcmp(m->unit(), "Ohm") == 0, "10k then short: unit '%s', want Ohm", m->unit());

    /* AVG at the finest resolution (0.01 Ohm). */
    {
        char buf[20];
        float avg = 0.0f;
        m->text(METER_STAT_AVG, buf, sizeof buf);
        CHECK(sscanf(buf, "%f", &avg) == 1 && fabsf(avg - 4962.08f) < 0.02f &&
              strchr(buf, '.') != NULL && strlen(strchr(buf, '.')) == 3,
              "AVG of 0.17 Ohm and 9.924 kOhm: '%s', want ~4962.08", buf);
    }

    /* Capacitance across nF / uF (EXP-206). */
    m->reset();
    m->add(&(meter_view_t){ 0 });   /* "---" while settling */
    meter_view_t c10n = view_of_frame(F_CAP_10NF, 9);
    meter_view_t c10u = view_of_frame(F_CAP_10UF, 9);
    m->add(&c10u);
    m->add(&c10n);
    expect(m, METER_STAT_MIN, "9.623", "10 uF then 10 nF: MIN");
    expect(m, METER_STAT_MAX, "9697", "10 uF then 10 nF: MAX");
    CHECK(strcmp(m->unit(), "nF") == 0, "capacitance unit '%s', want nF", m->unit());

    /* DC volts: a cell, then 31.96 V. No invented digits on the 31.96. */
    m->reset();
    meter_view_t cell = view_of_frame(F_DCV_1V4977, 0);
    meter_view_t v32 = view_of_frame(F_DCV_31V96, 0);
    CHECK(cell.numeric && cell.decimals == 4 && v32.numeric && v32.decimals == 2,
          "precondition: 1.4977 V and 31.96 V decode");
    m->add(&cell);
    m->add(&v32);
    expect(m, METER_STAT_MIN, "1.4977", "cell then 32 V: MIN");
    expect(m, METER_STAT_MAX, "31.96", "cell then 32 V: MAX");
    CHECK(strcmp(m->unit(), "V") == 0, "volts unit '%s'", m->unit());

    /* 4. Too wide for the finest unit: step up. */
    m->reset();
    meter_view_t milli = mk(0.17f, METER_UNIT_FAMILY_OHM, 0, 2);
    meter_view_t mega = mk(40.00f, METER_UNIT_FAMILY_OHM, 6, 2);
    m->add(&milli);
    m->add(&mega);
    CHECK(strcmp(m->unit(), "kOhm") == 0, "0.17 Ohm and 40 MOhm print in kOhm, got '%s'",
          m->unit());
    expect(m, METER_STAT_MAX, "40000", "40 MOhm in kOhm");
    expect(m, METER_STAT_MIN, "0.0002", "0.17 Ohm in kOhm (4 decimals at most)");

    /* 5. Another family starts over. */
    m->reset();
    m->add(&cell);
    meter_view_t hz = mk(50.0f, METER_UNIT_FAMILY_HERTZ, 0, 1);
    m->add(&hz);
    CHECK(m->count() == 1 && strcmp(m->unit(), "Hz") == 0,
          "a Hz reading after volts restarts: count %u unit '%s'",
          (unsigned)m->count(), m->unit());
    expect(m, METER_STAT_MIN, "50.0", "restart: MIN is the Hz reading");

    /* 6. A true mean past 10000 readings. */
    m->reset();
    meter_view_t one = mk(1.0f, METER_UNIT_FAMILY_VOLT, 0, 4);
    meter_view_t two = mk(2.0f, METER_UNIT_FAMILY_VOLT, 0, 4);
    for (int i = 0; i < 10001; i++) m->add(&one);
    m->add(&two);
    expect(m, METER_STAT_AVG, "1.0001", "mean of 10001 x 1 V and one 2 V");
}

/* Deterministic pieces of the shipped model. */
static void fixed_checks(void)
{
    meter_stats_t s;
    bool restarted = true;
    float v = 0.0f;
    char buf[8];

    meter_stats_reset(&s);
    CHECK(!meter_stats_add(&s, &(meter_view_t){ 0 }, &restarted) && !restarted,
          "a non-number is refused and restarts nothing");
    /* Not a live number, even with a unit attached (a held or stale view):
     * refused on `numeric`, not on the unit happening to be missing. */
    meter_view_t stale = mk(0.0f, METER_UNIT_FAMILY_VOLT, 0, 4);
    stale.numeric = false;
    CHECK(!meter_stats_add(&s, &stale, &restarted) && !s.valid,
          "a non-number with a unit is refused");
    CHECK(!meter_stats_value(&s, METER_STAT_MIN, &v), "no value before a reading");
    CHECK(!meter_stats_text(&s, METER_STAT_MAX, buf, sizeof buf) &&
          strcmp(buf, "---") == 0, "'---' before a reading");

    meter_view_t a = mk(1.5f, METER_UNIT_FAMILY_VOLT, 0, 3);
    meter_view_t b = mk(500.0f, METER_UNIT_FAMILY_VOLT, -3, 1);   /* 500.0 mV */
    CHECK(meter_stats_add(&s, &a, &restarted) && !restarted, "first reading");
    CHECK(meter_stats_add(&s, &b, &restarted) && !restarted, "same family");
    CHECK(strcmp(meter_stats_unit_name(&s), "mV") == 0,
          "finest is 500.0 mV (0.1 mV): unit '%s'", meter_stats_unit_name(&s));
    CHECK(meter_stats_value(&s, METER_STAT_MAX, &v) && fabsf(v - 1500.0f) < 1e-3f,
          "MAX 1.5 V = 1500 mV, got %g", (double)v);
    CHECK(meter_stats_decimals(&s, METER_STAT_MAX) == 0, "1.500 V is 1 mV: 0 dp in mV");
    CHECK(meter_stats_decimals(&s, METER_STAT_MIN) == 1, "500.0 mV: 1 dp");
    CHECK(meter_stats_decimals(&s, METER_STAT_AVG) == 1, "AVG at the finest");
    CHECK(meter_stats_decimals(&s, METER_STAT_PP) == 0, "P-P at the coarser");

    meter_view_t hz = mk(50.0f, METER_UNIT_FAMILY_HERTZ, 0, 1);
    CHECK(meter_stats_add(&s, &hz, &restarted) && restarted && s.count == 1,
          "family change restarts and says so");
}

int main(void)
{
    int total_fail = 0;

    printf("meter MIN/MAX/AVG host test\n");
    g_verbose = 1;

    g_fail = 0;
    fixed_checks();
    printf("  fixed checks (model API):                %s\n", g_fail ? "FAIL" : "PASS");
    total_fail += g_fail;

    g_fail = 0;
    battery(&real_model);
    printf("  battery, %-31s %s\n", real_model.name, g_fail ? "FAIL" : "PASS");
    total_fail += g_fail;

    printf("negative controls -- each broken model must be caught:\n");
    g_verbose = 0;
    for (size_t i = 0; i < sizeof broken_models / sizeof broken_models[0]; i++) {
        g_fail = 0;
        battery(&broken_models[i]);
        printf("  %-42s %s (%d checks failed)\n", broken_models[i].name,
               g_fail ? "caught" : "NOT CAUGHT", g_fail);
        if (!g_fail) total_fail++;
    }

    if (total_fail) {
        printf("FAILED (%d)\n", total_fail);
        return 1;
    }
    printf("OK\n");
    return 0;
}
