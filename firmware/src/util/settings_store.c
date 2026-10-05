/*
 * settings_store.c — capture / apply live settings, and decide when to write.
 *
 * See settings_store.h for the write policy and for the known gap.
 *
 * This is the first automated writer of the external W25Q in this firmware's
 * history. It reaches flash only through config.c, which reaches it only
 * through the region layer's append log, which refuses anything outside
 * FLASH_REGION_SETTINGS. There is deliberately no flash_fs_raw_* call and no
 * flash_regions_*_abs() call anywhere in this path.
 */

#include "settings_store.h"

#include "flash_regions.h"
#include "theme.h"
#include "scope_state.h"
#include "math_channel.h"
#include "signal_gen.h"
#include "ui.h"
#include "auto_shutdown.h"
#include "sound_light.h"
#include "font.h"     /* font_family_set/get (ui_style.c) */
#include "icons.h"    /* icons_set_enabled (ui_style.c)    */

#include <string.h>

/* Trigger level is a pixel offset from the centre of a 206 px plot area, so
 * anything beyond ±103 is off-screen. Clamped rather than rejected: an
 * out-of-range level is a nuisance, not a reason to drop the whole config. */
#define TRIGGER_LEVEL_LIMIT  103

static device_config_t         g_live;    /* current settings image           */
static device_config_t         g_saved;   /* last image known to be in flash  */
static config_autosave_t       g_auto;
static settings_store_status_t g_status;

/* ═══════════════════════════════════════════════════════════════════
 * Helpers
 * ═══════════════════════════════════════════════════════════════════ */

/* The display_font encoding (config.h) names two families; a third would
 * need a stored value of its own. */
_Static_assert(FONT_FAMILY_COUNT == 2, "display_font encoding covers Classic and Modern only");

static uint8_t clamp_idx(uint8_t value, uint8_t count, uint8_t fallback)
{
    return (value < count) ? value : fallback;
}

static int16_t clamp_level(int16_t v)
{
    if (v >  TRIGGER_LEVEL_LIMIT) return  TRIGGER_LEVEL_LIMIT;
    if (v < -TRIGGER_LEVEL_LIMIT) return -TRIGGER_LEVEL_LIMIT;
    return v;
}

static void stamp(device_config_t *cfg)
{
    cfg->magic    = CONFIG_MAGIC;
    cfg->version  = CONFIG_VERSION;
    cfg->checksum = config_compute_checksum(cfg);
}

/* ═══════════════════════════════════════════════════════════════════
 * Capture / apply
 *
 * The two functions must stay symmetric: a field captured but not applied is a
 * setting that silently does not restore, which is the exact failure this
 * whole task was fixing. Fields NOT listed here (fft_*, language,
 * display_persist_mode, startup_mode) are carried through untouched — they
 * are stored and round-tripped but nothing in the firmware owns them through
 * this record, and config.h says so. Owned since 2026-10-02:
 * auto_shutdown_mins (auto_shutdown.c), sound_enabled and display_brightness
 * (sound_light.c), and the siggen_* block (signal_gen.c packs and validates it
 * through siggen_persist_get/set, including the duty cycle in the high nibble
 * of siggen_waveform, and never persists the output state).
 * ═══════════════════════════════════════════════════════════════════ */

