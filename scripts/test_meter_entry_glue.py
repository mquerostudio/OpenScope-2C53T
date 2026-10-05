#!/usr/bin/env python3
"""The meter transition's device glue, checked as TEXT, with text mutations
that must be caught.

fpga.c is FreeRTOS + USART2 + GPIO and is not linked on the host, so the
guarantees below are read from the source, the way test_system_settings.py
reads system_ctl.c's power-off tail:

  H.  A meter transition blocks its caller for ~1.4 s, up to ~4.7 s on a SoC
      wake timeout (3000 ms wait + 200 ms settle + 5 x 300 ms selector tries).
      The health monitor starves the IWDG for a registered task silent longer
      than 2 s, and the input task is registered. Both poll loops of the
      transition -- fpga_meter_wait_for_soc() and the selector's echo wait in
      fpga_send_selector_confirmed() -- must check in on every iteration.

  M.  MENU closing into the meter (and a settings reset while in it) runs the
      meter's entry transition through meter_ui_enter_function(): menu_tree.c
      only marks it owed, input_handler.c runs it AFTER queueing the repaint;
      the wrapper waits (meter_entry_step, host-tested in test_meter_tier.c)
      on the scan and the busy flag, checks in while it waits, reads
      meter_submode after the wait, and calls meter_ui_transition_done()
      after the transition on every path, so keys queued during the ~1.4 s
      block are dropped as STALE instead of starting blind transitions.

Each mutation weakens one guarantee in a copy of the text and REQUIRES the
checker to report it. A mutation whose target is no longer found exactly once
fails loudly: the code was refactored and the mutation must be re-aimed.
"""

from __future__ import annotations

import re
import sys
import unittest
from dataclasses import dataclass
from pathlib import Path

FW = Path(__file__).resolve().parent.parent / "firmware"
FPGA_C = "src/drivers/fpga.c"

CHECKIN = "fpga_meter_transition_checkin();"


def function_body(text: str, signature: str) -> str | None:
    """The body of the function whose definition starts with `signature`
    (the closing brace sits alone in column 0)."""
    at = text.find(signature)
    if at < 0:
        return None
    end = text.find("\n}\n", at)
    return text[at:end + 2] if end >= 0 else None


def loop_bodies(body: str, header_re: str) -> list[str]:
    """The brace-matched bodies of every loop whose header matches."""
    out = []
    for m in re.finditer(header_re, body):
        open_at = body.find("{", m.end())
        if open_at < 0:
            continue
        depth = 0
        for i in range(open_at, len(body)):
            if body[i] == "{":
                depth += 1
            elif body[i] == "}":
                depth -= 1
                if depth == 0:
                    out.append(body[open_at:i + 1])
                    break
    return out


def fpga_checkin_problems(text: str) -> list[str]:
    problems = []
    helper = function_body(text, "static void fpga_meter_transition_checkin(void)")
    if helper is None:
        return ["fpga_meter_transition_checkin() not found"]
    if "health_checkin_current();" not in helper:
        problems.append("fpga_meter_transition_checkin() does not call health_checkin_current()")
    if "taskSCHEDULER_RUNNING" not in helper:
        problems.append("fpga_meter_transition_checkin() must skip the check-in before the "
                        "scheduler runs (main() enters the meter at boot)")
    for sig, loop_re, what in (
        ("static void fpga_meter_wait_for_soc(",
         r"while\s*\(\s*waited\s*<\s*FPGA_METER_SOC_WAKE_TIMEOUT_MS\s*\)",
         "the SoC wake wait (up to 3 s)"),
        ("static void fpga_send_selector_confirmed(",
         r"while\s*\(\s*waited\s*<\s*FPGA_METER_SELECTOR_ECHO_WAIT_MS\s*\)",
         "the selector echo wait (up to 5 x 300 ms)"),
    ):
        body = function_body(text, sig)
        if body is None:
            problems.append(f"{sig.split()[-1]}) not found")
            continue
        loops = loop_bodies(body, loop_re)
        if len(loops) != 1:
            problems.append(f"{what}: expected one poll loop in {sig.split()[-1]}), found {len(loops)}")
            continue
        if CHECKIN not in loops[0]:
            problems.append(f"{what}: the poll loop never checks in with the health monitor "
                            "(a wake timeout outlasts its 2 s deadline)")
    return problems


MENU_TREE = "src/ui/menu_tree.c"
INPUT_HANDLER = "src/tasks/input_handler.c"
METER_UI = "src/ui/meter_ui.c"
SYSTEM_CTL = "src/tasks/system_ctl.c"


def code_only(text: str) -> str:
    """The text with C comments blanked (same length, so offsets agree)."""
    def blank(m: re.Match) -> str:
        return re.sub(r"[^\n]", " ", m.group(0))
    return re.sub(r"/\*.*?\*/|//[^\n]*", blank, text, flags=re.S)


