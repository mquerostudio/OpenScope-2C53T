/*
 * OpenScope 2C53T - Status Bar and Splash Screen UI
 */

#include "ui.h"
#include "lcd.h"
#include "font.h"
#include "theme.h"
#include "icons.h"
#include "scope_state.h"
#include "scope_cal.h"
#include "scope_timebase.h"
#include "battery.h"
#include "screenshot_store.h"
#include "menu_tree.h"
#include "menu.h"
#include "hints.h"
#include "input_handler.h"   /* input_autoset_active() */
#include "scope_mask.h"
#include "meter_keys.h"
#include "siggen_ui.h"
#include "signal_gen.h"
#include "scope_readout.h"
#include "usb_debug.h"
#include "dac_output.h"
#include "at32f403a_407.h"
#include <stdio.h>
#include <string.h>

/* Track whether status bar has been drawn once (first draw needs full clear) */
static uint8_t status_bar_drawn = 0;

/*
 * Battery with icons (Menu > Display > Icons): everything right-aligned to
 * SB_BATT_RIGHT inside one box that is cleared first, so a shorter state
 * leaves no ghost of a longer one. The box is the widest of the three states
 * (scope_readout.h; tests/test_icons.c keeps it clear of "2C53T").
 *   normal    [battery, filled to the level][gap]"85"  (level colour)
 *   charging  [bolt][gap][battery outline]              (success)
 *   critical  [warning][gap]"LOW", flashing             (warning) -- the word
 *             stays: a warning sign alone does not say what is low.
 */
static uint16_t s_batt_key = 0xFFFFu;   /* what the icon battery shows now */

static void draw_battery_icons(const theme_t *th)
{
    /* Repaint only on a change (the box is cleared first, so an unchanged
     * repaint every second would blink): state, level, flash phase. */
    const uint16_t key = battery_is_critical() ? (uint16_t)(0x200u | (uptime_seconds & 1u))
                       : battery_is_charging() ? 0x100u : (uint16_t)battery_percent();
    if (key == s_batt_key)
        return;
    s_batt_key = key;
    const uint16_t bg = th->status_bar_bg;
    const uint16_t h = font_small.height;
    const uint16_t gap = SB_ICON_GAP;
    const uint16_t wb = icon_width(ICON_BATTERY);
    uint16_t box = (uint16_t)(wb + gap + font_string_width(SB_BATT_ICON_TEXT, &font_small));
    const uint16_t box_chg = (uint16_t)(icon_width(ICON_BOLT) + gap + wb);
    const uint16_t box_low = (uint16_t)(icon_width(ICON_WARNING) + gap +
                                        font_string_width("LOW", &font_small));
    if (box_chg > box) box = box_chg;
    if (box_low > box) box = box_low;
    lcd_fill_rect((uint16_t)(SB_BATT_RIGHT - box), 2, box, h, bg);

    if (battery_is_critical()) {
        const uint16_t c = (uptime_seconds & 1) ? th->warning : bg;
        const uint16_t tw = font_string_width("LOW", &font_small);
        font_draw_string_right(SB_BATT_RIGHT, 2, "LOW", c, bg, &font_small);
        (void)icon_draw((uint16_t)(SB_BATT_RIGHT - tw - gap - icon_width(ICON_WARNING)), 2, h,
                        ICON_WARNING, c, bg);
        return;
    }
    if (battery_is_charging()) {
        const uint16_t xb = (uint16_t)(SB_BATT_RIGHT - wb);
        (void)icon_draw(xb, 2, h, ICON_BATTERY, th->success, bg);
        (void)icon_draw((uint16_t)(xb - gap - icon_width(ICON_BOLT)), 2, h, ICON_BOLT,
                        th->success, bg);
        return;
    }
    const uint8_t pct = battery_percent();
    const uint16_t col = (pct <= 15) ? th->warning : (pct <= 30) ? th->caution : th->success;
    char buf[8];
    snprintf(buf, sizeof(buf), "%u", (unsigned)pct);
    const uint16_t tw = font_string_width(buf, &font_small);
    font_draw_string_right(SB_BATT_RIGHT, 2, buf, col, bg, &font_small);
    const uint16_t xb = (uint16_t)(SB_BATT_RIGHT - tw - gap - wb);
    (void)icon_draw(xb, 2, h, ICON_BATTERY, col, bg);
    /* The level: the icon's 10x6 inside (columns 1..10, rows 1..6 of the
     * 14x8 bitmap) less a 1-px margin = 8 columns x 4 rows, filled from the
     * left in proportion, at least one column above 0 %. */
    const uint16_t top = (uint16_t)(2u + (h - icon_table[ICON_BATTERY].h) / 2u);
    uint16_t fill = (uint16_t)((pct * 8u + 50u) / 100u);
    if (fill == 0u && pct > 0u) fill = 1u;
    if (fill > 8u) fill = 8u;
    if (fill)
        lcd_fill_rect((uint16_t)(xb + 2u), (uint16_t)(top + 2u), fill, 4u, col);
}

