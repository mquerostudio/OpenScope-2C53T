/*
 * OpenScope 2C53T - scope time-view geometry and the vertical transform
 *
 * The pure half of scope_ui.c's plot: the band constants, the one vertical
 * transform both renderers use (autofit and true scale), and the cursor
 * layer the live compositor paints per pixel. No LCD, no FPGA, no RTOS:
 * scope_ui.c includes this, and tests/test_scope_plot.c runs the same code.
 *
 * WHY THE PLOT HAS TWO BOTTOMS (finding F2, UX stage 2, 2026-10-05)
 * ------------------------------------------------------------------
 * SCOPE_BOT (224) is the GEOMETRIC bottom: SCOPE_H = 206 px against 256
 * counts is what makes one 26-px division worth SCOPE_CAL_COUNTS_PER_DIV
 * counts (scope_ui.c asserts it), so the true-scale slope and every V/div
 * label depend on it and it does not move.
 *
 * SCOPE_PLOT_BOT (184, exclusive) is the VISIBLE bottom: rows 184..212 are
 * the badge rows and 213..239 the bottom bar. Until this change the autofit
 * transform was anchored at SCOPE_BOT, so every autofit trace put its minimum
 * at row 222, under the state line: 40 of the 102 rows of a dual CH2 band
 * were hidden, and the full path drew the trace over the badge rows for the
 * length of every repaint.
 *
 *   autofit     a visualisation scale, so it is refitted to the visible band
 *               (y_bot clamped to SCOPE_PLOT_BOT). The cursor reads the span
 *               actually drawn (vband), so dV stays exact.
 *   true scale  keeps its centre and slope (count 128 on the band centre, 26
 *               px per 32 counts) and CLIPS at SCOPE_PLOT_BOT. A trace that
 *               would leave the visible band is pinned at the edge and flagged
 *               (scope_plot_offband), and the renderers draw a chevron, so a
 *               clipped trace is never a plausible flat line.
 */

#ifndef SCOPE_PLOT_H
#define SCOPE_PLOT_H

#include <stdint.h>
#include <stdbool.h>

#include "ui.h"           /* SCOPE_BAR_TOP */
#include "lcd.h"          /* LCD_WIDTH / LCD_HEIGHT (stdint only) */
#include "scope_state.h"  /* CURSOR_SCOPE_BOT, cursor modes */
#include "font.h"         /* font_t, for the cursor labels' pixels */

/* ═══════════════════════════════════════════════════════════════════
 * Geometry
 * ═══════════════════════════════════════════════════════════════════ */

#define SCOPE_TOP       18      /* Below status bar */
#define SCOPE_BOT       (LCD_HEIGHT - 16)  /* geometric bottom: the 206-px transform */
#define SCOPE_H         (SCOPE_BOT - SCOPE_TOP)
#define SCOPE_MID_Y     (SCOPE_TOP + SCOPE_H / 2)
#ifdef SCOPE_DEBUG_OVERLAY
#define SCOPE_DBG_Y     (LCD_HEIGHT - 60)  /* top of the debug strip */
#endif

/* Measurement badge layout */
#define BADGE_W         76
#define BADGE_H         14
#define BADGE_PAD       2
/* Badge rows.
 *
 * BENCH 2026-08-14: with SCOPE_DEBUG_OVERLAY the badges were INVISIBLE, and had
 * been in every build — `-DSCOPE_DEBUG_OVERLAY` is unconditional in the
 * Makefile's C_DEFS, so there was no configuration in which they showed. The
 * overlay's four lines start at SCOPE_DBG_Y (=180) and run to ~219, painting
 * straight over rows that sat at 193 and 208.
 *
 * Debug builds therefore stack the badges ABOVE the debug strip. That costs
 * waveform height, which is the right trade: an overlay build is a bench build,
 * and a measurement you cannot see is worth less than the pixels it hides. */
#ifdef SCOPE_DEBUG_OVERLAY
#define BADGE_ROW_Y     (SCOPE_DBG_Y - BADGE_H - 2)
#define BADGE_ROW2_Y    (BADGE_ROW_Y - BADGE_H - 1)
#else
/* Directly above the two-line bottom bar (ui.h SCOPE_BAR_TOP). Until
 * 2026-10-02 row 1 sat at SCOPE_BOT - BADGE_H - 2 = 208 over a one-line bar;
 * the hint strip needed one more text line, taken here from the bottom of
 * the trace band (9 px), not from the plot geometry. */
