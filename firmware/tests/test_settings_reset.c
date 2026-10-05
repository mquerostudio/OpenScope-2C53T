/*
 * Host tests for "Reset settings" — settings_factory_reset() in
 * src/util/settings_store.c and config_erase_log() in src/util/config.c — and
 * for the system settings it resets.
 *
 * Build (from firmware/):  make test-settings-reset
 * (also built, run and mutated by scripts/test_system_settings.py)
 *
 * WHAT IT HAS TO PROVE
 * --------------------
 * The reset is the user's way out of issue #57: a power cut while a record's
 * 8-byte header is being programmed leaves an unparseable header at the end of
 * the log; the scanner stops there, every later append finds that slot
 * non-blank and returns NEEDS_ERASE, config_save() refuses to erase on that,
 * and the device keeps booting on the last good record while every change is
 * silently lost. So the tests below first WEDGE the log the way #57 does —
 * through the real write path, with the power cut injected into the NOR model
 * — prove it is wedged (two consecutive flushes fail), then reset, and require
 * that a save lands and survives a power cycle.
 *
 * THE MODEL
 * ---------
 * Same NOR semantics as tests/test_config_persist.c (erase sets 0xFF, program
 * only clears bits, a page program cannot cross a page) plus power-cut
 * injection, transcribed from the power-cut fake on the (unmerged, as of
 * 2026-10-02) branch tests/settings-store-torn-records so the two agree on what
 * a cut does: a program is cut byte-granular (the bytes before the cut land),
 * an erase is cut whole or part-way (ERASE_DISTURB), and after the cut every
 * operation fails until power_cycle(). It is a copy rather than a shared
 * header so this file can land without touching test_config_persist.c, which
 * that branch rewrites.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "config.h"
#include "settings_store.h"
#include "flash_regions.h"
#include "theme.h"
#include "scope_state.h"
#include "math_channel.h"
#include "ui.h"
#include "auto_shutdown.h"
#include "sound_light.h"
#include "font.h"     /* Menu > Display > Font (ui_style.c)  */
#include "icons.h"    /* Menu > Display > Icons (ui_style.c) */

/* Globals that live in main.c on the device (see test_config_persist.c). */
volatile bool     math_enabled  = false;
volatile uint8_t  math_op       = 0;
volatile uint8_t  meter_submode = 0;
volatile uint8_t  meter_layout  = 0;

/* ═══════════════════════════════════════════════════════════════════
 * Harness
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
 * NOR model with power-cut injection
 * ═══════════════════════════════════════════════════════════════════ */

#define MODEL_SIZE  FLASH_REGION_CHIP_SIZE

static struct {
    uint8_t *mem;
    uint32_t erases;        /* COMPLETED sector erases */
    uint32_t programs;
    uint32_t touched_lo;
    uint32_t touched_hi;
    uint32_t fail_erases;   /* the next N erases report an I/O error, change nothing */
} model;

/* What a sector erase the power dies in leaves behind. */
typedef enum {
    DISTURB_BITS = 0,   /* every byte |= ERASE_DISTURB: erase pulses part-way */
    DISTURB_ZERO_HEAD,  /* the first half programmed to 0x00, the rest intact:
                         * the erase's pre-program phase cut half-way */
} disturb_t;

static struct {
    bool      armed;
    bool      dead;
    bool      partial_erase;
    disturb_t disturb;
    uint32_t  program_bytes_left;
    uint32_t  erases_left;
} cut;

static struct {
    uint32_t torn_len;          /* 0: no program was cut */
    uint32_t disturbed_sector;  /* the erase the power died in, or UINT32_MAX */
} cut_report;

/* A partly erased sector: the old content with some bits driven to 1. 0x3C
 * leaves every slot that held a record visibly non-blank and no header in it
 * parseable (magic C3 A5 -> FF BD, length 38 00 -> 3C 3C, over the max). */
#define ERASE_DISTURB  0x3Cu

static void model_arm(uint32_t program_bytes, uint32_t erases, bool partial_erase)
{
    cut.armed = true;
    cut.dead = false;
    cut.partial_erase = partial_erase;
    cut.program_bytes_left = program_bytes;
    cut.erases_left = erases;
    memset(&cut_report, 0, sizeof cut_report);
    cut_report.disturbed_sector = UINT32_MAX;
}

/* The power dies once `program_bytes` more bytes have been programmed or
 * `erases` more sector erases have completed, whichever comes first. */
static void model_cut_power_after(uint32_t program_bytes, uint32_t erases)
{
    model_arm(program_bytes, erases, false);
}

/* `erases_before` erases complete; the power dies part-way through the next. */
static void model_cut_power_inside_erase(uint32_t erases_before)
{
    model_arm(UINT32_MAX, erases_before, true);
}

static void model_cut_power_inside_erase_as(uint32_t erases_before, disturb_t how)
{
    model_arm(UINT32_MAX, erases_before, true);
    cut.disturb = how;
}

static void model_counters_reset(void)
{
    model.erases = model.programs = 0;
    model.touched_lo = UINT32_MAX;
    model.touched_hi = 0;
    model.fail_erases = 0;
}

