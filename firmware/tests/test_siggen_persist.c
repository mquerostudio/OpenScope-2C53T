/*
 * Signal generator settings through the REAL settings_store.c capture/apply
 * (the code that runs on the device), not just signal_gen.c's packing.
 * Same link set as test_config_persist, plus the generator and a recording
 * DAC double. Run with `make test-siggen`.
 *
 * Mutants (each turned this red, 2026-10-02): M9 delete the
 * siggen_persist_get() call in settings_store_capture(); M10 delete the
 * siggen_persist_set() call in settings_store_apply().
 */
#include <stdio.h>
#include <string.h>
#include <math.h>

#include "config.h"
#include "settings_store.h"
#include "signal_gen.h"
#include "fake_dac_output.h"
#include "ui.h"
#include "flash_regions.h"

/* settings_store_init() binds the W25Q; this test never calls it, but the
 * symbol must exist. With nothing bound, loads report NO_STORAGE (defaults). */
flash_region_status_t flash_regions_bind_w25q(void) { return FLASH_REGION_ERR_NOT_INIT; }

volatile bool     math_enabled  = false;
volatile uint8_t  math_op       = 0;
volatile uint8_t  meter_submode = 0;
volatile uint8_t  meter_layout  = 0;

static int failed = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++;                 \
    printf("  FAIL (line %d): ", __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

static void boot_like_main(void)
{
    fake_dac_reset();
    siggen_config_t c;
    memset(&c, 0, sizeof c);
    c.waveform = SIGGEN_SINE; c.frequency_hz = 1000.0f; c.amplitude_vpp = 3.3f;
    c.offset_v = 0.0f; c.duty_cycle_pct = 50;
    siggen_init(&c);
}

static void test_untouched_boot_sees_no_change(void)
{
    printf("[store] a defaulted boot that changes nothing has nothing to write\n");
    boot_like_main();
    (void)settings_store_load_and_apply();          /* no storage bound: defaults */
    uint32_t before = settings_store_get_status()->changes_seen;
    settings_store_note_change(1000u);
    CHECK(settings_store_get_status()->changes_seen == before,
          "siggen capture differs from the default image: a write per boot");
}

static void test_capture_then_apply_restores(void)
{
    printf("[store] capture -> record -> apply restores the generator\n");
    boot_like_main();
    (void)settings_store_load_and_apply();
    siggen_set_waveform(SIGGEN_PULSE);
    siggen_set_duty_cycle(20);
    siggen_set_freq_dhz(4321u);                     /* 432.1 Hz */
    siggen_set_amplitude(0.7f);
    siggen_set_offset(0.4f);

    device_config_t cfg;
    config_init_defaults(&cfg);
    settings_store_capture(&cfg);
    CHECK(config_validate(&cfg), "captured record does not validate");

    uint8_t buf[sizeof cfg];
    CHECK(config_serialize(&cfg, buf, sizeof buf) == sizeof cfg, "serialize");
    device_config_t back;
    CHECK(config_deserialize(&back, buf, sizeof buf), "deserialize");

    boot_like_main();                                /* power cycle */
    settings_store_apply(&back);
    const siggen_config_t *c = siggen_get_config();
    CHECK(c->waveform == SIGGEN_PULSE, "waveform %d", (int)c->waveform);
    CHECK(c->duty_cycle_pct == 20, "duty %u", (unsigned)c->duty_cycle_pct);
    CHECK(siggen_get_freq_dhz() == 4321u, "frequency %u dHz", (unsigned)siggen_get_freq_dhz());
    CHECK(fabsf(c->amplitude_vpp - 0.7f) < 1e-6f, "amplitude %f", (double)c->amplitude_vpp);
    CHECK(fabsf(c->offset_v - 0.4f) < 1e-6f, "offset %f", (double)c->offset_v);
    CHECK(!c->output_enabled && fake_dac.starts == 0, "apply switched the output on");

    /* And capture of the restored state is the same record (no spurious write). */
    device_config_t again = back;
    settings_store_capture(&again);
    CHECK(memcmp(&again, &back, sizeof again) == 0, "restored state captures differently");
}

int main(void)
{
    printf("=== siggen persistence through settings_store ===\n");
    test_untouched_boot_sees_no_change();
    test_capture_then_apply_restores();
    printf("=== %d checks, %d failed ===\n", checks, failed);
    return failed ? 1 : 0;
}
