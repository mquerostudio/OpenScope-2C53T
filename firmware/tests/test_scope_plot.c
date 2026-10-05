/*
 * Host test for src/ui/scope_plot.h: the scope time view's geometry, the one
 * vertical transform both renderers use, and the cursor layer the live
 * compositor paints per pixel (UX stage 2 findings F2 and F1, 2026-10-05).
 *
 * WHAT THIS PROVES, AND WHAT IT DOES NOT
 * --------------------------------------
 * It runs the exact header scope_ui.c compiles. It proves that no autofit
 * trace lands on a row the badges or the bottom bar cover, that true scale
 * kept its centre and slope (so the V/div labels still mean what they say),
 * that a clipped true-scale trace is flagged, and that the cursor layer's
 * pixels are the ones draw_cursors() always drew (dashes, solid active line,
 * labels glyph for glyph), clipped to the visible band. It does NOT prove the
 * per-pixel chain in draw_scope_live_frame() calls it in the right place, nor
 * anything about the LCD. Bench screenshots do that.
 *
 * Negative controls (each must FAIL the check it targets):
 *   N1  the as-built autofit (anchored at SCOPE_BOT)        -> check 1
 *   N2  a "fix" that also shrinks true scale's band         -> check 2
 *   N3  the old draw_channel_fixed copy (clamp at y_bot)    -> check 3
 *   N4  cursor dash test removed (inactive solid)           -> check 6
 *   N5  h-cursor dash on y instead of x                     -> check 6
 *   N6  a column filter that forgets the labels             -> check 7
 *
 * Build/run:  make -C firmware test-scope-plot
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "scope_plot.h"
#include "font_px.h"   /* font_test_each_family() */


static int checks = 0, failed = 0;

#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        checks++;                                                           \
        if (!(cond)) { failed++; printf("  FAIL: " __VA_ARGS__); printf("\n"); } \
    } while (0)

/* ── records ─────────────────────────────────────────────────────────── */

#define N 320
static uint8_t rec[4][N];
static const char *const rec_name[4] = { "196+-3 noise", "ramp 0..255", "constant 128", "rails 0/255" };

static void make_records(void)
{
    uint32_t lcg = 12345u;
    for (int i = 0; i < N; i++) {
        lcg = lcg * 1103515245u + 12345u;
        rec[0][i] = (uint8_t)(196 + (int)((lcg >> 16) % 7u) - 3);
        rec[1][i] = (uint8_t)(i * 255 / (N - 1));
        rec[2][i] = 128u;
        rec[3][i] = (i & 1) ? 255u : 0u;
    }
}

static void minmax(const uint8_t *r, uint8_t *mn, uint8_t *mx)
{
    *mn = 255; *mx = 0;
    for (int i = 0; i < N; i++) {
        if (r[i] < *mn) *mn = r[i];
        if (r[i] > *mx) *mx = r[i];
    }
}

/* The four band configurations the renderers use (draw_demo_waveform,
 * draw_scope_live_frame), as passed: geometric bottoms. */
typedef struct { const char *name; int16_t top, bot; } band_t;
static const band_t bands[] = {
    { "single",   SCOPE_TOP,       SCOPE_BOT       },
    { "dual CH1", SCOPE_TOP,       SCOPE_MID_Y - 1 },
    { "dual CH2", SCOPE_MID_Y + 1, SCOPE_BOT       },
};
#define NBANDS (int)(sizeof bands / sizeof bands[0])

/* N1: the prep as built before 2026-10-05 (y_bot not clamped). */
static void asbuilt_prep(autofit_t *a, uint8_t mn, uint8_t mx, int16_t yt, int16_t yb)
{
    scope_plot_autofit_prep(a, mn, mx, yt, SCOPE_PLOT_BOT);   /* fill the fields */
    int span = (int)mx - (int)mn; if (span < 8) span = 8;
    a->y_bot = yb; a->y_clip = yb; a->h = (yb - yt) - 3; a->span = span;
}