/* A top-bar tag in its fixed box [right - box_w, right): the text or the
 * icon right-aligned, opaque, the rest of the box filled -- every pixel of the
 * box written once with its final colour, so the 1 s repaint does not blink;
 * when `on` is false the box is cleared. */
static void sb_tag(uint16_t right, uint16_t box_w, bool on, bool icons, icon_id_t icon,
                   const char *text, uint16_t fg, const theme_t *th)
{
    const uint16_t bg = th->status_bar_bg;
    const uint16_t h = font_small.height;
    if (!on) {
        lcd_fill_rect((uint16_t)(right - box_w), 2, box_w, h, bg);
        return;
    }
    uint16_t w;
    if (icons) {
        w = icon_width(icon);
        (void)icon_draw((uint16_t)(right - w), 2, (uint8_t)h, icon, fg, bg);
    } else {
        w = font_string_width(text, &font_small);
        font_draw_string_right(right, 2, text, fg, bg, &font_small);
    }
    if (box_w > w)
        lcd_fill_rect((uint16_t)(right - box_w), 2, (uint16_t)(box_w - w), h, bg);
}

/* Draw the top status bar */
void draw_status_bar(void)
{
    const theme_t *th = theme_get();

    /* Full clear only on first draw or mode change */
    if (!status_bar_drawn) {
        lcd_fill_rect(0, 0, LCD_WIDTH, 16, th->status_bar_bg);
        s_batt_key = 0xFFFFu;   /* the icon battery repaints on the new bar */
        /* Title in primary text, model in secondary: neither names a
         * channel, so neither borrows a trace colour (it was CH2 cyan). */
        font_draw_string(4, 2, "OpenScope", th->text_primary, th->status_bar_bg, &font_small);
        font_draw_string_right(SB_MODEL_RIGHT, 2, "2C53T",
                               th->text_secondary, th->status_bar_bg, &font_small);
        status_bar_drawn = 1;
    }

    /* "PC" while a USB host has the port configured (UX §7). From
     * usb_debug_connected() (CDC CONFIGURED), never from battery_is_charging()
     * ("PB1 above 4300 mV"): a wall charger trips that with no host at all.
     * Left of the model name, where no mode name reaches (host test); the
     * 1 s status tick repaints it, so it follows a plug or unplug within 1 s.
     * Opaque text over its own fixed box, so clearing it leaves no ghost. */
    const bool icons = icons_enabled();
    {
        /* Box = the wider of "PC" and its icon in both modes (sb_box_w). */
        const uint16_t pw = sb_box_w(font_string_width(SB_PC_TEXT, &font_small),
                                     icon_width(ICON_PC));
        const uint16_t pr = scope_rd_pc_right(font_string_width("2C53T", &font_small));
        sb_tag(pr, pw, usb_debug_connected(), icons, ICON_PC, SB_PC_TEXT, th->highlight, th);
    }

    /* "GEN" while the generator drives DAC2/PA5 (dac_output_is_running(),
     * the pin's real state, not the requested one), in EVERY mode: in the
     * warm-handoff family leaving the generator for the scope keeps the
     * output running into a probe (docs/ux-phase-1/siggen.md section 6), and
     * without this nothing on the scope screen says the jack is driven. Its
     * own fixed box left of PC (scope_rd_gen_right, host-tested clear of the
     * mode name, PC and the model); opaque text or a clear, so no ghost; the
     * 1 s status tick repaints it, so it follows OK within 1 s. */
    {
        const uint16_t gw = sb_box_w(font_string_width(SB_GEN_TEXT, &font_small),
                                     icon_width(ICON_GEN));
        const uint16_t gr = scope_rd_gen_right(font_string_width("2C53T", &font_small),
                                               sb_box_w(font_string_width(SB_PC_TEXT, &font_small),
                                                        icon_width(ICON_PC)));
        sb_tag(gr, gw, dac_output_is_running(), icons, ICON_GEN, SB_GEN_TEXT, th->caution, th);
    }

    /* Mode indicator (pad to fixed width to overwrite old text). Highlight,
     * not success: the mode is not a pass/OK state. */
    const char *mode_names[] = { "SCOPE ", "METER ", "SIGGEN", "MENU  " };
    font_draw_string(SB_MODE_X, 2, mode_names[current_mode],
                     th->highlight, th->status_bar_bg, &font_small);

    /* Battery status */
    if (icons) {
        draw_battery_icons(th);
    } else {
        char buf[12];
        if (battery_is_critical()) {
            /* Flash LOW warning — alternates red/dark each second */
            uint16_t color = (uptime_seconds & 1) ? th->warning : th->status_bar_bg;
            snprintf(buf, sizeof(buf), " LOW");
            font_draw_string_right(LCD_WIDTH - 4, 2, buf,
                                   color, th->status_bar_bg, &font_small);
        } else if (battery_is_charging()) {
            snprintf(buf, sizeof(buf), " CHG");
            font_draw_string_right(LCD_WIDTH - 4, 2, buf,
                                   th->success, th->status_bar_bg, &font_small);
        } else {
            uint8_t pct = battery_percent();
            snprintf(buf, sizeof(buf), "%3d%%", pct);
            uint16_t bat_color = (pct <= 15) ? th->warning :
                                 (pct <= 30) ? th->caution : th->success;
            font_draw_string_right(LCD_WIDTH - 4, 2, buf,
                                   bat_color, th->status_bar_bg, &font_small);
        }
    }

    /* Auto-shutdown at critical battery — protect the LiPo cell */
    if (battery_is_critical()) {
        static uint8_t shutdown_timer = 0;
        shutdown_timer++;
        if (shutdown_timer >= 30) {  /* 30 seconds of critical = shutdown */
            /* A shell `screen save` in flight finishes before the rail drops
             * (a cut mid-apply tears volume "2:" metadata) and before this
             * overlay paints into the shadow it is streaming. Bounded; never
             * given back — we power off. */
            (void)screenshot_store_lock(SCREENSHOT_LOCK_TIMEOUT_MS);
            lcd_fill_rect(40, 80, 240, 80, th->panel_bg);
            font_draw_string_center(160, 95, "Battery Critical",
                                    th->warning, th->panel_bg, &font_large);
            font_draw_string_center(160, 130, "Shutting down...",
                                    th->text_secondary, th->panel_bg, &font_medium);
            /* Brief delay so user can see the message */
            for (volatile uint32_t d = 0; d < 100000000; d++);
            GPIOC->clr = (1U << 9);  /* PC9 LOW = power off */
            while (1);
        }
    }
}

