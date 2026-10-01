/*
 * DDS signal generator model.
 *
 * Owns the generator's settings, turns them into a rate plan (siggen_plan.c)
 * and a one-cycle sample buffer, and hands both to the DAC driver
 * (dac_output.c: DAC channel 2 on PA5, TMR7 + DMA2 CH4). The screen reads
 * everything back from here, including the EXACT output frequency of the
 * programmed timer registers, never the requested one.
 *
 * WHY THIS WAS INERT IN THE SHIPPING IMAGE, AND WHY IT IS NOT ANY MORE
 * ---------------------------------------------------------------------
 * 664329d (2026-08-12) compiled siggen_enable() out of every
 * FPGA_WARM_HANDOFF_TEST build, which includes guest-coldtrace and
 * guest-coldtrace-crumbs. The stated reason was specific, not a measured wedge
 * or a DMA/timer conflict: the old driver used DAC channel 1 / PA4, which is
 * also the CH1 vertical-offset reference the scope needs, and its stop path
 * cleared D1EN, leaving PA4 high-impedance and capture dead for the rest of
 * the boot. The same commit compiled out fpga_enter_siggen_mode() because it
 * sends USART2 frames this build keeps silent.
 *
 * The bench has since shown that DAC1 never reached the GEN connector anyway:
 * GEN follows DAC2/PA5 and not DAC1/PA4 (unit #3, 2026-10-02, pre-registered,
 * docs/ux-phase-1/siggen-gen-output-probe-2026-10-02.log; numbers
 * in dac_output.c). The generator now drives DAC2 and never writes DAC1, so
 * the reason for the guard is gone and the guard is gone. There is no
 * time-sharing: the scope keeps its CH1 offset while the generator runs, and
 * either scope channel can watch the GEN output. fpga_enter_siggen_mode()
 * stays compiled out; the DAC2 path needs no FPGA traffic.
 *
 * VOLTS ARE DAC-PIN VOLTS (PROVISIONAL). Amplitude and offset are computed
 * against a nominal 3.3 V DAC reference at PA5. Between PA5 and the connector
 * there is an output stage whose gain, polarity and offset are not calibrated
 * (the bench shows GEN rising linearly with the DAC2 code, in scope counts
 * only). The screen marks these values with "~".
 */

#include "signal_gen.h"
#if !defined(EMULATOR_BUILD)
#define SIGGEN_HAS_DAC 1
#include "dac_output.h"
#else
#define SIGGEN_HAS_DAC 0
#endif
#include <math.h>
#include <stdio.h>

/* ═══════════════════════════════════════════════════════════════════
 * 256-entry sine lookup table: sin(2*PI*i/256) * 32767
 * Stored in flash (.rodata) to save SRAM
 * ═══════════════════════════════════════════════════════════════════ */
