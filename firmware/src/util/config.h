/*
 * OpenScope 2C53T - Configuration Save/Load
 *
 * Stores and retrieves user-configurable device settings, and — as of
 * 2026-08-13 — actually persists them across a power cycle.
 *
 * STORAGE BACKEND
 * ---------------
 * The append record log in FLASH_REGION_SETTINGS (flash_regions.h), i.e. the
 * 64 KB window at 0xF10000 of the external W25Q128JV. Nothing here ever names
 * an absolute chip address: every access goes through a region id, so the
 * region layer's read-only enforcement stands between this code and the stock
 * UI assets / `3:/System file/` factory-calibration path. A bug in this file
 * cannot reach them — see test_config_persist.c, which proves that by aiming
 * the writer at a read-only table entry and checking the chip is untouched.
 *
 * Records are appended, never rewritten in place: each save is a new record and
 * the newest CRC-valid one wins. The region layer programs the record header
 * BEFORE the payload, so a save interrupted by a power cut leaves a record of
 * known length whose CRC fails; the scanner steps over it and the previous good
 * settings are still loaded.
 *
 * DEFENCE IN DEPTH. Two independent integrity checks guard a load:
 *   1. the region layer's CRC32 over the record payload (catches a torn or
 *      bit-rotted record);
 *   2. this file's magic / version / checksum (catches a well-formed record
 *      that is not a config of this version).
 * Anything that fails either check falls back to defaults rather than loading
 * garbage into live UI state.
 *
 * ZERO-INIT INVARIANT (load-bearing). device_config_t contains compiler
 * padding. config_init_defaults() memsets the whole struct, so padding is a
 * deterministic zero; callers must derive every config from it and then mutate
 * fields, never build one on an uninitialised stack struct. If padding were
 * random, the checksum would still be self-consistent, but the append log's
 * "identical payload" elision would never fire and every save would burn a
 * record.
 */

#ifndef CONFIG_H
#define CONFIG_H

#include <stdint.h>
#include <stdbool.h>

#include "flash_regions.h"   /* flash_region_status_t */

#define CONFIG_MAGIC    0x4F534332  /* "OSC2" */

/* Bumped to 3 on 2026-08-13: v3 adds the theme/probe/bw-limit/trigger-source/
 * math/meter block below. A v2 record on a device updated in the field fails
 * the version check and the device comes up on defaults — which is the whole
 * point of having the field. */
#define CONFIG_VERSION  3

#define CONFIG_MODE_OSCILLOSCOPE  0
#define CONFIG_MODE_MULTIMETER    1
#define CONFIG_MODE_SIGNAL_GEN     2
#define CONFIG_MODE_SETTINGS       3

/* Stored encoding of display_font / display_icons (offsets 22-23). 0 is the
 * default -- Modern font, icons On -- because 0 is what every record written
 * before the fields holds and what config_init_defaults() memsets; only an
 * explicit 1 selects the Classic / Off option. Any other value applies as
 * the default (settings_store.c). Deliberately NOT font_family_id_t: the RAM
 * id keeps Classic = 0 (menu order, font_family_table). */
#define CONFIG_FONT_STORED_MODERN   0u
#define CONFIG_FONT_STORED_CLASSIC  1u
#define CONFIG_ICONS_STORED_ON      0u
#define CONFIG_ICONS_STORED_OFF     1u

/* All user-configurable settings.
 *
 * WHICH FIELDS ARE LIVE: settings_store.c captures and re-applies the scope
 * block, the theme, the math block, the meter block, the signal generator
 * block (through signal_gen.c's siggen_persist_get/set; the output on/off
 * state is never stored), auto_shutdown_mins (auto_shutdown.c) and
 * sound_enabled / display_brightness (sound_light.c) — the last four since
 * 2026-10-02. The FFT, persist-mode, language and startup-mode fields are
 * stored and round-tripped but NOT applied at boot — nothing owns them
 * through this record (the startup mode lives in MCU flash). They are listed
 * here rather than deleted so a v3 record stays forward-compatible when those
 * get wired up; do not read them back expecting them to mean anything on
 * hardware yet.
 *
 * WIRING A STORED FIELD UP (as the four above were) changes no byte of the
 * layout, so CONFIG_VERSION stays 3 and every saved record keeps loading. What
 * changes is that the value already in those records — whatever
 * config_init_defaults() put there, since nothing else ever wrote it — starts
 * to mean something on the device. The owning module must therefore treat any
 * value outside its own set as its safe state, and the default below must be
 * one the owner accepts. Growing or reordering the struct is different: the
 * size check in config_load() rejects every old record (CONFIG_LOAD_BAD_SIZE)
 * and the device boots on defaults, so a layout change must bump
 * CONFIG_VERSION and say so. */
