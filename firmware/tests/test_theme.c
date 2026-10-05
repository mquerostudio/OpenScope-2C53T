/*
 * Theme system (UX phase 2, 2026-10-05): every theme sets every colour role,
 * each theme's role colours fit the 16-entry screenshot palette (lcd.c
 * quantises the LCD shadow to theme_t.palette, which `screen dumpbin` sends
 * and SAVE writes into the BMP), and the (foreground, background) pairs the
 * screens actually draw are readable. Plus the persisted-id fold (old 0..3
 * load to something sensible) and the menu order (A, B, C first).
 *
 * Contrast is the WCAG 2.x ratio (L1 + 0.05) / (L2 + 0.05) on the colour the
 * panel shows, i.e. the RGB565 value expanded to 8 bits the way the host
 * decoders do it. Thresholds: primary text 4.5, accent text 4.5, text on a
 * filled semantic colour 4.5, secondary text 3, traces / markers / coloured
 * text 3, disabled text 1.8 (shown but not readable on purpose; WCAG exempts
 * it), grid >= 1.15 (visible, but intentionally low) and the centre cross
 * above the grid.
 *
 * Every checker is also run on a deliberately broken theme and must FAIL
 * (negative controls), so a checker that cannot fail cannot pass this suite.
 *
 * The table it prints (hex RGB + ratios per theme) is the one quoted in the
 * phase-2 report.
 *
 * Build: make test-theme
 */

#include <math.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "theme.h"

#define THEME_UNSET 0x0821u   /* must match theme.c */

static int failures;
static int checks;