#define BADGE_ROW_Y     (SCOPE_BAR_TOP - BADGE_H)
#define BADGE_ROW2_Y    (BADGE_ROW_Y - BADGE_H - 1)
#endif

/* The VISIBLE plot band is [SCOPE_TOP, SCOPE_PLOT_BOT): the upper badge row
 * starts there. Nothing in the time view paints a plot pixel at or below it;
 * the badge, cursor-readout and bottom-bar painters own rows SCOPE_PLOT_BOT..
 * Use this name, never a literal 183/184. */
#define SCOPE_PLOT_BOT  BADGE_ROW2_Y
/* Anything the user steers — the trigger-level marker, the volts cursors —
 * is pinned inside the visible band, so it cannot vanish while its readout
 * keeps changing (review 2026-10-02: H2 at y=187, the level line below the
 * badges). The marker's arrow is 5 rows tall. */
#define TRIG_MARK_BOT   (SCOPE_PLOT_BOT - 3)

/* Off-band chevron (true scale only): 5 px wide at the left edge, in the
 * channel colour, pointing the way the trace left the visible band. */
#define SCOPE_OFFBAND_W 5

/* ═══════════════════════════════════════════════════════════════════
 * THE vertical transform. Both renderers go through this.
 *
 * They did not, until 2026-08-19. The full path autoscaled from the buffer's
 * own min/max while the compositor used a fixed (v-128)/256 about mid-screen,
 * over a shorter band, with the channel position offset applied in one and
 * ignored in the other. Same samples, two different places on the glass — so
 * the trace JUMPED whenever the renderer changed. One copy, two callers.
 * ═══════════════════════════════════════════════════════════════════ */
typedef struct {
    bool    on;
    int16_t y_top, y_bot;   /* the band the transform is centred / fitted in */
    int16_t y_clip;         /* first row the trace may NOT use (<= y_bot)    */
    int     h, span;
    uint8_t mn;
    /* TRUE SCALE (scope_state.h true_scale): a fixed SCOPE_H/256 px per count
     * about `center`, instead of autofit. */
    bool    fixed;
    uint8_t center;
} autofit_t;

#define AUTOFIT_OFF { false, 0, 0, 0, 0, 8, 0, false, 128 }

/* Autofit from the band's own [mn, mx] (the caller merges a mask's extent
 * first). y_bot is clamped to the visible bottom: the fit uses only rows the
 * user can see. */
static inline void scope_plot_autofit_prep(autofit_t *a, uint8_t mn, uint8_t mx,
                                           int16_t y_top, int16_t y_bot)
{
    if (y_bot > SCOPE_PLOT_BOT) y_bot = SCOPE_PLOT_BOT;
    int span = (int)mx - (int)mn;
    if (span < 8) span = 8;                 /* don't zoom pure noise to full band */
    int h = (int)(y_bot - y_top) - 3;       /* usable height, small margin */
    if (h < 4) h = 4;

    a->on     = true;
    a->y_top  = y_top;
    a->y_bot  = y_bot;
    a->y_clip = y_bot;
    a->h      = h;
    a->span   = span;
    a->mn     = mn;
    a->fixed  = false;
    a->center = 128u;
}

/* True scale: the band [y_top, y_bot) sets the CENTRE (so count 128 stays on
 * the graticule) and the slope stays SCOPE_H/256; only the drawable rows stop
 * at the visible bottom. h/span give autofit_counts_per_pixel() 256/SCOPE_H. */
static inline void scope_plot_fixed_prep(autofit_t *a, int16_t y_top, int16_t y_bot,
                                         uint8_t center)
{
    a->on     = true;
    a->y_top  = y_top;
    a->y_bot  = y_bot;
    a->y_clip = (y_bot > SCOPE_PLOT_BOT) ? (int16_t)SCOPE_PLOT_BOT : y_bot;
    a->h      = SCOPE_H;
    a->span   = 256;
    a->mn     = 0;
    a->fixed  = true;
    a->center = center;
}

/* Unclamped row of count v (may be outside the band). */
static inline int scope_plot_y_raw(const autofit_t *a, uint8_t v)
{
    if (a->fixed)
        return (int)(int16_t)((a->y_top + a->y_bot) / 2)
               - ((int)v - (int)a->center) * SCOPE_H / 256;
    return (int)(a->y_bot - 2) - ((int)((int)v - a->mn) * a->h) / a->span;
}

