/*
 * Host tests for the signal generator: rate planning (siggen_plan.c), the
 * model and its DAC refresh contract (signal_gen.c against a recording DAC
 * double, tests/fake_dac_output.c), persistence packing, and the form model
 * that the key binding will call (siggen_form.c).
 *
 *   make test-siggen          (also builds and runs the output-compiled-out
 *                              variant, SIGGEN_OUTPUT_ENABLE=0)
 *
 * What is NOT tested here, because no host test can: that PA5 reaches the
 * generator jack, the DAC's analog swing, and the TMR7 clock rule on silicon.
 * Those are pre-registered for the bench in docs/ux-phase-1/siggen.md.
 *
 * MUTANTS (2026-10-02). Each was applied to a scratch copy of firmware/ and
 * `make test-siggen` run; every one turned it red (first failure quoted in
 * docs/ux-phase-1/siggen.md):
 *   M1  siggen_plan.c  split_ticks(): period one tick long (pr1 = p + 1)
 *   M2  siggen_plan.c  siggen_tmr_clock_hz(): no x2 for a divided APB1
 *   M3  signal_gen.c   siggen_cycle_waveform() changes the field without a
 *                      refresh (the pre-2026-10-02 behaviour)
 *   M4  signal_gen.c   siggen_get_config() without the driver sync
 *   M5  signal_gen.c   pack_wave_duty() without the -5 bias
 *   M6  signal_gen.c   siggen_persist_set() takes amplitude unchecked
 *   M7  siggen_plan.c  no early break: smallest error beats most samples
 *   M8  signal_gen.c   refresh() restarts an output stopped elsewhere
 *   M12 signal_gen.c   siggen_set_duty_cycle() without refresh
 * (M9/M10 are in test_siggen_persist.c, M11/M13 in test_siggen_nooutput.c.)
 * Added after the review (M14-M18 survived the first version of this file):
 *   M14 signal_gen.c   siggen_persist_set() lets a NaN amplitude through
 *   M15 signal_gen.c   siggen_persist_set() lets a NaN offset through
 *   M16 signal_gen.c   siggen_is_clipped() without the lower bound
 *   M17 signal_gen.c   siggen_init() does not stop a running DAC
 *   M18 siggen_plan.c  split_ticks() floors the period instead of rounding
 *   M19 signal_gen.c   siggen_summary_epoch() ignores ON/OFF
 *   M20 siggen_form.c  siggen_ui_output_note() ignores the output state
 *   M21 signal_gen.c   siggen_summary_epoch() ignores the frequency
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>

#include "signal_gen.h"
#include "siggen_plan.h"
#include "siggen_ui.h"
#include "fake_dac_output.h"
#include "config.h"
#include "font_px.h"

static int tests_failed = 0;
static int checks = 0;

#define CHECK(cond, ...) do {                                         \
    checks++;                                                         \
    if (!(cond)) {                                                    \
        printf("  FAIL (line %d): ", __LINE__);                       \
        printf(__VA_ARGS__);                                          \
        printf("\n");                                                 \
        tests_failed++;                                               \
    }                                                                 \
} while (0)

#define TMR_CLK 240000000u

/* The defaults main.c passes to siggen_init() (src/main.c:977-984). */
static void init_like_main(void)
{
    fake_dac_reset();
    siggen_config_t c;
    memset(&c, 0, sizeof c);
    c.waveform = SIGGEN_SINE;
    c.frequency_hz = 1000.0f;
    c.amplitude_vpp = 3.3f;
    c.offset_v = 0.0f;
    c.duty_cycle_pct = 50;
    c.output_enabled = false;
    siggen_init(&c);
}

/* Independent recomputation of f_out from register values, in double. */
static double regs_hz(uint32_t clk, uint16_t div, uint16_t pr, uint16_t n)
{
    return (double)clk / (((double)div + 1.0) * ((double)pr + 1.0) * (double)n);
}

/* ═══════════════════════════════════════════════════════════════════
 * Planning
 * ═══════════════════════════════════════════════════════════════════ */

static void test_tmr_clock_rule(void)
{
    printf("[plan] APB1 timer clock rule\n");
    /* Our tree: AHB 240 MHz, APB1 /2 (field 4) -> PCLK1 120 MHz -> TMR 240. */
    CHECK(siggen_tmr_clock_hz(240000000u, 4) == 240000000u, "APB1/2 must double to 240 MHz");
    /* Not divided: timer = PCLK1 = HCLK. */
    CHECK(siggen_tmr_clock_hz(240000000u, 0) == 240000000u, "APB1/1 must not double");
    CHECK(siggen_tmr_clock_hz(240000000u, 3) == 240000000u, "fields 0..3 are /1");
    /* Artery oc_low example: APB1 /8 (field 6), tmr2clk = sysclk/4 = 60 MHz. */
    CHECK(siggen_tmr_clock_hz(240000000u, 6) == 60000000u, "APB1/8 -> 60 MHz per Artery readme");
    CHECK(siggen_tmr_clock_hz(240000000u, 5) == 120000000u, "APB1/4 -> 120 MHz");
}

static void test_plan_exact_cases(void)
{
    printf("[plan] exact cases\n");
    siggen_plan_t p;

    CHECK(siggen_plan_compute(TMR_CLK, 1000000u, &p), "1 kHz must plan");
    /* 240 MHz / 1 kHz = 240000 ticks per cycle = 250 x 960: exact with 250
     * samples, the most samples (<= 256) that divide it exactly within 10 ppm. */
    CHECK(p.samples == 250u, "1 kHz: N=%u, expected 250", p.samples);
    CHECK((uint32_t)(p.tmr_div + 1u) * (p.tmr_pr + 1u) == 960u, "1 kHz: ticks %u, expected 960",
          (unsigned)((p.tmr_div + 1u) * (p.tmr_pr + 1u)));
    CHECK(p.actual_mhz == 1000000u, "1 kHz: actual %u mHz", (unsigned)p.actual_mhz);

    CHECK(siggen_plan_compute(TMR_CLK, 25000000u, &p), "25 kHz must plan");
    CHECK(p.samples == 40u, "25 kHz: N=%u, expected 40 (1 MS/s cap)", p.samples);
    CHECK(p.actual_mhz == 25000000u, "25 kHz: actual %u mHz", (unsigned)p.actual_mhz);

    CHECK(siggen_plan_compute(TMR_CLK, 100u, &p), "0.1 Hz must plan");
    CHECK(p.samples == 256u, "0.1 Hz: N=%u, expected 256", p.samples);
    double err = fabs(regs_hz(TMR_CLK, p.tmr_div, p.tmr_pr, p.samples) - 0.1) / 0.1;
    CHECK(err <= 10e-6, "0.1 Hz: error %.3g > 10 ppm", err);
}

