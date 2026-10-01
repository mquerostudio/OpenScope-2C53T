/* Host test double for dac_output.c -- see fake_dac_output.h. */
#include "fake_dac_output.h"
#include <string.h>

fake_dac_t fake_dac;
static uint16_t buffer[DAC_BUFFER_SIZE];
static bool running;

void fake_dac_reset(void)
{
    memset(&fake_dac, 0, sizeof fake_dac);
    memset(buffer, 0, sizeof buffer);
    fake_dac.tmr_clk_hz = 240000000u;
    running = false;
}

void fake_dac_external_stop(void) { running = false; }

void dac_output_init(void) { fake_dac_reset(); }

void dac_output_start(uint16_t samples, uint16_t tmr_div, uint16_t tmr_pr)
{
    fake_dac.starts++;
    fake_dac.samples = samples;
    fake_dac.tmr_div = tmr_div;
    fake_dac.tmr_pr  = tmr_pr;
    memcpy(fake_dac.snapshot, buffer, sizeof buffer);
    running = true;
}

void dac_output_stop(void) { fake_dac.stops++; running = false; }
void dac_output_hold(void) { fake_dac.holds++; }
uint16_t *dac_output_get_buffer(void) { return buffer; }
bool dac_output_is_running(void) { return running; }
uint32_t dac_output_timer_clock_hz(void) { return fake_dac.tmr_clk_hz; }
