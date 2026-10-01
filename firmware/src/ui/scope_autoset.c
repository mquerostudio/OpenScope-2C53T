/*
 * OpenScope 2C53T — AUTOSET as a pure, iterative decision module
 *
 * See scope_autoset.h for the policy and what it does not claim. No hardware,
 * no RTOS, no state of its own: tests/test_scope_autoset.c compiles THIS file
 * and closes the loop against a simulated front end.
 */

#include "scope_autoset.h"

#include "scope_freq.h"
#include "scope_measure.h"
#include "scope_record.h"

#include <math.h>
#include <string.h>

_Static_assert(SCOPE_CAL_RANGE_COUNT <= 16u,
               "forbidden[] is a 16-bit mask of ranges");

const scope_autoset_tables_t scope_autoset_default_tables = {
    scope_cal_mv_per_count,
    scope_cal_get_tier,
    scope_timebase_sample_rate,
    scope_timebase_get_tier,
    (uint8_t)SCOPE_CAL_RANGE_COUNT,
    (uint8_t)SCOPE_TIMEBASE_CODE_COUNT,
};

#define NO_RANGE  0xFFu

/* ── ranges ─────────────────────────────────────────────────────────────── */

static float gain(const scope_autoset_tables_t *t, uint8_t ch, uint8_t r)
{
    return (r < t->range_count) ? t->mv_per_count((uint8_t)(ch + 1u), r) : 0.0f;
}

/* A range autoset may pick: calibrated (tier not NONE, gain > 0) and not
 * struck off by a clip earlier in this press. */
static bool range_ok(const scope_autoset_tables_t *t, uint8_t ch, uint8_t r,
                     uint16_t forbidden)
{
    if (r >= t->range_count || (forbidden & (1u << r)) != 0u)
        return false;
    if (t->cal_tier((uint8_t)(ch + 1u), r) == SCOPE_CAL_NONE)
        return false;
    return gain(t, ch, r) > 0.0f;
}

/* Most (want_max == false) or least (true) sensitive allowed range. */
static uint8_t extreme_range(const scope_autoset_tables_t *t, uint8_t ch,
                             uint16_t forbidden, bool want_max)
{
    uint8_t best = NO_RANGE;
    for (uint8_t r = 0; r < t->range_count; r++) {
        if (!range_ok(t, ch, r, forbidden)) continue;
        if (best == NO_RANGE ||
            (want_max ? gain(t, ch, r) > gain(t, ch, best)
                      : gain(t, ch, r) < gain(t, ch, best)))
            best = r;
    }
    return best;
}

/* The allowed range with the smallest gain strictly above `g`. */
static uint8_t next_less_sensitive(const scope_autoset_tables_t *t, uint8_t ch,
                                   uint16_t forbidden, float g)
{
    uint8_t best = NO_RANGE;
    for (uint8_t r = 0; r < t->range_count; r++) {
        if (!range_ok(t, ch, r, forbidden)) continue;
        const float gr = gain(t, ch, r);
        if (gr <= g) continue;
        if (best == NO_RANGE || gr < gain(t, ch, best))
            best = r;
    }
    return best;
}

/* After a clip on a range of gain g: that range and every more sensitive one
 * would clip at least as hard, so none of them is offered again this press.
 * (Monotonic in gain for an amplitude clip, and for an input-referred DC
 * level; it is the hunting this prevents, not a claim about the offset DAC.) */
static uint16_t strike_at_or_below(const scope_autoset_tables_t *t, uint8_t ch,
                                   float g)
{
    uint16_t m = 0;
    for (uint8_t r = 0; r < t->range_count; r++) {
        const float gr = gain(t, ch, r);
        if (gr > 0.0f && gr <= g)
            m |= (uint16_t)(1u << r);
    }
    return m;
}

/* The predictive choice for a clean, unclipped record of pp counts on range
 * `r`. Sets AMP_SMALL / AMP_BIG on *flags. */
