/*
 * safe_mode.c — crash-loop breaker. See safe_mode.h and
 * docs/ux-phase-1/safe-boot.md.
 *
 * Two halves:
 *   - the crash streak: an 8-byte .noinit record that every fatal path bumps
 *     just before it resets (fault.c fault_stop_or_reset()) and a healthy boot
 *     clears after SAFE_BOOT_HEALTHY_S seconds. Policy and trust rule are in
 *     util/safe_boot.c (host-tested); this file only loads and stores it.
 *   - safe mode itself: when the streak says the last SAFE_BOOT_THRESHOLD
 *     boots each crashed early, main() hands over here right after the clock
 *     tree is up, and this brings up the USB CDC shell and nothing else.
 *
 * WHAT SAFE MODE STARTS, AND WHY EACH IS NEEDED
 * -----------------------------------------------
 * The job is to keep scripts/cdc_flash.py working: `fwload <size> <crc> [a|b]`,
 * a raw image stream, `fwapply` (or `fwswap a|b`). Traced from the source:
 *   - clocks: main() already ran system_clock_config() — the USB clock comes
 *     from the 48 MHz HICK with ACC trim (usb_debug_init), and delay_ms(),
 *     usb_delay_*() and the FreeRTOS tick all assume the 240 MHz core.
 *   - PC9 power hold: already HIGH (first lines of main()). fwl_ram_install()
 *     re-asserts it before it erases anything.
 *   - flash_fs_init(): creates the W25Q mutex. Every flash_fs_raw_* call the
 *     loader reaches (through the flash_regions layer, bound lazily by
 *     fw_loader.c) returns ERR_MUTEX without it, so fwload would fail at the
 *     first erase. SPI2 + PB12/13/14/15 are configured lazily by
 *     flash_fs_raw_spi_init_once() on that first call, and fwl_ram_install()
 *     drives the same SPI2 registers directly.
 *   - usb_debug_init() + usb_debug_create_task(): the CDC device and the shell
 *     task, which owns fw_loader's RX routing and lends it its scratch buffer.
 *   - the FreeRTOS scheduler: the shell task blocks on vTaskDelay, the loader's
 *     timeouts age per shell-loop pass, flash_fs takes a mutex.
 * Plus, for whoever finds the unit: the LCD and its backlight, painted once.
 *
 * Deliberately NOT started: FPGA config, ADC/battery monitor, button scan,
 * settings restore, DAC/siggen, meter tasks, display/input tasks, the health
 * timer and the IWDG (a guest build never arms it). The shell refuses every
 * command that would reach any of those (SC_SAFE in usb_debug.c). The remote
 * protocol's providers read RAM only and answer WRONG_MODE / NO_DATA.
 */

#include "safe_mode.h"

#if FAULT_RESET_ON_FAULT

#include "safe_boot.h"
#include "fault.h"
#include "at32f403a_407.h"
#include "FreeRTOS.h"
#include "task.h"
#include "lcd.h"
#include "flash_fs.h"
#include "usb_debug.h"

#include <stdio.h>

/* .noinit is NOLOAD: startup neither zeroes nor loads it, so the count
 * survives SYSRESETREQ and the pinhole reset (EXP-65 measured the same for
 * g_usb_ev through the factory IAP), and is noise after a power cycle, which
 * the trust rule reads as "no streak". Linked after fault.o (Makefile
 * C_SOURCES order), so it lands after g_usb_ev and g_fault and does not move
 * either of them within the section. Non-static so nm gives its address for
 * an SWD read. Volatile: the fault handler writes it. */
volatile safe_boot_streak_t g_boot_streak __attribute__((section(".noinit")));

/* 0 on a normal boot; the streak that caused entry in safe mode (saturated to
 * 255 by the record itself). The only new .bss. */
static uint8_t s_entry_streak;

static safe_boot_streak_t streak_load(void)
{
    safe_boot_streak_t s;
    s.count = g_boot_streak.count;
    s.check = g_boot_streak.check;
    return s;
}

