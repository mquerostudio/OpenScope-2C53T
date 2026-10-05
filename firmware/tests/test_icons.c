/*
 * Host tests for the 1-bit status icons (src/ui/icons.h, icons_data.c;
 * Menu > Display > Icons, UX phase 2 round 2, 2026-10-05).
 *
 *   1. TABLE. Every icon is 1..ICON_MAX_W x 1..ICON_MAX_H, its byte count is
 *      exactly h * ceil(w/8) (the recorded sizeof of its array), it has ink,
 *      the padding bits past w are clear, its name is unique. NEGATIVE
 *      CONTROLS: a bitmap one byte short and one with a padding bit set must
 *      be rejected by the same checker.
 *   2. REFERENCED. Every icon is drawn somewhere: its ICON_* name appears in
 *      one of the UI sources that draw icons. NEGATIVE CONTROL: a name that
 *      is in no source must not be found.
 *   3. FITS, in BOTH font families (font_test_each_family): every icon is no
 *      taller than the font_small line it sits on; the trigger-state badge
 *      ([run/stop][gap]"Trig'd") and the STOP badge fit their fixed boxes;
 *      the meter's indicator row with every tag at its widest (REL, HOLD with
 *      the padlock, "NOT IN BUILD" with the warning sign, a banner) stays
 *      clear of the layout name. NEGATIVE CONTROL: a 60-px label must not
 *      fit the trigger badge.
 *   (The status-bar boxes -- PC, GEN, the icon battery -- and the scope state
 *   line with icons are checked by test_scope_readout.c, over every label.)
 *
 * Run: make test-icons
 */

#include "icons.h"
#include "font.h"
#include "scope_readout.h"   /* SB_ICON_GAP, SCOPE_*_BADGE_W */
#include "font_px.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>

static int failures = 0;
static int checks = 0;

#define CHECK(cond, ...)                                                      \
    do {                                                                      \
        checks++;                                                             \
        if (!(cond)) {                                                        \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);                       \
            printf(__VA_ARGS__);                                              \
            printf("\n");                                                     \
            failures++;                                                       \
        }                                                                     \
    } while (0)

/* NULL when the icon is well-formed, else what is wrong. */
static const char *icon_problem(const icon_t *ic)
{
    if (ic->bits == NULL || ic->name == NULL) return "null bits or name";
    if (ic->w == 0 || ic->w > ICON_MAX_W) return "width out of range";
    if (ic->h == 0 || ic->h > ICON_MAX_H) return "height out of range";
    const unsigned bpr = (ic->w + 7u) / 8u;
    if (ic->nbytes != ic->h * bpr) return "byte count is not h * ceil(w/8)";
    unsigned ink = 0;
    for (unsigned r = 0; r < ic->h; r++)
        for (unsigned b = 0; b < bpr; b++) {
            uint8_t v = ic->bits[r * bpr + b];
            const unsigned used = (b + 1u) * 8u <= ic->w ? 8u : ic->w - b * 8u;
            const uint8_t pad = (uint8_t)(0xFFu >> used);
            if (used < 8u && (v & pad)) return "padding bit set past the width";
            ink += (v != 0u);
        }
    if (ink == 0) return "blank bitmap";
    return NULL;
}

static void test_table(void)
{
    for (unsigned i = 0; i < ICON_COUNT; i++) {
        const char *why = icon_problem(&icon_table[i]);
        CHECK(why == NULL, "icon %u (%s): %s", i,
              icon_table[i].name ? icon_table[i].name : "?", why ? why : "");
        for (unsigned j = 0; j < i; j++)
            CHECK(icon_table[j].name == NULL || icon_table[i].name == NULL ||
                  strcmp(icon_table[i].name, icon_table[j].name) != 0,
                  "icons %u and %u share a name", i, j);
    }
    /* Negative controls. */
    icon_t shortb = icon_table[ICON_WARNING];
    shortb.nbytes = (uint8_t)(shortb.nbytes - 1u);
    CHECK(icon_problem(&shortb) != NULL, "negative control: a short bitmap was accepted");
    static uint8_t padbits[ICON_MAX_H * 2];
    icon_t pad = icon_table[ICON_GEN];                    /* 11 wide: 5 padding bits */
    memcpy(padbits, pad.bits, pad.nbytes);
    padbits[1] |= 0x01u;
    pad.bits = padbits;
    CHECK(icon_problem(&pad) != NULL, "negative control: a set padding bit was accepted");
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    fseek(f, 0, SEEK_END);
    long n = ftell(f);
    fseek(f, 0, SEEK_SET);
    char *b = malloc((size_t)n + 1u);
    if (b && fread(b, 1, (size_t)n, f) != (size_t)n) { free(b); b = NULL; }
    if (b) b[n] = '\0';
    fclose(f);
    return b;
}

static const char *const k_drawers[] = {
    "src/ui/status_bar.c", "src/ui/scope_ui.c", "src/ui/meter_ui.c",
};
#define N_DRAWERS (sizeof k_drawers / sizeof k_drawers[0])