static const int16_t sine_lut[256] = {
         0,    804,   1608,   2410,   3212,   4011,   4808,   5602,
      6393,   7179,   7962,   8739,   9512,  10278,  11039,  11793,
     12539,  13279,  14010,  14732,  15446,  16151,  16846,  17530,
     18204,  18868,  19519,  20159,  20787,  21403,  22005,  22594,
     23170,  23731,  24279,  24811,  25329,  25832,  26319,  26790,
     27245,  27683,  28105,  28510,  28898,  29268,  29621,  29956,
     30273,  30571,  30852,  31113,  31356,  31580,  31785,  31971,
     32137,  32285,  32412,  32521,  32609,  32678,  32728,  32757,
     32767,  32757,  32728,  32678,  32609,  32521,  32412,  32285,
     32137,  31971,  31785,  31580,  31356,  31113,  30852,  30571,
     30273,  29956,  29621,  29268,  28898,  28510,  28105,  27683,
     27245,  26790,  26319,  25832,  25329,  24811,  24279,  23731,
     23170,  22594,  22005,  21403,  20787,  20159,  19519,  18868,
     18204,  17530,  16846,  16151,  15446,  14732,  14010,  13279,
     12539,  11793,  11039,  10278,   9512,   8739,   7962,   7179,
      6393,   5602,   4808,   4011,   3212,   2410,   1608,    804,
         0,   -804,  -1608,  -2410,  -3212,  -4011,  -4808,  -5602,
     -6393,  -7179,  -7962,  -8739,  -9512, -10278, -11039, -11793,
    -12539, -13279, -14010, -14732, -15446, -16151, -16846, -17530,
    -18204, -18868, -19519, -20159, -20787, -21403, -22005, -22594,
    -23170, -23731, -24279, -24811, -25329, -25832, -26319, -26790,
    -27245, -27683, -28105, -28510, -28898, -29268, -29621, -29956,
    -30273, -30571, -30852, -31113, -31356, -31580, -31785, -31971,
    -32137, -32285, -32412, -32521, -32609, -32678, -32728, -32757,
    -32767, -32757, -32728, -32678, -32609, -32521, -32412, -32285,
    -32137, -31971, -31785, -31580, -31356, -31113, -30852, -30571,
    -30273, -29956, -29621, -29268, -28898, -28510, -28105, -27683,
    -27245, -26790, -26319, -25832, -25329, -24811, -24279, -23731,
    -23170, -22594, -22005, -21403, -20787, -20159, -19519, -18868,
    -18204, -17530, -16846, -16151, -15446, -14732, -14010, -13279,
    -12539, -11793, -11039, -10278,  -9512,  -8739,  -7962,  -7179,
     -6393,  -5602,  -4808,  -4011,  -3212,  -2410,  -1608,   -804,
};

/* ═══════════════════════════════════════════════════════════════════
 * State
 * ═══════════════════════════════════════════════════════════════════ */

#define DEF_FREQ_DHZ    10000u      /* 1000.0 Hz */
#define DEF_AMP_V       3.3f
#define DEF_OFFSET_V    0.0f
#define DEF_DUTY        50u

/* Fallback when the clock tree cannot be read (emulator, host). 240 MHz is
 * what siggen_tmr_clock_hz() derives for this firmware's clock tree. */
#define SIGGEN_NOMINAL_TMR_CLK_HZ  240000000u

static siggen_config_t g_config;
static bool            g_on;        /* output requested; only the setters write it */
static uint32_t        g_freq_dhz = DEF_FREQ_DHZ;
static siggen_plan_t   g_plan;
static bool            g_plan_ok;

/* Legacy coarse amplitude steps (Vpp). */
static const float amplitude_steps[] = { 0.1f, 0.2f, 0.5f, 1.0f, 2.0f, 3.3f };
#define NUM_AMP_STEPS (sizeof(amplitude_steps) / sizeof(amplitude_steps[0]))

static const char *const wave_names[SIGGEN_WAVEFORM_COUNT] = {
    "Sine", "Square", "Triangle", "Sawtooth",
    "FullRect", "HalfRect", "Pulse", "Noise"
};

/* ═══════════════════════════════════════════════════════════════════
 * Waveform shapes: every shape spans the full [-32767, +32767], so the
 * amplitude setting is the true peak-to-peak of whatever is emitted
 * (the rectified sines used to occupy only the upper half, which made
 * their "Vpp" twice the real swing).
 * ═══════════════════════════════════════════════════════════════════ */

static int32_t sine_q15(uint32_t phase)
{
    uint8_t idx  = (uint8_t)(phase >> 24);
    uint8_t frac = (uint8_t)(phase >> 16);
    int32_t s0 = sine_lut[idx];
    int32_t s1 = sine_lut[(uint8_t)(idx + 1)];
    return s0 + (((s1 - s0) * frac) >> 8);
}

/* Stateless per-index noise (murmur3 finaliser), so the buffer and the
 * preview are the same sequence. It repeats once per cycle of N samples. */