static uint8_t best_range_for(const scope_autoset_tables_t *t, uint8_t ch,
                              uint16_t forbidden, uint8_t r, float pp,
                              uint16_t *flags)
{
    const float amp_mv = pp * gain(t, ch, r);
    uint8_t best = NO_RANGE, best_m = NO_RANGE;
    float best_pp = 0.0f, best_m_pp = 0.0f;

    for (uint8_t c = 0; c < t->range_count; c++) {
        if (!range_ok(t, ch, c, forbidden)) continue;
        const float pred = amp_mv / gain(t, ch, c);
        if (pred > SCOPE_AUTOSET_PP_MAX) continue;
        if (best == NO_RANGE || pred > best_pp) { best = c; best_pp = pred; }
        if (t->cal_tier((uint8_t)(ch + 1u), c) == SCOPE_CAL_MEASURED &&
            pred >= SCOPE_AUTOSET_PP_MIN_OK &&
            (best_m == NO_RANGE || pred > best_m_pp)) {
            best_m = c; best_m_pp = pred;
        }
    }

    if (best == NO_RANGE) {
        /* Bigger than 6 div everywhere: the least sensitive range, and the
         * next record decides whether it actually clips. */
        *flags |= SCOPE_AUTOSET_CF_AMP_BIG;
        return extreme_range(t, ch, forbidden, true);
    }
    if (t->cal_tier((uint8_t)(ch + 1u), best) == SCOPE_CAL_PROVISIONAL &&
        best_m != NO_RANGE) {
        best = best_m;           /* accuracy over resolution, >= 2 div kept */
        best_pp = best_m_pp;
    }
    if (best_pp < SCOPE_AUTOSET_PP_MIN_OK)
        *flags |= SCOPE_AUTOSET_CF_AMP_SMALL;
    return best;
}

static bool chan_clipped(const scope_autoset_chan_t *c)
{
    return c->rail_lo >= SCOPE_AUTOSET_CLIP_MIN ||
           c->rail_hi >= SCOPE_AUTOSET_CLIP_MIN;
}

/* One channel's vertical decision. Returns the state; writes *range and *flags. */
static scope_autoset_ch_state_t decide_channel(const scope_autoset_tables_t *t,
                                               scope_autoset_session_t *s,
                                               uint8_t ch,
                                               const scope_autoset_chan_t *c,
                                               bool hold_sensitive,
                                               uint8_t *range, uint16_t *flags)
{
    const uint8_t r = c->range_idx;
    *range = r;

    if (!c->enabled)
        return SCOPE_AUTOSET_CH_OFF;
    if (!c->have_record)
        return SCOPE_AUTOSET_CH_NO_CAPTURE;

    /* Nothing calibrated anywhere: the only honest move is none. */
    if (extreme_range(t, ch, 0u, false) == NO_RANGE) {
        *flags |= SCOPE_AUTOSET_CF_RANGE_NONE;
        return (c->pp_robust >= SCOPE_MEASURE_MIN_PP || chan_clipped(c))
                   ? SCOPE_AUTOSET_CH_OK : SCOPE_AUTOSET_CH_NO_SIGNAL;
    }

    /* On a NONE range the counts have no volts meaning, so they cannot
     * predict anything (ranges 0-2 sit at 255 with no input at all, EXP-11).
     * Leave for the least sensitive MEASURED range — the one least likely to
     * clip — and look again. */
    if (!range_ok(t, ch, r, 0u)) {
        uint8_t to = NO_RANGE;
        for (uint8_t q = 0; q < t->range_count; q++) {
            if (!range_ok(t, ch, q, s->forbidden[ch])) continue;
            if (t->cal_tier((uint8_t)(ch + 1u), q) != SCOPE_CAL_MEASURED) continue;
            if (to == NO_RANGE || gain(t, ch, q) > gain(t, ch, to)) to = q;
        }
        if (to == NO_RANGE)
            to = extreme_range(t, ch, s->forbidden[ch], true);
        *flags |= SCOPE_AUTOSET_CF_FROM_NONE_RANGE;
        if (to == NO_RANGE)
            return SCOPE_AUTOSET_CH_CLIPPED;
        s->prev_range[ch] = r;
        *range = to;
        return SCOPE_AUTOSET_CH_MOVING;
    }

    const float g = gain(t, ch, r);

    if (chan_clipped(c)) {
        const bool both = c->rail_lo >= SCOPE_AUTOSET_CLIP_MIN &&
                          c->rail_hi >= SCOPE_AUTOSET_CLIP_MIN;
        if (!both && (float)c->pp_robust < SCOPE_AUTOSET_PP_MIN_OK)
            *flags |= SCOPE_AUTOSET_CF_OFF_CENTRE;

        s->forbidden[ch] |= strike_at_or_below(t, ch, g);
        uint8_t to = next_less_sensitive(t, ch, s->forbidden[ch], g);
        if (both && to != NO_RANGE) {
            const uint8_t two = next_less_sensitive(t, ch, s->forbidden[ch],
                                                    gain(t, ch, to));
            if (two != NO_RANGE) to = two;
        }
        if (to == NO_RANGE) {
            if (!(*flags & SCOPE_AUTOSET_CF_OFF_CENTRE))
                *flags |= SCOPE_AUTOSET_CF_AMP_BIG;
            return SCOPE_AUTOSET_CH_CLIPPED;
        }
        s->prev_range[ch] = r;
        *range = to;
        return SCOPE_AUTOSET_CH_MOVING;
    }

    if (c->pp_robust < SCOPE_MEASURE_MIN_PP) {
        const uint8_t most = extreme_range(t, ch, s->forbidden[ch], false);
        if ((s->searched & (1u << ch)) == 0u && most != NO_RANGE && most != r) {
            s->searched |= (uint8_t)(1u << ch);
            s->prev_range[ch] = r;
            *range = most;
            return SCOPE_AUTOSET_CH_SEARCHING;
        }
        return SCOPE_AUTOSET_CH_NO_SIGNAL;
    }

    uint8_t to = best_range_for(t, ch, s->forbidden[ch], r,
                                (float)c->pp_robust, flags);
    if (to == NO_RANGE)
        to = r;

    /* The timebase moves this pass AND this record holds less than a period
     * (a 1 kHz sine is 0.2 of one at 5 MS/s), so its swing UNDER-states the
     * amplitude. Going less sensitive on it is safe; going more sensitive
     * waits for the record the new timebase produces. */
    if (hold_sensitive && to != r && gain(t, ch, to) < gain(t, ch, r))
        to = r;

    /* A->B->A: the table ratio between two rows disagrees with the hardware
     * (PROVISIONAL rows are 25-48% apart between channels). If where we are
     * is acceptable, stay rather than bounce until the pass budget is gone. */
    if (to != r && to == s->prev_range[ch] &&
        (float)c->pp_robust <= SCOPE_AUTOSET_PP_MAX) {
        *flags |= SCOPE_AUTOSET_CF_OSCILLATION;
        to = r;
    }

    if (to == r) {
        /* Final: the AMP flags describe THIS range, recompute them for it. */
        *flags &= (uint16_t)~(SCOPE_AUTOSET_CF_AMP_SMALL | SCOPE_AUTOSET_CF_AMP_BIG);
        if ((float)c->pp_robust < SCOPE_AUTOSET_PP_MIN_OK &&
            extreme_range(t, ch, s->forbidden[ch], false) == r)
            *flags |= SCOPE_AUTOSET_CF_AMP_SMALL;
        if (t->cal_tier((uint8_t)(ch + 1u), r) == SCOPE_CAL_PROVISIONAL)
            *flags |= SCOPE_AUTOSET_CF_RANGE_PROVISIONAL;
        return SCOPE_AUTOSET_CH_OK;
    }

    s->prev_range[ch] = r;
    *range = to;
    return SCOPE_AUTOSET_CH_MOVING;
}

