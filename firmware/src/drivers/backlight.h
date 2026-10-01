/*
 * backlight.h — LCD backlight on PB8: full, off, or PWM-dimmed.
 *
 * WHICH TIMER: PB8 carries TMR10_CH1 with no IOMUX remap (Artery's own
 * at_start_f403a example "pwm_output_tmr10" drives PB8 that way) and also
 * TMR4_CH3 in TMR4's default mapping. TMR10 is used here: nothing in this
 * firmware touches it, its interrupt line is shared with TMR1 overflow but no
 * TMR10 interrupt is enabled, and it keeps the backlight independent of TMR4,
 * whose CH4 is the piezo on PB9 (issue #25) — a future tone driver can change
 * TMR4's period without changing the backlight's. Stock leaves PB8 in AF
 * push-pull and dims it (fpga.c, Exp E), so the panel's driver is known to
 * accept PWM; the frequency stock uses is not known. TMR4 must stay on its
 * default mux: its remap moves CH1..4 to PD12..15, the EXMC/LCD pins.
 *
 * Hardware PWM, no interrupt, no task: it costs the CPU nothing and cannot
 * disturb acquisition.
 *
 * 100 % is not PWM: PB8 goes back to a plain push-pull output driven HIGH with
 * the timer stopped — exactly the pin state main() sets at boot and every
 * build before this one ran with. So a unit that never picks a lower level
 * runs the backlight exactly as before.
 *
 * UNVERIFIED ON HARDWARE as of 2026-10-02 (written without a unit): the
 * frequency, the dimming curve and flicker. Check on unit #3 before relying on
 * it; BACKLIGHT_PWM_HZ is the knob if the panel flickers, whines or does not
 * dim evenly.
 */
#ifndef BACKLIGHT_H
#define BACKLIGHT_H

#include <stdint.h>

#ifndef BACKLIGHT_PWM_HZ
#define BACKLIGHT_PWM_HZ  20000u     /* inaudible; Artery's example runs ~36 kHz */
#endif

/* 0 = dark (PB8 LOW), >= 100 = full (PB8 HIGH, timer off), else PWM duty.
 * Any task, but the input task is the only caller (system_ctl.c). */
void backlight_set_percent(uint8_t percent);

/* What the pin is doing now, in the same terms; 100 until the first call
 * (main() leaves PB8 HIGH after the splash). */
uint8_t backlight_get_percent(void);

/* Put PB8's pin mode back if another driver clobbered it. GPIOB->cfghr also
 * holds PB9..PB11, which fpga.c and the bench shell reconfigure with a
 * non-atomic gpio_init() read-modify-write from other tasks; if this task
 * changes PB8's nibble between that read and that write, the stale nibble is
 * written back (a PWM backlight then shows the pin's plain output level, full
 * brightness). Cheap — one register read when nothing is wrong — so the input
 * task calls it on every pass (system_ctl.c) and a clobber heals within
 * 100 ms. Does nothing until backlight_set_percent() has first run, since
 * until then main()'s own setup is the state to keep. */
void backlight_reassert(void);

#endif /* BACKLIGHT_H */
