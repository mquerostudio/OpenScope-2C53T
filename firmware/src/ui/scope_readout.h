/*
 * OpenScope 2C53T - scope screen readouts: the pure half
 *
 * Text and layout decisions of the scope time view that need no LCD: the Hz
 * and seconds formatters of the badges, the "why not?" reason the legend
 * slot shows for the first blank badge, the big frequency counter, the state
 * line's coupling mark and the rule that fits that line into 320 px, and
 * where the status bar's PC mark goes. scope_ui.c and status_bar.c draw what
 * these return; tests/test_scope_readout.c checks them on the host with the
 * device's own font advance tables, each check with a negative control.
 *
 * No hardware, no RTOS, no RAM: every table is const.
 */

#ifndef SCOPE_READOUT_H
#define SCOPE_READOUT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "scope_why.h"

#ifdef __cplusplus
extern "C" {
#endif

/* A string's width in pixels in the font the caller draws it with
 * (font_string_width on the device, the same sum over the font tables on
 * the host). */
typedef uint16_t (*scope_rd_width_fn)(const char *s);

/* ── Formatters (integer printf only: newlib-nano has no "%f") ────────────
 *
 * Hz and seconds are printed to THREE significant digits: scope_freq answers
 * within ~3.4% when it answers (72 bench records), so "123.45kHz" claimed
 * two digits the estimator does not have, and was 9 px wider than the badge
 * leaves the value. `tilde` prefixes '~' for a PROVISIONAL sample rate, the
 * convention of the H= label. The unit is chosen on the ROUNDED value
 * (999.6 Hz reads "1.00kHz", never "1000Hz").
 *   Hz:      "0.50Hz" "50.0Hz" "999Hz" "1.00kHz" "12.3kHz" "123kHz" "12.4MHz"
 *   seconds: "80.6ns" "1.00us" "999us" "1.00ms" "123ms" "2.05s"
 * Zero, negative or non-finite input prints "--". 12 bytes are enough. */
void scope_rd_format_hz(float hz, bool tilde, char *out, size_t n);
void scope_rd_format_seconds(float s, bool tilde, char *out, size_t n);

/* ── Measurement badges ───────────────────────────────────────────────────
 *
 * A badge is a label (dim, left) and a value (bright, right) in a 76 x 14
 * cell with a 72 px interior. When the two do not fit with a 2 px gap the
 * badge draws its SHORT label ("CH2pp" -> "CH2"), so a value is never cut and
 * never overprints its label ("CH2pp" + "~125.1V" was 8 px over). The six
 * badges in layout order (scope_state.h SCOPE_BADGE_* bits): */
typedef struct {
    uint8_t     bit;
    const char *label;
    const char *short_label;
} scope_rd_badge_t;
extern const scope_rd_badge_t scope_rd_badges[6];

#define SCOPE_RD_BADGE_INTERIOR  72u
#define SCOPE_RD_BADGE_MIN_GAP    2u
bool scope_rd_badge_long_fits(uint16_t w_label, uint16_t w_value);

/* Amplitude value of a CLIPPED record (scope_why CLIPPED): the swing is a
 * lower bound, so '>' first. It replaces a provisional '~' rather than
 * stacking with it: the bound is the stronger statement, the legend explains
 * CLIPPED (it ranks above PROVISIONAL in scope_why_amplitude), and ">~" did
 * not fit the CH2pp cell. Unclipped values are copied unchanged. */
void scope_rd_clip_mark(const char *value, bool clipped, char *out, size_t n);

/* ── "Why not?" in the legend slot (UX item 10) ───────────────────────────
 *
 * A badge value is BLANK when it is not a plain measured number: "--"
 * (refused), a '~' first (provisional), a '>' first (clipped: a lower bound),
 * or raw "Ncnt" / "Nsmp" (no unit could be defended). "off" is not blank:
 * the word says why. */
bool scope_rd_value_blank(const char *value);

/* A short form of a badge cause (<= 21 characters), or NULL for a cause the
 * badges never show (OK, the cursor/AUTO/system causes). */
const char *scope_rd_why_short(scope_why_t cause);

/* The legend for the first blank badge: "<label>: <short>" when it fits
 * `avail` px, else the short reason alone, else "" (the caller then keeps
 * its static legend). */
void scope_rd_legend(const char *label, scope_why_t cause, uint16_t avail,
                     scope_rd_width_fn width, char *out, size_t n);

/* ── Big frequency counter (UX piece 7) ───────────────────────────────────
 *
 * No new View entry: when Display > Measurements shows Frequency and hides
 * every other badge, the badge band carries that one reading in font_large. */
bool scope_rd_counter_mode(uint8_t badge_hide);

/* Layout in the band: label at x_label (font_small), the value from x_value
 * (font_large); the note (the reason when "--", else the period) is
 * right-aligned at lcd_w - 2 and shown only when it clears the value by 6 px. */
typedef struct {
    uint16_t x_label;
    uint16_t x_value;
    uint16_t x_note;
    bool     show_note;
} scope_rd_counter_layout_t;

scope_rd_counter_layout_t scope_rd_counter_layout(uint16_t lcd_w, uint16_t w_label,
                                                  uint16_t w_value, uint16_t w_note);

/* ── State line (status_bar.c draw_scope_time_bar) ────────────────────────
 *
 * Items left to right: CH1, CH2, trigger, [STOP]; "H=..." right-aligned. An
 * item of text width w takes a box of w + 6 px and the next starts w + 8 px
 * later. Coupling is printed only when it is AC ("CH1 643mV AC"): DC is the
 * default and the relay has no third state (coupling_row.h). When the left
 * items do not end before the H item's box, the line degrades, first fit
 * wins:
 *   0  "CH1 643mV AC" ... STOP
 *   1  ... without STOP     (STOP stays on the trace and in the hint strip)
 *   2  "1:643mV AC"         short channel prefix (the colour names it)
 * Rung 2 fits for every label this firmware can print: the host test proves
 * it over every (range x probe x coupling x trigger x timebase). */
#define SCOPE_RD_BAR_GAP   8u   /* item advance = w + 8 */
#define SCOPE_RD_BAR_BOX   6u   /* item box     = w + 6 */
#define SCOPE_RD_ITEM_MAX 24u

/* "CH1 643mV AC" / "1:643mV" / "CH2 off" (no coupling on an off channel). */
void scope_rd_channel_item(uint8_t ch, bool enabled, const char *vdiv, bool ac,
                           bool long_prefix, char *out, size_t n);

typedef struct {
    uint16_t lcd_w;
    uint16_t ch_long[2];
    uint16_t ch_short[2];
    uint16_t trig;
    uint16_t stop;           /* 0 while running */
    uint16_t h;
} scope_rd_bar_in_t;

typedef struct {
    bool    long_prefix;
    bool    stop;
    uint8_t level;           /* 0..2, the rung taken */
    bool    fits;            /* false only if rung 2 overflows (a bug) */
} scope_rd_bar_fit_t;

scope_rd_bar_fit_t scope_rd_bar_fit(const scope_rd_bar_in_t *in);

/* ── Top status bar ───────────────────────────────────────────────────────
 *
 * Fixed positions (status_bar.c draws with these): the mode name starts at
 * SB_MODE_X, the model "2C53T" ends at SB_MODEL_RIGHT, the battery text ends
 * at SB_BATT_RIGHT. The "PC" mark (a USB host has configured the CDC port,
 * usb_debug_connected()) ends SB_PC_GAP px before the model, in the free span
 * after the widest mode name. The "GEN" tag (the generator drives DAC2/PA5,
 * dac_output_is_running(), in every mode) ends SB_PC_GAP px before where
 * "PC" starts: both have fixed boxes, so neither moves when the other comes
 * or goes. */
#define SB_MODE_X       120u
#define SB_MODEL_RIGHT  270u     /* LCD_WIDTH - 50 */
#define SB_BATT_RIGHT   316u     /* LCD_WIDTH - 4  */
#define SB_PC_GAP         8u
#define SB_PC_TEXT      "PC"
#define SB_GEN_TEXT     "GEN"
/* Icons (Menu > Display > Icons, icons.h). The PC and GEN boxes are the
 * wider of the tag text and its icon, in BOTH modes, so switching icons moves
 * nothing; the icon is right-aligned in the box. With icons the battery is
 * [icon][gap][digits] ("85", no '%': the battery says what the number is),
 * charging [bolt][gap][battery], critical [warning][gap]"LOW"; all end at
 * SB_BATT_RIGHT. tests/test_icons.c checks each stays clear of the model
 * name, in both font families. */
#define SB_ICON_GAP       2u
/* Plot-area badges (scope_ui.c): the trigger state top-right, STOP top-centre. */
#define SCOPE_TRIG_BADGE_W 44u
#define SCOPE_STOP_BADGE_W 40u
#define SCOPE_STOP_BADGE_W_ICONS 46u   /* [square][gap]STOP needs 40 in Classic */
#define SB_BATT_ICON_TEXT "100"            /* widest level number */
static inline uint16_t sb_box_w(uint16_t text_w, uint16_t icon_w)
{
    return (text_w > icon_w) ? text_w : icon_w;
}
uint16_t scope_rd_pc_right(uint16_t w_model);
uint16_t scope_rd_gen_right(uint16_t w_model, uint16_t w_pc);

#ifdef __cplusplus
}
#endif

#endif /* SCOPE_READOUT_H */