/* ── timebase ───────────────────────────────────────────────────────────── */

static bool code_rated(const scope_autoset_tables_t *t, uint8_t c)
{
    return c < t->code_count && t->tb_tier(c) != SCOPE_TB_NONE &&
           t->sample_rate(c) > 0.0f;
}

static float periods_on_screen(float f_hz, float fs)
{
    return SCOPE_AUTOSET_SCREEN_SAMPLES * f_hz / fs;
}

static bool in_band(float p)
{
    return p >= SCOPE_AUTOSET_PERIODS_LO && p <= SCOPE_AUTOSET_PERIODS_HI;
}

/* Rank: in-band MEASURED > in-band PROVISIONAL > closest to 3 periods (log),
 * MEASURED winning an exact tie. Returns NO_RANGE (0xFF) if no code is rated. */
static uint8_t code_for_freq(const scope_autoset_tables_t *t, float f_hz,
                             uint16_t *flags)
{
    uint8_t in_m = NO_RANGE, in_p = NO_RANGE, any = NO_RANGE;
    float s_m = 0.0f, s_p = 0.0f, s_a = 0.0f;

    for (uint8_t c = 0; c < t->code_count; c++) {
        if (!code_rated(t, c)) continue;
        const float p = periods_on_screen(f_hz, t->sample_rate(c));
        const float sc = fabsf(logf(p / SCOPE_AUTOSET_PERIODS_AIM));
        const bool meas = (t->tb_tier(c) == SCOPE_TB_MEASURED);
        if (in_band(p) && meas && (in_m == NO_RANGE || sc < s_m)) { in_m = c; s_m = sc; }
        if (in_band(p) && !meas && (in_p == NO_RANGE || sc < s_p)) { in_p = c; s_p = sc; }
        if (any == NO_RANGE || sc < s_a ||
            (sc == s_a && meas && t->tb_tier(any) != SCOPE_TB_MEASURED)) {
            any = c; s_a = sc;
        }
    }

    if (in_m != NO_RANGE) return in_m;
    if (in_p != NO_RANGE) return in_p;
    if (any != NO_RANGE) *flags |= SCOPE_AUTOSET_F_TB_OUT_OF_BAND;
    return any;
}

