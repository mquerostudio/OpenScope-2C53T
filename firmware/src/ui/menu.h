/*
 * OpenScope 2C53T - The single hierarchical menu: data model and navigator.
 *
 * PURE C. No HAL, RTOS or LCD include may enter this file or menu.c: the
 * navigator is host-tested by tests/test_menu.c (`make test-menu`), and that
 * test is only worth something while it compiles the same code the device
 * runs. The concrete tree, the values and what each row DOES live in
 * menu_tree.c (firmware only); the drawing lives in settings_ui.c.
 *
 * GRAMMAR (UX proposal 2026-10-02, section 1.3) — one for the whole menu:
 *   UP / DOWN    move the selection; both WRAP (last <-> first). The 7-row
 *                window scrolls so the selection is always visible.
 *   LEFT / RIGHT change the value of an ENUM row in place. RIGHT also opens a
 *                SUBMENU row. LEFT/RIGHT on any other kind do nothing.
 *   OK           opens a SUBMENU, steps an ENUM forward, runs an ACTION,
 *                arms a CONFIRM row (a second OK runs it).
 *   MENU         cancels a pending confirmation; otherwise goes back one
 *                level; at the floor level it closes the menu.
 *   OTHER        every other front-panel key but POWER (menu_keys.h): it
 *                cancels a pending confirmation and otherwise does nothing.
 *
 * DISABLED ROWS ARE SHOWN, SELECTABLE AND NOT ACTIONABLE (the choice the task
 * left open). Skipping them would hide the reason, and the reason is the
 * point: "a control either moves hardware or says why not". Landing on a
 * disabled row is allowed so its reason can be read; acting on it returns
 * MENU_FX_REFUSED carrying that reason and changes nothing. The same holds
 * for individual ENUM options (e.g. "Signal gen" in a build where the
 * generator is inert): LEFT/RIGHT step over them, and if no other option is
 * selectable the step is refused with the first skipped option's reason.
 *
 * A CONFIRM row needs two OKs. After the first (MENU_FX_ARMED) ANY other key
 * cancels (MENU_FX_CANCELLED) and does nothing else — not even the move an
 * arrow would normally make — so a cancelled confirmation is visibly
 * cancelled, never silently turned into a different action.
 *
 * The navigator never touches device state. It asks the caller (menu_ops_t)
 * whether a row is usable and what an ENUM row's value is, and it REPORTS
 * what should happen (menu_fx_t); the caller applies it. That split is what
 * makes it testable without a scope attached.
 */

#ifndef MENU_H
#define MENU_H

#include <stdint.h>
#include <stdbool.h>

#define MENU_VISIBLE_ROWS  7u   /* rows on screen at once (settings_ui.c)  */
#define MENU_MAX_DEPTH     4u   /* root + three levels of submenu          */

typedef enum {
    MENU_ROW_SUBMENU = 0,   /* OK / RIGHT open `child`                       */
    MENU_ROW_ENUM,          /* LEFT/RIGHT (and OK) change the value in place */
    MENU_ROW_ACTION,        /* OK runs it (also used to open a tool screen)  */
    MENU_ROW_CONFIRM,       /* OK arms it, a second OK runs it               */
    MENU_ROW_INFO,          /* shows a value; nothing to do                  */
} menu_row_kind_t;

/* ENUM rows: LEFT/RIGHT/OK stop at the first/last value instead of wrapping
 * (e.g. a trigger level, where +100 -> -100 would be a jump, not a step). */
#define MENU_F_CLAMP  0x01u
/* The row's own effect is one an agent must not trigger unattended: it
 * writes MCU flash, reboots, powers off or erases saved data. What fires it
 * follows from the kind (the grammar above): OK on a CONFIRM or ACTION row
 * (OK, OK for CONFIRM), LEFT/RIGHT/OK on an ENUM row (a value change). The
 * navigator ignores it; the remote protocol reports it for the selected row
 * (GET_FOCUS, remote_protocol.md §3.8) and the MCP server refuses exactly
 * those presses below --level unsafe. Set it on the row, where the row is
 * defined (menu_tree.c), never derive it elsewhere: tools/openscope_host/
 * tests/test_gate_premises.py fails when a row whose action or value change
 * reaches a flash write, reboot or erase does not carry it. */
#define MENU_F_DANGER 0x02u

typedef struct menu_page menu_page_t;

/* Everything here is `static const` in the tree, i.e. flash, not RAM. */
typedef struct {
    const char        *label;
    uint8_t            kind;         /* menu_row_kind_t                      */
    uint8_t            id;           /* the caller's name for this row       */
    uint8_t            flags;        /* MENU_F_CLAMP | MENU_F_DANGER         */
    const menu_page_t *child;        /* SUBMENU only                         */
    const char        *consequence;  /* CONFIRM only: what the 2nd OK does   */
} menu_row_t;

