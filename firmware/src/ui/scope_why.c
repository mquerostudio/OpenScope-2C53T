/*
 * OpenScope 2C53T — "why not?" reasons
 *
 * See scope_why.h for where every marker comes from. Pure; the text table is
 * const and lives in flash. tests/test_scope_why.c compiles THIS file.
 */

#include "scope_why.h"

#include "scope_cal.h"
#include "scope_probe.h"
#include "scope_record.h"
#include "scope_timebase.h"

#include <stddef.h>

typedef struct {
    const char *line1;
    const char *line2;
} why_text_t;

/* <= SCOPE_WHY_LINE_MAX characters per line, ASCII only. Indexed by cause;
 * the test checks the count, the lengths, the pixel widths and a keyword per
 * cause, so a swapped or shifted row cannot pass. */
static const why_text_t why_text[SCOPE_WHY_COUNT] = {
    [SCOPE_WHY_OK]                 = { "", "" },

    [SCOPE_WHY_NO_CAPTURE]         = { "No capture from the FPGA yet",
                                       "Nothing measured to show" },
    [SCOPE_WHY_CH_OFF]             = { "Channel is off",
                                       "Turn it on in its channel menu" },
    [SCOPE_WHY_DEMO]               = { "Demo trace: FPGA has sent nothing",
                                       "Shape and numbers are not measured" },
    [SCOPE_WHY_SPI3_TIMEOUT]       = { "FPGA reads are timing out",
                                       "Capture link is not answering" },

    [SCOPE_WHY_CAL_NONE]           = { "No cal for this range (tier NONE)",
                                       "Showing raw ADC counts instead" },
    [SCOPE_WHY_CAL_PROVISIONAL]    = { "Range cal provisional (~)",
                                       "CH1/CH2 cal disagree: approximate" },
    [SCOPE_WHY_PROBE_RATIO]        = { "x10 assumes a 10:1 probe, 1 MOhm in",
                                       "Input impedance not measured here" },
    [SCOPE_WHY_CLIPPED]            = { "Signal clipped at the ADC rail",
                                       "Reads low: use a larger V/div" },
    [SCOPE_WHY_TOO_SMALL]          = { "Swing < 6 ADC counts (noise level)",
                                       "Use a smaller V/div" },
    [SCOPE_WHY_NO_OFFSET_CAL]      = { "No 0 V reference is calibrated",
                                       "Level shown in ADC codes, not volts" },

    [SCOPE_WHY_RATE_NONE]          = { "Rate not measured at this timebase",
                                       "Time in samples, no Hz" },
    [SCOPE_WHY_RATE_PROVISIONAL]   = { "Rate provisional at this timebase",
                                       "Not fold-tested: time is approx (~)" },
    [SCOPE_WHY_RATE_MISMATCH]      = { "Display and FPGA timebase differ",
                                       "Hz from the shown rate is not valid" },
    [SCOPE_WHY_FREQ_NO_PEAK]       = { "No spectral peak in the record",
                                       "Flat or DC: no frequency" },
    [SCOPE_WHY_FREQ_FEW_PERIODS]   = { "< 4 periods in record",
                                       "Use a slower timebase" },
    [SCOPE_WHY_FREQ_NOT_SHARP]     = { "Spectrum is not one clean tone",
                                       "Torn record or noisy signal" },
    [SCOPE_WHY_FEW_CROSSINGS]      = { "< 2 periods in record",
                                       "No period: use a slower timebase" },

    [SCOPE_WHY_CURSOR_SAME_COL]    = { "Cursors on the same column",
                                       "No interval, so no 1/dt" },
    [SCOPE_WHY_CURSOR_NO_SCALE]    = { "No trace scale under both cursors",
                                       "Shown in screen pixels" },

    [SCOPE_WHY_NOT_APPLIED]        = { "Setting not applied to hardware",
                                       "Previous setting still in force" },

    [SCOPE_WHY_AUTO_RUNNING]       = { "Autoset in progress",
                                       "Measuring, then adjusting" },
    [SCOPE_WHY_AUTO_NO_SIGNAL]     = { "No AC signal found",
                                       "Flat on the ranges and timebases tried" },
    [SCOPE_WHY_AUTO_NO_CHANNEL]    = { "Both channels are off",
                                       "Nothing to adjust" },
    [SCOPE_WHY_AUTO_TOO_BIG]       = { "Clipped even at the largest V/div",
                                       "Signal exceeds the input range" },
    [SCOPE_WHY_AUTO_OFF_CENTRE]    = { "Trace stuck at an ADC rail",
                                       "Offset needs centring (shell only)" },
    [SCOPE_WHY_AUTO_UNSETTLED]     = { "Did not settle in 8 passes",
                                       "Signal changing? Last setting kept" },
    [SCOPE_WHY_AUTO_RANGE_NONE]    = { "No calibrated range on this channel",
                                       "V/div kept; values in ADC counts" },
    [SCOPE_WHY_AUTO_AMP_SMALL]     = { "Signal < 2 div on smallest V/div",
                                       "Below the usable sensitivity" },
    [SCOPE_WHY_AUTO_RANGE_OSC]     = { "V/div choice alternated",
                                       "Kept this one: cal rows disagree" },
    [SCOPE_WHY_AUTO_TB_ROUGH]      = { "Timebase set from edge count",
                                       "Freq refused: periods approximate" },
    [SCOPE_WHY_AUTO_TB_SLOW]       = { "Slower than the slowest timebase",
                                       "Under 2 periods on screen" },
    [SCOPE_WHY_AUTO_TB_FAST]       = { "Faster than the fastest timebase",
                                       "Many periods on screen" },
    [SCOPE_WHY_AUTO_TB_BAND]       = { "No timebase gives 2-4 periods",
                                       "Closest one chosen" },
    [SCOPE_WHY_AUTO_TB_BOUNCE]     = { "Timebase choice alternated",
                                       "Freq changed between passes" },
    [SCOPE_WHY_AUTO_TB_UNVERIFIED] = { "Freq seen at one timebase only",
                                       "Alias not ruled out" },
    [SCOPE_WHY_AUTO_ALIAS]         = { "Freq moved with the timebase",
                                       "Alias: re-measured at the fastest" },
    [SCOPE_WHY_AUTO_TRIG_SOFT]     = { "CH2 trigger is display-only",
                                       "Level register measured on CH1" },
    [SCOPE_WHY_AUTO_TRIG_CLAMPED]  = { "Trigger level at its limit",
                                       "Signal centre beyond the control" },
};

