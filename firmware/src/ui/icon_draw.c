/*
 * OpenScope 2C53T - Draw a 1-bit icon (icons.h). Same two paths as
 * font_draw_char(): opaque through one LCD window, or transparent per pixel.
 */

#include "icons.h"
#include "lcd.h"

uint8_t icon_draw(uint16_t x, uint16_t y, uint8_t cell_h, icon_id_t id,
                  uint16_t fg, uint16_t bg)
{
    if (id >= ICON_COUNT)
        return 0u;
    const icon_t *ic = &icon_table[id];
    const uint8_t bpr = (uint8_t)((ic->w + 7u) / 8u);
    const uint16_t top = (uint16_t)(y + ((cell_h > ic->h) ? (cell_h - ic->h) / 2u : 0u));

    if (x + ic->w > LCD_WIDTH || top + ic->h > LCD_HEIGHT)
        return ic->w;

    if (fg == bg) {
        for (uint8_t r = 0; r < ic->h; r++)
            for (uint8_t c = 0; c < ic->w; c++)
                if (ic->bits[r * bpr + c / 8u] & (0x80u >> (c % 8u)))
                    lcd_set_pixel((uint16_t)(x + c), (uint16_t)(top + r), fg);
    } else {
        /* Opaque: the whole cell column band is written, the rows above and
         * below the bitmap in bg, so a repaint needs no clear first. */
        if (top > y)
            lcd_fill_rect(x, y, ic->w, (uint16_t)(top - y), bg);
        if (cell_h > ic->h && (uint16_t)(y + cell_h) > (uint16_t)(top + ic->h))
            lcd_fill_rect(x, (uint16_t)(top + ic->h), ic->w,
                          (uint16_t)(y + cell_h - top - ic->h), bg);
        lcd_set_window(x, top, ic->w, ic->h);
        for (uint8_t r = 0; r < ic->h; r++)
            for (uint8_t c = 0; c < ic->w; c++)
                lcd_write_data((ic->bits[r * bpr + c / 8u] & (0x80u >> (c % 8u))) ? fg : bg);
    }
    return ic->w;
}