void ui_draw_demo_tag(uint16_t x_right, uint16_t y)
{
    const theme_t *th = theme_get();
    const uint16_t w = (uint16_t)(font_string_width("DEMO", &font_small) + 6);
    const uint16_t x = (x_right > w) ? (uint16_t)(x_right - w) : 0u;
    /* DEMO data is not an error: caution (amber), and text on a filled
     * semantic colour is `background` (theme.h). */
    lcd_fill_rect(x, y, w, 13, th->caution);
    font_draw_string(x + 3, y, "DEMO", th->background, th->caution, &font_small);
}

/* Force full redraw on next status bar update (call on theme/mode change) */
void status_bar_invalidate(void)
{
    status_bar_drawn = 0;
}

/* ═══════════════════════════════════════════════════════════════════
 * Bottom bar
 * ═══════════════════════════════════════════════════════════════════ */

/* hints.h mirrors these enums so it can stay free of ui.h; keep them equal.
 * (Compared as int: they are different enum types on purpose.) */
#define SAME(a, b) ((int)(a) == (int)(b))
_Static_assert(SAME(HINT_MODE_SCOPE, MODE_OSCILLOSCOPE) && SAME(HINT_MODE_METER, MODE_MULTIMETER) &&
               SAME(HINT_MODE_SIGGEN, MODE_SIGNAL_GEN) && SAME(HINT_MODE_MENU, MODE_SETTINGS),
               "hints.h mode enum out of step with ui.h");
_Static_assert(SAME(HINT_FOCUS_BASE, SCOPE_FOCUS_BASE) && SAME(HINT_FOCUS_TRIGGER, SCOPE_FOCUS_TRIGGER) &&
               SAME(HINT_FOCUS_CURSOR, SCOPE_FOCUS_CURSOR) && SAME(HINT_FOCUS_MASK, SCOPE_FOCUS_MASK),
               "hints.h focus enum out of step");
