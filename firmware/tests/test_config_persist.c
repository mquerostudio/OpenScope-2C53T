/*
 * Host tests for settings persistence — src/util/config.c (the record format
 * and the flash access) and src/util/settings_store.c (capture/apply, dirty
 * tracking, write policy).
 *
 * Build (from firmware/):
 *   gcc -std=c11 -Wall -Wextra -Werror -O1 -o build/test_config_persist \
 *       tests/test_config_persist.c src/util/config.c src/util/settings_store.c \
 *       src/drivers/flash_regions.c src/ui/theme.c src/ui/scope_state.c \
 *       -Isrc/util -Isrc/drivers -Isrc/ui -Isrc/dsp
 * Run:
 *   ./build/test_config_persist
 * Or:  make test-config-persist
 *
 * WHY IT LOOKS LIKE test_flash_regions.c
 * --------------------------------------
 * Same reason, same harness: the backend below is a NOR flash model with real
 * semantics (erase sets 0xFF, program can only clear bits, a page program
 * cannot cross a 256 B page) and it counts every erase and program. So a
 * negative result is asserted as ZERO erases, ZERO programs and a
 * byte-identical chip image — not merely as a return code. Code that returned
 * the right error while still writing would fail here.
 *
 * THE ONE THAT MATTERS MOST is test_writer_cannot_reach_a_readonly_region: the
 * chip holds irreplaceable factory calibration, and the whole point of routing
 * settings through the region layer is that a bug in THIS code cannot reach it.
 * That test aims the settings writer straight at a read-only region and checks
 * the bytes are still there afterwards.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "config.h"
#include "settings_store.h"
#include "flash_regions.h"
#include "scope_cal.h"
#include "scope_timebase.h"
#include "theme.h"
#include "scope_state.h"
#include "math_channel.h"
#include "ui.h"        /* METER_SUBMODE_COUNT / METER_LAYOUT_* and the globals */
#include "font.h"      /* font_family_get/set (Menu > Display > Font)  */
#include "icons.h"     /* icons_enabled (Menu > Display > Icons)       */

/* ═══════════════════════════════════════════════════════════════════
 * Globals that live in main.c on the device. settings_store.c reads and
 * writes exactly these four; anything else it touched would fail to link,
 * which is itself a useful constraint on what counts as a "setting".
 * ═══════════════════════════════════════════════════════════════════ */

volatile bool     math_enabled  = false;
volatile uint8_t  math_op       = 0;
volatile uint8_t  meter_submode = 0;
volatile uint8_t  meter_layout  = 0;

/* ═══════════════════════════════════════════════════════════════════
 * Test harness
 * ═══════════════════════════════════════════════════════════════════ */

static int tests_run = 0;
static int tests_failed = 0;
static int current_failed = 0;

#define CHECK(cond, ...) do {                                   \
    if (!(cond)) {                                              \
        printf("  FAIL (line %d): ", __LINE__);                 \
        printf(__VA_ARGS__);                                    \
        printf("\n");                                           \
        current_failed++;                                       \
    }                                                           \
} while (0)

#define CHECK_LOAD(expr, expect) do {                           \
    config_load_result_t r_ = (expr);                           \
    if (r_ != (expect)) {                                       \
        printf("  FAIL (line %d): %s -> \"%s\", expected \"%s\"\n", \
               __LINE__, #expr, config_load_result_name(r_),    \
               config_load_result_name(expect));                \
        current_failed++;                                       \
    }                                                           \
} while (0)

typedef void (*test_fn)(void);