void settings_store_capture(device_config_t *cfg)
{
    if (!cfg) return;

    const scope_state_t *ss = scope_state_get();

    cfg->scope_ch1_enabled   = ss->ch1.enabled;
    cfg->scope_ch1_vdiv      = ss->ch1.vdiv_idx;
    cfg->scope_ch1_coupling  = (uint8_t)ss->ch1.coupling;
    cfg->scope_ch1_probe     = (uint8_t)ss->ch1.probe;
    cfg->scope_ch1_bw_limit  = ss->ch1.bw_limit ? 1u : 0u;

    cfg->scope_ch2_enabled   = ss->ch2.enabled;
    cfg->scope_ch2_vdiv      = ss->ch2.vdiv_idx;
    cfg->scope_ch2_coupling  = (uint8_t)ss->ch2.coupling;
    cfg->scope_ch2_probe     = (uint8_t)ss->ch2.probe;
    cfg->scope_ch2_bw_limit  = ss->ch2.bw_limit ? 1u : 0u;

    cfg->scope_timebase        = ss->timebase_idx;
    cfg->scope_trigger_mode    = (uint8_t)ss->trigger.mode;
    cfg->scope_trigger_edge    = (uint8_t)ss->trigger.edge;
    cfg->scope_trigger_source  = (uint8_t)ss->trigger.source;
    cfg->scope_trigger_level   = ss->trigger.level;
    cfg->scope_badge_hide      = (uint8_t)(ss->badge_hide & SCOPE_BADGE_ALL);

    cfg->theme        = (uint8_t)theme_get_id();
    /* Stored encoding, not the RAM ids (config.h): default = 0. */
    cfg->display_font  = (font_family_get() == FONT_FAMILY_CLASSIC) ? CONFIG_FONT_STORED_CLASSIC
                                                                    : CONFIG_FONT_STORED_MODERN;
    cfg->display_icons = icons_enabled() ? CONFIG_ICONS_STORED_ON : CONFIG_ICONS_STORED_OFF;
    cfg->math_enabled = math_enabled ? 1u : 0u;
    cfg->math_op      = math_op;

    cfg->meter_submode = meter_submode;
    cfg->meter_layout  = meter_layout;

    cfg->auto_shutdown_mins = auto_shutdown_get_minutes();
    cfg->sound_enabled      = sound_light_buzzer_enabled() ? 1u : 0u;
    cfg->display_brightness = sound_light_get_brightness();

    siggen_persist_get(&cfg->siggen_waveform, &cfg->siggen_frequency,
                       &cfg->siggen_amplitude, &cfg->siggen_offset);

    stamp(cfg);
}

void settings_store_apply(const device_config_t *cfg)
{
    if (!cfg) return;

    scope_state_t *ss = scope_state_get();

    ss->ch1.enabled  = cfg->scope_ch1_enabled;
    ss->ch1.vdiv_idx = clamp_idx(cfg->scope_ch1_vdiv, VDIV_COUNT, 3);
    ss->ch1.coupling = (coupling_t)clamp_idx(cfg->scope_ch1_coupling, COUPLING_COUNT, COUPLING_DC);
    ss->ch1.probe    = (probe_t)clamp_idx(cfg->scope_ch1_probe, PROBE_COUNT, PROBE_1X);
    ss->ch1.bw_limit = (cfg->scope_ch1_bw_limit != 0u);

    ss->ch2.enabled  = cfg->scope_ch2_enabled;
    ss->ch2.vdiv_idx = clamp_idx(cfg->scope_ch2_vdiv, VDIV_COUNT, 5);
    ss->ch2.coupling = (coupling_t)clamp_idx(cfg->scope_ch2_coupling, COUPLING_COUNT, COUPLING_DC);
    ss->ch2.probe    = (probe_t)clamp_idx(cfg->scope_ch2_probe, PROBE_COUNT, PROBE_1X);
    ss->ch2.bw_limit = (cfg->scope_ch2_bw_limit != 0u);

    ss->timebase_idx    = clamp_idx(cfg->scope_timebase, TIMEBASE_COUNT, 10);
    ss->trigger.mode    = (trigger_mode_t)clamp_idx(cfg->scope_trigger_mode, TRIG_COUNT, TRIG_AUTO);
    ss->trigger.edge    = (trigger_edge_t)clamp_idx(cfg->scope_trigger_edge, TRIG_EDGE_COUNT,
                                                    TRIG_RISING);
    ss->trigger.source  = (trigger_source_t)clamp_idx(cfg->scope_trigger_source, TRIG_SRC_COUNT,
                                                      TRIG_SRC_CH1);
    ss->trigger.level   = clamp_level(cfg->scope_trigger_level);
    /* Unknown bits are dropped, not trusted: a set bit only ever HIDES a
     * badge, but a mask from a future layout must not hide one we cannot
     * name in the menu. */
    ss->badge_hide      = (uint8_t)(cfg->scope_badge_hide & SCOPE_BADGE_ALL);

    theme_set((theme_id_t)clamp_idx(cfg->theme, THEME_COUNT, THEME_DEFAULT));   /* ids: theme.h */
    /* Font / Icons (2026-10-05, the old 22-23 padding; encoding config.h):
     * 0 is the default look, Modern + icons On, and every record from before
     * the fields holds 0. Only an explicit 1 selects Classic / Off; anything
     * else is the default too -- never a guess at a family or a mode. */
    font_family_set(cfg->display_font == CONFIG_FONT_STORED_CLASSIC ? (uint8_t)FONT_FAMILY_CLASSIC
                                                                    : (uint8_t)FONT_FAMILY_MODERN);
    icons_set_enabled(cfg->display_icons != CONFIG_ICONS_STORED_OFF);

    math_enabled = (cfg->math_enabled != 0u);
    math_op      = clamp_idx(cfg->math_op, MATH_COUNT, 0);

    meter_submode = clamp_idx(cfg->meter_submode, METER_SUBMODE_COUNT, 0);
    meter_layout  = clamp_idx(cfg->meter_layout, METER_LAYOUT_COUNT, METER_LAYOUT_FULL);

    /* Not a level -> 100 %: an unknown value must never dim the screen. That
     * includes the 80 every record before 2026-10-02 holds (a default nothing
     * applied); the first saved change rewrites it as 100. The backlight pin
     * follows from the input task (system_ctl.c), not from here. */
    sound_light_set_buzzer(cfg->sound_enabled != 0u);
    const bool owned_record = sound_light_set_brightness(cfg->display_brightness);

    /* Not one of Off/5/15/30/60 -> Off: an unknown value must never switch
     * the device off. Nor may a pre-2026-10-02 record's 30, the old default
     * nobody chose: such a record is the one whose brightness is not a level
     * (it holds the old 80), so its timeout is not applied (auto_shutdown.h). */
    (void)auto_shutdown_set_minutes(owned_record ? cfg->auto_shutdown_mins : 0u);

    /* Validated and clamped inside; never switches the output on. */
    siggen_persist_set(cfg->siggen_waveform, cfg->siggen_frequency,
                       cfg->siggen_amplitude, cfg->siggen_offset);

    /* Deliberately NOT restored: ss->running (a scope always boots running),
     * the cursor state, and channel position — session state, not settings.
     * persist_enabled is not restored either: turning persistence on allocates
     * the shared memory pool and evicts FFT, which is not something a boot
     * should do behind the user's back. */
}

