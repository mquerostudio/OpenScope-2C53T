/*
 * OpenScope 2C53T - The two display-style switches of Menu > Display:
 * Font (Classic / Modern, font.h) and Icons (Off / On, icons.h).
 *
 * UX phase 2 round 2 (2026-10-05): the owner approved Modern + icons as the
 * DEFAULT look; Classic and text tags (Off) remain as options. Both are
 * persisted (device_config_t.display_font / display_icons, the old 22-23
 * padding, whose stored 0 means this default -- config.h). The RAM
 * defaults below match it, so the frames drawn before the settings are
 * applied already have the default look. This file holds only the two bytes and their clamping setters,
 * so settings_store.c (and its host tests) can set them without linking a
 * font table or a bitmap. RAM: 2 bytes.
 */

#include "font.h"
#include "icons.h"

uint8_t font_family_current = FONT_FAMILY_DEFAULT;
static uint8_t s_icons_on = 1u;     /* icons On by default */

void font_family_set(uint8_t id)
{
    font_family_current = (id < FONT_FAMILY_COUNT) ? id : (uint8_t)FONT_FAMILY_DEFAULT;
}

uint8_t font_family_get(void)
{
    return font_family_current;
}

void icons_set_enabled(bool on)
{
    s_icons_on = on ? 1u : 0u;
}

bool icons_enabled(void)
{
    return s_icons_on != 0u;
}