const char *scope_why_line(scope_why_t why, unsigned line)
{
    if ((unsigned)why >= (unsigned)SCOPE_WHY_COUNT || line > 1u)
        return "";
    const char *s = (line == 0u) ? why_text[why].line1 : why_text[why].line2;
    return (s != NULL) ? s : "";
}

/* ── classifiers ────────────────────────────────────────────────────────── */

scope_why_t scope_why_vdiv(uint8_t ch, uint8_t range_idx, probe_t probe)
{
    if (!(scope_probe_volts_per_div(ch, range_idx, probe) > 0.0f))
        return SCOPE_WHY_CAL_NONE;
    if (scope_probe_tier(ch, range_idx, probe) == SCOPE_CAL_PROVISIONAL)
        return SCOPE_WHY_CAL_PROVISIONAL;
    if (probe == PROBE_10X)
        return SCOPE_WHY_PROBE_RATIO;
    return SCOPE_WHY_OK;
}

scope_why_t scope_why_timebase(uint8_t code)
{
    if (!(scope_timebase_sample_rate(code) > 0.0f))
        return SCOPE_WHY_RATE_NONE;
    if (scope_timebase_get_tier(code) == SCOPE_TB_PROVISIONAL)
        return SCOPE_WHY_RATE_PROVISIONAL;
    return SCOPE_WHY_OK;
}

scope_why_t scope_why_amplitude(bool have_capture, bool ch_enabled,
                                uint8_t ch, uint8_t range_idx, probe_t probe,
                                bool clipped)
{
    if (!ch_enabled)   return SCOPE_WHY_CH_OFF;
    if (!have_capture) return SCOPE_WHY_NO_CAPTURE;
    /* "cnt" is what is on the glass: answer that first. */
    if (!(scope_probe_volts_per_count(ch, range_idx, probe) > 0.0f))
        return SCOPE_WHY_CAL_NONE;
    if (clipped)
        return SCOPE_WHY_CLIPPED;
    if (scope_probe_tier(ch, range_idx, probe) == SCOPE_CAL_PROVISIONAL)
        return SCOPE_WHY_CAL_PROVISIONAL;
    if (probe == PROBE_10X)
        return SCOPE_WHY_PROBE_RATIO;
    return SCOPE_WHY_OK;
}

