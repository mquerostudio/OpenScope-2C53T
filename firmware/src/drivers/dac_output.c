/*
 * OpenScope 2C53T - Signal generator DAC output driver (DAC channel 2, PA5)
 *
 * WHICH PIN DRIVES THE GEN CONNECTOR: DAC2 / PA5 (MEASURED, 2026-10-02)
 * ---------------------------------------------------------------------
 * Bench, unit #3, CH2 probe on the GEN output, pre-registered; log
 * docs/ux-phase-1/siggen-gen-output-probe-2026-10-02.log (raw log):
 *   (A) DAC1 (PA4) stepped 1448 -> 2648 with `trig raw`: CH1 mean +84.85
 *       counts (positive control), CH2 +0.07 counts. GEN does NOT follow DAC1.
 *   (B) PA5 analog, DAC2 enabled (output buffer on, no trigger), D2DTH12R =
 *       1024 / 2048 / 3072: CH2 mean 135.63 / 156.24 / 176.96 counts (sd 0.03),
 *       linear, ~20.7 counts per 1024 codes at CH2's range in that session.
 *       DAC2 disabled (the boot state): 196.35 counts.
 * So the old premise -- "siggen shares DAC1/PA4 with the CH1 offset" (old
 * versions of this file, scope_trigger.h, CLAUDE.md, dev_plan_2026-09-22
 * item 4) -- was false for this hardware, and the June result that the jack
 * sat at a fixed ~3.245 VDC with our DAC1 generator "on"
 * (analysis_v120/trig_dac_bench_2026-06-13.md:20-22) is consistent with DAC2
 * idling disabled (196 counts here sits above the 3072-code level).
 * What is NOT measured yet: the output amplifier's gain, polarity and offset
 * in volts, its bandwidth, and this driver's timed (TMR7 + DMA) path -- the
 * bench drove DAC2 statically. docs/ux-phase-1/siggen.md pre-registers those.
 *
 * HOW THIS DRIVER DRIVES IT: STOCK'S BRING-UP (static decode, V1)
 * ---------------------------------------------------------------
 * reverse_engineering/analysis_v120/init_function_decompile.txt (line numbers
 * of that file; addresses as printed there):
 *   3166-3176  gpio_init(GPIOA, pin mask 0x20 = PA5, word 0x01030400), the
 *              same mode word stock uses for PA4 at 2522-2533 (ANALOG, no
 *              pull). r0 = sl = GPIOA: r8 = 0x40010800 at 3011, copied to sl
 *              via r3 at 3015/3019.
 *   3178-3222  TMR7 (0x40001400): DIV from SYSCLK / sample rate, PR = 1 or
 *              0x13, SWEVT.OVFSWTR, CTRL2.PTOS = 2 (TRGO on overflow).
 *   3226-3243  DAC CTRL channel 2 (AT32 names, at32f403a_407_dac.h):
 *              d2trgsel = 2 (DAC_TMR7_TRGOUT_EVENT), d2trgen = 1, d2nm = 0,
 *              d2obdis = 0 (output buffer ON), d2dmaen = 1.
 *              (remaining_unknowns.md:495-501 calls 0x20000 "disable DMA" and
 *              0x10000000 "buffer disable"; per the register map they are
 *              d2obdis and d2dmaen. The raw lines are the authority.)
 *   3244-3290  DMA2 channel 4 (0x40020444): disabled, ch4 flags cleared,
 *              memory -> peripheral, mwidth 16, pwidth 32, mincm, circular,
 *              paddr = 0x40007414 (D2DTH12R).
 *   3291-3297  DMA2 src_sel1.dma_flex_en = 1, src_sel0.ch4_src = 6
 *              (= DMA_FLEXIBLE_DAC2, at32f403a_407_dma.h:154), channel on.
 *   3301       DAC CTRL |= 0x10000 (d2en).      3305  TMR7 CTRL1 |= 1.
 *
 * DELIBERATE DIFFERENCES FROM STOCK
 *   - Nothing is configured at boot beyond peripheral clocks and the
 *     (stopped) TMR7/DMA channel. Stock enables DAC2 at boot; this firmware
 *     never has, and the bench measured that boot state. An image whose user
 *     never presses OK leaves PA5 and DAC CTRL exactly as they were.
 *   - OFF restores that boot state (d2en and the channel-2 config cleared,
 *     PA5 back to floating input), so "off" is always the measured 196 counts
 *     rather than stock's "enabled at code 0", whose jack level is unmeasured.
 *   - The rate is planned for exact frequency (siggen_plan.c), not stock's
 *     count*200 tiers.
 *
 * WHAT THIS FILE MUST NEVER TOUCH: DAC channel 1 (the CH1 offset, armed at
 * boot by scope_trigger.c and servoed by `fpga scope center`). DAC CTRL is one
 * register shared by both channels: bits 0..15 are scope_trigger.c's, bits
 * 16..31 are this file's. Every CTRL write here is a read-modify-write of the
 * channel-2 half under a short interrupt mask, and scope_trigger.c masks its
 * own RMW the same way, so neither can write back a stale copy of the other's
 * half. D1DTH12R and the channel-1 SWTRG bit are never written here.
 */