static void run(const char *name, test_fn fn)
{
    current_failed = 0;
    tests_run++;
    fn();
    if (current_failed) {
        tests_failed++;
        printf("FAIL  %s\n", name);
    } else {
        printf("ok    %s\n", name);
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * NOR flash model (same semantics as tests/test_flash_regions.c)
 * ═══════════════════════════════════════════════════════════════════ */

#define MODEL_SIZE  FLASH_REGION_CHIP_SIZE

typedef struct {
    uint8_t *mem;
    uint32_t erases;
    uint32_t programs;
    uint32_t reads;
    uint32_t touched_lo;
    uint32_t touched_hi;
} nor_model_t;

static nor_model_t model;

static void model_alloc(void)
{
    if (model.mem == NULL) {
        model.mem = malloc(MODEL_SIZE);
        if (model.mem == NULL) {
            printf("FATAL: cannot allocate %u byte flash model\n", (unsigned)MODEL_SIZE);
            exit(2);
        }
        memset(model.mem, 0xFF, MODEL_SIZE);
    }
}

static void model_counters_reset(void)
{
    model.erases = model.programs = model.reads = 0;
    model.touched_lo = UINT32_MAX;
    model.touched_hi = 0;
}

/* Wipe the chip: a factory-fresh part. */
static void model_blank(void)
{
    model_alloc();
    memset(model.mem, 0xFF, MODEL_SIZE);
    model_counters_reset();
}

static void model_touch(uint32_t addr, uint32_t len)
{
    if (addr < model.touched_lo) model.touched_lo = addr;
    if (addr + len > model.touched_hi) model.touched_hi = addr + len;
}

static int model_read(void *ctx, uint32_t addr, void *buf, uint32_t len)
{
    (void)ctx;
    if (addr >= MODEL_SIZE || len > MODEL_SIZE - addr) {
        printf("  MODEL VIOLATION: read out of range 0x%X+%u\n", addr, len);
        exit(3);
    }
    model.reads++;
    memcpy(buf, model.mem + addr, len);
    return 0;
}

static int model_erase(void *ctx, uint32_t addr)
{
    (void)ctx;
    if (addr % FLASH_REGION_SECTOR_SIZE || addr >= MODEL_SIZE) {
        printf("  MODEL VIOLATION: bad erase 0x%X\n", addr);
        exit(3);
    }
    model.erases++;
    model_touch(addr, FLASH_REGION_SECTOR_SIZE);
    memset(model.mem + addr, 0xFF, FLASH_REGION_SECTOR_SIZE);
    return 0;
}

static int model_program(void *ctx, uint32_t addr, const void *data, uint32_t len)
{
    (void)ctx;
    const uint8_t *src = data;
    if (addr >= MODEL_SIZE || len > MODEL_SIZE - addr) {
        printf("  MODEL VIOLATION: program out of range 0x%X+%u\n", addr, len);
        exit(3);
    }
    if (len > FLASH_REGION_PAGE_SIZE ||
        (addr / FLASH_REGION_PAGE_SIZE) != ((addr + len - 1) / FLASH_REGION_PAGE_SIZE)) {
        printf("  MODEL VIOLATION: program crosses a page boundary 0x%X+%u\n", addr, len);
        exit(3);
    }
    model.programs++;
    model_touch(addr, len);
    for (uint32_t i = 0; i < len; i++) {
        model.mem[addr + i] &= src[i];      /* NOR: bits only go 1 -> 0 */
    }
    return 0;
}

static const flash_region_backend_t model_backend = {
    .read = model_read, .erase_sector = model_erase, .program = model_program, .ctx = NULL,
};

/* The device binding, replaced for the host build. settings_store_init() calls
 * this; on hardware it binds the flash_fs raw SPI2 primitives. */
flash_region_status_t flash_regions_bind_w25q(void)
{
    return flash_regions_init(&model_backend);
}

static uint8_t *snapshot(void)
{
    uint8_t *s = malloc(MODEL_SIZE);
    if (!s) { printf("FATAL: snapshot alloc\n"); exit(2); }
    memcpy(s, model.mem, MODEL_SIZE);
    return s;
}

static bool unchanged_since(const uint8_t *snap)
{
    return memcmp(snap, model.mem, MODEL_SIZE) == 0;
}

/* Plausible irreplaceable content everywhere the region table calls read-only,
 * so a stray write or erase shows up as data loss rather than as a change to
 * blank flash. (0x007000 is the start of stock volume "3:"'s data region; an
 * earlier comment here named `3:/System file/cal_ch1.bin`, an invented filename
 * that exists in no dump — the fill is what matters, not the label.) */
static void fill_readonly_regions(void)
{
    for (uint32_t i = 0; i < FLASH_REGION_COUNT; i++) {
        const flash_region_t *r = &flash_region_table[i];
        if (r->kind == FLASH_REGION_KIND_READONLY) {
            memset(model.mem + r->start, 0x5A, r->length);
        }
    }
}

static bool readonly_regions_intact(const uint8_t *snap)
{
    for (uint32_t i = 0; i < FLASH_REGION_COUNT; i++) {
        const flash_region_t *r = &flash_region_table[i];
        if (r->kind != FLASH_REGION_KIND_READONLY) continue;
        if (memcmp(snap + r->start, model.mem + r->start, r->length) != 0) {
            return false;
        }
    }
    return true;
}

/* A hostile table: the real geometry with the one region the settings writer
 * targets swapped for a read-only stand-in.
 *
 * Derived from flash_region_table[] rather than written out by hand. The
 * hand-written version indexed four entries by designated initializer and
 * passed a literal count of 4, so inserting a region mid-enum left a zeroed
 * hole at the inserted id and made the array longer than the count claimed:
 * the structural self-check then refused the table, and two tests that have
 * nothing to do with the new region failed for a reason neither of them is
 * about. FLASH_REGION_FWCACHE did exactly that. Copying the real table keeps
 * these fixtures honest whatever the enum grows next. */
static const flash_region_t *hostile_settings_readonly(void)
{
    static flash_region_t hostile[FLASH_REGION_COUNT];
    memcpy(hostile, flash_region_table, sizeof hostile);
    hostile[FLASH_REGION_SETTINGS].name = "factory";
    hostile[FLASH_REGION_SETTINGS].kind = FLASH_REGION_KIND_READONLY;
    return hostile;
}

/* A factory-fresh device with the region layer bound. */
static void fresh_device(void)
{
    model_blank();
    fill_readonly_regions();
    model_counters_reset();
    config_persist_stats_reset();
    flash_regions_stats_reset();
    if (flash_regions_bind_w25q() != FLASH_REGION_OK) {
        printf("FATAL: could not bind the region layer\n");
        exit(2);
    }
}

/* Simulate a power cycle: flash contents survive, all RAM state does not. */
static void power_cycle(void)
{
    model_counters_reset();
    theme_init(THEME_DARK_BLUE);
    scope_state_init(scope_state_get());
    math_enabled = false;
    math_op = 0;
    meter_submode = 0;
    meter_layout = 0;
    if (flash_regions_bind_w25q() != FLASH_REGION_OK) {
        printf("FATAL: rebind failed\n");
        exit(2);
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Record forgery — the tests have to be able to write records the code
 * under test would never produce (torn, wrong version, wrong size).
 * crc32 is re-implemented here rather than shared: an independent copy of
 * the spec means a mismatch shows up as a test failure instead of both
 * sides being wrong together.
 * ═══════════════════════════════════════════════════════════════════ */

#define REC_MAGIC     0xA5C3u
#define REC_HDR_SIZE  8u

static uint32_t crc32_of(const uint8_t *data, uint32_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < len; i++) {
        crc ^= data[i];
        for (int b = 0; b < 8; b++) {
            crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
        }
    }
    return ~crc;
}

static uint32_t settings_start(void)
{
    return flash_region_table[FLASH_REGION_SETTINGS].start;
}

/* Place a record directly into the model, bypassing the layer. Returns the
 * offset of the next record slot. */
static uint32_t forge_record(uint32_t offset, const void *payload, uint16_t len, uint32_t crc)
{
    uint32_t addr = settings_start() + offset;
    uint8_t hdr[REC_HDR_SIZE] = {
        (uint8_t)(REC_MAGIC & 0xFF), (uint8_t)(REC_MAGIC >> 8),
        (uint8_t)(len & 0xFF), (uint8_t)(len >> 8),
        (uint8_t)(crc & 0xFF), (uint8_t)((crc >> 8) & 0xFF),
        (uint8_t)((crc >> 16) & 0xFF), (uint8_t)((crc >> 24) & 0xFF),
    };
    memcpy(model.mem + addr, hdr, REC_HDR_SIZE);
    memcpy(model.mem + addr + REC_HDR_SIZE, payload, len);
    return offset + REC_HDR_SIZE + ((len + 3u) & ~3u);
}

/* ═══════════════════════════════════════════════════════════════════
 * 1. First boot, round trip, newest-wins
 * ═══════════════════════════════════════════════════════════════════ */

static void test_first_boot_on_blank_flash_yields_defaults(void)
{
    fresh_device();
    uint8_t *snap = snapshot();

    device_config_t cfg;
    memset(&cfg, 0xAB, sizeof cfg);              /* poison: must be overwritten */
    CHECK_LOAD(config_load_or_defaults(&cfg), CONFIG_LOAD_EMPTY);

    device_config_t defaults;
    config_init_defaults(&defaults);
    CHECK(memcmp(&cfg, &defaults, sizeof cfg) == 0, "first boot did not produce defaults");
    CHECK(config_validate(&cfg), "defaults must validate");

    /* A load is a read. It must never write, and in particular must never
     * "initialise" the log by writing a default record. */
    CHECK(model.programs == 0 && model.erases == 0,
          "loading on a blank device wrote to flash (%u programs, %u erases)",
          model.programs, model.erases);
    CHECK(unchanged_since(snap), "loading modified the chip");
    free(snap);
}

static void test_save_then_power_cycle_round_trips(void)
{
    fresh_device();

    device_config_t saved;
    config_init_defaults(&saved);
    saved.scope_ch1_vdiv = 7;
    saved.scope_timebase = 4;
    saved.theme = 2;
    saved.meter_submode = 5;
    saved.scope_trigger_level = -31;
    CHECK(config_save(&saved), "save failed");

    power_cycle();

    device_config_t loaded;
    memset(&loaded, 0x00, sizeof loaded);
    CHECK_LOAD(config_load_or_defaults(&loaded), CONFIG_LOAD_OK);
    CHECK(loaded.scope_ch1_vdiv == 7, "vdiv lost: %u", loaded.scope_ch1_vdiv);
    CHECK(loaded.scope_timebase == 4, "timebase lost");
    CHECK(loaded.theme == 2, "theme lost");
    CHECK(loaded.meter_submode == 5, "meter submode lost");
    CHECK(loaded.scope_trigger_level == -31, "trigger level lost");
    CHECK(config_validate(&loaded), "loaded config must validate");
    CHECK(model.erases == 0, "a plain save/load erased a sector");
}

static void test_newest_record_wins(void)
{
    fresh_device();
    device_config_t cfg;
    config_init_defaults(&cfg);

    for (uint8_t i = 1; i <= 5; i++) {
        cfg.scope_ch1_vdiv = i;
        CHECK(config_save(&cfg), "save %u failed", i);
    }

    power_cycle();
    device_config_t loaded;
    CHECK_LOAD(config_load_or_defaults(&loaded), CONFIG_LOAD_OK);
    CHECK(loaded.scope_ch1_vdiv == 5, "expected the newest record, got vdiv %u",
          loaded.scope_ch1_vdiv);
}

static void test_saving_the_same_settings_twice_is_free(void)
{
    fresh_device();
    device_config_t cfg;
    config_init_defaults(&cfg);
    CHECK(config_save(&cfg), "first save failed");

    uint32_t programs = model.programs;
    for (int i = 0; i < 20; i++) {
        CHECK(config_save(&cfg), "repeat save %d failed", i);
    }
    CHECK(model.programs == programs, "unchanged saves programmed flash (%u -> %u)",
          programs, model.programs);
    CHECK(model.erases == 0, "unchanged saves erased flash");
    CHECK(config_persist_stats()->saves_ok == 21, "elided saves must still count as ok");
}

/* ═══════════════════════════════════════════════════════════════════
 * 2. Damage: torn, corrupt, foreign
 * ═══════════════════════════════════════════════════════════════════ */

static void test_torn_record_falls_back_to_the_previous_one(void)
{
    fresh_device();

    device_config_t good;
    config_init_defaults(&good);
    good.scope_ch1_vdiv = 6;
    CHECK(config_save(&good), "first save failed");

    device_config_t newer = good;
    newer.scope_ch1_vdiv = 9;
    CHECK(config_save(&newer), "second save failed");

    /* Tear the newest record the way a power cut mid-program does: header
     * already programmed, payload only partly written (bits cleared). */
    uint32_t second_off = REC_HDR_SIZE + ((sizeof(device_config_t) + 3u) & ~3u);
    model.mem[settings_start() + second_off + REC_HDR_SIZE + 4] = 0x00;

    power_cycle();
    device_config_t loaded;
    CHECK_LOAD(config_load_or_defaults(&loaded), CONFIG_LOAD_OK);
    CHECK(loaded.scope_ch1_vdiv == 6,
          "a torn newest record must fall back to the previous good one, got %u",
          loaded.scope_ch1_vdiv);

    /* And the log survives: a later save lands after the damaged record and
     * becomes the newest. */
    device_config_t next = good;
    next.scope_ch1_vdiv = 2;
    CHECK(config_save(&next), "save after a torn record failed");
    power_cycle();
    CHECK_LOAD(config_load_or_defaults(&loaded), CONFIG_LOAD_OK);
    CHECK(loaded.scope_ch1_vdiv == 2, "save after a torn record did not become newest");
}

static void test_corrupt_checksum_falls_back_to_defaults(void)
{
    fresh_device();

    /* A record that is perfectly well-formed as far as the region layer is
     * concerned — correct CRC32 over the payload — but whose config checksum
     * does not match its contents. Only config_validate() can catch this, so
     * this is the test that the second integrity check is real. */
    device_config_t cfg;
    config_init_defaults(&cfg);
    cfg.scope_ch1_vdiv = 9;                  /* mutate AFTER checksumming */
    uint8_t payload[sizeof cfg];
    memcpy(payload, &cfg, sizeof payload);
    forge_record(0, payload, (uint16_t)sizeof payload, crc32_of(payload, sizeof payload));

    device_config_t loaded;
    CHECK_LOAD(config_load_or_defaults(&loaded), CONFIG_LOAD_INVALID);

    device_config_t defaults;
    config_init_defaults(&defaults);
    CHECK(memcmp(&loaded, &defaults, sizeof loaded) == 0,
          "a bad-checksum record must leave defaults, not partial data");
    CHECK(loaded.scope_ch1_vdiv != 9, "the rejected record's value leaked into the config");
}

/* config_load() (as opposed to config_load_or_defaults()) promises the
 * caller's struct is untouched on failure. Without that, a rejected record is
 * memcpy'd in first and only then found to be bad — so a caller who ignores
 * the return value ends up running on a record the code just rejected. */
static void test_a_rejected_record_never_lands_in_the_callers_struct(void)
{
    fresh_device();

    device_config_t cfg;
    config_init_defaults(&cfg);
    cfg.scope_ch1_vdiv = 9;
    cfg.meter_submode  = 6;                  /* mutate AFTER checksumming */
    uint8_t payload[sizeof cfg];
    memcpy(payload, &cfg, sizeof payload);
    forge_record(0, payload, (uint16_t)sizeof payload, crc32_of(payload, sizeof payload));

    device_config_t target;
    memset(&target, 0xAB, sizeof target);
    device_config_t before = target;

    CHECK(!config_load(&target), "a bad-checksum record must not load");
    CHECK(memcmp(&target, &before, sizeof target) == 0,
          "the rejected record was written into the caller's struct anyway");
}

static void test_version_mismatch_falls_back_to_defaults(void)
{
    fresh_device();

    /* A fully valid record from a different firmware version: right magic,
     * right size, correct config checksum, correct CRC32. Only the version
     * differs. This is the field-upgrade case. */
    device_config_t cfg;
    config_init_defaults(&cfg);
    cfg.scope_ch1_vdiv = 8;
    cfg.version = 99;
    cfg.checksum = config_compute_checksum(&cfg);
    CHECK(!config_validate(&cfg), "a version-99 config must not validate");

    uint8_t payload[sizeof cfg];
    memcpy(payload, &cfg, sizeof payload);
    forge_record(0, payload, (uint16_t)sizeof payload, crc32_of(payload, sizeof payload));

    device_config_t loaded;
    CHECK_LOAD(config_load_or_defaults(&loaded), CONFIG_LOAD_INVALID);
    CHECK(loaded.version == CONFIG_VERSION, "defaults must carry the current version");
    CHECK(loaded.scope_ch1_vdiv == 3, "foreign record's value survived into defaults");
}

static void test_wrong_size_record_falls_back_to_defaults(void)
{
    fresh_device();

    /* A record from a build whose struct was smaller. If this were memcpy'd in,
     * the tail of the config would be uninitialised stack. */
    uint8_t payload[16];
    memset(payload, 0x11, sizeof payload);
    forge_record(0, payload, (uint16_t)sizeof payload, crc32_of(payload, sizeof payload));

    device_config_t loaded;
    memset(&loaded, 0x00, sizeof loaded);
    CHECK_LOAD(config_load_or_defaults(&loaded), CONFIG_LOAD_BAD_SIZE);
    CHECK(config_validate(&loaded), "must be left holding valid defaults");

    /* And one that is too big for the caller's buffer — the region layer
     * reports BOUNDS rather than truncating. */
    fresh_device();
    uint8_t big[sizeof(device_config_t) + 64];
    memset(big, 0x22, sizeof big);
    forge_record(0, big, (uint16_t)sizeof big, crc32_of(big, sizeof big));
    CHECK_LOAD(config_load_or_defaults(&loaded), CONFIG_LOAD_BAD_SIZE);
    CHECK(config_validate(&loaded), "oversized record must still leave valid defaults");
}

static void test_completely_corrupt_log_falls_back_to_defaults(void)
{
    fresh_device();
    device_config_t cfg;
    config_init_defaults(&cfg);
    CHECK(config_save(&cfg), "save failed");

    /* Clear bits all over the record: header magic intact is not required —
     * this is the "the log is rubble" case. */
    memset(model.mem + settings_start(), 0x00, 512);

    device_config_t loaded;
    config_load_result_t r = config_load_or_defaults(&loaded);
    CHECK(r != CONFIG_LOAD_OK, "a destroyed log must not load");
    CHECK(config_validate(&loaded), "a destroyed log must still leave valid defaults");
}

/* ═══════════════════════════════════════════════════════════════════
 * 3. Containment — the reason this goes through the region layer
 * ═══════════════════════════════════════════════════════════════════ */

/* Aim the settings writer at a read-only region and check the bytes survive.
 * This is the "a bug in your code cannot reach a read-only region" test: the
 * table entry the writer uses is swapped for a read-only one, which is the
 * strongest form of the mistake — the code asks to write to protected flash
 * and the layer is the only thing standing in the way. */
static void test_writer_cannot_reach_a_readonly_region(void)
{
    /* A table where the id config.c writes to (FLASH_REGION_SETTINGS) is
     * READ-ONLY and holds "factory calibration". */
    model_blank();
    /* irreplaceable content in a read-only region */
    memset(model.mem + settings_start(), 0x5A, 301);
    config_persist_stats_reset();
    model_counters_reset();
    CHECK(flash_regions_init_table(&model_backend, hostile_settings_readonly(),
                                   FLASH_REGION_COUNT) == FLASH_REGION_OK,
          "hostile table should be structurally valid");
    uint8_t *snap = snapshot();

    device_config_t cfg;
    config_init_defaults(&cfg);
    for (int i = 0; i < 5; i++) {
        cfg.scope_ch1_vdiv = (uint8_t)i;
        CHECK(!config_save(&cfg), "a save into a read-only region must fail");
    }

    CHECK(model.programs == 0, "%u programs reached read-only flash", model.programs);
    CHECK(model.erases == 0, "%u erases reached read-only flash", model.erases);
    CHECK(unchanged_since(snap), "read-only flash content changed");
    CHECK(model.mem[settings_start()] == 0x5A &&
          model.mem[settings_start() + 300] == 0x5A,
          "the stand-in factory calibration was damaged");
    CHECK(config_persist_stats()->saves_failed == 5, "refusals not counted");
    CHECK(config_persist_stats()->last_save_status == (int32_t)FLASH_REGION_ERR_READ_ONLY,
          "expected a READ_ONLY status, got %d",
          (int)config_persist_stats()->last_save_status);

    /* Loading is refused too, but as "no storage" — a read-only region cannot
     * be an append log — and the caller is still left holding valid defaults
     * rather than nothing. */
    device_config_t loaded;
    CHECK_LOAD(config_load_or_defaults(&loaded), CONFIG_LOAD_NO_STORAGE);
    CHECK(config_validate(&loaded), "must still be left with valid defaults");
    free(snap);

    fresh_device();      /* restore the shipped table for later tests */
}

static void test_normal_operation_never_leaves_the_settings_region(void)
{
    fresh_device();
    uint8_t *snap = snapshot();

    const flash_region_t *set = flash_region_get(FLASH_REGION_SETTINGS);
    device_config_t cfg;
    config_init_defaults(&cfg);

    /* Enough saves to fill the log several times over, so compaction (the one
     * erase path this code has) runs repeatedly. */
    const uint32_t per_record = REC_HDR_SIZE + ((sizeof(device_config_t) + 3u) & ~3u);
    const uint32_t capacity = set->length / per_record;
    for (uint32_t i = 0; i < capacity * 3u; i++) {
        cfg.scope_ch1_vdiv = (uint8_t)(i % 10u);
        cfg.scope_timebase = (uint8_t)(i % 20u);
        CHECK(config_save(&cfg), "save %u failed", i);
        if (current_failed) break;
    }

    CHECK(config_persist_stats()->compactions >= 2, "expected repeated compaction, saw %u",
          config_persist_stats()->compactions);
    CHECK(model.touched_lo >= set->start, "touched 0x%X, below the settings region",
          model.touched_lo);
    CHECK(model.touched_hi <= set->start + set->length,
          "touched 0x%X, past the end of the settings region", model.touched_hi);
    CHECK(readonly_regions_intact(snap), "a read-only region changed during normal saves");

    /* Nothing outside the settings region moved at all. */
    CHECK(memcmp(snap, model.mem, set->start) == 0, "flash below the settings region changed");
    CHECK(memcmp(snap + set->start + set->length,
                 model.mem + set->start + set->length,
                 MODEL_SIZE - (set->start + set->length)) == 0,
          "flash above the settings region changed");
    free(snap);

    /* The value written last is still the one that loads, across compaction. */
    power_cycle();
    device_config_t loaded;
    CHECK_LOAD(config_load_or_defaults(&loaded), CONFIG_LOAD_OK);
    CHECK(loaded.scope_ch1_vdiv == cfg.scope_ch1_vdiv, "post-compaction value is wrong");
}

static void test_no_storage_bound_refuses_rather_than_pretending(void)
{
    model_blank();
    fill_readonly_regions();
    config_persist_stats_reset();
    model_counters_reset();

    /* A malformed table leaves the layer dead. That is the same state as
     * "never bound", and it is exactly when the old stub would have claimed
     * success and lost the data. */
    static const flash_region_t broken[] = {
        { "a", 0x000000u, 0x002000u, FLASH_REGION_KIND_RW },
        { "b", 0x001000u, 0x002000u, FLASH_REGION_KIND_RW },   /* overlaps */
    };
    CHECK(flash_regions_init_table(&model_backend, broken, 2) == FLASH_REGION_ERR_TABLE,
          "overlapping table should be rejected");
    CHECK(!flash_regions_ready(), "layer must not be ready");
    uint8_t *snap = snapshot();

    device_config_t cfg;
    config_init_defaults(&cfg);
    CHECK(!config_save(&cfg), "save with no storage must return false");

    device_config_t loaded;
    memset(&loaded, 0x77, sizeof loaded);
    CHECK_LOAD(config_load_or_defaults(&loaded), CONFIG_LOAD_NO_STORAGE);
    CHECK(config_validate(&loaded), "must still be left with valid defaults");
    CHECK(model.programs == 0 && model.erases == 0, "a dead layer touched flash");
    CHECK(unchanged_since(snap), "a dead layer changed flash");
    free(snap);

    fresh_device();
}

/* ═══════════════════════════════════════════════════════════════════
 * 4. Autosave policy (pure timing, no flash)
 * ═══════════════════════════════════════════════════════════════════ */

static void test_autosave_settle_window(void)
{
    config_autosave_t a;
    config_autosave_init(&a, 2000);
    CHECK(!config_autosave_due(&a, 10000), "nothing pending must never be due");

    config_autosave_mark(&a, 10000);
    CHECK(!config_autosave_due(&a, 10000), "due immediately — the window does nothing");
    CHECK(!config_autosave_due(&a, 11999), "due 1 ms early");
    CHECK(config_autosave_due(&a, 12000), "not due at exactly the settle time");
    CHECK(config_autosave_due(&a, 99999), "not due long after");

    /* A second change restarts the window: a burst collapses to one write. */
    config_autosave_mark(&a, 11000);
    CHECK(!config_autosave_due(&a, 12000), "re-marking did not push the deadline out");
    CHECK(config_autosave_due(&a, 13000), "not due after the restarted window");

    config_autosave_done(&a);
    CHECK(!config_autosave_due(&a, 99999), "done() did not clear pending");
}

static void test_autosave_survives_tick_wrap(void)
{
    /* The FreeRTOS tick wraps every ~49 days at 1 kHz. A naive
     * `now >= marked + settle` compare stalls the save until the counter
     * catches up again. */
    config_autosave_t a;
    config_autosave_init(&a, 2000);
    config_autosave_mark(&a, 0xFFFFFF00u);           /* 256 ms before the wrap */
    CHECK(!config_autosave_due(&a, 0xFFFFFFF0u), "due too early across the wrap");
    CHECK(!config_autosave_due(&a, 0x000006C0u), "due at 1984 ms elapsed, before the window");
    CHECK(config_autosave_due(&a, 0x00000800u), "not due at 2304 ms elapsed, past the wrap");
}

/* ═══════════════════════════════════════════════════════════════════
 * 5. settings_store: capture / apply / write policy
 * ═══════════════════════════════════════════════════════════════════ */

static void test_live_settings_survive_a_power_cycle(void)
{
    fresh_device();
    power_cycle();
    settings_store_init();

    /* The user changes things. */
    scope_state_t *ss = scope_state_get();
    ss->ch1.vdiv_idx = 8;
    ss->ch2.coupling = COUPLING_AC;
    ss->timebase_idx = 15;
    ss->trigger.mode = TRIG_NORMAL;
    ss->trigger.level = -20;
    theme_set(THEME_NIGHT_RED);
    meter_layout = METER_LAYOUT_STATS;

    /* Button press: notices the change, but the window has not elapsed. */
    settings_store_note_change(1000);
    CHECK(!settings_store_service(1000), "wrote before the settle window elapsed");
    CHECK(model.programs == 0, "wrote to flash before settling");

    /* Next press, after the window. Pressing an unrelated button must NOT
     * push the deadline out again — only a new change does that. */
    uint32_t writes0 = settings_store_get_status()->writes;
    settings_store_note_change(4000);
    CHECK(settings_store_service(4000), "did not write after the settle window");
    CHECK(settings_store_get_status()->writes == writes0 + 1, "write not counted");

    power_cycle();
    settings_store_init();

    ss = scope_state_get();
    CHECK(ss->ch1.vdiv_idx == 8, "vdiv not restored (%u)", ss->ch1.vdiv_idx);
    CHECK(ss->ch2.coupling == COUPLING_AC, "coupling not restored");
    CHECK(ss->timebase_idx == 15, "timebase not restored");
    CHECK(ss->trigger.mode == TRIG_NORMAL, "trigger mode not restored");
    CHECK(ss->trigger.level == -20, "trigger level not restored");
    CHECK(theme_get_id() == THEME_NIGHT_RED, "theme not restored");
    CHECK(meter_layout == METER_LAYOUT_STATS, "meter layout not restored");
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK,
          "expected a loaded record, got \"%s\"",
          config_load_result_name(settings_store_get_status()->load_result));
}

static void test_presses_that_change_nothing_never_write(void)
{
    fresh_device();
    power_cycle();
    settings_store_init();

    uint32_t programs = model.programs;
    uint32_t writes0  = settings_store_get_status()->writes;   /* status is cumulative */
    for (uint32_t t = 0; t < 100; t++) {
        settings_store_note_change(t * 1000u);
        (void)settings_store_service(t * 1000u);
    }
    CHECK(model.programs == programs, "idle presses wrote to flash (%u -> %u)",
          programs, model.programs);
    CHECK(model.erases == 0, "idle presses erased flash");
    CHECK(settings_store_get_status()->writes == writes0, "idle presses counted as writes");
}

static void test_a_change_undone_before_settling_costs_nothing(void)
{
    fresh_device();
    power_cycle();
    settings_store_init();
    uint32_t programs = model.programs;

    scope_state_t *ss = scope_state_get();
    uint8_t original = ss->ch1.vdiv_idx;

    ss->ch1.vdiv_idx = (uint8_t)(original + 1u);
    settings_store_note_change(1000);

    ss->ch1.vdiv_idx = original;              /* user changed their mind */
    settings_store_note_change(1500);

    CHECK(!settings_store_service(9000), "an undone change was still written");
    CHECK(!settings_store_flush(9000), "an undone change was still flushed");
    CHECK(model.programs == programs, "an undone change wrote to flash");
}

static void test_flush_ignores_the_settle_window(void)
{
    fresh_device();
    power_cycle();
    settings_store_init();

    scope_state_t *ss = scope_state_get();
    ss->timebase_idx = 3;

    /* This is the power-off / mode-change path: the change is 1 ms old and
     * must still reach flash. */
    CHECK(settings_store_flush(1), "flush did not write a fresh change");

    power_cycle();
    settings_store_init();
    CHECK(scope_state_get()->timebase_idx == 3, "flushed value did not survive");
}

static void test_corrupt_record_cannot_produce_an_out_of_range_index(void)
{
    fresh_device();
    power_cycle();

    /* A record that passes CRC32 and passes the config checksum, but whose
     * indices are nonsense — an older layout, or a bit flip the byte-sum
     * checksum happens not to catch. Applying it unclamped would index
     * vdiv_table[200] and theme[99]. */
    device_config_t cfg;
    config_init_defaults(&cfg);
    cfg.scope_ch1_vdiv      = 200;
    cfg.scope_ch2_vdiv      = 255;
    cfg.scope_timebase      = 99;
    cfg.scope_trigger_mode  = 77;
    cfg.scope_trigger_edge  = 5;
    cfg.scope_trigger_source = 9;
    cfg.scope_ch1_coupling  = 40;
    cfg.scope_ch1_probe     = 6;
    cfg.theme               = 99;
    cfg.math_op             = 88;
    cfg.meter_submode       = 200;
    cfg.meter_layout        = 60;
    cfg.scope_trigger_level = 30000;
    cfg.checksum = config_compute_checksum(&cfg);
    CHECK(config_validate(&cfg), "the forged record must be internally valid");

    uint8_t payload[sizeof cfg];
    memcpy(payload, &cfg, sizeof payload);
    forge_record(0, payload, (uint16_t)sizeof payload, crc32_of(payload, sizeof payload));

    settings_store_init();
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK,
          "the record should load — it is valid, just insane");

    const scope_state_t *ss = scope_state_get();
    CHECK(ss->ch1.vdiv_idx < VDIV_COUNT, "ch1 vdiv index %u out of range", ss->ch1.vdiv_idx);
    CHECK(ss->ch2.vdiv_idx < VDIV_COUNT, "ch2 vdiv index %u out of range", ss->ch2.vdiv_idx);
    CHECK(ss->timebase_idx < TIMEBASE_COUNT, "timebase index %u out of range", ss->timebase_idx);
    CHECK(ss->trigger.mode < TRIG_COUNT, "trigger mode out of range");
    CHECK(ss->trigger.edge < TRIG_EDGE_COUNT, "trigger edge out of range");
    CHECK(ss->trigger.source < TRIG_SRC_COUNT, "trigger source out of range");
    CHECK(ss->ch1.coupling < COUPLING_COUNT, "coupling out of range");
    CHECK(ss->ch1.probe < PROBE_COUNT, "probe out of range");
    CHECK(theme_get_id() < THEME_COUNT, "theme id out of range");
    CHECK(math_op < MATH_COUNT, "math op out of range");
    CHECK(meter_submode < METER_SUBMODE_COUNT, "meter submode out of range");
    CHECK(meter_layout < METER_LAYOUT_COUNT, "meter layout out of range");
    CHECK(ss->trigger.level <= 103 && ss->trigger.level >= -103,
          "trigger level %d not clamped", ss->trigger.level);

    /*
     * A restored index is usable by whatever consumes it.
     *
     * This used to index vdiv_table / timebase_table, both of which were
     * removed on 2026-08-18 when volts/div and time/div became derived from
     * bench measurements rather than nominal strings. The intent is unchanged
     * — the consumers are. Both label calls must produce a NUL-terminated
     * string for any index the store can hand back, including the ranges and
     * codes that have no calibration (those legitimately return "--").
     */
    char lbl[16];
    memset(lbl, 0x7F, sizeof(lbl));
    scope_cal_range_label(1u, ss->ch1.vdiv_idx, lbl, sizeof(lbl));
    CHECK(memchr(lbl, '\0', sizeof(lbl)) != NULL,
          "restored ch1 vdiv index %u produced an unterminated label",
          ss->ch1.vdiv_idx);

    memset(lbl, 0x7F, sizeof(lbl));
    scope_cal_range_label(2u, ss->ch2.vdiv_idx, lbl, sizeof(lbl));
    CHECK(memchr(lbl, '\0', sizeof(lbl)) != NULL,
          "restored ch2 vdiv index %u produced an unterminated label",
          ss->ch2.vdiv_idx);

    memset(lbl, 0x7F, sizeof(lbl));
    scope_timebase_label(ss->timebase_idx, lbl, sizeof(lbl));
    CHECK(memchr(lbl, '\0', sizeof(lbl)) != NULL,
          "restored timebase code %u produced an unterminated label",
          ss->timebase_idx);
}

/* If the settings region cannot be written — not blank, flash failing, table
 * wrong — the store must not re-attempt the save on every press. Each attempt
 * scans the whole log in short SPI reads, so an unwritable device would spend
 * ~100 ms of SPI2 traffic per keypress achieving nothing. */
static void test_a_failing_write_is_not_retried_on_every_press(void)
{
    model_blank();
    config_persist_stats_reset();
    CHECK(flash_regions_init_table(&model_backend, hostile_settings_readonly(),
                                   FLASH_REGION_COUNT) == FLASH_REGION_OK,
          "hostile table should be structurally valid");

    theme_init(THEME_DARK_BLUE);
    scope_state_init(scope_state_get());
    (void)settings_store_load_and_apply();

    uint32_t failures0 = settings_store_get_status()->write_failures;

    scope_state_get()->timebase_idx = 7;              /* one change */
    settings_store_note_change(1000);
    CHECK(!settings_store_service(9000), "the write should have failed");

    for (uint32_t t = 10; t < 60; t++) {             /* fifty more presses */
        settings_store_note_change(t * 1000u);
        CHECK(!settings_store_service(t * 1000u), "a blocked write reported success");
        CHECK(!settings_store_flush(t * 1000u), "a blocked flush reported success");
    }

    CHECK(settings_store_get_status()->write_failures == failures0 + 1,
          "one change should cost one failed attempt, not one per press (saw %u)",
          settings_store_get_status()->write_failures - failures0);

    /* A NEW change is worth another attempt. */
    scope_state_get()->timebase_idx = 8;
    settings_store_note_change(61000);
    CHECK(!settings_store_service(70000), "still unwritable");
    CHECK(settings_store_get_status()->write_failures == failures0 + 2,
          "a new change must re-arm the attempt");

    fresh_device();
}

static void test_capture_apply_round_trip_is_symmetric(void)
{
    /* Every field capture() writes must be one apply() restores; a field on
     * only one side is a setting that silently does not persist. */
    fresh_device();
    power_cycle();

    scope_state_t *ss = scope_state_get();
    ss->ch1.enabled = false;
    ss->ch1.vdiv_idx = 1;
    ss->ch1.coupling = COUPLING_GND;
    ss->ch1.probe = PROBE_10X;
    ss->ch1.bw_limit = true;
    ss->ch2.enabled = true;
    ss->ch2.vdiv_idx = 9;
    ss->ch2.coupling = COUPLING_AC;
    ss->ch2.probe = PROBE_10X;
    ss->ch2.bw_limit = true;
    ss->timebase_idx = 20;
    ss->trigger.mode = TRIG_SINGLE;
    ss->trigger.edge = TRIG_FALLING;
    ss->trigger.source = TRIG_SRC_CH2;
    ss->trigger.level = 42;
    ss->badge_hide = SCOPE_BADGE_VRMS | SCOPE_BADGE_CH2PP;
    theme_set(THEME_HIGH_CONTRAST);
    math_enabled = true;
    math_op = MATH_SUB;
    meter_submode = 7;
    meter_layout = METER_LAYOUT_FUSE;

    device_config_t cfg;
    config_init_defaults(&cfg);
    settings_store_capture(&cfg);

    /* Wipe live state, then put it back from the captured config only. */
    scope_state_init(scope_state_get());
    theme_init(THEME_DARK_BLUE);
    math_enabled = false; math_op = 0; meter_submode = 0; meter_layout = 0;

    settings_store_apply(&cfg);

    ss = scope_state_get();
    CHECK(ss->ch1.enabled == false && ss->ch2.enabled == true, "channel enables lost");
    CHECK(ss->ch1.vdiv_idx == 1 && ss->ch2.vdiv_idx == 9, "vdiv lost");
    CHECK(ss->ch1.coupling == COUPLING_GND && ss->ch2.coupling == COUPLING_AC, "coupling lost");
    CHECK(ss->ch1.probe == PROBE_10X && ss->ch2.probe == PROBE_10X, "probe lost");
    CHECK(ss->ch1.bw_limit && ss->ch2.bw_limit, "bw limit lost");
    CHECK(ss->timebase_idx == 20, "timebase lost");
    CHECK(ss->trigger.mode == TRIG_SINGLE, "trigger mode lost");
    CHECK(ss->trigger.edge == TRIG_FALLING, "trigger edge lost");
    CHECK(ss->trigger.source == TRIG_SRC_CH2, "trigger source lost");
    CHECK(ss->trigger.level == 42, "trigger level lost");
    CHECK(ss->badge_hide == (SCOPE_BADGE_VRMS | SCOPE_BADGE_CH2PP), "badge mask lost");
    CHECK(theme_get_id() == THEME_HIGH_CONTRAST, "theme lost");
    CHECK(math_enabled && math_op == MATH_SUB, "math settings lost");
    CHECK(meter_submode == 7, "meter submode lost");
    CHECK(meter_layout == METER_LAYOUT_FUSE, "meter layout lost");
}

/* scope_badge_hide (Menu > Measurements) went into the v3 record's old
 * alignment hole at offset 11 WITHOUT a version bump (config.h). Three things
 * make that sound, and each is checked here rather than assumed:
 *   1. a record written before the field existed — byte 11 zero, which the
 *      zero-init invariant guaranteed — still loads, and shows every badge
 *      (the GOLDEN records below are the base image's own bytes; part 1 here
 *      only checks this build's reader on a byte-11-zero record);
 *   2. a hidden-badge choice survives a power cycle through the real store;
 *   3. bits the menu cannot name are dropped on apply, never trusted. */
static void test_badge_mask_lives_in_the_old_padding_byte(void)
{
    /* 1. A byte-11-zero record written by THIS build's writer: defaults with
     * fields changed, offset 11 forced to zero, checksum restamped. */
    fresh_device();
    device_config_t old;
    config_init_defaults(&old);
    old.scope_timebase = 14;
    ((uint8_t *)&old)[11] = 0u;
    CHECK(config_save(&old), "could not save the pre-field record");
    power_cycle();
    settings_store_init();
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK,
          "a record from before the field must still load (got \"%s\")",
          config_load_result_name(settings_store_get_status()->load_result));
    CHECK(scope_state_get()->timebase_idx == 14, "the rest of the old record was not applied");
    CHECK(scope_state_get()->badge_hide == 0u, "an old record must show every badge");

    /* 2. Hide two badges, settle, power cycle. */
    scope_state_get()->badge_hide = SCOPE_BADGE_FREQ | SCOPE_BADGE_DUTY;
    settings_store_note_change(10000);
    CHECK(settings_store_service(13000), "the badge change was not written");
    power_cycle();
    settings_store_init();
    CHECK(scope_state_get()->badge_hide == (SCOPE_BADGE_FREQ | SCOPE_BADGE_DUTY),
          "hidden badges did not survive a power cycle (0x%02X)", scope_state_get()->badge_hide);

    /* 3. Unknown bits never reach live state. */
    device_config_t cfg;
    config_init_defaults(&cfg);
    cfg.scope_badge_hide = 0xFFu;
    settings_store_apply(&cfg);
    CHECK(scope_state_get()->badge_hide == SCOPE_BADGE_ALL,
          "unknown mask bits were applied (0x%02X)", scope_state_get()->badge_hide);
}