scope_why_t scope_why_freq(bool have_capture, bool ch_enabled,
                           uint8_t display_code, uint8_t fpga_code,
                           bool answered, const scope_freq_t *fr)
{
    if (!ch_enabled)   return SCOPE_WHY_CH_OFF;
    if (!have_capture) return SCOPE_WHY_NO_CAPTURE;
    /* A rate for a code the hardware is not running would be a confident
     * wrong Hz; the FFT refuses on this (scope_ui.c:2382-2388). */
    if (display_code != fpga_code)
        return SCOPE_WHY_RATE_MISMATCH;
    if (!(scope_timebase_sample_rate(display_code) > 0.0f))
        return SCOPE_WHY_RATE_NONE;
    if (answered)
        return (scope_timebase_get_tier(display_code) == SCOPE_TB_PROVISIONAL)
                   ? SCOPE_WHY_RATE_PROVISIONAL : SCOPE_WHY_OK;
    /* scope_freq declined; its diagnostics say which gate. window == 0 means
     * no window produced a usable peak at all (flat, or a peak on an edge
     * bin). Below MIN_BIN is the actionable one, so it goes first. */
    if (fr == NULL || fr->window == 0u)
        return SCOPE_WHY_FREQ_NO_PEAK;
    if (fr->bin < SCOPE_FREQ_MIN_BIN)
        return SCOPE_WHY_FREQ_FEW_PERIODS;
    return SCOPE_WHY_FREQ_NOT_SHARP;
}

scope_why_t scope_why_period(bool have_capture, bool ch_enabled,
                             bool freq_answered, scope_why_t freq_why,
                             const scope_measure_t *m)
{
    if (!ch_enabled)   return SCOPE_WHY_CH_OFF;
    if (!have_capture) return SCOPE_WHY_NO_CAPTURE;
    if (freq_answered)
        return freq_why;                /* seconds = 1/Freq, same caveats */
    if (m != NULL && m->period_valid)
        /* "Nsmp": a period exists, its Hz does not — the Freq reason. */
        return (freq_why != SCOPE_WHY_OK) ? freq_why : SCOPE_WHY_RATE_NONE;
    if (m == NULL || !m->level_valid)
        return SCOPE_WHY_TOO_SMALL;
    return SCOPE_WHY_FEW_CROSSINGS;
}

scope_why_t scope_why_duty(bool have_capture, bool ch_enabled,
                           const scope_measure_t *m)
{
    if (!ch_enabled)   return SCOPE_WHY_CH_OFF;
    if (!have_capture) return SCOPE_WHY_NO_CAPTURE;
    if (m == NULL || !m->level_valid)
        return SCOPE_WHY_TOO_SMALL;
    return SCOPE_WHY_OK;
}

scope_why_t scope_why_cursor(const scope_cursor_reading_t *r, int32_t dx_px,
                             probe_t probe)
{
    if (r == NULL)
        return SCOPE_WHY_OK;
    switch (r->unit) {
    case SCOPE_CURSOR_UNIT_NONE:
        return (dx_px == 0) ? SCOPE_WHY_CURSOR_SAME_COL : SCOPE_WHY_RATE_NONE;
    case SCOPE_CURSOR_UNIT_SAMPLES:
        return SCOPE_WHY_RATE_NONE;
    case SCOPE_CURSOR_UNIT_COUNTS:
        return SCOPE_WHY_CAL_NONE;
    case SCOPE_CURSOR_UNIT_PIXELS:
        return SCOPE_WHY_CURSOR_NO_SCALE;
    case SCOPE_CURSOR_UNIT_SECONDS:
    case SCOPE_CURSOR_UNIT_HERTZ:
        return (r->confidence == SCOPE_CURSOR_PROVISIONAL)
                   ? SCOPE_WHY_RATE_PROVISIONAL : SCOPE_WHY_OK;
    case SCOPE_CURSOR_UNIT_VOLTS:
        if (r->confidence == SCOPE_CURSOR_PROVISIONAL)
            return SCOPE_WHY_CAL_PROVISIONAL;
        return (probe == PROBE_10X) ? SCOPE_WHY_PROBE_RATIO : SCOPE_WHY_OK;
    default:
        return SCOPE_WHY_OK;
    }
}

scope_why_t scope_why_fft(uint8_t display_code, uint8_t fpga_code)
{
    if (display_code != fpga_code)
        return SCOPE_WHY_RATE_MISMATCH;
    return scope_why_timebase(display_code);
}