/* Check 1: every autofit row is visible, and the trace fills its visible band. */
static int autofit_hidden_rows(void (*prep)(autofit_t *, uint8_t, uint8_t, int16_t, int16_t),
                               bool report)
{
    int hidden = 0;
    for (int b = 0; b < NBANDS; b++)
        for (int r = 0; r < 4; r++) {
            uint8_t mn, mx;
            minmax(rec[r], &mn, &mx);
            autofit_t a;
            prep(&a, mn, mx, bands[b].top, bands[b].bot);
            int lo = 9999, hi = -1, below = 0;
            for (int i = 0; i < N; i++) {
                int y = scope_plot_y(&a, rec[r][i]);
                if (y >= SCOPE_PLOT_BOT || y < bands[b].top) below++;
                if (y < lo) lo = y;
                if (y > hi) hi = y;
            }
            hidden += below;
            if (report) {
                const int vis_bot = bands[b].bot < SCOPE_PLOT_BOT ? bands[b].bot : SCOPE_PLOT_BOT;
                CHECK(below == 0, "%s / %s: %d samples on rows >= %d", bands[b].name,
                      rec_name[r], below, SCOPE_PLOT_BOT);
                if (mx - mn >= 8) {
                    CHECK(hi == vis_bot - 2, "%s / %s: minimum at row %d, want %d",
                          bands[b].name, rec_name[r], hi, vis_bot - 2);
                    CHECK(lo <= bands[b].top + 2, "%s / %s: maximum at row %d, want <= %d",
                          bands[b].name, rec_name[r], lo, bands[b].top + 2);
                }
            }
        }
    return hidden;
}

static void check_autofit(void)
{
    printf("1. autofit uses only visible rows and fills them\n");
    autofit_hidden_rows(scope_plot_autofit_prep, true);
    int n1 = autofit_hidden_rows(asbuilt_prep, false);
    CHECK(n1 > 0, "N1: the as-built prep put no sample under the badges -- check 1 is blind");
    printf("   N1 as-built prep: %d samples hidden under the badges (caught)\n", n1);
}

/* Check 2: true scale keeps the geometry the V/div labels assume. */
static int fixed_geometry_errors(void (*prep)(autofit_t *, int16_t, int16_t, uint8_t), bool report)
{
    int bad = 0;
    for (int b = 0; b < NBANDS; b++) {
        autofit_t a;
        prep(&a, bands[b].top, bands[b].bot, 128u);
        const int centre = (bands[b].top + bands[b].bot) / 2;
        const int y128 = scope_plot_y_raw(&a, 128u);
        const int y0 = scope_plot_y_raw(&a, 0u);
        if (y128 != centre) bad++;
        if (y0 - y128 != SCOPE_H / 2) bad++;                 /* 128 counts = half of 206 px */
        if (report) {
            CHECK(y128 == centre, "%s: count 128 at row %d, want the band centre %d",
                  bands[b].name, y128, centre);
            CHECK(y0 - y128 == 103, "%s: 128 counts = %d px, want 103 (206 px / 256 counts)",
                  bands[b].name, y0 - y128);
        }
    }
    return bad;
}

static void shrunk_fixed_prep(autofit_t *a, int16_t yt, int16_t yb, uint8_t c)
{
    scope_plot_fixed_prep(a, yt, yb > SCOPE_PLOT_BOT ? (int16_t)SCOPE_PLOT_BOT : yb, c);
}

