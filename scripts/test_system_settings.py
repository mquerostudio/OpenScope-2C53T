#!/usr/bin/env python3
"""Build and run the System-menu host tests (UX phase 1, pieces 4/12/13),
then prove they can fail.

WHAT IT RUNS
------------
  firmware/tests/test_settings_reset.c  Reset settings (settings_factory_reset,
      config_erase_log) against a power-cut NOR model: the issue-#57 wedge,
      the reset as its way out, cuts inside the reset itself. Built twice:
      SETTINGS_PERSIST_WRITES=1 (the shipping default) and =0 (the build that
      must not erase either). Also the System fields in the record.
  firmware/tests/test_auto_shutdown.c  The auto power-off idle timer (pure):
      never early, once per idle, Off / unknown never fire, inhibitors hold it
      off and restart the window, tick-counter wrap.
  firmware/tests/test_sound_light.c  Sound and light (pure half): buzzer
      on/off, backlight levels, unknown values never dim, PWM compare mapping.

WHY THE MUTATIONS
-----------------
Same method as test_usb_evidence.py / test_cal_backup.py: a guard test passes
whether or not the guard does anything. Each mutation copies one source file,
weakens one guarantee, rebuilds, and REQUIRES the suite to go red. A target
string that is no longer found exactly once fails this suite loudly (the code
was refactored and the mutation must be re-aimed), and so does a mutant that
does not compile: a build failure proves nothing about the guard.
"""

from __future__ import annotations

import shutil
import subprocess
import sys
import tempfile
import unittest
from dataclasses import dataclass
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
FW = REPO / "firmware"

BASE_CFLAGS = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O1"]
MUTANT_CFLAGS = ["-std=c11", "-Wall", "-Wextra", "-O1"]   # a mutant may leave an unused name
INCLUDES = ("src/util", "src/drivers", "src/ui", "src/dsp")


@dataclass(frozen=True)
class Suite:
    test: str                       # firmware-relative test source
    srcs: tuple[str, ...]           # firmware-relative units under test
    defines: tuple[str, ...] = ()


# Must match the Makefile rules of the same names.
SETTINGS_RESET_SRCS = (
    "src/util/config.c",
    "src/util/settings_store.c",
    "src/drivers/flash_regions.c",
    "src/ui/theme.c",
    "src/ui/scope_state.c",
    "src/ui/scope_cal.c",
    "src/ui/scope_timebase.c",
    "src/util/auto_shutdown.c",
    "src/util/sound_light.c",
)

SUITES = {
    "settings_reset": Suite("tests/test_settings_reset.c", SETTINGS_RESET_SRCS,
                            ("-DSETTINGS_PERSIST_WRITES=1",)),
    "auto_shutdown": Suite("tests/test_auto_shutdown.c", ("src/util/auto_shutdown.c",)),
    "sound_light": Suite("tests/test_sound_light.c", ("src/util/sound_light.c",)),
    # The write-path tests (and their helpers) are compiled out of this build.
    "settings_reset_nowrite": Suite("tests/test_settings_reset.c", SETTINGS_RESET_SRCS,
                                    ("-DSETTINGS_PERSIST_WRITES=0", "-Wno-unused-function")),
}


class BuildFailed(Exception):
    """A mutant that does not compile proves nothing about the guard."""


@dataclass(frozen=True)
class Mutation:
    """One guarantee, weakened. `suite` must exit non-zero against it."""

    name: str
    suite: str
    file: str                       # firmware-relative
    old: str
    new: str