typedef struct {
    uint32_t magic;              /* CONFIG_MAGIC for validation */
    uint16_t version;            /* CONFIG_VERSION */
    /* Oscilloscope */
    uint8_t  scope_ch1_vdiv;     /* Volts/div index (0-9) */
    uint8_t  scope_ch2_vdiv;
    uint8_t  scope_timebase;     /* Timebase index (0-20) */
    uint8_t  scope_trigger_mode; /* 0=auto, 1=normal, 2=single */
    uint8_t  scope_trigger_edge; /* 0=rising, 1=falling */
    /* Measurement badges switched OFF in Menu > Measurements (SCOPE_BADGE_*
     * bits of scope_state_t.badge_hide). Added 2026-10-02 WITHOUT a version
     * bump, deliberately: this byte sits in what was the alignment hole
     * before the int16_t below (offset 11), so the record size and every
     * other offset are unchanged — asserted in config.c. The zero-init
     * invariant above guarantees that hole was always written as 0, and 0
     * means "every badge shown", i.e. exactly what a record from before this
     * field must restore to. A v3 device updated in the field therefore keeps
     * its settings; an older image reading a newer record treats the byte as
     * padding (the checksum covers it either way). */
    uint8_t  scope_badge_hide;
    int16_t  scope_trigger_level;
    uint8_t  scope_ch1_coupling; /* 0=DC, 1=AC, 2=GND */
    uint8_t  scope_ch2_coupling;
    bool     scope_ch1_enabled;
    bool     scope_ch2_enabled;
    /* FFT */
    uint8_t  fft_window;         /* fft_window_t value */
    uint8_t  fft_avg_count;
    bool     fft_max_hold;
    /* Signal Generator */
    uint8_t  siggen_waveform;    /* low nibble: siggen_waveform_t; high nibble:
                                  * duty as a signed offset from 50 % in 10 %
                                  * steps; Sine at 50 % packs to 0, the
                                  * default (signal_gen.c pack_wave_duty) */
    /* Menu > Display > Font and > Icons (UX phase 2 round 2, 2026-10-05).
     * Added WITHOUT a version bump, like scope_badge_hide: these two bytes
     * are the old alignment hole at offsets 22-23 before the float below, so
     * the size and every other offset are unchanged (asserted in config.c).
     * The zero-init invariant means every older record carries 0 here, and
     * 0 is the DEFAULT look the owner chose (2026-10-05): Modern font, icons
     * On. So the stored encoding is NOT the RAM id: 0 = Modern / On, an
     * explicit 1 = Classic / Off (the options kept for comparison), anything
     * else applies as the default (settings_store.c). No released image ever
     * wrote these bytes, so the encoding was free to pick. */
    uint8_t  display_font;       /* CONFIG_FONT_STORED_* below              */
    uint8_t  display_icons;      /* CONFIG_ICONS_STORED_* below             */
    float    siggen_frequency;
    float    siggen_amplitude;
    float    siggen_offset;
    /* Display */
    uint8_t  display_brightness; /* percent: 25/50/75/100 (sound_light.h); any
                                  * other value reads as 100 */
    uint8_t  display_persist_mode;
    uint8_t  language;           /* 0=English */
    uint8_t  startup_mode;       /* CONFIG_MODE_* */
    /* System */
    uint8_t  auto_shutdown_mins; /* 0=Off, 5/15/30/60 (auto_shutdown.h); any
                                  * other value reads as Off, and so does any
                                  * value in a record whose display_brightness
                                  * is not a level (a pre-2026-10-02 record) */
    uint8_t  sound_enabled;      /* 0 = buzzer off, else on (sound_light.h) */
    /* v3 block */
    uint8_t  theme;              /* theme_id_t */
    uint8_t  scope_ch1_probe;    /* 0=1x, 1=10x */
    uint8_t  scope_ch2_probe;
    uint8_t  scope_ch1_bw_limit; /* 20MHz limit on/off */
    uint8_t  scope_ch2_bw_limit;
    uint8_t  scope_trigger_source; /* 0=CH1, 1=CH2 */
    uint8_t  math_enabled;
    uint8_t  math_op;
    uint8_t  meter_submode;
    uint8_t  meter_layout;
    /* Checksum */
    uint32_t checksum;           /* Sum of all bytes before this field */
} device_config_t;

/* Initialize config with defaults. Memsets first — see the zero-init
 * invariant above. */
void config_init_defaults(device_config_t *cfg);

/* Compute checksum for config validation */
uint32_t config_compute_checksum(const device_config_t *cfg);

