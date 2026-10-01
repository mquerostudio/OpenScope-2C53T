#ifndef SIGNAL_GEN_H
#define SIGNAL_GEN_H

#include <stdint.h>
#include <stdbool.h>

#include "siggen_plan.h"

/*
 * SIGGEN_OUTPUT_ENABLE: 1 (default) lets OK really start the DAC: channel 2 on
 * PA5, which drives the GEN connector (bench-measured on unit #3, 2026-10-02,
 * docs/ux-phase-1/siggen-gen-output-probe-2026-10-02.log; DAC1/PA4, the CH1
 * offset, is never touched). 0 compiles the output out: the model, screen and
 * persistence still work, OK refuses, and the screen says the output is N/A
 * in this build.
 */
#ifndef SIGGEN_OUTPUT_ENABLE
#define SIGGEN_OUTPUT_ENABLE 1
#endif

typedef enum {
    SIGGEN_SINE = 0,
    SIGGEN_SQUARE,
    SIGGEN_TRIANGLE,
    SIGGEN_SAWTOOTH,
    SIGGEN_FULLRECT_SINE,   /* |sin(x)| -- full-wave rectified */
    SIGGEN_HALFRECT_SINE,   /* max(sin(x), 0) -- half-wave rectified */
    SIGGEN_PULSE,           /* narrow pulse (duty cycle adjustable) */
    SIGGEN_NOISE,           /* pseudo-random, repeats once per cycle */
    SIGGEN_WAVEFORM_COUNT
} siggen_waveform_t;

/* Nominal DAC full scale. Amplitude and offset are DAC-PIN volts (PA5)
 * computed against this nominal value, and they are PROVISIONAL twice over:
 *   - the DAC reference is the analog supply, which nothing on the device
 *     measures (owners report the swing tracks the battery,
 *     docs/ideas/community_issues.md:36);
 *   - between PA5 and the GEN connector sits an output stage whose gain,
 *     polarity and offset are uncalibrated. The bench shows the connector
 *     rising linearly with the DAC2 code, in scope counts only.
 * The screen prefixes these values with "~" until a bench calibration. */
#define SIGGEN_VREF_V          3.3f
#define SIGGEN_AMP_MAX_V       3.3f
#define SIGGEN_OFFSET_MAX_V    1.65f     /* = VREF / 2 */
#define SIGGEN_AMP_STEP_CV     10        /* fine amplitude step, centivolts */
#define SIGGEN_OFFSET_STEP_MV  50        /* offset step, millivolts */

typedef struct {
    siggen_waveform_t waveform;
    float frequency_hz;     /* REQUESTED, on a 0.1 Hz grid, 0.1 .. 25000 Hz.
                             * What the DAC emits is siggen_actual_mhz().   */
    float amplitude_vpp;    /* peak-to-peak of the emitted waveform, 0..3.3 */
    float offset_v;         /* centre of the waveform relative to mid-scale
                             * (VREF/2), -1.65 .. +1.65                      */
    uint8_t duty_cycle_pct; /* 10..90 in steps of 10; square and pulse      */
    bool  output_enabled;   /* true only while the DAC is actually running  */
} siggen_config_t;

/* Initialize the model (NULL = defaults). Never starts the output. */
void siggen_init(const siggen_config_t *cfg);

/* ── Setters. Every one of them re-plans and, if the output is running,
 *    re-renders the cycle and restarts the DAC: what is on the screen is what
 *    is on the pin. ─────────────────────────────────────────────────────── */
void siggen_set_frequency(float freq_hz);        /* snapped to 0.1 Hz, clamped */
void siggen_set_freq_dhz(uint32_t dhz);
void siggen_set_waveform(siggen_waveform_t wave);
void siggen_set_amplitude(float vpp);            /* clamped 0..3.3 */
void siggen_set_offset(float offset_v);          /* clamped +-1.65 */
void siggen_set_duty_cycle(uint8_t pct);         /* rounded to 10 %, 10..90 */
siggen_waveform_t siggen_cycle_waveform(void);
siggen_waveform_t siggen_step_waveform(int delta);

