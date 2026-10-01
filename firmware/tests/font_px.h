/*
 * Pixel width of a string, computed exactly as src/fonts/font.c
 * font_string_width() does (font.c itself pulls in the LCD driver, so the
 * loop is repeated here). Link the font's generated .c file, e.g.
 * src/fonts/font_small.c, to use it in a host test.
 */
#ifndef TEST_FONT_PX_H
#define TEST_FONT_PX_H

#include <stdint.h>
#include "font.h"

static inline unsigned font_px(const char *str, const font_t *f)
{
    unsigned w = 0;
    for (; *str; str++) {
        uint8_t c = (uint8_t)*str;
        uint8_t idx = (c < f->first_char || c > f->last_char) ? 0xFF : f->charmap[c - f->first_char];
        w += (idx != 0xFF && idx < f->num_glyphs) ? f->advances[idx] : f->height / 3u;
    }
    return w;
}

#endif