/* GOLDEN v3 records, byte for byte as base 79fc800 (integration/2026-10-01,
 * the image before scope_badge_hide existed) writes them: that tree's own
 * config.c + settings_store.c, settings_store_capture() on defaults with
 * timebase 14 and CH2 V/div 7, stamped as its config_save() does, through
 * config_serialize(). Generated on the host (same layout as the target:
 * config.c _Static_asserts offsets 10/11/12/52 and the 56-byte size on both).
 * A record generated by THIS build would prove nothing about old records:
 * that is the gap the 2026-10-02 review found in part 1 above. */
static const uint8_t golden_base_v3[56] = {
    0x32, 0x43, 0x53, 0x4F, 0x03, 0x00, 0x08, 0x07, 0x0E, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x7A, 0x44, 0x33, 0x33, 0x53, 0x40, 0x00, 0x00, 0x00, 0x00,
    0x50, 0x00, 0x00, 0x01, 0x1E, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x61, 0x03, 0x00, 0x00,
};
/* The same record with the padding byte (offset 11) at 0xFF and the
 * checksum restamped: what an old writer that left garbage in the hole
 * would have produced. It must still load, and only SCOPE_BADGE_ALL bits
 * of 0xFF may reach live state. */
static const uint8_t golden_base_v3_pad_ff[56] = {
    0x32, 0x43, 0x53, 0x4F, 0x03, 0x00, 0x08, 0x07, 0x0E, 0x00, 0x00, 0xFF,
    0x00, 0x00, 0x00, 0x00, 0x01, 0x01, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x7A, 0x44, 0x33, 0x33, 0x53, 0x40, 0x00, 0x00, 0x00, 0x00,
    0x50, 0x00, 0x00, 0x01, 0x1E, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x60, 0x04, 0x00, 0x00,
};
_Static_assert(sizeof golden_base_v3 == sizeof(device_config_t),
               "the base image's v3 record is 56 bytes; so must this build's be");