_Static_assert(SAME(HINT_CURSOR_OFF, CURSOR_OFF) && SAME(HINT_CURSOR_TIME, CURSOR_VERTICAL) &&
               SAME(HINT_CURSOR_VOLTS, CURSOR_HORIZONTAL) && SAME(HINT_CURSOR_BOTH, CURSOR_BOTH),
               "hints.h cursor enum out of step");
_Static_assert(SAME(HINT_SEL_V1, CURSOR_SEL_V1) && SAME(HINT_SEL_V2, CURSOR_SEL_V2) &&
               SAME(HINT_SEL_H1, CURSOR_SEL_H1) && SAME(HINT_SEL_H2, CURSOR_SEL_H2),
               "hints.h cursor-select enum out of step");
_Static_assert(SAME(HINT_SCREEN_LIST, UI_MENU_SCREEN_LIST) && SAME(HINT_SCREEN_ABOUT, UI_MENU_SCREEN_ABOUT) &&
               SAME(HINT_SCREEN_COMPONENT, UI_MENU_SCREEN_COMPONENT) &&
               SAME(HINT_SCREEN_RESISTOR, UI_MENU_SCREEN_RESISTOR) &&
               SAME(HINT_SCREEN_BODE, UI_MENU_SCREEN_BODE), "hints.h screen enum out of step");
_Static_assert(SAME(HINT_ROW_SUBMENU, MENU_ROW_SUBMENU) && SAME(HINT_ROW_ENUM, MENU_ROW_ENUM) &&
               SAME(HINT_ROW_ACTION, MENU_ROW_ACTION) && SAME(HINT_ROW_CONFIRM, MENU_ROW_CONFIRM) &&
               SAME(HINT_ROW_INFO, MENU_ROW_INFO), "hints.h row-kind enum out of step");
#ifdef FEATURE_FFT
_Static_assert(SAME(HINT_VIEW_TIME, SCOPE_VIEW_TIME) && SAME(HINT_VIEW_FFT, SCOPE_VIEW_FFT) &&
               SAME(HINT_VIEW_SPLIT, SCOPE_VIEW_SPLIT) && SAME(HINT_VIEW_WATERFALL, SCOPE_VIEW_WATERFALL) &&
               SAME(HINT_VIEW_XY, SCOPE_VIEW_XY), "hints.h view enum out of step");
#endif
#undef SAME
/* test_hints.c models the strip drawn from HINT_X on a HINT_LCD_WIDTH panel. */
_Static_assert(HINT_LCD_WIDTH == LCD_WIDTH, "hints.h panel width out of step with lcd.h");
_Static_assert(HINT_X + HINT_MAX_PX <= LCD_WIDTH, "HINT_MAX_PX from HINT_X runs off the panel");

static uint8_t current_view(void)
{
#ifdef FEATURE_FFT
    return (uint8_t)scope_view;
#else
    return HINT_VIEW_TIME;
#endif
}

const char *ui_hint_now(void)
{
    /* The meter and the generator keep their own key maps and hints
     * (meter_keys.c, siggen_form.c); returning them here keeps one answer to
     * "what do the keys do now" for the screen, the info-bar epoch (main.c
     * mixes this address) and a remote client. */
    if (current_mode == MODE_MULTIMETER)
        return meter_key_hint(meter_layout, fuse_view);
    if (current_mode == MODE_SIGNAL_GEN)
        return siggen_ui_hint();

    hint_ctx_t c;
    memset(&c, 0, sizeof c);
    c.mode = (uint8_t)current_mode;
    if (current_mode == MODE_OSCILLOSCOPE) {
        const scope_state_t *ss = scope_state_get();
        c.view        = current_view();
        /* A Mask focus whose mask was cleared from the shell reads as base
         * (the keys normalise it on the next press, input_handler.c). */
        c.focus       = scope_focus_effective(ss->focus, scope_mask_state() != MASK_PF_EMPTY);
        c.running     = ss->running ? 1u : 0u;
        c.cursor_mode = (uint8_t)ss->cursor.mode;
        c.cursor_sel  = (uint8_t)ss->cursor.active;
        c.mask_hold   = scope_mask_hold_active() ? 1u : 0u;
        c.autoset     = input_autoset_active() ? 1u : 0u;   /* binder A */
    } else if (current_mode == MODE_SETTINGS) {
        const menu_nav_t *nav = ui_menu_nav();
        const menu_row_t *r = menu_selected_row(nav);
        c.screen       = ui_menu_screen();
        c.row_kind     = r ? r->kind : (uint8_t)MENU_ROW_INFO;
        c.row_disabled = (r && ui_menu_row_disabled(r)) ? 1u : 0u;
        c.armed        = menu_is_armed(nav) ? 1u : 0u;
        c.at_floor     = menu_at_floor(nav) ? 1u : 0u;
    }
    return hint_text(&c);
}