/* About a decade slower (dir > 0) or faster (dir < 0) than `cur`: the rated
 * code strictly in that direction whose rate is closest to fs/10 (fs*10),
 * MEASURED codes first. NO_RANGE at the end of the table. */
static uint8_t code_decade(const scope_autoset_tables_t *t, uint8_t cur, int dir)
{
    const float fs = t->sample_rate(cur);
    const float target = (dir > 0) ? fs / 10.0f : fs * 10.0f;
    uint8_t best = NO_RANGE;
    float bs = 0.0f;

    for (int pass = 0; pass < 2 && best == NO_RANGE; pass++) {
        for (uint8_t c = 0; c < t->code_count; c++) {
            if (!code_rated(t, c)) continue;
            if (pass == 0 && t->tb_tier(c) != SCOPE_TB_MEASURED) continue;
            const float r = t->sample_rate(c);
            if (dir > 0 ? !(r < fs) : !(r > fs)) continue;
            const float sc = fabsf(logf(r / target));
            if (best == NO_RANGE || sc < bs) { best = c; bs = sc; }
        }
    }
    return best;
}

/* Off a code with no rate: the nearest MEASURED code by index (the ladder is
 * monotonic in index), else the nearest rated one. */
static uint8_t code_off_none(const scope_autoset_tables_t *t, uint8_t cur)
{
    for (int pass = 0; pass < 2; pass++) {
        for (int d = 1; d < (int)t->code_count; d++) {
            const int cand[2] = { (int)cur + d, (int)cur - d };
            for (int k = 0; k < 2; k++) {
                const int c = cand[k];
                if (c < 0 || c >= (int)t->code_count) continue;
                if (!code_rated(t, (uint8_t)c)) continue;
                if (pass == 0 && t->tb_tier((uint8_t)c) != SCOPE_TB_MEASURED) continue;
                return (uint8_t)c;
            }
        }
    }
    return NO_RANGE;
}

/* The next slower MEASURED code (or, at the slow end, the next faster): the
 * second look that tells a tone from an alias. NO_RANGE if there is none. */
static uint8_t neighbour_code(const scope_autoset_tables_t *t, uint8_t cur)
{
    const float fs = t->sample_rate(cur);
    uint8_t slower = NO_RANGE, faster = NO_RANGE;
    for (uint8_t c = 0; c < t->code_count; c++) {
        if (c == cur || !code_rated(t, c) || t->tb_tier(c) != SCOPE_TB_MEASURED)
            continue;
        const float r = t->sample_rate(c);
        if (r < fs && (slower == NO_RANGE || r > t->sample_rate(slower))) slower = c;
        if (r > fs && (faster == NO_RANGE || r < t->sample_rate(faster))) faster = c;
    }
    return (slower != NO_RANGE) ? slower : faster;
}

/* The fastest MEASURED code: the one place a tone up to its Nyquist is seen
 * unaliased, so the arbiter when the frequency moves with the timebase. */
static uint8_t fastest_measured(const scope_autoset_tables_t *t)
{
    uint8_t best = NO_RANGE;
    for (uint8_t c = 0; c < t->code_count; c++) {
        if (!code_rated(t, c) || t->tb_tier(c) != SCOPE_TB_MEASURED) continue;
        if (best == NO_RANGE || t->sample_rate(c) > t->sample_rate(best))
            best = c;
    }
    return best;
}

/* Where to look for a signal that is flat at the current code because the
 * record is too short to see it move: the MEASURED code nearest
 * SCOPE_AUTOSET_SLOW_PROBE_HZ, if it is at least 2x slower than `cur`. */
static uint8_t slow_probe_code(const scope_autoset_tables_t *t, uint8_t cur)
{
    const float fs = code_rated(t, cur) ? t->sample_rate(cur) : 1.0e12f;
    uint8_t best = NO_RANGE;
    float bs = 0.0f;
    for (uint8_t c = 0; c < t->code_count; c++) {
        if (!code_rated(t, c) || t->tb_tier(c) != SCOPE_TB_MEASURED) continue;
        const float r = t->sample_rate(c);
        if (!(r * 2.0f <= fs)) continue;
        const float sc = fabsf(logf(r / SCOPE_AUTOSET_SLOW_PROBE_HZ));
        if (best == NO_RANGE || sc < bs) { best = c; bs = sc; }
    }
    return best;
}

