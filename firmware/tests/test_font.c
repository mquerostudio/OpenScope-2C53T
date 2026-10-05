/*
 * Test: Font system - struct integrity and string width calculation, for BOTH
 * families (Menu > Display > Font: Classic and Modern, 2026-10-05).
 *
 *   - every table well-formed: charmap indices in range, offsets packed
 *     glyph after glyph (offset[i+1] - offset[i] == height * bytes_per_row),
 *     advance >= width, every non-space glyph has ink;
 *   - the two families share the cell: same height, same baseline row per
 *     size (the last ink row of 'H'), same character coverage (xlarge is the
 *     25-char digits subset in both) -- so switching moves no layout;
 *   - Modern digits are tabular (one advance for 0-9) so readouts do not
 *     jitter; NEGATIVE CONTROL: the checker must reject Classic small, whose
 *     '1' is narrower than its '0';
 *   - NEGATIVE CONTROL for the table checker: a hand-broken copy of a font
 *     (one offset off by one byte) must be rejected;
 *   - the family switch: the font_small macro follows font_family_set(), an
 *     out-of-range id falls back to the default (Modern since 2026-10-05),
 *     the names are the menu's.
 *
 * Run: make test-font
 */

#include <stdio.h>
#include <string.h>

/* Stub out LCD functions since we're testing font logic only */
#define LCD_WIDTH  320
#define LCD_HEIGHT 240
/* The stubs count what reaches the panel so a test can tell "drew the whole
 * string" from "returned a plausible width". Opaque draws go through
 * lcd_set_window + lcd_write_data; transparent ones through lcd_set_pixel. */
static unsigned long px_writes = 0;
static unsigned short px_max_x = 0;
static unsigned short win_x = 0, win_w = 0;
void lcd_set_pixel(unsigned short x, unsigned short y, unsigned short c) { (void)y; (void)c; px_writes++; if (x > px_max_x) px_max_x = x; }
void lcd_set_window(unsigned short x, unsigned short y, unsigned short w, unsigned short h) { (void)y; (void)h; win_x = x; win_w = w; if (w && x + w - 1 > px_max_x) px_max_x = x + w - 1; }
void lcd_write_data(unsigned short d) { (void)d; px_writes++; }
static void px_reset(void) { px_writes = 0; px_max_x = 0; win_x = win_w = 0; }

#include "font.h"

static int tests_run = 0;
static int tests_passed = 0;

#define TEST(name) do { tests_run++; printf("  %-40s ", name); } while(0)
#define PASS() do { tests_passed++; printf("PASS\n"); } while(0)
#define FAIL(msg) printf("FAIL: %s\n", msg)
#define ASSERT(cond, msg) do { if (cond) { PASS(); } else { FAIL(msg); } } while(0)

static void test_font_struct(const font_t *f, const char *name, int expected_height)
{
    char buf[80];

    snprintf(buf, sizeof(buf), "%s: height = %d", name, expected_height);
    TEST(buf);
    ASSERT(f->height == expected_height, "wrong height");

    snprintf(buf, sizeof(buf), "%s: has glyph data", name);
    TEST(buf);
    ASSERT(f->data != NULL, "null data pointer");

    snprintf(buf, sizeof(buf), "%s: has charmap", name);
    TEST(buf);
    ASSERT(f->charmap != NULL, "null charmap");

    snprintf(buf, sizeof(buf), "%s: num_glyphs > 0", name);
    TEST(buf);
    ASSERT(f->num_glyphs > 0, "no glyphs");

    snprintf(buf, sizeof(buf), "%s: first_char <= last_char", name);
    TEST(buf);
    ASSERT(f->first_char <= f->last_char, "char range inverted");
}

static void test_string_width(void)
{
    TEST("font_small: string width > 0");
    uint16_t w = font_string_width("Hello", &font_small);
    ASSERT(w > 0, "zero width");

    TEST("font_small: empty string width = 0");
    w = font_string_width("", &font_small);
    ASSERT(w == 0, "non-zero width for empty string");

    TEST("font_xlarge: digit width > 0");
    w = font_string_width("13.82", &font_xlarge);
    ASSERT(w > 0, "zero width for digits");

    TEST("font_xlarge: wider string = more pixels");
    uint16_t w1 = font_string_width("1", &font_xlarge);
    uint16_t w5 = font_string_width("12345", &font_xlarge);
    ASSERT(w5 > w1, "5 digits not wider than 1");

    TEST("font_large: 'W' wider than 'i'");
    uint16_t wW = font_string_width("W", &font_large);
    uint16_t wi = font_string_width("i", &font_large);
    ASSERT(wW > wi, "W not wider than i (variable width broken?)");
}

static void test_draw_returns_width(void)
{
    TEST("font_draw_string returns width");
    uint16_t w = font_draw_string(0, 0, "Test", 0xFFFF, 0x0000, &font_medium);
    ASSERT(w > 0, "returned zero");

    TEST("font_draw_char returns advance");
    uint8_t adv = font_draw_char(0, 0, 'A', 0xFFFF, 0x0000, &font_medium);
    ASSERT(adv > 0, "returned zero advance");
}