static uint32_t noise_hash(uint32_t x)
{
    x ^= 0x9E3779B9u;
    x *= 0x85EBCA6Bu;
    x ^= x >> 13;
    x *= 0xC2B2AE35u;
    x ^= x >> 16;
    return x;
}

static int32_t shape_q15(uint32_t phase, uint16_t idx)
{
    int32_t v;
    switch (g_config.waveform) {
    case SIGGEN_SINE:
        return sine_q15(phase);

    case SIGGEN_SQUARE:
    case SIGGEN_PULSE: {
        uint32_t threshold = (uint32_t)((uint64_t)g_config.duty_cycle_pct * 4294967295ULL / 100u);
        return (phase < threshold) ? 32767 : -32767;
    }

    case SIGGEN_TRIANGLE: {
        uint32_t p = phase;
        int32_t ramp;
        if (p < 0x80000000UL) {
            ramp = (int32_t)(p >> 15);
            if (ramp > 32767) ramp = 65535 - ramp;
        } else {
            p -= 0x80000000UL;
            ramp = (int32_t)(p >> 15);
            if (ramp > 32767) ramp = 65535 - ramp;
            ramp = -ramp;
        }
        if (ramp > 32767) ramp = 32767;
        if (ramp < -32767) ramp = -32767;
        return ramp;
    }

    case SIGGEN_SAWTOOTH:
        v = (int32_t)(phase >> 16) - 32768;
        return (v < -32767) ? -32767 : v;

    case SIGGEN_FULLRECT_SINE:
        v = sine_q15(phase);
        if (v < 0) v = -v;
        return 2 * v - 32767;

    case SIGGEN_HALFRECT_SINE:
        v = sine_q15(phase);
        if (v < 0) v = 0;
        return 2 * v - 32767;

    case SIGGEN_NOISE:
        v = (int32_t)(noise_hash(idx) & 0xFFFFu) - 32768;
        return (v < -32767) ? -32767 : v;

    default:
        return 0;
    }
}

/* Volts at the DAC pin for a normalised sample, then the 12-bit code:
 * V = VREF/2 + offset + (Vpp/2) * s,  code = V / VREF * 4095 (nominal VREF). */
static uint16_t code_from_q15(int32_t s)
{
    float v = SIGGEN_VREF_V * 0.5f + g_config.offset_v
            + g_config.amplitude_vpp * 0.5f * ((float)s / 32767.0f);
    float c = v * (4095.0f / SIGGEN_VREF_V) + 0.5f;
    if (!(c >= 0.0f)) return 0;
    if (c >= 4095.0f) return 4095;
    return (uint16_t)c;
}

uint16_t siggen_cycle_code(uint16_t idx, uint16_t n)
{
    if (n == 0u) return 2048u;
    idx = (uint16_t)(idx % n);
    uint32_t phase = (uint32_t)(((uint64_t)idx << 32) / n);
    return code_from_q15(shape_q15(phase, idx));
}

/* ═══════════════════════════════════════════════════════════════════
 * Plan + hardware refresh
 * ═══════════════════════════════════════════════════════════════════ */

static uint32_t tmr_clock_hz(void)
{
#if SIGGEN_HAS_DAC
    uint32_t c = dac_output_timer_clock_hz();
    return c ? c : SIGGEN_NOMINAL_TMR_CLK_HZ;
#else
    return SIGGEN_NOMINAL_TMR_CLK_HZ;
#endif
}

#if SIGGEN_HAS_DAC && SIGGEN_OUTPUT_ENABLE
/* Render one cycle into the DMA buffer and (re)start the DAC. The timer and
 * DMA are held first so the DAC never reads a half-rewritten cycle; the pin
 * holds its last sample meanwhile instead of dipping to the off level. */
static void render_and_start(void)
{
    dac_output_hold();
    uint16_t *buf = dac_output_get_buffer();
    for (uint16_t i = 0; i < g_plan.samples; i++) {
        buf[i] = siggen_cycle_code(i, g_plan.samples);
    }
    dac_output_start(g_plan.samples, g_plan.tmr_div, g_plan.tmr_pr);
}
#endif

