/*
 * OpenScope 2C53T - Font families (Menu > Display > Font). See font.h.
 *
 * Flash only. The selected family is one byte owned by src/ui/ui_style.c.
 * No LCD dependency, so host tests link it with the font tables alone.
 */

#include "font.h"

const font_family_t font_family_table[FONT_FAMILY_COUNT] = {
    [FONT_FAMILY_CLASSIC] = { &font_classic_small, &font_classic_medium,
                              &font_classic_large, &font_classic_xlarge, "Classic" },
    [FONT_FAMILY_MODERN]  = { &font_modern_small,  &font_modern_medium,
                              &font_modern_large,  &font_modern_xlarge,  "Modern" },
};

const font_family_t *font_family_by_id(uint8_t id)
{
    return (id < FONT_FAMILY_COUNT) ? &font_family_table[id] : (const font_family_t *)0;
}

const char *font_family_name(uint8_t id)
{
    return (id < FONT_FAMILY_COUNT) ? font_family_table[id].name : "?";
}