/* Right-aligned labels at the screen edge must keep their last glyph.
 *
 * Bench, 2026-09-22: the FFT axis label right-aligned to x = 318 read
 * `24.9kH` — font_draw_string() stopped when x + font height passed the
 * edge, pricing a 5 px 'z' at 12 px. The reference is the same string drawn
 * well inside the screen: the pixel count must match, and the rightmost
 * pixel must land inside the panel. The negative control reproduces the old
 * rule on the same glyph advances and shows it would have dropped the 'z'. */
static void test_right_aligned_edge_label(void)
{
    const char *lbl = "24.9kHz";

    px_reset();
    font_draw_string(100, 0, lbl, 0xFFFF, 0x0000, &font_small);
    unsigned long inside = px_writes;

    px_reset();
    font_draw_string_right(LCD_WIDTH - 2, 0, lbl, 0xFFFF, 0x0000, &font_small);
    unsigned long at_edge = px_writes;
    unsigned short max_x = px_max_x;

    TEST("right-aligned label at x=318 draws every glyph");
    ASSERT(at_edge == inside && inside > 0, "pixel count differs from the same string drawn mid-screen");

    TEST("right-aligned label stays inside the panel");
    ASSERT(max_x <= LCD_WIDTH - 2, "rightmost pixel past x_right");

    /* Negative control: the old rule on the same metrics. */
    uint16_t w = font_string_width(lbl, &font_small);
    uint16_t x = (uint16_t)(LCD_WIDTH - 2 - w);
    int dropped = 0;
    for (const char *c = lbl; *c; c++) {
        if (x + font_small.height > LCD_WIDTH) { dropped++; }
        x += font_small.advances[font_small.charmap[*c - font_small.first_char]];
    }
    TEST("negative control: old height-based rule drops the 'z'");
    ASSERT(dropped >= 1, "old rule would not have reproduced the bench defect");
}

/* ── Both families ──────────────────────────────────────────────── */

static int glyph_idx(const font_t *f, char c)
{
    uint8_t code = (uint8_t)c;
    if (code < f->first_char || code > f->last_char) return -1;
    uint8_t i = f->charmap[code - f->first_char];
    return (i == 0xFF || i >= f->num_glyphs) ? -1 : i;
}

/* Returns NULL when well-formed, else what is wrong. */
static const char *table_problem(const font_t *f)
{
    if (!f->data || !f->offsets || !f->widths || !f->advances || !f->charmap || f->num_glyphs == 0)
        return "null table";
    for (unsigned c = f->first_char; c <= f->last_char; c++) {
        uint8_t i = f->charmap[c - f->first_char];
        if (i != 0xFF && i >= f->num_glyphs) return "charmap index out of range";
    }
    for (unsigned i = 0; i < f->num_glyphs; i++) {
        unsigned bpr = (f->widths[i] + 7u) / 8u;
        if (f->widths[i] == 0) return "zero-width glyph";
        if (f->advances[i] < f->widths[i]) return "advance narrower than glyph";
        if (i + 1u < f->num_glyphs &&
            (unsigned)(f->offsets[i + 1] - f->offsets[i]) != f->height * bpr)
            return "offsets not packed glyph after glyph";
    }
    return NULL;
}

static int glyph_has_ink(const font_t *f, int i)
{
    unsigned n = f->height * ((f->widths[i] + 7u) / 8u);
    for (unsigned b = 0; b < n; b++)
        if (f->data[f->offsets[i] + b]) return 1;
    return 0;
}

/* Lowest row with ink in glyph c: the baseline for 'H' (flat bottom). */
static int bottom_row(const font_t *f, char c)
{
    int i = glyph_idx(f, c);
    if (i < 0) return -1;
    unsigned bpr = (f->widths[i] + 7u) / 8u;
    for (int r = f->height - 1; r >= 0; r--)
        for (unsigned b = 0; b < bpr; b++)
            if (f->data[f->offsets[i] + r * bpr + b]) return r;
    return -1;
}

static int digits_tabular(const font_t *f)
{
    int i0 = glyph_idx(f, '0');
    if (i0 < 0) return 0;
    for (char c = '1'; c <= '9'; c++) {
        int i = glyph_idx(f, c);
        if (i < 0 || f->advances[i] != f->advances[i0]) return 0;
    }
    return 1;
}