static void model_blank(void)
{
    if (model.mem == NULL) {
        model.mem = malloc(MODEL_SIZE);
        if (model.mem == NULL) {
            printf("FATAL: cannot allocate the flash model\n");
            exit(2);
        }
    }
    memset(model.mem, 0xFF, MODEL_SIZE);
    model_counters_reset();
    memset(&cut, 0, sizeof cut);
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
    if (cut.dead) return -1;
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
    if (cut.dead) return -1;
    if (model.fail_erases) {
        model.fail_erases--;
        return -1;
    }
    if (cut.armed) {
        if (cut.erases_left == 0) {
            cut.dead = true;
            if (cut.partial_erase) {
                for (uint32_t i = 0; i < FLASH_REGION_SECTOR_SIZE; i++) {
                    if (cut.disturb == DISTURB_ZERO_HEAD) {
                        if (i < FLASH_REGION_SECTOR_SIZE / 2u) model.mem[addr + i] = 0x00u;
                    } else {
                        model.mem[addr + i] |= ERASE_DISTURB;
                    }
                }
                model_touch(addr, FLASH_REGION_SECTOR_SIZE);
                cut_report.disturbed_sector = addr;
            }
            return -1;
        }
        cut.erases_left--;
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
    if (addr >= MODEL_SIZE || len > MODEL_SIZE - addr || len > FLASH_REGION_PAGE_SIZE ||
        (addr / FLASH_REGION_PAGE_SIZE) != ((addr + len - 1) / FLASH_REGION_PAGE_SIZE)) {
        printf("  MODEL VIOLATION: bad program 0x%X+%u\n", addr, len);
        exit(3);
    }
    if (cut.dead) return -1;
    uint32_t landed = len;
    if (cut.armed && cut.program_bytes_left < len) {
        landed = cut.program_bytes_left;
        cut.dead = true;
        cut_report.torn_len = len;
    }
    if (cut.armed) cut.program_bytes_left -= landed;
    model.programs++;
    model_touch(addr, len);
    for (uint32_t i = 0; i < landed; i++) {
        model.mem[addr + i] &= src[i];
    }
    return cut.dead ? -1 : 0;
}

static const flash_region_backend_t model_backend = {
    .read = model_read, .erase_sector = model_erase, .program = model_program, .ctx = NULL,
};

/* The device binding, replaced for the host build. */
flash_region_status_t flash_regions_bind_w25q(void)
{
    return flash_regions_init(&model_backend);
}

/* Overrides config.c's weak no-op: the device checks the input task in with
 * the health monitor here, between the sectors of a whole-log erase. */
static uint32_t progress_calls;
void config_erase_progress(void)
{
    progress_calls++;
}

/* ═══════════════════════════════════════════════════════════════════
 * Device helpers
 * ═══════════════════════════════════════════════════════════════════ */

static const flash_region_t *settings_region(void)
{
    return &flash_region_table[FLASH_REGION_SETTINGS];
}

static void fill_readonly_regions(void)
{
    for (uint32_t i = 0; i < FLASH_REGION_COUNT; i++) {
        const flash_region_t *r = &flash_region_table[i];
        if (r->kind == FLASH_REGION_KIND_READONLY) {
            memset(model.mem + r->start, 0x5A, r->length);
        }
    }
}

static bool readonly_regions_hold_their_fill(void)
{
    for (uint32_t i = 0; i < FLASH_REGION_COUNT; i++) {
        const flash_region_t *r = &flash_region_table[i];
        if (r->kind != FLASH_REGION_KIND_READONLY) continue;
        for (uint32_t a = r->start; a < r->start + r->length; a++) {
            if (model.mem[a] != 0x5A) return false;
        }
    }
    return true;
}

static bool settings_region_blank(void)
{
    const flash_region_t *r = settings_region();
    for (uint32_t a = r->start; a < r->start + r->length; a++) {
        if (model.mem[a] != 0xFF) return false;
    }
    return true;
}

static void reset_ram_state(void)
{
    theme_init(THEME_DARK_BLUE);
    scope_state_init(scope_state_get());
    math_enabled = false;
    math_op = 0;
    meter_submode = 0;
    meter_layout = 0;
    (void)auto_shutdown_set_minutes(0);   /* .bss after a reset: Off until applied */
    sound_light_set_buzzer(true);         /* .bss / .data after a reset            */
    (void)sound_light_set_brightness(SOUND_LIGHT_BRIGHTNESS_FULL);
}

/* A power cycle: the chip keeps its bits, RAM does not; then the boot path. */
static void power_cycle_and_boot(void)
{
    memset(&cut, 0, sizeof cut);         /* power is back */
    model_counters_reset();
    reset_ram_state();
    config_persist_stats_reset();
    settings_store_init();               /* binds the model, loads, applies */
}

/* A factory-fresh device, booted. */
static void fresh_device(void)
{
    model_blank();
    fill_readonly_regions();
    power_cycle_and_boot();
}

/* Save number i, as live state: a (vdiv, trigger level) pair that is distinct
 * for every i < 2010, so a boot that loads the wrong record cannot pass by
 * coincidence, and consecutive saves always differ (an identical save is
 * elided by the log and would not be a record). */
static uint8_t save_vdiv(uint32_t i)  { return (uint8_t)((i / 201u) % VDIV_COUNT); }
static int16_t save_level(uint32_t i) { return (int16_t)((int32_t)(i % 201u) - 100); }

/* One user change (save i), then the flush every deliberate boundary (mode
 * change, power-off) uses. Returns the flush result. */
static bool save(uint32_t i, uint32_t now_ms)
{
    scope_state_t *ss = scope_state_get();
    ss->ch1.vdiv_idx = save_vdiv(i);
    ss->trigger.level = save_level(i);
    return settings_store_flush(now_ms);
}

static bool live_is_save(uint32_t i)
{
    const scope_state_t *ss = scope_state_get();
    return ss->ch1.vdiv_idx == save_vdiv(i) && ss->trigger.level == save_level(i);
}

/* Is the live state what a boot on a blank log produces? */
static bool live_is_defaults(void)
{
    device_config_t want, have;
    config_init_defaults(&want);
    have = want;
    settings_store_capture(&have);
    return memcmp(&want, &have, sizeof want) == 0;
}

/* Wedge the log the #57 way: one good save, then a save whose header program
 * the power dies in after `header_bytes` bytes. Returns the vdiv/timebase save
 * index that is the last good one. */
static uint32_t wedge_with_torn_header(uint32_t header_bytes)
{
    CHECK(save(1, 1000), "the good save failed");
    model_cut_power_after(header_bytes, UINT32_MAX);
    CHECK(!save(2, 2000),
          "the cut save reported success");
    CHECK(cut_report.torn_len == 8u,
          "the cut did not land in the 8-byte header program (torn_len %u)",
          cut_report.torn_len);
    power_cycle_and_boot();
    return 1;
}

/* ═══════════════════════════════════════════════════════════════════
 * 1. The plain reset
 * ═══════════════════════════════════════════════════════════════════ */

static void test_reset_erases_the_log_and_loads_defaults(void)
{
    fresh_device();
    for (uint32_t i = 1; i <= 10; i++) {
        CHECK(save(i, i * 1000u), "save %u failed", i);
    }
    theme_set(THEME_NIGHT_RED);
    math_enabled = true;
    meter_layout = METER_LAYOUT_STATS;
    font_family_set(FONT_FAMILY_CLASSIC);   /* the options, so the reset has to change them */
    icons_set_enabled(false);

    model_counters_reset();
    CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "reset did not report OK");
    CHECK(settings_region_blank(), "the settings region is not blank after a reset");
    CHECK(model.programs == 0, "a reset programmed flash (%u programs): it must only erase",
          model.programs);
    CHECK(live_is_defaults(), "the live state is not the defaults after a reset");
    CHECK(theme_get_id() == THEME_DARK_BLUE, "theme not reset");
    CHECK(!math_enabled && meter_layout == 0, "math / meter not reset");
    /* The default look since 2026-10-05: Modern + icons On. */
    CHECK(font_family_get() == FONT_FAMILY_MODERN, "font not reset to Modern");
    CHECK(icons_enabled(), "icons not reset to On");
    CHECK(config_persist_stats()->resets == 1, "reset not counted");

    font_family_set(FONT_FAMILY_CLASSIC);   /* so the boot below has to apply the default */
    icons_set_enabled(false);
    power_cycle_and_boot();
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_EMPTY,
          "the boot after a reset found a record (\"%s\")",
          config_load_result_name(settings_store_get_status()->load_result));
    CHECK(live_is_defaults(), "the boot after a reset is not on defaults");
    CHECK(font_family_get() == FONT_FAMILY_MODERN && icons_enabled(),
          "the boot after a reset is not Modern + icons On");
}

