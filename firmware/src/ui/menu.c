/*
 * OpenScope 2C53T - Menu navigator. See menu.h for the grammar.
 *
 * Pure C on purpose (host-tested by tests/test_menu.c): no HAL, RTOS or LCD.
 */

#include "menu.h"

#include <stddef.h>

/* ═══════════════════════════════════════════════════════════════════
 * Read side
 * ═══════════════════════════════════════════════════════════════════ */

bool menu_is_open(const menu_nav_t *n)
{
    return n != NULL && n->open != 0u && n->root != NULL;
}

/* The page shown at `level`: walk the root along the selections. A broken
 * path (a selection that is not a submenu) yields NULL rather than a guess. */
const menu_page_t *menu_page_at(const menu_nav_t *n, uint8_t level)
{
    if (n == NULL || n->root == NULL || level > n->depth || level >= MENU_MAX_DEPTH)
        return NULL;
    const menu_page_t *pg = n->root;
    for (uint8_t d = 0; d < level; d++) {
        if (n->sel[d] >= pg->count) return NULL;
        const menu_row_t *r = &pg->rows[n->sel[d]];
        if (r->kind != MENU_ROW_SUBMENU || r->child == NULL) return NULL;
        pg = r->child;
    }
    return pg;
}

const menu_page_t *menu_current_page(const menu_nav_t *n)
{
    return (n == NULL) ? NULL : menu_page_at(n, n->depth);
}

uint8_t menu_selected(const menu_nav_t *n)
{
    return (n == NULL || n->depth >= MENU_MAX_DEPTH) ? 0u : n->sel[n->depth];
}

uint8_t menu_scroll(const menu_nav_t *n)
{
    return (n == NULL || n->depth >= MENU_MAX_DEPTH) ? 0u : n->top[n->depth];
}

const menu_row_t *menu_selected_row(const menu_nav_t *n)
{
    const menu_page_t *pg = menu_current_page(n);
    if (pg == NULL || pg->count == 0u) return NULL;
    uint8_t s = menu_selected(n);
    return (s < pg->count) ? &pg->rows[s] : NULL;
}

bool menu_is_armed(const menu_nav_t *n)
{
    return n != NULL && n->armed >= 0 && (uint8_t)n->armed == menu_selected(n);
}

bool menu_at_floor(const menu_nav_t *n)
{
    return n != NULL && n->depth <= n->floor;
}

bool menu_row_visible(uint8_t row, uint8_t top)
{
    return row >= top && row < (uint8_t)(top + MENU_VISIBLE_ROWS);
}

/* ═══════════════════════════════════════════════════════════════════
 * Open / close
 * ═══════════════════════════════════════════════════════════════════ */

static void reset_level(menu_nav_t *n, uint8_t level)
{
    n->sel[level] = 0u;
    n->top[level] = 0u;
}

void menu_open(menu_nav_t *n, const menu_page_t *root)
{
    if (n == NULL) return;
    n->root  = root;
    n->depth = 0u;
    n->floor = 0u;
    n->armed = -1;
    for (uint8_t d = 0; d < MENU_MAX_DEPTH; d++)
        reset_level(n, d);
    n->open = (root != NULL) ? 1u : 0u;
}

/* Keep the selection inside the window: the only scroll rule. */
static void follow_selection(menu_nav_t *n, uint8_t count)
{
    uint8_t d = n->depth;
    if (count <= MENU_VISIBLE_ROWS) {
        n->top[d] = 0u;
        return;
    }
    if (n->sel[d] < n->top[d])
        n->top[d] = n->sel[d];
    else if (n->sel[d] >= n->top[d] + MENU_VISIBLE_ROWS)
        n->top[d] = (uint8_t)(n->sel[d] - MENU_VISIBLE_ROWS + 1u);
    /* Never scroll past the end: the last window is always full. */
    if (n->top[d] > (uint8_t)(count - MENU_VISIBLE_ROWS))
        n->top[d] = (uint8_t)(count - MENU_VISIBLE_ROWS);
}

void menu_open_at(menu_nav_t *n, const menu_page_t *root, uint8_t row)
{
    menu_open(n, root);
    if (n == NULL || root == NULL || row >= root->count) return;
    const menu_row_t *r = &root->rows[row];
    if (r->kind != MENU_ROW_SUBMENU || r->child == NULL) return;
    n->sel[0] = row;
    follow_selection(n, root->count);
    n->depth = 1u;
    n->floor = 1u;
    reset_level(n, 1u);
}

void menu_close(menu_nav_t *n)
{
    if (n == NULL) return;
    n->open  = 0u;
    n->armed = -1;
}

/* ═══════════════════════════════════════════════════════════════════
 * Input
 * ═══════════════════════════════════════════════════════════════════ */

static const char *row_disabled(const menu_ops_t *ops, const menu_row_t *r)
{
    return (ops != NULL && ops->disabled != NULL) ? ops->disabled(r->id) : NULL;
}

/* Step an ENUM value by `dir`, wrapping unless MENU_F_CLAMP, over options
 * that are selectable. Returns true with *out set when a new value exists.
 * On false, *why is the first skipped option's reason (NULL when the step
 * simply had nowhere to go: a clamp, or a single-valued row). */