static void test_families(void)
{
    char buf[96];
    const font_family_t *cl = font_family_by_id(FONT_FAMILY_CLASSIC);
    const font_family_t *mo = font_family_by_id(FONT_FAMILY_MODERN);
    TEST("two families, both described");
    ASSERT(cl && mo && FONT_FAMILY_COUNT == 2 && !font_family_by_id(FONT_FAMILY_COUNT), "family table");

    const font_t *const fc[4] = { cl->small, cl->medium, cl->large, cl->xlarge };
    const font_t *const fm[4] = { mo->small, mo->medium, mo->large, mo->xlarge };
    static const char *const sz[4] = { "small", "medium", "large", "xlarge" };
    for (int k = 0; k < 4; k++) {
        const font_t *fams[2] = { fc[k], fm[k] };
        for (int j = 0; j < 2; j++) {
            const char *why = table_problem(fams[j]);
            snprintf(buf, sizeof buf, "%s %s: table well-formed", j ? "modern" : "classic", sz[k]);
            TEST(buf);
            ASSERT(why == NULL, why ? why : "");
            int blank = 0;
            for (unsigned c = fams[j]->first_char; c <= fams[j]->last_char; c++) {
                int i = glyph_idx(fams[j], (char)c);
                if (i >= 0 && c != ' ' && !glyph_has_ink(fams[j], i)) blank++;
            }
            snprintf(buf, sizeof buf, "%s %s: every non-space glyph has ink", j ? "modern" : "classic", sz[k]);
            TEST(buf);
            ASSERT(blank == 0, "blank glyph");
        }
        snprintf(buf, sizeof buf, "%s: same cell height in both (%u)", sz[k], fc[k]->height);
        TEST(buf);
        ASSERT(fc[k]->height == fm[k]->height, "height differs: layout would move");
        snprintf(buf, sizeof buf, "%s: same baseline row in both (%d)", sz[k], bottom_row(fc[k], 'H'));
        TEST(buf);
        ASSERT(bottom_row(fc[k], 'H') >= 0 && bottom_row(fc[k], 'H') == bottom_row(fm[k], 'H'),
               "baseline differs: text would sit off in its box");
        int cover = 1;
        for (unsigned c = 32; c < 127; c++)
            if ((glyph_idx(fc[k], (char)c) >= 0) != (glyph_idx(fm[k], (char)c) >= 0)) cover = 0;
        snprintf(buf, sizeof buf, "%s: same character coverage in both", sz[k]);
        TEST(buf);
        ASSERT(cover, "a character exists in one family only");
        snprintf(buf, sizeof buf, "modern %s: digits are tabular", sz[k]);
        TEST(buf);
        ASSERT(digits_tabular(fm[k]), "digit advances differ: readouts would jitter");
    }

    TEST("negative control: tabular check rejects classic small");
    ASSERT(!digits_tabular(cl->small), "checker accepted proportional digits");

    /* Negative control for the table checker: one offset off by a byte. */
    static uint16_t bad_offsets[256];
    font_t bad = *mo->small;
    for (unsigned i = 0; i < bad.num_glyphs; i++) bad_offsets[i] = bad.offsets[i];
    bad_offsets[10] = (uint16_t)(bad_offsets[10] + 1u);
    bad.offsets = bad_offsets;
    TEST("negative control: table checker rejects a shifted offset");
    ASSERT(table_problem(&bad) != NULL, "checker accepted a broken table");
}

static void test_family_switch(void)
{
    font_family_set(FONT_FAMILY_MODERN);
    TEST("font_small follows the active family");
    ASSERT(&font_small == &font_modern_small && &font_xlarge == &font_modern_xlarge &&
           font_family_get() == FONT_FAMILY_MODERN, "macro did not follow");
    font_family_set(FONT_FAMILY_CLASSIC);
    font_family_set(200);
    TEST("out-of-range family id selects the default (Modern)");
    ASSERT(FONT_FAMILY_DEFAULT == FONT_FAMILY_MODERN &&
           &font_small == &font_modern_small && font_family_get() == FONT_FAMILY_MODERN,
           "out-of-range did not select Modern (the old fallback was Classic)");
    TEST("family names are the menu's");
    ASSERT(strcmp(font_family_name(0), "Classic") == 0 && strcmp(font_family_name(1), "Modern") == 0 &&
           strcmp(font_family_name(9), "?") == 0, "names");
}

static int test_body(void)
{

    printf("[Font struct integrity]\n");
    test_font_struct(&font_small,  "font_small",  12);
    test_font_struct(&font_medium, "font_medium", 16);
    test_font_struct(&font_large,  "font_large",  24);
    test_font_struct(&font_xlarge, "font_xlarge", 39);

    printf("\n[String width measurement]\n");
    test_string_width();

    printf("\n[Drawing return values]\n");
    test_draw_returns_width();

    printf("\n[Edge clipping]\n");
    test_right_aligned_edge_label();

    return 0;
}

int main(void)
{
    printf("=== Font System Tests ===\n\n");
    printf("[Families]\n");
    test_families();
    test_family_switch();
    /* The original checks, in each family (the heights asserted below are
     * the shared cell heights). */
    for (uint8_t fam = 0; fam < FONT_FAMILY_COUNT; fam++) {
        font_family_set(fam);
        printf("\n##### font family: %s #####\n", font_family_name(fam));
        test_body();
    }
    font_family_set(FONT_FAMILY_DEFAULT);
    printf("\n=== Results: %d/%d passed ===\n", tests_passed, tests_run);
    return (tests_passed == tests_run) ? 0 : 1;
}