static void boot_on_record(const uint8_t *rec)
{
    fresh_device();
    forge_record(0, rec, 56u, crc32_of(rec, 56u));
    power_cycle();
    settings_store_init();
}

static void test_golden_records_from_the_base_image(void)
{
    boot_on_record(golden_base_v3);
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK,
          "the base image's record must load (got \"%s\")",
          config_load_result_name(settings_store_get_status()->load_result));
    CHECK(scope_state_get()->timebase_idx == 14 && scope_state_get()->ch2.vdiv_idx == 7,
          "the base record's settings were not applied");
    CHECK(scope_state_get()->badge_hide == 0u,
          "a base record must show every badge (0x%02X)", scope_state_get()->badge_hide);

    boot_on_record(golden_base_v3_pad_ff);
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK,
          "a base record with 0xFF in the old padding byte must not be rejected");
    CHECK(scope_state_get()->timebase_idx == 14, "the 0xFF-pad record was not applied");
    CHECK(scope_state_get()->badge_hide == SCOPE_BADGE_ALL,
          "only the badge bits of 0xFF may apply (0x%02X)", scope_state_get()->badge_hide);

    /* NEGATIVE CONTROL: the same bytes with one setting changed and the
     * checksum NOT restamped must be refused — so the acceptances above are
     * the reader validating a real record, not accepting anything. */
    uint8_t bad[56];
    memcpy(bad, golden_base_v3, sizeof bad);
    bad[8] = 15;                                   /* timebase 14 -> 15 */
    boot_on_record(bad);
    CHECK(settings_store_get_status()->load_result != CONFIG_LOAD_OK,
          "negative control: a golden record with a stale checksum must not load");
    CHECK(scope_state_get()->timebase_idx != 15, "negative control: its timebase was applied");
}