static inline int16_t scope_plot_y(const autofit_t *a, uint8_t v)
{
    int yy = scope_plot_y_raw(a, v);
    if (yy < a->y_top) yy = a->y_top;
    if (yy >= a->y_clip) yy = a->y_clip - 1;
    return (int16_t)yy;
}

/* Which way a record with extremes [mn, mx] leaves the drawable rows:
 * bit 0 = above (high counts pinned at y_top), bit 1 = below (low counts
 * pinned at y_clip - 1). Autofit never clips (it spans y_top+1..y_bot-2). */
#define SCOPE_OFFBAND_HIGH 0x01u
#define SCOPE_OFFBAND_LOW  0x02u
static inline uint8_t scope_plot_offband(const autofit_t *a, uint8_t mn, uint8_t mx)
{
    if (!a->on) return 0u;
    uint8_t f = 0u;
    if (scope_plot_y_raw(a, mx) < a->y_top)   f |= SCOPE_OFFBAND_HIGH;
    if (scope_plot_y_raw(a, mn) >= a->y_clip) f |= SCOPE_OFFBAND_LOW;
    return f;
}

/* Is (x, y) a pixel of the off-band chevron(s) of a band? The high one
 * points up with its tip at y_top + 2, the low one down with its tip at
 * y_clip - 3 (both inside the band, so the compositor reaches them). */
static inline bool scope_plot_offband_px(const autofit_t *a, uint8_t flags,
                                         int x, int y)
{
    if (flags == 0u || x < 0 || x >= SCOPE_OFFBAND_W) return false;
    const int dx = (x > 2) ? x - 2 : 2 - x;          /* 0 at the centre column */
    if (flags & SCOPE_OFFBAND_HIGH) {
        const int tip = a->y_top + 2;
        if (y - tip >= dx && y - tip <= 2) return true;      /* ^ */
    }
    if (flags & SCOPE_OFFBAND_LOW) {
        const int tip = a->y_clip - 3;
        if (tip - y >= dx && tip - y <= 2) return true;      /* v */
    }
    return false;
}

/* ═══════════════════════════════════════════════════════════════════
 * Cursor layer, per pixel (finding F1)
 *
 * The live compositor recomputes every pixel of the band each frame, so the
 * cursors must be a term of that per-pixel decision rather than a layer drawn
 * on top (a layer would be wiped by the next column and redrawn: a strobe).
 * draw_cursors() on the full path and the compositor both come through here,
 * so the two renderers cannot draw different cursors.
 *
 * Z-order, top first: H labels, H lines, V labels, V lines (draw_cursors'
 * drawing order, which the host test replays pixel for pixel).
 * Lines run SCOPE_TOP..SCOPE_PLOT_BOT-1; inactive lines are dashed, 4 on 4
 * off (y & 7 for vertical, x & 7 for horizontal); the active one is solid.
 * ═══════════════════════════════════════════════════════════════════ */
typedef struct {
    uint8_t  mode;          /* cursor_mode_t */
    uint8_t  active;        /* cursor_sel_t  */
    uint16_t v1_x, v2_x, h1_y, h2_y;
    uint16_t c_active, c_inactive;
    const font_t *font;     /* label font (font_small); NULL = no labels */
} scope_cursor_px_t;

/* The labels' anchors, exactly where draw_cursors() has always put them. */
static inline uint16_t scope_cursor_vlabel_x(uint16_t vx)
{
    return (uint16_t)(vx > 12u ? vx - 10u : 0u);
}
static inline uint16_t scope_cursor_hlabel_y(uint16_t hy)
{
    return (uint16_t)(hy > SCOPE_TOP + 2 ? hy - 13u : hy + 2u);
}

/* Foreground test for one pixel of `s` drawn at (x0, y0) in font f, with
 * font.c's rules: glyph cell = width x height, MSB-first rows, a glyph that
 * would cross LCD_WIDTH is skipped (its advance still counts), unknown
 * characters advance height/3. */
static inline bool scope_text_px(const font_t *f, const char *s, int x0, int y0,
                                 int x, int y)
{
    if (f == NULL || y < y0 || y >= y0 + (int)f->height || x < x0) return false;
    if (y0 + (int)f->height > LCD_HEIGHT) return false;
    int cx = x0;
    for (; *s != '\0' && cx < LCD_WIDTH; s++) {
        const uint8_t code = (uint8_t)*s;
        const uint8_t idx = (code < f->first_char || code > f->last_char)
                            ? 0xFFu : f->charmap[code - f->first_char];
        if (idx == 0xFFu || idx >= f->num_glyphs) { cx += f->height / 3u; continue; }
        const int gw = f->widths[idx];
        if (x >= cx && x < cx + gw && cx + gw <= LCD_WIDTH) {
            const int col = x - cx, row = y - y0;
            const uint8_t *g = &f->data[f->offsets[idx]] + row * ((gw + 7) / 8);
            return (g[col / 8] & (0x80u >> (col % 8))) != 0u;
        }
        cx += f->advances[idx];
        if (x < cx) return false;
    }
    return false;
}

