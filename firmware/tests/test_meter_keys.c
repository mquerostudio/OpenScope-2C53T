/*
 * Host tests for the multimeter's key map (src/ui/meter_keys.c), the hint
 * that describes it, the Full view's "why?" line, and the popup tick edges
 * over the generator and the meter (src/ui/mode_popup.h).
 *
 *   make test-meter-keys        (also part of `make test-meter`)
 *
 * The map is checked against a spec written out here, independently of the
 * code, for every key on every view and fuse page; the hint is checked token
 * by token against the map in both directions; widths are measured in the
 * device's own font_small advances. Broken maps, a lying hint, a too-wide
 * line and a popup step without its erase edge are the in-test negative
 * control.
 *
 * NOT tested here (needs the unit): that input_handler.c routes the meter's
 * keys here (glue), the transition meter_ui_change_function() runs, and what
 * the LCD shows. docs: the binding's report, device walk.
 */

#include <stdio.h>
#include <string.h>

#include "meter_keys.h"
#include "meter_tier.h"
#include "mode_popup.h"
#include "font_px.h"


static int failed = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++;                 \
    printf("  FAIL (line %d): ", __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

typedef meter_key_plan_t (*plan_fn)(button_id_t, uint8_t, uint8_t);
typedef const char *(*hint_fn)(uint8_t, uint8_t);

/* meter_ui.c's meter_modes[].name, copied (meter_ui.c draws, so it is not
 * linked here). status_bar.c draws the hint only when it fits after the name
 * it actually has, so a longer name added later costs the hint, not glyphs. */
static const char *const k_names[] = {
    "DC Voltage", "AC Voltage", "DC mA", "DC Current", "AC mA", "AC Current",
    "Resistance", "Continuity", "Diode", "Capacitance", "Temperature",
};

/* ═══════════════════════════════════════════════════════════════════
 * The map
 * ═══════════════════════════════════════════════════════════════════ */

static int plan_mismatches(plan_fn fn, bool verbose)
{
    int bad = 0;
    for (uint8_t layout = 0; layout < METER_LAYOUT_COUNT; layout++) {
        for (uint8_t fv = 0; fv < FUSE_VIEW_COUNT; fv++) {
            const bool fuse = (layout == METER_LAYOUT_FUSE);
            const bool scan = fuse && fv == FUSE_VIEW_SCAN;
            for (int b = BTN_NONE; b <= BTN_POWER; b++) {
                uint8_t w = METER_DO_NONE;
                int d = 0;
                bool why = false;
                switch (b) {
                case BTN_MENU:   w = METER_DO_MENU; break;
                case BTN_OK:     w = METER_DO_VIEW; break;
                case BTN_LEFT:
                case BTN_RIGHT:
                    w = fuse ? METER_DO_FUSE_TYPE : METER_DO_FUNCTION;
                    d = (b == BTN_RIGHT) ? 1 : -1;
                    break;
                case BTN_UP:
                case BTN_DOWN:
                    if (!fuse) { w = METER_DO_REFUSE; why = true; break; }
                    w = METER_DO_FUSE_RATING;
                    /* Scan: the threshold, UP raises it. Lists: UP = previous. */
                    d = scan ? ((b == BTN_UP) ? 1 : -1) : ((b == BTN_UP) ? -1 : 1);
                    break;
                case BTN_SELECT: w = fuse ? METER_DO_FUSE_PAGE : METER_DO_CLEAR; break;
                case BTN_PRM:
                    if (fuse) { w = METER_DO_REFUSE; why = true; } else w = METER_DO_REL;
                    break;
                case BTN_TRIGGER:
                    if (fuse) { w = METER_DO_REFUSE; why = true; } else w = METER_DO_HOLD;
                    break;
                case BTN_CH1: case BTN_CH2: case BTN_MOVE:
                    w = METER_DO_REFUSE; why = true; break;
                default:         w = METER_DO_NONE; break;   /* AUTO SAVE POWER NONE */
                }
                const meter_key_plan_t p = fn((button_id_t)b, layout, fv);
                const bool ok = p.what == w && p.dir == d && ((p.why != NULL) == why) &&
                                (!why || p.why[0] != '\0');
                if (!ok) {
                    bad++;
                    if (verbose && bad <= 5)
                        printf("    key %d layout %u page %u: what %u dir %d why %s"
                               " (want %u %d %s)\n", b, layout, fv, p.what, p.dir,
                               p.why ? p.why : "-", w, d, why ? "yes" : "-");
                }
            }
        }
    }
    return bad;
}

/* Broken maps for the negative control. */
static meter_key_plan_t mut_scan_up_lowers(button_id_t b, uint8_t l, uint8_t fv)
{
    meter_key_plan_t p = meter_key_plan(b, l, fv);   /* the old binding's defect */
    if (l == METER_LAYOUT_FUSE && fv == FUSE_VIEW_SCAN && p.what == METER_DO_FUSE_RATING)
        p.dir = (int8_t)-p.dir;
    return p;
}
static meter_key_plan_t mut_rel_in_fuse(button_id_t b, uint8_t l, uint8_t fv)
{
    meter_key_plan_t p = meter_key_plan(b, l, fv);
    if (b == BTN_PRM) { p.what = METER_DO_REL; p.why = NULL; }
    return p;
}
static meter_key_plan_t mut_silent_unused(button_id_t b, uint8_t l, uint8_t fv)
{
    meter_key_plan_t p = meter_key_plan(b, l, fv);   /* a dead key says nothing */
    if (b == BTN_MOVE) { p.what = METER_DO_NONE; p.why = NULL; }
    return p;
}
static meter_key_plan_t mut_lr_function_in_fuse(button_id_t b, uint8_t l, uint8_t fv)
{
    meter_key_plan_t p = meter_key_plan(b, l, fv);
    if ((b == BTN_LEFT || b == BTN_RIGHT) && l == METER_LAYOUT_FUSE) p.what = METER_DO_FUNCTION;
    return p;
}

static void test_plan(void)
{
    printf("[keys] the map, every key x view x fuse page\n");
    CHECK(plan_mismatches(meter_key_plan, true) == 0, "meter_key_plan() differs from the spec");
    CHECK(plan_mismatches(mut_scan_up_lowers, false) > 0, "mutant: UP lowers the threshold");
    CHECK(plan_mismatches(mut_rel_in_fuse, false) > 0, "mutant: REL in the fuse view");
    CHECK(plan_mismatches(mut_silent_unused, false) > 0, "mutant: a silent dead key");
    CHECK(plan_mismatches(mut_lr_function_in_fuse, false) > 0, "mutant: L/R function in fuse");

    printf("[keys] every refusal and function-key popup fits the popup box\n");
    /* scope_ui.c draws the popup in font_large, or font_medium when that is
     * wider than the box less 8 px (192): font_medium must fit. */
    for (uint8_t l = 0; l < METER_LAYOUT_COUNT; l++)
        for (uint8_t fv = 0; fv < FUSE_VIEW_COUNT; fv++)
            for (int b = BTN_NONE; b <= BTN_POWER; b++) {
                const meter_key_plan_t p = meter_key_plan((button_id_t)b, l, fv);
                if (p.why)
                    CHECK(strlen(p.why) < 32u && font_px(p.why, &font_medium) <= 192u,
                          "popup \"%s\" too wide", p.why);
            }
    for (int r = 0; r <= METER_FN_KEY_NO_OTHER; r++) {
        const char *t = meter_fn_key_text((meter_fn_key_t)r);
        CHECK(t != NULL && strlen(t) < 32u && font_px(t, &font_medium) <= 192u,
              "fn-key popup %d too wide", r);
    }

    printf("[keys] OK cycles the views\n");
    CHECK(meter_next_layout(METER_LAYOUT_FULL) == METER_LAYOUT_CHART &&
          meter_next_layout(METER_LAYOUT_CHART) == METER_LAYOUT_STATS &&
          meter_next_layout(METER_LAYOUT_STATS) == METER_LAYOUT_FUSE &&
          meter_next_layout(METER_LAYOUT_FUSE) == METER_LAYOUT_FULL, "view cycle");
    CHECK(meter_next_layout(200) == METER_LAYOUT_FULL, "out of range -> Full");
}

/* ═══════════════════════════════════════════════════════════════════
 * The hint against the map, both directions
 * ═══════════════════════════════════════════════════════════════════ */

static bool acts(uint8_t what)
{
    return what != METER_DO_NONE && what != METER_DO_REFUSE && what != METER_DO_MENU;
}

/* Every "KEY:Word" names a key whose plan is that action, and every key that
 * acts on this view (MENU aside, it is printed on the key) is named. */
static int hint_mismatches(plan_fn fn, const char *hint, uint8_t layout, uint8_t fv, bool verbose)
{
    int bad = 0;
    bool named[BTN_POWER + 1];
    memset(named, 0, sizeof named);
    char buf[96];
    snprintf(buf, sizeof buf, "%s", hint);
    for (char *t = strtok(buf, " "); t != NULL; t = strtok(NULL, " ")) {
        char *colon = strchr(t, ':');
        if (colon == NULL) { bad++; if (verbose) printf("    stray token %s\n", t); continue; }
        *colon = '\0';
        const char *key = t, *word = colon + 1;
        button_id_t k[2] = { BTN_NONE, BTN_NONE };
        if      (!strcmp(key, "L/R"))   { k[0] = BTN_LEFT; k[1] = BTN_RIGHT; }
        else if (!strcmp(key, "UP/DN")) { k[0] = BTN_UP; k[1] = BTN_DOWN; }
        else if (!strcmp(key, "OK"))    { k[0] = BTN_OK; }
        else if (!strcmp(key, "PRM"))   { k[0] = BTN_PRM; }
        else if (!strcmp(key, "TRIG"))  { k[0] = BTN_TRIGGER; }
        else if (!strcmp(key, "SEL"))   { k[0] = BTN_SELECT; }
        else { bad++; if (verbose) printf("    unknown key %s\n", key); continue; }

        uint8_t want = 0xFF;
        if      (!strcmp(word, "Func"))   want = METER_DO_FUNCTION;
        else if (!strcmp(word, "Type"))   want = METER_DO_FUSE_TYPE;
        else if (!strcmp(word, "Rating") || !strcmp(word, "Thresh")) want = METER_DO_FUSE_RATING;
        else if (!strcmp(word, "Page"))   want = METER_DO_FUSE_PAGE;
        else if (!strcmp(word, "Rel"))    want = METER_DO_REL;
        else if (!strcmp(word, "Hold"))   want = METER_DO_HOLD;
        else if (!strcmp(word, "Clr"))    want = METER_DO_CLEAR;
        else if (!strcmp(word, "View"))   want = METER_DO_VIEW;
        for (int i = 0; i < 2 && k[i] != BTN_NONE; i++) {
            named[k[i]] = true;
            const meter_key_plan_t p = fn(k[i], layout, fv);
            if (p.what != want) {
                bad++;
                if (verbose) printf("    view %u page %u: \"%s:%s\" but the key does %u\n",
                                    layout, fv, key, word, p.what);
            }
        }
        /* The Scan page's UP/DN move a threshold, the lists a rating. */
        if (k[0] == BTN_UP && layout == METER_LAYOUT_FUSE &&
            (!strcmp(word, "Thresh")) != (fv == FUSE_VIEW_SCAN)) {
            bad++;
            if (verbose) printf("    page %u: UP/DN:%s\n", fv, word);
        }
    }
    for (int b = BTN_CH1; b <= BTN_POWER; b++) {
        if (b == BTN_MENU) continue;
        if (acts(fn((button_id_t)b, layout, fv).what) && !named[b]) {
            bad++;
            if (verbose) printf("    view %u page %u: key %d acts but the hint omits it\n",
                                layout, fv, b);
        }
    }
    return bad;
}

static const char *mut_hint_stale(uint8_t layout, uint8_t fv)
{
    (void)fv;   /* the old bar: "<L/R>" for every view */
    return layout == METER_LAYOUT_FUSE ? "L/R:Func OK:View" : meter_key_hint(layout, 0);
}

static void test_hints(void)
{
    printf("[hint] names exactly what the keys do, and fits after the name\n");
    unsigned name_max = 0;
    for (unsigned i = 0; i < sizeof k_names / sizeof k_names[0]; i++) {
        unsigned w = font_px(k_names[i], &font_small);
        if (w > name_max) name_max = w;
    }
    CHECK(name_max <= 67u, "widest function name %u px (the budget assumes 67)", name_max);
    CHECK(METER_SUBMODE_COUNT == sizeof k_names / sizeof k_names[0], "name table out of step");

    unsigned hint_max = 0;
    for (uint8_t l = 0; l < METER_LAYOUT_COUNT; l++) {
        for (uint8_t fv = 0; fv < FUSE_VIEW_COUNT; fv++) {
            const char *h = meter_key_hint(l, fv);
            CHECK(h != NULL && h[0] != '\0', "no hint for view %u page %u", l, fv);
            CHECK(hint_mismatches(meter_key_plan, h, l, fv, true) == 0,
                  "view %u page %u hint: %s", l, fv, h);
            unsigned w = font_px(h, &font_small);
            if (w > hint_max) hint_max = w;
            /* name at x = 4, 6 px gap, hint right-aligned to x = 318 */
            CHECK(4u + name_max + 6u + w <= 318u, "view %u: %u + %u px do not fit", l, name_max, w);
        }
    }
    CHECK(hint_max <= METER_HINT_MAX_PX, "widest hint %u px > %u", hint_max, METER_HINT_MAX_PX);
    printf("  widest hint %u px, widest name %u px\n", hint_max, name_max);

    /* Negative control: the old map's hint on the fuse view, a hint naming a
     * refused key, one that omits a live key, and a too-wide line. */
    CHECK(hint_mismatches(meter_key_plan, mut_hint_stale(METER_LAYOUT_FUSE, 0),
                          METER_LAYOUT_FUSE, 0, false) > 0, "mutant: stale fuse hint not caught");
    CHECK(hint_mismatches(meter_key_plan, "L/R:Func UP/DN:Rating OK:View PRM:Rel TRIG:Hold SEL:Clr",
                          METER_LAYOUT_FULL, 0, false) > 0, "mutant: refused UP/DN named");
    CHECK(hint_mismatches(meter_key_plan, "L/R:Func OK:View PRM:Rel SEL:Clr",
                          METER_LAYOUT_FULL, 0, false) > 0, "mutant: HOLD omitted");
    CHECK(hint_mismatches(meter_key_plan, "L/R:Type UP/DN:Rating SEL:Page OK:View",
                          METER_LAYOUT_FUSE, FUSE_VIEW_SCAN, false) > 0,
          "mutant: Rating on the Scan page");
    CHECK(font_px("L/R:Func  OK:View  PRM:Rel  TRIG:Hold  SEL:Clr", &font_small) > METER_HINT_MAX_PX,
          "the width check would not catch the double-spaced hint");
}

/* ═══════════════════════════════════════════════════════════════════
 * The Full view's "why?" line
 * ═══════════════════════════════════════════════════════════════════ */

static void test_why_line(void)
{
    printf("[why] tagged functions say why, untagged say nothing\n");
    char line[METER_WHY_LINE_MAX];
    unsigned max_px = 0;
    int tagged = 0;
    for (int sel = 0; sel <= 1; sel++) {
        for (uint8_t s = 0; s < METER_SUBMODE_COUNT; s++) {
            const char *tag = meter_tier_tag(meter_submode_tier(s, sel != 0));
            const char *why = meter_submode_why(s, sel != 0);
            const size_t n = meter_why_line(line, sizeof line, tag, why);
            if (tag[0] == '\0') {
                CHECK(n == 0 && line[0] == '\0', "untagged %u printed \"%s\"", s, line);
                continue;
            }
            tagged++;
            CHECK(n > 0 && n == strlen(line), "tagged %u (sel %d): no line", s, sel);
            CHECK(strncmp(line, tag, strlen(tag)) == 0 && strstr(line, why) != NULL,
                  "line for %u: %s", s, line);
            unsigned w = font_px(line, &font_small);
            if (w > max_px) max_px = w;
        }
    }
    CHECK(tagged >= 6 + 10, "expected the 6 tagged functions and 10 NOT IN BUILD, got %d", tagged);
    /* Drawn at x = 4: 314 px. */
    CHECK(max_px <= 314u, "widest why line %u px", max_px);
    printf("  widest why line %u px\n", max_px);

    /* Edges and the negative control: a buffer too small writes nothing. */
    CHECK(meter_why_line(line, 8, "UNVERIFIED", "No AC source") == 0 && line[0] == '\0',
          "short buffer must write nothing");
    CHECK(meter_why_line(line, sizeof line, "", "x") == 0, "empty tag");
    CHECK(meter_why_line(NULL, 10, "A", "b") == 0, "NULL out");
    CHECK(meter_why_line(line, sizeof line, "A", "b") == 4 && strcmp(line, "A: b") == 0,
          "format: %s", line);
}

/* ═══════════════════════════════════════════════════════════════════
 * Popup tick edges (mode_popup.h)
 * ═══════════════════════════════════════════════════════════════════ */

typedef mode_popup_step_t (*step_fn)(bool, bool *);

static mode_popup_step_t mut_no_erase(bool active, bool *shown)
{
    (void)shown;                    /* the box is never taken down */
    return active ? MODE_POPUP_TICK : MODE_POPUP_IDLE;
}
static mode_popup_step_t mut_erase_every_idle(bool active, bool *shown)
{
    (void)shown;                    /* a repaint on every quiet tick */
    return active ? MODE_POPUP_TICK : MODE_POPUP_ERASE;
}

/* A popup of 3 ticks, quiet, another of 2 ticks, quiet: count the steps. */
static int popup_sequence_bad(step_fn fn)
{
    static const bool act[] = { 0, 0, 1, 1, 1, 0, 0, 0, 1, 1, 0, 0 };
    static const mode_popup_step_t want[] = {
        MODE_POPUP_IDLE, MODE_POPUP_IDLE, MODE_POPUP_TICK, MODE_POPUP_TICK, MODE_POPUP_TICK,
        MODE_POPUP_ERASE, MODE_POPUP_IDLE, MODE_POPUP_IDLE, MODE_POPUP_TICK, MODE_POPUP_TICK,
        MODE_POPUP_ERASE, MODE_POPUP_IDLE,
    };
    bool shown = false;
    int bad = 0;
    for (unsigned i = 0; i < sizeof act / sizeof act[0]; i++)
        if (fn(act[i], &shown) != want[i]) bad++;
    return bad;
}

static void test_popup_step(void)
{
    printf("[popup] tick while up, one erase when it ends\n");
    CHECK(popup_sequence_bad(mode_popup_step) == 0, "mode_popup_step() sequence");
    CHECK(popup_sequence_bad(mut_no_erase) > 0, "mutant: no erase not caught");
    CHECK(popup_sequence_bad(mut_erase_every_idle) > 0, "mutant: erase every idle not caught");
}

/* Body of the test, run once per font family (main below). */
static int test_body(void)
{
    printf("=== meter key map host tests ===\n");
    test_plan();
    test_hints();
    test_why_line();
    test_popup_step();
    printf("=== %d checks, %d failed ===\n", checks, failed);
    return failed ? 1 : 0;
}

int main(void)
{
    return font_test_each_family(test_body);
}