#include "dac_output.h"
#include "siggen_plan.h"
#include "at32f403a_407.h"

/* The planner and the buffer must agree on the cycle length cap. */
typedef char dac_buffer_matches_planner[(DAC_BUFFER_SIZE == SIGGEN_MAX_SAMPLES) ? 1 : -1];

#define SG_TMR        TMR7
#define SG_DMA        DMA2
#define SG_DMA_CH     DMA2_CHANNEL4

/* DAC CTRL channel-2 fields (at32f403a_407_dac.h, dac ctrl_bit). */
#define D2EN          (1u << 16)
#define D2TRGEN       (1u << 18)
#define D2TRGSEL_POS  19u
#define D2DMAEN       (1u << 28)
#define DAC_CH2_HALF  0xFFFF0000u
#define TRGSEL_TMR7   2u   /* DAC_TMR7_TRGOUT_EVENT */

/* DMA2 CLR bits for channel 4: GL/FDT/HDT/DTERR = bits 12..15. */
#define DMA2_CH4_FLAGS (0xFu << 12)

/* DMA channel CTRL (AT32 dma_channel ctrl_bit): dtd b4, lm b5, mincm b7,
 * pwidth b9:8 = 2 (32-bit, as stock), mwidth b11:10 = 1 (16-bit). */
#define DMA_CTRL_SIGGEN  ((1u << 4) | (1u << 5) | (1u << 7) | (2u << 8) | (1u << 10))

static uint16_t dac_buffer[DAC_BUFFER_SIZE];
static volatile bool running = false;
static volatile bool driven  = false;   /* PA5/DAC2 taken over since last stop */

/* Channel-2-only RMW of DAC CTRL, atomic against other tasks' RMWs. */
static void dac_ctrl_ch2(uint32_t clear, uint32_t set)
{
    clear &= DAC_CH2_HALF;
    set   &= DAC_CH2_HALF;
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    DAC->ctrl = (DAC->ctrl & ~clear) | set;
    __set_PRIMASK(primask);
}

/* PA5 mode change, masked for the same reason as dac_ctrl_ch2(): GPIOA CFGLR
 * is shared too. gpio_init() rewrites PA5's nibble with two plain
 * read-modify-writes of the whole register (at32f403a_407_gpio.c, the
 * `cfglr &=` / `cfglr |=` pair), and the TMR3 button-scan ISR reconfigures
 * PA7 in that same register on every scan (button_scan.c matrix_scan() ->
 * pin_input_pullup/pin_output_pp(GPIOA, PA7), from TMR3_GLOBAL_IRQHandler).
 * Unmasked, an ISR landing between our load and store would get its PA7
 * mode overwritten with a stale copy for one scan. Nibble values written:
 * ANALOG = 0x0, INPUT with GPIO_PULL_NONE = 0x4 (floating), the measured boot
 * state. The masked window is one 8-iteration loop, well under a microsecond
 * at 240 MHz. */