/* GOLDEN record from 072b917 (ux/visual-1, the image before display_font /
 * display_icons existed), captured on 2026-10-05 BEFORE config.h changed:
 * that tree's config.c, config_init_defaults() then every live field set to
 * a non-default value (vdiv 5/7, timebase 12, Normal, falling, badges 0x05,
 * level -35, CH1 AC, CH2 off, siggen 0x21 2500 Hz 1.5 V 0.25 V, 75 %, auto
 * off 15, buzzer off, theme 4 Outdoor, CH1 10x, math on op 2, meter 3 /
 * layout 1), checksum stamped, config_serialize(). Offsets 22/23 -- the
 * padding the two new fields now occupy -- are 0x00 in it. */
static const uint8_t golden_visual1_v3[56] = {
    0x32, 0x43, 0x53, 0x4F, 0x03, 0x00, 0x05, 0x07,
    0x0C, 0x01, 0x01, 0x05, 0xDD, 0xFF, 0x01, 0x00,
    0x01, 0x00, 0x01, 0x00, 0x00, 0x21, 0x00, 0x00,
    0x00, 0x40, 0x1C, 0x45, 0x00, 0x00, 0xC0, 0x3F,
    0x00, 0x00, 0x80, 0x3E, 0x4B, 0x00, 0x00, 0x01,
    0x0F, 0x00, 0x04, 0x01, 0x00, 0x00, 0x00, 0x00,
    0x01, 0x02, 0x03, 0x01, 0xFE, 0x05, 0x00, 0x00,
};