/* Re-plan, and if the output is on re-render the cycle and restart the DAC.
 * Called by every setter: a setting that changed on the screen but not on
 * the pin is exactly the kind of decorative control this replaces. */
static void refresh(void)
{
    siggen_plan_t p;
    g_plan_ok = siggen_plan_compute(tmr_clock_hz(), g_freq_dhz * 100u, &p);
    if (g_plan_ok) g_plan = p;

#if SIGGEN_HAS_DAC && SIGGEN_OUTPUT_ENABLE
    if (!g_on) return;
    if (!dac_output_is_running()) {
        /* Something else stopped the DAC (a mode entry in a non-shipping
         * build). A parameter change must not silently switch it back on. */
        g_on = false;
        return;
    }
    if (!g_plan_ok) {
        dac_output_stop();
        g_on = false;
        return;
    }
    render_and_start();
#endif
}

/* ═══════════════════════════════════════════════════════════════════
 * Public API
 * ═══════════════════════════════════════════════════════════════════ */

static uint32_t clamp_dhz(uint32_t dhz)
{
    if (dhz < SIGGEN_FREQ_MIN_DHZ) return SIGGEN_FREQ_MIN_DHZ;
    if (dhz > SIGGEN_FREQ_MAX_DHZ) return SIGGEN_FREQ_MAX_DHZ;
    return dhz;
}

static uint32_t dhz_from_hz(float hz)
{
    if (!(hz >= 0.1f)) return SIGGEN_FREQ_MIN_DHZ;     /* also catches NaN */
    if (hz >= 25000.0f) return SIGGEN_FREQ_MAX_DHZ;
    return clamp_dhz((uint32_t)lroundf(hz * 10.0f));
}

static void store_freq_dhz(uint32_t dhz)
{
    g_freq_dhz = clamp_dhz(dhz);
    /* frequency_hz is derived from the deci-hertz value and nothing else, so
     * it is bit-reproducible: persisting it and reading it back is exact. */
    g_config.frequency_hz = (float)g_freq_dhz / 10.0f;
}

static uint8_t clamp_duty(int pct)
{
    int q = ((pct + 5) / 10) * 10;                       /* nearest 10 % */
    if (q < 10) q = 10;
    if (q > 90) q = 90;
    return (uint8_t)q;
}

void siggen_init(const siggen_config_t *cfg)
{
    g_config.waveform       = SIGGEN_SINE;
    g_config.amplitude_vpp  = DEF_AMP_V;
    g_config.offset_v       = DEF_OFFSET_V;
    g_config.duty_cycle_pct = DEF_DUTY;
    store_freq_dhz(DEF_FREQ_DHZ);

    if (cfg) {
        if ((unsigned)cfg->waveform < SIGGEN_WAVEFORM_COUNT) g_config.waveform = cfg->waveform;
        store_freq_dhz(dhz_from_hz(cfg->frequency_hz));
        if (cfg->amplitude_vpp >= 0.0f && cfg->amplitude_vpp <= SIGGEN_AMP_MAX_V)
            g_config.amplitude_vpp = cfg->amplitude_vpp;
        if (cfg->offset_v >= -SIGGEN_OFFSET_MAX_V && cfg->offset_v <= SIGGEN_OFFSET_MAX_V)
            g_config.offset_v = cfg->offset_v;
        g_config.duty_cycle_pct = clamp_duty(cfg->duty_cycle_pct);
    }
    /* Never starts the output, whatever cfg->output_enabled says. */
    g_on = false;
    g_config.output_enabled = false;
#if SIGGEN_HAS_DAC && SIGGEN_OUTPUT_ENABLE
    if (dac_output_is_running()) dac_output_stop();
#endif
    refresh();
}