/* One item of the scope state line. `boxed` marks the owner of the arrows
 * (principle 1.2: the state lives where you look, not in a popup): the item
 * is drawn in the one ownership style every screen shares -- an accent box
 * with accent_text (the cursor tag and the mask slot use it too; phase 2,
 * 2026-10-05; it used to be inverted in the item's own colour, so the
 * marker changed colour with whatever owned the arrows). Returns the x
 * after it. */
static uint16_t bar_item_icon(uint16_t x, const char *text, icon_id_t before,
                              icon_id_t after, uint16_t col, bool boxed, const theme_t *th);

static uint16_t bar_item(uint16_t x, const char *text, uint16_t col, bool boxed,
                         const theme_t *th)
{
    return bar_item_icon(x, text, ICON_COUNT, ICON_COUNT, col, boxed, th);
}

/* Width an icon adds to a state-line item: the icon and its gap; 0 for
 * ICON_COUNT (none). */
static uint16_t icon_extra(icon_id_t id)
{
    return (id < ICON_COUNT) ? (uint16_t)(icon_width(id) + SB_ICON_GAP) : 0u;
}

/* bar_item() with an optional icon before and/or after the text (ICON_COUNT =
 * none; Menu > Display > Icons). Same box, same colours: the icon is drawn
 * transparently in the item's text colour over the box just painted. */
static uint16_t bar_item_icon(uint16_t x, const char *text, icon_id_t before,
                              icon_id_t after, uint16_t col, bool boxed, const theme_t *th)
{
    const uint16_t ib = th->status_bar_bg;
    const uint16_t w = (uint16_t)(font_string_width(text, &font_small) + icon_extra(before) +
                                  icon_extra(after));
    const uint16_t fg = boxed ? th->accent_text : col;
    const uint16_t bg = boxed ? th->accent : ib;
    if (boxed)
        lcd_fill_rect(x, SCOPE_BAR_TOP + 1, (uint16_t)(w + 6), 13, th->accent);
    uint16_t cx = (uint16_t)(x + 3);
    if (before < ICON_COUNT) {
        (void)icon_draw(cx, SCOPE_BAR_STATE_Y, (uint8_t)font_small.height, before, fg, bg);
        cx = (uint16_t)(cx + icon_extra(before));
    }
    cx = (uint16_t)(cx + font_draw_string(cx, SCOPE_BAR_STATE_Y, text, fg, bg, &font_small));
    if (after < ICON_COUNT)
        (void)icon_draw((uint16_t)(cx + SB_ICON_GAP), SCOPE_BAR_STATE_Y,
                        (uint8_t)font_small.height, after, fg, bg);
    return (uint16_t)(x + w + 8);
}

