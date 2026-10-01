/*
 * OpenScope 2C53T - Who may hold the shared pool in each scope view.
 *
 * PURE: no HAL, no ui.h (it drags fft.h in under FEATURE_FFT). The view ids
 * mirror ui.h's scope_view_t; menu_tree.c _Static_asserts that they agree.
 * Host-tested by tests/test_shared_pool.c, against the real fft.c,
 * persistence.c and shared_mem.c.
 *
 * The pool (shared_mem.h) has one tenant at a time and a claim evicts the
 * holder without telling it. Two scope features want it:
 *   - the FFT, in the SPECTRUM views (FFT, Split, Waterfall);
 *   - persistence, for the X-Y phosphor and the time view's overlay.
 * The rule, which is what keeps the two from ever needing the pool at once:
 *   1. The FFT holds the pool exactly while a spectrum view is shown: it is
 *      claimed on entering one from a non-spectrum view and released on
 *      leaving for one. Spectrum <-> spectrum keeps it (the window and zoom
 *      survive the switch).
 *   2. Persistence is never switched ON outside the time view (the menu
 *      refuses it there), so it cannot evict the FFT from under a spectrum
 *      view.
 *
 * The rule this replaced decided on TIME vs not-TIME: TIME -> X-Y claimed the
 * FFT for a view that never uses it (X-Y's persistence then took the pool
 * over), and X-Y -> FFT kept a claim that had been evicted, so the spectrum
 * ran on zeroed window coefficients and the waterfall drew nothing.
 */

#ifndef SCOPE_VIEW_POOL_H
#define SCOPE_VIEW_POOL_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

enum {
    SVP_VIEW_TIME = 0,
    SVP_VIEW_FFT,
    SVP_VIEW_SPLIT,
    SVP_VIEW_WATERFALL,
    SVP_VIEW_XY,
    SVP_VIEW_COUNT
};

typedef enum {
    SVP_KEEP = 0,         /* nothing to do                                 */
    SVP_CLAIM_FFT,        /* fft_init(): a spectrum view is now shown      */
    SVP_RELEASE_FFT,      /* fft_deinit(): no spectrum view is shown now   */
} scope_view_pool_action_t;

static inline bool scope_view_is_spectrum(uint8_t view)
{
    return view == SVP_VIEW_FFT || view == SVP_VIEW_SPLIT ||
           view == SVP_VIEW_WATERFALL;
}

/* What a switch from `prev` to `next` must do with the FFT's claim. */
static inline scope_view_pool_action_t scope_view_pool_action(uint8_t prev, uint8_t next)
{
    const bool was = scope_view_is_spectrum(prev);
    const bool is  = scope_view_is_spectrum(next);
    if (!was && is) return SVP_CLAIM_FFT;
    if (was && !is) return SVP_RELEASE_FFT;
    return SVP_KEEP;
}

/* Leaving X-Y, give back the pool its phosphor trail borrowed — unless the
 * time view's persistence overlay is on and will keep using it. Otherwise
 * persistence would hold the pool indefinitely (it only releases what it
 * owns), and the meter's waveform panel, which only takes a FREE pool
 * (meter_ui.c), would fall back to slow direct drawing after any X-Y visit.
 * (The old TIME-based rule freed it by accident: its fft_deinit() released
 * the pool whoever held it.) */
static inline bool scope_view_releases_phosphor(uint8_t prev, uint8_t next,
                                                bool persist_on)
{
    return prev == SVP_VIEW_XY && next != SVP_VIEW_XY && !persist_on;
}

/* May persistence be switched on while `view` is shown? Only in the time
 * view: elsewhere it would evict the FFT (spectrum views) or fight the X-Y
 * view, which borrows the same buffer for its phosphor trail. */
static inline bool scope_view_allows_persistence(uint8_t view)
{
    return view == SVP_VIEW_TIME;
}

/* Why value `v` of the Persistence row (is_persist) or the Math row cannot
 * be chosen now, or NULL. v == 0 is OFF and is ALWAYS allowed, so a setting
 * restored from flash can be cleared in any state. Both overlays draw
 * SYNTHETIC waveforms (scope_ui.c), so neither goes on over a live capture;
 * persistence additionally only in the time view (above). menu_tree.c's
 * ops_option_disabled() is this function; tests/test_menu.c drives it
 * through the navigator. */
static inline const char *scope_overlay_refusal(bool is_persist, uint8_t v,
                                                bool live, uint8_t view)
{
    if (v == 0u) return NULL;
    if (live) return "DEMO only: not over a live capture";
    if (is_persist && !scope_view_allows_persistence(view))
        return "Time view only (shares FFT memory)";
    return NULL;
}

#endif /* SCOPE_VIEW_POOL_H */