static void test_plan_sweep_invariants(void)
{
    printf("[plan] sweep invariants (0.1 Hz .. 25 kHz)\n");
    int bad = 0;
    double worst = 0.0;
    uint32_t worst_dhz = 0;
    /* Every 0.1 Hz step would be 250000 plans; walk a dense log sweep plus
     * awkward values instead. */
    for (uint32_t dhz = 1; dhz <= 250000u; dhz = dhz + 1u + dhz / 97u) {
        siggen_plan_t p;
        uint32_t req_mhz = dhz * 100u;
        if (!siggen_plan_compute(TMR_CLK, req_mhz, &p)) { bad++; continue; }
        if (p.samples < SIGGEN_MIN_SAMPLES || p.samples > SIGGEN_MAX_SAMPLES) bad++;
        double f = regs_hz(TMR_CLK, p.tmr_div, p.tmr_pr, p.samples);
        /* The reported figure is the registers' frequency, to the mHz. */
        if (fabs(f * 1000.0 - (double)p.actual_mhz) > 0.5) bad++;
        if (p.actual_mhz != siggen_plan_freq_mhz(TMR_CLK, p.tmr_div, p.tmr_pr, p.samples)) bad++;
        /* Sample rate never above the cap (plus rounding of one tick). */
        if (f * p.samples > SIGGEN_MAX_SAMPLE_RATE * 1.005) bad++;
        double rel = fabs(f - dhz / 10.0) / (dhz / 10.0);
        /* Rounding the tick count to the nearest integer bounds the error by
         * half a tick per sample period; splitting >65536 ticks into DIV x PR
         * adds at most 1/65536 relative. The search over N only improves on
         * this, so every plan must meet it. */
        uint32_t ticks = (uint32_t)(p.tmr_div + 1u) * (uint32_t)(p.tmr_pr + 1u);
        /* The DIV x PR split rounds to the NEAREST product: for the chosen N,
         * |(DIV+1)(PR+1) - nearest tick count| <= (DIV+1)/2. A floor split
         * still passes the looser bound below (its error stays under
         * 1/65536), so this is the check that pins the rounding. */
        {
            uint64_t den = (uint64_t)req_mhz * p.samples;
            uint64_t want = ((uint64_t)TMR_CLK * 1000u + den / 2u) / den;
            uint64_t d1 = (uint64_t)p.tmr_div + 1u;
            uint64_t diff = (ticks > want) ? ticks - want : want - ticks;
            if (diff > d1 / 2u) {
                bad++;
                if (bad < 5) printf("  split not nearest at %u dHz: DIV+1 %u, product %u, want %u\n",
                                    (unsigned)dhz, (unsigned)d1, (unsigned)ticks, (unsigned)want);
            }
        }
        if (rel > 0.5 / ticks + 1.0 / 65536.0) {
            bad++;
            printf("  bound broken at %u dHz: %.1f ppm, ticks %u\n", (unsigned)dhz, rel * 1e6,
                   (unsigned)ticks);
        }
        if (rel > worst) { worst = rel; worst_dhz = dhz; }
    }
    CHECK(bad == 0, "%d plans broke an invariant", bad);
    /* Single-cycle buffers at the 1 MS/s cap leave ~240 ticks per sample at
     * 25 kHz, so the coarsest resolution is near the top of the range. */
    CHECK(worst < 500e-6, "worst relative error %.3g at %u dHz", worst, (unsigned)worst_dhz);
    printf("  worst relative error %.2f ppm at %u.%u Hz\n", worst * 1e6,
           (unsigned)(worst_dhz / 10u), (unsigned)(worst_dhz % 10u));
}

static void test_plan_prefers_most_samples(void)
{
    printf("[plan] most samples within tolerance (brute force)\n");
    const uint32_t reqs[] = { 1000000u, 440000u, 50000u, 12345600u, 7000000u, 3000u };
    for (unsigned k = 0; k < sizeof reqs / sizeof reqs[0]; k++) {
        siggen_plan_t p;
        CHECK(siggen_plan_compute(TMR_CLK, reqs[k], &p), "plan %u", (unsigned)reqs[k]);
        double f_req = reqs[k] / 1000.0;
        double got = fabs(regs_hz(TMR_CLK, p.tmr_div, p.tmr_pr, p.samples) - f_req) / f_req;
        /* If the chosen plan is within tolerance, no larger N may also be
         * within tolerance at a simple nearest-tick split. */
        if (got <= SIGGEN_PLAN_TOL_PPM * 1e-6) {
            for (uint32_t n = p.samples + 1u; n <= SIGGEN_MAX_SAMPLES; n++) {
                if (f_req * n > SIGGEN_MAX_SAMPLE_RATE) break;
                double t = (double)TMR_CLK / (f_req * n);
                double tr = floor(t + 0.5);
                if (tr < 1.0 || tr > 65536.0 * 65536.0) continue;
                if (tr > 65536.0) continue;            /* split rounding: skip */
                double e = fabs((double)TMR_CLK / (tr * n) - f_req) / f_req;
                CHECK(e > SIGGEN_PLAN_TOL_PPM * 1e-6,
                      "%u mHz: N=%u also meets tolerance but N=%u was chosen",
                      (unsigned)reqs[k], (unsigned)n, (unsigned)p.samples);
            }
        }
    }
}

static void test_plan_rejects(void)
{
    printf("[plan] rejects\n");
    siggen_plan_t p;
    memset(&p, 0xA5, sizeof p);
    siggen_plan_t before = p;
    CHECK(!siggen_plan_compute(TMR_CLK, 0u, &p), "0 Hz must not plan");
    CHECK(!siggen_plan_compute(0u, 1000000u, &p), "no clock must not plan");
    CHECK(!siggen_plan_compute(TMR_CLK, 1000000000u, &p), "1 MHz must not plan (N < 16)");
    CHECK(memcmp(&p, &before, sizeof p) == 0, "a refused plan must leave *out untouched");
}

static void test_freq_digit_step(void)
{
    printf("[plan] digit-wise frequency entry\n");
    CHECK(siggen_freq_step_digit(10000u, 3, +1) == 20000u, "1 kHz digit +1");
    CHECK(siggen_freq_step_digit(10000u, -1, -1) == 9999u, "0.1 Hz digit -1 borrows");
    CHECK(siggen_freq_step_digit(99u, -1, +1) == 100u, "9.9 + 0.1 carries to 10.0");
    CHECK(siggen_freq_step_digit(250000u, 4, +1) == 250000u, "saturates at 25 kHz");
    CHECK(siggen_freq_step_digit(150000u, 4, +1) == 250000u, "15k + 10k clamps to 25k");
    CHECK(siggen_freq_step_digit(1u, -1, -1) == 1u, "saturates at 0.1 Hz");
    CHECK(siggen_freq_step_digit(1000u, 3, -1) == 1u, "100 Hz - 1 kHz clamps to 0.1 Hz");
    CHECK(siggen_freq_step_digit(12345u, 1, +3) == 12645u, "multi-step delta");
}

static void test_format(void)
{
    printf("[plan] formatting\n");
    char b[24];
    CHECK(siggen_format_mhz(b, sizeof b, 1000000u) > 0 && strcmp(b, "1000.000") == 0, "%s", b);
    CHECK(siggen_format_mhz(b, sizeof b, 100u) > 0 && strcmp(b, "0.100") == 0, "%s", b);
    CHECK(siggen_format_mhz(b, sizeof b, 25000000u) > 0 && strcmp(b, "25000.000") == 0, "%s", b);
    CHECK(siggen_format_mhz(b, 5, 25000000u) == 0, "too-small buffer refused");
    CHECK(siggen_format_freq_short(b, sizeof b, 1000000u) > 0 && strcmp(b, "1.000kHz") == 0, "%s", b);
    CHECK(siggen_format_freq_short(b, sizeof b, 25000000u) > 0 && strcmp(b, "25.00kHz") == 0, "%s", b);
    CHECK(siggen_format_freq_short(b, sizeof b, 12345679u) > 0 && strcmp(b, "12.35kHz") == 0, "%s", b);
    CHECK(siggen_format_freq_short(b, sizeof b, 100000u) > 0 && strcmp(b, "100.0Hz") == 0, "%s", b);
    CHECK(siggen_format_freq_short(b, sizeof b, 100u) > 0 && strcmp(b, "0.100Hz") == 0, "%s", b);
}

/* ═══════════════════════════════════════════════════════════════════
 * Model + DAC refresh contract
 * ═══════════════════════════════════════════════════════════════════ */

static int distinct_codes(const uint16_t *b, uint16_t n)
{
    int count = 0;
    for (uint16_t i = 0; i < n; i++) {
        int seen = 0;
        for (uint16_t j = 0; j < i; j++) if (b[j] == b[i]) { seen = 1; break; }
        if (!seen) count++;
    }
    return count;
}