static void check_fixed(void)
{
    printf("2. true scale: centre, slope, clip and the off-band flag\n");
    _Static_assert((26 * 256 + SCOPE_H / 2) / SCOPE_H == 32, "206 px / 26 px per div geometry");
    fixed_geometry_errors(scope_plot_fixed_prep, true);
    int n2 = fixed_geometry_errors(shrunk_fixed_prep, false);
    CHECK(n2 > 0, "N2: shrinking true scale's band was not caught");
    printf("   N2 shrunk true-scale band: %d geometry errors (caught)\n", n2);

    for (int b = 0; b < NBANDS; b++) {
        autofit_t a;
        scope_plot_fixed_prep(&a, bands[b].top, bands[b].bot, 128u);
        for (int v = 0; v < 256; v++) {
            int y = scope_plot_y(&a, (uint8_t)v);
            CHECK(y >= bands[b].top && y < SCOPE_PLOT_BOT && y < bands[b].bot,
                  "%s: count %d drawn at row %d", bands[b].name, v, y);
        }
        /* rails: whatever leaves the drawable rows is pinned at that edge
         * and flagged that way; count 0 always leaves at the bottom (the
         * visible bottom is above the geometric one in every band). */
        uint8_t f = scope_plot_offband(&a, 0, 255);
        const bool hi_out = scope_plot_y_raw(&a, 255) < a.y_top;
        const bool lo_out = scope_plot_y_raw(&a, 0) >= a.y_clip;
        CHECK(lo_out, "%s: count 0 is visible in true scale?", bands[b].name);
        CHECK(f == ((hi_out ? SCOPE_OFFBAND_HIGH : 0u) | (lo_out ? SCOPE_OFFBAND_LOW : 0u)),
              "%s: rails flag %u", bands[b].name, f);
        if (lo_out) CHECK(scope_plot_y(&a, 0) == a.y_clip - 1, "%s: count 0 not pinned", bands[b].name);
        if (hi_out) CHECK(scope_plot_y(&a, 255) == a.y_top, "%s: count 255 not pinned", bands[b].name);
        /* a centred small signal: no flag */
        CHECK(scope_plot_offband(&a, 118, 138) == 0u, "%s: centred signal flagged", bands[b].name);
        /* chevron pixels stay inside the drawable rows and the 5-px column */
        for (int y = 0; y < LCD_HEIGHT; y++)
            for (int x = 0; x < 10; x++)
                if (scope_plot_offband_px(&a, f, x, y))
                    CHECK(x < SCOPE_OFFBAND_W && y >= a.y_top && y < a.y_clip,
                          "%s: chevron pixel (%d,%d) outside its band", bands[b].name, x, y);
    }
    /* The bench case of the diagnosis: dual CH2 at 196 counts sits ABOVE its
     * band in true scale, so it is pinned at the band top and flagged high. */
    {
        autofit_t a;
        scope_plot_fixed_prep(&a, SCOPE_MID_Y + 1, SCOPE_BOT, 128u);
        CHECK(scope_plot_offband(&a, 193, 199) == SCOPE_OFFBAND_HIGH,
              "dual CH2 at 196 counts not flagged high");
        int n = 0;
        for (int y = a.y_top; y < a.y_clip; y++)
            for (int x = 0; x < SCOPE_OFFBAND_W; x++)
                n += scope_plot_offband_px(&a, SCOPE_OFFBAND_HIGH, x, y);
        CHECK(n >= 5, "the high chevron has %d pixels", n);
    }
    /* autofit never flags */
    for (int r = 0; r < 4; r++) {
        uint8_t mn, mx;
        minmax(rec[r], &mn, &mx);
        autofit_t a;
        scope_plot_autofit_prep(&a, mn, mx, SCOPE_TOP, SCOPE_BOT);
        CHECK(scope_plot_offband(&a, mn, mx) == 0u, "autofit flagged %s", rec_name[r]);
    }
}

/* Check 3: the full path's fixed transform is THE transform (no second copy). */
static int old_fixed_copy_y(int16_t yt, int16_t yb, uint8_t center, uint8_t v)
{
    int16_t y_mid = (int16_t)((yt + yb) / 2);
    int yy = (int)y_mid - ((int)v - (int)center) * SCOPE_H / 256;
    if (yy < yt) yy = yt;
    if (yy >= yb) yy = yb - 1;
    return yy;
}

static void check_one_transform(void)
{
    printf("3. one fixed transform: no sample below the visible bottom\n");
    int n3 = 0;
    for (int b = 0; b < NBANDS; b++)
        for (int v = 0; v < 256; v++) {
            autofit_t a;
            scope_plot_fixed_prep(&a, bands[b].top, bands[b].bot, 128u);
            const int y = scope_plot_y(&a, (uint8_t)v);
            const int o = old_fixed_copy_y(bands[b].top, bands[b].bot, 128u, (uint8_t)v);
            if (o >= SCOPE_PLOT_BOT) n3++;
            /* where the old copy was visible, the two agree */
            if (o < SCOPE_PLOT_BOT)
                CHECK(y == o, "%s count %d: %d vs old %d", bands[b].name, v, y, o);
        }
    CHECK(n3 > 0, "N3: the old draw_channel_fixed copy never drew under the badges");
    printf("   N3 old copy: %d (band, count) pairs drawn under the badges (caught)\n", n3);
}

/* Check 4: the trigger marker through the same transform stays visible. */
static void check_trigger_marker(void)
{
    printf("4. trigger marker row inside [SCOPE_TOP + 2, TRIG_MARK_BOT]\n");
    for (int b = 0; b < NBANDS; b++)
        for (int r = 0; r < 4; r++) {
            uint8_t mn, mx;
            minmax(rec[r], &mn, &mx);
            autofit_t a;
            scope_plot_autofit_prep(&a, mn, mx, bands[b].top, bands[b].bot);
            for (int code = 0; code < 256; code++) {
                int y = scope_plot_y(&a, (uint8_t)code);
                if (y < SCOPE_TOP + 2) y = SCOPE_TOP + 2;        /* draw_trigger_indicator */
                if (y > TRIG_MARK_BOT) y = TRIG_MARK_BOT;
                CHECK(y + 2 < SCOPE_PLOT_BOT, "%s: marker arrow reaches row %d", bands[b].name, y + 2);
            }
        }
}