def meter_entry_problems(files: dict[str, str]) -> list[str]:
    problems = []
    menu = code_only(files[MENU_TREE])
    if "fpga_set_meter_mode(" in menu:
        problems.append("menu_tree.c runs a meter transition itself: it must leave it owed "
                        "(the repaint comes first, and the wait/done live in meter_ui.c)")
    hooks = function_body(menu, "static void enter_mode_hooks(")
    if hooks is None or not re.search(r"MODE_MULTIMETER\)\s*g_meter_entry_owed\s*=\s*true;", hooks):
        problems.append("enter_mode_hooks() no longer marks the meter entry owed")
    force = function_body(menu, "void ui_menu_force_close(void)")
    if force is None or "g_meter_entry_owed = false;" not in force:
        problems.append("ui_menu_force_close() must drop an owed meter entry (the shell runs its own)")

    ih = code_only(files[INPUT_HANDLER])
    body = function_body(ih, "uint8_t input_handle_button(")
    if body is None:
        problems.append("input_handle_button() not found")
    else:
        at = body.find("cmd = ui_menu_handle_key(button);")
        end = body.find("goto persist;", at) if at >= 0 else -1
        block = body[at:end] if end > at else ""
        send = block.find("send_cmd(dq, cmd);")
        take = block.find("if (ui_menu_take_meter_entry())")
        if take < 0 or "meter_ui_enter_function()" not in block[take:]:
            problems.append("the menu branch never runs the owed meter entry "
                            "(ui_menu_take_meter_entry -> meter_ui_enter_function)")
        elif send < 0 or take < send:
            problems.append("the owed meter entry runs before the repaint is queued: the bars "
                            "would show the old mode through the ~1.4 s transition")

    mu = code_only(files[METER_UI])
    fn = function_body(mu, "bool meter_ui_enter_function(void)")
    if fn is None:
        problems.append("meter_ui_enter_function() not found")
    else:
        loop = loop_bodies(fn, r"for\s*\(\s*;\s*;\s*\)")
        if len(loop) != 1:
            problems.append("meter_ui_enter_function(): expected one wait loop")
        else:
            w = loop[0]
            if not re.search(r"meter_entry_step\(\s*meter_autoselect_is_running\(\),\s*"
                             r"fpga_meter_transition_busy\(\),", w):
                problems.append("the wait does not ask meter_entry_step() about BOTH the scan "
                                "and the busy flag")
            if "health_checkin_current();" not in w:
                problems.append("the wait never checks in with the health monitor")
            if "vTaskDelay(pdMS_TO_TICKS(METER_ENTRY_POLL_MS));" not in w:
                problems.append("the wait does not poll every METER_ENTRY_POLL_MS")
        tail = fn[fn.find(loop[0]) + len(loop[0]):] if len(loop) == 1 else fn
        run = tail.find("fpga_set_meter_mode(meter_submode);")
        if run < 0:
            problems.append("the transition does not read meter_submode after the wait")
        elif not re.search(r"if\s*\(\s*st\s*==\s*METER_ENTRY_GO\s*&&\s*"
                           r"current_mode\s*==\s*MODE_MULTIMETER\s*\)", tail[:run]):
            problems.append("the transition runs without GO from the wait, or after the mode "
                            "left the meter")
        # Unconditional, after everything, right before the return: the last
        # two statements of the function, at its own indentation.
        if fn.count("meter_ui_transition_done();") != 1 or not re.search(
                r"\n    meter_ui_transition_done\(\);\n    return ran;\n\}$", fn.rstrip()):
            problems.append("meter_ui_transition_done() must run once, on every path, after the "
                            "transition and right before the return")

    sc = code_only(files[SYSTEM_CTL])
    reset = function_body(sc, "settings_reset_result_t system_settings_reset(void)")
    if reset is None:
        problems.append("system_settings_reset() not found")
    elif "fpga_set_meter_mode(" in reset or "meter_ui_enter_function()" not in reset:
        problems.append("system_settings_reset() must enter the meter through "
                        "meter_ui_enter_function() (wait, transition, done)")
    return problems


@dataclass(frozen=True)
class TextMutation:
    name: str
    file: str
    old: str
    new: str