static void minmax(const uint16_t *b, uint16_t n, uint16_t *mn, uint16_t *mx)
{
    *mn = 4095; *mx = 0;
    for (uint16_t i = 0; i < n; i++) {
        if (b[i] < *mn) *mn = b[i];
        if (b[i] > *mx) *mx = b[i];
    }
}

static void test_init_never_starts(void)
{
    printf("[model] init never starts the output\n");
    fake_dac_reset();
    siggen_config_t c;
    memset(&c, 0, sizeof c);
    c.frequency_hz = 1000.0f; c.amplitude_vpp = 3.3f; c.duty_cycle_pct = 50;
    c.output_enabled = true;                      /* a caller asking for ON */
    siggen_init(&c);
    CHECK(fake_dac.starts == 0, "init started the DAC");
    CHECK(!siggen_get_config()->output_enabled, "init claims ON");
}

static void test_enable_programs_the_plan(void)
{
    printf("[model] OK on programs exactly the plan\n");
    init_like_main();
    CHECK(siggen_output_available(), "output must be available in this build");
    siggen_enable(true);
    const siggen_plan_t *p = siggen_get_plan();
    CHECK(fake_dac.starts == 1, "starts=%u", (unsigned)fake_dac.starts);
    CHECK(siggen_get_config()->output_enabled, "model must say ON");
    CHECK(fake_dac.samples == p->samples && fake_dac.tmr_div == p->tmr_div &&
          fake_dac.tmr_pr == p->tmr_pr, "driver got N/DIV/PR %u/%u/%u, plan %u/%u/%u",
          fake_dac.samples, fake_dac.tmr_div, fake_dac.tmr_pr,
          p->samples, p->tmr_div, p->tmr_pr);
    /* What the screen shows must be what the registers produce. */
    double f = regs_hz(fake_dac.tmr_clk_hz, fake_dac.tmr_div, fake_dac.tmr_pr, fake_dac.samples);
    CHECK(fabs(f * 1000.0 - siggen_actual_mhz()) <= 0.5, "shown %u mHz, registers %.3f mHz",
          (unsigned)siggen_actual_mhz(), f * 1000.0);
    CHECK(fabs(f - 1000.0) < 0.001, "1 kHz request produced %.6f Hz", f);

    /* One sine cycle, full scale: mid at 0, top at N/4, bottom at 3N/4. */
    uint16_t n = fake_dac.samples, mn, mx;
    minmax(fake_dac.snapshot, n, &mn, &mx);
    CHECK(mn <= 1 && mx >= 4094, "3.3 Vpp sine spans %u..%u, expected 0..4095", mn, mx);
    CHECK(abs((int)fake_dac.snapshot[0] - 2048) <= 2, "phase 0 code %u", fake_dac.snapshot[0]);
    CHECK(fake_dac.snapshot[n / 4] >= 4090, "quarter cycle code %u", fake_dac.snapshot[n / 4]);
    CHECK(fake_dac.snapshot[3 * n / 4] <= 5, "three-quarter code %u", fake_dac.snapshot[3 * n / 4]);
}

static void test_every_setter_refreshes_the_dac(void)
{
    printf("[model] every setter refreshes a running DAC\n");
    init_like_main();
    siggen_enable(true);
    uint32_t s;

    s = fake_dac.starts; siggen_cycle_waveform();                 /* -> Square */
    CHECK(fake_dac.starts == s + 1, "cycle_waveform did not refresh the DAC");
    CHECK(distinct_codes(fake_dac.snapshot, fake_dac.samples) == 2,
          "square buffer has %d distinct codes", distinct_codes(fake_dac.snapshot, fake_dac.samples));

    s = fake_dac.starts; siggen_set_duty_cycle(30);
    CHECK(fake_dac.starts == s + 1, "set_duty_cycle did not refresh");
    int high = 0;
    for (uint16_t i = 0; i < fake_dac.samples; i++) if (fake_dac.snapshot[i] > 2048) high++;
    CHECK(abs(high - (int)(fake_dac.samples * 3 / 10)) <= 1, "30 %% duty: %d of %u high",
          high, fake_dac.samples);

    s = fake_dac.starts; siggen_step_duty(+1);
    CHECK(fake_dac.starts == s + 1 && siggen_get_config()->duty_cycle_pct == 40, "step_duty");
    s = fake_dac.starts; siggen_duty_cycle_up();
    CHECK(fake_dac.starts == s + 1, "duty_cycle_up did not refresh");
    s = fake_dac.starts; siggen_step_waveform(-1);                /* -> Sine */
    CHECK(fake_dac.starts == s + 1 && siggen_get_config()->waveform == SIGGEN_SINE, "step_waveform");
    s = fake_dac.starts; siggen_set_waveform(SIGGEN_TRIANGLE);
    CHECK(fake_dac.starts == s + 1, "set_waveform did not refresh");

    s = fake_dac.starts; siggen_step_amplitude(-10);              /* 3.3 -> 2.3 V */
    CHECK(fake_dac.starts == s + 1, "step_amplitude did not refresh");
    CHECK(fabsf(siggen_get_config()->amplitude_vpp - 2.3f) < 1e-6f, "amp %f",
          (double)siggen_get_config()->amplitude_vpp);
    s = fake_dac.starts; siggen_amplitude_down();
    CHECK(fake_dac.starts == s + 1 && fabsf(siggen_get_config()->amplitude_vpp - 2.0f) < 1e-6f,
          "amplitude_down");
    s = fake_dac.starts; siggen_amplitude_up();
    CHECK(fake_dac.starts == s + 1 && fabsf(siggen_get_config()->amplitude_vpp - 3.3f) < 1e-6f,
          "amplitude_up");
    s = fake_dac.starts; siggen_step_offset(+2);
    CHECK(fake_dac.starts == s + 1 && fabsf(siggen_get_config()->offset_v - 0.1f) < 1e-6f,
          "step_offset");

    s = fake_dac.starts; siggen_set_frequency(25000.0f);
    CHECK(fake_dac.starts == s + 1 && fake_dac.samples == 40, "set_frequency 25k: N=%u",
          fake_dac.samples);
    s = fake_dac.starts; siggen_step_freq_digit(4, -2);           /* 25k -> 5k */
    CHECK(fake_dac.starts == s + 1, "step_freq_digit did not refresh");
    double f = regs_hz(fake_dac.tmr_clk_hz, fake_dac.tmr_div, fake_dac.tmr_pr, fake_dac.samples);
    CHECK(fabs(f - 5000.0) < 0.05, "5 kHz request produced %.4f Hz", f);
}

static void test_output_off_and_external_stop(void)
{
    printf("[model] OFF really stops, and a foreign stop is reported\n");
    init_like_main();
    siggen_enable(true);
    uint32_t st = fake_dac.stops;
    siggen_enable(false);
    CHECK(fake_dac.stops == st + 1, "OFF did not stop the DAC");
    CHECK(!siggen_get_config()->output_enabled, "model still says ON");

    /* Setters with the output off must not start it. */
    uint32_t starts = fake_dac.starts;
    siggen_cycle_waveform();
    siggen_set_frequency(123.4f);
    CHECK(fake_dac.starts == starts, "a setter started a stopped output");

    siggen_enable(true);
    fake_dac_external_stop();          /* fpga.c's scope/meter entry, some builds */
    CHECK(!siggen_get_config()->output_enabled, "model hides a stop made elsewhere");

    /* ...and a later parameter change must not quietly switch it back on. */
    starts = fake_dac.starts;
    siggen_set_frequency(2000.0f);
    siggen_cycle_waveform();
    CHECK(fake_dac.starts == starts, "a setter restarted an output stopped elsewhere");
    CHECK(!siggen_get_config()->output_enabled, "model claims ON after a foreign stop");

    /* OK still turns it back on. */
    siggen_enable(true);
    CHECK(fake_dac.starts == starts + 1 && siggen_get_config()->output_enabled,
          "OK after a foreign stop must restart");
}

