/*
 * OpenScope 2C53T - UI Types and Declarations
 *
 * Common types, enums, and function prototypes shared across
 * all UI drawing modules and the main task code.
 */

#ifndef UI_H
#define UI_H

#include <stdint.h>
#include <stdbool.h>

/* ═══════════════════════════════════════════════════════════════════
 * Enums (shared between main.c tasks and UI drawing code)
 * ═══════════════════════════════════════════════════════════════════ */

/* Device modes (matching original firmware structure) */
typedef enum {
    MODE_OSCILLOSCOPE = 0,
    MODE_MULTIMETER,
    MODE_SIGNAL_GEN,
    MODE_SETTINGS,      /* the single menu is open over one of the above
                         * (menu_tree.h); the remote STATUS byte reads 3 */
    MODE_COUNT
} device_mode_t;

typedef enum {
    STARTUP_SCOPE = 0,
    STARTUP_METER,
    STARTUP_COUNT
} startup_mode_t;

/* Display commands sent via queue */
typedef enum {
    DCMD_DRAW_SPLASH = 0,
    DCMD_DRAW_SCOPE,
    DCMD_DRAW_METER,
    DCMD_DRAW_SIGGEN,
    DCMD_DRAW_SETTINGS,
    DCMD_DRAW_STATUS_BAR,
    DCMD_REDRAW_ALL,
#ifdef FEATURE_FFT
    DCMD_DRAW_FFT,
#endif
    /* SAVE (scope mode): the display task writes the LCD shadow as
     * SCRNnnnn.BMP (screenshot_store.h), shows the result popup and repaints.
     * Run by the display task because it normally draws the shadow (a save is
     * refused while another modal owner, the POWER overlay, paints) and
     * because the write chain needs ~1.1 KB of stack plus a 104 B exception
     * frame — the input task has 1,536 B in all. Sent only after
     * screenshot_request() claimed the one queued request. */
    DCMD_SCREENSHOT,
    /* Not a real command: what the display task rewrites a received command
     * to while ui_modal_active, so it falls through to `default:` untouched.
     * Never send this. */
    DCMD_NONE_MODAL_DROP = 0xFE,
} display_cmd_t;

/* Button IDs */
typedef enum {
    BTN_NONE = 0,
    BTN_CH1,
    BTN_CH2,
    BTN_MOVE,
    BTN_SELECT,
    BTN_TRIGGER,
    BTN_PRM,
    BTN_AUTO,
    BTN_SAVE,
    BTN_MENU,
    BTN_UP,
    BTN_DOWN,
    BTN_LEFT,
    BTN_RIGHT,
    BTN_OK,
    BTN_POWER,
} button_id_t;

#ifdef FEATURE_FFT
/* Oscilloscope sub-view (time domain vs FFT) */
typedef enum {
    SCOPE_VIEW_TIME = 0,
    SCOPE_VIEW_FFT,
    SCOPE_VIEW_SPLIT,
    SCOPE_VIEW_WATERFALL,
    SCOPE_VIEW_XY,          /* Lissajous: CH1 -> X, CH2 -> Y */
    SCOPE_VIEW_COUNT
} scope_view_t;
#endif

/* Scope TIME view bottom bar (UX phase 1, piece 2): two lines of font_small
 * from SCOPE_BAR_TOP to the bottom of the panel — the state line (channels,
 * trigger, run state, H=) and under it the hint strip. It starts above the
 * plot's SCOPE_BOT (224): like the badges, it is furniture painted over the
 * bottom of the 206-px trace transform, which stays untouched (scope_ui.c
 * asserts the volts/div geometry on it). The badge rows sit just above, and
 * the live compositor stops at the upper badge row. Other scope views and
 * the other modes keep the one-line bar at LCD_HEIGHT - 16. */
#define SCOPE_BAR_TOP      213
#define SCOPE_BAR_STATE_Y  215   /* glyph rows 215..226 */
#define SCOPE_BAR_HINT_Y   227   /* glyph rows 227..238 (font.c drops y+12 > 240) */

/* ═══════════════════════════════════════════════════════════════════
 * Extern globals (defined in main.c, used by UI modules)
 * ═══════════════════════════════════════════════════════════════════ */

extern volatile device_mode_t current_mode;
extern volatile startup_mode_t startup_mode;
extern volatile uint32_t      uptime_seconds;

/* True while the input task waits for its next key: every key queued before
 * has been handled (main.c; read by the remote GET_FOCUS). */