/* Validate a config (magic, version, checksum) */
bool config_validate(const device_config_t *cfg);

/* Serialize config to a byte buffer (for saving to flash).
 * Returns number of bytes written, or 0 on failure. */
uint32_t config_serialize(const device_config_t *cfg, uint8_t *buf, uint32_t buf_size);

/* Deserialize config from a byte buffer (loaded from flash).
 * Returns false if magic, version, or checksum is invalid.
 * NOTE: on failure *cfg has already been overwritten with the rejected bytes.
 * Use config_load()/config_load_or_defaults(), which never leave a caller's
 * struct holding a rejected record. */
bool config_deserialize(device_config_t *cfg, const uint8_t *buf, uint32_t buf_size);

/* ── Write enable — OFF BY DEFAULT ───────────────────────────────────
 *
 * SETTINGS_PERSIST_WRITES gates every flash WRITE this module can make.
 * Reads (config_load, config_load_or_defaults) are never gated.
 *
 * Why it defaults to 0, as of 2026-08-13: this is the first code in the
 * project's history to write the W25Q at runtime, and it has never done so on
 * any physical unit — every result behind it is a host model of NOR behaviour.
 * Models are where this project's bugs have historically lived.
 *
 * The exposure is NOT the factory calibration. Cal is in FLASH_REGION_SYSVOL
 * (0x000000-0x1FFFFF), marked READONLY and enforced by address; every write
 * here goes to FLASH_REGION_SETTINGS at 0xF10000, ~14 MB away and a different
 * region kind. tests/test_config_persist.c aims the writer at sysvol on
 * purpose and every write is refused, with the chip byte-identical after.
 *
 * The exposure is that the region map was derived from full-chip dumps of ONE
 * unit (bench unit #1), where 0xF00000+ is blank. Whether stock's FAT12 on a
 * different unit or firmware revision claims those clusters is unverified.
 * Worst case there is losing settings or a screenshot, not calibration.
 *
 * It stayed off because the failure is asymmetric: low probability, and —
 * until a factory-cal backup exists — no recovery path if the reasoning above
 * is wrong somewhere. The flip condition was: run the supervised bench check
 * (`make guest-persist`), and change this default only once it passed.
 *
 * IT PASSED — 2026-08-20, bench unit #1. First record ever written (one
 * 56-byte record at 0xF10000, verified raw over the shell), restored and
 * pushed to the FPGA across THREE consecutive power cycles, byte-identical
 * no-op elision confirmed across each power-off flush, and `flash wtest`
 * green. The default is therefore now 1. The interlock did its job in both
 * directions, at a price: between 2026-08-13 and 2026-08-20 nobody ran the
 * commissioning step, every flush on every bench build silently refused, and
 * a bench session blamed the write path — because the store's status counted
 * this CHOSEN refusal as a write FAILURE, the exact conflation the paragraph
 * below warned against, and nothing printed writes_enabled until the
 * `settings` shell command grew the line on 2026-08-20.
 *
 * With writes disabled config_save() returns false and counts saves_disabled,
 * NOT saves_failed. A refusal we chose is not a failure we suffered, and any
 * diagnostic that conflates them is lying in the way this project keeps
 * getting burned by.
 */
#ifndef SETTINGS_PERSIST_WRITES
#define SETTINGS_PERSIST_WRITES 1
#endif

/* ── Persistence ─────────────────────────────────────────────────────
 * These require flash_regions_init()/flash_regions_bind_w25q() to have run.
 * With no backend bound they refuse (config_save returns false) rather than
 * pretending: a save that silently goes nowhere is exactly the bug this
 * replaced. */

/* Append the config as a new record. magic/version/checksum are (re)stamped
 * from the current build, so a caller cannot save a record it has mislabelled.
 * A save whose payload is byte-identical to the newest record is elided by the
 * region layer and still returns true. Returns false if the layer is not bound,
 * refused the write, or could not verify it. */
bool config_save(const device_config_t *cfg);

