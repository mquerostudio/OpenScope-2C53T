/*
 * OpenScope 2C53T - 1-bit status icons (UX phase 2 round 2, 2026-10-05).
 *
 * A small set of const bitmaps in flash (icons_data.c, generated from the
 * ASCII art in scripts/generate_icons.py), drawn in THEME colours only: the
 * caller passes a role colour, the bitmap carries no colour. Menu > Display >
 * Icons: On is the default (owner's choice, 2026-10-05); Off draws the
 * original text tags and remains as an option. Where an icon alone would be ambiguous the text stays next to it
 * (HOLD, STOP, LOW, the trigger state word).
 *
 * Every icon is at most ICON_MAX_H rows so it fits the 12-row font_small cell
 * it replaces or accompanies; tests/test_icons.c checks the table (sizes,
 * byte counts, ink) and that every icon is drawn somewhere in the UI.
 */

#ifndef ICONS_H
#define ICONS_H

#include <stdbool.h>
#include <stdint.h>

#define ICON_MAX_W 14u
#define ICON_MAX_H 11u

typedef enum {
    ICON_BATTERY = 0,   /* outline; the level is a fill drawn inside it    */
    ICON_BOLT,          /* charging                                        */
    ICON_PC,            /* a USB host has the CDC port (was "PC")          */
    ICON_GEN,           /* the generator drives the GEN jack (was "GEN")   */
    ICON_RUN,           /* acquisition running                             */
    ICON_STOP,          /* acquisition stopped (the word STOP stays)       */
    ICON_EDGE_RISE,     /* trigger edge (was '^')                          */
    ICON_EDGE_FALL,     /* trigger edge (was 'v')                          */
    ICON_COUPLING_AC,   /* channel coupling AC (was " AC")                 */
    ICON_COUPLING_DC,   /* channel coupling DC (was not printed)           */
    ICON_LOCK,          /* meter HOLD locked (the word HOLD stays)         */
    ICON_WARNING,       /* warning: LOW battery, unverified meter function */
    ICON_COUNT
} icon_id_t;

typedef struct {
    uint8_t        w, h;      /* pixels                                     */
    uint8_t        nbytes;    /* sizeof(bits): must be h * ((w + 7) / 8)    */
    const uint8_t *bits;      /* rows, MSB first, each padded to a byte     */
    const char    *name;      /* for tests and docs                         */
} icon_t;

/* icons_data.c (flash). */
extern const icon_t icon_table[ICON_COUNT];

/* Menu > Display > Icons (ui_style.c; persisted as display_icons, whose
 * stored 0 means On, the default -- config.h). */
void icons_set_enabled(bool on);
bool icons_enabled(void);

/* Width of an icon (0 for a bad id). */
static inline uint8_t icon_width(icon_id_t id)
{
    return (id < ICON_COUNT) ? icon_table[id].w : 0u;
}

/* Draw at (x, y); the icon is vertically centred in a `cell_h`-row band
 * starting at y (pass font_small.height to sit on a text line). fg == bg
 * draws only the set pixels; otherwise the whole w x cell_h band is painted
 * (bitmap in fg/bg, the rows above and below it in bg), so an opaque repaint
 * needs no clear first.
 * Returns the icon's width. (icon_draw.c; needs the LCD.) */
uint8_t icon_draw(uint16_t x, uint16_t y, uint8_t cell_h, icon_id_t id,
                  uint16_t fg, uint16_t bg);

#endif /* ICONS_H */