static uint8_t decide_timebase(const scope_autoset_tables_t *t,
                               scope_autoset_session_t *s, uint8_t cur,
                               const scope_autoset_chan_t *src, uint16_t *flags)
{
    if (!code_rated(t, cur)) {
        const uint8_t to = code_off_none(t, cur);
        if (to == NO_RANGE) {
            *flags |= SCOPE_AUTOSET_F_TB_NONE_ONLY;
            return cur;
        }
        *flags |= SCOPE_AUTOSET_F_TB_FROM_NONE;
        return to;
    }

    const float fs = t->sample_rate(cur);
    const bool cur_meas = (t->tb_tier(cur) == SCOPE_TB_MEASURED);

    if (src->freq_hz > 0.0f) {
        /* A real tone does not change frequency when the timebase does; an
         * alias does (it is |f - k fs|). If the last pass measured at another
         * code and disagrees by > 10%, re-measure where aliasing is least
         * likely before trusting either number. */
        const float last_f = s->last_f;
        const uint8_t last_code = s->last_code;
        s->last_f = src->freq_hz;
        s->last_code = cur;
        if (last_f > 0.0f && last_code != cur) {
            if (fabsf(src->freq_hz / last_f - 1.0f) <= SCOPE_AUTOSET_ALIAS_TOL) {
                s->probed |= 4u;            /* seen at two codes: a tone */
            } else {
                s->probed &= (uint8_t)~4u;
                s->verify_from = NO_RANGE;
                const uint8_t fast = fastest_measured(t);
                if ((s->probed & 2u) == 0u && fast != NO_RANGE && fast != cur &&
                    t->sample_rate(fast) > fs) {
                    *flags |= SCOPE_AUTOSET_F_ALIAS;
                    return fast;
                }
            }
        }

        uint16_t f2 = 0;
        uint8_t to = code_for_freq(t, src->freq_hz, &f2);
        /* Hysteresis: an in-band code of the best tier available is final,
         * even if a neighbour would sit nearer 3 periods. */
        if (in_band(periods_on_screen(src->freq_hz, fs)) &&
            (cur_meas || t->tb_tier(to) != SCOPE_TB_MEASURED)) {
            to = cur;
            f2 = 0;
        }
        if (to == NO_RANGE)
            to = cur;

        /* About to settle on a frequency seen at ONE code only. An alias
         * (|f - k fs|) can sit in band at a single code — 100 kHz reads as
         * 80 Hz at 0x10, 2.05 periods, "perfect" — so look once from the
         * neighbouring code (slower first: the tone has more cycles there and
         * stays measurable), then choose again from there. A tone reads the
         * same at both. */
        if (to == cur && (s->probed & 4u) == 0u && s->verify_from == NO_RANGE) {
            const uint8_t v = neighbour_code(t, cur);
            if (v != NO_RANGE) {
                s->verify_from = cur;
                return v;
            }
        }
        *flags |= f2;
        return to;
    }

    /* scope_freq declined. Crossings are a direction, not a measurement. */
    if (src->cycles < 2u || !(src->period_samples > 0.0f)) {
        const uint8_t to = code_decade(t, cur, +1);
        if (to == NO_RANGE) {
            *flags |= SCOPE_AUTOSET_F_TB_LIMIT_SLOW;
            return cur;
        }
        *flags |= SCOPE_AUTOSET_F_TB_ROUGH;
        return to;
    }
    if (src->period_samples < 8.0f) {
        const uint8_t to = code_decade(t, cur, -1);
        if (to == NO_RANGE) {
            *flags |= SCOPE_AUTOSET_F_TB_LIMIT_FAST;
            return cur;
        }
        *flags |= SCOPE_AUTOSET_F_TB_ROUGH;
        return to;
    }

    const float p_now = SCOPE_AUTOSET_SCREEN_SAMPLES / src->period_samples;
    *flags |= SCOPE_AUTOSET_F_TB_ROUGH;
    if (p_now >= 1.5f && p_now <= 6.0f)
        return cur;                 /* close enough for a hint this coarse */
    const uint8_t to = code_for_freq(t, fs / src->period_samples, flags);
    return (to == NO_RANGE) ? cur : to;
}

/* ── the pass ───────────────────────────────────────────────────────────── */

