/*
 * OpenScope 2C53T - Zoom and pan of the frozen record in STOP. See
 * scope_stopview.h.
 */

#include "scope_stopview.h"

#include <stddef.h>

static const uint16_t k_width[SSV_ZOOM_COUNT] = { 80u, 160u, 320u, 640u,
                                                  (uint16_t)(SSV_RECORD_N - SSV_HEAD) };
static const char *const k_label[SSV_ZOOM_COUNT] = { "x4", "x2", "x1", "/2", "All" };

_Static_assert(SSV_RECORD_N - SSV_HEAD >= SSV_COLS, "x1 must fit in the valid body");

uint16_t ssv_zoom_width(uint8_t z)
{
    return (z < SSV_ZOOM_COUNT) ? k_width[z] : (uint16_t)SSV_COLS;
}

const char *ssv_zoom_label(uint8_t z)
{
    return (z < SSV_ZOOM_COUNT) ? k_label[z] : "?";
}

uint16_t ssv_width(const scope_stopview_t *v)
{
    return (v != NULL && v->active) ? ssv_zoom_width(v->zoom) : (uint16_t)SSV_COLS;
}

void ssv_clear(scope_stopview_t *v)
{
    if (v == NULL) return;
    v->active = 0u;
    v->zoom = SSV_ZOOM_X1;
    v->start = 0u;
    v->live_start = 0u;
    v->gen = 0u;
}

void ssv_reset(scope_stopview_t *v, uint16_t live_start, uint32_t gen)
{
    if (v == NULL) return;
    if (live_start > SSV_RECORD_N - SSV_COLS)
        live_start = (uint16_t)(SSV_RECORD_N - SSV_COLS);
    v->gen = gen;
    v->start = live_start;
    v->live_start = live_start;
    v->zoom = SSV_ZOOM_X1;
    v->active = 1u;
}

bool ssv_is_identity(const scope_stopview_t *v)
{
    return v == NULL || !v->active ||
           (v->zoom == SSV_ZOOM_X1 && v->start == v->live_start);
}

/* The lowest start a user move may produce. The valid body starts at
 * SSV_HEAD, but a free-running live window can start below it (offset 0); a
 * view that already shows those columns may keep them, and none is pushed
 * further into the head than it already was. */
static int lo_bound(const scope_stopview_t *v)
{
    return (v->start < SSV_HEAD) ? (int)v->start : (int)SSV_HEAD;
}

static uint16_t clamp_start(int s, int lo, uint16_t width)
{
    const int hi = (int)SSV_RECORD_N - (int)width;
    if (lo > hi) lo = hi;
    if (s < lo) s = lo;
    if (s > hi) s = hi;
    return (uint16_t)s;
}

bool ssv_zoom(scope_stopview_t *v, int dir)
{
    if (v == NULL || !v->active || dir == 0) return false;
    int z = (int)v->zoom + ((dir > 0) ? -1 : 1);       /* UP = in = narrower */
    if (z < 0 || z >= (int)SSV_ZOOM_COUNT) return false;

    const uint16_t w_old = ssv_zoom_width(v->zoom);
    const uint16_t w_new = ssv_zoom_width((uint8_t)z);
    const int centre = (int)v->start + (int)w_old / 2;
    uint16_t s;
    if (z == SSV_ZOOM_ALL)
        s = (uint16_t)SSV_HEAD;                        /* the whole valid body */
    else
        s = clamp_start(centre - (int)w_new / 2, lo_bound(v), w_new);
    v->zoom = (uint8_t)z;
    v->start = s;
    return true;
}

bool ssv_pan(scope_stopview_t *v, int dir, uint8_t k)
{
    if (v == NULL || !v->active || dir == 0) return false;
    const uint16_t w = ssv_zoom_width(v->zoom);
    int step = (int)(w / 8u) * (int)((k == 0u) ? 1u : k);
    if (step < 1) step = 1;
    const uint16_t s = clamp_start((int)v->start + ((dir > 0) ? step : -step),
                                   lo_bound(v), w);
    if (s == v->start) return false;
    v->start = s;
    return true;
}

void ssv_col_range(const scope_stopview_t *v, uint16_t x, uint16_t *lo, uint16_t *hi)
{
    const uint32_t w = ssv_width(v);
    const uint32_t s = (v != NULL && v->active) ? v->start : 0u;
    uint32_t a = s + ((uint32_t)x * w) / SSV_COLS;
    uint32_t b = s + ((uint32_t)(x + 1u) * w) / SSV_COLS;
    if (a >= SSV_RECORD_N) a = SSV_RECORD_N - 1u;
    if (b > SSV_RECORD_N) b = SSV_RECORD_N;
    if (b <= a) b = a + 1u;
    if (lo) *lo = (uint16_t)a;
    if (hi) *hi = (uint16_t)b;
}

int ssv_sample_to_col(const scope_stopview_t *v, int idx)
{
    const int w = (int)ssv_width(v);
    const int s = (v != NULL && v->active) ? (int)v->start : 0;
    if (idx < s || idx >= s + w) return -1;
    /* The first column whose range holds idx (zoomed in, several do). A
     * search over 320 columns rather than an inverse formula: it cannot
     * disagree with ssv_col_range, which is what the renderer draws. */
    for (uint16_t x = 0; x < SSV_COLS; x++) {
        uint16_t lo, hi;
        ssv_col_range(v, x, &lo, &hi);
        if ((int)lo <= idx && idx < (int)hi) return (int)x;
    }
    return -1;
}

int32_t ssv_dx_samples(const scope_stopview_t *v, int32_t dx)
{
    const int32_t w = (int32_t)ssv_width(v);
    const int32_t num = dx * w;
    /* Round half away from zero, so +dx and -dx stay symmetric. */
    return (num >= 0) ? (num + (int32_t)SSV_COLS / 2) / (int32_t)SSV_COLS
                      : -((-num + (int32_t)SSV_COLS / 2) / (int32_t)SSV_COLS);
}

void ssv_position_bar(const scope_stopview_t *v, uint16_t *x0, uint16_t *x1)
{
    const uint32_t s = (v != NULL && v->active) ? v->start : 0u;
    const uint32_t w = ssv_width(v);
    uint32_t a = (s * SSV_COLS) / SSV_RECORD_N;
    uint32_t b = ((s + w) * SSV_COLS + SSV_RECORD_N - 1u) / SSV_RECORD_N;
    if (b > SSV_COLS) b = SSV_COLS;
    if (b <= a) b = a + 1u;
    if (x0) *x0 = (uint16_t)a;
    if (x1) *x1 = (uint16_t)b;
}