/* Digit-wise free frequency entry: step digit 10^digit_exp10 Hz
 * (-1 = 0.1 Hz ... 4 = 10 kHz) by delta, with carry and saturation. */
void siggen_step_freq_digit(int digit_exp10, int delta);

/* Fine steps for the form UI. Return the new value. */
float   siggen_step_amplitude(int delta);        /* +-0.1 V per step */
float   siggen_step_offset(int delta);           /* +-0.05 V per step */
uint8_t siggen_step_duty(int delta);             /* +-10 % per step */

/* Legacy coarse steps (the base key map binds these): amplitude through
 * {0.1, 0.2, 0.5, 1, 2, 3.3} V, duty by 10 %. */
float   siggen_amplitude_up(void);
float   siggen_amplitude_down(void);
uint8_t siggen_duty_cycle_up(void);
uint8_t siggen_duty_cycle_down(void);

/* Output on/off. With SIGGEN_OUTPUT_ENABLE=0 this is refused (stays off). */
void siggen_enable(bool enable);
bool siggen_output_available(void);

/* Config snapshot. output_enabled is re-read from the DAC driver, so a stop
 * issued elsewhere (fpga.c mode entries) is reflected rather than hidden. */
const siggen_config_t *siggen_get_config(void);

/* ── What the hardware is (or would be) doing ─────────────────────────── */
uint32_t siggen_get_freq_dhz(void);              /* requested, deci-hertz */
bool     siggen_plan_ok(void);
const siggen_plan_t *siggen_get_plan(void);
uint32_t siggen_actual_mhz(void);                /* exact output frequency */
bool     siggen_is_clipped(void);                /* amplitude+offset exceed 0..VREF */

/* DAC code (0..4095) of sample idx of an n-sample cycle under the current
 * settings. The DMA buffer is rendered with exactly this function, and the
 * on-screen preview draws it, so the preview shows the samples the DAC gets. */
uint16_t siggen_cycle_code(uint16_t idx, uint16_t n);

const char *siggen_waveform_name(siggen_waveform_t w);

/* One-line summary for the info bar, e.g. "Sine 1.000kHz ~3.30Vpp OFF".
 * Frequency is the ACTUAL one; "~" marks DAC-pin volts. Returns length, 0 if
 * buf too small. The longest possible summary ("Sawtooth 25.00kHz ~3.30Vpp
 * OFF", 30 chars) needs SIGGEN_SUMMARY_MAX bytes and is 188 px wide in
 * font_small; tests/test_siggen.c checks both over every waveform. */
#define SIGGEN_SUMMARY_MAX  32
int siggen_format_summary(char *buf, int len);

/* Changes whenever siggen_format_summary() would print something different:
 * waveform, ACTUAL frequency, amplitude in centivolts, ON/OFF (read through
 * siggen_get_config(), so a stop made elsewhere counts). For main.c's
 * info_bar_epoch(), whose display-loop poll repaints the bar when its hash
 * moves; without this the bar keeps the old ON/OFF and frequency after OK or
 * a parameter change (docs/ux-phase-1/siggen.md section 5). */
uint32_t siggen_summary_epoch(void);

/* Frequency with four significant digits and a unit ("1.000kHz", "100.0Hz",
 * "0.100Hz"), from milli-hertz. Returns length, 0 if buf too small. */
int siggen_format_freq_short(char *buf, int len, uint32_t mhz);

/* ── Persistence (device_config_t v3 already carries these four fields) ───
 * wave_duty packs the waveform in the low nibble and the duty cycle in the
 * high nibble as a signed offset from 50 % in 10 % units, so the default
 * (Sine, 50 %) packs to 0 and the config.c default image is reproduced
 * byte-for-byte. Output state is never persisted: a generator must not come
 * up driving its jack after a power cycle. */
void siggen_persist_get(uint8_t *wave_duty, float *freq_hz, float *amp_vpp, float *offset_v);
/* Apply a persisted image. Out-of-range or non-finite fields fall back to the
 * defaults; valid fields are kept bit-exact, so get(set(x)) == x and a boot
 * that changed nothing never writes a record. Does not change output state. */
void siggen_persist_set(uint8_t wave_duty, float freq_hz, float amp_vpp, float offset_v);

#endif