/* Restamp the byte-sum checksum of a raw record after editing it. */
static void restamp(uint8_t *rec)
{
    uint32_t sum = 0;
    for (unsigned i = 0; i < offsetof(device_config_t, checksum); i++) sum += rec[i];
    memcpy(rec + offsetof(device_config_t, checksum), &sum, sizeof sum);
}

/* Menu > Display > Font / Icons live in the old 22-23 padding (config.h).
 * Since 2026-10-05 the stored 0 means the DEFAULT look, Modern + icons On;
 * an explicit 1 selects Classic / Off; anything else is the default.
 *   1. a blank log (fresh unit) comes up Modern + On;
 *   2. a record written by the image before the fields (bytes 0, 0) loads,
 *      every old field intact, and comes up Modern + On, and re-captures
 *      byte for byte;
 *   3. every combination survives a power cycle through the real store,
 *      stored as the encoding says;
 *   4. stored bytes -> look, over 0, 1 and out-of-range values, checked
 *      against one expectation table;
 *   NEGATIVE CONTROLS: the same table must reject the old mapping (0 =
 *   Classic / Off), and the golden record with byte 22 changed and the
 *   checksum NOT restamped must be refused. */

/* What a stored (font, icons) byte pair must come up as. */
typedef struct { uint8_t font_b, icons_b; uint8_t family; bool icons; } style_case_t;
static const style_case_t k_style_cases[] = {
    { 0u,    0u,    FONT_FAMILY_MODERN,  true  },   /* every older record, the default */
    { 1u,    1u,    FONT_FAMILY_CLASSIC, false },   /* both options chosen             */
    { 1u,    0u,    FONT_FAMILY_CLASSIC, true  },
    { 0u,    1u,    FONT_FAMILY_MODERN,  false },
    { 2u,    2u,    FONT_FAMILY_MODERN,  true  },   /* out of range -> default         */
    { 7u,    0xFFu, FONT_FAMILY_MODERN,  true  },
    { 0xFFu, 0x80u, FONT_FAMILY_MODERN,  true  },
};