#define CHECK(cond, ...) do { \
    checks++; \
    if (!(cond)) { failures++; printf("  FAIL: "); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* ── roles, by name and offset, from the same X-macro as the struct ───── */

typedef struct { const char *name; size_t off; } role_t;
#define ROLE_ENTRY(r) { #r, offsetof(theme_t, r) },
static const role_t roles[] = { THEME_ROLES(ROLE_ENTRY) };
#undef ROLE_ENTRY
#define N_ROLES (sizeof roles / sizeof roles[0])

static uint16_t role(const theme_t *t, size_t i)
{
    uint16_t v;
    memcpy(&v, (const uint8_t *)t + roles[i].off, sizeof v);
    return v;
}

/* ── colour maths ─────────────────────────────────────────────────────── */

static void rgb8(uint16_t c, int *r, int *g, int *b)
{
    *r = ((c >> 11) & 0x1F) * 255 / 31;
    *g = ((c >> 5) & 0x3F) * 255 / 63;
    *b = (c & 0x1F) * 255 / 31;
}

static double lin(int v)
{
    double s = v / 255.0;
    return (s <= 0.04045) ? s / 12.92 : pow((s + 0.055) / 1.055, 2.4);
}

static double luminance(uint16_t c)
{
    int r, g, b;
    rgb8(c, &r, &g, &b);
    return 0.2126 * lin(r) + 0.7152 * lin(g) + 0.0722 * lin(b);
}

static double contrast(uint16_t a, uint16_t b)
{
    double la = luminance(a), lb = luminance(b);
    if (la < lb) { double t = la; la = lb; lb = t; }
    return (la + 0.05) / (lb + 0.05);
}

/* ── the pairs the screens draw ───────────────────────────────────────── */

typedef struct {
    const char *fg, *bg;
    double min;
    const char *where;
} pair_t;

static const pair_t pairs[] = {
    /* main text */
    { "text_primary",   "background",    4.5, "screens, menu title, popups' parent" },
    { "text_primary",   "status_bar_bg", 4.5, "status bar title, H= in the state line" },
    { "text_primary",   "panel_bg",      4.5, "popup text, meter banners" },
    { "accent_text",    "accent",        4.5, "menu selection bar, ownership boxes" },
    /* text on a filled semantic colour is `background` (theme.h) */
    { "background",     "warning",       4.5, "STOP badge, armed menu row, HOLD" },
    { "background",     "success",       4.5, "SHORT / NO DRAW badges" },
    { "background",     "highlight",     4.5, "REL tag" },
    { "background",     "caution",       4.5, "DEMO tag" },
    /* secondary */
    { "text_secondary", "background",    3.0, "labels, units, menu rows" },
    { "text_secondary", "status_bar_bg", 3.0, "hint strip" },
    { "text_secondary", "panel_bg",      3.0, "selected-but-disabled menu row" },
    { "text_disabled",  "background",    1.8, "disabled menu rows" },
    /* traces, markers and coloured text, on the plot and on the bars */
    { "ch1",            "background",    3.0, "CH1 trace" },
    { "ch2",            "background",    3.0, "CH2 trace" },
    { "trigger",        "background",    3.0, "trigger marker" },
    { "cursor",         "background",    3.0, "cursors and readouts" },
    { "highlight",      "background",    3.0, "menu values" },
    { "warning",        "background",    3.0, "errors, FAIL, footer refusals" },
    { "caution",        "background",    3.0, "DEMO, Persist" },
    { "success",        "background",    3.0, "PASS, Auto, OK" },
    { "ch1",            "status_bar_bg", 3.0, "CH1 item in the state line" },
    { "ch2",            "status_bar_bg", 3.0, "CH2 item in the state line" },
    { "trigger",        "status_bar_bg", 3.0, "trigger item in the state line" },
    { "highlight",      "status_bar_bg", 3.0, "mode name, PC" },
    { "warning",        "status_bar_bg", 3.0, "STOP item, LOW" },
    { "caution",        "status_bar_bg", 3.0, "GEN, battery <= 30 %" },
    { "success",        "status_bar_bg", 3.0, "battery, CHG" },
    /* graticule: visible, intentionally quiet */
    { "grid",           "background",    1.15, "graticule dots" },
};
#define N_PAIRS (sizeof pairs / sizeof pairs[0])

static int role_index(const char *name)
{
    for (size_t i = 0; i < N_ROLES; i++)
        if (strcmp(roles[i].name, name) == 0) return (int)i;
    return -1;
}

static uint16_t role_by_name(const theme_t *t, const char *name)
{
    int i = role_index(name);
    if (i < 0) { printf("  unknown role %s\n", name); exit(2); }
    return role(t, (size_t)i);
}

/* ── checkers (return the number of problems; quiet unless `say`) ─────── */

static int check_defined(const theme_t *t, int say)
{
    int bad = 0;
    for (size_t i = 0; i < N_ROLES; i++) {
        if (role(t, i) == THEME_UNSET) {
            bad++;
            if (say) printf("  %s: role %s not set\n", t->name, roles[i].name);
        }
    }
    return bad;
}

static int check_palette(const theme_t *t, int say)
{
    int bad = 0;
    uint16_t distinct[N_ROLES];
    size_t nd = 0;
    for (size_t i = 0; i < N_ROLES; i++) {
        uint16_t c = role(t, i);
        size_t k;
        for (k = 0; k < nd && distinct[k] != c; k++) {}
        if (k == nd) distinct[nd++] = c;
    }
    if (nd > THEME_PALETTE_SIZE) {
        bad++;
        if (say) printf("  %s: %u distinct role colours > %d\n", t->name, (unsigned)nd,
                        THEME_PALETTE_SIZE);
    }
    if (t->palette[0] != t->background) {
        bad++;
        if (say) printf("  %s: palette[0] %04X is not the background %04X\n", t->name,
                        t->palette[0], t->background);
    }
    for (size_t i = 0; i < THEME_PALETTE_SIZE; i++)
        for (size_t j = i + 1; j < THEME_PALETTE_SIZE; j++)
            if (t->palette[i] == t->palette[j]) {
                bad++;
                if (say) printf("  %s: palette entries %u and %u both %04X (a wasted slot)\n",
                                t->name, (unsigned)i, (unsigned)j, t->palette[i]);
            }
    for (size_t i = 0; i < N_ROLES; i++) {
        uint16_t c = role(t, i);
        size_t k;
        for (k = 0; k < THEME_PALETTE_SIZE && t->palette[k] != c; k++) {}
        if (k == THEME_PALETTE_SIZE) {
            bad++;
            if (say) printf("  %s: role %s %04X missing from the palette (screenshots would "
                            "show another colour)\n", t->name, roles[i].name, c);
        }
    }
    return bad;
}

static int check_contrast(const theme_t *t, int say)
{
    int bad = 0;
    for (size_t i = 0; i < N_PAIRS; i++) {
        double r = contrast(role_by_name(t, pairs[i].fg), role_by_name(t, pairs[i].bg));
        if (r + 1e-9 < pairs[i].min) {
            bad++;
            if (say) printf("  %s: %s on %s = %.2f < %.2f (%s)\n", t->name, pairs[i].fg,
                            pairs[i].bg, r, pairs[i].min, pairs[i].where);
        }
    }
    /* The centre cross is "slightly brighter" than the grid. */
    if (contrast(t->grid_center, t->background) <= contrast(t->grid, t->background)) {
        bad++;
        if (say) printf("  %s: grid_center does not stand out more than grid\n", t->name);
    }
    return bad;
}

/* ── the report table ─────────────────────────────────────────────────── */

static void print_table(const theme_t *t, theme_id_t id)
{
    printf("\n  [%u] %s\n", (unsigned)id, t->name);
    for (size_t i = 0; i < N_ROLES; i++) {
        int r, g, b;
        uint16_t c = role(t, i);
        rgb8(c, &r, &g, &b);
        printf("      %-15s #%02X%02X%02X  (565 0x%04X)\n", roles[i].name, r, g, b, c);
    }
    printf("      contrast:\n");
    for (size_t i = 0; i < N_PAIRS; i++) {
        double rr = contrast(role_by_name(t, pairs[i].fg), role_by_name(t, pairs[i].bg));
        printf("      %-15s on %-14s %5.2f  (min %.2f)\n", pairs[i].fg, pairs[i].bg, rr,
               pairs[i].min);
    }
    printf("      palette:");
    for (size_t i = 0; i < THEME_PALETTE_SIZE; i++) printf(" %04X", t->palette[i]);
    printf("\n");
}

/* ── tests ────────────────────────────────────────────────────────────── */

static void test_every_theme(void)
{
    printf("every theme: roles set, palette, contrast\n");
    for (int id = 0; id < THEME_COUNT; id++) {
        const theme_t *t = theme_by_id((theme_id_t)id);
        CHECK(t != NULL, "theme %d missing", id);
        if (!t) continue;
        CHECK(t->name && t->name[0] && strlen(t->name) <= 13,
              "theme %d name empty or too long for the menu value", id);
        CHECK(check_defined(t, 1) == 0, "%s: roles not set", t->name);
        CHECK(check_palette(t, 1) == 0, "%s: palette", t->name);
        CHECK(check_contrast(t, 1) == 0, "%s: contrast", t->name);
        for (int j = 0; j < id; j++)
            CHECK(strcmp(theme_name((theme_id_t)j), t->name) != 0, "duplicate name %s", t->name);
        print_table(t, (theme_id_t)id);
    }
}

static void test_negative_controls(void)
{
    printf("negative controls: each checker fails on a broken theme\n");
    const theme_t *a = theme_by_id(THEME_INSTRUMENT);
    theme_t t;

    t = *a;  t.cursor = THEME_UNSET;  t.name = "unset-role";
    CHECK(check_defined(&t, 0) > 0, "a role left unset was not caught");

    /* 17 distinct role colours (and the 17th is in no palette slot). */
    t = *a;  t.name = "seventeen";
    t.panel_bg = 0x1111; t.text_disabled = 0x2222; t.accent_text = 0x3333;
    CHECK(check_palette(&t, 0) > 0, "17 distinct role colours were not caught");

    t = *a;  t.name = "role-not-in-palette";  t.trigger = 0xF81F;
    CHECK(check_palette(&t, 0) > 0, "a role missing from the palette was not caught");

    t = *a;  t.name = "palette0";  t.palette[0] = t.palette[1];
    CHECK(check_palette(&t, 0) > 0, "palette[0] != background was not caught");

    /* Light grey text on white: the classic unreadable pair. */
    t = *theme_by_id(THEME_LIGHT);  t.name = "grey-on-white";
    t.background = 0xFFFF;  t.text_primary = 0xC618;
    CHECK(check_contrast(&t, 0) > 0, "light grey on white was not caught");

    t = *a;  t.name = "dim-trace";  t.ch2 = 0x2104;
    CHECK(check_contrast(&t, 0) > 0, "a trace at 1.3:1 was not caught");

    t = *a;  t.name = "flat-cross";  t.grid_center = t.grid;
    CHECK(check_contrast(&t, 0) > 0, "a centre cross no brighter than the grid was not caught");

    /* The sound themes still pass (the controls fail for their one defect). */
    CHECK(check_defined(a, 0) == 0 && check_palette(a, 0) == 0 && check_contrast(a, 0) == 0,
          "the reference theme itself fails");
}

static void test_ids_and_fold(void)
{
    printf("persisted ids: old 0..3 fold to something sensible\n");
    theme_init(THEME_DEFAULT);
    CHECK(theme_get_id() == THEME_INSTRUMENT, "default is not Instrument (A)");
    CHECK(THEME_DEFAULT == 0, "the default must stay id 0: config.c's default record");

    static const char *const want[4] = { "Instrument", "Classic Green", "Light", "Night Red" };
    for (int id = 0; id < 4; id++) {
        theme_set((theme_id_t)id);
        CHECK(strcmp(theme_get()->name, want[id]) == 0, "stored id %d loads %s, want %s", id,
              theme_get()->name, want[id]);
    }
    /* Old Dark Blue (0) and High Contrast (2) keep their character. */
    CHECK(theme_by_id((theme_id_t)0)->background != 0xFFFF &&
          luminance(theme_by_id((theme_id_t)0)->background) < 0.02, "old 0 is no longer dark");
    CHECK(luminance(theme_by_id((theme_id_t)2)->background) > 0.7, "old 2 is no longer light");

    theme_set((theme_id_t)THEME_COUNT);
    CHECK(theme_get_id() == THEME_DEFAULT, "out of range does not fall back to the default");
    theme_set((theme_id_t)255);
    CHECK(theme_get_id() == THEME_DEFAULT, "255 does not fall back to the default");
    CHECK(theme_by_id((theme_id_t)THEME_COUNT) == NULL, "theme_by_id out of range not NULL");
    CHECK(strcmp(theme_name((theme_id_t)THEME_COUNT), "?") == 0, "theme_name out of range");
}

static void test_palette_follows(void)
{
    printf("the active palette follows the theme\n");
    for (int id = 0; id < THEME_COUNT; id++) {
        theme_set((theme_id_t)id);
        CHECK(theme_active_palette == theme_get()->palette, "palette pointer not the theme's (%d)",
              id);
    }
}

static void test_menu_order(void)
{
    printf("menu order: A, B, C first; a permutation; cycle follows it\n");
    CHECK(theme_menu_order(0) == THEME_INSTRUMENT, "position 0 is not Instrument");
    CHECK(theme_menu_order(1) == THEME_OUTDOOR, "position 1 is not Outdoor");
    CHECK(theme_menu_order(2) == THEME_LIGHT, "position 2 is not Light");
    unsigned seen = 0;
    for (uint8_t p = 0; p < THEME_COUNT; p++) {
        theme_id_t id = theme_menu_order(p);
        CHECK((unsigned)id < THEME_COUNT, "position %u out of range", p);
        seen |= 1u << id;
        CHECK(theme_menu_pos(id) == p, "theme_menu_pos is not the inverse at %u", p);
    }
    CHECK(seen == (1u << THEME_COUNT) - 1u, "menu order is not a permutation");

    theme_init(THEME_INSTRUMENT);
    for (uint8_t p = 1; p <= THEME_COUNT; p++)
        CHECK(theme_cycle() == theme_menu_order((uint8_t)(p % THEME_COUNT)),
              "cycle step %u off the menu order", p);
    CHECK(theme_cycle_reverse() == theme_menu_order(THEME_COUNT - 1), "reverse cycle wrap");
}

int main(void)
{
    printf("Theme tests (%u roles, %u contrast pairs, %d themes)\n", (unsigned)N_ROLES,
           (unsigned)N_PAIRS, THEME_COUNT);
    test_every_theme();
    test_negative_controls();
    test_ids_and_fold();
    test_palette_follows();
    test_menu_order();
    printf("\n%d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