void siggen_set_freq_dhz(uint32_t dhz)
{
    store_freq_dhz(dhz);
    refresh();
}

void siggen_set_frequency(float freq_hz)
{
    siggen_set_freq_dhz(dhz_from_hz(freq_hz));
}

void siggen_step_freq_digit(int digit_exp10, int delta)
{
    siggen_set_freq_dhz(siggen_freq_step_digit(g_freq_dhz, digit_exp10, delta));
}

uint32_t siggen_get_freq_dhz(void)
{
    return g_freq_dhz;
}

void siggen_set_waveform(siggen_waveform_t wave)
{
    if ((unsigned)wave < SIGGEN_WAVEFORM_COUNT) {
        g_config.waveform = wave;
        refresh();
    }
}

siggen_waveform_t siggen_step_waveform(int delta)
{
    int w = ((int)g_config.waveform + delta) % (int)SIGGEN_WAVEFORM_COUNT;
    if (w < 0) w += (int)SIGGEN_WAVEFORM_COUNT;
    siggen_set_waveform((siggen_waveform_t)w);
    return g_config.waveform;
}

siggen_waveform_t siggen_cycle_waveform(void)
{
    /* Used to change the field without touching the DAC (ui-map 2026-10-02
     * section 4); it now goes through the same refresh as every setter. */
    return siggen_step_waveform(+1);
}

void siggen_set_amplitude(float vpp)
{
    if (!(vpp >= 0.0f)) vpp = 0.0f;
    if (vpp > SIGGEN_AMP_MAX_V) vpp = SIGGEN_AMP_MAX_V;
    g_config.amplitude_vpp = vpp;
    refresh();
}

void siggen_set_offset(float offset_v)
{
    if (!(offset_v >= -SIGGEN_OFFSET_MAX_V)) offset_v = -SIGGEN_OFFSET_MAX_V;
    if (offset_v > SIGGEN_OFFSET_MAX_V) offset_v = SIGGEN_OFFSET_MAX_V;
    g_config.offset_v = offset_v;
    refresh();
}

float siggen_step_amplitude(int delta)
{
    long cv = lroundf(g_config.amplitude_vpp * 100.0f) + (long)delta * SIGGEN_AMP_STEP_CV;
    if (cv < 0) cv = 0;
    if (cv > 330) cv = 330;
    siggen_set_amplitude((float)cv / 100.0f);
    return g_config.amplitude_vpp;
}

float siggen_step_offset(int delta)
{
    long mv = lroundf(g_config.offset_v * 1000.0f) + (long)delta * SIGGEN_OFFSET_STEP_MV;
    if (mv < -1650) mv = -1650;
    if (mv > 1650) mv = 1650;
    siggen_set_offset((float)mv / 1000.0f);
    return g_config.offset_v;
}

void siggen_set_duty_cycle(uint8_t pct)
{
    g_config.duty_cycle_pct = clamp_duty(pct);
    refresh();
}

uint8_t siggen_step_duty(int delta)
{
    siggen_set_duty_cycle((uint8_t)clamp_duty((int)g_config.duty_cycle_pct + 10 * delta));
    return g_config.duty_cycle_pct;
}

uint8_t siggen_duty_cycle_up(void)   { return siggen_step_duty(+1); }
uint8_t siggen_duty_cycle_down(void) { return siggen_step_duty(-1); }

float siggen_amplitude_up(void)
{
    for (unsigned i = 0; i < NUM_AMP_STEPS; i++) {
        if (amplitude_steps[i] > g_config.amplitude_vpp + 0.01f) {
            siggen_set_amplitude(amplitude_steps[i]);
            return g_config.amplitude_vpp;
        }
    }
    siggen_set_amplitude(amplitude_steps[NUM_AMP_STEPS - 1]);
    return g_config.amplitude_vpp;
}

