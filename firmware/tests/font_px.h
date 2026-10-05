/*
 * Pixel width of a string, computed exactly as src/fonts/font.c
 * font_string_width() does (font.c itself pulls in the LCD driver, so the
 * loop is repeated here). Link the font's generated .c file, e.g.
 * src/fonts/font_small.c, to use it in a host test.
 */
#ifndef TEST_FONT_PX_H
#define TEST_FONT_PX_H

#include <stdint.h>
#include <stdio.h>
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

/*
 * Run a test body once per font family (Menu > Display > Font, 2026-10-05).
 * `font_small` & co. are macros over the active family (font.h), so every
 * width the body measures -- through font_px(), a local copy of the sum, or
 * the production code's own font_string_width() -- is measured in Classic
 * and then in Modern: a string that fits only one family fails. Leaves the
 * default family (FONT_FAMILY_DEFAULT, Modern) active. Returns non-zero if any pass returned non-zero.
 */
static inline int font_test_each_family(int (*body)(void))
{
    int rc = 0;
    for (uint8_t fam = 0; fam < FONT_FAMILY_COUNT; fam++) {
        font_family_set(fam);
        printf("\n##### font family: %s #####\n", font_family_name(fam));
        if (body() != 0)
            rc = 1;
    }
    font_family_set(FONT_FAMILY_DEFAULT);
    return rc;
}

#endif