void scope_autoset_begin(scope_autoset_session_t *s,
                         uint8_t ch1_range, uint8_t ch2_range, uint8_t tb_code)
{
    if (s == NULL) return;
    memset(s, 0, sizeof(*s));
    s->orig_range[0] = ch1_range;
    s->orig_range[1] = ch2_range;
    s->orig_tb = tb_code;
    s->prev_range[0] = NO_RANGE;
    s->prev_range[1] = NO_RANGE;
    s->prev_tb = NO_RANGE;
    s->last_code = NO_RANGE;
    s->verify_from = NO_RANGE;
}

/* May this channel's record drive the timebase and the trigger? It needs a
 * visible swing: a record pinned at a rail (ranges 0-2, EXP-11) has none, and
 * reading "no crossings" off it would push the timebase slower for nothing. */
static bool has_swing(const scope_autoset_chan_t *c)
{
    return c->enabled && c->have_record &&
           c->pp_robust >= SCOPE_MEASURE_MIN_PP;
}

/* Back to what the user had for channel c, unless that range is known to
 * clip. Used for every channel that ends with nothing to scale. */
static void restore_range(const scope_autoset_session_t *s,
                          scope_autoset_out_t *out, uint8_t c)
{
    const uint8_t o = s->orig_range[c];
    if (o < 16u && (s->forbidden[c] & (1u << o)) == 0u)
        out->range_idx[c] = o;
}

static void restore(const scope_autoset_session_t *s, scope_autoset_out_t *out)
{
    restore_range(s, out, 0u);
    restore_range(s, out, 1u);
    out->tb_code = s->orig_tb;
}

