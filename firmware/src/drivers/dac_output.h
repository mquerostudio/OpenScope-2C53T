/*
 * OpenScope 2C53T - Signal generator DAC output driver
 *
 * Drives DAC channel 2 on PA5 from a circular buffer: TMR7 TRGO triggers each
 * conversion and DMA2 channel 4 (flexible request = DAC2) feeds the next
 * sample. PA5/DAC2 drives the GEN connector (bench-measured on unit #3,
 * 2026-10-02, docs/ux-phase-1/siggen-gen-output-probe-2026-10-02.log); DAC1
 * (PA4) is the CH1 offset reference and is never touched here. dac_output.c
 * has the evidence and the stock decode it follows.
 *
 *   signal_gen.c -> dac_buffer[N] -> DMA2 CH4 -> DAC D2DTH12R -> DAC2 -> PA5
 *                                        ^
 *                                    TMR7 TRGO
 */

#ifndef DAC_OUTPUT_H
#define DAC_OUTPUT_H

#include <stdint.h>
#include <stdbool.h>

/* Capacity of the sample buffer. One waveform cycle is N <= this samples. */
#define DAC_BUFFER_SIZE  256

/*
 * Enable clocks and configure the (stopped) TMR7 and DMA2 channel 4. PA5 and
 * DAC CTRL are left exactly as reset left them (PA5 floating input, DAC2
 * disabled), so an image whose user never turns the generator on drives
 * nothing new. Call once during system init, before the scheduler.
 */
void dac_output_init(void);

/*
 * Start (or restart) continuous output. dac_output_get_buffer()[0..samples-1]
 * must already hold one waveform cycle as 12-bit codes (0..4095). TMR7 is
 * programmed with DIV = tmr_div and PR = tmr_pr, so each sample lasts
 * (tmr_div+1)*(tmr_pr+1) ticks of dac_output_timer_clock_hz().
 */
void dac_output_start(uint16_t samples, uint16_t tmr_div, uint16_t tmr_pr);

/*
 * Stop output and return to the boot state: TMR7 and DMA stopped, DAC
 * channel 2 disabled and unconfigured, PA5 floating input. (Stock instead
 * parks an enabled DAC2 at code 0; see dac_output.c for why we do not.)
 */
void dac_output_stop(void);

/*
 * Halt TMR7 and the DMA channel without leaving the output: DAC2 stays
 * enabled and the pin holds the last converted sample. For re-rendering the
 * buffer between two starts, so a parameter change neither drops the pin to
 * its off state nor emits a half-old cycle.
 */
void dac_output_hold(void);

/* Sample buffer for the caller to fill (DAC_BUFFER_SIZE uint16 codes). */
uint16_t *dac_output_get_buffer(void);

/* True between dac_output_start() and dac_output_stop(). */
bool dac_output_is_running(void);

/* Clock feeding TMR7, Hz, derived from the live clock tree (siggen_plan.h). */
uint32_t dac_output_timer_clock_hz(void);

#endif /* DAC_OUTPUT_H */