/* The mapping this branch first shipped (246f995): 0 = Classic / Off, a
 * valid id as is, out of range -> Classic / Off. Only for the negative
 * control: the expectation table must fail it. */
static void old_style_decode(uint8_t font_b, uint8_t icons_b, uint8_t *family, bool *icons)
{
    *family = (font_b < FONT_FAMILY_COUNT) ? font_b : (uint8_t)FONT_FAMILY_CLASSIC;
    *icons  = (icons_b == 1u);
}

/* font_family_name() lives in font_family.c, which this test does not link. */
static const char *fam_name(uint8_t f)
{
    return f == FONT_FAMILY_CLASSIC ? "Classic" : f == FONT_FAMILY_MODERN ? "Modern" : "?";
}

/* Boot on the golden record with bytes 22/23 replaced (checksum restamped). */
static void boot_on_style(uint8_t font_b, uint8_t icons_b)
{
    uint8_t rec[56];
    memcpy(rec, golden_visual1_v3, sizeof rec);
    rec[22] = font_b;
    rec[23] = icons_b;
    restamp(rec);
    boot_on_record(rec);
}

static void test_font_and_icons_live_in_the_old_padding(void)
{
    /* 1. Fresh unit. Start from the options so "came up Modern/On" is a
     * real change, not the RAM state left over. */
    font_family_set(FONT_FAMILY_CLASSIC);
    icons_set_enabled(false);
    fresh_device();
    power_cycle();
    settings_store_init();
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_EMPTY, "the log is not blank");
    CHECK(font_family_get() == FONT_FAMILY_MODERN, "a fresh unit must come up Modern");
    CHECK(icons_enabled(), "a fresh unit must come up with icons On");
    {
        device_config_t d;
        config_init_defaults(&d);
        CHECK(d.display_font == CONFIG_FONT_STORED_MODERN && d.display_icons == CONFIG_ICONS_STORED_ON,
              "config_init_defaults() must store Modern / On (%u, %u)", d.display_font, d.display_icons);
    }

    /* 2. The record of the image before the fields. */
    font_family_set(FONT_FAMILY_CLASSIC);
    icons_set_enabled(false);
    boot_on_record(golden_visual1_v3);
    const scope_state_t *ss = scope_state_get();
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK,
          "the 072b917 record must load (got \"%s\")",
          config_load_result_name(settings_store_get_status()->load_result));
    CHECK(ss->ch1.vdiv_idx == 5 && ss->ch2.vdiv_idx == 7 && ss->timebase_idx == 12,
          "old scope fields not applied");
    CHECK(ss->trigger.mode == TRIG_NORMAL && ss->trigger.edge == TRIG_FALLING &&
          ss->trigger.level == -35 && ss->badge_hide == 0x05u, "old trigger/badge fields not applied");
    CHECK(ss->ch1.coupling == COUPLING_AC && !ss->ch2.enabled && ss->ch1.probe == PROBE_10X,
          "old channel fields not applied");
    CHECK(theme_get_id() == THEME_OUTDOOR, "old theme not applied (%d)", (int)theme_get_id());
    CHECK(math_enabled && math_op == 2 && meter_submode == 3 && meter_layout == 1,
          "old math/meter fields not applied");
    CHECK(font_family_get() == FONT_FAMILY_MODERN, "an old record must come up Modern");
    CHECK(icons_enabled(), "an old record must come up with icons On");
    device_config_t cap;
    config_init_defaults(&cap);
    settings_store_capture(&cap);
    CHECK(cap.display_font == 0u && cap.display_icons == 0u,
          "Modern / On must capture as the bytes 0, 0 (got %u, %u)", cap.display_font, cap.display_icons);
    CHECK(memcmp(&cap, golden_visual1_v3, sizeof cap) == 0,
          "capture after loading the old record must reproduce it byte for byte");

    /* 3. Every combination, written by the real store and power cycled. */
    for (uint8_t fam = 0; fam < FONT_FAMILY_COUNT; fam++)
        for (uint8_t on = 0; on <= 1u; on++) {
            boot_on_record(golden_visual1_v3);        /* starts Modern / On */
            font_family_set(fam);
            icons_set_enabled(on != 0u);
            settings_store_note_change(10000);
            const bool wrote = settings_store_service(13000);
            const bool changed = !(fam == FONT_FAMILY_MODERN && on);
            CHECK(wrote == changed, "%s/%s: write %s", fam_name(fam), on ? "On" : "Off",
                  wrote ? "happened for no change" : "missing");
            device_config_t c;
            config_init_defaults(&c);
            settings_store_capture(&c);
            CHECK(c.display_font == ((fam == FONT_FAMILY_CLASSIC) ? 1u : 0u) &&
                  c.display_icons == (on ? 0u : 1u),
                  "%s/%s stored as %u, %u", fam_name(fam), on ? "On" : "Off",
                  c.display_font, c.display_icons);
            /* RAM to the opposite of what was saved, then the power cycle. */
            font_family_set((uint8_t)(1u - fam));
            icons_set_enabled(on == 0u);
            power_cycle();
            settings_store_init();
            CHECK(font_family_get() == fam && icons_enabled() == (on != 0u),
                  "%s/%s did not survive a power cycle (came up %s/%s)",
                  fam_name(fam), on ? "On" : "Off",
                  fam_name(font_family_get()), icons_enabled() ? "On" : "Off");
        }

    /* 4. Stored bytes -> look, including out of range. */
    unsigned old_mismatches = 0;
    for (unsigned i = 0; i < sizeof k_style_cases / sizeof k_style_cases[0]; i++) {
        const style_case_t *k = &k_style_cases[i];
        font_family_set((uint8_t)(1u - k->family));   /* the opposite, so a no-op fails */
        icons_set_enabled(!k->icons);
        boot_on_style(k->font_b, k->icons_b);
        CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK,
              "restamped record (%u, %u) must load", k->font_b, k->icons_b);
        CHECK(font_family_get() == k->family && icons_enabled() == k->icons,
              "stored (%u, %u) came up %s/%s, want %s/%s", k->font_b, k->icons_b,
              fam_name(font_family_get()), icons_enabled() ? "On" : "Off",
              fam_name(k->family), k->icons ? "On" : "Off");
        uint8_t of; bool oi;
        old_style_decode(k->font_b, k->icons_b, &of, &oi);
        if (of != k->family || oi != k->icons) old_mismatches++;
    }
    /* NEGATIVE CONTROL: the old mapping must fail this table, and in
     * particular on (0, 0), the byte pair every older record holds. */
    {
        uint8_t of; bool oi;
        old_style_decode(0u, 0u, &of, &oi);
        CHECK(of == FONT_FAMILY_CLASSIC && !oi && old_mismatches >= 4u,
              "negative control: the old 0 = Classic/Off mapping passed the table "
              "(%u mismatches)", old_mismatches);
    }

    /* NEGATIVE CONTROL: stale checksum. */
    uint8_t rec[56];
    memcpy(rec, golden_visual1_v3, sizeof rec);
    rec[22] = CONFIG_FONT_STORED_CLASSIC;          /* Classic, checksum stale */
    font_family_set(FONT_FAMILY_MODERN);
    boot_on_record(rec);
    CHECK(settings_store_get_status()->load_result != CONFIG_LOAD_OK,
          "negative control: an edited record with a stale checksum must not load");
    CHECK(font_family_get() == FONT_FAMILY_MODERN, "negative control: its family was applied");
}