static void test_reset_of_a_short_log_costs_one_erase(void)
{
    fresh_device();
    CHECK(save(3, 1000), "save failed");
    model_counters_reset();
    CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "reset failed");
    CHECK(model.erases == 1, "a one-record log took %u erases (blank sectors must be skipped)",
          model.erases);
}

/* ═══════════════════════════════════════════════════════════════════
 * 2. The #57 wedge, and the reset as its way out
 * ═══════════════════════════════════════════════════════════════════ */

static void test_a_torn_header_wedges_the_log_and_reset_recovers_it(void)
{
    /* 1..3 bytes of the header: the magic or the length is not at its final
     * value, so the scanner stops at the slot and every append hits it. (4+
     * bytes leave a record of known length whose CRC fails — skipped, not a
     * wedge — which is why the loop stops at 3.) */
    for (uint32_t bytes = 1; bytes <= 3; bytes++) {
        fresh_device();
        uint32_t good = wedge_with_torn_header(bytes);
        CHECK(live_is_save(good), "[%u B] the boot did not load the last good record", bytes);

        /* Wedged: two different changes, two flushes, both refused. */
        CHECK(!save(3, 3000),
              "[%u B] the log is not wedged — the test would prove nothing", bytes);
        CHECK(config_persist_stats()->last_save_status == FLASH_REGION_ERR_NEEDS_ERASE,
              "[%u B] expected NEEDS_ERASE, got %ld", bytes,
              (long)config_persist_stats()->last_save_status);
        CHECK(!save(4, 4000),
              "[%u B] the second change got through a wedged log", bytes);

        CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "[%u B] reset failed", bytes);
        CHECK(settings_region_blank(), "[%u B] the torn slot survived the reset", bytes);

        CHECK(save(5, 5000),
              "[%u B] the first save after the reset failed", bytes);
        CHECK(save(6, 6000),
              "[%u B] the second save after the reset failed", bytes);
        power_cycle_and_boot();
        CHECK(live_is_save(6), "[%u B] the save after the reset did not survive a power cycle",
              bytes);
        CHECK(readonly_regions_hold_their_fill(), "[%u B] a read-only region changed", bytes);
    }
}

/* The worse variant from #57: the cut lands in the very first record (or in
 * the re-append after a compaction), so the torn header sits at offset 0 and
 * the device boots on defaults forever with every append refused. */
static void test_a_torn_header_at_offset_zero_is_recovered(void)
{
    fresh_device();
    model_cut_power_after(2, UINT32_MAX);
    CHECK(!save(7, 1000), "the cut save reported success");
    power_cycle_and_boot();
    CHECK(live_is_defaults(), "a torn first record should boot on defaults");
    CHECK(!save(8, 2000),
          "offset 0 is not wedged — the test would prove nothing");

    CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "reset failed");
    CHECK(save(9, 3000), "save after the reset failed");
    power_cycle_and_boot();
    CHECK(live_is_save(9), "the save after the reset did not survive");
}

/* Same break from another cause (#57): a damaged header in the middle of the
 * log — e.g. stock firmware allocating FAT clusters over the region. */
