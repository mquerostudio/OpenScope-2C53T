/*
 * FNIRSI 2C53T Color Theme System
 *
 * Five built-in themes (UX phase 2, 2026-10-05). All colours are RGB565 for
 * direct use with the ST7789V LCD. Every colour the UI draws should come from
 * a ROLE below; tests/test_theme.c checks that every theme sets every role,
 * that each theme's role colours fit the 16-entry screenshot palette, and the
 * contrast of the (foreground, background) pairs the screens actually draw.
 */

#ifndef THEME_H
#define THEME_H

#include <stdint.h>

/*
 * Theme ids are PERSISTED (device_config_t.theme), so an id never changes
 * meaning. Ids 0..3 were Dark Blue, Classic Green, High Contrast and Night Red
 * before 2026-10-05; the two that the phase-2 proposals replace were FOLDED
 * into them rather than renumbered, so a saved record still lands somewhere
 * sensible:
 *   0  Dark Blue      -> Instrument (A, the default; the same black/yellow/cyan
 *                        family, refined)
 *   1  Classic Green  -> Classic Green (kept)
 *   2  High Contrast  -> Light (C; it was the white-background theme)
 *   3  Night Red      -> Night Red (kept)
 *   4  (new)          -> Outdoor (B)
 * Anything else loads as Instrument (settings_store_apply clamps).
 * The menu lists them in theme_menu_order() order, A/B/C first.
 */
typedef enum {
    THEME_INSTRUMENT = 0,   /* A: neutral near-black, calm blue accent (default) */
    THEME_CLASSIC_GREEN,    /* Tektronix-style green on black */
    THEME_LIGHT,            /* C: paper background, dark traces */
    THEME_NIGHT_RED,        /* Red on black for dark environments */
    THEME_OUTDOOR,          /* B: pure black, saturated, for sunlight */
    THEME_COUNT
} theme_id_t;

/* Old names, kept so a stored id reads the same in code that predates the fold. */
#define THEME_DARK_BLUE     THEME_INSTRUMENT
#define THEME_HIGH_CONTRAST THEME_LIGHT
#define THEME_DEFAULT       THEME_INSTRUMENT

/*
 * The colour roles, in palette order (theme.c builds each theme's screenshot
 * palette from them in this order, so palette[0] is always the background).
 *
 *   background      plot area and full-screen panels
 *   panel_bg        popups, overlays, transient banners
 *   status_bar_bg   top status bar and the bottom state/hint bar
 *   grid            graticule dots
 *   grid_center     graticule centre cross (a step brighter than grid)
 *   ch1, ch2        traces and everything that names a channel
 *   trigger         trigger marker and trigger state
 *   cursor          measurement cursors and their readouts
 *   text_primary    main text
 *   text_secondary  labels, hints, units
 *   text_disabled   rows shown but not available
 *   highlight       emphasised values (menu values, PC, teach/skip states)
 *   accent          the ONE selection/ownership fill: menu selection bar and
 *                   the box around whatever owns the arrows
 *   accent_text     text on accent
 *   warning         errors, FAIL, STOP, LOW battery (text on it: background)
 *   caution         amber: things that are fine but need attention (GEN
 *                   driving the jack, battery <= 30 %, DEMO data)
 *   success         OK / PASS / running
 *
 * Text drawn ON a filled semantic colour (warning, success, highlight,
 * caution) uses `background`; text on `accent` uses `accent_text`.
 */
#define THEME_ROLES(X) \
    X(background)      \
    X(panel_bg)        \
    X(status_bar_bg)   \
    X(grid)            \
    X(grid_center)     \
    X(ch1)             \
    X(ch2)             \
    X(trigger)         \
    X(cursor)          \
    X(text_primary)    \
    X(text_secondary)  \
    X(text_disabled)   \
    X(highlight)       \
    X(accent)          \
    X(accent_text)     \
    X(warning)         \
    X(caution)         \
    X(success)

#define THEME_PALETTE_SIZE 16

/* Every role of every theme starts as this (theme.c) and is then set; a role
 * a theme forgets stays THEME_UNSET, an unlikely near-black that
 * tests/test_theme.c refuses. One definition for both. */
#define THEME_UNSET 0x0821u

typedef struct {
#define THEME_ROLE_FIELD(r) uint16_t r;
    THEME_ROLES(THEME_ROLE_FIELD)
#undef THEME_ROLE_FIELD
    /* The 16 RGB565 colours the LCD shadow quantises to while this theme is
     * active (lcd.c), and therefore the palette of `screen dumpbin` (sent as
     * its SCREENPAL line) and of a saved BMP. Every role colour, deduplicated
     * in role order (palette[0] == background, the colour of a cleared
     * shadow), then generic colours so off-theme pixels (fault screens, the
     * resistor bands, the waterfall ramp) land somewhere near. In flash. */
    uint16_t palette[THEME_PALETTE_SIZE];
    const char *name;
} theme_t;

/* Initialize theme system with the given theme */
void theme_init(theme_id_t id);

/* Switch to a specific theme (out of range -> THEME_DEFAULT) */
void theme_set(theme_id_t id);

/* Cycle to the next/previous theme in MENU order, wrapping around.
 * Returns the new theme ID. */
theme_id_t theme_cycle(void);
theme_id_t theme_cycle_reverse(void);

/* Get pointer to current theme data */
const theme_t *theme_get(void);

/* Any theme's data, NULL out of range (host tests, comparisons). */
const theme_t *theme_by_id(theme_id_t id);

/* Get current theme ID */
theme_id_t theme_get_id(void);

/* Display name of any theme (Menu > Display > Theme), "?" out of range. */
const char *theme_name(theme_id_t id);

/* Menu > Display > Theme lists the themes in this order (A, B, C, then the
 * kept ones); the row's value is the position, the stored setting the id. */
theme_id_t theme_menu_order(uint8_t pos);
uint8_t theme_menu_pos(theme_id_t id);

/* The active theme's 16-entry palette (lcd.c reads it per shadow pixel, so it
 * is a plain pointer, not a call). NULL until theme_init(). */
extern const uint16_t *theme_active_palette;

#endif /* THEME_H */