static bool enum_step(const menu_ops_t *ops, const menu_row_t *r, int dir,
                      uint8_t *out, const char **why)
{
    *why = NULL;
    if (ops == NULL || ops->enum_count == NULL || ops->enum_get == NULL)
        return false;
    const int cnt = (int)ops->enum_count(r->id);
    if (cnt <= 1) return false;
    int cur = (int)ops->enum_get(r->id);
    if (cur >= cnt) cur = 0;

    int v = cur;
    for (int i = 1; i < cnt; i++) {
        v += dir;
        if (v < 0 || v >= cnt) {
            if (r->flags & MENU_F_CLAMP) return false;
            v = (v + cnt) % cnt;
        }
        const char *w = (ops->option_disabled != NULL)
                        ? ops->option_disabled(r->id, (uint8_t)v) : NULL;
        if (w == NULL) {
            *out = (uint8_t)v;
            return true;
        }
        if (*why == NULL) *why = w;
    }
    return false;
}

static menu_fx_t fx_make(menu_fx_kind_t kind, uint8_t id)
{
    menu_fx_t fx;
    fx.kind   = kind;
    fx.id     = id;
    fx.value  = 0u;
    fx.reason = NULL;
    return fx;
}

static menu_fx_t refuse(uint8_t id, const char *why)
{
    menu_fx_t fx = fx_make(MENU_FX_REFUSED, id);
    fx.reason = why;
    return fx;
}

static menu_fx_t do_enum(const menu_ops_t *ops, const menu_row_t *r, int dir)
{
    const char *why = row_disabled(ops, r);
    if (why != NULL) return refuse(r->id, why);

    uint8_t v = 0u;
    if (!enum_step(ops, r, dir, &v, &why))
        return (why != NULL) ? refuse(r->id, why) : fx_make(MENU_FX_NONE, r->id);

    menu_fx_t fx = fx_make(MENU_FX_VALUE, r->id);
    fx.value = v;
    return fx;
}

static menu_fx_t do_enter(menu_nav_t *n, const menu_ops_t *ops, const menu_row_t *r)
{
    const char *why = row_disabled(ops, r);
    if (why != NULL) return refuse(r->id, why);
    if (r->child == NULL || n->depth + 1u >= MENU_MAX_DEPTH)
        return fx_make(MENU_FX_NONE, r->id);
    n->depth++;
    reset_level(n, n->depth);
    return fx_make(MENU_FX_ENTER, r->id);
}

menu_fx_t menu_input(menu_nav_t *n, const menu_ops_t *ops, menu_key_t key)
{
    if (!menu_is_open(n)) return fx_make(MENU_FX_NONE, 0u);

    const menu_page_t *pg = menu_current_page(n);
    if (pg == NULL || pg->count == 0u) {
        /* Nothing to select on a broken/empty page: MENU still leaves. */
        if (key != MENU_KEY_MENU) return fx_make(MENU_FX_NONE, 0u);
        if (n->depth > n->floor) {
            n->depth--;
            return fx_make(MENU_FX_BACK, 0u);
        }
        menu_close(n);
        return fx_make(MENU_FX_CLOSE, 0u);
    }

    const uint8_t d = n->depth;
    if (n->sel[d] >= pg->count) n->sel[d] = 0u;
    const menu_row_t *r = &pg->rows[n->sel[d]];

    /* A pending confirmation owns the next key, whatever it is. */
    if (n->armed >= 0) {
        const bool same_row = ((uint8_t)n->armed == n->sel[d]);
        n->armed = -1;
        if (key == MENU_KEY_OK && same_row) {
            /* Re-checked at the moment of acting: availability can change
             * between the two presses. */
            const char *why = row_disabled(ops, r);
            if (why != NULL) return refuse(r->id, why);
            return fx_make(MENU_FX_ACTION, r->id);
        }
        return fx_make(MENU_FX_CANCELLED, r->id);
    }

    switch (key) {
    case MENU_KEY_OTHER:
        /* Only ever meaningful above, as the cancel of a confirmation. */
        return fx_make(MENU_FX_NONE, r->id);

    case MENU_KEY_UP:
    case MENU_KEY_DOWN:
        if (pg->count < 2u) return fx_make(MENU_FX_NONE, r->id);
        if (key == MENU_KEY_DOWN)
            n->sel[d] = (uint8_t)((n->sel[d] + 1u) % pg->count);
        else
            n->sel[d] = (uint8_t)((n->sel[d] + pg->count - 1u) % pg->count);
        follow_selection(n, pg->count);
        return fx_make(MENU_FX_MOVED, pg->rows[n->sel[d]].id);

    case MENU_KEY_MENU:
        if (n->depth > n->floor) {
            n->depth--;
            return fx_make(MENU_FX_BACK, r->id);
        }
        menu_close(n);
        return fx_make(MENU_FX_CLOSE, r->id);

    case MENU_KEY_LEFT:
        if (r->kind == MENU_ROW_ENUM) return do_enum(ops, r, -1);
        return fx_make(MENU_FX_NONE, r->id);

    case MENU_KEY_RIGHT:
        if (r->kind == MENU_ROW_ENUM)    return do_enum(ops, r, +1);
        if (r->kind == MENU_ROW_SUBMENU) return do_enter(n, ops, r);
        return fx_make(MENU_FX_NONE, r->id);

    case MENU_KEY_OK:
        switch (r->kind) {
        case MENU_ROW_SUBMENU: return do_enter(n, ops, r);
        case MENU_ROW_ENUM:    return do_enum(ops, r, +1);
        case MENU_ROW_ACTION: {
            const char *why = row_disabled(ops, r);
            if (why != NULL) return refuse(r->id, why);
            return fx_make(MENU_FX_ACTION, r->id);
        }
        case MENU_ROW_CONFIRM: {
            const char *why = row_disabled(ops, r);
            if (why != NULL) return refuse(r->id, why);
            n->armed = (int8_t)n->sel[d];
            return fx_make(MENU_FX_ARMED, r->id);
        }
        default:
            return fx_make(MENU_FX_NONE, r->id);
        }
    }
    return fx_make(MENU_FX_NONE, r->id);
}