scope_autoset_status_t scope_autoset_step(scope_autoset_session_t *s,
                                          const scope_autoset_in_t *in,
                                          scope_autoset_out_t *out)
{
    if (out == NULL)
        return SCOPE_AUTOSET_UNSETTLED;
    memset(out, 0, sizeof(*out));
    if (s == NULL || in == NULL) {
        out->status = SCOPE_AUTOSET_UNSETTLED;
        return out->status;
    }

    const scope_autoset_tables_t *t =
        (in->tables != NULL) ? in->tables : &scope_autoset_default_tables;

    out->tb_code = in->tb_code;
    for (uint8_t c = 0; c < 2u; c++)
        out->range_idx[c] = in->ch[c].range_idx;

    if (s->pass >= SCOPE_AUTOSET_MAX_PASSES) {
        out->flags = SCOPE_AUTOSET_F_PASS_LIMIT;
        out->status = SCOPE_AUTOSET_UNSETTLED;
        return out->status;
    }
    s->pass++;

    bool any_enabled = false, any_record = false, any_clipped = false;
    int src = -1;

    /* Horizontal first: it only needs a record with a visible swing, and
     * whether it moves decides how far the vertical may trust this record. */
    for (uint8_t c = 0; c < 2u && src < 0; c++)
        if (has_swing(&in->ch[c])) src = (int)c;
    if (src >= 0) {
        uint8_t to = decide_timebase(t, s, in->tb_code, &in->ch[src],
                                     &out->flags);
        /* A -> B -> A on the timebase. A tone's frequency does not depend on
         * the code it is measured at; an alias's does, and an alias can point
         * from each code to the other forever (1 MHz reads ~256 Hz at 0x0D
         * and ~850 Hz at 0x0F). The estimate at one of them may also be a
         * refusal, so this is caught by the bounce, not by comparing numbers.
         * First bounce: look once from the fastest MEASURED code. After
         * that: stay where we are and say so. */
        if (to != in->tb_code && to == s->verify_from) {
            s->verify_from = NO_RANGE;  /* the planned return from a check */
        } else if (to != in->tb_code && to == s->prev_tb) {
            const uint8_t fast = fastest_measured(t);
            if ((s->probed & 2u) == 0u && fast != NO_RANGE && fast != in->tb_code) {
                s->probed |= 2u;
                out->flags |= SCOPE_AUTOSET_F_ALIAS;
                to = fast;
            } else {
                out->flags |= SCOPE_AUTOSET_F_TB_BOUNCE;
                to = in->tb_code;
            }
        }
        if (to != in->tb_code)
            s->prev_tb = in->tb_code;
        if (to == fastest_measured(t))
            s->probed |= 2u;            /* the arbiter has been consulted */
        out->tb_code = to;
    }
    const bool tb_moving = (out->tb_code != in->tb_code);

    for (uint8_t c = 0; c < 2u; c++) {
        const scope_autoset_chan_t *ci = &in->ch[c];
        /* Fewer than two crossings = less than a period in the record: its
         * swing can understate the amplitude (a sine sampled at random phase
         * over several periods does not). */
        const bool partial = tb_moving && ci->cycles < 2u;
        out->ch_state[c] = (uint8_t)decide_channel(t, s, c, ci, partial,
                                                   &out->range_idx[c],
                                                   &out->ch_flags[c]);
        if (ci->enabled) any_enabled = true;
        if (ci->enabled && ci->have_record) any_record = true;
        if (out->ch_state[c] == SCOPE_AUTOSET_CH_CLIPPED) any_clipped = true;
    }

    if (!any_enabled) {
        out->flags |= SCOPE_AUTOSET_F_NO_CHANNEL;
        restore(s, out);
        out->status = SCOPE_AUTOSET_NO_SIGNAL;
        return out->status;
    }
    if (!any_record) {
        out->flags |= SCOPE_AUTOSET_F_NO_CAPTURE;
        restore(s, out);
        out->status = SCOPE_AUTOSET_NO_SIGNAL;
        return out->status;
    }

    if (src < 0 && (s->probed & 1u) == 0u) {
        /* Nobody shows a swing. Before saying NO SIGNAL, look once at a slow
         * code: at 5 MS/s a record is 205 us, and a 50 Hz square is a flat
         * line in it. Done AFTER the range search (a separate pass), so a
         * front end that averages at slow rates cannot hide a fast signal
         * behind this step — the range search already looked at this code. */
        bool any_flat = false;
        for (uint8_t c = 0; c < 2u; c++)
            if (out->ch_state[c] == SCOPE_AUTOSET_CH_NO_SIGNAL) any_flat = true;
        const uint8_t probe = slow_probe_code(t, in->tb_code);
        if (any_flat && probe != NO_RANGE) {
            s->probed |= 1u;
            out->tb_code = probe;
            for (uint8_t c = 0; c < 2u; c++)
                if (out->ch_state[c] == SCOPE_AUTOSET_CH_NO_SIGNAL)
                    out->ch_state[c] = SCOPE_AUTOSET_CH_SEARCHING;
        }
    }
    if (code_rated(t, out->tb_code) &&
        t->tb_tier(out->tb_code) == SCOPE_TB_PROVISIONAL)
        out->flags |= SCOPE_AUTOSET_F_TB_PROVISIONAL;

    const bool changed = out->tb_code != in->tb_code ||
                         out->range_idx[0] != in->ch[0].range_idx ||
                         out->range_idx[1] != in->ch[1].range_idx;

    if (changed) {
        if (s->pass < SCOPE_AUTOSET_MAX_PASSES) {
            out->status = SCOPE_AUTOSET_AGAIN;
            return out->status;
        }
        /* Out of passes: keep the configuration the last record was actually
         * taken with — a move nobody will verify is a guess. */
        out->tb_code = in->tb_code;
        for (uint8_t c = 0; c < 2u; c++)
            out->range_idx[c] = in->ch[c].range_idx;
        out->flags |= SCOPE_AUTOSET_F_PASS_LIMIT;
        out->status = any_clipped ? SCOPE_AUTOSET_CLIPPED : SCOPE_AUTOSET_UNSETTLED;
        s->pass = SCOPE_AUTOSET_MAX_PASSES;
        return out->status;
    }

    if (src < 0) {
        restore(s, out);
        out->status = any_clipped ? SCOPE_AUTOSET_CLIPPED : SCOPE_AUTOSET_NO_SIGNAL;
        s->pass = SCOPE_AUTOSET_MAX_PASSES;      /* terminal */
        return out->status;
    }

    /* Terminal with a source: the record we just read IS the final setting.
     * A channel that found nothing goes back to the user's range. */
    for (uint8_t c = 0; c < 2u; c++)
        if (out->ch_state[c] == SCOPE_AUTOSET_CH_NO_SIGNAL)
            restore_range(s, out, c);

    const scope_autoset_chan_t *sc = &in->ch[src];
    if (!(sc->freq_hz > 0.0f))
        out->flags |= SCOPE_AUTOSET_F_NO_FREQ;
    else if ((s->probed & 4u) == 0u)
        out->flags |= SCOPE_AUTOSET_F_TB_UNVERIFIED;
    out->trig_valid = true;
    out->trig_source = (uint8_t)src;
    out->trig_record_code = (uint8_t)(((unsigned)sc->min + (unsigned)sc->max + 1u) / 2u);
    {
        int reg = (int)out->trig_record_code + SCOPE_AUTOSET_TRIG_OFFSET_CODES;
        if (reg > 255) {
            reg = 255;
            out->flags |= SCOPE_AUTOSET_F_TRIG_CLAMPED;
        }
        out->trig_reg_code = (uint8_t)reg;
    }
    /* The level register was only ever measured against CH1 (EXP-55/56; the
     * hardware anchor is CH1-only, scope_ui.c:1010-1016). A CH2 source can
     * steer the display's software trigger, not reg 0x08. */
    if (src == 1)
        out->flags |= SCOPE_AUTOSET_F_TRIG_SOFT_ONLY;
    out->status = any_clipped ? SCOPE_AUTOSET_CLIPPED : SCOPE_AUTOSET_DONE;
    s->pass = SCOPE_AUTOSET_MAX_PASSES;          /* terminal */
    return out->status;
}