bool input_task_idle(void);
extern volatile uint8_t       active_channel;      /* 0=CH1, 1=CH2 (for scope adjustments) */
extern volatile uint8_t       meter_submode;       /* 0-10: current meter sub-mode */
extern volatile uint8_t       meter_layout;        /* 0=full, 1=chart, 2=stats, 3=fuse */
extern volatile uint32_t      meter_screen_draw_count; /* Incremented by draw_meter_screen() */
extern volatile uint32_t      meter_screen_full_clear_count;
extern volatile uint32_t      meter_screen_partial_clear_count;
extern volatile uint32_t      meter_screen_last_draw_us;
extern volatile uint32_t      meter_screen_max_draw_us;
extern volatile uint32_t      meter_screen_over_budget_count;
extern volatile uint32_t      meter_screen_last_reading_display_update;
extern volatile uint8_t       meter_screen_last_full_clear;
extern volatile uint8_t       meter_screen_last_live;  /* Last draw used same-submode data */
extern volatile uint8_t       meter_screen_last_continuity_flash;
extern volatile bool          meter_rel_enabled;   /* Relative/delta mode */
extern volatile float         meter_rel_reference; /* Zero reference value */
extern volatile bool          meter_hold_enabled;  /* Auto-hold mode */
extern volatile bool          meter_hold_locked;   /* Hold captured a reading */
extern volatile float         meter_hold_value;    /* Captured hold value */
extern volatile uint8_t       fuse_type;           /* fuse_type_t: ATO, Mini, etc. */
extern volatile uint8_t       fuse_rating_idx;     /* Index into fuse table for selected type */
extern volatile uint8_t       fuse_view;           /* FUSE_VIEW_DETAIL/MULTI/SCAN */
extern volatile float         fuse_scan_threshold_mv; /* Pass/fail threshold in mV */

/* Modal overlay lock (defined in main.c): the NUMBER of modal owners. While
 * non-zero the display task renders nothing, so an overlay drawn from another
 * task survives. Take and release it only through ui_modal_take() /
 * ui_modal_release() (or screenshot_gate_*, inside a critical section) —
 * never assign it: a counter cannot be clobbered by a stale snapshot the way
 * a bool was (review 2026-10-02). The last owner to release hands the screen
 * back with DCMD_REDRAW_ALL (or a direct repaint on the display task). */
extern volatile uint8_t       ui_modal_active;
void ui_modal_take(void);
void ui_modal_release(void);
/* A still screen for a reader that is not the display task (`screen
 * dumpbin`): take a modal reference only if nobody holds one (false = left
 * alone, the caller reads the live screen), then wait until the display task
 * has finished the frame it was drawing (bounded). Release with
 * ui_freeze_end(), which also queues one full repaint if a display command
 * was dropped while the screen was held. */
bool ui_freeze_begin(void);
void ui_freeze_end(void);

/* Scope feature toggles (defined in main.c) */
extern volatile bool          math_enabled;
extern volatile uint8_t       math_op;        /* math_op_t cast */
extern volatile bool          persist_enabled;

#define METER_SUBMODE_COUNT     11
#define METER_LAYOUT_COUNT      4
#define METER_LAYOUT_FULL       0
#define METER_LAYOUT_CHART      1
#define METER_LAYOUT_STATS      2
#define METER_LAYOUT_FUSE       3

/* Fuse tester sub-views (cycled with SELECT in fuse layout) */
#define FUSE_VIEW_DETAIL        0   /* Single fuse: current + V_drop + R + bar */
#define FUSE_VIEW_MULTI         1   /* All ratings for selected type */
#define FUSE_VIEW_SCAN          2   /* Pass/fail parasitic draw hunting */
#define FUSE_VIEW_COUNT         3

#ifdef FEATURE_FFT
#include "fft.h"
#include "fft_test_signals.h"
#include "shared_mem.h"   /* waterfall history is a sub-tenant of the FFT pool region */
extern volatile scope_view_t scope_view;

/* (scope_trig_level_focus / scope_hpos_focus, the invisible MOVE cycle, were
 * replaced on 2026-10-02 by scope_state_t.focus — see scope_state.h.) */
/* Post a button press into the input queue (shell `btn`). */
bool input_inject_button(button_id_t b);

/* Where the trigger point landed in the last drawn window (column, -1 = free
 * run) and how it was found (0 none, 1 soft midline, 2 hardware level
 * crossing of a time-ordered record). */
int16_t scope_ui_trig_x_actual(void);
/* Repaint the mask pass/fail readout slot (badge row 2) -- main.c calls it
 * when scope_mask_epoch() moves. */
bool scope_ui_mask_slot_refresh(void);   /* false: row 2 is the cursors' now */
uint8_t scope_ui_trig_anchor(void);
extern fft_result_t     fft_result;
#endif

/* ═══════════════════════════════════════════════════════════════════
 * UI Drawing Function Prototypes
 * ═══════════════════════════════════════════════════════════════════ */

/* status_bar.c */
/* A small filled "DEMO" tag whose right edge is at x_right: the label for any
 * screen whose numbers are synthetic (UX proposal section 7). */