/* ═══════════════════════════════════════════════════════════════════
 * Dirty tracking
 * ═══════════════════════════════════════════════════════════════════ */

typedef enum {
    CAPTURE_MATCHES_FLASH = 0,  /* nothing to write                         */
    CAPTURE_STILL_PENDING,      /* differs from flash, but nothing new       */
    CAPTURE_NEW_CHANGE,         /* differs from the previous capture too     */
} capture_result_t;

/* Capture into g_live and classify it against BOTH the previous capture and
 * the last saved image.
 *
 * The distinction is what makes the settle window terminate. If every press
 * restarted the window, a pending change would never be written while the user
 * kept pressing unrelated buttons. Only a NEW change restarts it.
 *
 * The comparison is over the whole record image, checksum included, which is
 * exactly the byte string the append log compares for its no-op elision — so
 * "unchanged here" and "elided there" can never disagree. */
static capture_result_t capture(void)
{
    device_config_t next = g_live;      /* keep the fields we do not own */
    settings_store_capture(&next);

    bool differs_from_last_look = (memcmp(&next, &g_live, sizeof next) != 0);
    bool differs_from_flash     = (memcmp(&next, &g_saved, sizeof next) != 0);
    g_live = next;

    if (!differs_from_flash)      return CAPTURE_MATCHES_FLASH;
    if (differs_from_last_look)   return CAPTURE_NEW_CHANGE;
    return CAPTURE_STILL_PENDING;
}

/* Set when a write failed, cleared when something new changes. Without it, a
 * device whose settings region cannot be written (region not blank, flash
 * failing, table wrong) would re-attempt the save on EVERY button press, and
 * each attempt costs a full scan of the log in short SPI2 reads. One refusal
 * per change is a diagnostic; one refusal per keypress is a fault of its own. */
static bool g_write_blocked;

static bool write_now(void)
{
    if (config_save(&g_live)) {
        g_write_blocked = false;
        /* g_live was stamped by settings_store_capture() with the same magic /
         * version / checksum config_save() stamps on its own copy, so g_live
         * is byte-identical to the record that just landed in flash. */
        g_saved = g_live;
        config_autosave_done(&g_auto);
        g_status.writes++;
        return true;
    }
    g_write_blocked = true;
    g_status.write_failures++;
    return false;
}

void settings_store_note_change(uint32_t now_ms)
{
    switch (capture()) {
    case CAPTURE_MATCHES_FLASH:
        /* Nothing to write — including the "changed and changed back" case,
         * where clearing here is what stops a cancelled edit costing a
         * record. */
        config_autosave_done(&g_auto);
        break;

    case CAPTURE_NEW_CHANGE:
        g_status.changes_seen++;
        g_write_blocked = false;        /* new input is worth another attempt */
        config_autosave_mark(&g_auto, now_ms);
        break;

    case CAPTURE_STILL_PENDING:
        /* Leave the running window alone. Re-arm only if something cleared
         * the flag without writing, so a pending change can never be
         * stranded. */
        if (!g_auto.pending) {
            config_autosave_mark(&g_auto, now_ms);
        }
        break;
    }
}