float siggen_amplitude_down(void)
{
    for (int i = (int)NUM_AMP_STEPS - 1; i >= 0; i--) {
        if (amplitude_steps[i] < g_config.amplitude_vpp - 0.01f) {
            siggen_set_amplitude(amplitude_steps[i]);
            return g_config.amplitude_vpp;
        }
    }
    siggen_set_amplitude(amplitude_steps[0]);
    return g_config.amplitude_vpp;
}

bool siggen_output_available(void)
{
    return SIGGEN_OUTPUT_ENABLE != 0;
}

void siggen_enable(bool enable)
{
#if !SIGGEN_OUTPUT_ENABLE
    /* Output compiled out: refuse, and keep the flag honest. */
    (void)enable;
    g_on = false;
#else
    if (enable) {
        if (!g_plan_ok) return;
        g_on = true;
#if SIGGEN_HAS_DAC
        render_and_start();
#endif
    } else {
        g_on = false;
#if SIGGEN_HAS_DAC
        dac_output_stop();
#endif
    }
#endif
}

const siggen_config_t *siggen_get_config(void)
{
    /* output_enabled is published, never trusted: it is ON only while the
     * output is requested AND the driver reports the DAC running, so a stop
     * issued elsewhere shows as OFF instead of a remembered ON. */
#if SIGGEN_HAS_DAC
    g_config.output_enabled = g_on && dac_output_is_running();
#else
    g_config.output_enabled = g_on;
#endif
    return &g_config;
}

bool siggen_plan_ok(void)
{
    return g_plan_ok;
}

const siggen_plan_t *siggen_get_plan(void)
{
    return &g_plan;
}

uint32_t siggen_actual_mhz(void)
{
    return g_plan_ok ? g_plan.actual_mhz : 0u;
}

bool siggen_is_clipped(void)
{
    /* Every shape spans [-1, +1], so the extremes are centre +- Vpp/2. Half
     * an LSB of tolerance so full scale (3.3 Vpp at 0 V offset) is not
     * reported as clipping. */
    const float tol = 0.5f * SIGGEN_VREF_V / 4095.0f;
    float centre = SIGGEN_VREF_V * 0.5f + g_config.offset_v;
    float half   = g_config.amplitude_vpp * 0.5f;
    return (centre + half > SIGGEN_VREF_V + tol) || (centre - half < -tol);
}

const char *siggen_waveform_name(siggen_waveform_t w)
{
    return ((unsigned)w < SIGGEN_WAVEFORM_COUNT) ? wave_names[w] : "?";
}

/* Four significant digits, rounded half up at the shown digit. */
int siggen_format_freq_short(char *buf, int len, uint32_t mhz)
{
    unsigned long whole, frac;
    const char *unit;
    int fdig;
    if (mhz >= 10000000u) {            /* >= 10 kHz: xx.xx kHz */
        unsigned long v = (mhz + 5000u) / 10000u;        /* centi-kHz */
        whole = v / 100u; frac = v % 100u; fdig = 2; unit = "kHz";
    } else if (mhz >= 1000000u) {      /* >= 1 kHz: x.xxx kHz */
        unsigned long v = (mhz + 500u) / 1000u;          /* Hz */
        whole = v / 1000u; frac = v % 1000u; fdig = 3; unit = "kHz";
    } else if (mhz >= 100000u) {       /* >= 100 Hz: xxx.x Hz */
        unsigned long v = (mhz + 50u) / 100u;            /* deci-Hz */
        whole = v / 10u; frac = v % 10u; fdig = 1; unit = "Hz";
    } else if (mhz >= 10000u) {        /* >= 10 Hz: xx.xx Hz */
        unsigned long v = (mhz + 5u) / 10u;              /* centi-Hz */
        whole = v / 100u; frac = v % 100u; fdig = 2; unit = "Hz";
    } else {                            /* x.xxx Hz */
        whole = mhz / 1000u; frac = mhz % 1000u; fdig = 3; unit = "Hz";
    }
    int n = snprintf(buf, (size_t)len, "%lu.%0*lu%s", whole, fdig, frac, unit);
    return (n > 0 && n < len) ? n : 0;
}