/* Is `token` (a whole identifier) in any drawer source? */
static int referenced(char *const src[N_DRAWERS], const char *token)
{
    const size_t n = strlen(token);
    for (unsigned d = 0; d < N_DRAWERS; d++) {
        for (const char *p = src[d]; p && (p = strstr(p, token)) != NULL; p += n) {
            const char after = p[n];
            if (!(isalnum((unsigned char)after) || after == '_'))
                return 1;
        }
    }
    return 0;
}

static void test_referenced(void)
{
    char *src[N_DRAWERS];
    for (unsigned d = 0; d < N_DRAWERS; d++) {
        src[d] = slurp(k_drawers[d]);
        CHECK(src[d] != NULL, "cannot read %s (run from firmware/)", k_drawers[d]);
    }
    for (unsigned i = 0; i < ICON_COUNT; i++) {
        char tok[40] = "ICON_";
        const char *nm = icon_table[i].name ? icon_table[i].name : "";
        size_t k = 5;
        for (; *nm && k + 1 < sizeof tok; nm++) tok[k++] = (char)toupper((unsigned char)*nm);
        tok[k] = '\0';
        CHECK(referenced(src, tok), "%s is drawn nowhere (status_bar.c, scope_ui.c, meter_ui.c)", tok);
    }
    CHECK(!referenced(src, "ICON_NOT_A_REAL_ICON"), "negative control: an absent name was found");
    CHECK(!referenced(src, "ICON_EDGE"), "negative control: a prefix must not count as a reference");
    for (unsigned d = 0; d < N_DRAWERS; d++) free(src[d]);
}

static unsigned ws(const char *s) { return font_px(s, &font_small); }

static void test_fits(void)
{
    for (unsigned i = 0; i < ICON_COUNT; i++)
        CHECK(icon_table[i].h <= font_small.height, "%s (%u rows) is taller than the %u-row line",
              icon_table[i].name, icon_table[i].h, font_small.height);

    /* Trigger-state badge: text right-aligned at LCD_WIDTH - 4 inside a box
     * starting at LCD_WIDTH - 2 - SCOPE_TRIG_BADGE_W; the icon left of it. */
    static const char *const labels[] = { "STOP", "Auto", "Ready", "Trig'd" };
    const unsigned room = SCOPE_TRIG_BADGE_W - 2u;
    unsigned widest = 0;
    for (unsigned i = 0; i < 4; i++) {
        const icon_id_t ic = (i == 0) ? ICON_STOP : ICON_RUN;
        const unsigned w = icon_width(ic) + SB_ICON_GAP + ws(labels[i]);
        if (w > widest) widest = w;
        CHECK(w <= room, "trigger badge \"%s\" with icon is %u px, box holds %u", labels[i], w, room);
    }
    CHECK(icon_width(ICON_RUN) + SB_ICON_GAP + 60u > room,
          "negative control: a 60-px label fitted the trigger badge");
    /* STOP badge, top centre, [square][gap]STOP with a 1-px margin each side. */
    const unsigned sw = icon_width(ICON_STOP) + SB_ICON_GAP + ws("STOP");
    CHECK(sw + 2u <= SCOPE_STOP_BADGE_W_ICONS, "STOP badge content %u px, box %u", sw,
          SCOPE_STOP_BADGE_W_ICONS);
    CHECK(sw + 2u > SCOPE_STOP_BADGE_W || ws("STOP") + 2u <= SCOPE_STOP_BADGE_W,
          "negative control: the text-only box must be the one that is too narrow (or wide enough)");

    /* Meter indicator row (meter_ui.c draw_meter_indicators / draw_tag_icon):
     * a tag is text + 4 (+ icon + 2), advance tag + 4, from x = 4; the layout
     * name is right-aligned at LCD_WIDTH - 4 on the same row. */
    unsigned x = 4;
    x += ws("REL") + 4u + 4u;
    x += ws("HOLD") + 4u + icon_width(ICON_LOCK) + 2u + 4u;
    static const char *const tags[] = { "UNVERIFIED", "NOT DECODED", "NOT IN BUILD" };
    unsigned tw = 0;
    for (unsigned i = 0; i < 3; i++)
        if (ws(tags[i]) > tw) tw = ws(tags[i]);
    x += tw + 4u + icon_width(ICON_WARNING) + 2u + 4u;
    const unsigned banner = (ws("AUTO SCAN") > ws("SWITCHING")) ? ws("AUTO SCAN") : ws("SWITCHING");
    const unsigned row_end = x + banner + 4u;
    static const char *const layouts[] = { "Full", "Chart", "Stats", "Fuse" };
    unsigned lw = 0;
    for (unsigned i = 0; i < 4; i++)
        if (ws(layouts[i]) > lw) lw = ws(layouts[i]);
    printf("  trigger badge widest %u/%u px, STOP badge %u/%u, meter row ends %u, layout name from %u\n",
           widest, room, sw, SCOPE_STOP_BADGE_W_ICONS, row_end, 316u - lw);
    CHECK(row_end + 4u <= 316u - lw, "meter tag row (%u px) runs into the layout name (from %u)",
          row_end, 316u - lw);
}

static int test_body(void)
{
    test_table();
    test_referenced();
    test_fits();
    if (failures == 0) {
        printf("test_icons: all %d checks passed\n", checks);
        return 0;
    }
    printf("test_icons: %d of %d check(s) FAILED\n", failures, checks);
    return 1;
}

int main(void)
{
    return font_test_each_family(test_body);
}