MUTATIONS: tuple[Mutation, ...] = (
    Mutation(
        name="reset erases nothing -> the #57 wedge survives the reset",
        suite="settings_reset",
        file="src/util/config.c",
        old="        flash_region_status_t st = flash_region_erase(CONFIG_REGION, off,\n"
            "                                                      FLASH_REGION_SECTOR_SIZE);",
        new="        flash_region_status_t st = FLASH_REGION_OK; (void)off;",
    ),
    Mutation(
        name="reset erases bottom-up (flash_region_reset) -> a cut reset boots on defaults "
             "over old records (#58's resurrection)",
        suite="settings_reset",
        file="src/util/config.c",
        old="    for (uint32_t off = r->length; off >= FLASH_REGION_SECTOR_SIZE; ) {\n"
            "        off -= FLASH_REGION_SECTOR_SIZE;\n"
            "        flash_region_status_t st = flash_region_erase(CONFIG_REGION, off,\n"
            "                                                      FLASH_REGION_SECTOR_SIZE);",
        new="    for (uint32_t off = r->length; off >= FLASH_REGION_SECTOR_SIZE; off = 0) {\n"
            "        flash_region_status_t st = flash_region_reset(CONFIG_REGION);",
    ),
    Mutation(
        name="reset leaves the old saved image as 'what flash holds' -> the power-off "
             "flush writes a record after every reset",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="    g_saved = g_live;\n    g_write_blocked = false;\n    config_autosave_done(&g_auto);\n\n"
            "    return result;",
        new="    g_write_blocked = false;\n    config_autosave_done(&g_auto);\n\n    return result;",
    ),
    Mutation(
        name="reset keeps a change that was still settling -> service() writes it after the reset",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="    g_write_blocked = false;\n    config_autosave_done(&g_auto);\n\n    return result;",
        new="    g_write_blocked = false;\n\n    return result;",
    ),
    Mutation(
        name="reset does not load defaults into the live state",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="    config_init_defaults(&g_live);\n    settings_store_apply(&g_live);",
        new="    settings_store_capture(&g_live);",
    ),
    Mutation(
        name="a failed erase still loads defaults -> the person sees a reset that did not happen",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="        memset(&g_saved, 0, sizeof g_saved);\n        g_write_blocked = false;\n"
            "        return SETTINGS_RESET_ERASE_FAILED;",
        new="        result = SETTINGS_RESET_ERASE_FAILED;",
    ),
    Mutation(
        name="a failed erase is not written back -> the kept settings are lost at the next boot",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="        memset(&g_saved, 0, sizeof g_saved);\n        g_write_blocked = false;\n"
            "        return SETTINGS_RESET_ERASE_FAILED;",
        new="        g_write_blocked = false;\n        return SETTINGS_RESET_ERASE_FAILED;",
    ),
    Mutation(
        name="a stored auto-off value is not applied at boot",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="    (void)auto_shutdown_set_minutes(cfg->auto_shutdown_mins);",
        new="",
    ),
    Mutation(
        name="auto-off is not captured -> a change never reaches the record",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="    cfg->auto_shutdown_mins = auto_shutdown_get_minutes();",
        new="",
    ),
    Mutation(
        name="inhibitor ignored -> powers off while a host holds the port open",
        suite="auto_shutdown",
        file="src/util/auto_shutdown.c",
        old="    if (s_minutes == 0u || inhibited) {",
        new="    if (s_minutes == 0u) {",
    ),
    Mutation(
        name="Off / inhibited does not restart the window -> fires the instant an "
             "inhibitor clears",
        suite="auto_shutdown",
        file="src/util/auto_shutdown.c",
        old="        s_last_ms = now_ms;\n        return false;\n    }\n    if (s_fired) {",
        new="        return false;\n    }\n    if (s_fired) {",
    ),
    Mutation(
        name="fires on every tick after the timeout, not once",
        suite="auto_shutdown",
        file="src/util/auto_shutdown.c",
        old="        s_fired = true;\n        return true;",
        new="        return true;",
    ),
    Mutation(
        name="an unknown stored value arms the timer",
        suite="auto_shutdown",
        file="src/util/auto_shutdown.c",
        old="    if (option_index(minutes) < 0) {\n        s_minutes = 0u;",
        new="    if (0) {\n        s_minutes = 0u;",
    ),
    Mutation(
        name="fires one tick late (> instead of >=)",
        suite="auto_shutdown",
        file="src/util/auto_shutdown.c",
        old="    if ((uint32_t)(now_ms - s_last_ms) >= timeout_ms()) {",
        new="    if ((uint32_t)(now_ms - s_last_ms) > timeout_ms()) {",
    ),
    Mutation(
        name="deadline compare is not wrap-safe",
        suite="auto_shutdown",
        file="src/util/auto_shutdown.c",
        old="    if ((uint32_t)(now_ms - s_last_ms) >= timeout_ms()) {",
        new="    if (now_ms >= s_last_ms + timeout_ms()) {",
    ),
    Mutation(
        name="a press does not re-arm after firing",
        suite="auto_shutdown",
        file="src/util/auto_shutdown.c",
        old="    s_last_ms = now_ms;\n    s_fired = false;",
        new="    s_last_ms = now_ms;",
    ),
    Mutation(
        name="a stored brightness is not applied at boot",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="    (void)sound_light_set_brightness(cfg->display_brightness);",
        new="",
    ),
    Mutation(
        name="the buzzer setting is not captured -> 'Sound off' never reaches the record",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="    cfg->sound_enabled      = sound_light_buzzer_enabled() ? 1u : 0u;",
        new="",
    ),
    Mutation(
        name="a non-level brightness is kept -> an old record's 80 dims every panel",
        suite="sound_light",
        file="src/util/sound_light.c",
        old="    if (level_index(percent) < 0) {\n        s_brightness = SOUND_LIGHT_BRIGHTNESS_FULL;",
        new="    if (0) {\n        s_brightness = SOUND_LIGHT_BRIGHTNESS_FULL;",
    ),
    Mutation(
        name="a non-level brightness is kept (seen through the store and an old record)",
        suite="settings_reset",
        file="src/util/sound_light.c",
        old="    if (level_index(percent) < 0) {\n        s_brightness = SOUND_LIGHT_BRIGHTNESS_FULL;",
        new="    if (0) {\n        s_brightness = SOUND_LIGHT_BRIGHTNESS_FULL;",
    ),
    Mutation(
        name="brightness step wraps -> one press past brightest jumps to dimmest",
        suite="sound_light",
        file="src/util/sound_light.c",
        old="    if (dir > 0 && i < (int)SOUND_LIGHT_BRIGHTNESS_LEVELS - 1) i++;",
        new="    if (dir > 0) i = (i + 1) % (int)SOUND_LIGHT_BRIGHTNESS_LEVELS;",
    ),
    Mutation(
        name="100 % is one count short of the period -> PB8 glitches low every period",
        suite="sound_light",
        file="src/util/sound_light.c",
        old="    if (percent >= 100u) return period_counts;",
        new="    if (percent >= 100u) return (uint16_t)(period_counts - 1u);",
    ),
    Mutation(
        name="the buzzer powers on muted",
        suite="sound_light",
        file="src/util/sound_light.c",
        old="static bool    s_muted;",
        new="static bool    s_muted = true;",
    ),
    Mutation(
        name="writes-disabled build erases anyway",
        suite="settings_reset_nowrite",
        file="src/util/settings_store.c",
        old="    if (!config_persist_stats()->writes_enabled) {\n"
            "        result = SETTINGS_RESET_WRITES_DISABLED;\n    } else if",
        new="    if",
    ),
)


