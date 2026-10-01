/*
 * Host test double for src/drivers/dac_output.c.
 *
 * Implements the dac_output.h API against plain memory and records every
 * call, so a test can assert what signal_gen.c actually programmed -- sample
 * count, TMR7 DIV/PR, the buffer contents -- instead of what it meant to.
 */
#ifndef FAKE_DAC_OUTPUT_H
#define FAKE_DAC_OUTPUT_H

#include <stdint.h>
#include <stdbool.h>
#include "dac_output.h"

typedef struct {
    uint32_t starts;          /* dac_output_start() calls            */
    uint32_t stops;           /* dac_output_stop() calls             */
    uint32_t holds;           /* dac_output_hold() calls             */
    uint16_t samples;         /* last start: sample count            */
    uint16_t tmr_div;         /* last start: TMR7 DIV                */
    uint16_t tmr_pr;          /* last start: TMR7 PR                 */
    uint32_t tmr_clk_hz;      /* what dac_output_timer_clock_hz() returns */
    uint16_t snapshot[DAC_BUFFER_SIZE];  /* buffer as it was at the last start */
} fake_dac_t;

extern fake_dac_t fake_dac;

/* Reset counters and buffer; timer clock back to 240 MHz; not running. */
void fake_dac_reset(void);

/* Simulate someone else stopping the DAC (fpga.c's mode entries). */
void fake_dac_external_stop(void);

#endif