static inline uint16_t scope_cursor_text_w(const font_t *f, const char *s)
{
    uint16_t w = 0;
    for (; *s; s++) {
        const uint8_t code = (uint8_t)*s;
        const uint8_t idx = (code < f->first_char || code > f->last_char)
                            ? 0xFFu : f->charmap[code - f->first_char];
        w = (uint16_t)(w + ((idx != 0xFFu && idx < f->num_glyphs) ? f->advances[idx]
                                                                  : f->height / 3u));
    }
    return w;
}

/* The cursor colour of pixel (x, y), or false when no cursor covers it. */
static inline bool scope_cursor_px(const scope_cursor_px_t *c, int x, int y,
                                   uint16_t *out)
{
    if (c->mode == CURSOR_OFF || y < SCOPE_TOP || y >= SCOPE_PLOT_BOT) return false;
    const bool vc = (c->mode == CURSOR_VERTICAL || c->mode == CURSOR_BOTH);
    const bool hc = (c->mode == CURSOR_HORIZONTAL || c->mode == CURSOR_BOTH);

    /* draw_cursors()' order, later wins: V lines, V labels, H lines, H labels
     * (each pair second over first). Tested top-down here. */
    if (hc) {
        if (c->font != NULL) {
            for (int k = 1; k >= 0; k--) {
                const uint16_t hy = k ? c->h2_y : c->h1_y;
                const char *t = k ? "H2" : "H1";
                const bool act = (c->active == (k ? CURSOR_SEL_H2 : CURSOR_SEL_H1));
                const int lx = (LCD_WIDTH - 1) - (int)scope_cursor_text_w(c->font, t);
                if (scope_text_px(c->font, t, lx < 0 ? 0 : lx, scope_cursor_hlabel_y(hy), x, y)) {
                    *out = act ? c->c_active : c->c_inactive;
                    return true;
                }
            }
        }
        for (int k = 1; k >= 0; k--) {
            const uint16_t hy = k ? c->h2_y : c->h1_y;
            const bool act = (c->active == (k ? CURSOR_SEL_H2 : CURSOR_SEL_H1));
            if (y == (int)hy && (act || (x & 7) < 4)) {
                *out = act ? c->c_active : c->c_inactive;
                return true;
            }
        }
    }
    if (vc) {
        if (c->font != NULL) {
            for (int k = 1; k >= 0; k--) {
                const uint16_t vx = k ? c->v2_x : c->v1_x;
                const bool act = (c->active == (k ? CURSOR_SEL_V2 : CURSOR_SEL_V1));
                if (scope_text_px(c->font, k ? "V2" : "V1", scope_cursor_vlabel_x(vx),
                                  SCOPE_TOP, x, y)) {
                    *out = act ? c->c_active : c->c_inactive;
                    return true;
                }
            }
        }
        for (int k = 1; k >= 0; k--) {
            const uint16_t vx = k ? c->v2_x : c->v1_x;
            const bool act = (c->active == (k ? CURSOR_SEL_V2 : CURSOR_SEL_V1));
            if (x == (int)vx && (act || (y & 7) < 4)) {
                *out = act ? c->c_active : c->c_inactive;
                return true;
            }
        }
    }
    return false;
}

/* Does column x carry any cursor pixel at all? Lets the compositor skip the
 * per-pixel test on the ~300 columns that have none (the H lines span every
 * column, so with H cursors on every column qualifies). */
static inline bool scope_cursor_col(const scope_cursor_px_t *c, int x)
{
    if (c->mode == CURSOR_OFF) return false;
    if (c->mode != CURSOR_VERTICAL) return true;
    const int w = 16;    /* "V1"/"V2" in font_small are < 16 px */
    for (int k = 0; k < 2; k++) {
        const int vx = k ? c->v2_x : c->v1_x;
        const int lx = scope_cursor_vlabel_x((uint16_t)vx);
        if (x == vx || (x >= lx && x < lx + w)) return true;
    }
    return false;
}

#endif /* SCOPE_PLOT_H */
