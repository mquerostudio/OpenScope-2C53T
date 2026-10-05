/*
 * OpenScope 2C53T - Status Bar and Splash Screen UI
 */

#include "ui.h"
#include "lcd.h"
#include "font.h"
#include "theme.h"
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

/* Draw the top status bar */
void draw_status_bar(void)
{
    const theme_t *th = theme_get();

    /* Full clear only on first draw or mode change */
    if (!status_bar_drawn) {
        lcd_fill_rect(0, 0, LCD_WIDTH, 16, th->status_bar_bg);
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
    {
        const uint16_t pw = font_string_width(SB_PC_TEXT, &font_small);
        const uint16_t pr = scope_rd_pc_right(font_string_width("2C53T", &font_small));
        if (usb_debug_connected())
            font_draw_string_right(pr, 2, SB_PC_TEXT, th->highlight, th->status_bar_bg,
                                   &font_small);
        else
            lcd_fill_rect((uint16_t)(pr - pw), 2, pw, font_small.height, th->status_bar_bg);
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
        const uint16_t gw = font_string_width(SB_GEN_TEXT, &font_small);
        const uint16_t gr = scope_rd_gen_right(font_string_width("2C53T", &font_small),
                                               font_string_width(SB_PC_TEXT, &font_small));
        if (dac_output_is_running())
            font_draw_string_right(gr, 2, SB_GEN_TEXT, th->caution, th->status_bar_bg,
                                   &font_small);
        else
            lcd_fill_rect((uint16_t)(gr - gw), 2, gw, font_small.height, th->status_bar_bg);
    }

    /* Mode indicator (pad to fixed width to overwrite old text). Highlight,
     * not success: the mode is not a pass/OK state. */
    const char *mode_names[] = { "SCOPE ", "METER ", "SIGGEN", "MENU  " };
    font_draw_string(SB_MODE_X, 2, mode_names[current_mode],
                     th->highlight, th->status_bar_bg, &font_small);

    /* Battery status */
    {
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
static uint16_t bar_item(uint16_t x, const char *text, uint16_t col, bool boxed,
                         const theme_t *th)
{
    const uint16_t ib = th->status_bar_bg;
    const uint16_t w = font_string_width(text, &font_small);
    if (boxed) {
        lcd_fill_rect(x, SCOPE_BAR_TOP + 1, (uint16_t)(w + 6), 13, th->accent);
        font_draw_string((uint16_t)(x + 3), SCOPE_BAR_STATE_Y, text, th->accent_text, th->accent,
                         &font_small);
    } else {
        font_draw_string((uint16_t)(x + 3), SCOPE_BAR_STATE_Y, text, col, ib, &font_small);
    }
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
    char it_long[2][SCOPE_RD_ITEM_MAX], it_short[2][SCOPE_RD_ITEM_MAX];
    char tr[SCOPE_RD_ITEM_MAX], hb[SCOPE_RD_ITEM_MAX];
    for (uint8_t ch = 1; ch <= 2; ch++) {
        const channel_state_t *cs = (ch == 1) ? &ss->ch1 : &ss->ch2;
        char vd[12];
        scope_cal_range_label(ch, cs->vdiv_idx, vd, sizeof(vd));
        const bool ac = (cs->coupling == COUPLING_AC);
        scope_rd_channel_item(ch, cs->enabled, vd, ac, true,  it_long[ch - 1], SCOPE_RD_ITEM_MAX);
        scope_rd_channel_item(ch, cs->enabled, vd, ac, false, it_short[ch - 1], SCOPE_RD_ITEM_MAX);
    }
    /* Trigger mode and edge ('^' rising, 'v' falling: font_small is ASCII). */
    snprintf(tr, sizeof(tr), "%s %c", trigger_mode_labels[ss->trigger.mode],
             (ss->trigger.edge == TRIG_FALLING) ? 'v' : '^');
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
        fin.ch_long[i]  = font_string_width(it_long[i], &font_small);
        fin.ch_short[i] = font_string_width(it_short[i], &font_small);
    }
    fin.trig = font_string_width(tr, &font_small);
    fin.stop = ss->running ? 0u : font_string_width("STOP", &font_small);
    fin.h    = font_string_width(hb, &font_small);
    const scope_rd_bar_fit_t fit = scope_rd_bar_fit(&fin);

    for (uint8_t ch = 1; ch <= 2; ch++) {
        const channel_state_t *cs = (ch == 1) ? &ss->ch1 : &ss->ch2;
        const uint16_t col = cs->enabled ? ((ch == 1) ? th->ch1 : th->ch2) : th->text_secondary;
        x = bar_item(x, fit.long_prefix ? it_long[ch - 1] : it_short[ch - 1], col,
                     base && !stop_view && active_channel == (uint8_t)(ch - 1u), th);
    }
    /* Boxed while TRIGGER owns the arrows. */
    x = bar_item(x, tr, th->trigger, focus == SCOPE_FOCUS_TRIGGER, th);
    /* STOP, when the fit kept it (bar_fit's rung 0). */
    if (fit.stop)
        x = bar_item(x, "STOP", th->warning, false, th);
    /* H=, right-aligned; boxed in the base state, where LEFT/RIGHT change it. */
    (void)bar_item((uint16_t)(LCD_WIDTH - fin.h - 8), hb, th->text_primary, base, th);
    (void)x;

    const char *h = ui_hint_now();
    if (h != NULL)
        font_draw_string(2, SCOPE_BAR_HINT_Y, h,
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
            font_draw_string(2, LCD_HEIGHT - 14, h, th->text_secondary, ib, &font_small);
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
            font_draw_string(2, LCD_HEIGHT - 14, h,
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
