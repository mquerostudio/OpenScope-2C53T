/*
 * FNIRSI 2C53T Color Theme System
 *
 * Five built-in themes (see theme.h for the ids, the fold of the old ones and
 * the roles). Colours are RGB565; the comment beside each is the sRGB it was
 * chosen as. tests/test_theme.c prints the full table with contrast ratios.
 */

#include "theme.h"

#include <stddef.h>

static theme_id_t current_theme_id;
const uint16_t *theme_active_palette;

/*
 * Every theme starts from THEME_UNSET in every role and then sets its own:
 * a role a theme forgets stays THEME_UNSET (an unlikely near-black), which
 * tests/test_theme.c refuses. Overriding a designated initializer is exactly
 * the point here, so that warning is off for this table only.
 */
#define THEME_UNSET 0x0821u
#define THEME_UNSET_ROLE(r) .r = THEME_UNSET,
#define THEME_ALL_UNSET THEME_ROLES(THEME_UNSET_ROLE)

#if defined(__clang__)
#pragma clang diagnostic push
#pragma clang diagnostic ignored "-Winitializer-overrides"
#elif defined(__GNUC__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Woverride-init"
#endif

static const theme_t themes[THEME_COUNT] = {
    /* A  Instrument -- neutral near-black, subtle grid with a brighter centre
     * cross, CH1 yellow / CH2 cyan (industry convention), calm blue accent. */
    [THEME_INSTRUMENT] = {
        THEME_ALL_UNSET
        .background      = 0x0841, /* #080A0D near-black */
        .panel_bg        = 0x1904, /* #1C2026 */
        .status_bar_bg   = 0x1904, /* #1C2026 dark grey */
        .grid            = 0x31C7, /* #33383F subtle grey */
        .grid_center     = 0x5B0D, /* #59616C */
        .ch1             = 0xFEC7, /* #FFD83A yellow */
        .ch2             = 0x3EBE, /* #3CD7F0 cyan */
        .trigger         = 0xFC47, /* #FF8A3D orange */
        .cursor          = 0xD47F, /* #D58CFF violet */
        .text_primary    = 0xF7BE, /* #F2F4F7 white */
        .text_secondary  = 0x9D15, /* #98A2AE grey */
        .text_disabled   = 0x5B0D, /* #59616C */
        .highlight       = 0x85BF, /* #82B6FF light blue */
        .accent          = 0x2B39, /* #2D64C8 calm blue */
        .accent_text     = 0xF7BE, /* #F2F4F7 */
        .warning         = 0xFACA, /* #FF5A52 red */
        .caution         = 0xFDA5, /* #FFB628 amber */
        .success         = 0x4ED1, /* #4CD98A green */
        .palette = { 0x0841, 0x1904, 0x31C7, 0x5B0D, 0xFEC7, 0x3EBE, 0xFC47, 0xD47F,
                     0xF7BE, 0x9D15, 0x85BF, 0x2B39, 0xFACA, 0xFDA5, 0x4ED1, 0x0000 },
        .name            = "Instrument",
    },
    /* B  Outdoor -- pure black, clearly visible grid, saturated traces, white
     * text, a white selection bar with black text: for sunlight. */
    [THEME_OUTDOOR] = {
        THEME_ALL_UNSET
        .background      = 0x0000, /* #000000 */
        .panel_bg        = 0x2104, /* #202020 */
        .status_bar_bg   = 0x2104, /* #202020 */
        .grid            = 0x5ACB, /* #5A5A5A */
        .grid_center     = 0xA514, /* #A0A0A0 */
        .ch1             = 0xFFE0, /* #FFFF00 */
        .ch2             = 0x07FF, /* #00FFFF */
        .trigger         = 0xFC00, /* #FF8000 */
        .cursor          = 0xFA1F, /* #FF40FF */
        .text_primary    = 0xFFFF, /* #FFFFFF */
        .text_secondary  = 0xD69A, /* #D0D0D0 */
        .text_disabled   = 0xA514, /* #A0A0A0 */
        .highlight       = 0xFE00, /* #FFC000 */
        .accent          = 0xFFFF, /* #FFFFFF */
        .accent_text     = 0x0000, /* #000000 */
        .warning         = 0xF986, /* #FF3030 */
        .caution         = 0xFE00, /* #FFC000 */
        .success         = 0x47E8, /* #40FF40 */
        .palette = { 0x0000, 0x2104, 0x5ACB, 0xA514, 0xFFE0, 0x07FF, 0xFC00, 0xFA1F,
                     0xFFFF, 0xD69A, 0xFE00, 0xF986, 0x47E8, 0xF800, 0x07E0, 0x001F },
        .name            = "Outdoor",
    },
    /* C  Light -- paper background, dark grey grid, dark blue CH1 and dark
     * magenta-red CH2, dark text: daylight and documentation. */
    [THEME_LIGHT] = {
        THEME_ALL_UNSET
        .background      = 0xF79D, /* #F4F1EA paper */
        .panel_bg        = 0xE6FA, /* #E2DDD2 */
        .status_bar_bg   = 0xE6FA, /* #E2DDD2 */
        .grid            = 0xA4F2, /* #A39E94 */
        .grid_center     = 0x6B4C, /* #6E6A63 dark grey */
        .ch1             = 0x1235, /* #1446A8 dark blue */
        .ch2             = 0xB0CD, /* #B0186A dark magenta-red */
        .trigger         = 0xB2A0, /* #B35400 dark orange */
        .cursor          = 0x6976, /* #6A2CB0 purple */
        .text_primary    = 0x18C3, /* #1A1A1A */
        .text_secondary  = 0x5289, /* #57534C */
        .text_disabled   = 0x6B4C, /* #6E6A63 */
        .highlight       = 0x0AB6, /* #0A55B0 */
        .accent          = 0x1AF7, /* #1F5FBF */
        .accent_text     = 0xF79D, /* #F4F1EA */
        .warning         = 0xC0C3, /* #C01818 */
        .caution         = 0x8AC0, /* #8A5A00 dark amber */
        .success         = 0x1BC6, /* #1E7A32 dark green */
        .palette = { 0xF79D, 0xE6FA, 0xA4F2, 0x6B4C, 0x1235, 0xB0CD, 0xB2A0, 0x6976,
                     0x18C3, 0x5289, 0x0AB6, 0x1AF7, 0xC0C3, 0x8AC0, 0x1BC6, 0x0000 },
        .name            = "Light",
    },
    /* Classic Green -- Tektronix-style (kept from the original four; text
     * secondary raised from #006400 to pass the contrast floor). */
    [THEME_CLASSIC_GREEN] = {
        THEME_ALL_UNSET
        .background      = 0x0000, /* #000000 */
        .panel_bg        = 0x0100, /* #002000 */
        .status_bar_bg   = 0x0100, /* #002000 */
        .grid            = 0x0240, /* #004800 */
        .grid_center     = 0x0360, /* #006C00 */
        .ch1             = 0x07E0, /* #00FF00 */
        .ch2             = 0x07FF, /* #00FFFF */
        .trigger         = 0xFFE0, /* #FFFF00 */
        .cursor          = 0xFFE0, /* #FFFF00 */
        .text_primary    = 0x07E0, /* #00FF00 */
        .text_secondary  = 0x0580, /* #00B000 */
        .text_disabled   = 0x0360, /* #006C00 */
        .highlight       = 0xFFE0, /* #FFFF00 */
        .accent          = 0x0360, /* #006C00 */
        .accent_text     = 0xC7F8, /* #C0FFC0 */
        .warning         = 0xF986, /* #FF3030 */
        .caution         = 0xFFE0, /* #FFFF00 */
        .success         = 0x07E0, /* #00FF00 */
        .palette = { 0x0000, 0x0100, 0x0240, 0x0360, 0x07E0, 0x07FF, 0xFFE0, 0x0580,
                     0xC7F8, 0xF986, 0xFFFF, 0xF800, 0x001F, 0xF81F, 0x8410, 0xFC00 },
        .name            = "Classic Green",
    },
    /* Night Red -- dark environments (kept; text secondary raised from
     * #300000, which was below any readable contrast). */
    [THEME_NIGHT_RED] = {
        THEME_ALL_UNSET
        .background      = 0x0000, /* #000000 */
        .panel_bg        = 0x2000, /* #200000 */
        .status_bar_bg   = 0x2000, /* #200000 */
        .grid            = 0x5800, /* #580000 */
        .grid_center     = 0x7800, /* #780000 */
        .ch1             = 0xF800, /* #FF0000 */
        .ch2             = 0xFBE0, /* #FF7C00 */
        .trigger         = 0xF800, /* #FF0000 */
        .cursor          = 0xFBE0, /* #FF7C00 */
        .text_primary    = 0xF800, /* #FF0000 */
        .text_secondary  = 0xC000, /* #C00000 */
        .text_disabled   = 0x7800, /* #780000 */
        .highlight       = 0xFBE0, /* #FF7C00 */
        .accent          = 0x7800, /* #780000 */
        .accent_text     = 0xFCE8, /* #FF9C40 */
        .warning         = 0xFFE0, /* #FFFF00 (stands out on a red theme) */
        .caution         = 0xFBE0, /* #FF7C00 */
        .success         = 0xFBE0, /* #FF7C00 */
        .palette = { 0x0000, 0x2000, 0x5800, 0x7800, 0xF800, 0xFBE0, 0xC000, 0xFCE8,
                     0xFFE0, 0xFFFF, 0x07E0, 0x001F, 0x07FF, 0xF81F, 0x8410, 0xFC00 },
        .name            = "Night Red",
    },
};