struct menu_page {
    const char       *title;         /* breadcrumb element                   */
    const menu_row_t *rows;
    uint8_t           count;
};

/* Queries the navigator needs; all take the row id. Any pointer may be NULL:
 * a NULL `disabled` means every row is usable, a NULL `option_disabled`
 * means every ENUM value is selectable, and an ENUM row with no
 * enum_count/enum_get behaves as a row with nothing to change. */
typedef struct {
    const char *(*disabled)(uint8_t id);                     /* NULL = usable */
    uint8_t     (*enum_count)(uint8_t id);
    uint8_t     (*enum_get)(uint8_t id);
    const char *(*option_disabled)(uint8_t id, uint8_t value);
} menu_ops_t;

typedef enum {
    MENU_KEY_UP = 0,
    MENU_KEY_DOWN,
    MENU_KEY_LEFT,
    MENU_KEY_RIGHT,
    MENU_KEY_OK,
    MENU_KEY_MENU,
    MENU_KEY_OTHER,     /* any other button: cancels a confirmation, no more */
} menu_key_t;

typedef enum {
    MENU_FX_NONE = 0,   /* nothing changed (clamped, no-op key)              */
    MENU_FX_MOVED,      /* selection moved                                   */
    MENU_FX_ENTER,      /* opened a submenu                                  */
    MENU_FX_BACK,       /* went back one level                               */
    MENU_FX_CLOSE,      /* MENU at the floor: the caller closes the menu     */
    MENU_FX_VALUE,      /* ENUM row `id` should become `value`; caller sets  */
    MENU_FX_ACTION,     /* run row `id` (ACTION, or a confirmed CONFIRM)     */
    MENU_FX_ARMED,      /* CONFIRM row `id` waits for a second OK            */
    MENU_FX_CANCELLED,  /* a pending confirmation was dropped                */
    MENU_FX_REFUSED,    /* row/option not available: `reason` says why      */
} menu_fx_kind_t;

typedef struct {
    menu_fx_kind_t kind;
    uint8_t        id;       /* row the effect is about                      */
    uint8_t        value;    /* MENU_FX_VALUE: the new value                 */
    const char    *reason;   /* MENU_FX_REFUSED: why                         */
} menu_fx_t;

/* Navigator state: 16 bytes. The current page is not stored — it is derived
 * by walking `root` along `sel[0..depth-1]`, so the state cannot point at a
 * page that is not on the path. */
typedef struct {
    const menu_page_t *root;
    uint8_t sel[MENU_MAX_DEPTH];   /* selected row per level                 */
    uint8_t top[MENU_MAX_DEPTH];   /* first visible row per level            */
    uint8_t depth;                 /* current level, 0 = root                */
    uint8_t floor;                 /* MENU at this level closes the menu     */
    int8_t  armed;                 /* row awaiting its second OK, -1 = none  */
    uint8_t open;
} menu_nav_t;

/* Open at the root, row 0 selected, MENU at the root closes. */
void menu_open(menu_nav_t *n, const menu_page_t *root);

/* Open straight into the submenu at root->rows[row] (a key shortcut such as
 * SELECT -> Measurements). The breadcrumb still shows the full path, but the
 * floor is that submenu: MENU there closes the menu instead of stopping at
 * the root, so a shortcut costs one press to leave. Falls back to menu_open()
 * if the row is not a submenu. */
void menu_open_at(menu_nav_t *n, const menu_page_t *root, uint8_t row);

void menu_close(menu_nav_t *n);

/* Feed one key. Returns what happened; see menu_fx_kind_t. */
menu_fx_t menu_input(menu_nav_t *n, const menu_ops_t *ops, menu_key_t key);

/* ── Read side, for the renderer and the hint strip ─────────────────── */
bool               menu_is_open(const menu_nav_t *n);
const menu_page_t *menu_page_at(const menu_nav_t *n, uint8_t level);
const menu_page_t *menu_current_page(const menu_nav_t *n);
const menu_row_t  *menu_selected_row(const menu_nav_t *n);
uint8_t            menu_selected(const menu_nav_t *n);
uint8_t            menu_scroll(const menu_nav_t *n);
bool               menu_is_armed(const menu_nav_t *n);
bool               menu_at_floor(const menu_nav_t *n);

/* True when `row` is inside the 7-row window starting at `top`. The renderer
 * draws exactly these rows; the test asserts the selection always is one. */
bool menu_row_visible(uint8_t row, uint8_t top);

#endif /* MENU_H */