/* Scope TIME view: state line + hint strip, rows SCOPE_BAR_TOP..239. */
static void draw_scope_time_bar(const theme_t *th)
{
    const scope_state_t *ss = scope_state_get();
    const uint16_t ib = th->status_bar_bg;

    lcd_fill_rect(0, SCOPE_BAR_TOP, LCD_WIDTH, LCD_HEIGHT - SCOPE_BAR_TOP, ib);

    /* Mask focus boxes the mask readout instead (scope_ui.c draw_mask_slot):
     * that is where the tolerances and stop-on-fail it adjusts are shown. */
    const uint8_t focus = scope_focus_effective(ss->focus, scope_mask_state() != MASK_PF_EMPTY);
    const bool base = (focus == SCOPE_FOCUS_BASE);
    uint16_t x = 0;

    /*
     * CH1 / CH2: the volts/div is DERIVED from the bench-measured gain for
     * that channel on that range (scope_cal.h), never read from a nominal
     * table; "--" where uncalibrated, "~" where provisional. The ACTIVE
     * channel — the one UP/DN change in the base state — is boxed.
     *
     * Coupling: " AC" after a channel in AC (2026-10-05). It is real since the
     * upstream EXP-70 merge: Menu > Channel > Coupling drives the PD12/PD13
     * relay through fpga_apply_coupling() and the label moves only on a
     * readback-verified landing (coupling_row.c), so ss->chN.coupling is what
     * is in force. DC, the default, is not printed; there is no third state.
     * The line no longer always fits, so scope_rd_bar_fit() degrades it:
     * STOP first (it stays on the trace and in the hint strip), then the short
     * "1:" prefix. Host-tested over every label combination.
     */
    /* Icons (Menu > Display > Icons): the coupling becomes an icon after the
     * channel's V/div -- AC and DC both, DC being the one the text omits --
     * the edge an icon after the trigger mode, STOP gets a square before
     * the word. The fit below is computed with the icons' widths. */
    const bool icons = icons_enabled();
    char it_long[2][SCOPE_RD_ITEM_MAX], it_short[2][SCOPE_RD_ITEM_MAX];
    char tr[SCOPE_RD_ITEM_MAX], hb[SCOPE_RD_ITEM_MAX];
    icon_id_t coup_icon[2] = { ICON_COUNT, ICON_COUNT };
    for (uint8_t ch = 1; ch <= 2; ch++) {
        const channel_state_t *cs = (ch == 1) ? &ss->ch1 : &ss->ch2;
        char vd[12];
        scope_cal_range_label(ch, cs->vdiv_idx, vd, sizeof(vd));
        const bool ac = (cs->coupling == COUPLING_AC);
        if (icons && cs->enabled)
            coup_icon[ch - 1] = ac ? ICON_COUPLING_AC : ICON_COUPLING_DC;
        scope_rd_channel_item(ch, cs->enabled, vd, ac && !icons, true,  it_long[ch - 1],
                              SCOPE_RD_ITEM_MAX);
        scope_rd_channel_item(ch, cs->enabled, vd, ac && !icons, false, it_short[ch - 1],
                              SCOPE_RD_ITEM_MAX);
    }
    /* Trigger mode and edge ('^' rising, 'v' falling: font_small is ASCII;
     * with icons, the edge icon after the mode). */
    const icon_id_t edge_icon = !icons ? ICON_COUNT
                              : (ss->trigger.edge == TRIG_FALLING) ? ICON_EDGE_FALL : ICON_EDGE_RISE;
    if (icons)
        snprintf(tr, sizeof(tr), "%s", trigger_mode_labels[ss->trigger.mode]);
    else
        snprintf(tr, sizeof(tr), "%s %c", trigger_mode_labels[ss->trigger.mode],
                 (ss->trigger.edge == TRIG_FALLING) ? 'v' : '^');
    const icon_id_t stop_icon = icons ? ICON_STOP : ICON_COUNT;
    /* Timebase, DERIVED from the measured sample rate and the renderer's 32
     * samples per division (scope_timebase.h); "--" with no measured rate. */
    /* In STOP the arrows zoom and pan the frozen record (piece 6): H= is
     * the time per division OF THE VIEW, prefixed by its zoom ("x2 H=1.28ms"),
     * and it is the one boxed item -- UP/DN no longer change V/div there. */
    const bool stop_view = !ss->running;
    {
        char tb[12];
        if (stop_view) {
            scope_timebase_label_zoomed(ss->timebase_idx, scope_ui_stopview_width(),
                                        tb, sizeof(tb));
            snprintf(hb, sizeof(hb), "%s H=%s", scope_ui_stopview_label(), tb);
        } else {
            scope_timebase_label(ss->timebase_idx, tb, sizeof(tb));
            snprintf(hb, sizeof(hb), "H=%s", tb);
        }
    }
    scope_rd_bar_in_t fin;
    fin.lcd_w = LCD_WIDTH;
    for (int i = 0; i < 2; i++) {
        fin.ch_long[i]  = (uint16_t)(font_string_width(it_long[i], &font_small) +
                                     icon_extra(coup_icon[i]));
        fin.ch_short[i] = (uint16_t)(font_string_width(it_short[i], &font_small) +
                                     icon_extra(coup_icon[i]));
    }
    fin.trig = (uint16_t)(font_string_width(tr, &font_small) + icon_extra(edge_icon));
    fin.stop = ss->running ? 0u : (uint16_t)(font_string_width("STOP", &font_small) +
                                             icon_extra(stop_icon));
    fin.h    = font_string_width(hb, &font_small);
    const scope_rd_bar_fit_t fit = scope_rd_bar_fit(&fin);

    for (uint8_t ch = 1; ch <= 2; ch++) {
        const channel_state_t *cs = (ch == 1) ? &ss->ch1 : &ss->ch2;
        const uint16_t col = cs->enabled ? ((ch == 1) ? th->ch1 : th->ch2) : th->text_secondary;
        x = bar_item_icon(x, fit.long_prefix ? it_long[ch - 1] : it_short[ch - 1],
                          ICON_COUNT, coup_icon[ch - 1], col,
                          base && !stop_view && active_channel == (uint8_t)(ch - 1u), th);
    }
    /* Boxed while TRIGGER owns the arrows. */
    x = bar_item_icon(x, tr, ICON_COUNT, edge_icon, th->trigger, focus == SCOPE_FOCUS_TRIGGER, th);
    /* STOP, when the fit kept it (bar_fit's rung 0). */
    if (fit.stop)
        x = bar_item_icon(x, "STOP", stop_icon, ICON_COUNT, th->warning, false, th);
    /* H=, right-aligned; boxed in the base state, where LEFT/RIGHT change it. */
    (void)bar_item((uint16_t)(LCD_WIDTH - fin.h - 8), hb, th->text_primary, base, th);
    (void)x;

    const char *h = ui_hint_now();
    if (h != NULL)
        font_draw_string(HINT_X, SCOPE_BAR_HINT_Y, h,
                         base ? th->text_secondary : th->highlight, ib, &font_small);
}