/* A reset between the two stores leaves count and check disagreeing, which
 * the trust rule reads as "no streak": a torn update can lose a count, never
 * invent one. */
static void streak_store(safe_boot_streak_t s)
{
    g_boot_streak.count = s.count;
    g_boot_streak.check = s.check;
}

void safe_mode_note_crash(void)
{
    streak_store(safe_boot_after_crash(streak_load()));
}

void safe_mode_healthy_tick(uint32_t uptime_s)
{
    /* Runs on the timer task. Nothing below it can interleave a write: a
     * fatal path that preempts this resets and never returns here. */
    safe_boot_streak_t s = streak_load();
    if (safe_boot_should_clear(s, uptime_s)) {
        streak_store(safe_boot_encode(0u));
    }
}

bool safe_mode_active(void)            { return s_entry_streak != 0u; }
uint32_t safe_mode_entry_streak(void)  { return s_entry_streak; }
uint32_t safe_mode_streak_now(void)    { return safe_boot_count(streak_load()); }

/* ── LCD ─────────────────────────────────────────────────────────────── */

/* A copy of main.c's inline LCD bring-up ("proven hwtest approach"), in the
 * same order with the same values and delays: PD0,1,4,5,7..12,14,15 and
 * PE7..15 as AF push-pull 50 MHz for the EXMC bus; EXMC bank 1 SNCTL=0x5010
 * (16-bit SRAM mode, write enable, extended mode) then enabled, read timing
 * 0x02020424, write timing 0x00000202; ST7789V software reset, sleep out,
 * MADCTL=0xA0 (landscape), COLMOD=0x55 (RGB565), display on.
 *
 * Copied rather than shared because it is the only bring-up proven on this
 * panel (lcd.c's lcd_init() has never run on hardware and differs: no PD11),
 * and because main.c is being reworked on another branch at the same time.
 * Fold both into one function once that lands. Takes ~0.5 s of delays. */
static void sm_gpio_af_pp_50mhz(uint32_t port_base, uint8_t pin)
{
    volatile uint32_t *r = (volatile uint32_t *)(port_base + (pin < 8u ? 0x00u : 0x04u));
    uint32_t shift = (uint32_t)(pin & 7u) * 4u;
    uint32_t v = *r;
    v &= ~(0xFu << shift);
    v |= ((3u | (2u << 2)) << shift);   /* MODE=11 (50 MHz), CNF=10 (AF push-pull) */
    *r = v;
}

static void sm_lcd_bringup(void)
{
    static const uint8_t pd_pins[] = { 0, 1, 4, 5, 7, 8, 9, 10, 11, 12, 14, 15 };

    for (uint32_t i = 0; i < sizeof(pd_pins); i++) {
        sm_gpio_af_pp_50mhz(0x40011400u, pd_pins[i]);      /* GPIOD */
    }
    for (uint8_t pin = 7; pin <= 15; pin++) {
        sm_gpio_af_pp_50mhz(0x40011800u, pin);             /* GPIOE */
    }

    *(volatile uint32_t *)0xA0000000u = 0x00005010u;
    *(volatile uint32_t *)0xA0000004u = 0x02020424u;
    *(volatile uint32_t *)0xA0000104u = 0x00000202u;
    *(volatile uint32_t *)0xA0000000u |= 0x0001u;
    delay_ms(50);

    lcd_write_cmd(0x01);   /* software reset */
    delay_ms(200);
    lcd_write_cmd(0x11);   /* sleep out */
    delay_ms(200);
    lcd_write_cmd(0x36);   /* MADCTL: landscape, flipped */
    delay_ms(1);
    lcd_write_data8(0xA0);
    delay_ms(10);
    lcd_write_cmd(0x3A);   /* pixel format: 16 bit */
    delay_ms(1);
    lcd_write_data8(0x55);
    delay_ms(10);
    lcd_write_cmd(0x29);   /* display on */
    delay_ms(50);
}