static void test_a_damaged_header_mid_log_is_recovered(void)
{
    fresh_device();
    for (uint32_t i = 1; i <= 6; i++) {
        CHECK(save(i, i * 1000u), "save %u failed", i);
    }
    const uint32_t slot = 8u + ((sizeof(device_config_t) + 3u) & ~3u);
    model.mem[settings_region()->start + 3u * slot] = 0x00;    /* record 4's magic */
    power_cycle_and_boot();
    CHECK(live_is_save(3), "the boot should stop at the damaged header and load record 3");
    CHECK(!save(10, 10000),
          "a damaged mid-log header did not wedge the log — the test would prove nothing");

    CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "reset failed");
    CHECK(save(11, 11000), "save after the reset failed");
    power_cycle_and_boot();
    CHECK(live_is_save(11), "the save after the reset did not survive");
}

/* ═══════════════════════════════════════════════════════════════════
 * 3. The flush paths after a reset
 * ═══════════════════════════════════════════════════════════════════ */

/* Reset, then the orderly power-off (its flush) straight away: nothing is
 * pending — not even the change that was still inside its settle window when
 * the reset ran, which the reset discarded along with everything else — so
 * nothing is written, and the next boot is on defaults. service() is called
 * before flush() on purpose: flush() re-captures first and would mask a
 * pending flag the reset failed to clear. */
static void test_power_off_right_after_a_reset_writes_nothing(void)
{
    fresh_device();
    for (uint32_t i = 1; i <= 4; i++) {
        CHECK(save(i, i * 1000u), "save %u failed", i);
    }
    scope_state_get()->ch1.vdiv_idx = save_vdiv(500);       /* still settling */
    scope_state_get()->trigger.level = save_level(500);
    settings_store_note_change(8000);

    CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "reset failed");
    model_counters_reset();
    CHECK(!settings_store_service(99000), "service wrote the change the reset discarded");
    CHECK(!settings_store_flush(99001), "the power-off flush wrote with nothing pending");
    CHECK(model.programs == 0 && model.erases == 0, "the power-off flush touched flash");
    power_cycle_and_boot();
    CHECK(live_is_defaults(), "the boot after reset + power-off is not on defaults");
}

/* A reset on a wedged log, then a change that is still in its settle window
 * when the power-off flush runs: it lands as one complete record. */
static void test_power_off_flush_after_a_reset_on_a_wedged_log_lands(void)
{
    fresh_device();
    (void)wedge_with_torn_header(3);
    CHECK(!save(3, 3000), "not wedged");
    CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "reset failed");

    scope_state_t *ss = scope_state_get();
    ss->ch1.vdiv_idx = save_vdiv(12);
    ss->trigger.level = save_level(12);
    settings_store_note_change(20000);
    CHECK(!settings_store_service(20500), "wrote inside the settle window");
    model_counters_reset();
    CHECK(settings_store_flush(20600), "the power-off flush after a reset failed");
    CHECK(model.erases == 0, "the flush erased (it must only append)");
    power_cycle_and_boot();
    CHECK(live_is_save(12), "the flushed change did not survive");
}

/* After a reset the log grows normally: across sector boundaries and through
 * compaction, every save lands and the newest always wins. */
static void test_saves_after_a_reset_cross_sectors_and_compact(void)
{
    fresh_device();
    (void)wedge_with_torn_header(1);
    CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "reset failed");

    const uint32_t per_log = settings_region()->length / 64u;      /* 1024 slots */
    const uint32_t n = per_log + 40u;                               /* forces a compaction */
    uint32_t failures = 0;
    for (uint32_t i = 0; i < n; i++) {
        uint32_t k = 20u + (i % 150u);
        /* Consecutive saves must differ or the append is elided; k cycles
         * through 150 distinct pairs, so neighbours always differ. */
        if (!save(k, 30000u + i)) failures++;
    }
    CHECK(failures == 0, "%u of %u saves after a reset failed", failures, n);
    CHECK(config_persist_stats()->compactions >= 1, "the log never filled — test too short");
    power_cycle_and_boot();
    CHECK(live_is_save(20u + ((n - 1u) % 150u)), "the newest save did not win after compaction");
}

/* ═══════════════════════════════════════════════════════════════════
 * 4. A reset that is itself interrupted
 * ═══════════════════════════════════════════════════════════════════ */

/* Fill sectors 0..3 with 200 distinct records, then reset with the power dying
 * after `erases` completed sector erases. Top-down erasing leaves a valid
 * prefix of the old log: the boot loads the newest record that survived, later
 * saves append after it, and no older record ever comes back. */
static void check_reset_cut_between_sectors(uint32_t erases)
{
    fresh_device();
    const uint32_t n = 200;                           /* 64 records per 4 KB sector */
    for (uint32_t i = 0; i < n; i++) {
        CHECK(save(i, 1000u + i), "fill save %u failed", i);
    }

    model_cut_power_after(UINT32_MAX, erases);
    CHECK(settings_factory_reset() == SETTINGS_RESET_ERASE_FAILED,
          "[cut after %u erases] a reset whose power died reported success", erases);
    CHECK(model.erases == erases, "[cut after %u erases] the cut landed after %u erases",
          erases, model.erases);
    power_cycle_and_boot();

    /* Sectors 3, 2, ... are gone, top first; the newest survivor is the last
     * record of the highest sector still standing. */
    const uint32_t sectors_left = 4u - erases;
    const uint32_t newest_left = sectors_left * 64u - 1u;
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK,
          "[cut after %u erases] the boot found no record", erases);
    CHECK(live_is_save(newest_left),
          "[cut after %u erases] the boot did not load save %u, the newest survivor",
          erases, newest_left);

    /* The prefix is a working log: 100 more saves, a boot after each, and
     * every boot loads the save just made — nothing older resurfaces. */
    for (uint32_t j = 0; j < 100; j++) {
        uint32_t k = n + j;
        CHECK(save(k, 500000u + j),
              "[cut after %u erases] save %u after the cut reset failed", erases, j);
        power_cycle_and_boot();
        if (!live_is_save(k)) {
            CHECK(false, "[cut after %u erases] boot %u after the cut reset loaded an older record",
                  erases, j);
            break;
        }
    }

    /* And the reset, run again, finishes the job. */
    CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "[cut after %u erases] second reset failed",
          erases);
    CHECK(settings_region_blank(), "[cut after %u erases] second reset left records", erases);
}