int siggen_format_summary(char *buf, int len)
{
    char f[16];
    if (siggen_format_freq_short(f, (int)sizeof f, siggen_actual_mhz()) == 0) f[0] = '\0';
    const siggen_config_t *c = siggen_get_config();
    long cv = lroundf(c->amplitude_vpp * 100.0f);
    int n = snprintf(buf, (size_t)len, "%s %s ~%ld.%02ldVpp %s",
                     siggen_waveform_name(c->waveform), f, cv / 100, cv % 100,
                     c->output_enabled ? "ON" : "OFF");
    return (n > 0 && n < len) ? n : 0;
}

uint32_t siggen_summary_epoch(void)
{
    /* Exactly the inputs of siggen_format_summary(), in the units it prints
     * them: waveform (4 bits), ON/OFF (1 bit), amplitude rounded to the
     * printed centivolt (0..330, 9 bits) in one word; the actual frequency in
     * mHz (a superset of the four digits shown) in another. Combined FNV-1a
     * style, the same mixing redraw_gate.h uses, so main.c can mix the result
     * in like any other field. */
    const siggen_config_t *c = siggen_get_config();
    uint32_t cv = (uint32_t)lroundf(c->amplitude_vpp * 100.0f) & 0x1FFu;
    uint32_t a = ((uint32_t)c->waveform & 0x0Fu)
               | ((uint32_t)(c->output_enabled ? 1u : 0u) << 4)
               | (cv << 5);
    uint32_t h = 2166136261u;
    h = (h ^ a) * 16777619u;
    h = (h ^ siggen_actual_mhz()) * 16777619u;
    return h;
}

/* ═══════════════════════════════════════════════════════════════════
 * Persistence
 * ═══════════════════════════════════════════════════════════════════ */

static uint8_t pack_wave_duty(siggen_waveform_t w, uint8_t duty)
{
    int code = (int)duty / 10 - 5;                       /* 50 % -> 0 */
    return (uint8_t)((((unsigned)code & 0x0Fu) << 4) | ((unsigned)w & 0x0Fu));
}

void siggen_persist_get(uint8_t *wave_duty, float *freq_hz, float *amp_vpp, float *offset_v)
{
    if (wave_duty) *wave_duty = pack_wave_duty(g_config.waveform, g_config.duty_cycle_pct);
    if (freq_hz)   *freq_hz   = g_config.frequency_hz;
    if (amp_vpp)   *amp_vpp   = g_config.amplitude_vpp;
    if (offset_v)  *offset_v  = g_config.offset_v;
}

void siggen_persist_set(uint8_t wave_duty, float freq_hz, float amp_vpp, float offset_v)
{
    unsigned w = wave_duty & 0x0Fu;
    g_config.waveform = (w < SIGGEN_WAVEFORM_COUNT) ? (siggen_waveform_t)w : SIGGEN_SINE;

    int code = (int)(((unsigned)wave_duty >> 4) ^ 8u) - 8;   /* signed nibble */
    g_config.duty_cycle_pct = (code >= -4 && code <= 4) ? (uint8_t)(50 + 10 * code) : DEF_DUTY;

    /* The comparisons are written so NaN fails them and takes the default. */
    if (freq_hz >= 0.1f && freq_hz <= 25000.0f) store_freq_dhz(dhz_from_hz(freq_hz));
    else                                        store_freq_dhz(DEF_FREQ_DHZ);

    g_config.amplitude_vpp = (amp_vpp >= 0.0f && amp_vpp <= SIGGEN_AMP_MAX_V) ? amp_vpp : DEF_AMP_V;
    g_config.offset_v = (offset_v >= -SIGGEN_OFFSET_MAX_V && offset_v <= SIGGEN_OFFSET_MAX_V)
                        ? offset_v : DEF_OFFSET_V;
    refresh();
}