/* ── measurement and helpers ────────────────────────────────────────────── */

void scope_autoset_chan_from_record(const uint8_t *rec, uint16_t n,
                                    bool enabled, uint8_t range_idx,
                                    float sample_rate_hz,
                                    scope_autoset_chan_t *out)
{
    if (out == NULL) return;
    memset(out, 0, sizeof(*out));
    out->enabled = enabled;
    out->range_idx = range_idx;
    if (!enabled || rec == NULL || n <= SCOPE_RECORD_HEAD_SKIP + 2u)
        return;

    /* Statistics over the body only: the head of a record is the one region
     * known to carry non-signal bytes (scope_record.h), and a run of zeros
     * there would read as a clip at the low rail. */
    const uint8_t *body = rec + SCOPE_RECORD_HEAD_SKIP;
    const uint16_t nb = (uint16_t)(n - SCOPE_RECORD_HEAD_SKIP);

    scope_measure_t m;
    scope_measure_record(body, nb, &m);
    if (!m.valid)
        return;

    out->have_record = true;
    out->min = m.min;
    out->max = m.max;
    out->pp_robust = m.pp_robust;
    out->mean = m.mean;
    out->cycles = m.cycles;
    out->period_samples = m.period_valid ? m.period_samples : 0.0f;
    for (uint16_t i = 0; i < nb; i++) {
        if (body[i] <= SCOPE_AUTOSET_RAIL_LO) out->rail_lo++;
        if (body[i] >= SCOPE_AUTOSET_RAIL_HI) out->rail_hi++;
    }

    /* Whole record, as the Freq badge reads it (scope_ui.c): the estimator's
     * own half-record retry handles a torn head. */
    scope_freq_t fr;
    if (scope_freq_estimate(rec, n, sample_rate_hz, &fr))
        out->freq_hz = fr.hz;
}

int16_t scope_autoset_level_for_code(uint8_t reg_code,
                                     uint8_t (*code_from_level)(int level),
                                     bool *exact)
{
    int best = 0, best_d = 1 << 30;
    if (code_from_level != NULL) {
        for (int lv = -100; lv <= 100; lv++) {
            int d = (int)code_from_level(lv) - (int)reg_code;
            if (d < 0) d = -d;
            const int alv = (lv < 0) ? -lv : lv;
            const int ab  = (best < 0) ? -best : best;
            if (d < best_d || (d == best_d && alv < ab)) {
                best = lv;
                best_d = d;
            }
        }
    }
    if (exact != NULL)
        *exact = (best_d <= 1);
    return (int16_t)best;
}

bool scope_autoset_trigger_level(scope_autoset_out_t *out,
                                 uint8_t (*code_from_level)(int level),
                                 int16_t *level)
{
    if (out == NULL || code_from_level == NULL || level == NULL)
        return false;
    if (!out->trig_valid || (out->flags & SCOPE_AUTOSET_F_TRIG_SOFT_ONLY) != 0u)
        return false;
    bool exact = false;
    *level = scope_autoset_level_for_code(out->trig_reg_code, code_from_level,
                                          &exact);
    if (!exact)
        out->flags |= SCOPE_AUTOSET_F_TRIG_CLAMPED;
    return true;
}

const char *scope_autoset_status_name(scope_autoset_status_t st)
{
    switch (st) {
    case SCOPE_AUTOSET_AGAIN:     return "again";
    case SCOPE_AUTOSET_DONE:      return "done";
    case SCOPE_AUTOSET_NO_SIGNAL: return "no signal";
    case SCOPE_AUTOSET_CLIPPED:   return "clipped";
    case SCOPE_AUTOSET_UNSETTLED: return "not settled";
    default:                      return "?";
    }
}