static void test_amplitude_offset_codes_and_clip(void)
{
    printf("[model] amplitude/offset -> DAC codes, clip flag\n");
    init_like_main();
    siggen_set_amplitude(1.0f);
    siggen_enable(true);
    uint16_t mn, mx;
    minmax(fake_dac.snapshot, fake_dac.samples, &mn, &mx);
    /* 1.65 V +- 0.5 V -> 1.15..2.15 V -> codes 1427..2668 (nominal 3.3 V ref). */
    CHECK(abs((int)mn - 1427) <= 2 && abs((int)mx - 2668) <= 2, "1 Vpp spans %u..%u", mn, mx);
    CHECK(!siggen_is_clipped(), "1 Vpp centred must not clip");

    siggen_set_offset(1.0f);
    minmax(fake_dac.snapshot, fake_dac.samples, &mn, &mx);
    CHECK(abs((int)(mn + mx) / 2 - 3288) <= 3, "centre code %d, expected ~3288 (2.65 V)",
          (int)(mn + mx) / 2);

    siggen_set_offset(1.15f);                     /* top exactly at 3.3 V */
    CHECK(!siggen_is_clipped(), "top at full scale is not clipping");
    siggen_set_offset(1.2f);
    CHECK(siggen_is_clipped(), "top past full scale must be flagged");
    minmax(fake_dac.snapshot, fake_dac.samples, &mn, &mx);
    CHECK(mx == 4095, "clipped samples saturate at 4095, got %u", mx);

    siggen_set_offset(0.0f);
    siggen_set_amplitude(3.3f);
    CHECK(!siggen_is_clipped(), "3.3 Vpp centred is full scale, not clipping");
    siggen_step_offset(+1);
    CHECK(siggen_is_clipped(), "3.3 Vpp + 0.05 V offset must clip");

    /* The bottom edge, mirror of the top one. */
    siggen_set_offset(-1.0f);
    CHECK(siggen_is_clipped(), "3.3 Vpp at -1.0 V offset goes below 0 V and must clip");
    minmax(fake_dac.snapshot, fake_dac.samples, &mn, &mx);
    CHECK(mn == 0, "clipped samples saturate at 0, got %u", mn);
    siggen_set_amplitude(1.0f);
    siggen_set_offset(-1.15f);                    /* bottom exactly at 0 V */
    CHECK(!siggen_is_clipped(), "bottom at 0 V is not clipping");
    siggen_set_offset(-1.2f);
    CHECK(siggen_is_clipped(), "bottom past 0 V must be flagged");
}

static void test_init_stops_a_running_output(void)
{
    printf("[model] re-init stops a running output\n");
    init_like_main();
    siggen_enable(true);
    CHECK(dac_output_is_running(), "precondition: DAC running");
    /* No fake_dac_reset() here: it would clear the running flag and the
     * counters, and hide exactly the stop this checks. */
    uint32_t st = fake_dac.stops, starts = fake_dac.starts;
    siggen_config_t c;
    memset(&c, 0, sizeof c);
    c.frequency_hz = 1000.0f; c.amplitude_vpp = 3.3f; c.duty_cycle_pct = 50;
    c.output_enabled = true;
    siggen_init(&c);
    CHECK(fake_dac.stops == st + 1, "init left the DAC running (stops %u -> %u)",
          (unsigned)st, (unsigned)fake_dac.stops);
    CHECK(!dac_output_is_running(), "driver still running after init");
    CHECK(fake_dac.starts == starts && !siggen_get_config()->output_enabled, "init restarted it");
}

static void test_rectified_use_full_swing(void)
{
    printf("[model] rectified sines span the full amplitude\n");
    init_like_main();
    siggen_enable(true);
    uint16_t mn, mx;
    siggen_set_waveform(SIGGEN_FULLRECT_SINE);
    minmax(fake_dac.snapshot, fake_dac.samples, &mn, &mx);
    CHECK(mn <= 2 && mx >= 4093, "full-wave rectified spans %u..%u", mn, mx);
    siggen_set_waveform(SIGGEN_HALFRECT_SINE);
    minmax(fake_dac.snapshot, fake_dac.samples, &mn, &mx);
    CHECK(mn <= 2 && mx >= 4093, "half-wave rectified spans %u..%u", mn, mx);
}

static void test_summary(void)
{
    printf("[model] info-bar summary uses the actual frequency\n");
    init_like_main();
    char b[40];
    CHECK(siggen_format_summary(b, sizeof b) > 0 && strcmp(b, "Sine 1.000kHz ~3.30Vpp OFF") == 0,
          "\"%s\"", b);
    siggen_enable(true);
    siggen_set_waveform(SIGGEN_SQUARE);
    CHECK(siggen_format_summary(b, sizeof b) > 0 && strcmp(b, "Square 1.000kHz ~3.30Vpp ON") == 0,
          "\"%s\"", b);
}

/* The info bar repaints only when main.c's info_bar_epoch() moves, so the
 * epoch must move whenever the summary text does -- including a stop made
 * elsewhere -- or the bar shows a stale ON/OFF or frequency. */
static void test_summary_epoch(void)
{
    printf("[model] summary epoch moves with every summary change\n");
    init_like_main();
    uint32_t e = siggen_summary_epoch();
    CHECK(siggen_summary_epoch() == e, "epoch not stable without a change");
    siggen_set_offset(0.5f);                       /* not in the summary */
    CHECK(siggen_summary_epoch() == e, "offset is not printed, epoch moved");

    siggen_enable(true);
    uint32_t e_on = siggen_summary_epoch();
    CHECK(e_on != e, "OFF -> ON did not move the epoch");
    fake_dac_external_stop();
    CHECK(siggen_summary_epoch() == e, "a stop made elsewhere must read as OFF again");
    siggen_enable(true);
    siggen_enable(false);
    CHECK(siggen_summary_epoch() == e, "ON -> OFF must return to the OFF epoch");

    siggen_set_waveform(SIGGEN_SQUARE);
    CHECK(siggen_summary_epoch() != e, "waveform change did not move the epoch");
    siggen_set_waveform(SIGGEN_SINE);
    siggen_step_freq_digit(-1, +1);                /* 1000.0 -> 1000.1 Hz */
    CHECK(siggen_summary_epoch() != e, "frequency change did not move the epoch");
    siggen_step_freq_digit(-1, -1);
    siggen_step_amplitude(-1);                     /* 3.30 -> 3.20 V */
    CHECK(siggen_summary_epoch() != e, "amplitude change did not move the epoch");

    /* Sweep: any two states whose summaries differ have different epochs. */
    enum { MAXS = 512 };
    static char text[MAXS][SIGGEN_SUMMARY_MAX];
    static uint32_t ep[MAXS];
    int n = 0, clash = 0;
    static const uint32_t dhz[] = { 1u, 7u, 99u, 1000u, 4321u, 10000u, 99999u, 100000u, 250000u };
    for (int w = 0; w < SIGGEN_WAVEFORM_COUNT; w++) {
        for (unsigned k = 0; k < sizeof dhz / sizeof dhz[0]; k++) {
            for (int a = 0; a < 3; a++) {
                for (int on = 0; on < 2 && n < MAXS; on++) {
                    init_like_main();
                    siggen_set_waveform((siggen_waveform_t)w);
                    siggen_set_freq_dhz(dhz[k]);
                    siggen_step_amplitude(-a * 7);
                    siggen_enable(on != 0);
                    siggen_format_summary(text[n], SIGGEN_SUMMARY_MAX);
                    ep[n] = siggen_summary_epoch();
                    for (int j = 0; j < n; j++)
                        if (ep[j] == ep[n] && strcmp(text[j], text[n]) != 0) clash++;
                    n++;
                }
            }
        }
    }
    CHECK(clash == 0, "%d pairs of different summaries share an epoch", clash);
}