static void test_a_reset_cut_between_sectors_leaves_a_working_log(void)
{
    for (uint32_t erases = 1; erases <= 3; erases++) {
        check_reset_cut_between_sectors(erases);
    }
}

/* The likelier cut: inside a sector erase. The disturbed sector may wedge the
 * log (that is #57 again); the boot must still come up on a VALID config, and
 * a second reset must finish the job. */
static void test_a_reset_cut_inside_an_erase_is_finished_by_a_second_reset(void)
{
    for (uint32_t before = 0; before <= 2; before++) {
        fresh_device();
        for (uint32_t i = 0; i < 200; i++) {
            CHECK(save(i, 1000u + i), "fill %u failed", i);
        }
        model_cut_power_inside_erase(before);
        CHECK(settings_factory_reset() == SETTINGS_RESET_ERASE_FAILED,
              "[%u] a reset whose power died reported success", before);
        CHECK(cut_report.disturbed_sector != UINT32_MAX, "[%u] the cut landed nowhere", before);
        power_cycle_and_boot();

        config_load_result_t lr = settings_store_get_status()->load_result;
        CHECK(lr == CONFIG_LOAD_OK || lr == CONFIG_LOAD_EMPTY,
              "[%u] the boot after a cut reset did not come up on a record or on defaults (\"%s\")",
              before, config_load_result_name(lr));

        CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "[%u] the second reset failed", before);
        CHECK(settings_region_blank(), "[%u] the second reset left bits behind", before);
        CHECK(save(150, 900000u),
              "[%u] save after the second reset failed", before);
        power_cycle_and_boot();
        CHECK(live_is_save(150), "[%u] save after the second reset did not survive", before);
    }
}

/* The erase's pre-program phase cut half-way: the disturbed sector's first
 * half reads 0x00 (no header parses), its second half still holds old
 * records. The boot must load the newest record of the intact sectors below
 * — never an older one — and a second reset must finish the job. */
static void test_a_reset_cut_in_the_pre_program_phase_never_resurrects(void)
{
    for (uint32_t before = 0; before <= 2; before++) {
        fresh_device();
        for (uint32_t i = 0; i < 200; i++) {
            CHECK(save(i, 1000u + i), "fill %u failed", i);
        }
        model_cut_power_inside_erase_as(before, DISTURB_ZERO_HEAD);
        CHECK(settings_factory_reset() == SETTINGS_RESET_ERASE_FAILED,
              "[%u] a reset whose power died reported success", before);
        /* 200 records fill sectors 0..3; the reset erases 3, 2, 1, 0. */
        const uint32_t sector = 3u - before;
        CHECK(cut_report.disturbed_sector == settings_region()->start +
                                             sector * FLASH_REGION_SECTOR_SIZE,
              "[%u] the cut landed in the wrong sector", before);
        power_cycle_and_boot();
        const uint32_t newest_below = sector * 64u - 1u;
        CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK,
              "[%u] no record loaded", before);
        CHECK(live_is_save(newest_below), "[%u] the boot did not load save %u, the newest below "
              "the disturbed sector", before, newest_below);

        /* The disturbed slot wedges the log (#57's state); whatever the next
         * saves do, no boot may load anything older than that survivor. */
        for (uint32_t j = 0; j < 3; j++) {
            (void)save(300u + j, 600000u + j);
            power_cycle_and_boot();
            CHECK(live_is_save(newest_below) || live_is_save(300u + j),
                  "[%u] boot %u after the cut loaded an older record", before, j);
        }

        CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "[%u] the second reset failed", before);
        CHECK(settings_region_blank(), "[%u] the second reset left bits behind", before);
        CHECK(save(150, 900000u), "[%u] save after the second reset failed", before);
        power_cycle_and_boot();
        CHECK(live_is_save(150), "[%u] save after the second reset did not survive", before);
    }
}

/* A compaction is the other whole-log erase, and it is cut the same way: the
 * log is full, a save compacts it, the power dies after `erases` sector
 * erases. Erased top-down, what is left is a valid prefix: the boot loads the
 * newest record in it (the cut save is lost) and later saves append after it
 * without an older record ever coming back. */
static void check_compaction_cut_between_sectors(uint32_t erases)
{
    fresh_device();
    const uint32_t per_log = settings_region()->length / 64u;      /* 1024 slots */
    const uint32_t sectors = settings_region()->length / FLASH_REGION_SECTOR_SIZE;
    for (uint32_t i = 0; i < per_log; i++) {
        if (!save(i, 1000u + i)) {
            CHECK(false, "[cut after %u erases] fill save %u failed", erases, i);
            return;
        }
    }
    CHECK(config_persist_stats()->compactions == 0, "the fill compacted already");

    model_cut_power_after(UINT32_MAX, erases);
    CHECK(!save(per_log, 2000000u), "[cut after %u erases] a cut compaction reported success",
          erases);
    power_cycle_and_boot();
    const uint32_t newest_left = (sectors - erases) * 64u - 1u;
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK,
          "[cut after %u erases] the boot after a cut compaction found no record (\"%s\")",
          erases, config_load_result_name(settings_store_get_status()->load_result));
    CHECK(live_is_save(newest_left),
          "[cut after %u erases] the boot did not load save %u, the newest survivor",
          erases, newest_left);

    /* More saves than the erased sectors hold, a boot after each: the log
     * fills, compacts again, and every boot loads the save just made. */
    const uint32_t more = erases * 64u + 6u;
    for (uint32_t j = 0; j < more; j++) {
        uint32_t k = per_log + 1u + j;
        CHECK(save(k, 3000000u + j), "[cut after %u erases] save %u after the cut failed",
              erases, j);
        power_cycle_and_boot();
        if (!live_is_save(k)) {
            CHECK(false, "[cut after %u erases] boot %u after the cut compaction loaded an "
                  "older record", erases, j);
            break;
        }
    }
}

