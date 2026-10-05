/*
 * OpenScope 2C53T - Menu renderer
 *
 * Draws whatever the single menu (menu.c + menu_tree.c) is showing:
 *   - the row list: breadcrumb title, 7 rows with their value on the right,
 *     a scroll bar when the page is longer, disabled rows greyed, and one
 *     footer line under the list for the selected row — the pending
 *     confirmation's consequence, the reason a row is disabled, or a note;
 *   - the About screen, with the real build stamp;
 *   - the three tool screens (drawn by their own modules).
 * The hint line in the bottom bar (status_bar.c) says what the keys do.
 *
 * Rows y 42..209, footer 210..223, bottom bar 224..239.
 */

#include "ui.h"
#include "lcd.h"
#include "font.h"
#include "theme.h"
#include "watchdog.h"
#include "scope_state.h"
#include "shared_mem.h"
#include "usb_debug.h"
#include "menu.h"
#include "menu_tree.h"
#include <stdio.h>
#include <string.h>

/* Layout constants */
#define MENU_TITLE_Y    18
#define MENU_TOP        42
#define MENU_ITEM_H     24
#define MENU_LEFT       16
#define MENU_WIDTH      288
#define MENU_FOOTER_Y   (MENU_TOP + (int)MENU_VISIBLE_ROWS * MENU_ITEM_H)   /* 210 */
#define MENU_SCROLL_X   (LCD_WIDTH - 5)

_Static_assert(MENU_FOOTER_Y + 14 <= LCD_HEIGHT - 16,
               "menu rows + footer must stay above the bottom bar");

/* ═══════════════════════════════════════════════════════════════════
 * Row list
 * ═══════════════════════════════════════════════════════════════════ */

static void draw_title(const menu_nav_t *nav, const theme_t *th)
{
    /* Breadcrumb "Menu > Channel 1". Built on the stack (≤ 4 short titles). */
    char crumb[64];
    size_t len = 0;
    crumb[0] = '\0';
    for (uint8_t d = 0; d <= nav->depth && d < MENU_MAX_DEPTH; d++) {
        const menu_page_t *pg = menu_page_at(nav, d);
        if (pg == NULL) break;
        int w = snprintf(crumb + len, sizeof(crumb) - len, "%s%s",
                         d ? " > " : "", pg->title);
        if (w < 0 || (size_t)w >= sizeof(crumb) - len) break;
        len += (size_t)w;
    }
    const font_t *f = (font_string_width(crumb, &font_large) <= LCD_WIDTH - 16)
                      ? &font_large : &font_medium;
    uint16_t y = (f == &font_large) ? MENU_TITLE_Y : MENU_TITLE_Y + 4;
    font_draw_string(8, y, crumb, th->text_primary, th->background, f);
}

static void draw_row(const menu_row_t *r, uint8_t row_on_screen, bool selected,
                     bool armed, const theme_t *th)
{
    char vbuf[24];
    uint16_t y = (uint16_t)(MENU_TOP + row_on_screen * MENU_ITEM_H);
    const bool disabled = (ui_menu_row_disabled(r) != NULL);

    /* One selection style (phase 2): the selected row is an accent bar and
     * everything on it is accent_text -- the same box that marks the owner
     * of the arrows on the scope screen. An ARMED row is a warning bar with
     * `background` text (text on a filled semantic colour, theme.h). A
     * selected but DISABLED row gets a neutral panel bar in secondary text:
     * you are on it, it will not act, the footer says why. */
    uint16_t bg = th->background, fg, vcol, mark;
    if (armed) {
        bg = th->warning;
        fg = vcol = mark = th->background;
    } else if (selected && disabled) {
        bg = th->panel_bg;
        fg = vcol = mark = th->text_secondary;
    } else if (selected) {
        bg = th->accent;
        fg = vcol = mark = th->accent_text;
    } else {
        fg   = disabled ? th->text_disabled : th->text_secondary;
        vcol = disabled ? th->text_disabled
             : (r->kind == MENU_ROW_INFO) ? th->text_secondary : th->highlight;
        mark = th->highlight;
    }
    if (selected || armed)
        lcd_fill_rect(MENU_LEFT - 4, y, MENU_WIDTH + 8, MENU_ITEM_H - 2, bg);

    if (selected)
        font_draw_string(MENU_LEFT, y + 4, armed ? "!" : ">", mark, bg, &font_medium);

    font_draw_string(MENU_LEFT + 16, y + 4, r->label, fg, bg, &font_medium);

    const char *val = ui_menu_row_value(r, vbuf, sizeof(vbuf));
    const uint16_t vx = MENU_LEFT + MENU_WIDTH - 8;

    if (r->kind == MENU_ROW_SUBMENU) {
        font_draw_string_right(vx, y + 4, ">", vcol, bg, &font_medium);
    } else if (r->kind == MENU_ROW_ENUM && val != NULL && selected && !disabled) {
        /* The selected ENUM row shows that LEFT/RIGHT change it in place. */
        char shown[32];
        snprintf(shown, sizeof(shown), "< %s >", val);
        font_draw_string_right(vx, y + 4, shown, vcol, bg, &font_medium);
    } else if (val != NULL) {
        font_draw_string_right(vx, y + 4, val, vcol, bg, &font_medium);
    } else if (r->kind == MENU_ROW_ACTION) {
        font_draw_string_right(vx, y + 4, ">", vcol, bg, &font_medium);
    }
}