/* Check 5: the constant chain. */
static void check_constants(void)
{
    printf("5. constant chain\n");
    CHECK(SCOPE_PLOT_BOT == BADGE_ROW2_Y, "SCOPE_PLOT_BOT != BADGE_ROW2_Y");
#ifndef SCOPE_DEBUG_OVERLAY
    CHECK(CURSOR_SCOPE_BOT + 1 == SCOPE_PLOT_BOT, "CURSOR_SCOPE_BOT + 1 != SCOPE_PLOT_BOT");
    CHECK(SCOPE_PLOT_BOT == 184, "visible bottom moved: %d", SCOPE_PLOT_BOT);
#endif
    CHECK(TRIG_MARK_BOT + 3 == SCOPE_PLOT_BOT, "TRIG_MARK_BOT + 3 != SCOPE_PLOT_BOT");
    CHECK(SCOPE_H == 206, "SCOPE_H %d: the V/div geometry moved", SCOPE_H);
    CHECK(BADGE_ROW_Y + BADGE_H <= SCOPE_BAR_TOP, "badge row 1 runs into the bar");
}

/* ── cursors ─────────────────────────────────────────────────────────── */

#define C_ACT 0xF800u
#define C_IN  0x07E0u

/* Reference: what draw_cursors() drew until 2026-10-05, into a buffer, in
 * its order (V lines, V labels, H lines, H labels), clipped to the visible
 * band; font_draw_char() transcribed (transparent mode). */
static uint16_t ref[LCD_HEIGHT][LCD_WIDTH];
static void ref_px(int x, int y, uint16_t c)
{
    if (x >= 0 && x < LCD_WIDTH && y >= SCOPE_TOP && y < SCOPE_PLOT_BOT) ref[y][x] = c;
}
static void ref_text(int x, int y, const char *s, uint16_t c)
{
    const font_t *f = &font_small;
    for (; *s; s++) {
        uint8_t code = (uint8_t)*s;
        uint8_t idx = (code < f->first_char || code > f->last_char) ? 0xFF : f->charmap[code - f->first_char];
        if (idx == 0xFF || idx >= f->num_glyphs) { x += f->height / 3; continue; }
        int gw = f->widths[idx], bpr = (gw + 7) / 8;
        const uint8_t *g = &f->data[f->offsets[idx]];
        if (x + gw <= LCD_WIDTH && y + f->height <= LCD_HEIGHT)
            for (int r = 0; r < f->height; r++)
                for (int c2 = 0; c2 < gw; c2++)
                    if (g[r * bpr + c2 / 8] & (0x80 >> (c2 % 8))) ref_px(x + c2, y + r, c);
        x += f->advances[idx];
    }
}
static void ref_draw(const scope_cursor_px_t *c)
{
    memset(ref, 0, sizeof ref);
    if (c->mode == CURSOR_OFF) return;
    if (c->mode == CURSOR_VERTICAL || c->mode == CURSOR_BOTH) {
        for (int k = 0; k < 2; k++) {
            int vx = k ? c->v2_x : c->v1_x;
            bool act = c->active == (k ? CURSOR_SEL_V2 : CURSOR_SEL_V1);
            for (int y = SCOPE_TOP; y <= SCOPE_BOT; y++)
                if (act || (y & 7) < 4) ref_px(vx, y, act ? C_ACT : C_IN);
        }
        for (int k = 0; k < 2; k++) {
            int vx = k ? c->v2_x : c->v1_x;
            bool act = c->active == (k ? CURSOR_SEL_V2 : CURSOR_SEL_V1);
            ref_text(vx > 12 ? vx - 10 : 0, SCOPE_TOP, k ? "V2" : "V1", act ? C_ACT : C_IN);
        }
    }
    if (c->mode == CURSOR_HORIZONTAL || c->mode == CURSOR_BOTH) {
        for (int k = 0; k < 2; k++) {
            int hy = k ? c->h2_y : c->h1_y;
            bool act = c->active == (k ? CURSOR_SEL_H2 : CURSOR_SEL_H1);
            for (int x = 0; x < LCD_WIDTH; x++)
                if (act || (x & 7) < 4) ref_px(x, hy, act ? C_ACT : C_IN);
        }
        for (int k = 0; k < 2; k++) {
            int hy = k ? c->h2_y : c->h1_y;
            bool act = c->active == (k ? CURSOR_SEL_H2 : CURSOR_SEL_H1);
            const char *t = k ? "H2" : "H1";
            int w = (int)scope_cursor_text_w(&font_small, t);
            ref_text((LCD_WIDTH - 1) - w, hy > SCOPE_TOP + 2 ? hy - 13 : hy + 2, t, act ? C_ACT : C_IN);
        }
    }
}