/* Erase every record in the settings log: the storage half of "Reset
 * settings", and the way out of the #57 wedge (a torn header at the end of the
 * log makes every later append return FLASH_REGION_ERR_NEEDS_ERASE, which
 * config_save() deliberately refuses to answer with an erase).
 *
 * This is the second, and only other, place this file erases, and like the
 * compaction it is an explicit whole-region erase of our own append region by
 * id. It is never called on a guess: only a person asking for it (the menu's
 * confirmed "Reset settings" row) gets here.
 *
 * Sectors are erased from the TOP of the region down, one at a time, not with
 * flash_region_reset() (bottom up). The log is a prefix that grows upward, so
 * a reset interrupted between sectors (power cut, watchdog) still leaves a
 * valid prefix of the old log: the next boot loads the newest record in that
 * prefix and appends after it, and running the reset again finishes the job.
 * Bottom-up leaves the inverse — blank low sectors over old CRC-valid ones —
 * which boots on defaults and resurrects a pre-reset record once the log grows
 * back into them (issue #58's mechanism). Blank sectors are skipped by the
 * region layer, so a reset of a short log costs one erase.
 *
 * The compaction in config_save() erases the same way (the same helper).
 *
 * TIME: one erase per sector the log reached (blank sectors are skipped), on
 * the calling task, with no yield — W25Q128JV tSE is 45 ms typical, 400 ms
 * max, so a one-sector log costs ~45 ms and a full 64 KB log 16 erases:
 * ~0.7 s typical, 6.4 s worst case. config_erase_progress() runs after each
 * sector so the device can keep its health check-in alive meanwhile.
 *
 * Returns FLASH_REGION_OK once every sector reads blank (resets++). Otherwise
 * the status of the erase that failed (also left in last_save_status), with the
 * sectors above it already erased and the ones below untouched.
 * FLASH_REGION_ERR_NOT_INIT with no backend bound; FLASH_REGION_ERR_READ_ONLY,
 * touching nothing, when SETTINGS_PERSIST_WRITES == 0 (the same chosen refusal
 * as config_save(); settings_factory_reset() reports it as such). */
flash_region_status_t config_erase_log(void);

/* Called after each sector of a whole-log erase (config_erase_log(), and the
 * compaction in config_save()). config.c carries a weak no-op; the device
 * overrides it (tasks/system_ctl.c: health check-in of the calling task). */
void config_erase_progress(void);

/* Load the newest valid record. Returns false — leaving *cfg BYTE-FOR-BYTE
 * untouched — when there is no storage, no record, or the record fails any
 * integrity check. Nothing partially-parsed is ever left in the caller's
 * struct; that is a tested property, not an intention. */
bool config_load(device_config_t *cfg);

typedef enum {
    CONFIG_LOAD_OK = 0,             /* a valid record was loaded              */
    CONFIG_LOAD_NO_STORAGE,         /* region layer not bound                 */
    CONFIG_LOAD_EMPTY,              /* first boot: no record in the log       */
    CONFIG_LOAD_BAD_SIZE,           /* record is not a config of this build   */
    CONFIG_LOAD_INVALID,            /* magic / version / checksum mismatch    */
    CONFIG_LOAD_IO,                 /* flash read failed                      */
} config_load_result_t;

/* Load, or fill *cfg with defaults. *cfg is always left valid, so the caller
 * has no "did it work" branch to get wrong. */
config_load_result_t config_load_or_defaults(device_config_t *cfg);

const char *config_load_result_name(config_load_result_t r);

typedef struct {
    uint32_t saves_ok;         /* including elided no-op saves */
    uint32_t saves_failed;
    uint32_t saves_disabled;   /* refused because SETTINGS_PERSIST_WRITES==0.
                                * Deliberately NOT counted as saves_failed —
                                * nothing was attempted and nothing went wrong. */
    bool     writes_enabled;   /* mirrors SETTINGS_PERSIST_WRITES, so a reader
                                * of these stats never has to guess which build
                                * produced them. */
    uint32_t compactions;      /* log full -> region reset -> re-append */
    uint32_t resets;           /* config_erase_log() completed ("Reset settings") */
    uint32_t loads_ok;
    uint32_t loads_defaulted;
    int32_t  last_save_status; /* flash_region_status_t of the last append */
    int32_t  last_load_status;
} config_persist_stats_t;

const config_persist_stats_t *config_persist_stats(void);
void config_persist_stats_reset(void);

/* ── Autosave policy ─────────────────────────────────────────────────
 * Pure timing policy, no I/O, so it can be tested without a flash model.
 * A settings change marks the state dirty; the write happens only once the
 * change has settled for settle_ms. Deliberately wrap-safe: FreeRTOS tick
 * counts roll over and a naive `now > marked + settle` compare would stall a
 * save for 49 days at the wrap. */
typedef struct {
    bool     pending;
    uint32_t marked_ms;
    uint32_t settle_ms;
} config_autosave_t;

void config_autosave_init(config_autosave_t *a, uint32_t settle_ms);
void config_autosave_mark(config_autosave_t *a, uint32_t now_ms);
bool config_autosave_due(const config_autosave_t *a, uint32_t now_ms);
void config_autosave_done(config_autosave_t *a);

#endif /* CONFIG_H */
