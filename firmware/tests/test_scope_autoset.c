/*
 * Host tests for AUTOSET (scope_autoset.c), closed-loop.
 *
 * A simulated front end produces 1024-sample records from a described signal
 * through the range and timebase the autoset last chose; the records go
 * through the SAME measurement path the firmware will use
 * (scope_autoset_chan_from_record -> scope_measure + scope_freq), the step
 * decides, the "hardware" applies, and the loop repeats until a terminal
 * status. What is asserted is the outcome on the simulated instrument —
 * periods on screen, divisions of swing, no clip, the tier of what was chosen,
 * the honesty of the status — not the internal path.
 *
 * The simulation is deliberately unkind where the real hardware is:
 *   - ranges 0-3 return a record pinned at 255 (EXP-11: 0/1/2 sit at 255 with
 *     no input at all);
 *   - the true gain of a PROVISIONAL row can be set away from the table
 *     (the rows disagree between channels by 25-48%, scope_cal.c);
 *   - the zero-volt count can be off-centre per range (the offset reference is
 *     not re-centred when the relays move, fpga.c:3739-3751);
 *   - every sample carries +/-1 count of noise.
 *
 * VERIFIED BY MUTATION (2026-10-02): each line was applied to a scratch copy
 * of src/, this file rebuilt against it, and the run went red. Number of
 * FAIL lines in brackets.
 *   A1  NONE tier ignored when the gain is > 0 (picks r3)            [3]
 *   A2  in-band PROVISIONAL code preferred to in-band MEASURED        [1]
 *   A3  pass budget removed                                           [7]
 *   A4  clip detection disabled                                       [5]
 *   A5  trigger offset applied with the wrong sign (mid - 28)         [1]
 *   A6  NO SIGNAL does not restore the user's ranges                  [2]
 *   A7  flat channel never searches the sensitive end                 [5]
 *   A8  PROVISIONAL range never yields to a >= 2 div MEASURED one     [2]
 *   A9  out-of-passes applies the unverified move                     [2]
 *   A10 timebase ignores scope_freq and always uses crossings         [5]
 *   A11 range A->B->A guard removed                                   [1]
 *   A12 frequency-consistency alias re-measure removed                [3]
 *   A13 timebase A->B->A bounce guard removed                         [2]
 *   A14 slow-code look before NO SIGNAL removed                       [8]
 *   A15 partial-period hold on sensitivity removed                    [1]
 *   A16 two-code frequency verification removed                       [2]
 *
 * ADDED AFTER REVIEW (2026-10-02): an independent reviewer's single-line
 * mutants survived the list above. Each now has a test that fails on it
 * (scratch copy, build/ deleted before every make, FAIL lines):
 *   A17 trigger record code = mean, not (min+max+1)/2 (Ab)            [1]
 *   A18 "partial period" = cycles < 1, not < 2 (Ad)                   [1]
 *   A19 rails counted over the record head, not the body (Ae)         [3]
 *   A20 both-rails two-range step disabled (Af)                       [1]
 *   A21 F_NO_FREQ never set (Ah)                                      [1]
 *   A22 hysteresis tier clause dropped: in band = final (Aj)          [2]
 *   A23 reg > 255 saturation disabled: mid + 28 wraps low (Ak)        [3]
 *   A24 scope_autoset_trigger_level() never flags an unreachable code [2]
 *   A25 scope_autoset_trigger_level() offers a level to a CH2 source  [1]
 *   A26 scope_autoset_trigger_level() flags every code                [3]
 * A22 is NOT caught by test_in_band_provisional_code_yields_to_measured (the
 * two-code look re-chooses afresh and lands on MEASURED either way); it is
 * caught by test_verified_provisional_code_still_yields.
 *
 * The suite also found a real defect outside this module on its first run:
 * scope_freq_estimate() looped forever on a record whose spectral peak sat in
 * bin 1 (fixed in its own commit, regression in tests/test_scope_freq.c).
 */

#include "../src/ui/scope_autoset.h"
#include "../src/ui/scope_cal.h"
#include "../src/ui/scope_measure.h"
#include "../src/ui/scope_record.h"
#include "../src/ui/scope_timebase.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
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

#define REC_N   1024u

/* fpga_trigger_code_from_level(), fpga.c:3666-3674, transcribed. The firmware
 * passes the real function; this copy only exercises the search. Its reach is
 * codes 4..252 (level -100..100). */
static uint8_t fpga_map(int level)
{
    if (level < -100) level = -100;
    if (level >  100) level =  100;
    int code = 128 + (level * 256) / 206;
    if (code < 1)   code = 1;
    if (code > 254) code = 254;
    return (uint8_t)code;
}

/* ── the simulated front end ───────────────────────────────────────────── */

typedef enum { SIG_FLAT = 0, SIG_DC, SIG_SINE, SIG_SQUARE } shape_t;

typedef struct {
    shape_t shape;
    float   vpp;        /* volts peak-to-peak at the BNC */
    float   f_hz;
    float   dc_v;       /* DC level, volts */
    float   duty;       /* SIG_SQUARE high fraction; 0 = the symmetric square */
} stim_t;

typedef struct {
    /* True mV/count = table x gain_scale. 1.0 = the table is right. */
    float gain_scale[2][SCOPE_CAL_RANGE_COUNT];
    /* Count that means 0 V on each range. 128 = centred. */
    float zero[2][SCOPE_CAL_RANGE_COUNT];
    /* Per-capture frequency override (adversarial test): if non-NULL, the
     * k-th capture uses f_seq[k % f_seq_n]. */
    const float *f_seq;
    unsigned     f_seq_n;
    unsigned     captures;
    /* True mV/count source; NULL = scope_cal (x gain_scale). */
    float (*true_mv)(uint8_t ch, uint8_t r);
    /* Zeros in the record head (the region scope_record.h says carries
     * non-signal bytes), on top of whatever the front end produced. */
    bool         head_junk;
} hw_t;

static int trace = 0;               /* AUTOSET_TRACE=1 prints every pass */
/* xorshift32: an LCG's low-order structure is periodic enough that
 * scope_freq found a "sharp" line in pure noise with it. */
static uint32_t rng = 12345u;
static int noise(void)
{
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return (int)(rng % 3u) - 1;              /* -1, 0, +1 */
}

static void hw_default(hw_t *hw)
{
    memset(hw, 0, sizeof(*hw));
    for (int c = 0; c < 2; c++)
        for (int r = 0; r < (int)SCOPE_CAL_RANGE_COUNT; r++) {
            hw->gain_scale[c][r] = 1.0f;
            hw->zero[c][r] = 128.0f;
        }
}

/* What the hardware samples at on `code`. Codes with no table rate get a
 * plausible fast rate: the device runs, we just never measured it. */
static float true_rate(uint8_t code)
{
    const float r = scope_timebase_sample_rate(code);
    return (r > 0.0f) ? r : 50.0e6f / (float)(1u << (code < 6u ? code : 5u));
}