typedef enum { CM_REAL, CM_NO_DASH, CM_H_DASH_ON_Y } cmut_t;

static bool cursor_px_mut(cmut_t m, const scope_cursor_px_t *c, int x, int y, uint16_t *out)
{
    bool hit = scope_cursor_px(c, x, y, out);
    if (m == CM_NO_DASH && !hit && (c->mode == CURSOR_VERTICAL || c->mode == CURSOR_BOTH) &&
        (x == c->v1_x || x == c->v2_x) && y >= SCOPE_TOP && y < SCOPE_PLOT_BOT) {
        *out = C_IN; return true;
    }
    if (m == CM_H_DASH_ON_Y && hit && (y == c->h1_y || y == c->h2_y) && x != c->v1_x &&
        x != c->v2_x && *out == C_IN)
        return ((y & 7) < 4) ? hit : false;
    return hit;
}

static int cursor_diffs(cmut_t m, const scope_cursor_px_t *c)
{
    ref_draw(c);
    int d = 0;
    for (int y = 0; y < LCD_HEIGHT; y++)
        for (int x = 0; x < LCD_WIDTH; x++) {
            uint16_t col = 0;
            bool hit = cursor_px_mut(m, c, x, y, &col);
            uint16_t got = hit ? col : 0u;
            if (got != ref[y][x]) d++;
        }
    return d;
}

static scope_cursor_px_t cur(uint8_t mode, uint8_t active, uint16_t v1, uint16_t v2,
                             uint16_t h1, uint16_t h2)
{
    scope_cursor_px_t c = { mode, active, v1, v2, h1, h2, C_ACT, C_IN, &font_small };
    return c;
}

static void check_cursor_pixels(void)
{
    printf("6. cursor pixels = draw_cursors() as it always drew them, clipped at %d\n", SCOPE_PLOT_BOT);
    const scope_cursor_px_t cases[] = {
        cur(CURSOR_VERTICAL,   CURSOR_SEL_V1,  80, 240,  60, 150),
        cur(CURSOR_VERTICAL,   CURSOR_SEL_V2,   5, 319,  60, 150),
        cur(CURSOR_HORIZONTAL, CURSOR_SEL_H1,  80, 240,  18, 183),
        cur(CURSOR_HORIZONTAL, CURSOR_SEL_H2,  80, 240, 100, 101),
        cur(CURSOR_BOTH,       CURSOR_SEL_V1, 160, 161,  20, 182),
        cur(CURSOR_BOTH,       CURSOR_SEL_H2,   0,  12,  21, 130),
    };
    for (unsigned i = 0; i < sizeof cases / sizeof cases[0]; i++) {
        int d = cursor_diffs(CM_REAL, &cases[i]);
        CHECK(d == 0, "case %u (mode %u): %d pixels differ from draw_cursors()", i,
              cases[i].mode, d);
    }
    /* nothing at or below the visible bottom, nothing with cursors off */
    {
        scope_cursor_px_t c = cur(CURSOR_BOTH, CURSOR_SEL_V1, 50, 60, 70, 183);
        scope_cursor_px_t off = c; off.mode = CURSOR_OFF;
        int below = 0, any_off = 0;
        for (int y = 0; y < LCD_HEIGHT; y++)
            for (int x = 0; x < LCD_WIDTH; x++) {
                uint16_t col;
                if (y >= SCOPE_PLOT_BOT && scope_cursor_px(&c, x, y, &col)) below++;
                if (scope_cursor_px(&off, x, y, &col)) any_off++;
            }
        CHECK(below == 0, "%d cursor pixels at or below row %d", below, SCOPE_PLOT_BOT);
        CHECK(any_off == 0, "%d cursor pixels with cursors off", any_off);
    }
    /* the active line is solid, the inactive one dashed 4 on / 4 off */
    {
        scope_cursor_px_t c = cur(CURSOR_VERTICAL, CURSOR_SEL_V1, 100, 200, 0, 0);
        int a = 0, in = 0;
        for (int y = 40; y < 104; y++) {        /* clear of the labels */
            uint16_t col;
            a  += scope_cursor_px(&c, 100, y, &col);
            in += scope_cursor_px(&c, 200, y, &col);
        }
        CHECK(a == 64 && in == 32, "active %d/64 solid, inactive %d/64 dashed (want 32)", a, in);
    }
    int n4 = cursor_diffs(CM_NO_DASH, &cases[0]);
    CHECK(n4 > 0, "N4: an undashed inactive cursor was not caught");
    int n5 = cursor_diffs(CM_H_DASH_ON_Y, &cases[2]);
    CHECK(n5 > 0, "N5: h-cursor dashed on y was not caught");
    printf("   N4 undashed inactive line: %d px differ (caught); N5 h dash on y: %d px (caught)\n",
           n4, n5);
}

