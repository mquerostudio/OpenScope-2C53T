/*
 * The generator with its output compiled out (SIGGEN_OUTPUT_ENABLE=0): the
 * model, plan and form still work, OK is refused and says so, and the DAC is
 * never started. Run with `make test-siggen`.
 *
 * Mutants (each turned this red, 2026-10-02): M11 siggen_output_available()
 * returns true regardless of the flag; M13 the hint keeps offering "OK out"
 * in a build without output.
 */
#include <stdio.h>
#include <string.h>

#include "signal_gen.h"
#include "siggen_ui.h"
#include "fake_dac_output.h"

static int failed = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++;                 \
    printf("  FAIL (line %d): ", __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

int main(void)
{
    printf("=== siggen with output compiled out ===\n");
    fake_dac_reset();
    siggen_init(NULL);
    CHECK(!siggen_output_available(), "output must report unavailable");
    siggen_enable(true);
    CHECK(fake_dac.starts == 0, "DAC started in a build without output");
    CHECK(!siggen_get_config()->output_enabled, "model claims ON");
    siggen_ui_toggle_output();
    CHECK(fake_dac.starts == 0 && !siggen_get_config()->output_enabled, "OK started it");
    CHECK(strstr(siggen_ui_hint(), "none") != NULL || strstr(siggen_ui_hint(), "no output") != NULL,
          "hint must not offer OK: %s", siggen_ui_hint());
    siggen_set_frequency(440.0f);
    CHECK(siggen_plan_ok() && siggen_actual_mhz() > 0u, "plan must still be computed");
    printf("=== %d checks, %d failed ===\n", checks, failed);
    return failed ? 1 : 0;
}
