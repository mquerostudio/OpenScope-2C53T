/*
 * system_ctl.c — orderly power-off, auto power-off tick, backlight level.
 * See system_ctl.h.
 */

#include "system_ctl.h"

#include "auto_shutdown.h"
#include "sound_light.h"
#include "backlight.h"
#include "settings_store.h"
#include "theme.h"
#include "lcd.h"
#include "font.h"
#include "ui.h"
#include "usb_debug.h"
#include "fw_loader.h"
#include "rtt.h"
#include "at32f403a_407.h"

#include "FreeRTOS.h"
#include "task.h"

/* The FreeRTOS tick is 1 kHz (configTICK_RATE_HZ), so ticks are milliseconds;
 * same clock the settings store's settle window runs on. */
static uint32_t now_ms(void)
{
    return (uint32_t)(xTaskGetTickCount() * portTICK_PERIOD_MS);
}

void system_power_off(void)
{
    const theme_t *th = theme_get();
    const uint16_t bg = 0x0010;          /* the POWER overlay's dark background */

    /* Claim the screen, as the POWER hold does before its countdown: the
     * display task repaints live modes every 50 ms tick and would overdraw an
     * inline overlay; ui_modal_active makes it drop all rendering, and the
     * delay lets a frame already in flight finish. The POWER hold arrives
     * here with the screen already claimed. */
    if (!ui_modal_active) {
        ui_modal_active = true;
        vTaskDelay(pdMS_TO_TICKS(120));
    }

    lcd_fill_rect(60, 80, 200, 80, bg);
    font_draw_string_center(160, 110, "Goodbye!", th->success, bg, &font_large);
    vTaskDelay(pdMS_TO_TICKS(500));

    /* Last chance to persist: an orderly power-off is the one place we KNOW
     * the settings are about to stop existing in RAM. Runs behind the
     * "Goodbye!" frame so its SPI2 traffic is invisible to the user, and
     * before the rail drops. */
    (void)settings_store_flush(now_ms());

    /* Drop PC9 LOW — device powers off */
    GPIOC->clr = (1U << 9);

    /* Reached only with USB attached (the rail stays up). */
    while (1) { }
}

void system_note_activity(void)
{
    auto_shutdown_activity(now_ms());
}

static bool power_off_inhibited(void)
{
    return usb_debug_host_port_open() || fw_loader_active() || rtt_host_attached() ||
           ui_modal_active;
}

void system_idle_service(void)
{
    /* The backlight follows the setting: a menu change shows on the pass
     * right after the press, the level restored at boot on the first pass.
     * Comparing first means the pin is touched only when the level moves. */
    const uint8_t want = sound_light_get_brightness();
    if (backlight_get_percent() != want) {
        backlight_set_percent(want);
    }

    if (auto_shutdown_tick(now_ms(), power_off_inhibited())) {
        system_power_off();
    }
}