/* The OUTPUT note: where the signal goes when ON, the idle DC level when OFF. */
static void test_output_note(void)
{
    printf("[form] output note says OFF is not 0 V\n");
    init_like_main();
    CHECK(strstr(siggen_ui_output_note(), "idles") != NULL, "OFF note: %s", siggen_ui_output_note());
    siggen_ui_toggle_output();
    CHECK(strstr(siggen_ui_output_note(), "DAC2/PA5") != NULL, "ON note: %s", siggen_ui_output_note());
    fake_dac_external_stop();
    CHECK(strstr(siggen_ui_output_note(), "idles") != NULL, "note after a foreign stop: %s",
          siggen_ui_output_note());
}

/* Every string this leaf puts on screen fits where it is drawn, and every
 * summary fits SIGGEN_SUMMARY_MAX. */
static void test_text_fits(void)
{
    printf("[ui] strings fit the screen and the summary buffer\n");
    unsigned max_px = 0;
    int too_long = 0;
    static const uint32_t dhz[] = { 1u, 9999u, 10000u, 99999u, 100000u, 249999u, 250000u };
    for (int w = 0; w < SIGGEN_WAVEFORM_COUNT; w++) {
        for (unsigned k = 0; k < sizeof dhz / sizeof dhz[0]; k++) {
            for (int on = 0; on < 2; on++) {
                init_like_main();
                siggen_set_waveform((siggen_waveform_t)w);
                siggen_set_freq_dhz(dhz[k]);
                siggen_enable(on != 0);
                char big[64];
                int n = siggen_format_summary(big, (int)sizeof big);
                if (n <= 0 || n >= SIGGEN_SUMMARY_MAX) too_long++;
                unsigned px = font_px(big, &font_small);
                if (px > max_px) max_px = px;
            }
        }
    }
    CHECK(too_long == 0, "%d summaries do not fit SIGGEN_SUMMARY_MAX", too_long);
    /* Drawn at x = 4 in the info bar: 316 px available. */
    CHECK(max_px <= 316u, "widest summary %u px", max_px);
    printf("  widest summary %u px in font_small\n", max_px);

    /* Output note at x = 170: 150 px. */
    init_like_main();
    unsigned off_px = font_px(siggen_ui_output_note(), &font_small);
    siggen_enable(true);
    unsigned on_px = font_px(siggen_ui_output_note(), &font_small);
    CHECK(off_px <= 150u && on_px <= 150u, "output note %u / %u px", off_px, on_px);

    /* Hints at x = 4: SIGGEN_HINT_MAX_PX, on every row. */
    unsigned hint_max = 0;
    siggen_set_waveform(SIGGEN_SQUARE);            /* exposes the Duty row */
    for (int r = 0; r < SIGGEN_ROW_COUNT; r++) {
        unsigned px = font_px(siggen_ui_hint(), &font_small);
        if (px > hint_max) hint_max = px;
        siggen_ui_row_step(+1);
    }
    CHECK(hint_max <= SIGGEN_HINT_MAX_PX, "widest hint %u px", hint_max);
    printf("  widest hint %u px, output note %u/%u px (OFF/ON)\n", hint_max, off_px, on_px);
}

/* ═══════════════════════════════════════════════════════════════════
 * Persistence packing
 * ═══════════════════════════════════════════════════════════════════ */

typedef struct { uint8_t w; float f, a, o; } image_t;

static image_t get_image(void)
{
    image_t im;
    memset(&im, 0, sizeof im);
    siggen_persist_get(&im.w, &im.f, &im.a, &im.o);
    return im;
}

static int same_image(image_t x, image_t y)
{
    return x.w == y.w && memcmp(&x.f, &y.f, sizeof x.f) == 0 &&
           memcmp(&x.a, &y.a, sizeof x.a) == 0 && memcmp(&x.o, &y.o, sizeof x.o) == 0;
}

static void test_default_image_matches_config_defaults(void)
{
    printf("[persist] boot state packs to config.c's default image\n");
    /* If these differ, an untouched device writes a record on its first key
     * press after every defaulted boot. */
    init_like_main();
    device_config_t d;
    config_init_defaults(&d);
    image_t im = get_image();
    CHECK(im.w == d.siggen_waveform, "packed wave/duty 0x%02X, default 0x%02X", im.w, d.siggen_waveform);
    CHECK(memcmp(&im.f, &d.siggen_frequency, sizeof im.f) == 0, "frequency differs");
    CHECK(memcmp(&im.a, &d.siggen_amplitude, sizeof im.a) == 0, "amplitude differs");
    CHECK(memcmp(&im.o, &d.siggen_offset, sizeof im.o) == 0, "offset differs");
}

static void test_roundtrip_nondefault(void)
{
    printf("[persist] non-default round trip is bit-exact\n");
    init_like_main();
    siggen_set_waveform(SIGGEN_SQUARE);
    siggen_set_duty_cycle(30);
    siggen_set_freq_dhz(123456u);
    siggen_set_amplitude(1.2f);
    siggen_set_offset(-0.35f);
    image_t a = get_image();

    init_like_main();                               /* "power cycle" */
    siggen_persist_set(a.w, a.f, a.a, a.o);
    image_t b = get_image();
    CHECK(same_image(a, b), "image changed across set/get");
    const siggen_config_t *c = siggen_get_config();
    CHECK(c->waveform == SIGGEN_SQUARE && c->duty_cycle_pct == 30, "wave/duty not restored");
    CHECK(siggen_get_freq_dhz() == 123456u, "frequency %u dHz", (unsigned)siggen_get_freq_dhz());

    /* Sweep: get(set(x)) == x for on-grid values of every field. */
    int bad = 0;
    for (int w = 0; w < SIGGEN_WAVEFORM_COUNT; w++) {
        for (int duty = 10; duty <= 90; duty += 20) {
            for (uint32_t dhz = 1; dhz <= 250000u; dhz = dhz * 3u + 7u) {
                init_like_main();
                siggen_set_waveform((siggen_waveform_t)w);
                siggen_set_duty_cycle((uint8_t)duty);
                siggen_set_freq_dhz(dhz);
                siggen_step_amplitude(-(int)(dhz % 33u));
                siggen_step_offset((int)(dhz % 67u) - 33);
                image_t x = get_image();
                init_like_main();
                siggen_persist_set(x.w, x.f, x.a, x.o);
                if (!same_image(x, get_image())) bad++;
            }
        }
    }
    CHECK(bad == 0, "%d images not reproduced bit-exact", bad);
}