/* Draw the bottom info bar */
void draw_info_bar(void)
{
    const theme_t *th = theme_get();
    uint16_t ib = th->status_bar_bg;

    if (current_mode == MODE_OSCILLOSCOPE && current_view() == HINT_VIEW_TIME) {
        draw_scope_time_bar(th);
        return;
    }

    lcd_fill_rect(0, LCD_HEIGHT - 16, LCD_WIDTH, 16, ib);

    switch (current_mode) {
    case MODE_OSCILLOSCOPE: {
        /* Spectrum and X-Y views: their own panels carry the readings, so the
         * one-line bar is the hint strip, plus the FFT window SEL cycles.
         * ("FFT 4096pt" was printed here; the transform runs on the ~896
         * live samples, so the label is gone rather than corrected.) */
        const char *h = ui_hint_now();
        if (h != NULL)
            font_draw_string(HINT_X, LCD_HEIGHT - 14, h, th->text_secondary, ib, &font_small);
        if (!scope_state_get()->running) {
            /* Stopped: these views have no other STOP mark (the trigger
             * badge is a time-view layer), and while stopped the spectrum is
             * not recomputed, so the window name would show nothing SEL
             * could change. */
            font_draw_string_right(LCD_WIDTH - 2, LCD_HEIGHT - 14, "STOP",
                                   th->warning, ib, &font_small);
            break;
        }
#ifdef FEATURE_FFT
        if (scope_view != SCOPE_VIEW_XY) {
            /* The window SEL cycles: always drawn (it is SEL's only feedback;
             * hints.h reserves its room). AVG / MH only when they also fit. */
            static const char *const win_names[] = { "Rect", "Hann", "Hamm", "BHar", "Flat" };
            const fft_config_t *cfg = fft_get_config();
            const uint16_t hw = h ? font_string_width(h, &font_small) : 0u;
            char wb[20];
            snprintf(wb, sizeof(wb), "%s%s%s",
                     (cfg && cfg->window < FFT_WINDOW_COUNT) ? win_names[cfg->window] : "?",
                     (cfg && cfg->avg_count > 0) ? " AVG" : "",
                     (cfg && cfg->max_hold) ? " MH" : "");
            if (hw + font_string_width(wb, &font_small) + 10 > LCD_WIDTH)
                wb[(cfg && cfg->window < FFT_WINDOW_COUNT) ? 4 : 1] = '\0';
            font_draw_string_right(LCD_WIDTH - 2, LCD_HEIGHT - 14, wb, th->success, ib, &font_small);
        }
#endif
        break;
    }
    case MODE_MULTIMETER: {
        /* The function's name and the meter's hint strip: the keys that act
         * on this view, from the same table as the key map (meter_keys.c).
         * "Auto Range" used to sit here for every function, and "<L/R>"; the
         * range is drawn on the meter screen itself where it applies
         * (meter_ui_range_text), and the hint says what L/R does. Widths:
         * name <= 67 px, hint <= METER_HINT_MAX_PX (tests/test_meter_keys.c). */
        const char *name = meter_submode_name(meter_submode);
        const char *hint = meter_key_hint(meter_layout, fuse_view);
        font_draw_string(4, LCD_HEIGHT - 14, name, th->ch1, ib, &font_small);
        /* Never over the name: a longer name added later costs the hint. */
        if (4u + font_string_width(name, &font_small) + 6u +
            font_string_width(hint, &font_small) <= LCD_WIDTH - 2u)
            font_draw_string_right(LCD_WIDTH - 2, LCD_HEIGHT - 14, hint,
                                   th->text_secondary, ib, &font_small);
        break;
    }
    case MODE_SIGNAL_GEN: {
        /* What the generator is set to: waveform, the ACTUAL frequency, "~"
         * volts, ON/OFF (siggen_format_summary; this used to be a literal
         * "Sine 1.000kHz" / "3.3Vpp"). Widest 188 px (tests/test_siggen.c).
         * Kept fresh by main.c's info_bar_epoch(), which mixes
         * siggen_summary_epoch(). The key hint is the panel's own line just
         * above (siggen_ui.c). */
        char sb[SIGGEN_SUMMARY_MAX];
        if (siggen_format_summary(sb, (int)sizeof sb) > 0)
            font_draw_string(4, LCD_HEIGHT - 14, sb,
                             siggen_get_config()->output_enabled ? th->success : th->ch1,
                             ib, &font_small);
        break;
    }
    case MODE_SETTINGS: {
        /* "MENU/SELECT to navigate" was here: navigation was UP/DOWN/OK. */
        const char *h = ui_hint_now();
        if (h != NULL)
            font_draw_string(HINT_X, LCD_HEIGHT - 14, h,
                             menu_is_armed(ui_menu_nav()) ? th->warning : th->text_secondary,
                             ib, &font_small);
        break;
    }
    default:
        break;
    }
}