void ui_draw_demo_tag(uint16_t x_right, uint16_t y);
void draw_status_bar(void);
void status_bar_invalidate(void);
void draw_info_bar(void);
/* The hint-strip sentence for the current state (hints.c), or NULL where the
 * mode has none. A string literal: its address is a redraw-epoch term. */
const char *ui_hint_now(void);
void draw_splash(void);

/* scope_ui.c */
void draw_scope_grid(void);
void draw_demo_waveform(uint32_t frame);
void draw_scope_screen(uint32_t frame);
void draw_scope_live_frame(void);  /* flicker-free trace-band update; falls
                                      back to draw_scope_screen for popups/
                                      cursors (see main.c scope branch) */
void scope_show_popup(const char *text);
bool scope_popup_active(void);

/* The renderer's software display trigger, exported for bench validation
 * (`spi3 frame`): index the drawn window starts at for the CURRENT scope
 * state; 0 = free-run (disabled / flat signal / no crossing). */
uint16_t scope_ui_soft_trigger_offset(const volatile uint8_t *src_buf);

/* Advance the quick-change popup on the flicker-free render path, painting the
 * box once on the frame it first appears. draw_scope_live_frame() steps the
 * trace band around the popup rectangle, so the box is never repainted while
 * it is up and the band restores itself once the countdown ends. Only the
 * incremental path needs this; the full path's draw_popup() does both jobs. */
void scope_popup_overlay_tick(void);
/* The badge rows on the incremental path: cursor readouts (when their text
 * changed) or, with cursors off and `badges_due`, the measurement badges.
 * True = badges painted (main.c restarts their cadence). */
bool scope_ui_live_furniture(bool badges_due);
/* draw_popup() for the spectrum / split / waterfall / X-Y views. */
void scope_ui_draw_view_popup(void);

/* STOP zoom/pan of the frozen record (UX piece 6, scope_stopview.h).
 * scope_ui_stopview_key(): one arrow in STOP with the arrows in the base
 * focus (0 UP zoom in, 1 DOWN zoom out, 2 LEFT earlier, 3 RIGHT later; `k` the
 * hold multiplier, pan only). Returns a popup text when the key could not
 * move the view (end of the ladder, edge of the record, view not set up yet),
 * else NULL. */
const char *scope_ui_stopview_key(uint8_t arrow, uint8_t k);
/* True when the time view shows exactly the live geometry (RUN, or STOP at
 * x1 unpanned): only then may the one-sample-per-column compositor serve a
 * frame. */
bool scope_ui_stopview_identity(void);
/* Samples across the 320 columns (320 unless zoomed in STOP), the zoom's
 * label ("x2"), and a redraw-epoch term over the view. */
uint16_t scope_ui_stopview_width(void);
const char *scope_ui_stopview_label(void);
bool scope_ui_stopview_active(void);
uint32_t scope_ui_stopview_epoch(void);

/* Protocol decode (UX piece 21, scope_decode.h; the settings themselves:
 * scope_ui_decode_cfg() there): whether the overlay is on the glass (STOP
 * with a protocol chosen: the 1:1 compositor would paint over its labels),
 * and a redraw-epoch term. */
bool scope_ui_decode_overlay_on(void);
uint32_t scope_ui_decode_epoch(void);
#ifdef FEATURE_FFT
void draw_fft_screen(void);
void draw_split_screen(uint32_t frame);
void draw_waterfall_screen(void);
void draw_xy_screen(void);
#endif

/* meter_ui.c */
void draw_meter_screen(void);
void meter_screen_invalidate(void);
bool meter_screen_needs_periodic_redraw(void);
void meter_reset_minmaxavg(void);
void meter_toggle_relative(void);
void meter_toggle_hold(void);
void meter_toggle_debug_overlay(void);

/* fuse_ui.c */
void draw_fuse_screen(float voltage_drop_mv);
void fuse_cycle_view(void);
void fuse_next_rating(void);
void fuse_prev_rating(void);
void fuse_next_type(void);
void fuse_prev_type(void);
const char *meter_submode_name(uint8_t submode);
const char *startup_mode_name(startup_mode_t mode);
void startup_mode_set(startup_mode_t mode);
void startup_mode_adjust(int dir);

/* siggen_ui.c */
void draw_siggen_screen(uint32_t frame);

/* settings_ui.c */
void draw_settings_screen(void);
void draw_health_panel(uint16_t y_start);

/* component_ui.c */
void draw_component_test_screen(void);

/* bode_ui.c */
void draw_bode_screen(void);

/* resistor_calc_ui.c */
void draw_resistor_calc_screen(void);
void resistor_calc_init(void);
void resistor_calc_move_band(int direction);
void resistor_calc_change_color(int direction);
void resistor_calc_simulate_measure(void);
float resistor_calc_get_value(void);

#endif /* UI_H */