def build_and_run(suite_name: str, workdir: Path,
                  replace: tuple[str, str] | None = None,
                  cflags: list[str] | None = None) -> subprocess.CompletedProcess:
    suite = SUITES[suite_name]
    sources = []
    for rel in (suite.test, *suite.srcs):
        if replace is not None and rel == replace[0]:
            mutated = workdir / Path(rel).name
            mutated.write_text(replace[1])
            sources.append(str(mutated))
        else:
            sources.append(str(FW / rel))
    binary = workdir / f"t_{suite_name}"
    cmd = ["gcc", *(cflags or BASE_CFLAGS), *suite.defines]
    for inc in INCLUDES:
        cmd += ["-I", str(FW / inc)]
    cmd += [*sources, "-o", str(binary)]
    built = subprocess.run(cmd, capture_output=True, text=True)
    if built.returncode != 0:
        raise BuildFailed(built.stderr)
    return subprocess.run([str(binary)], capture_output=True, text=True, timeout=300)


class TestSystemSettings(unittest.TestCase):
    def test_sources_present(self):
        for suite in SUITES.values():
            for rel in (suite.test, *suite.srcs):
                self.assertTrue((FW / rel).is_file(), f"missing {rel}")

    def test_suites_pass(self):
        for name in SUITES:
            with self.subTest(suite=name):
                with tempfile.TemporaryDirectory() as tmp:
                    proc = build_and_run(name, Path(tmp))
                self.assertEqual(proc.returncode, 0,
                                 f"{name} failed:\n{proc.stdout}\n{proc.stderr}")
                self.assertIn("tests OK", proc.stdout, f"{name} printed no OK line")

    def test_mutations_are_caught(self):
        for m in MUTATIONS:
            with self.subTest(mutation=m.name):
                base = (FW / m.file).read_text()
                self.assertEqual(base.count(m.old), 1,
                                 f"mutation string not found exactly once (refactor?): {m.name}")
                mutated = base.replace(m.old, m.new, 1)
                self.assertNotEqual(mutated, base, "replacement was a no-op")
                with tempfile.TemporaryDirectory() as tmp:
                    try:
                        proc = build_and_run(m.suite, Path(tmp), (m.file, mutated),
                                             MUTANT_CFLAGS)
                    except BuildFailed as exc:
                        self.fail(f"mutant '{m.name}' does not compile, so it proves "
                                  f"nothing:\n{exc}")
                self.assertNotEqual(
                    proc.returncode, 0,
                    f"mutation '{m.name}' did NOT make {m.suite} fail - the guard is not "
                    f"tested.\n{proc.stdout}")


if __name__ == "__main__":
    if shutil.which("gcc") is None:
        # run_tests.py reports this form as a skip, by name, rather than a pass.
        print("skipped 'gcc not found: the system-settings host tests cannot run'")
        sys.exit(0)
    unittest.main(verbosity=2)