/* Boot splash.
 *
 * If a generated splash_image.h exists (see scripts/generate_splash.py — any
 * PNG/JPG dropped at firmware/assets/splash.png, letterboxed to 320x240 and
 * RLE-compressed at build-prep time), draw that. Otherwise fall back to the
 * original text splash, so the build never depends on the asset pipeline. */
#if defined(__has_include)
#  if __has_include("splash_image.h")
#    include "splash_image.h"
#  endif
#endif

void draw_splash(void)
{
#ifdef SPLASH_IMAGE_H
    /* Stream the RLE image straight into one full-screen window. Records are
     * (uint8 run, uint16 LE color); runs cross row boundaries freely. */
    lcd_set_window(0, 0, SPLASH_IMAGE_WIDTH, SPLASH_IMAGE_HEIGHT);
    const uint8_t *p   = splash_image_rle;
    const uint8_t *end = splash_image_rle + sizeof(splash_image_rle);
    while (p + 3 <= end) {
        uint8_t  run   = p[0];
        uint16_t color = (uint16_t)(p[1] | ((uint16_t)p[2] << 8));
        p += 3;
        while (run--)
            lcd_write_data(color);
    }
#else
    /* The theme's own colours (theme_get() is valid before theme_init(): id 0,
     * the default), so this fallback matches the screens that follow it. */
    const theme_t *th = theme_get();
    const uint16_t bg = th->background;
    lcd_clear(bg);

    /* Title - large font, centered */
    font_draw_string_center(LCD_WIDTH / 2, 50, "OpenScope 2C53T",
                            th->highlight, bg, &font_large);

    /* Version */
    font_draw_string_center(LCD_WIDTH / 2, 85, "Custom Firmware v0.1",
                            th->text_primary, bg, &font_medium);

    /* Hardware info */
    font_draw_string_center(LCD_WIDTH / 2, 125, "AT32F403A | FreeRTOS",
                            th->text_secondary, bg, &font_small);
    font_draw_string_center(LCD_WIDTH / 2, 142, "ST7789V 320x240",
                            th->text_secondary, bg, &font_small);

    /* Repo */
    font_draw_string_center(LCD_WIDTH / 2, 190, "github.com/",
                            th->text_disabled, bg, &font_small);
    font_draw_string_center(LCD_WIDTH / 2, 206, "DavidClawson/OpenScope-2C53T",
                            th->text_disabled, bg, &font_small);
#endif
}