/* 8x16 font, x = 8: at most 39 characters per line. */
static void sm_paint(void)
{
    char line[48];
    uint16_t y = 8;

    lcd_clear(COLOR_BLACK);
    lcd_draw_string(8, y, "SAFE MODE", COLOR_YELLOW, COLOR_BLACK);           y += 24;
    snprintf(line, sizeof(line), "%u crashing boots in a row (<%us).",
             (unsigned)s_entry_streak, (unsigned)SAFE_BOOT_HEALTHY_S);
    lcd_draw_string(8, y, line, COLOR_WHITE, COLOR_BLACK);                   y += 16;
    lcd_draw_string(8, y, "USB shell only. App, FPGA, buttons and", COLOR_WHITE, COLOR_BLACK); y += 16;
    lcd_draw_string(8, y, "battery monitor are NOT running.", COLOR_WHITE, COLOR_BLACK);       y += 24;
    lcd_draw_string(8, y, "Reinstall firmware over USB", COLOR_WHITE, COLOR_BLACK);            y += 16;
    lcd_draw_string(8, y, "(scripts/cdc_flash.py, or fwswap),", COLOR_WHITE, COLOR_BLACK);     y += 16;
    lcd_draw_string(8, y, "or pinhole reset / power cycle to", COLOR_WHITE, COLOR_BLACK);      y += 16;
    lcd_draw_string(8, y, "try a normal boot again.", COLOR_WHITE, COLOR_BLACK);               y += 24;

    /* g_fault survives until the next fault overwrites it, so it may predate
     * this loop (an assert or a hook writes no record). Say so. */
    if (fault_have_previous()) {
        lcd_draw_string(8, y, "Last recorded fault (may be older):", COLOR_GRAY, COLOR_BLACK); y += 16;
        lcd_draw_string(0, y, fault_previous_summary(), COLOR_GRAY, COLOR_BLACK);  /* wraps at 40 */
    } else {
        lcd_draw_string(8, y, "No fault record: assert/stack/heap?", COLOR_GRAY, COLOR_BLACK);
    }
}

/* ── Safe mode ───────────────────────────────────────────────────────── */

static void __attribute__((noreturn)) sm_run(void)
{
    /* The clocks main() enables next. GPIOB/IOMUX also carry SPI2 and PB8;
     * GPIOD/GPIOE/XMC carry the LCD bus. GPIOA is enabled as main() does;
     * nothing in safe mode is known to need it. */
    crm_periph_clock_enable(CRM_GPIOA_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOB_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOD_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_GPIOE_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_IOMUX_PERIPH_CLOCK, TRUE);
    crm_periph_clock_enable(CRM_XMC_PERIPH_CLOCK, TRUE);

    /* PB8 = backlight: dark until the message is painted, as main() does, so
     * the panel's uninitialised GRAM is never lit. */
    GPIOB->cfghr = (GPIOB->cfghr & ~(0xFu << 0)) | (0x3u << 0);   /* PB8 push-pull 50 MHz */
    GPIOB->clr = 1u << 8;
    sm_lcd_bringup();
    sm_paint();
    GPIOB->scr = 1u << 8;

    (void)flash_fs_init();
    usb_debug_init();
    usb_debug_create_task();

    vTaskStartScheduler();

    /* Only reached if the scheduler could not allocate its idle/timer tasks.
     * Count it like any other crash and reset: the next boot retries
     * normally, and two more crashes bring safe mode back. */
    fault_stop_or_reset();
}

void safe_mode_boot_gate(void)
{
    safe_boot_verdict_t v = safe_boot_at_boot(streak_load());
    if (!v.enter) {
        return;
    }
    /* Consume BEFORE anything else runs: whatever happens next — fwapply's
     * reset, a pinhole reset, a crash inside safe mode — the following boot
     * tries the installed image normally. */
    streak_store(v.next);
    s_entry_streak = (uint8_t)(v.streak > 255u ? 255u : v.streak);
    sm_run();
}

#endif /* FAULT_RESET_ON_FAULT */