FPGA_MUTATIONS: tuple[TextMutation, ...] = (
    TextMutation("the shipped bug: no check-in in the SoC wake wait", FPGA_C,
                 "        fpga_meter_transition_checkin();\n"
                 "        fpga_scope_delay_ms(FPGA_METER_SOC_WAKE_POLL_MS);\n",
                 "        fpga_scope_delay_ms(FPGA_METER_SOC_WAKE_POLL_MS);\n"),
    TextMutation("no check-in in the selector echo wait", FPGA_C,
                 "            fpga_meter_transition_checkin();\n"
                 "            fpga_scope_delay_ms(FPGA_METER_SOC_WAKE_POLL_MS);\n",
                 "            fpga_scope_delay_ms(FPGA_METER_SOC_WAKE_POLL_MS);\n"),
    TextMutation("the helper checks in nobody", FPGA_C,
                 "        health_checkin_current();\n    }\n}\n\nstatic void fpga_meter_wait_for_soc(",
                 "    }\n}\n\nstatic void fpga_meter_wait_for_soc("),
    TextMutation("the helper checks in before the scheduler runs", FPGA_C,
                 "    if (xTaskGetSchedulerState() == taskSCHEDULER_RUNNING) {\n"
                 "        health_checkin_current();",
                 "    {\n        health_checkin_current();"),
)


ENTRY_MUTATIONS: tuple[TextMutation, ...] = (
    TextMutation("the reviewed bug: MENU into the meter transitions with no done call",
                 MENU_TREE,
                 "if (m == MODE_MULTIMETER)       g_meter_entry_owed = true;",
                 "if (m == MODE_MULTIMETER)       fpga_set_meter_mode(meter_submode);"),
    TextMutation("the menu branch never runs the owed entry", INPUT_HANDLER,
                 "        if (ui_menu_take_meter_entry())\n"
                 "            (void)meter_ui_enter_function();\n", ""),
    TextMutation("the entry runs before the repaint is queued", INPUT_HANDLER,
                 "        cmd = ui_menu_handle_key(button);\n",
                 "        cmd = ui_menu_handle_key(button);\n"
                 "        if (ui_menu_take_meter_entry())\n"
                 "            (void)meter_ui_enter_function();\n"
                 "        if (0)\n"),
    TextMutation("force-close keeps an owed entry", MENU_TREE,
                 "    g_meter_entry_owed = false;   /* the shell runs its own mode hooks */\n", ""),
    TextMutation("no done after the entry transition", METER_UI,
                 "    meter_ui_transition_done();\n    return ran;", "    return ran;"),
    TextMutation("done only when the transition ran", METER_UI,
                 "    meter_ui_transition_done();\n    return ran;",
                 "    if (ran) meter_ui_transition_done();\n    return ran;"),
    TextMutation("the wait ignores the scan", METER_UI,
                 "st = meter_entry_step(meter_autoselect_is_running(),",
                 "st = meter_entry_step(false,"),
    TextMutation("the wait never checks in", METER_UI,
                 "        health_checkin_current();\n        vTaskDelay(pdMS_TO_TICKS(METER_ENTRY_POLL_MS));",
                 "        vTaskDelay(pdMS_TO_TICKS(METER_ENTRY_POLL_MS));"),
    TextMutation("a timeout still transitions", METER_UI,
                 "if (st == METER_ENTRY_GO && current_mode == MODE_MULTIMETER) {",
                 "if (current_mode == MODE_MULTIMETER) {"),
    TextMutation("settings reset transitions with no wait/done", SYSTEM_CTL,
                 "        (void)meter_ui_enter_function();", "        fpga_set_meter_mode(meter_submode);"),
)


class TestMeterEntryGlue(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.files = {f: (FW / f).read_text() for f in (MENU_TREE, INPUT_HANDLER, METER_UI, SYSTEM_CTL)}

    def test_glue_is_sound(self):
        self.assertEqual(meter_entry_problems(self.files), [])

    def test_mutations_are_caught(self):
        for m in ENTRY_MUTATIONS:
            with self.subTest(mutation=m.name):
                text = self.files[m.file]
                self.assertEqual(text.count(m.old), 1,
                                 f"mutation string not found exactly once (refactor?): {m.name}")
                mutated = dict(self.files)
                mutated[m.file] = text.replace(m.old, m.new, 1)
                self.assertNotEqual(meter_entry_problems(mutated), [],
                                    f"text mutation '{m.name}' was NOT caught")


class TestFpgaTransitionCheckins(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text = (FW / FPGA_C).read_text()

    def test_glue_is_sound(self):
        self.assertEqual(fpga_checkin_problems(self.text), [])

    def test_mutations_are_caught(self):
        for m in FPGA_MUTATIONS:
            with self.subTest(mutation=m.name):
                self.assertEqual(self.text.count(m.old), 1,
                                 f"mutation string not found exactly once (refactor?): {m.name}")
                mutated = self.text.replace(m.old, m.new, 1)
                self.assertNotEqual(fpga_checkin_problems(mutated), [],
                                    f"text mutation '{m.name}' was NOT caught")


if __name__ == "__main__":
    unittest.main(verbosity=2)
