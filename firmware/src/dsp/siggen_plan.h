/*
 * OpenScope 2C53T - signal generator rate planning (pure, host-testable)
 *
 * Everything in here is arithmetic: no registers, no RTOS, no floats on the
 * planning path. signal_gen.c turns a requested frequency into a plan, the
 * DAC driver programs the plan, and the screen shows the plan's exact
 * frequency -- never the requested one -- so what the user reads is what the
 * timer registers actually produce.
 *
 * THE OUTPUT FREQUENCY IS A RATIO OF INTEGERS
 * -------------------------------------------
 * One waveform cycle is N samples in a circular DMA buffer. A basic timer
 * raises one DAC trigger per period of (DIV+1)*(PR+1) timer-clock ticks, so
 *
 *     f_out = f_tmr / ((DIV+1) * (PR+1) * N)            exactly.
 *
 * The plan picks N, DIV and PR for a requested frequency and reports f_out in
 * milli-hertz, rounded to the nearest mHz. "Exact" is relative to f_tmr as
 * derived from the clock tree (siggen_tmr_clock_hz); the crystal's own
 * tolerance has not been characterised on this hardware.
 *
 * THE TIMER CLOCK (PROVISIONAL until measured on a unit)
 * ------------------------------------------------------
 * The DAC trigger timer (TMR7) sits on APB1. Our clock tree runs AHB at
 * 240 MHz and APB1 at /2 (src/at32f403a_407_clock.c:73-79). On this MCU family
 * an APB timer is clocked at 2 x PCLK when the APB prescaler is not 1: Artery's
 * own example at32f403a_lib/project/at_start_f407/examples/tmr/oc_low states
 * "tmr2clk = system_core_clock / 4" (readme.txt:13) for APB1 = /8
 * (src/main.c:80 of that example), i.e. 2 x PCLK1. So TMR7 runs at 240 MHz
 * here, not the 120 MHz the old DAC1 driver assumed. Stock corroborates it
 * circumstantially: its TMR7 rate routine divides SYSCLK (240 MHz), not PCLK1,
 * by the sample rate (init_function_decompile.txt:3178-3209, the first word of
 * the clock struct filled by the 0x802a430 helper = SYSCLK per
 * TIMING_AND_STATE_MACHINES.md:20-23). If a unit ever shows exactly 2x or
 * 0.5x the reported frequency, this rule is what is wrong, not the DDS.
 */

#ifndef SIGGEN_PLAN_H
#define SIGGEN_PLAN_H

#include <stdint.h>
#include <stdbool.h>

/* Requested-frequency range, in deci-hertz (the UI's resolution: 0.1 Hz). */
#define SIGGEN_FREQ_MIN_DHZ      1u          /*      0.1 Hz */
#define SIGGEN_FREQ_MAX_DHZ      250000u     /* 25 000.0 Hz */

/* Samples per waveform cycle. MAX is the DMA buffer (dac_output.h
 * DAC_BUFFER_SIZE; dac_output.c static-asserts the two agree). */
#define SIGGEN_MAX_SAMPLES       256u
#define SIGGEN_MIN_SAMPLES       16u

/* Upper bound on the DAC update rate the planner will ask for.
 * DESIGN CHOICE, NOT A MEASURED LIMIT: 1 MS/s is the update rate STM32F1-class
 * 12-bit DACs specify; the AT32F403A's own figure is not in this repo and the
 * analog bandwidth of the path to the jack is unmeasured. The old driver asked
 * for up to 6.4 MS/s (25 kHz x 256), which no part of this family promises.
 * At 25 kHz the cap gives 40 samples per cycle. */
#define SIGGEN_MAX_SAMPLE_RATE   1000000u

/* The planner prefers the most samples per cycle whose frequency error is at
 * most this many parts per million; if no N meets it, the smallest error wins.
 * 10 ppm is below any crystal tolerance this board is likely to have. */
#define SIGGEN_PLAN_TOL_PPM      10u

typedef struct {
    uint16_t samples;         /* N: samples per cycle = DMA transfer count     */
    uint16_t tmr_div;         /* TMR DIV register value (prescaler - 1)        */
    uint16_t tmr_pr;          /* TMR PR register value (period - 1)            */
    uint32_t ticks;           /* (DIV+1)*(PR+1): timer ticks per sample        */
    uint32_t actual_mhz;      /* f_out in milli-hertz, rounded to nearest      */
} siggen_plan_t;

/* Timer clock of an APB1 timer: PCLK1, doubled when APB1 is divided.
 * apb1div_field is CRM_CFG.APB1DIV as read from the register (0..7; values
 * 0-3 mean "not divided", 4..7 mean /2../16 -- at32f403a_407_crm.h:469-473). */
uint32_t siggen_tmr_clock_hz(uint32_t hclk_hz, uint8_t apb1div_field);

/* Plan a requested frequency (milli-hertz). Returns false, leaving *out
 * untouched, if the request is zero, above what SIGGEN_MIN_SAMPLES and the
 * rate cap allow, or below what a 32-bit tick count can reach. */
bool siggen_plan_compute(uint32_t tmr_clk_hz, uint32_t req_mhz, siggen_plan_t *out);

/* Exact output frequency of a register set, milli-hertz, rounded to nearest.
 * Independent of siggen_plan_compute() so tests can recompute from registers. */
uint32_t siggen_plan_freq_mhz(uint32_t tmr_clk_hz, uint16_t tmr_div,
                              uint16_t tmr_pr, uint16_t samples);

/* Digit-wise frequency entry. dhz is a frequency in deci-hertz; digit_exp10
 * selects the digit (-1 = 0.1 Hz, 0 = 1 Hz, ... 4 = 10 kHz); delta is the
 * signed number of steps. The result carries naturally (9.9 + 0.1 = 10.0) and
 * saturates at SIGGEN_FREQ_MIN_DHZ / SIGGEN_FREQ_MAX_DHZ. */
uint32_t siggen_freq_step_digit(uint32_t dhz, int digit_exp10, int delta);

/* Format a milli-hertz value as hertz with three decimals ("1000.000").
 * Returns the length written (excluding NUL), or 0 if len is too small. */
int siggen_format_mhz(char *buf, int len, uint32_t mhz);

#endif /* SIGGEN_PLAN_H */
