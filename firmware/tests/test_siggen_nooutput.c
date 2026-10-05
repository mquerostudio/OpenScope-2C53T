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
#include "font_px.h"

static int failed = 0, checks = 0;
#define CHECK(cond, ...) do { checks++; if (!(cond)) { failed++;                 \
    printf("  FAIL (line %d): ", __LINE__); printf(__VA_ARGS__); printf("\n"); } \
} while (0)

/* Body of the test, run once per font family (main below). */
static int test_body(void)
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
    {
        const char *pop = NULL;
        CHECK(siggen_ui_key(BTN_OK, 1, &pop) == SIGGEN_KEY_POPUP && pop && strstr(pop, "build"),
              "OK without output must say why: %s", pop ? pop : "(none)");
        CHECK(fake_dac.starts == 0, "OK key started the DAC");
    }
    CHECK(strcmp(siggen_ui_output_note(), "off in this build") == 0,
          "output note in a build without output: %s", siggen_ui_output_note());
    /* This variant has the widest hint ("... OK: none"); drawn at x = 4, the
     * note at x = 170. */
    unsigned hint_max = font_px(siggen_ui_hint(), &font_small);
    siggen_set_waveform(SIGGEN_SQUARE);
    for (int r = 0; r < SIGGEN_ROW_COUNT; r++) {
        unsigned px = font_px(siggen_ui_hint(), &font_small);
        if (px > hint_max) hint_max = px;
        siggen_ui_row_step(+1);
    }
    CHECK(hint_max <= SIGGEN_HINT_MAX_PX, "widest hint %u px", hint_max);
    CHECK(font_px(siggen_ui_output_note(), &font_small) <= 150u, "N/A note too wide");
    printf("  widest hint %u px, N/A note %u px\n", hint_max,
           font_px(siggen_ui_output_note(), &font_small));
    siggen_set_frequency(440.0f);
    CHECK(siggen_plan_ok() && siggen_actual_mhz() > 0u, "plan must still be computed");
    printf("=== %d checks, %d failed ===\n", checks, failed);
    return failed ? 1 : 0;
}

int main(void)
{
    return font_test_each_family(test_body);
}
