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
  firmware/tests/test_power_off.c  The orderly power-off's decisions (pure):
      external power and a USB host hold auto power-off off; after PC9 LOW
      the tail never resets while POWER is held, resets after a POWER hold on
      external power, resumes after an auto power-off.

  firmware/src/tasks/system_ctl.c is device glue (FreeRTOS, PC8/PC9) and is not
  linked on the host, so its power-off tail and its holds are checked as TEXT
  (system_ctl_glue_problems), with text mutations that must be caught; so is
  the backlight upkeep it runs on every pass (backlight_reassert()). The
  failure that check exists for shipped once: `GPIOC->clr = (1U << 9);` then a
  bare `while (1) { }` on the priority-4 input task, which in GUEST_BUILD (no
  watchdog armed) left a unit on USB on "Goodbye!" with its console dead.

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

import re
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
INCLUDES = ("src/util", "src/drivers", "src/ui", "src/dsp", "src/fonts", "tests")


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
    # settings_store.c owns the siggen block since the ux/leaf-siggen merge
    "src/dsp/signal_gen.c",
    "src/dsp/siggen_plan.c",
    "tests/fake_dac_output.c",
    # display_font / display_icons (Menu > Display > Font, Icons) since 2026-10-05
    "src/ui/ui_style.c",
)