/* Check 7: the compositor's column filter never hides a cursor pixel. */
static int col_misses(const scope_cursor_px_t *c, bool labels_forgotten)
{
    int miss = 0;
    for (int x = 0; x < LCD_WIDTH; x++) {
        bool col = scope_cursor_col(c, x);
        if (labels_forgotten && c->mode == CURSOR_VERTICAL)
            col = (x == c->v1_x || x == c->v2_x);
        if (col) continue;
        for (int y = SCOPE_TOP; y < SCOPE_PLOT_BOT; y++) {
            uint16_t k;
            if (scope_cursor_px(c, x, y, &k)) miss++;
        }
    }
    return miss;
}

static void check_cursor_columns(void)
{
    printf("7. column filter covers every cursor pixel\n");
    int n6 = 0;
    for (int mode = 1; mode <= 3; mode++)
        for (int v1 = 0; v1 < LCD_WIDTH; v1 += 7)
            for (int h = SCOPE_TOP; h < SCOPE_PLOT_BOT; h += 23) {
                scope_cursor_px_t c = cur((uint8_t)mode, CURSOR_SEL_V1, (uint16_t)v1,
                                          (uint16_t)(LCD_WIDTH - 1 - v1), (uint16_t)h,
                                          (uint16_t)(SCOPE_PLOT_BOT - 1 - (h - SCOPE_TOP)));
                CHECK(col_misses(&c, false) == 0, "mode %d v1 %d h %d: filter hides pixels",
                      mode, v1, h);
                if (mode == CURSOR_VERTICAL) n6 += col_misses(&c, true);
            }
    CHECK(n6 > 0, "N6: a filter without the labels was not caught");
    printf("   N6 filter without labels: %d hidden pixels (caught)\n", n6);
    CHECK(scope_cursor_text_w(&font_small, "V1") < 16 && scope_cursor_text_w(&font_small, "V2") < 16,
          "a V label is >= 16 px: widen scope_cursor_col()");
}

/* Check 8: scope_text_px agrees with font.c's transparent rendering. */
static void check_text_px(void)
{
    printf("8. scope_text_px = font_draw_char, glyph for glyph\n");
    const char *s = "dV2=~1.23V H1";
    const int x0 = 250, y0 = 40;          /* runs past LCD_WIDTH: clip rule too */
    memset(ref, 0, sizeof ref);
    ref_text(x0, y0, s, 1);
    int d = 0;
    for (int y = y0 - 2; y < y0 + 16; y++)
        for (int x = x0 - 2; x < LCD_WIDTH; x++)
            if (scope_text_px(&font_small, s, x0, y0, x, y) != (ref[y][x] == 1)) d++;
    CHECK(d == 0, "%d pixels differ", d);
}

/* Body of the test, run once per font family (main below). */
static int test_body(void)
{
    printf("scope_plot.h -- visible plot, one transform, cursor layer\n");
    printf("================================================================\n");
    make_records();
    check_autofit();
    check_fixed();
    check_one_transform();
    check_trigger_marker();
    check_constants();
    check_cursor_pixels();
    check_cursor_columns();
    check_text_px();
    printf("================================================================\n");
    if (failed == 0) {
        printf("PASS -- %d checks\n", checks);
        return 0;
    }
    printf("FAIL -- %d of %d checks failed\n", failed, checks);
    return 1;
}

int main(void)
{
    return font_test_each_family(test_body);
}