static void capture(hw_t *hw, const stim_t *sg, uint8_t ch, uint8_t range,
                    uint8_t code, uint8_t *rec)
{
    const float mv = hw->true_mv ? hw->true_mv((uint8_t)(ch + 1u), range)
                                 : scope_cal_mv_per_count((uint8_t)(ch + 1u), range)
                                       * hw->gain_scale[ch][range];
    float f = sg->f_hz;
    if (hw->f_seq != NULL && hw->f_seq_n > 0u)
        f = hw->f_seq[hw->captures % hw->f_seq_n];
    if (ch == 0u)
        hw->captures++;             /* one step per pass, whatever CH2 does */

    if (!(mv > 0.0f)) {
        /* Ranges 0-2 pinned at 255 with or without input (EXP-11); range 3
         * clips against the top rail. Model all four as pinned. */
        memset(rec, 255, REC_N);
        if (hw->head_junk)
            memset(rec, 0, SCOPE_RECORD_HEAD_SKIP);
        return;
    }

    const float fs = true_rate(code);
    const float phase = (float)(noise() + 2) * 0.37f;    /* not aligned */
    for (unsigned i = 0; i < REC_N; i++) {
        const float t = (float)i / fs;
        float v = sg->dc_v;
        const float a = 0.5f * sg->vpp;
        const float w = 2.0f * 3.14159265f * f * t + phase;
        if (sg->shape == SIG_SINE)   v += a * sinf(w);
        if (sg->shape == SIG_SQUARE && sg->duty > 0.0f) {
            const float x = w / (2.0f * 3.14159265f);
            v += (x - floorf(x) < sg->duty) ? a : -a;
        } else if (sg->shape == SIG_SQUARE) {
            v += (sinf(w) >= 0.0f) ? a : -a;
        }
        float cnt = hw->zero[ch][range] + v * 1000.0f / mv + (float)noise();
        if (cnt < 0.0f)   cnt = 0.0f;
        if (cnt > 255.0f) cnt = 255.0f;
        rec[i] = (uint8_t)(cnt + 0.5f > 255.0f ? 255 : cnt + 0.5f);
    }
    if (hw->head_junk)
        memset(rec, 0, SCOPE_RECORD_HEAD_SKIP);
}

typedef struct {
    uint8_t range[2];
    uint8_t code;
    bool    en[2];
} scope_t;

typedef struct {
    scope_autoset_status_t st;
    scope_autoset_out_t    out;
    int                    passes;
    /* the record the final settings produce */
    scope_autoset_chan_t   fin[2];
} run_t;

#define RUN_CAP 30

static float believed_rate(const scope_autoset_tables_t *t, uint8_t code)
{
    const scope_autoset_tables_t *u = t ? t : &scope_autoset_default_tables;
    return u->sample_rate(code);
}

static run_t run(scope_t *sc, hw_t *hw, const stim_t sig[2],
                 const scope_autoset_tables_t *tables)
{
    run_t R;
    memset(&R, 0, sizeof(R));
    scope_autoset_session_t s;
    scope_autoset_begin(&s, sc->range[0], sc->range[1], sc->code);

    uint8_t rec[REC_N];
    for (int k = 0; k < RUN_CAP; k++) {
        scope_autoset_in_t in;
        memset(&in, 0, sizeof(in));
        for (uint8_t c = 0; c < 2u; c++) {
            capture(hw, &sig[c], c, sc->range[c], sc->code, rec);
            scope_autoset_chan_from_record(rec, REC_N, sc->en[c], sc->range[c],
                                           believed_rate(tables, sc->code),
                                           &in.ch[c]);
        }
        in.tb_code = sc->code;
        in.tables = tables;
        R.st = scope_autoset_step(&s, &in, &R.out);
        R.passes++;
        if (trace)
            printf("  pass %d: r%u/r%u code 0x%02X | pp %u/%u rails %u+%u f %.1f cyc %u | "
                   "-> r%u/r%u 0x%02X %s st %u/%u cf 0x%02X/0x%02X f 0x%04X\n",
                   R.passes, sc->range[0], sc->range[1], sc->code,
                   in.ch[0].pp_robust, in.ch[1].pp_robust, in.ch[0].rail_lo,
                   in.ch[0].rail_hi, (double)in.ch[0].freq_hz, in.ch[0].cycles,
                   R.out.range_idx[0], R.out.range_idx[1], R.out.tb_code,
                   scope_autoset_status_name(R.st), R.out.ch_state[0],
                   R.out.ch_state[1], R.out.ch_flags[0], R.out.ch_flags[1],
                   R.out.flags);
        sc->range[0] = R.out.range_idx[0];
        sc->range[1] = R.out.range_idx[1];
        sc->code = R.out.tb_code;
        if (R.st != SCOPE_AUTOSET_AGAIN)
            break;
    }
    for (uint8_t c = 0; c < 2u; c++) {
        capture(hw, &sig[c], c, sc->range[c], sc->code, rec);
        scope_autoset_chan_from_record(rec, REC_N, sc->en[c], sc->range[c],
                                       believed_rate(tables, sc->code),
                                       &R.fin[c]);
    }
    return R;
}

static float screen_periods(float f, uint8_t code)
{
    return SCOPE_AUTOSET_SCREEN_SAMPLES * f / true_rate(code);
}

static scope_t mk(uint8_t r1, uint8_t r2, uint8_t code, bool e1, bool e2)
{
    scope_t s = { { r1, r2 }, code, { e1, e2 } };
    return s;
}

static const stim_t NOTHING = { SIG_FLAT, 0.0f, 0.0f, 0.0f, 0.0f };

/* The outcome every well-posed case must reach on channel c. */
static void expect_good(const char *name, const run_t *R, const scope_t *sc,
                        uint8_t c, float f_hz, bool allow_small)
{
    CHECK(R->st == SCOPE_AUTOSET_DONE, "%s: status %s, expected done", name,
          scope_autoset_status_name(R->st));
    CHECK(R->passes <= (int)SCOPE_AUTOSET_MAX_PASSES,
          "%s: %d passes > budget", name, R->passes);
    CHECK(scope_cal_get_tier((uint8_t)(c + 1u), sc->range[c]) != SCOPE_CAL_NONE,
          "%s: ended on NONE range %u", name, sc->range[c]);
    const scope_autoset_chan_t *f = &R->fin[c];
    CHECK(f->rail_lo < SCOPE_AUTOSET_CLIP_MIN && f->rail_hi < SCOPE_AUTOSET_CLIP_MIN,
          "%s: final record clipped (rails %u/%u)", name, f->rail_lo, f->rail_hi);
    CHECK((float)f->pp_robust <= SCOPE_AUTOSET_PP_MAX + 6.0f,
          "%s: final swing %u counts > 6 div", name, f->pp_robust);
    if (!allow_small)
        CHECK((float)f->pp_robust >= SCOPE_AUTOSET_PP_MIN_OK,
              "%s: final swing %u counts < 2 div on range %u", name,
              f->pp_robust, sc->range[c]);
    if (f_hz > 0.0f && !(R->out.flags & SCOPE_AUTOSET_F_TB_OUT_OF_BAND)) {
        const float p = screen_periods(f_hz, sc->code);
        CHECK(p >= SCOPE_AUTOSET_PERIODS_LO && p <= SCOPE_AUTOSET_PERIODS_HI,
              "%s: %.2f periods on screen at code 0x%02X", name, (double)p, sc->code);
    }
    CHECK(R->out.trig_valid, "%s: no trigger on a settled signal", name);
}

/* ── well-posed signals ────────────────────────────────────────────────── */