static void draw_scroll_bar(uint8_t count, uint8_t top, const theme_t *th)
{
    if (count <= MENU_VISIBLE_ROWS) return;
    const uint16_t track_h = (uint16_t)(MENU_VISIBLE_ROWS * MENU_ITEM_H - 2);
    lcd_fill_rect(MENU_SCROLL_X, MENU_TOP, 2, track_h, th->grid);
    uint16_t thumb_h = (uint16_t)(track_h * MENU_VISIBLE_ROWS / count);
    uint16_t thumb_y = (uint16_t)(MENU_TOP + (uint32_t)track_h * top / count);
    if (thumb_h < 8) thumb_h = 8;
    if (thumb_y + thumb_h > MENU_TOP + track_h) thumb_y = (uint16_t)(MENU_TOP + track_h - thumb_h);
    lcd_fill_rect(MENU_SCROLL_X, thumb_y, 2, thumb_h, th->highlight);
}

static void draw_footer(const menu_nav_t *nav, const theme_t *th)
{
    const menu_row_t *r = menu_selected_row(nav);
    if (r == NULL) return;

    const char *text = NULL;
    uint16_t col = th->text_secondary;
    const char *why = ui_menu_row_disabled(r);

    if (menu_is_armed(nav)) {
        text = ui_menu_row_consequence(r);
        col  = th->warning;
    } else if (ui_menu_refusal() != NULL) {
        /* The key just pressed was refused: say why, in the warning colour,
         * until the next key (an unavailable VALUE has no other place). */
        text = ui_menu_refusal();
        col  = th->warning;
    } else if (why != NULL) {
        text = why;
        col  = th->text_secondary;
    } else {
        text = ui_menu_row_note(r);
    }
    if (text != NULL)
        font_draw_string(MENU_LEFT, MENU_FOOTER_Y + 1, text, col, th->background, &font_small);
}

static void draw_menu_list(void)
{
    const theme_t *th = theme_get();
    const menu_nav_t *nav = ui_menu_nav();

    lcd_fill_rect(0, 16, LCD_WIDTH, LCD_HEIGHT - 32, th->background);

    const menu_page_t *pg = menu_current_page(nav);
    if (pg == NULL) return;

    draw_title(nav, th);

    const uint8_t top = menu_scroll(nav);
    const uint8_t sel = menu_selected(nav);
    const bool armed  = menu_is_armed(nav);
    for (uint8_t i = 0; i < MENU_VISIBLE_ROWS; i++) {
        uint8_t idx = (uint8_t)(top + i);
        if (idx >= pg->count) break;
        draw_row(&pg->rows[idx], i, idx == sel, armed && idx == sel, th);
    }
    draw_scroll_bar(pg->count, top, th);
    draw_footer(nav, th);
}

/* ═══════════════════════════════════════════════════════════════════
 * About screen
 * ═══════════════════════════════════════════════════════════════════ */

