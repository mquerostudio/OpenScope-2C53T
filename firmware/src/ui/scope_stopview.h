/*
 * OpenScope 2C53T - Zoom and pan of the frozen record in STOP (UX phase 1,
 * piece 6; propuesta-ux-2026-10-02.md section 2: "En STOP: LEFT/RIGHT
 * desplazan el registro de 1024 muestras (hoy solo se ven 320), UP/DOWN hacen
 * zoom; la tira lo dice").
 *
 * PURE: no HAL, no LCD, no ui.h. scope_ui.c keeps one of these, the input
 * task moves it through scope_ui_stopview_key(), and tests/test_scope_stopview.c
 * runs this same code.
 *
 * WHAT IS FROZEN. STOP holds the acquisition loop (fpga.c, the warm-handoff
 * loop: `if (!running) hold`, the same hold SINGLE and the mask's stop-on-fail
 * use), so the published record does not change under the view. Before this,
 * STOP only stopped the periodic redraw and any key repainted the newest
 * buffer.
 *
 * THE VIEW. `width` record samples are spread over the 320 plot columns,
 * starting at record index `start`. width = 320 is one sample per column,
 * which is what the live path draws; the view enters STOP there, at the live
 * window's own start (the soft-trigger offset), so pressing STOP does not
 * move the picture. The ladder:
 *
 *     x4 (80) . x2 (160) . x1 (320) . /2 (640) . All (896)
 *
 * "All" is the whole valid body of the record, [SCOPE_RECORD_HEAD_SKIP, 1024):
 * the head is invalid data (scope_record.h) and no user move lands on it.
 * Zoom keeps the centre sample in the centre where the bounds allow.
 *
 * WHAT A COLUMN SHOWS. Column x covers samples [lo, hi) (ssv_col_range). For
 * width > 320 that is 2 or 3 samples, and the renderer draws their min..max
 * envelope, so a glitch narrower than a column is not dropped; for
 * width < 320 adjacent columns share a sample (a step, never interpolated
 * values that were not captured).
 *
 * WHAT IT CHANGES ELSEWHERE, and every place is fed from here:
 *   - seconds per division and the cursor dt scale by width/320
 *     (ssv_dx_samples), so a zoomed dt is still exact;
 *   - the trigger-position marker moves with the window (ssv_sample_to_col);
 *   - the mask overlay is only painted at the identity view (its verdict is
 *     per live column);
 *   - the live compositor draws one sample per column, so a non-identity
 *     view forces the full repaint path (main.c).
 */

#ifndef SCOPE_STOPVIEW_H
#define SCOPE_STOPVIEW_H

#include <stdint.h>
#include <stdbool.h>

#define SSV_RECORD_N   1024u   /* FPGA_ADC_BUF_SIZE (scope_ui.c asserts it)   */
#define SSV_HEAD       128u    /* SCOPE_RECORD_HEAD_SKIP (asserted likewise)  */
#define SSV_COLS       320u    /* plot columns, one sample each at x1         */

enum {
    SSV_ZOOM_X4 = 0,
    SSV_ZOOM_X2,
    SSV_ZOOM_X1,               /* the live geometry                           */
    SSV_ZOOM_HALF,
    SSV_ZOOM_ALL,
    SSV_ZOOM_COUNT
};

typedef struct {
    uint32_t gen;              /* record generation the view was set up on    */
    uint16_t start;            /* first record index in column 0              */
    uint16_t live_start;       /* where the live path drew it (identity)      */
    uint8_t  zoom;             /* SSV_ZOOM_*                                  */
    uint8_t  active;           /* set up for the current STOP                 */
} scope_stopview_t;

/* Record samples across the 320 columns at zoom `z` (320 for out-of-range). */
uint16_t ssv_zoom_width(uint8_t z);
/* "x4" "x2" "x1" "/2" "All". */
const char *ssv_zoom_label(uint8_t z);

/* Enter the frozen view: x1 at the live window's start, for record `gen`. */
void ssv_reset(scope_stopview_t *v, uint16_t live_start, uint32_t gen);
/* Forget it (RUN). */
void ssv_clear(scope_stopview_t *v);

/* True when the view draws exactly what the live path drew: x1, unpanned. */
bool ssv_is_identity(const scope_stopview_t *v);
uint16_t ssv_width(const scope_stopview_t *v);

/* UP (+1) zooms in, DOWN (-1) out, one rung per event (never accelerated: a
 * ladder, like V/div). Returns true when the view changed; false at the end
 * of the ladder. */
bool ssv_zoom(scope_stopview_t *v, int dir);
/* RIGHT (+1) shows later samples, LEFT (-1) earlier: width/8 per tap times
 * the hold multiplier k (1, 2, 5, 10). Returns true when the view moved;
 * false against a bound. */
bool ssv_pan(scope_stopview_t *v, int dir, uint8_t k);

/* Samples [*lo, *hi) shown in column x (0..319); hi > lo always. */
void ssv_col_range(const scope_stopview_t *v, uint16_t x, uint16_t *lo, uint16_t *hi);
/* Column showing record index `idx`, or -1 when it is outside the window. */
int ssv_sample_to_col(const scope_stopview_t *v, int idx);
/* A cursor distance of dx columns in record samples, rounded. */
int32_t ssv_dx_samples(const scope_stopview_t *v, int32_t dx);

/* Where the window sits in the record, as columns of a 320-px strip:
 * [*x0, *x1). Used for the position bar drawn at the top of the plot. */
void ssv_position_bar(const scope_stopview_t *v, uint16_t *x0, uint16_t *x1);

#endif /* SCOPE_STOPVIEW_H */