static void test_sine_1k_1vpp_from_far(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(9u, 5u, 0x08u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 1.0f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    expect_good("sine 1k 1Vpp", &R, &sc, 0, 1000.0f, false);
    /* 1 Vpp: r4 gives 77 counts (PROVISIONAL), r5 50 (< 2 div): r4 kept,
     * and SAID to be provisional. */
    CHECK(sc.range[0] == 4u, "sine 1k 1Vpp: range %u, expected 4", sc.range[0]);
    CHECK(R.out.ch_flags[0] & SCOPE_AUTOSET_CF_RANGE_PROVISIONAL,
          "sine 1k 1Vpp: provisional pick not flagged");
    CHECK(scope_timebase_get_tier(sc.code) == SCOPE_TB_MEASURED,
          "sine 1k 1Vpp: code 0x%02X not MEASURED", sc.code);
    CHECK(R.out.trig_source == 0u, "trigger source should be CH1");
    CHECK(!(R.out.flags & SCOPE_AUTOSET_F_TRIG_SOFT_ONLY), "CH1 source flagged soft-only");
}

static void test_sine_10k_3vpp(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(8u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 3.0f, 10000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    expect_good("sine 10k 3Vpp", &R, &sc, 0, 10000.0f, false);
    CHECK(sc.range[0] == 5u, "sine 10k 3Vpp: range %u, expected 5 (MEASURED)", sc.range[0]);
    CHECK(!(R.out.ch_flags[0] & SCOPE_AUTOSET_CF_RANGE_PROVISIONAL),
          "sine 10k 3Vpp: MEASURED range flagged provisional");
}

static void test_square_50hz_5vpp(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(5u, 5u, 0x0Bu, true, false);
    const stim_t sig[2] = { { SIG_SQUARE, 5.0f, 50.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    expect_good("square 50Hz 5Vpp", &R, &sc, 0, 50.0f, false);
    CHECK(sc.range[0] == 6u, "square 50Hz 5Vpp: range %u, expected 6", sc.range[0]);
}

static void test_measured_range_preferred(void)
{
    /* 2 Vpp: r4 would give 154 counts (PROVISIONAL), r5 gives 100 (MEASURED,
     * >= 2 div). Accuracy wins over resolution. */
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(9u, 5u, 0x0Du, true, false);
    const stim_t sig[2] = { { SIG_SINE, 2.0f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    expect_good("2Vpp", &R, &sc, 0, 1000.0f, false);
    CHECK(sc.range[0] == 5u, "2Vpp: range %u, expected MEASURED r5 over PROVISIONAL r4",
          sc.range[0]);
    CHECK(!(R.out.ch_flags[0] & SCOPE_AUTOSET_CF_RANGE_PROVISIONAL),
          "2Vpp: flagged provisional on a MEASURED range");
}

static void test_big_signal_lands_provisional(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(6u, 5u, 0x0Fu, true, false);
    const stim_t sig[2] = { { SIG_SINE, 40.0f, 200.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    expect_good("sine 200Hz 40Vpp", &R, &sc, 0, 200.0f, false);
    CHECK(sc.range[0] == 8u, "40Vpp: range %u, expected 8", sc.range[0]);
    CHECK(R.out.ch_flags[0] & SCOPE_AUTOSET_CF_RANGE_PROVISIONAL,
          "40Vpp: no MEASURED range fits and the provisional pick must be said");
}

static void test_small_signal_says_small(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(7u, 5u, 0x0Du, true, false);
    const stim_t sig[2] = { { SIG_SINE, 0.15f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    expect_good("sine 1k 150mVpp", &R, &sc, 0, 1000.0f, true);
    CHECK(sc.range[0] == 4u, "150mVpp: range %u, expected the most sensitive (4)", sc.range[0]);
    CHECK(R.out.ch_flags[0] & SCOPE_AUTOSET_CF_AMP_SMALL,
          "150mVpp: < 2 div on the most sensitive range must be flagged");
}

static void test_two_channels_independent(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(9u, 9u, 0x10u, true, true);
    const stim_t sig[2] = { { SIG_SINE, 1.0f, 2000.0f, 0.0f, 0.0f },
                           { SIG_SQUARE, 5.0f, 2000.0f, 0.0f, 0.0f } };
    run_t R = run(&sc, &hw, sig, NULL);
    expect_good("two ch / CH1", &R, &sc, 0, 2000.0f, false);
    expect_good("two ch / CH2", &R, &sc, 1, 2000.0f, false);
    CHECK(sc.range[0] != sc.range[1], "two ch: 1 Vpp and 5 Vpp share range %u", sc.range[0]);
}

static void test_ch2_only_triggers_on_ch2(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(5u, 9u, 0x10u, false, true);
    const stim_t sig[2] = { NOTHING, { SIG_SINE, 2.0f, 500.0f, 0.0f, 0.0f } };
    run_t R = run(&sc, &hw, sig, NULL);
    expect_good("CH2 only", &R, &sc, 1, 500.0f, false);
    CHECK(R.out.trig_source == 1u, "CH2 only: trigger source %u", R.out.trig_source);
    CHECK(R.out.flags & SCOPE_AUTOSET_F_TRIG_SOFT_ONLY,
          "CH2 only: reg 0x08 was measured on CH1 only; a CH2 level must not be "
          "offered for the register");
    CHECK(sc.range[0] == 5u, "CH2 only: disabled CH1 was moved to %u", sc.range[0]);
}

static void test_trigger_level(void)
{
    hw_t hw; hw_default(&hw);
    hw.zero[0][5] = 110.0f;                 /* off-centre but unclipped */
    scope_t sc = mk(5u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 3.0f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.out.trig_valid, "trigger: not set");
    const int mid = ((int)R.fin[0].min + (int)R.fin[0].max + 1) / 2;
    CHECK(abs((int)R.out.trig_record_code - mid) <= 2,
          "trigger: record code %u, the swing's middle is %d",
          R.out.trig_record_code, mid);
    CHECK((int)R.out.trig_reg_code == (int)R.out.trig_record_code + 28,
          "trigger: reg %u != record %u + 28 (EXP-55/56)",
          R.out.trig_reg_code, R.out.trig_record_code);
}

/* ── refusals ─────────────────────────────────────────────────────────── */

static void test_flat_is_no_signal_and_restores(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(6u, 7u, 0x11u, true, true);
    const stim_t sig[2] = { NOTHING, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.st == SCOPE_AUTOSET_NO_SIGNAL, "flat: status %s",
          scope_autoset_status_name(R.st));
    CHECK(sc.range[0] == 6u && sc.range[1] == 7u && sc.code == 0x11u,
          "flat: settings not restored (r%u r%u 0x%02X)", sc.range[0],
          sc.range[1], sc.code);
    CHECK(!R.out.trig_valid, "flat: a trigger level was invented");
    CHECK(R.passes >= 2, "flat: declared NO SIGNAL without trying the sensitive end");
}

static void test_dc_only_is_no_signal(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(6u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_DC, 0.0f, 0.0f, 0.5f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.st == SCOPE_AUTOSET_NO_SIGNAL, "DC: status %s",
          scope_autoset_status_name(R.st));
    CHECK(sc.range[0] == 6u, "DC: range %u not restored to 6", sc.range[0]);
}

static void test_dc_that_rails_backs_off(void)
{
    /* 3 V DC centred at 128: r4/r5 rail it high; the clip strikes them and the
     * DC then reads flat, so the honest outcome is NO SIGNAL on a range that
     * does NOT rail (not the user's railing r5). */
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(5u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_DC, 0.0f, 0.0f, 3.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.st == SCOPE_AUTOSET_NO_SIGNAL, "rail DC: status %s",
          scope_autoset_status_name(R.st));
    CHECK(R.fin[0].rail_hi < SCOPE_AUTOSET_CLIP_MIN,
          "rail DC: left on range %u, which rails", sc.range[0]);
}

static void test_clipped_steps_out(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(5u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 20.0f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    expect_good("20Vpp from r5", &R, &sc, 0, 1000.0f, false);
    CHECK(sc.range[0] >= 7u, "20Vpp: range %u still too sensitive", sc.range[0]);
}

static void test_too_big_everywhere_is_clipped(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(6u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 300.0f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.st == SCOPE_AUTOSET_CLIPPED, "300Vpp: status %s",
          scope_autoset_status_name(R.st));
    CHECK(sc.range[0] == 9u, "300Vpp: range %u, expected the least sensitive", sc.range[0]);
    CHECK(R.out.ch_flags[0] & SCOPE_AUTOSET_CF_AMP_BIG, "300Vpp: AMP_BIG not flagged");
}

static void test_stuck_offset_is_clipped_off_centre(void)
{
    /* Every range's zero at the top rail: a small signal touches only the top
     * rail everywhere. Not an amplitude problem; must end CLIPPED saying
     * off-centre, not DONE. */
    hw_t hw; hw_default(&hw);
    for (int r = 0; r < (int)SCOPE_CAL_RANGE_COUNT; r++) hw.zero[0][r] = 254.0f;
    scope_t sc = mk(6u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 0.3f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.st == SCOPE_AUTOSET_CLIPPED, "stuck offset: status %s",
          scope_autoset_status_name(R.st));
    CHECK(R.out.ch_flags[0] & SCOPE_AUTOSET_CF_OFF_CENTRE,
          "stuck offset: OFF_CENTRE not flagged (flags 0x%04X)", R.out.ch_flags[0]);
}

static void test_no_capture(void)
{
    scope_autoset_session_t s;
    scope_autoset_begin(&s, 6u, 6u, 0x10u);
    scope_autoset_in_t in;
    memset(&in, 0, sizeof(in));
    in.ch[0].enabled = true;  in.ch[0].range_idx = 6u;
    in.ch[1].enabled = false; in.ch[1].range_idx = 6u;
    in.tb_code = 0x10u;
    scope_autoset_out_t out;
    CHECK(scope_autoset_step(&s, &in, &out) == SCOPE_AUTOSET_NO_SIGNAL &&
          (out.flags & SCOPE_AUTOSET_F_NO_CAPTURE),
          "no record: must say NO CAPTURE, not guess");

    scope_autoset_begin(&s, 6u, 6u, 0x10u);
    in.ch[0].enabled = false;
    CHECK(scope_autoset_step(&s, &in, &out) == SCOPE_AUTOSET_NO_SIGNAL &&
          (out.flags & SCOPE_AUTOSET_F_NO_CHANNEL),
          "both off: must say NO CHANNEL");
}

/* ── tiers ────────────────────────────────────────────────────────────── */

static void test_starts_on_none_range(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(2u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 2.0f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    expect_good("from r2", &R, &sc, 0, 1000.0f, false);
}

static void test_starts_on_none_code(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(6u, 5u, 0x03u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 2.0f, 200000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    expect_good("from code 0x03", &R, &sc, 0, 200000.0f, false);
    CHECK(scope_timebase_sample_rate(sc.code) > 0.0f,
          "from 0x03: ended on code 0x%02X with no rate", sc.code);
}

static void test_very_fast_is_out_of_band_and_said(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(6u, 5u, 0x0Au, true, false);
    const stim_t sig[2] = { { SIG_SINE, 2.0f, 1.0e6f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.st == SCOPE_AUTOSET_DONE, "1 MHz: status %s", scope_autoset_status_name(R.st));
    CHECK(R.out.flags & SCOPE_AUTOSET_F_TB_OUT_OF_BAND,
          "1 MHz: no code gives 2-4 periods and that must be said");
    CHECK(scope_timebase_sample_rate(sc.code) > 0.0f, "1 MHz: unrated code");
    if (scope_timebase_get_tier(sc.code) == SCOPE_TB_PROVISIONAL)
        CHECK(R.out.flags & SCOPE_AUTOSET_F_TB_PROVISIONAL,
              "1 MHz: a PROVISIONAL code was chosen without the flag");
}

static void test_alias_is_not_believed(void)
{
    /* 1 MHz seen at 0x0D (125 kS/s) aliases to ~256 Hz, and at the code that
     * alias suggests (0x0F) to ~850 Hz, which points back at 0x0D: without the
     * consistency check the loop either bounces or settles on a picture of an
     * alias. It must end on a code whose Nyquist is above 1 MHz. */
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(6u, 5u, 0x0Du, true, false);
    const stim_t sig[2] = { { SIG_SINE, 2.0f, 1.0e6f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.st == SCOPE_AUTOSET_DONE, "alias: status %s", scope_autoset_status_name(R.st));
    CHECK(true_rate(sc.code) > 2.0f * 1.0e6f,
          "alias: settled on code 0x%02X (Nyquist %.0f Hz) for a 1 MHz tone",
          sc.code, (double)(true_rate(sc.code) / 2.0f));
}

static void test_single_code_alias_is_checked(void)
{
    /* 100 kHz at 0x10 (12.49 kS/s) aliases to ~80 Hz: 2.05 periods on the
     * screen, in band, on a MEASURED code — a "perfect" first pass. Settling
     * there would draw an 80 Hz wave for a 100 kHz signal. */
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(6u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 2.0f, 100000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.st == SCOPE_AUTOSET_DONE, "100k alias: status %s",
          scope_autoset_status_name(R.st));
    CHECK(true_rate(sc.code) > 2.0f * 100000.0f,
          "100k alias: settled on code 0x%02X (Nyquist %.0f Hz)", sc.code,
          (double)(true_rate(sc.code) / 2.0f));
    const float p = screen_periods(100000.0f, sc.code);
    CHECK(p >= SCOPE_AUTOSET_PERIODS_LO && p <= SCOPE_AUTOSET_PERIODS_HI,
          "100k alias: %.2f true periods on screen at 0x%02X", (double)p, sc.code);
}

static void test_very_slow_hits_the_end(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(6u, 5u, 0x08u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 2.0f, 1.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.st == SCOPE_AUTOSET_DONE, "1 Hz: status %s", scope_autoset_status_name(R.st));
    CHECK(sc.code == 0x14u, "1 Hz: code 0x%02X, expected the slowest (0x14)", sc.code);
    CHECK(R.out.flags & (SCOPE_AUTOSET_F_TB_LIMIT_SLOW | SCOPE_AUTOSET_F_TB_OUT_OF_BAND),
          "1 Hz: slower than the slowest timebase must be said (0x%04X)", R.out.flags);
    /* 0.4 period in a 0x14 record: scope_freq refuses, so the DONE rests on
     * crossings alone and must say that no frequency was ever measured. */
    CHECK(R.fin[0].freq_hz == 0.0f, "1 Hz: fixture: scope_freq answered %.2f Hz",
          (double)R.fin[0].freq_hz);
    CHECK(R.out.flags & SCOPE_AUTOSET_F_NO_FREQ,
          "1 Hz: terminal with scope_freq refusing must flag NO_FREQ (0x%04X)", R.out.flags);
    CHECK(R.passes <= (int)SCOPE_AUTOSET_MAX_PASSES, "1 Hz: %d passes", R.passes);
}

static void test_wrong_provisional_gain_still_settles(void)
{
    /* The table's r8 is 40% optimistic for this unit: the first prediction
     * overshoots and the loop must correct it within the budget. */
    hw_t hw; hw_default(&hw);
    hw.gain_scale[0][8] = 0.6f;
    hw.gain_scale[0][9] = 1.4f;
    hw.gain_scale[0][4] = 1.45f;
    scope_t sc = mk(5u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 30.0f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.st == SCOPE_AUTOSET_DONE || R.st == SCOPE_AUTOSET_CLIPPED,
          "wrong gain: status %s", scope_autoset_status_name(R.st));
    CHECK(R.passes <= (int)SCOPE_AUTOSET_MAX_PASSES, "wrong gain: %d passes", R.passes);
    if (R.st == SCOPE_AUTOSET_DONE)
        CHECK(R.fin[0].rail_hi < 2u && R.fin[0].rail_lo < 2u,
              "wrong gain: DONE on a clipped record");
}

/* Injected tables: r3 has a gain (EXP-11's ~5.6 mV/count order-of-magnitude
 * figure) but tier NONE. The autoset must never pick it while r4 exists. */
static float t1_mv(uint8_t ch, uint8_t r)
{
    if (r == 3u) return 5.6f;
    return scope_cal_mv_per_count(ch, r);
}
static float t1_true_mv(uint8_t ch, uint8_t r)
{
    if (r == 3u) return 5.6f;                /* the row really works... */
    return scope_cal_mv_per_count(ch, r);
}
static const scope_autoset_tables_t T1 = {
    t1_mv, scope_cal_get_tier, scope_timebase_sample_rate, scope_timebase_get_tier,
    (uint8_t)SCOPE_CAL_RANGE_COUNT, (uint8_t)SCOPE_TIMEBASE_CODE_COUNT,
};

static void test_never_none_if_an_alternative_exists(void)
{
    hw_t hw; hw_default(&hw);
    hw.true_mv = t1_true_mv;
    scope_t sc = mk(7u, 5u, 0x0Du, true, false);
    const stim_t sig[2] = { { SIG_SINE, 0.2f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, &T1);
    CHECK(sc.range[0] != 3u, "NONE r3 chosen although r4 exists");
    CHECK(R.st == SCOPE_AUTOSET_DONE, "r3 table: status %s", scope_autoset_status_name(R.st));
}

/* Injected tables: nothing calibrated at all. */
static scope_cal_tier_t t2_tier(uint8_t ch, uint8_t r) { (void)ch; (void)r; return SCOPE_CAL_NONE; }
static const scope_autoset_tables_t T2 = {
    scope_cal_mv_per_count, t2_tier, scope_timebase_sample_rate, scope_timebase_get_tier,
    (uint8_t)SCOPE_CAL_RANGE_COUNT, (uint8_t)SCOPE_TIMEBASE_CODE_COUNT,
};

static void test_all_none_keeps_and_says(void)
{
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(6u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 2.0f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, &T2);
    CHECK(sc.range[0] == 6u, "all NONE: range moved to %u", sc.range[0]);
    CHECK(R.out.ch_flags[0] & SCOPE_AUTOSET_CF_RANGE_NONE,
          "all NONE: keeping a NONE range must be said");
}

/* Injected tables: a MEASURED and a PROVISIONAL code both in band, the
 * PROVISIONAL one nearer 3 periods. MEASURED must win. */
static float t3_rate(uint8_t c)
{
    switch (c) {
    case 10: return 82051.0f;     /* 3.9 periods of 1 kHz: MEASURED    */
    case 11: return 106667.0f;    /* 3.0 periods: PROVISIONAL          */
    case 13: return 20000.0f;     /* start: 16 periods, MEASURED       */
    default: return 0.0f;
    }
}
static scope_tb_tier_t t3_tier(uint8_t c)
{
    if (c == 10 || c == 13) return SCOPE_TB_MEASURED;
    if (c == 11) return SCOPE_TB_PROVISIONAL;
    return SCOPE_TB_NONE;
}
static const scope_autoset_tables_t T3 = {
    scope_cal_mv_per_count, scope_cal_get_tier, t3_rate, t3_tier,
    (uint8_t)SCOPE_CAL_RANGE_COUNT, (uint8_t)SCOPE_TIMEBASE_CODE_COUNT,
};

static void test_measured_code_preferred(void)
{
    /* Drive the decision directly: the simulator's true rates are the shipped
     * table's, and this is a statement about ranking, not about capture. */
    scope_autoset_session_t s;
    scope_autoset_begin(&s, 6u, 5u, 13u);
    scope_autoset_in_t in;
    memset(&in, 0, sizeof(in));
    in.ch[0].enabled = true; in.ch[0].have_record = true; in.ch[0].range_idx = 6u;
    in.ch[0].min = 60; in.ch[0].max = 196; in.ch[0].pp_robust = 134; in.ch[0].mean = 128.0f;
    in.ch[0].cycles = 40; in.ch[0].period_samples = 20.0f; in.ch[0].freq_hz = 1000.0f;
    in.ch[1].range_idx = 5u;
    in.tb_code = 13u;
    in.tables = &T3;
    scope_autoset_out_t out;
    scope_autoset_step(&s, &in, &out);
    CHECK(out.tb_code == 10u, "in-band MEASURED code 10 should beat PROVISIONAL 11, got %u",
          out.tb_code);
}

static void test_partial_period_never_increases_sensitivity(void)
{
    /* A record holding a fraction of a period (no crossings, scope_freq
     * declined) understates the swing. While the timebase is still moving,
     * such a record may push the range LESS sensitive, never more. */
    scope_autoset_session_t s;
    scope_autoset_begin(&s, 7u, 5u, 0x08u);
    scope_autoset_in_t in;
    memset(&in, 0, sizeof(in));
    in.ch[0].enabled = true; in.ch[0].have_record = true; in.ch[0].range_idx = 7u;
    in.ch[0].min = 113; in.ch[0].max = 143; in.ch[0].pp_robust = 30; in.ch[0].mean = 128.0f;
    in.ch[0].cycles = 0; in.ch[0].period_samples = 0.0f; in.ch[0].freq_hz = 0.0f;
    in.ch[1].range_idx = 5u;
    in.tb_code = 0x08u;
    scope_autoset_out_t out;
    CHECK(scope_autoset_step(&s, &in, &out) == SCOPE_AUTOSET_AGAIN,
          "partial period: expected another pass");
    CHECK(out.tb_code != 0x08u, "partial period: the timebase should move slower");
    CHECK(scope_cal_mv_per_count(1u, out.range_idx[0]) >= scope_cal_mv_per_count(1u, 7u),
          "partial period: range went more sensitive (r7 -> r%u) on a record that "
          "understates the swing", out.range_idx[0]);
}

/* ── bounded ──────────────────────────────────────────────────────────── */

static void test_hopping_frequency_ends_honestly(void)
{
    /* The signal's frequency changes by 30x every capture: no timebase is
     * ever confirmed. It must end within the budget, and not with a bare
     * DONE: either NOT SETTLED, or DONE saying the choice bounced. */
    static const float hop[2] = { 1000.0f, 30000.0f };
    hw_t hw; hw_default(&hw);
    hw.f_seq = hop; hw.f_seq_n = 2u;
    scope_t sc = mk(6u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 2.0f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.passes <= (int)SCOPE_AUTOSET_MAX_PASSES,
          "hopping: %d calls, budget %u", R.passes, SCOPE_AUTOSET_MAX_PASSES);
    CHECK(R.st == SCOPE_AUTOSET_UNSETTLED ||
          (R.st == SCOPE_AUTOSET_DONE && (R.out.flags & SCOPE_AUTOSET_F_TB_BOUNCE)),
          "hopping: status %s flags 0x%04X — a hopping signal must not read as "
          "a clean DONE", scope_autoset_status_name(R.st), R.out.flags);
}

static void test_bounded_passes(void)
{
    /* Direct drive: records that walk the range 5 -> 6 -> 7 -> 5 -> ...
     * (a three-cycle, which the A->B->A guard cannot see). Only the pass
     * budget ends it, and it must end as NOT SETTLED, on the range the last
     * record was actually taken on. */
    scope_autoset_session_t s;
    scope_autoset_begin(&s, 5u, 5u, 0x0Du);
    scope_autoset_in_t in;
    memset(&in, 0, sizeof(in));
    in.ch[0].enabled = true; in.ch[0].have_record = true;
    in.ch[0].cycles = 8; in.ch[0].period_samples = 125.0f; in.ch[0].freq_hz = 1000.0f;
    in.ch[1].range_idx = 5u;
    in.tb_code = 0x0Du;
    uint8_t r = 5u;
    scope_autoset_out_t out;
    scope_autoset_status_t st = SCOPE_AUTOSET_AGAIN;
    int calls = 0;
    while (st == SCOPE_AUTOSET_AGAIN && calls < RUN_CAP) {
        in.ch[0].range_idx = r;
        in.ch[0].pp_robust = (r == 7u) ? 40u : 200u;  /* 5,6: > 6 div; 7: small */
        in.ch[0].min = (uint8_t)(128u - in.ch[0].pp_robust / 2u);
        in.ch[0].max = (uint8_t)(128u + in.ch[0].pp_robust / 2u);
        st = scope_autoset_step(&s, &in, &out);
        calls++;
        r = out.range_idx[0];
    }
    CHECK(calls <= (int)SCOPE_AUTOSET_MAX_PASSES,
          "three-cycle: %d calls, budget %u", calls, SCOPE_AUTOSET_MAX_PASSES);
    CHECK(st == SCOPE_AUTOSET_UNSETTLED, "three-cycle: status %s",
          scope_autoset_status_name(st));
    CHECK(out.flags & SCOPE_AUTOSET_F_PASS_LIMIT, "three-cycle: PASS_LIMIT not flagged");
    CHECK(out.range_idx[0] == in.ch[0].range_idx,
          "three-cycle: returned r%u, the last record was on r%u",
          out.range_idx[0], in.ch[0].range_idx);
}

static void test_out_of_passes_keeps_the_measured_setting(void)
{
    /* Feed MAX_PASSES records that each demand a move; the last call must
     * hand back the configuration its own record was taken with. */
    scope_autoset_session_t s;
    scope_autoset_begin(&s, 6u, 5u, 0x10u);
    scope_autoset_in_t in;
    memset(&in, 0, sizeof(in));
    in.ch[0].enabled = true; in.ch[0].have_record = true; in.ch[0].range_idx = 6u;
    in.ch[0].min = 20; in.ch[0].max = 236; in.ch[0].pp_robust = 216; in.ch[0].mean = 128.0f;
    in.ch[0].cycles = 3; in.ch[0].period_samples = 300.0f;
    in.ch[1].range_idx = 5u;
    scope_autoset_out_t out;
    scope_autoset_status_t st = SCOPE_AUTOSET_AGAIN;
    for (unsigned k = 0; k < SCOPE_AUTOSET_MAX_PASSES; k++) {
        in.tb_code = (k & 1u) ? 0x10u : 0x0Eu;
        in.ch[0].freq_hz = (k & 1u) ? 50.0f : 5000.0f;
        st = scope_autoset_step(&s, &in, &out);
    }
    CHECK(st != SCOPE_AUTOSET_AGAIN, "after %u passes still AGAIN", SCOPE_AUTOSET_MAX_PASSES);
    CHECK(out.tb_code == in.tb_code && out.range_idx[0] == in.ch[0].range_idx,
          "out of passes: returned an unverified move (0x%02X r%u, measured at 0x%02X r%u)",
          out.tb_code, out.range_idx[0], in.tb_code, in.ch[0].range_idx);
    /* And a call after that changes nothing. */
    st = scope_autoset_step(&s, &in, &out);
    CHECK(st == SCOPE_AUTOSET_UNSETTLED && out.tb_code == in.tb_code,
          "a call after the budget must echo the inputs");
}

/* ── the trigger level helper ─────────────────────────────────────────── */

static void test_level_for_code(void)
{
    for (int code = 4; code <= 252; code++) {
        bool exact = false;
        const int16_t lv = scope_autoset_level_for_code((uint8_t)code, fpga_map, &exact);
        CHECK(lv >= -100 && lv <= 100, "code %d: level %d out of range", code, lv);
        CHECK(exact, "code %d: level %d gives %u", code, lv, fpga_map(lv));
        CHECK(abs((int)fpga_map(lv) - code) <= 1, "code %d: level %d gives %u",
              code, lv, fpga_map(lv));
    }
    bool exact = true;
    (void)scope_autoset_level_for_code(255u, fpga_map, &exact);
    CHECK(!exact, "code 255 is beyond the control and must not report exact");
    CHECK(scope_autoset_level_for_code(128u, fpga_map, NULL) == 0,
          "code 128 must be level 0");
}


/* ── review 2026-10-02: one discriminating case per surviving mutant ───── */

static void test_trigger_mid_on_asymmetric_square(void)
{
    /* A 10% duty square: the mean sits 0.4 pp below the swing's middle, so a
     * trigger at the mean would sit near the bottom flat, not on the edge. */
    hw_t hw; hw_default(&hw);
    scope_t sc = mk(5u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SQUARE, 3.0f, 1000.0f, 0.0f, 0.10f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.out.trig_valid, "10%% square: no trigger");
    const int mid = ((int)R.fin[0].min + (int)R.fin[0].max + 1) / 2;
    CHECK((float)mid - R.fin[0].mean > 30.0f,
          "10%% square: fixture: mean %.1f is not far below the middle %d",
          (double)R.fin[0].mean, mid);
    CHECK(abs((int)R.out.trig_record_code - mid) <= 2,
          "10%% square: trigger at record code %u, the swing's middle is %d (mean %.1f)",
          R.out.trig_record_code, mid, (double)R.fin[0].mean);
}

static void test_one_crossing_is_still_partial(void)
{
    /* Exactly one rising crossing is still less than two periods: the record
     * can understate the swing, so while the timebase moves the range may only
     * go less sensitive. (The cycles == 0 case is the test above.) */
    scope_autoset_session_t s;
    scope_autoset_begin(&s, 7u, 5u, 0x08u);
    scope_autoset_in_t in;
    memset(&in, 0, sizeof(in));
    in.ch[0].enabled = true; in.ch[0].have_record = true; in.ch[0].range_idx = 7u;
    in.ch[0].min = 113; in.ch[0].max = 143; in.ch[0].pp_robust = 30; in.ch[0].mean = 128.0f;
    in.ch[0].cycles = 1; in.ch[0].period_samples = 0.0f; in.ch[0].freq_hz = 0.0f;
    in.ch[1].range_idx = 5u;
    in.tb_code = 0x08u;
    scope_autoset_out_t out;
    CHECK(scope_autoset_step(&s, &in, &out) == SCOPE_AUTOSET_AGAIN,
          "one crossing: expected another pass");
    CHECK(out.tb_code != 0x08u, "one crossing: the timebase should move slower");
    CHECK(out.range_idx[0] == 7u,
          "one crossing: range moved r7 -> r%u on a record holding under two periods",
          out.range_idx[0]);
}

static void test_junk_head_is_not_a_clip(void)
{
    /* The record head carries non-signal bytes (scope_record.h). Zeros there
     * must not read as a low-rail clip: the same signal must settle the same
     * way with and without them. */
    const stim_t sig[2] = { { SIG_SINE, 1.0f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    hw_t a; hw_default(&a);
    scope_t sa = mk(9u, 5u, 0x08u, true, false);
    run_t Ra = run(&sa, &a, sig, NULL);
    hw_t b; hw_default(&b);
    b.head_junk = true;
    scope_t sb = mk(9u, 5u, 0x08u, true, false);
    run_t Rb = run(&sb, &b, sig, NULL);
    CHECK(Rb.st == SCOPE_AUTOSET_DONE, "junk head: status %s, expected done",
          scope_autoset_status_name(Rb.st));
    CHECK(Rb.st == Ra.st && sb.range[0] == sa.range[0] && sb.code == sa.code,
          "junk head: ended %s r%u 0x%02X, clean head ended %s r%u 0x%02X",
          scope_autoset_status_name(Rb.st), sb.range[0], sb.code,
          scope_autoset_status_name(Ra.st), sa.range[0], sa.code);
    CHECK(!(Rb.out.ch_flags[0] & SCOPE_AUTOSET_CF_OFF_CENTRE),
          "junk head: head zeros reported as an off-centre clip");
}

static void test_both_rails_steps_twice(void)
{
    /* A record railed at BOTH ends says the swing is well over the range, not
     * off-centre: skip two ranges at once (one step when only one rail). */
    for (int both = 0; both < 2; both++) {
        scope_autoset_session_t s;
        scope_autoset_begin(&s, 5u, 5u, 0x10u);
        scope_autoset_in_t in;
        memset(&in, 0, sizeof(in));
        in.ch[0].enabled = true; in.ch[0].have_record = true; in.ch[0].range_idx = 5u;
        in.ch[0].min = both ? 0u : 40u; in.ch[0].max = 255u;
        in.ch[0].pp_robust = both ? 250u : 210u; in.ch[0].mean = 128.0f;
        in.ch[0].rail_lo = both ? 100u : 0u; in.ch[0].rail_hi = 100u;
        in.ch[0].cycles = 10; in.ch[0].period_samples = 100.0f; in.ch[0].freq_hz = 0.0f;
        in.ch[1].range_idx = 5u;
        in.tb_code = 0x10u;
        scope_autoset_out_t out;
        CHECK(scope_autoset_step(&s, &in, &out) == SCOPE_AUTOSET_AGAIN,
              "rails (both=%d): expected another pass", both);
        CHECK(out.range_idx[0] == (both ? 7u : 6u),
              "rails (both=%d): r5 -> r%u, expected r%u", both, out.range_idx[0],
              both ? 7u : 6u);
    }
}

/* Injected tables for the timebase hysteresis: 1 kHz is in band (2-4
 * periods on 320 samples) at both 10 and 11; 13 is the slower MEASURED
 * neighbour the two-code check looks from. */
static float t4_rate(uint8_t c)
{
    switch (c) {
    case 10: return 82051.0f;     /* 3.9 periods */
    case 11: return 106667.0f;    /* 3.0 periods */
    case 13: return 20000.0f;     /* 16 periods  */
    default: return 0.0f;
    }
}
static scope_tb_tier_t t4_tier(uint8_t c)      /* 10 PROVISIONAL, 11 MEASURED */
{
    if (c == 11 || c == 13) return SCOPE_TB_MEASURED;
    if (c == 10) return SCOPE_TB_PROVISIONAL;
    return SCOPE_TB_NONE;
}
static scope_tb_tier_t t5_tier(uint8_t c)      /* 10 and 11 both PROVISIONAL */
{
    if (c == 13) return SCOPE_TB_MEASURED;
    if (c == 10 || c == 11) return SCOPE_TB_PROVISIONAL;
    return SCOPE_TB_NONE;
}
static const scope_autoset_tables_t T4 = {
    scope_cal_mv_per_count, scope_cal_get_tier, t4_rate, t4_tier,
    (uint8_t)SCOPE_CAL_RANGE_COUNT, (uint8_t)SCOPE_TIMEBASE_CODE_COUNT,
};
static const scope_autoset_tables_t T5 = {
    scope_cal_mv_per_count, scope_cal_get_tier, t4_rate, t5_tier,
    (uint8_t)SCOPE_CAL_RANGE_COUNT, (uint8_t)SCOPE_TIMEBASE_CODE_COUNT,
};

/* A clean tone on a comfortable MEASURED range; step until terminal. Pass k
 * reads f_seq[k] (the last entry from then on): a real tone reads the same at
 * every code to within the estimator's few percent. */
static scope_autoset_status_t drive_seq(const scope_autoset_tables_t *t,
                                        uint8_t code, const float *f_seq,
                                        unsigned f_n, uint8_t *final_code,
                                        scope_autoset_out_t *final_out)
{
    scope_autoset_session_t s;
    scope_autoset_begin(&s, 5u, 5u, code);
    scope_autoset_out_t out;
    memset(&out, 0, sizeof(out));
    scope_autoset_status_t st = SCOPE_AUTOSET_AGAIN;
    for (int k = 0; k < RUN_CAP && st == SCOPE_AUTOSET_AGAIN; k++) {
        scope_autoset_in_t in;
        memset(&in, 0, sizeof(in));
        const float f_hz = f_seq[(unsigned)k < f_n ? (unsigned)k : f_n - 1u];
        const float fs = t->sample_rate(code);
        in.ch[0].enabled = true; in.ch[0].have_record = true; in.ch[0].range_idx = 5u;
        in.ch[0].min = 78; in.ch[0].max = 178; in.ch[0].pp_robust = 100; in.ch[0].mean = 128.0f;
        in.ch[0].cycles = (uint16_t)(1024.0f * f_hz / fs);
        in.ch[0].period_samples = fs / f_hz;
        in.ch[0].freq_hz = f_hz;
        in.ch[1].range_idx = 5u;
        in.tb_code = code;
        in.tables = t;
        st = scope_autoset_step(&s, &in, &out);
        code = out.tb_code;
    }
    *final_code = code;
    *final_out = out;
    return st;
}

static scope_autoset_status_t drive_tone(const scope_autoset_tables_t *t,
                                         uint8_t code, float f_hz,
                                         uint8_t *final_code,
                                         scope_autoset_out_t *final_out)
{
    return drive_seq(t, code, &f_hz, 1u, final_code, final_out);
}

/* The hysteresis' tier clause, isolated. 1000 Hz from code 13 is in band only
 * at PROVISIONAL 10 (3.5 periods; MEASURED 11 gives 4.05), so the first pass
 * moves to 10. There the estimate reads 960 Hz — within the 10% that counts
 * as "the same tone", so the frequency is now verified at two codes and no
 * further look is taken — and at 960 Hz MEASURED 11 is in band too (3.89).
 * An in-band code is final only when no better tier is in band: move to 11. */
static float t6_rate(uint8_t c)
{
    switch (c) {
    case 10: return 91429.0f;     /* 1000 Hz: 3.50 periods, 960 Hz: 3.36 */
    case 11: return 79012.0f;     /* 1000 Hz: 4.05 periods, 960 Hz: 3.89 */
    case 13: return 20000.0f;     /* start: 16 periods                    */
    default: return 0.0f;
    }
}
static const scope_autoset_tables_t T6 = {
    scope_cal_mv_per_count, scope_cal_get_tier, t6_rate, t4_tier,
    (uint8_t)SCOPE_CAL_RANGE_COUNT, (uint8_t)SCOPE_TIMEBASE_CODE_COUNT,
};

static void test_verified_provisional_code_still_yields(void)
{
    static const float f[] = { 1000.0f, 960.0f };
    uint8_t fin = 0xFF;
    scope_autoset_out_t o;
    const scope_autoset_status_t st = drive_seq(&T6, 13u, f, 2u, &fin, &o);
    CHECK(st == SCOPE_AUTOSET_DONE, "edge jitter: status %s", scope_autoset_status_name(st));
    CHECK(fin == 11u, "edge jitter: ended on code %u (%s), expected MEASURED 11 once it "
          "is in band", fin, (fin == 10u) ? "PROVISIONAL" : "?");
    CHECK(!(o.flags & SCOPE_AUTOSET_F_TB_PROVISIONAL),
          "edge jitter: ended flagged PROVISIONAL (0x%04X)", o.flags);
}

static void test_in_band_provisional_code_yields_to_measured(void)
{
    /* Starting on PROVISIONAL 10 with MEASURED 11 also in band: end on 11.
     * An outcome check only: it does NOT isolate the hysteresis' tier clause,
     * because the two-code look from 13 re-chooses afresh and finds 11 either
     * way (mutant Aj survives it); test_verified_provisional_code_still_yields
     * does isolate it. */
    uint8_t fin = 0xFF;
    scope_autoset_out_t o;
    scope_autoset_status_t st = drive_tone(&T4, 10u, 1000.0f, &fin, &o);
    CHECK(st == SCOPE_AUTOSET_DONE, "PROV in band: status %s", scope_autoset_status_name(st));
    CHECK(fin == 11u, "PROV in band: ended on code %u, expected MEASURED 11 (also in band)", fin);

    /* No MEASURED code in band (10 and 11 both PROVISIONAL, 13 gives 16
     * periods): an in-band PROVISIONAL code beats the out-of-band MEASURED
     * one, and the result says the rate is provisional. (Which of 10/11 is
     * not pinned: after the two-code look from 13 the choice is made afresh,
     * see scope_autoset.h.) */
    st = drive_tone(&T5, 10u, 1000.0f, &fin, &o);
    CHECK(st == SCOPE_AUTOSET_DONE, "PROV/PROV: status %s", scope_autoset_status_name(st));
    CHECK(fin == 10u || fin == 11u, "PROV/PROV: ended on code %u, out of band", fin);
    CHECK(o.flags & SCOPE_AUTOSET_F_TB_PROVISIONAL,
          "PROV/PROV: a PROVISIONAL code chosen without saying so (0x%04X)", o.flags);
}

static void test_trigger_beyond_the_control_is_said(void)
{
    /* Zero count at 235 on every range and a small swing: the record's middle
     * is ~235, reg 0x08 would need ~263 — past the byte and far past the level
     * control's 252. The register code must saturate (not wrap to a low code)
     * and the result must say the level is not where it should be. */
    hw_t hw; hw_default(&hw);
    for (int r = 0; r < (int)SCOPE_CAL_RANGE_COUNT; r++) hw.zero[0][r] = 235.0f;
    scope_t sc = mk(5u, 5u, 0x10u, true, false);
    const stim_t sig[2] = { { SIG_SINE, 0.15f, 1000.0f, 0.0f, 0.0f }, NOTHING };
    run_t R = run(&sc, &hw, sig, NULL);
    CHECK(R.st == SCOPE_AUTOSET_DONE, "high centre: status %s", scope_autoset_status_name(R.st));
    CHECK(R.fin[0].rail_hi < SCOPE_AUTOSET_CLIP_MIN, "high centre: fixture clips");
    CHECK(R.out.trig_valid && R.out.trig_record_code >= 228u,
          "high centre: fixture: record code %u", R.out.trig_record_code);
    CHECK(R.out.trig_reg_code == 255u,
          "high centre: reg code %u for record code %u, expected saturation at 255",
          R.out.trig_reg_code, R.out.trig_record_code);
    CHECK(R.out.flags & SCOPE_AUTOSET_F_TRIG_CLAMPED,
          "high centre: step did not flag the clamp (0x%04X)", R.out.flags);
    int16_t lv = 0;
    CHECK(scope_autoset_trigger_level(&R.out, fpga_map, &lv) && lv == 100,
          "high centre: level %d, expected the control's limit 100", lv);
}

static void test_trigger_level_helper(void)
{
    /* Reach of the control: 4..252, so a record mid-level above 225 (reg 254
     * or more) cannot be placed. Boundary pinned on both sides. */
    static const struct { uint8_t reg; bool clamped; int16_t level; } cases[] = {
        { 252u, false, 100 },     /* mid 224: the control's top code        */
        { 253u, false, 100 },     /* mid 225: one code off, still "exact"    */
        { 254u, true,  100 },     /* mid 226: two codes off                  */
        { 255u, true,  100 },     /* mid 227: the step's own check misses it */
        { 156u, false,  23 },     /* mid 128: a centred signal               */
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        scope_autoset_out_t o;
        memset(&o, 0, sizeof(o));
        o.status = SCOPE_AUTOSET_DONE;
        o.trig_valid = true;
        o.trig_reg_code = cases[i].reg;
        int16_t lv = -999;
        CHECK(scope_autoset_trigger_level(&o, fpga_map, &lv),
              "reg %u: no level offered", cases[i].reg);
        CHECK(lv == cases[i].level, "reg %u: level %d, expected %d", cases[i].reg, lv,
              cases[i].level);
        CHECK(((o.flags & SCOPE_AUTOSET_F_TRIG_CLAMPED) != 0u) == cases[i].clamped,
              "reg %u (control reaches %u): clamped flag %d, expected %d", cases[i].reg,
              fpga_map(lv), (o.flags & SCOPE_AUTOSET_F_TRIG_CLAMPED) != 0u,
              cases[i].clamped);
    }

    /* Nothing to place: a CH2 source never writes reg 0x08; no trigger at all;
     * and a missing map. Each leaves the flags alone. */
    scope_autoset_out_t o;
    memset(&o, 0, sizeof(o));
    o.trig_valid = true; o.trig_reg_code = 255u;
    o.flags = SCOPE_AUTOSET_F_TRIG_SOFT_ONLY;
    int16_t lv = 0;
    CHECK(!scope_autoset_trigger_level(&o, fpga_map, &lv) &&
          o.flags == SCOPE_AUTOSET_F_TRIG_SOFT_ONLY,
          "soft-only: a register level was offered or the flags changed");
    o.flags = 0u; o.trig_valid = false;
    CHECK(!scope_autoset_trigger_level(&o, fpga_map, &lv) && o.flags == 0u,
          "no trigger: a level was offered");
    o.trig_valid = true;
    CHECK(!scope_autoset_trigger_level(&o, NULL, &lv) && o.flags == 0u,
          "no map: a level was offered");
}

#define T(fn) do { if (trace) printf("%s\n", #fn); fn(); } while (0)

int main(void)
{
    trace = getenv("AUTOSET_TRACE") != NULL;
    if (trace)
        setvbuf(stdout, NULL, _IONBF, 0);
    T(test_sine_1k_1vpp_from_far);
    T(test_sine_10k_3vpp);
    T(test_square_50hz_5vpp);
    T(test_measured_range_preferred);
    T(test_big_signal_lands_provisional);
    T(test_small_signal_says_small);
    T(test_two_channels_independent);
    T(test_ch2_only_triggers_on_ch2);
    T(test_trigger_level);

    T(test_flat_is_no_signal_and_restores);
    T(test_dc_only_is_no_signal);
    T(test_dc_that_rails_backs_off);
    T(test_clipped_steps_out);
    T(test_too_big_everywhere_is_clipped);
    T(test_stuck_offset_is_clipped_off_centre);
    T(test_no_capture);

    T(test_starts_on_none_range);
    T(test_starts_on_none_code);
    T(test_very_fast_is_out_of_band_and_said);
    T(test_alias_is_not_believed);
    T(test_single_code_alias_is_checked);
    T(test_very_slow_hits_the_end);
    T(test_wrong_provisional_gain_still_settles);
    T(test_never_none_if_an_alternative_exists);
    T(test_all_none_keeps_and_says);
    T(test_measured_code_preferred);

    T(test_partial_period_never_increases_sensitivity);
    T(test_hopping_frequency_ends_honestly);
    T(test_bounded_passes);
    T(test_out_of_passes_keeps_the_measured_setting);
    T(test_level_for_code);

    T(test_trigger_mid_on_asymmetric_square);
    T(test_one_crossing_is_still_partial);
    T(test_junk_head_is_not_a_clip);
    T(test_both_rails_steps_twice);
    T(test_in_band_provisional_code_yields_to_measured);
    T(test_verified_provisional_code_still_yields);
    T(test_trigger_beyond_the_control_is_said);
    T(test_trigger_level_helper);

    if (failures == 0) {
        printf("test_scope_autoset: PASS\n");
        return 0;
    }
    printf("test_scope_autoset: %d FAILURES\n", failures);
    return 1;
}
