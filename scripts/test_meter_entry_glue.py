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