static void test_garbage_falls_back(void)
{
    printf("[persist] out-of-range and non-finite fields fall back to defaults\n");
    init_like_main();
    siggen_persist_set(0x7F /* duty nibble 7, wave 15 */, NAN, -1.0f, 5.0f);
    const siggen_config_t *c = siggen_get_config();
    CHECK(c->waveform == SIGGEN_SINE, "wave nibble 15 must fall back to Sine");
    CHECK(c->duty_cycle_pct == 50, "duty nibble 7 must fall back to 50 %%");
    CHECK(siggen_get_freq_dhz() == 10000u, "NaN frequency must fall back to 1 kHz");
    CHECK(c->amplitude_vpp == 3.3f, "negative amplitude must fall back to 3.3 V");
    CHECK(c->offset_v == 0.0f, "offset 5 V must fall back to 0");
    siggen_persist_set(0x00, 30000.0f, 3.4f, -1.7f);
    CHECK(siggen_get_freq_dhz() == 10000u, "30 kHz must fall back to 1 kHz");
    CHECK(siggen_get_config()->amplitude_vpp == 3.3f, "3.4 V must fall back");
    CHECK(siggen_get_config()->offset_v == 0.0f, "-1.7 V must fall back");

    /* NaN in the volts fields (an erased or torn float reads as NaN). Start
     * from non-default values so "kept the old value" cannot pass either. */
    siggen_set_amplitude(1.0f);
    siggen_set_offset(0.5f);
    siggen_persist_set(0x00, 1000.0f, NAN, NAN);
    c = siggen_get_config();
    CHECK(c->amplitude_vpp == 3.3f, "NaN amplitude must fall back to 3.3 V, got %g",
          (double)c->amplitude_vpp);
    CHECK(c->offset_v == 0.0f, "NaN offset must fall back to 0 V, got %g", (double)c->offset_v);
    siggen_set_amplitude(1.0f);
    siggen_set_offset(0.5f);
    siggen_persist_set(0x00, 1000.0f, -NAN, INFINITY);
    c = siggen_get_config();
    CHECK(c->amplitude_vpp == 3.3f && c->offset_v == 0.0f, "-NaN / +inf must fall back too");
}

static void test_persist_never_switches_output(void)
{
    printf("[persist] applying a record never switches the output\n");
    init_like_main();
    siggen_persist_set(0x01, 2000.0f, 1.0f, 0.0f);
    CHECK(fake_dac.starts == 0 && !siggen_get_config()->output_enabled,
          "apply started the output");
    siggen_enable(true);
    uint32_t s = fake_dac.starts;
    siggen_persist_set(0x00, 3000.0f, 1.0f, 0.0f);
    CHECK(siggen_get_config()->output_enabled, "apply stopped a running output");
    CHECK(fake_dac.starts == s + 1, "apply did not refresh a running output");
}

/* ═══════════════════════════════════════════════════════════════════
 * Form model (the API the key binding calls)
 * ═══════════════════════════════════════════════════════════════════ */

static void test_form_rows_and_duty(void)
{
    printf("[form] rows, duty row only with a duty cycle\n");
    init_like_main();
    while (siggen_ui_row() != SIGGEN_ROW_WAVE) siggen_ui_row_step(+1);
    siggen_row_t seen[8];
    for (int i = 0; i < 5; i++) { seen[i] = siggen_ui_row(); siggen_ui_row_step(+1); }
    CHECK(seen[0] == SIGGEN_ROW_WAVE && seen[3] == SIGGEN_ROW_OFFSET && seen[4] == SIGGEN_ROW_WAVE,
          "sine must cycle through 4 rows, not Duty");

    while (siggen_ui_row() != SIGGEN_ROW_WAVE) siggen_ui_row_step(+1);
    siggen_ui_adjust(+1);                                 /* Wave row: -> Square */
    CHECK(siggen_get_config()->waveform == SIGGEN_SQUARE, "adjust on Wave row");
    siggen_ui_row_step(-1);
    CHECK(siggen_ui_row() == SIGGEN_ROW_DUTY, "square must expose the Duty row");
    siggen_ui_adjust(-1);
    CHECK(siggen_get_config()->duty_cycle_pct == 40, "adjust on Duty row");

    /* Waveform changes under the cursor: the Duty row must not linger. */
    siggen_set_waveform(SIGGEN_SINE);
    CHECK(siggen_ui_row() != SIGGEN_ROW_DUTY, "focus left on a Duty row that no longer exists");
}

static void test_form_digit_edit(void)
{
    printf("[form] digit-wise frequency edit\n");
    init_like_main();
    while (siggen_ui_row() != SIGGEN_ROW_FREQ) siggen_ui_row_step(+1);
    CHECK(siggen_ui_digit() == 3, "default digit is 1 kHz");
    siggen_ui_adjust(+1);
    CHECK(siggen_get_freq_dhz() == 20000u, "2 kHz after +1 on the kHz digit");
    siggen_ui_digit_step(+1);                              /* -> 100 Hz digit */
    siggen_ui_adjust(+3);
    CHECK(siggen_get_freq_dhz() == 23000u, "2.3 kHz, got %u dHz", (unsigned)siggen_get_freq_dhz());
    for (int i = 0; i < 4; i++) siggen_ui_digit_step(+1);  /* 100 Hz -> ... -> wraps */
    CHECK(siggen_ui_digit() == 4, "digit cursor wraps from 0.1 Hz to 10 kHz, at %d",
          siggen_ui_digit());
    uint32_t e0 = siggen_ui_view_epoch();
    siggen_ui_digit_step(+1);
    CHECK(siggen_ui_view_epoch() != e0, "view epoch must move with the digit cursor");
}

static void test_form_presets_and_toggle(void)
{
    printf("[form] PRM presets, OK toggle\n");
    init_like_main();
    siggen_ui_freq_preset_next();
    CHECK(siggen_get_freq_dhz() == 100000u, "1 kHz -> 10 kHz");
    siggen_ui_freq_preset_next();
    CHECK(siggen_get_freq_dhz() == 250000u, "10 kHz -> 25 kHz");
    siggen_ui_freq_preset_next();
    CHECK(siggen_get_freq_dhz() == 10u, "25 kHz -> 1 Hz");
    siggen_ui_toggle_output();
    CHECK(siggen_get_config()->output_enabled && fake_dac.starts == 1, "OK must start the DAC");
    siggen_ui_toggle_output();
    CHECK(!siggen_get_config()->output_enabled && fake_dac.stops >= 1, "OK must stop the DAC");
}

/* ═══════════════════════════════════════════════════════════════════
 * Key map (siggen_key_plan / siggen_ui_key) and its hint
 * ═══════════════════════════════════════════════════════════════════ */

typedef siggen_key_plan_t (*plan_fn_t)(button_id_t, siggen_row_t, uint8_t);

static const button_id_t ALL_KEYS[] = {
    BTN_CH1, BTN_CH2, BTN_MOVE, BTN_SELECT, BTN_TRIGGER, BTN_PRM, BTN_AUTO, BTN_SAVE,
    BTN_MENU, BTN_UP, BTN_DOWN, BTN_LEFT, BTN_RIGHT, BTN_OK, BTN_POWER,
};
#define N_KEYS (sizeof ALL_KEYS / sizeof ALL_KEYS[0])

static int acts(siggen_key_plan_t p)
{
    return p.what != SIGGEN_DO_NONE && p.what != SIGGEN_DO_REFUSE;
}

/*
 * The checker, parameterised so the negative controls below can feed it a
 * broken map or a broken hint and watch it object. Returns the number of
 * problems found (0 = the map and the hint agree), printing each when `loud`.
 *   1. Every "KEY:" token of a row's hint names a key that acts on that row.
 *   2. L/R, UP/DN and OK are named on every row; SEL is named exactly where
 *      it acts.
 *   3. LEFT/RIGHT (the value keys) accelerate only on Freq, Ampl and Offset;
 *      the other keys never scale with the hold.
 *   4. A refusal always carries a popup that fits the popup box.
 */