/* ═══════════════════════════════════════════════════════════════════
 * main
 * ═══════════════════════════════════════════════════════════════════ */

int main(void)
{
    printf("=== settings persistence ===\n");
    printf("(device_config_t is %u bytes; record slot %u)\n",
           (unsigned)sizeof(device_config_t),
           (unsigned)(REC_HDR_SIZE + ((sizeof(device_config_t) + 3u) & ~3u)));

    run("first boot on blank flash yields defaults", test_first_boot_on_blank_flash_yields_defaults);
    run("save then power cycle round-trips", test_save_then_power_cycle_round_trips);
    run("newest record wins", test_newest_record_wins);
    run("saving unchanged settings is free", test_saving_the_same_settings_twice_is_free);

    run("torn record falls back to the previous one", test_torn_record_falls_back_to_the_previous_one);
    run("corrupt checksum falls back to defaults", test_corrupt_checksum_falls_back_to_defaults);
    run("a rejected record never lands in the caller's struct",
        test_a_rejected_record_never_lands_in_the_callers_struct);
    run("version mismatch falls back to defaults", test_version_mismatch_falls_back_to_defaults);
    run("wrong-size record falls back to defaults", test_wrong_size_record_falls_back_to_defaults);
    run("a destroyed log falls back to defaults", test_completely_corrupt_log_falls_back_to_defaults);

    run("the writer cannot reach a read-only region", test_writer_cannot_reach_a_readonly_region);
    run("normal operation never leaves the settings region",
        test_normal_operation_never_leaves_the_settings_region);
    run("no storage bound refuses rather than pretending",
        test_no_storage_bound_refuses_rather_than_pretending);

    run("autosave settle window", test_autosave_settle_window);
    run("autosave survives a tick wrap", test_autosave_survives_tick_wrap);

    run("live settings survive a power cycle", test_live_settings_survive_a_power_cycle);
    run("badge mask lives in the old padding byte", test_badge_mask_lives_in_the_old_padding_byte);
    run("golden records from the base image load", test_golden_records_from_the_base_image);
    run("font and icons live in the old 22-23 padding", test_font_and_icons_live_in_the_old_padding);
    run("presses that change nothing never write", test_presses_that_change_nothing_never_write);
    run("a change undone before settling costs nothing",
        test_a_change_undone_before_settling_costs_nothing);
    run("flush ignores the settle window", test_flush_ignores_the_settle_window);
    run("a corrupt record cannot produce an out-of-range index",
        test_corrupt_record_cannot_produce_an_out_of_range_index);
    run("a failing write is not retried on every press",
        test_a_failing_write_is_not_retried_on_every_press);
    run("capture/apply round trip is symmetric", test_capture_apply_round_trip_is_symmetric);

    printf("\n%d tests, %d failed\n", tests_run, tests_failed);
    if (tests_failed == 0) {
        printf("%d tests OK\n", tests_run);
    }
    free(model.mem);
    return tests_failed == 0 ? 0 : 1;
}