static void draw_settings_about(void)
{
    const theme_t *th = theme_get();

    lcd_fill_rect(0, 16, LCD_WIDTH, LCD_HEIGHT - 32, th->background);

    font_draw_string_center(LCD_WIDTH / 2, 20, "About",
                            th->text_primary, th->background, &font_large);

    uint16_t y = 55;
    uint16_t fg = th->text_secondary;
    uint16_t bg = th->background;

    font_draw_string(MENU_LEFT, y, "OpenScope 2C53T", th->text_primary, bg, &font_medium);
    y += 22;
    /* The build stamp `version` prints and STATUS reports — one string,
     * from usb_debug.c. "Custom Firmware v0.2" was here until 2026-10-02:
     * stale by two releases and true of no build. */
    {
        const char *v = usb_debug_fw_version();
        char line[48];
        snprintf(line, sizeof(line), "Build: %s",
                 (strncmp(v, "OpenScope ", 10) == 0) ? v + 10 : v);
        font_draw_string(MENU_LEFT, y, line, fg, bg, &font_medium);
    }
    y += 22;
    font_draw_string(MENU_LEFT, y, "MCU: AT32F403A @240MHz", fg, bg, &font_medium);
    y += 22;
    font_draw_string(MENU_LEFT, y, "LCD: ST7789V 320x240", fg, bg, &font_medium);
    y += 22;
    font_draw_string(MENU_LEFT, y, "RTOS: FreeRTOS", fg, bg, &font_medium);
    y += 26;

    /* Pool status */
    {
        char pbuf[40];
        snprintf(pbuf, sizeof(pbuf), "Pool: %s (%luKB)",
                 shared_mem_owner_name(),
                 (unsigned long)(shared_mem_owner_need() / 1024));
        font_draw_string(MENU_LEFT, y, pbuf, th->highlight, bg, &font_small);
        y += 14;
        snprintf(pbuf, sizeof(pbuf), "Heap free: %luB  Transitions: %lu",
                 (unsigned long)xPortGetFreeHeapSize(),
                 (unsigned long)shared_mem_transition_count());
        font_draw_string(MENU_LEFT, y, pbuf, fg, bg, &font_small);
    }
    y += 20;

    font_draw_string(MENU_LEFT, y, "License: GPL v3",
                     th->text_secondary, bg, &font_small);
}

/* ═══════════════════════════════════════════════════════════════════
 * Public entry point
 * ═══════════════════════════════════════════════════════════════════ */

void draw_settings_screen(void)
{
    switch (ui_menu_screen()) {
    case UI_MENU_SCREEN_ABOUT:     draw_settings_about();          break;
    case UI_MENU_SCREEN_COMPONENT: draw_component_test_screen();   break;
    case UI_MENU_SCREEN_RESISTOR:  draw_resistor_calc_screen();    break;
    case UI_MENU_SCREEN_BODE:      draw_bode_screen();             break;
    default:                       draw_menu_list();               break;
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Task health diagnostics panel
 * ═══════════════════════════════════════════════════════════════════ */

void draw_health_panel(uint16_t y_start)
{
    const task_health_t *tasks = health_get_tasks();
    int count = health_get_count();
    char buf[40];

    const theme_t *th = theme_get();
    const uint16_t bg = th->background;
    lcd_fill_rect(0, y_start - 4, LCD_WIDTH, LCD_HEIGHT - y_start + 4, bg);
    font_draw_string(10, y_start - 2, "TASK HEALTH",
                     th->text_secondary, bg, &font_small);

    for (int i = 0; i < count && i < 4; i++) {
        uint16_t y = y_start + 14 + i * 16;
        bool stalled = health_is_stalled(i);
        uint16_t fg = stalled ? th->warning : th->success;

        snprintf(buf, sizeof(buf), "%-8s", tasks[i].name);
        font_draw_string(10, y, buf, fg, bg, &font_small);

        snprintf(buf, sizeof(buf), "stk:%3lu",
                 (unsigned long)tasks[i].stack_hwm);
        font_draw_string(80, y, buf, th->text_secondary, bg, &font_small);

        font_draw_string(170, y, stalled ? "STALL" : "OK",
                         fg, bg, &font_small);
    }
}
