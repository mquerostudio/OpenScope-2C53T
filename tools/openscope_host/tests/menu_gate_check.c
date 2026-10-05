/* The navigator facts the MCP press gate stands on (tools/openscope_host
 * mcp_server.py), checked against the firmware's own menu.c.
 *
 * Below --level unsafe the gate refuses only the keys that would fire a row
 * marked MENU_F_DANGER, and which keys those are it takes from the row kind:
 * OK on a CONFIRM or ACTION row, LEFT/RIGHT/OK on an ENUM row (a value
 * change; apply_value is held to the mark by test_gate_premises.py). So
 * LEFT/RIGHT pass on a marked CONFIRM/ACTION row. That is safe only while
 * the navigator keeps these promises (menu.h, "GRAMMAR"):
 *
 *   P1  a CONFIRM row runs (MENU_FX_ACTION) only on OK while it is armed;
 *   P2  LEFT and RIGHT never run or arm anything;
 *   P3  OK on an unarmed CONFIRM row only arms it, and OK never arms
 *       any other kind of row;
 *   P4  while a row is armed, every key but OK cancels and runs nothing.
 *
 * Every key is fed from every row of a page holding one row of each kind,
 * armed and not. Exit status = number of broken promises.
 *
 * -DGATE_MUTANT=n breaks the navigator ON PURPOSE (a wrapper around
 * menu_input, menu.c itself untouched), so the Python side can prove each
 * check fails when its promise is broken:
 *   1  LEFT on a CONFIRM row runs it            (breaks P2)
 *   2  one OK runs a CONFIRM row                (breaks P1, P3)
 *   3  OK arms a plain ACTION row               (breaks P3)
 *   4  an armed row runs on DOWN                (breaks P1, P4)
 */
#include <stdio.h>
#include <string.h>
#include "menu.h"

#ifndef GATE_MUTANT
#define GATE_MUTANT 0
#endif

enum { ID_TOP = 1, ID_CONFIRM, ID_ENUM, ID_ACTION, ID_INFO, ID_SUB, ID_LEAF };

static const menu_row_t leaf_rows[] = {
    { "Leaf", MENU_ROW_ENUM, ID_LEAF, 0, NULL, NULL },
};
static const menu_page_t leaf_page = { "Leaf", leaf_rows, 1 };

static const menu_row_t page_rows[] = {
    { "Confirm", MENU_ROW_CONFIRM, ID_CONFIRM, 0, NULL, "Does something" },
    { "Value",   MENU_ROW_ENUM,    ID_ENUM,    0, NULL, NULL },
    { "Action",  MENU_ROW_ACTION,  ID_ACTION,  0, NULL, NULL },
    { "Info",    MENU_ROW_INFO,    ID_INFO,    0, NULL, NULL },
    { "Sub",     MENU_ROW_SUBMENU, ID_SUB,     0, &leaf_page, NULL },
};
#define PAGE_ROWS ((uint8_t)(sizeof(page_rows) / sizeof(page_rows[0])))
static const menu_page_t page = { "Page", page_rows, PAGE_ROWS };

static const menu_row_t root_rows[] = {
    { "Page", MENU_ROW_SUBMENU, ID_TOP, 0, &page, NULL },
};
static const menu_page_t root = { "Menu", root_rows, 1 };

static uint8_t enum_count(uint8_t id) { return (id == ID_ENUM || id == ID_LEAF) ? 3u : 0u; }
static uint8_t enum_get(uint8_t id)   { (void)id; return 0u; }
static const menu_ops_t ops = { NULL, enum_count, enum_get, NULL };

static const char *key_name[] = { "UP", "DOWN", "LEFT", "RIGHT", "OK", "MENU", "OTHER" };
static const char *fx_name[] = { "NONE", "MOVED", "ENTER", "BACK", "CLOSE", "VALUE",
                                 "ACTION", "ARMED", "CANCELLED", "REFUSED" };

static menu_fx_t input(menu_nav_t *n, menu_key_t k)
{
    const menu_row_t *r = menu_selected_row(n);
    const bool was_armed = menu_is_armed(n);
    menu_fx_t fx = menu_input(n, &ops, k);
    (void)r; (void)was_armed;
#if GATE_MUTANT == 1
    if (k == MENU_KEY_LEFT && r && r->kind == MENU_ROW_CONFIRM) fx.kind = MENU_FX_ACTION;
#elif GATE_MUTANT == 2
    if (k == MENU_KEY_OK && r && r->kind == MENU_ROW_CONFIRM && !was_armed) fx.kind = MENU_FX_ACTION;
#elif GATE_MUTANT == 3
    if (k == MENU_KEY_OK && r && r->kind == MENU_ROW_ACTION) fx.kind = MENU_FX_ARMED;
#elif GATE_MUTANT == 4
    if (k == MENU_KEY_DOWN && was_armed) fx.kind = MENU_FX_ACTION;
#endif
    return fx;
}

static int broken;
static void fail(const char *promise, uint8_t row, bool armed, menu_key_t k, menu_fx_t fx)
{
    broken++;
    printf("BROKEN %s: row '%s' (%s), key %s -> %s\n", promise, page_rows[row].label,
           armed ? "armed" : "not armed", key_name[k], fx_name[fx.kind]);
}

int main(void)
{
    int cases = 0;
    for (uint8_t row = 0; row < PAGE_ROWS; row++) {
        const bool is_confirm = page_rows[row].kind == MENU_ROW_CONFIRM;
        for (int armed = 0; armed <= (is_confirm ? 1 : 0); armed++) {
            for (int k = MENU_KEY_UP; k <= MENU_KEY_OTHER; k++) {
                menu_nav_t n;
                memset(&n, 0, sizeof(n));
                menu_open_at(&n, &root, 0);          /* straight into Page */
                for (uint8_t i = 0; i < row; i++) (void)menu_input(&n, &ops, MENU_KEY_DOWN);
                if (menu_selected(&n) != row || menu_current_page(&n) != &page) {
                    printf("SETUP: could not select row %u\n", row);
                    return 100;
                }
                if (armed) {
                    menu_fx_t a = menu_input(&n, &ops, MENU_KEY_OK);
                    if (a.kind != MENU_FX_ARMED || !menu_is_armed(&n)) {
                        fail("P3 (first OK arms)", row, false, MENU_KEY_OK, a);
                        continue;
                    }
                }
                const menu_key_t key = (menu_key_t)k;
                const menu_fx_t fx = input(&n, key);
                cases++;
                if (fx.kind == MENU_FX_ACTION && is_confirm && !(key == MENU_KEY_OK && armed))
                    fail("P1", row, armed, key, fx);
                if ((key == MENU_KEY_LEFT || key == MENU_KEY_RIGHT) &&
                    (fx.kind == MENU_FX_ACTION || fx.kind == MENU_FX_ARMED))
                    fail("P2", row, armed, key, fx);
                if (key == MENU_KEY_OK && !armed && is_confirm && fx.kind != MENU_FX_ARMED)
                    fail("P3", row, armed, key, fx);
                if (key == MENU_KEY_OK && !is_confirm && fx.kind == MENU_FX_ARMED)
                    fail("P3", row, armed, key, fx);
                if (armed && key != MENU_KEY_OK && fx.kind != MENU_FX_CANCELLED)
                    fail("P4", row, armed, key, fx);
            }
        }
    }
    printf("%d cases, %d broken\n", cases, broken);
    return broken > 99 ? 99 : broken;
}