static void test_a_compaction_cut_between_sectors_leaves_a_working_log(void)
{
    check_compaction_cut_between_sectors(1);
    check_compaction_cut_between_sectors(9);
}

/* config_erase_progress() runs after every sector of both whole-log erases:
 * the device keeps the input task's health check-in alive there (a full log
 * is 16 erases, 6.4 s worst case). */
static void test_the_erase_reports_progress_after_every_sector(void)
{
    const uint32_t sectors = settings_region()->length / FLASH_REGION_SECTOR_SIZE;

    fresh_device();
    for (uint32_t i = 0; i < 200; i++) {
        CHECK(save(i, 1000u + i), "fill %u failed", i);
    }
    progress_calls = 0;
    CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "reset failed");
    CHECK(progress_calls == sectors, "a reset reported %u sectors of %u", progress_calls, sectors);

    fresh_device();
    const uint32_t per_log = settings_region()->length / 64u;
    for (uint32_t i = 0; i < per_log; i++) {
        if (!save(i, 1000u + i)) {
            CHECK(false, "fill save %u failed", i);
            return;
        }
    }
    progress_calls = 0;
    CHECK(save(per_log, 2000000u), "the compacting save failed");
    CHECK(config_persist_stats()->compactions == 1, "the save did not compact");
    CHECK(progress_calls == sectors, "a compaction reported %u sectors of %u",
          progress_calls, sectors);
}

/* An erase that fails without a power cut (flash I/O error): the person did
 * not get a reset, so nothing they see changes, and their settings are written
 * back at the next flush instead of being left on whatever the log holds. */
static void test_a_failed_erase_keeps_the_live_settings(void)
{
    fresh_device();
    for (uint32_t i = 1; i <= 5; i++) {
        CHECK(save(i, i * 1000u), "save %u failed", i);
    }
    model.fail_erases = 1;
    CHECK(settings_factory_reset() == SETTINGS_RESET_ERASE_FAILED, "a failed erase reported OK");
    CHECK(live_is_save(5), "a failed reset changed the live settings");
    CHECK(config_persist_stats()->last_save_status == FLASH_REGION_ERR_IO,
          "the failure status was not recorded (%ld)",
          (long)config_persist_stats()->last_save_status);
    CHECK(config_persist_stats()->resets == 0, "a failed reset was counted as a reset");

    CHECK(settings_store_flush(9000), "the kept settings were not written back by the next flush");
    power_cycle_and_boot();
    CHECK(live_is_save(5), "the kept settings did not survive");
}

/* ═══════════════════════════════════════════════════════════════════
 * 5. Containment and refusals
 * ═══════════════════════════════════════════════════════════════════ */

static void test_a_reset_never_leaves_the_settings_region(void)
{
    fresh_device();
    for (uint32_t i = 0; i < 300; i++) {
        CHECK(save(i % 150u, 1000u + i),
              "save %u failed", i);
    }
    model_counters_reset();
    CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "reset failed");
    const flash_region_t *r = settings_region();
    CHECK(model.erases >= 1 && model.erases <= r->length / FLASH_REGION_SECTOR_SIZE,
          "%u erases for a %u-sector region", model.erases,
          r->length / FLASH_REGION_SECTOR_SIZE);
    CHECK(model.touched_lo >= r->start && model.touched_hi <= r->start + r->length,
          "the reset touched 0x%X..0x%X, outside the settings region 0x%X..0x%X",
          model.touched_lo, model.touched_hi, r->start, r->start + r->length);
    CHECK(readonly_regions_hold_their_fill(), "a read-only region changed");
}

static void test_a_reset_with_no_storage_loads_defaults_and_touches_nothing(void)
{
    model_blank();
    fill_readonly_regions();
    reset_ram_state();
    static const flash_region_t broken[] = {
        { "a", 0x000000u, 0x002000u, FLASH_REGION_KIND_RW },
        { "b", 0x001000u, 0x002000u, FLASH_REGION_KIND_RW },   /* overlaps: layer dead */
    };
    CHECK(flash_regions_init_table(&model_backend, broken, 2) == FLASH_REGION_ERR_TABLE,
          "the broken table should be refused");
    (void)settings_store_load_and_apply();
    scope_state_get()->ch1.vdiv_idx = 9;
    theme_set(THEME_NIGHT_RED);

    model_counters_reset();
    CHECK(settings_factory_reset() == SETTINGS_RESET_NO_STORAGE, "expected NO_STORAGE");
    CHECK(live_is_defaults(), "defaults were not loaded");
    CHECK(model.erases == 0 && model.programs == 0, "a dead layer touched flash");
    CHECK(readonly_regions_hold_their_fill(), "a read-only region changed");
}

#if !SETTINGS_PERSIST_WRITES
/* Built only with SETTINGS_PERSIST_WRITES=0 (scripts/test_system_settings.py):
 * the build that never writes never erases either, and says so. */
static void test_a_reset_with_writes_disabled_touches_nothing(void)
{
    fresh_device();
    scope_state_get()->ch1.vdiv_idx = 9;
    model_counters_reset();
    CHECK(settings_factory_reset() == SETTINGS_RESET_WRITES_DISABLED,
          "expected WRITES_DISABLED");
    CHECK(model.erases == 0 && model.programs == 0, "a writes-disabled build touched flash");
    CHECK(live_is_defaults(), "defaults were not loaded");
}
#endif