static int check_map(plan_fn_t fn, const char *(*hint)(siggen_row_t), int loud)
{
    int bad = 0;
#define BAD(...) do { bad++; if (loud) { printf("  map: "); printf(__VA_ARGS__); printf("\n"); } } while (0)
    for (int r = 0; r < SIGGEN_ROW_COUNT; r++) {
        const siggen_row_t row = (siggen_row_t)r;
        const char *h = hint(row);
        static const struct { const char *tok; button_id_t a, b; } toks[] = {
            { "L/R:", BTN_LEFT, BTN_RIGHT }, { "UP/DN:", BTN_UP, BTN_DOWN },
            { "SEL:", BTN_SELECT, BTN_SELECT }, { "OK:", BTN_OK, BTN_OK },
            { "PRM:", BTN_PRM, BTN_PRM }, { "MENU:", BTN_MENU, BTN_MENU },
            { "TRIG:", BTN_TRIGGER, BTN_TRIGGER }, { "MOVE:", BTN_MOVE, BTN_MOVE },
            { "AUTO:", BTN_AUTO, BTN_AUTO }, { "SAVE:", BTN_SAVE, BTN_SAVE },
            { "CH1:", BTN_CH1, BTN_CH1 }, { "CH2:", BTN_CH2, BTN_CH2 },
        };
        for (unsigned t = 0; t < sizeof toks / sizeof toks[0]; t++) {
            const int named = strstr(h, toks[t].tok) != NULL;
            const int act = acts(fn(toks[t].a, row, 1)) && acts(fn(toks[t].b, row, 1));
            if (named && !act)
                BAD("row %d: hint names %s but the map refuses it (\"%s\")", r, toks[t].tok, h);
        }
        if (!strstr(h, "L/R:") || !strstr(h, "UP/DN:") || !strstr(h, "OK:"))
            BAD("row %d: hint must name L/R, UP/DN and OK (\"%s\")", r, h);
        if (acts(fn(BTN_SELECT, row, 1)) != (strstr(h, "SEL:") != NULL))
            BAD("row %d: SEL named %d, acts %d", r, strstr(h, "SEL:") != NULL,
                acts(fn(BTN_SELECT, row, 1)));
        /* A hint token every unknown "XX:" would slip past the table above:
         * count colons and tokens. */
        int colons = 0, known = 0;
        for (const char *c = h; *c; c++) if (*c == ':') colons++;
        for (unsigned t = 0; t < sizeof toks / sizeof toks[0]; t++)
            if (strstr(h, toks[t].tok)) known++;
        if (colons != known) BAD("row %d: hint has a key token the checker does not know (\"%s\")", r, h);

        static const uint8_t accels[] = { 0, 1, 2, 5, 10 };
        for (unsigned a = 0; a < sizeof accels; a++) {
            const int k = accels[a] ? accels[a] : 1;
            for (unsigned i = 0; i < N_KEYS; i++) {
                siggen_key_plan_t p = fn(ALL_KEYS[i], row, accels[a]);
                siggen_key_plan_t p1 = fn(ALL_KEYS[i], row, 1);
                const int value = (ALL_KEYS[i] == BTN_LEFT || ALL_KEYS[i] == BTN_RIGHT);
                if (value) {
                    const int dir = (ALL_KEYS[i] == BTN_RIGHT) ? 1 : -1;
                    const int want = siggen_row_accelerates(row) ? dir * k : dir;
                    if (p.what != SIGGEN_DO_ADJUST || p.delta != want)
                        BAD("row %d accel %d key %d: what %u delta %d, want ADJUST %d", r,
                            accels[a], (int)ALL_KEYS[i], p.what, p.delta, want);
                } else if (p.what != p1.what || p.delta != p1.delta) {
                    BAD("row %d key %d scales with the hold", r, (int)ALL_KEYS[i]);
                }
                if (p.what == SIGGEN_DO_REFUSE &&
                    (p.why == NULL || p.why[0] == '\0' || font_px(p.why, &font_medium) > 192u))
                    BAD("row %d key %d: refusal without a popup that fits", r, (int)ALL_KEYS[i]);
            }
        }
    }
#undef BAD
    return bad;
}

static const char *real_hint(siggen_row_t row)
{
    siggen_set_waveform(SIGGEN_SQUARE);            /* every row exists */
    for (int i = 0; i < SIGGEN_ROW_COUNT && siggen_ui_row() != row; i++) siggen_ui_row_step(+1);
    return siggen_ui_hint();
}

/* Negative controls: each must make the checker object. */
static siggen_key_plan_t broken_accel_wave(button_id_t b, siggen_row_t row, uint8_t accel)
{
    siggen_key_plan_t p = siggen_key_plan(b, row, accel);
    if (row == SIGGEN_ROW_WAVE && p.what == SIGGEN_DO_ADJUST) p.delta = (int8_t)(p.delta * (accel ? accel : 1));
    return p;
}
static siggen_key_plan_t broken_no_accel(button_id_t b, siggen_row_t row, uint8_t accel)
{
    (void)accel;
    return siggen_key_plan(b, row, 1);
}
static siggen_key_plan_t broken_swapped(button_id_t b, siggen_row_t row, uint8_t accel)
{
    /* The reverse map (L/R field, UP/DN value; the binding's first version)
     * against this hint. */
    button_id_t m = b == BTN_UP ? BTN_LEFT : b == BTN_DOWN ? BTN_RIGHT :
                    b == BTN_LEFT ? BTN_DOWN : b == BTN_RIGHT ? BTN_UP : b;
    return siggen_key_plan(m, row, accel);
}
static siggen_key_plan_t broken_silent_refusal(button_id_t b, siggen_row_t row, uint8_t accel)
{
    siggen_key_plan_t p = siggen_key_plan(b, row, accel);
    if (b == BTN_MOVE) p.why = NULL;
    return p;
}
static const char *broken_hint_sel(siggen_row_t row)
{
    (void)row;
    return "UP/DN:Field  L/R:Wave  SEL:Next digit  OK:Output";   /* SEL on every row */
}
static const char *broken_hint_unknown(siggen_row_t row)
{
    (void)row;
    return "UP/DN:Field  L/R:Wave  HOLD:Fast  OK:Output";
}

static void test_key_map(void)
{
    printf("[keys] UP/DN field, L/R value (accelerated where it should), hint agrees\n");
    init_like_main();
    CHECK(check_map(siggen_key_plan, real_hint, 1) == 0, "the shipped map and hint disagree");

    init_like_main();
    CHECK(check_map(broken_accel_wave, real_hint, 0) > 0, "NEG: an accelerated Wave rung passed");
    CHECK(check_map(broken_no_accel, real_hint, 0) > 0, "NEG: a map without acceleration passed");
    CHECK(check_map(broken_swapped, real_hint, 0) > 0, "NEG: the swapped map passed");
    CHECK(check_map(broken_silent_refusal, real_hint, 0) > 0, "NEG: a silent refusal passed");
    CHECK(check_map(siggen_key_plan, broken_hint_sel, 0) > 0, "NEG: SEL named where it refuses passed");
    CHECK(check_map(siggen_key_plan, broken_hint_unknown, 0) > 0, "NEG: an unknown token passed");

    /* POWER is never the generator's: the general switch keeps it. */
    CHECK(siggen_key_plan(BTN_POWER, SIGGEN_ROW_FREQ, 1).what == SIGGEN_DO_NONE, "POWER taken");
    CHECK(siggen_key_plan(BTN_MENU, SIGGEN_ROW_AMPL, 1).what == SIGGEN_DO_MENU, "MENU");
    CHECK(siggen_key_plan(BTN_OK, SIGGEN_ROW_WAVE, 1).what == SIGGEN_DO_OUTPUT, "OK");
    CHECK(siggen_key_plan(BTN_PRM, SIGGEN_ROW_WAVE, 1).what == SIGGEN_DO_PRESET, "PRM");
}