scope_why_t scope_why_autoset(const scope_autoset_out_t *out)
{
    if (out == NULL)
        return SCOPE_WHY_OK;

    const uint16_t f = out->flags;
    const uint16_t cf = (uint16_t)(out->ch_flags[0] | out->ch_flags[1]);

    switch (out->status) {
    case SCOPE_AUTOSET_AGAIN:
        return SCOPE_WHY_AUTO_RUNNING;
    case SCOPE_AUTOSET_NO_SIGNAL:
        if (f & SCOPE_AUTOSET_F_NO_CHANNEL) return SCOPE_WHY_AUTO_NO_CHANNEL;
        if (f & SCOPE_AUTOSET_F_NO_CAPTURE) return SCOPE_WHY_NO_CAPTURE;
        return SCOPE_WHY_AUTO_NO_SIGNAL;
    case SCOPE_AUTOSET_CLIPPED:
        if (cf & SCOPE_AUTOSET_CF_OFF_CENTRE) return SCOPE_WHY_AUTO_OFF_CENTRE;
        return SCOPE_WHY_AUTO_TOO_BIG;
    case SCOPE_AUTOSET_UNSETTLED:
        return SCOPE_WHY_AUTO_UNSETTLED;
    case SCOPE_AUTOSET_DONE:
    default:
        break;
    }

    /* DONE: the first caveat that changes how far the picture can be
     * trusted, most serious first. */
    if (cf & SCOPE_AUTOSET_CF_RANGE_NONE)        return SCOPE_WHY_AUTO_RANGE_NONE;
    if (f  & SCOPE_AUTOSET_F_TB_BOUNCE)          return SCOPE_WHY_AUTO_TB_BOUNCE;
    if (f  & (SCOPE_AUTOSET_F_TB_ROUGH | SCOPE_AUTOSET_F_NO_FREQ))
        return (f & SCOPE_AUTOSET_F_TB_LIMIT_SLOW) ? SCOPE_WHY_AUTO_TB_SLOW
                                                   : SCOPE_WHY_AUTO_TB_ROUGH;
    if (f  & SCOPE_AUTOSET_F_TB_LIMIT_SLOW)      return SCOPE_WHY_AUTO_TB_SLOW;
    if (f  & SCOPE_AUTOSET_F_TB_LIMIT_FAST)      return SCOPE_WHY_AUTO_TB_FAST;
    if (f  & SCOPE_AUTOSET_F_TB_OUT_OF_BAND)     return SCOPE_WHY_AUTO_TB_BAND;
    if (f  & SCOPE_AUTOSET_F_TB_UNVERIFIED)      return SCOPE_WHY_AUTO_TB_UNVERIFIED;
    if (cf & SCOPE_AUTOSET_CF_AMP_SMALL)         return SCOPE_WHY_AUTO_AMP_SMALL;
    if (cf & SCOPE_AUTOSET_CF_RANGE_PROVISIONAL) return SCOPE_WHY_CAL_PROVISIONAL;
    if (f  & SCOPE_AUTOSET_F_TB_PROVISIONAL)     return SCOPE_WHY_RATE_PROVISIONAL;
    if (cf & SCOPE_AUTOSET_CF_OSCILLATION)       return SCOPE_WHY_AUTO_RANGE_OSC;
    if (f  & SCOPE_AUTOSET_F_ALIAS)              return SCOPE_WHY_AUTO_ALIAS;
    if (f  & SCOPE_AUTOSET_F_TRIG_SOFT_ONLY)     return SCOPE_WHY_AUTO_TRIG_SOFT;
    if (f  & SCOPE_AUTOSET_F_TRIG_CLAMPED)       return SCOPE_WHY_AUTO_TRIG_CLAMPED;
    return SCOPE_WHY_OK;
}

const char *scope_why_autoset_title(scope_autoset_status_t st)
{
    switch (st) {
    case SCOPE_AUTOSET_AGAIN:     return "AUTO...";
    case SCOPE_AUTOSET_DONE:      return "AUTO done";
    case SCOPE_AUTOSET_NO_SIGNAL: return "AUTO: no signal";
    case SCOPE_AUTOSET_CLIPPED:   return "AUTO: clipped";
    case SCOPE_AUTOSET_UNSETTLED: return "AUTO: unsettled";
    default:                      return "AUTO";
    }
}

bool scope_why_record_clipped(const uint8_t *rec, uint16_t n)
{
    if (rec == NULL || n <= SCOPE_RECORD_HEAD_SKIP)
        return false;
    uint16_t lo = 0, hi = 0;
    for (uint16_t i = SCOPE_RECORD_HEAD_SKIP; i < n; i++) {
        if (rec[i] <= SCOPE_AUTOSET_RAIL_LO) lo++;
        if (rec[i] >= SCOPE_AUTOSET_RAIL_HI) hi++;
    }
    return lo >= SCOPE_AUTOSET_CLIP_MIN || hi >= SCOPE_AUTOSET_CLIP_MIN;
}