static void pa5_mode(gpio_mode_type mode)
{
    gpio_init_type g;
    gpio_default_para_init(&g);          /* pull NONE */
    g.gpio_pins = GPIO_PINS_5;
    g.gpio_mode = mode;
    uint32_t primask = __get_PRIMASK();
    __disable_irq();
    gpio_init(GPIOA, &g);
    __set_PRIMASK(primask);
}

uint32_t dac_output_timer_clock_hz(void)
{
    return siggen_tmr_clock_hz(system_core_clock, (uint8_t)CRM->cfg_bit.apb1div);
}

void dac_output_init(void)
{
    crm_periph_clock_enable(CRM_DMA2_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_DAC_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_TMR7_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOA_PERIPH_CLOCK, TRUE);

    /* TMR7 stopped, TRGO on overflow (stock CTRL2.PTOS = 2). No interrupt. */
    SG_TMR->ctrl1 = 0;
    SG_TMR->ctrl2_bit.ptos = 2;
    SG_TMR->div = 0;
    SG_TMR->pr  = 0xFFFF;

    /* DMA2 CH4 stopped, stock's control word, D2DTH12R as destination. */
    SG_DMA_CH->ctrl = 0;
    SG_DMA->clr = DMA2_CH4_FLAGS;
    SG_DMA_CH->ctrl  = DMA_CTRL_SIGGEN;
    SG_DMA_CH->dtcnt = DAC_BUFFER_SIZE;
    SG_DMA_CH->paddr = (uint32_t)&DAC->d2dth12r;
    SG_DMA_CH->maddr = (uint32_t)dac_buffer;

    /* Flexible request mapping, as stock: channel 4 <- DAC2. Flex mode is per
     * controller; nothing else in this firmware uses DMA2 (its only other
     * client was the DAC1 path this file replaced). */
    SG_DMA->src_sel1_bit.dma_flex_en = 1;
    SG_DMA->src_sel0_bit.ch4_src = DMA_FLEXIBLE_DAC2;

    /* PA5 and DAC CTRL are deliberately left alone: see the header. */
    for (int i = 0; i < DAC_BUFFER_SIZE; i++) dac_buffer[i] = 0;
    running = false;
    driven  = false;
}

void dac_output_hold(void)
{
    SG_TMR->ctrl1_bit.tmren = 0;
    SG_DMA_CH->ctrl_bit.chen = 0;
}

void dac_output_start(uint16_t samples, uint16_t tmr_div, uint16_t tmr_pr)
{
    if (samples == 0u) return;
    if (samples > DAC_BUFFER_SIZE) samples = DAC_BUFFER_SIZE;

    dac_output_hold();
    SG_DMA->clr = DMA2_CH4_FLAGS;
    SG_DMA_CH->dtcnt = samples;
    SG_DMA_CH->maddr = (uint32_t)dac_buffer;

    if (!driven) {
        /* Stock order: PA5 analog, channel-2 trigger/DMA config with d2en
         * clear, DMA channel on, then d2en in its own write, then TMR7. */
        pa5_mode(GPIO_MODE_ANALOG);
        dac_ctrl_ch2(DAC_CH2_HALF, (TRGSEL_TMR7 << D2TRGSEL_POS) | D2TRGEN | D2DMAEN);
    }
    SG_DMA_CH->ctrl_bit.chen = 1;
    if (!driven) {
        dac_ctrl_ch2(0, D2EN);
        driven = true;
    }

    SG_TMR->div  = tmr_div;
    SG_TMR->pr   = tmr_pr;
    SG_TMR->cval = 0;
    SG_TMR->swevt_bit.ovfswtr = 1;       /* load DIV now (stock: SWEVT |= 1) */
    SG_TMR->ctrl1_bit.tmren = 1;

    running = true;
}

void dac_output_stop(void)
{
    dac_output_hold();
    if (driven) {
        /* Back to the measured boot state: channel 2 fully cleared (CTRL high
         * half = 0, so CTRL reads 0x3D again), PA5 floating input. */
        dac_ctrl_ch2(DAC_CH2_HALF, 0);
        pa5_mode(GPIO_MODE_INPUT);
        driven = false;
    }
    running = false;
}

uint16_t *dac_output_get_buffer(void)
{
    return dac_buffer;
}

bool dac_output_is_running(void)
{
    return running;
}