SUITES = {
    "settings_reset": Suite("tests/test_settings_reset.c", SETTINGS_RESET_SRCS,
                            ("-DSETTINGS_PERSIST_WRITES=1",)),
    "auto_shutdown": Suite("tests/test_auto_shutdown.c", ("src/util/auto_shutdown.c",)),
    "sound_light": Suite("tests/test_sound_light.c", ("src/util/sound_light.c",)),
    "power_off": Suite("tests/test_power_off.c", ("src/util/power_off.c",)),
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
        name="compaction erases bottom-up (flash_region_reset) -> a cut compaction boots on "
             "defaults over old records and resurrects one later (#58)",
        suite="settings_reset",
        file="src/util/config.c",
        old="        flash_region_status_t rst = erase_log_top_down();",
        new="        flash_region_status_t rst = flash_region_reset(CONFIG_REGION);",
    ),
    Mutation(
        name="no progress call between erased sectors -> an armed watchdog can fire mid-reset",
        suite="settings_reset",
        file="src/util/config.c",
        old="        config_erase_progress();",
        new="",
    ),
    Mutation(
        name="reset leaves the old saved image as 'what flash holds' -> the power-off "
             "flush writes a record after every reset",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="    g_saved = g_live;\n    config_autosave_done(&g_auto);\n\n    return result;",
        new="    config_autosave_done(&g_auto);\n\n    return result;",
    ),
    Mutation(
        name="reset keeps a change that was still settling -> service() writes it after the reset",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="    g_saved = g_live;\n    config_autosave_done(&g_auto);\n\n    return result;",
        new="    g_saved = g_live;\n\n    return result;",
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
        old="    (void)auto_shutdown_set_minutes(owned_record ? cfg->auto_shutdown_mins : 0u);",
        new="    (void)owned_record;",
    ),
    Mutation(
        name="a pre-2026-10-02 record's unchosen 30 arms auto power-off on every updated unit",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="    (void)auto_shutdown_set_minutes(owned_record ? cfg->auto_shutdown_mins : 0u);",
        new="    (void)owned_record; (void)auto_shutdown_set_minutes(cfg->auto_shutdown_mins);",
    ),
    Mutation(
        name="the auto-off default is 30 again -> a fresh or reset unit powers itself off",
        suite="settings_reset",
        file="src/util/config.c",
        old="    cfg->auto_shutdown_mins = 0;    /* Off (auto_shutdown.h). Was 30 until",
        new="    cfg->auto_shutdown_mins = 30;   /* Off (auto_shutdown.h). Was 30 until",
    ),
    Mutation(
        name="auto-off is not captured -> a change never reaches the record",
        suite="settings_reset",
        file="src/util/settings_store.c",
        old="    cfg->auto_shutdown_mins = auto_shutdown_get_minutes();",
        new="",
    ),
    Mutation(
        name="inhibitor ignored -> powers off on external power / with a USB host attached",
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
        name="`autooff 10` (not an option) is accepted",
        suite="auto_shutdown",
        file="src/util/auto_shutdown.c",
        old="    if (v > 255u || option_index((uint8_t)v) < 0) return false;",
        new="    if (v > 255u) return false;",
    ),
    Mutation(
        name="`autooff 5x` (trailing junk) is accepted",
        suite="auto_shutdown",
        file="src/util/auto_shutdown.c",
        old="    if (s[n] != '\\0' && s[n] != ' ') return false;",
        new="",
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
        old="    const bool owned_record = sound_light_set_brightness(cfg->display_brightness);",
        new="    const bool owned_record = true;",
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
        name="the tail resets while POWER is still held -> on battery the unit boots back on "
             "under the finger",
        suite="power_off",
        file="src/util/power_off.c",
        old="        if (power_key_down && (uint32_t)(now_ms - t->since_ms) < POWER_OFF_KEY_WAIT_MAX_MS) {",
        new="        if (0) {",
    ),
    Mutation(
        name="a stuck POWER key holds the tail for ever (the wedge again)",
        suite="power_off",
        file="src/util/power_off.c",
        old="        if (power_key_down && (uint32_t)(now_ms - t->since_ms) < POWER_OFF_KEY_WAIT_MAX_MS) {",
        new="        if (power_key_down) {",
    ),
    Mutation(
        name="the rail grace runs from PC9 LOW, not from the POWER release",
        suite="power_off",
        file="src/util/power_off.c",
        old="        t->since_ms = now_ms;            /* the grace runs from the release */",
        new="",
    ),
    Mutation(
        name="no rail grace -> decides before a battery rail has had time to go",
        suite="power_off",
        file="src/util/power_off.c",
        old="    if ((uint32_t)(now_ms - t->since_ms) < POWER_OFF_RAIL_GRACE_MS) {\n"
            "        return POWER_OFF_WAIT;\n    }\n",
        new="",
    ),
    Mutation(
        name="auto power-off on external power resets instead of resuming",
        suite="power_off",
        file="src/util/power_off.c",
        old="    return (t->cause == (uint8_t)POWER_OFF_BY_KEY) ? POWER_OFF_RESET : POWER_OFF_RESUME;",
        new="    return POWER_OFF_RESET;",
    ),
    Mutation(
        name="charging does not hold auto power-off",
        suite="power_off",
        file="src/util/power_off.c",
        old="    return h->external_power || h->usb_host ||",
        new="    return h->usb_host ||",
    ),
    Mutation(
        name="an enumerated USB host does not hold auto power-off",
        suite="power_off",
        file="src/util/power_off.c",
        old="    return h->external_power || h->usb_host ||",
        new="    return h->external_power ||",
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


SYSTEM_CTL = "src/tasks/system_ctl.c"
PC9_LOW = "GPIOC->clr = (1U << 9);"
EMPTY_SPIN_RE = re.compile(r"(?:while\s*\(\s*1\s*\)|for\s*\(\s*;\s*;\s*\))\s*(?:\{\s*\}|;)")


def function_body(text: str, signature: str) -> str | None:
    """The body of the function whose definition starts with `signature`
    (this file's style: the closing brace sits alone in column 0)."""
    at = text.find(signature)
    if at < 0:
        return None
    end = text.find("\n}\n", at)
    return text[at:end + 2] if end >= 0 else None


def system_ctl_glue_problems(text: str) -> list[str]:
    """What is wrong with system_ctl.c's power-off tail and holds, as text.

    The tail after PC9 LOW must poll (vTaskDelay, so lower-priority tasks
    keep running), check in with the health monitor, ask power_off_tail_step,
    end a POWER hold in NVIC_SystemReset, and re-raise PC9 when it resumes. Its
    only empty spins are the ones right after NVIC_SystemReset(). The holds
    must include charging and an enumerated USB host."""
    problems = []
    if text.count(PC9_LOW) != 1:
        return [f"expected exactly one `{PC9_LOW}` in {SYSTEM_CTL}, found {text.count(PC9_LOW)}"]
    seq = function_body(text, "static void power_off_sequence(")
    if seq is None or PC9_LOW not in seq:
        return ["power_off_sequence() not found, or PC9 LOW is not in it"]
    tail = seq[seq.index(PC9_LOW) + len(PC9_LOW):]
    for needle, why in (
        ("vTaskDelay(", "the tail must poll with vTaskDelay, not spin"),
        ("health_checkin_self();", "the tail must keep checking in (non-GUEST watchdog)"),
        ("power_off_tail_step(", "the tail must ask power_off_tail_step() what to do"),
        ("NVIC_SystemReset();", "the tail must end a POWER hold in NVIC_SystemReset()"),
        ("GPIOC->scr = (1U << 9);", "a resumed auto power-off must raise PC9 again"),
    ):
        if needle not in tail:
            problems.append(f"after PC9 LOW: missing `{needle}` ({why})")
    for m in EMPTY_SPIN_RE.finditer(tail):
        before = tail[:m.start()].rstrip().splitlines()
        if not before or before[-1].strip() != "NVIC_SystemReset();":
            problems.append(f"after PC9 LOW: an empty spin `{m.group(0)}` that does not follow "
                            "NVIC_SystemReset() (in GUEST_BUILD nothing ever ends it)")
    spo = function_body(text, "void system_power_off(void)")
    if spo is None or "NVIC_SystemReset();" not in spo:
        problems.append("system_power_off() must end in NVIC_SystemReset(), it is noreturn")
    sync = function_body(text, "static void sync_hw(void)")
    if sync is None or "backlight_reassert();" not in sync:
        problems.append("sync_hw() must call backlight_reassert() on every pass (PB8's mode "
                        "shares GPIOB->cfghr with drivers that RMW it from other tasks)")
    holds = function_body(text, "static bool power_off_inhibited(void)")
    if holds is None:
        problems.append("power_off_inhibited() not found")
    else:
        for needle in ("battery_is_charging()", "usb_debug_connected()", "power_off_auto_held("):
            if needle not in holds:
                problems.append(f"power_off_inhibited(): missing `{needle}`")
    return problems


@dataclass(frozen=True)
class TextMutation:
    name: str
    old: str
    new: str


GLUE_MUTATIONS: tuple[TextMutation, ...] = (
    TextMutation("the shipped wedge: a bare spin right after PC9 LOW",
                 PC9_LOW + "\n", PC9_LOW + "\n    while (1) { }\n"),
    TextMutation("the tail never resets",
                 "            NVIC_SystemReset();\n            for (;;) { }",
                 "            for (;;) { }"),
    TextMutation("a resumed auto power-off leaves PC9 LOW (an unplug later cuts the unit)",
                 "            GPIOC->scr = (1U << 9);\n", ""),
    TextMutation("no health check-in in the tail",
                 "        health_checkin_self();\n", ""),
    TextMutation("charging is not a hold",
                 "battery_is_charging() != 0u", "false"),
    TextMutation("PB8's mode is never re-asserted after another driver's cfghr RMW",
                 "    backlight_reassert();\n", ""),
    TextMutation("an enumerated USB host is not a hold",
                 ".usb_host       = usb_debug_connected(),", ".usb_host       = false,"),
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
    cmd += [*sources, "-lm", "-o", str(binary)]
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


class TestSystemCtlGlue(unittest.TestCase):
    """system_ctl.c's power-off tail, holds and backlight upkeep, checked as text
    (see the module docstring)."""

    @classmethod
    def setUpClass(cls):
        cls.text = (FW / SYSTEM_CTL).read_text()

    def test_glue_is_sound(self):
        self.assertEqual(system_ctl_glue_problems(self.text), [])

    def test_glue_mutations_are_caught(self):
        for m in GLUE_MUTATIONS:
            with self.subTest(mutation=m.name):
                self.assertEqual(self.text.count(m.old), 1,
                                 f"mutation string not found exactly once (refactor?): {m.name}")
                mutated = self.text.replace(m.old, m.new, 1)
                self.assertNotEqual(system_ctl_glue_problems(mutated), [],
                                    f"text mutation '{m.name}' was NOT caught")

    def test_input_task_hands_the_display_queue_over(self):
        main = (FW / "src/main.c").read_text()
        self.assertIn("system_idle_service(xDisplayQueue);", main,
                      "a resumed auto power-off needs the display queue to hand the screen back")


if __name__ == "__main__":
    if shutil.which("gcc") is None:
        # run_tests.py reports this form as a skip, by name, rather than a pass.
        print("skipped 'gcc not found: the system-settings host tests cannot run'")
        sys.exit(0)
    unittest.main(verbosity=2)