bool settings_store_service(uint32_t now_ms)
{
    if (g_write_blocked || !config_autosave_due(&g_auto, now_ms)) {
        return false;
    }
    return write_now();
}

bool settings_store_flush(uint32_t now_ms)
{
    settings_store_note_change(now_ms);
    if (g_write_blocked || !g_auto.pending) {
        return false;
    }
    return write_now();
}

const settings_store_status_t *settings_store_get_status(void) { return &g_status; }

/* ═══════════════════════════════════════════════════════════════════
 * Reset settings
 * ═══════════════════════════════════════════════════════════════════ */

const char *settings_reset_result_name(settings_reset_result_t r)
{
    switch (r) {
    case SETTINGS_RESET_OK:              return "settings reset";
    case SETTINGS_RESET_NO_STORAGE:      return "defaults loaded (no storage)";
    case SETTINGS_RESET_WRITES_DISABLED: return "defaults loaded (writes off)";
    case SETTINGS_RESET_ERASE_FAILED:    return "reset failed: erase";
    }
    return "unknown";
}

settings_reset_result_t settings_factory_reset(void)
{
    settings_reset_result_t result = SETTINGS_RESET_OK;

    if (!config_persist_stats()->writes_enabled) {
        result = SETTINGS_RESET_WRITES_DISABLED;
    } else if (!flash_regions_ready()) {
        result = SETTINGS_RESET_NO_STORAGE;
    } else if (config_erase_log() != FLASH_REGION_OK) {
        /* Part of the log may be gone (the sectors above the one that failed)
         * and what is left is a valid prefix of it, so the newest record on
         * flash may now be an OLDER one than the live settings. Keep the live
         * settings — the person asked for a reset and did not get one, so
         * nothing they see should change — and forget what flash holds: the
         * next press or flush writes them back (capture() then sees "differs
         * from flash" and re-arms the settle window by itself). */
        memset(&g_saved, 0, sizeof g_saved);
        g_write_blocked = false;
        return SETTINGS_RESET_ERASE_FAILED;
    }

    /* Defaults, exactly as a boot on a blank log produces them
     * (config_load_or_defaults() -> config_init_defaults() -> apply). */
    config_init_defaults(&g_live);
    settings_store_apply(&g_live);

    /* The flash is blank and a blank log boots on these same defaults, so as
     * far as change detection is concerned they are "what flash holds": the
     * first real change writes the first record, and no change writes
     * nothing. What lets that first record land on a log that was wedged a
     * moment ago (#57) is the erase itself: a write block left set by the
     * wedge needs no clearing here, because with g_saved == g_live the next
     * capture is either MATCHES_FLASH (nothing to write) or NEW_CHANGE, which
     * lifts the block on its own (settings_store_note_change()). */
    g_saved = g_live;
    config_autosave_done(&g_auto);

    return result;
}

/* ═══════════════════════════════════════════════════════════════════
 * Boot
 * ═══════════════════════════════════════════════════════════════════ */

config_load_result_t settings_store_load_and_apply(void)
{
    config_autosave_init(&g_auto, SETTINGS_STORE_SETTLE_MS);

    g_write_blocked = false;

    config_load_result_t r = config_load_or_defaults(&g_live);
    g_status.load_result = r;

    settings_store_apply(&g_live);

    /* Baseline for change detection. On a defaulted boot this is the DEFAULT
     * image, not a flash image — so the first real change writes a record and
     * an untouched device never writes at all. Both config_load_or_defaults()
     * outcomes leave a stamped, checksum-consistent struct. */
    g_saved = g_live;

    return r;
}

void settings_store_init(void)
{
#ifdef EMULATOR_BUILD
    /* Renode does not model the W25Q on SPI2. Binding here would make every
     * record scan spin the bounded SPI timeout loops in flash_fs.c — slow, and
     * it would "persist" into a peripheral that is not there. The emulator
     * therefore runs on defaults, with storage_bound false, and says so. */
    g_status.storage_bound = false;
#else
    g_status.storage_bound = (flash_regions_bind_w25q() == FLASH_REGION_OK);
#endif
    (void)settings_store_load_and_apply();
}
