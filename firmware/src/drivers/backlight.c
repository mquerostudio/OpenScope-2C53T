/*
 * backlight.c — PB8 backlight: GPIO full/off, or TMR10_CH1 PWM.
 * See backlight.h for the pin/timer choice and what is unverified.
 */

#include "backlight.h"
#include "sound_light.h"

#ifndef EMULATOR_BUILD
#include "at32f403a_407.h"
#include "FreeRTOS.h"
#include "task.h"

/* 1000 counts per period: 0.1 % steps. TMR10 sits on APB2 (AHB 240 MHz / 2),
 * and a timer on a divided APB runs at twice the bus clock: 240 MHz. A
 * different clock tree changes the frequency, never the duty. */
#define BL_PERIOD_COUNTS  1000u
#define BL_TMR_CLK_HZ     240000000u
#define BL_DIV            ((BL_TMR_CLK_HZ / (BL_PERIOD_COUNTS * BACKLIGHT_PWM_HZ)) - 1u)

#define PB8_MASK          (1u << 8)
#define PB8_CFG_SHIFT     0u          /* PB8 is nibble 0 of CFGHR */
#define CFG_OUT_PP_50MHZ  0x3u        /* what main() sets at boot */
#define CFG_AF_PP_50MHZ   0xBu

static void pb8_mode(uint32_t cfg)
{
    /* Read-modify-write of a register other drivers also configure. */
    taskENTER_CRITICAL();
    GPIOB->cfghr = (GPIOB->cfghr & ~(0xFu << PB8_CFG_SHIFT)) | (cfg << PB8_CFG_SHIFT);
    taskEXIT_CRITICAL();
}

static void pwm_start(uint16_t compare)
{
    crm_periph_clock_enable(CRM_TMR10_PERIPH_CLOCK, TRUE);
    tmr_base_init(TMR10, BL_PERIOD_COUNTS - 1u, BL_DIV);
    tmr_cnt_dir_set(TMR10, TMR_COUNT_UP);

    tmr_output_config_type oc;
    tmr_output_default_para_init(&oc);
    oc.oc_mode         = TMR_OUTPUT_CONTROL_PWM_MODE_A;   /* high while CNT < compare */
    oc.oc_polarity     = TMR_OUTPUT_ACTIVE_HIGH;           /* PB8 HIGH = backlight on  */
    oc.oc_idle_state   = FALSE;
    oc.oc_output_state = TRUE;
    tmr_output_channel_config(TMR10, TMR_SELECT_CHANNEL_1, &oc);
    tmr_channel_value_set(TMR10, TMR_SELECT_CHANNEL_1, compare);
    tmr_output_channel_buffer_enable(TMR10, TMR_SELECT_CHANNEL_1, TRUE);
    tmr_period_buffer_enable(TMR10, TRUE);
    tmr_counter_enable(TMR10, TRUE);
}

static void pwm_stop(void)
{
    tmr_counter_enable(TMR10, FALSE);
    crm_periph_clock_enable(CRM_TMR10_PERIPH_CLOCK, FALSE);
}
#endif /* !EMULATOR_BUILD */

/* percent + 1, so the zeroed .bss value means "untouched since boot": main()
 * left PB8 HIGH, i.e. 100 %. */
static uint8_t s_state;

uint8_t backlight_get_percent(void)
{
    return (s_state == 0u) ? 100u : (uint8_t)(s_state - 1u);
}

void backlight_reassert(void)
{
#ifndef EMULATOR_BUILD
    if (s_state == 0u) {
        return;
    }
    const uint8_t pct = (uint8_t)(s_state - 1u);
    const uint32_t want = (pct == 0u || pct >= 100u) ? CFG_OUT_PP_50MHZ : CFG_AF_PP_50MHZ;
    if (((GPIOB->cfghr >> PB8_CFG_SHIFT) & 0xFu) != want) {
        pb8_mode(want);
    }
#endif
}

void backlight_set_percent(uint8_t percent)
{
    if (percent > 100u) percent = 100u;
#ifndef EMULATOR_BUILD
    const uint8_t was = backlight_get_percent();
    const bool was_pwm = (s_state != 0u) && was > 0u && was < 100u;

    if (percent == 0u || percent == 100u) {
        /* Level first, then hand the pin back to GPIO, then stop the timer:
         * the pin never floats and never shows the timer's last level. */
        if (percent == 100u) {
            GPIOB->scr = PB8_MASK;
        } else {
            GPIOB->clr = PB8_MASK;
        }
        pb8_mode(CFG_OUT_PP_50MHZ);
        if (was_pwm) {
            pwm_stop();
        }
    } else {
        const uint16_t compare = sound_light_duty_counts(percent, BL_PERIOD_COUNTS);
        if (was_pwm) {
            tmr_channel_value_set(TMR10, TMR_SELECT_CHANNEL_1, compare);
        } else {
            /* Timer running before the pin is handed over, so the first
             * thing PB8 shows in AF mode is the PWM. */
            pwm_start(compare);
            pb8_mode(CFG_AF_PP_50MHZ);
        }
    }
#endif
    s_state = (uint8_t)(percent + 1u);
}