/* siggen_ui_key() drives the model the way the input task does. */
static void test_ui_key_effects(void)
{
    printf("[keys] siggen_ui_key effects on the model and the DAC\n");
    const char *pop = "x";
    init_like_main();
    while (siggen_ui_row() != SIGGEN_ROW_FREQ) siggen_ui_row_step(+1);

    /* DOWN: next field, nothing else moves. */
    uint32_t f0 = siggen_get_freq_dhz();
    uint32_t e0 = siggen_ui_view_epoch();
    CHECK(siggen_ui_key(BTN_DOWN, 10, &pop) == SIGGEN_KEY_DRAW && pop == NULL, "DOWN draws");
    CHECK(siggen_ui_row() == SIGGEN_ROW_AMPL, "DOWN from Freq -> Ampl, at %d", siggen_ui_row());
    CHECK(siggen_get_freq_dhz() == f0, "DOWN changed the frequency");
    CHECK(siggen_ui_view_epoch() != e0, "a field move must move the view epoch");
    CHECK(siggen_ui_key(BTN_UP, 1, &pop) == SIGGEN_KEY_DRAW && siggen_ui_row() == SIGGEN_ROW_FREQ,
          "UP back to Freq");

    /* RIGHT on the kHz digit: x1 then held x5. */
    siggen_ui_key(BTN_RIGHT, 1, &pop);
    CHECK(siggen_get_freq_dhz() == 20000u, "RIGHT x1: 2 kHz, got %u dHz", (unsigned)siggen_get_freq_dhz());
    siggen_ui_key(BTN_RIGHT, 5, &pop);
    CHECK(siggen_get_freq_dhz() == 70000u, "RIGHT x5: 7 kHz, got %u dHz", (unsigned)siggen_get_freq_dhz());
    siggen_ui_key(BTN_RIGHT, 10, &pop);
    CHECK(siggen_get_freq_dhz() == 170000u, "RIGHT x10 carries: 17 kHz, got %u", (unsigned)siggen_get_freq_dhz());
    siggen_ui_key(BTN_RIGHT, 10, &pop);
    CHECK(siggen_get_freq_dhz() == 250000u, "saturates at 25 kHz, got %u", (unsigned)siggen_get_freq_dhz());
    siggen_ui_key(BTN_LEFT, 1, &pop);
    CHECK(siggen_get_freq_dhz() == 240000u, "LEFT x1: 24 kHz, got %u", (unsigned)siggen_get_freq_dhz());

    /* Ampl: -0.1 V x1, -0.5 V held x5. */
    siggen_ui_key(BTN_DOWN, 1, &pop);
    siggen_ui_key(BTN_LEFT, 1, &pop);
    CHECK(fabsf(siggen_get_config()->amplitude_vpp - 3.2f) < 1e-4f, "Ampl LEFT x1: %.3f",
          (double)siggen_get_config()->amplitude_vpp);
    siggen_ui_key(BTN_LEFT, 5, &pop);
    CHECK(fabsf(siggen_get_config()->amplitude_vpp - 2.7f) < 1e-4f, "Ampl LEFT x5: %.3f",
          (double)siggen_get_config()->amplitude_vpp);

    /* Offset: +0.05 V x1, +0.5 V held x10. */
    siggen_ui_key(BTN_DOWN, 1, &pop);
    CHECK(siggen_ui_row() == SIGGEN_ROW_OFFSET, "Offset row");
    siggen_ui_key(BTN_RIGHT, 1, &pop);
    siggen_ui_key(BTN_RIGHT, 10, &pop);
    CHECK(fabsf(siggen_get_config()->offset_v - 0.55f) < 1e-4f, "Offset +0.05 +0.5: %.3f",
          (double)siggen_get_config()->offset_v);

    /* Sine: no Duty row, DOWN wraps to Wave; a held RIGHT there moves one rung. */
    siggen_ui_key(BTN_DOWN, 1, &pop);
    CHECK(siggen_ui_row() == SIGGEN_ROW_WAVE, "sine: DOWN from Offset wraps to Wave");
    siggen_ui_key(BTN_RIGHT, 10, &pop);
    CHECK(siggen_get_config()->waveform == SIGGEN_SQUARE, "held RIGHT on Wave: one rung, got %d",
          (int)siggen_get_config()->waveform);
    siggen_ui_key(BTN_UP, 1, &pop);
    CHECK(siggen_ui_row() == SIGGEN_ROW_DUTY, "square: UP from Wave wraps to Duty");
    siggen_ui_key(BTN_RIGHT, 10, &pop);
    CHECK(siggen_get_config()->duty_cycle_pct == 60, "held RIGHT on Duty: one rung, got %u",
          (unsigned)siggen_get_config()->duty_cycle_pct);

    /* OK really starts and stops the DAC, with the parameters now set. */
    unsigned starts = fake_dac.starts;
    CHECK(siggen_ui_key(BTN_OK, 1, &pop) == SIGGEN_KEY_DRAW, "OK draws");
    CHECK(siggen_get_config()->output_enabled && fake_dac.starts == starts + 1, "OK must start the DAC");
    siggen_ui_key(BTN_RIGHT, 1, &pop);                  /* Duty 70 % while ON */
    CHECK(fake_dac.starts == starts + 2, "a change while ON must restart the DAC");
    siggen_ui_key(BTN_OK, 1, &pop);
    CHECK(!siggen_get_config()->output_enabled, "OK must stop the DAC");

    /* A refused key changes nothing and says why. */
    uint32_t e1 = siggen_ui_view_epoch(), s1 = siggen_summary_epoch();
    CHECK(siggen_ui_key(BTN_TRIGGER, 1, &pop) == SIGGEN_KEY_POPUP && pop && pop[0], "TRIGGER refuses");
    CHECK(siggen_ui_view_epoch() == e1 && siggen_summary_epoch() == s1, "a refusal changed something");
    CHECK(siggen_ui_key(BTN_SELECT, 1, &pop) == SIGGEN_KEY_POPUP && pop, "SEL off the Freq row refuses");
    CHECK(siggen_ui_key(BTN_MENU, 1, &pop) == SIGGEN_KEY_MENU, "MENU opens the menu");
    CHECK(siggen_ui_key(BTN_POWER, 1, &pop) == SIGGEN_KEY_NOT_MINE, "POWER is not the generator's");
}

static void test_form_hints(void)
{
    printf("[form] hint follows the focused field\n");
    init_like_main();
    while (siggen_ui_row() != SIGGEN_ROW_FREQ) siggen_ui_row_step(+1);
    CHECK(strstr(siggen_ui_hint(), "SEL:Next digit") != NULL, "freq hint: %s", siggen_ui_hint());
    siggen_ui_row_step(+1);
    CHECK(strstr(siggen_ui_hint(), "SEL:") == NULL, "ampl hint offers SEL: %s", siggen_ui_hint());
}

/* Body of the test, run once per font family (main below). */
static int test_body(void)
{
    printf("=== signal generator host tests (SIGGEN_OUTPUT_ENABLE=%d) ===\n", SIGGEN_OUTPUT_ENABLE);
    test_tmr_clock_rule();
    test_plan_exact_cases();
    test_plan_sweep_invariants();
    test_plan_prefers_most_samples();
    test_plan_rejects();
    test_freq_digit_step();
    test_format();
    test_init_never_starts();
    test_enable_programs_the_plan();
    test_every_setter_refreshes_the_dac();
    test_output_off_and_external_stop();
    test_amplitude_offset_codes_and_clip();
    test_init_stops_a_running_output();
    test_rectified_use_full_swing();
    test_summary();
    test_summary_epoch();
    test_output_note();
    test_text_fits();
    test_default_image_matches_config_defaults();
    test_roundtrip_nondefault();
    test_garbage_falls_back();
    test_persist_never_switches_output();
    test_form_rows_and_duty();
    test_form_digit_edit();
    test_form_presets_and_toggle();
    test_form_hints();
    test_key_map();
    test_ui_key_effects();
    printf("=== %d checks, %d failed ===\n", checks, tests_failed);
    return tests_failed ? 1 : 0;
}

int main(void)
{
    return font_test_each_family(test_body);
}