#if defined(__clang__)
#pragma clang diagnostic pop
#elif defined(__GNUC__)
#pragma GCC diagnostic pop
#endif

/* Menu order: the three phase-2 proposals first, so the owner can compare
 * them by stepping the row; then the two kept themes. */
static const uint8_t menu_order[THEME_COUNT] = {
    THEME_INSTRUMENT, THEME_OUTDOOR, THEME_LIGHT, THEME_CLASSIC_GREEN, THEME_NIGHT_RED,
};

void theme_set(theme_id_t id)
{
    if ((unsigned)id >= THEME_COUNT)
        id = THEME_DEFAULT;
    current_theme_id = id;
    theme_active_palette = themes[id].palette;
}

void theme_init(theme_id_t id)
{
    theme_set(id);
}

theme_id_t theme_menu_order(uint8_t pos)
{
    return (pos < THEME_COUNT) ? (theme_id_t)menu_order[pos] : THEME_DEFAULT;
}

uint8_t theme_menu_pos(theme_id_t id)
{
    for (uint8_t i = 0; i < THEME_COUNT; i++)
        if (menu_order[i] == (uint8_t)id) return i;
    return 0;
}

theme_id_t theme_cycle(void)
{
    theme_set(theme_menu_order((uint8_t)((theme_menu_pos(current_theme_id) + 1u) % THEME_COUNT)));
    return current_theme_id;
}

theme_id_t theme_cycle_reverse(void)
{
    theme_set(theme_menu_order((uint8_t)((theme_menu_pos(current_theme_id) + THEME_COUNT - 1u)
                                         % THEME_COUNT)));
    return current_theme_id;
}

const theme_t *theme_get(void)
{
    return &themes[current_theme_id];
}

const theme_t *theme_by_id(theme_id_t id)
{
    return ((unsigned)id < THEME_COUNT) ? &themes[id] : NULL;
}

theme_id_t theme_get_id(void)
{
    return current_theme_id;
}

const char *theme_name(theme_id_t id)
{
    return ((unsigned)id < THEME_COUNT) ? themes[id].name : "?";
}