static void test_result_names_are_distinct(void)
{
    const settings_reset_result_t all[] = {
        SETTINGS_RESET_OK, SETTINGS_RESET_NO_STORAGE,
        SETTINGS_RESET_WRITES_DISABLED, SETTINGS_RESET_ERASE_FAILED,
    };
    for (size_t i = 0; i < sizeof all / sizeof all[0]; i++) {
        const char *a = settings_reset_result_name(all[i]);
        CHECK(a && strcmp(a, "unknown") != 0, "result %zu has no name", i);
        for (size_t j = i + 1; j < sizeof all / sizeof all[0]; j++) {
            CHECK(strcmp(a, settings_reset_result_name(all[j])) != 0,
                  "results %zu and %zu share a name", i, j);
        }
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * 6. The System settings in the record (auto power-off, sound and light)
 *
 * These are v3 fields that existed before anything owned them, so every saved
 * record already holds config_init_defaults()'s values. Wiring them up must
 * not change the layout, must accept those values, and must read anything
 * else as the safe state.
 * ═══════════════════════════════════════════════════════════════════ */

static void test_system_settings_survive_a_power_cycle_and_reset_to_defaults(void)
{
    fresh_device();
    CHECK(AUTO_SHUTDOWN_DEFAULT_MINUTES == 0u, "the auto-off default must be Off");
    CHECK(auto_shutdown_get_minutes() == 0u,
          "a blank-log boot has auto-off %u, expected Off", auto_shutdown_get_minutes());

    CHECK(sound_light_buzzer_enabled(), "a blank-log boot has the buzzer off");
    CHECK(sound_light_get_brightness() == SOUND_LIGHT_BRIGHTNESS_FULL,
          "a blank-log boot has brightness %u, expected full", sound_light_get_brightness());

    CHECK(auto_shutdown_set_minutes(5), "5 min refused");
    sound_light_set_buzzer(false);
    CHECK(sound_light_set_brightness(50), "50 %% refused");
    CHECK(settings_store_flush(1000), "a System change was not flushed");
    power_cycle_and_boot();
    CHECK(auto_shutdown_get_minutes() == 5, "auto-off did not survive a power cycle (%u)",
          auto_shutdown_get_minutes());
    CHECK(!sound_light_buzzer_enabled(), "buzzer off did not survive a power cycle");
    CHECK(sound_light_get_brightness() == 50, "brightness did not survive a power cycle (%u)",
          sound_light_get_brightness());

    /* One at a time, so each field is shown to reach the record on its own. */
    CHECK(auto_shutdown_set_minutes(0), "Off refused");
    CHECK(settings_store_flush(2000), "auto-off Off was not flushed");
    sound_light_set_buzzer(true);
    CHECK(settings_store_flush(3000), "buzzer on was not flushed");
    CHECK(sound_light_set_brightness(25), "25 %% refused");
    CHECK(settings_store_flush(4000), "25 %% was not flushed");
    power_cycle_and_boot();
    CHECK(auto_shutdown_get_minutes() == 0, "Off did not survive a power cycle");
    CHECK(sound_light_buzzer_enabled(), "buzzer on did not survive a power cycle");
    CHECK(sound_light_get_brightness() == 25, "25 %% did not survive a power cycle");

    CHECK(auto_shutdown_set_minutes(60), "60 refused");
    CHECK(settings_factory_reset() == SETTINGS_RESET_OK, "reset failed");
    CHECK(auto_shutdown_get_minutes() == 0u, "reset did not turn auto-off back Off (%u)",
          auto_shutdown_get_minutes());
    CHECK(sound_light_buzzer_enabled(), "reset did not turn the buzzer back on");
    CHECK(sound_light_get_brightness() == SOUND_LIGHT_BRIGHTNESS_FULL,
          "reset did not restore full brightness");
}

static void test_the_default_record_is_accepted_by_its_owners(void)
{
    /* A device updated in the field boots on a record written by an older
     * build, whose System bytes are config_init_defaults()'s. Applying it and
     * capturing again must give back the same bytes: anything else would mean
     * the owner rejected the default, and every such device would write a
     * "corrected" record on its first press. */
    device_config_t def, back;
    config_init_defaults(&def);
    reset_ram_state();
    settings_store_apply(&def);
    back = def;
    settings_store_capture(&back);
    CHECK(back.auto_shutdown_mins == def.auto_shutdown_mins,
          "auto-off default %u came back as %u", def.auto_shutdown_mins, back.auto_shutdown_mins);
    CHECK(back.sound_enabled == def.sound_enabled,
          "sound default %u came back as %u", def.sound_enabled, back.sound_enabled);
    CHECK(back.display_brightness == def.display_brightness,
          "brightness default %u came back as %u", def.display_brightness, back.display_brightness);
    CHECK(memcmp(&def, &back, sizeof def) == 0, "the default record does not round-trip");
}

static void test_a_stored_value_that_is_not_an_option_is_the_safe_state(void)
{
    fresh_device();
    device_config_t cfg;
    config_init_defaults(&cfg);
    cfg.auto_shutdown_mins = 80;            /* not Off/5/15/30/60 */
    cfg.display_brightness = 7;             /* not a level           */
    CHECK(config_save(&cfg), "save failed");
    power_cycle_and_boot();
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK, "record not loaded");
    CHECK(auto_shutdown_get_minutes() == 0, "auto-off %u from a stored 80, expected Off",
          auto_shutdown_get_minutes());
    CHECK(sound_light_get_brightness() == SOUND_LIGHT_BRIGHTNESS_FULL,
          "brightness %u from a stored 7, expected full", sound_light_get_brightness());
}

/* The record every unit updated in the field boots on: written by a build
 * whose config_init_defaults() put 80 in display_brightness, 30 in
 * auto_shutdown_mins and 1 in sound_enabled — fields nothing applied. The
 * panel must stay at the full brightness it always had, the buzzer on, and
 * auto power-off OFF: nobody chose that 30, and applying it would switch
 * every updated unit off after 30 idle minutes. The first saved change
 * rewrites the record as this build's own (brightness 100, auto-off Off). */
static void test_a_record_from_before_these_settings_existed(void)
{
    fresh_device();
    device_config_t old;
    config_init_defaults(&old);
    old.display_brightness = 80;
    old.auto_shutdown_mins = 30;
    old.sound_enabled = 1;
    old.scope_ch1_vdiv = 6;                 /* and the user's own settings */
    CHECK(config_save(&old), "save failed");
    power_cycle_and_boot();
    CHECK(settings_store_get_status()->load_result == CONFIG_LOAD_OK,
          "an old v3 record no longer loads (\"%s\") — the layout changed",
          config_load_result_name(settings_store_get_status()->load_result));
    CHECK(scope_state_get()->ch1.vdiv_idx == 6, "the user's settings were lost");
    CHECK(sound_light_get_brightness() == SOUND_LIGHT_BRIGHTNESS_FULL,
          "an old record's 80 dimmed the panel to %u %%", sound_light_get_brightness());
    CHECK(sound_light_buzzer_enabled(), "an old record's sound 1 muted the buzzer");
    CHECK(auto_shutdown_get_minutes() == 0u,
          "an old record's unchosen 30 armed auto power-off (%u min)", auto_shutdown_get_minutes());

    /* The first saved change writes this build's record; it stays Off. */
    scope_state_get()->trigger.level = 42;
    CHECK(settings_store_flush(5000), "the first change after the update was not saved");
    power_cycle_and_boot();
    CHECK(auto_shutdown_get_minutes() == 0u, "auto-off came back as %u after the rewrite",
          auto_shutdown_get_minutes());
    CHECK(sound_light_get_brightness() == SOUND_LIGHT_BRIGHTNESS_FULL, "brightness after the rewrite");
    CHECK(scope_state_get()->trigger.level == 42 && scope_state_get()->ch1.vdiv_idx == 6,
          "the user's settings did not survive the rewrite");
}

/* The legacy rule keys on the brightness, not on the timeout: a record written
 * by this build carries a level, and its 30 min — the value a person picks in
 * the menu — must load as 30. */
static void test_a_chosen_timeout_survives_a_power_cycle(void)
{
    const uint8_t opts[] = { 5, 15, 30, 60 };
    for (size_t k = 0; k < sizeof opts; k++) {
        fresh_device();
        CHECK(auto_shutdown_set_minutes(opts[k]), "%u refused", opts[k]);
        CHECK(settings_store_flush(1000), "%u min was not saved", opts[k]);
        power_cycle_and_boot();
        CHECK(auto_shutdown_get_minutes() == opts[k], "a chosen %u min came back as %u",
              opts[k], auto_shutdown_get_minutes());
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * main
 * ═══════════════════════════════════════════════════════════════════ */

int main(void)
{
    printf("=== reset settings (SETTINGS_PERSIST_WRITES=%d) ===\n", SETTINGS_PERSIST_WRITES);

#if SETTINGS_PERSIST_WRITES
    run("reset erases the log and loads defaults", test_reset_erases_the_log_and_loads_defaults);
    run("reset of a short log costs one erase", test_reset_of_a_short_log_costs_one_erase);

    run("a torn header wedges the log and reset recovers it",
        test_a_torn_header_wedges_the_log_and_reset_recovers_it);
    run("a torn header at offset 0 is recovered", test_a_torn_header_at_offset_zero_is_recovered);
    run("a damaged header mid-log is recovered", test_a_damaged_header_mid_log_is_recovered);

    run("power-off right after a reset writes nothing",
        test_power_off_right_after_a_reset_writes_nothing);
    run("power-off flush after a reset on a wedged log lands",
        test_power_off_flush_after_a_reset_on_a_wedged_log_lands);
    run("saves after a reset cross sectors and compact",
        test_saves_after_a_reset_cross_sectors_and_compact);

    run("a reset cut between sectors leaves a working log",
        test_a_reset_cut_between_sectors_leaves_a_working_log);
    run("a reset cut inside an erase is finished by a second reset",
        test_a_reset_cut_inside_an_erase_is_finished_by_a_second_reset);
    run("a reset cut in the pre-program phase never resurrects",
        test_a_reset_cut_in_the_pre_program_phase_never_resurrects);
    run("a compaction cut between sectors leaves a working log",
        test_a_compaction_cut_between_sectors_leaves_a_working_log);
    run("the erase reports progress after every sector",
        test_the_erase_reports_progress_after_every_sector);
    run("a failed erase keeps the live settings", test_a_failed_erase_keeps_the_live_settings);

    run("a reset never leaves the settings region", test_a_reset_never_leaves_the_settings_region);
    run("a reset with no storage loads defaults and touches nothing",
        test_a_reset_with_no_storage_loads_defaults_and_touches_nothing);

    run("System settings survive a power cycle and reset to defaults",
        test_system_settings_survive_a_power_cycle_and_reset_to_defaults);
    run("a stored value that is not an option is the safe state",
        test_a_stored_value_that_is_not_an_option_is_the_safe_state);
    run("a record from before these settings existed",
        test_a_record_from_before_these_settings_existed);
    run("a chosen timeout survives a power cycle", test_a_chosen_timeout_survives_a_power_cycle);
#else
    run("a reset with writes disabled touches nothing",
        test_a_reset_with_writes_disabled_touches_nothing);
#endif
    run("result names are distinct", test_result_names_are_distinct);
    run("the default record is accepted by its owners",
        test_the_default_record_is_accepted_by_its_owners);

    printf("\n%d tests, %d failed\n", tests_run, tests_failed);
    if (tests_failed == 0) {
        printf("%d tests OK\n", tests_run);
    }
    free(model.mem);
    return tests_failed == 0 ? 0 : 1;
}
