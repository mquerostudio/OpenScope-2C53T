#!/usr/bin/env python3
"""Build and run the scope front-end map host tests, then prove they can fail.

UX piece 18 (channel coupling, software GND, 20 MHz limit). The C suite
(firmware/tests/test_scope_frontend_map.c) pins the decisions in
firmware/src/drivers/scope_frontend_map.c to the evidence: stock's relay
polarity (PD12/PD13 HIGH = DC), GND held at DC, the drivable-pin check that
would have caught the 2026-08-15 EXMC-A17 trap, the legacy 0x1E packing, and
the evidence tiers.

Same method as test_usb_evidence.py: for each decision, copy the source,
break it, rebuild, and REQUIRE the C suite to go red. A mutation that still
passes is a failure here. A substitution string that is no longer found (the
code was refactored) fails loudly instead of skipping, and so does a mutant
that does not compile (a build failure proves nothing about the decision).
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
SRC = FW / "src" / "drivers" / "scope_frontend_map.c"
HDR = FW / "src" / "drivers" / "scope_frontend_map.h"
STATE_H = FW / "src" / "ui" / "scope_state.h"
TEST_C = FW / "tests" / "test_scope_frontend_map.c"

BASE_CFLAGS = ["-std=gnu11", "-Wall", "-Wextra", "-Werror"]
MUTANT_CFLAGS = ["-std=gnu11", "-Wall", "-Wextra"]   # a mutant may leave an unused name


class BuildFailed(Exception):
    """A mutant that does not compile proves nothing about the decision."""


@dataclass
class Mutation:
    """One decision, broken. The C suite must exit non-zero against it."""

    name: str
    old: str
    new: str


MUTATIONS: tuple[Mutation, ...] = (
    Mutation(
        name="relay polarity inverted (AC HIGH, DC LOW) -- not stock's BSRR/BRR",
        old="return c != COUPLING_AC;",
        new="return c == COUPLING_AC;",
    ),
    Mutation(
        name="soft GND drives the relay LOW (AC) instead of holding DC",
        old="return c != COUPLING_AC;",
        new="return c == COUPLING_DC;",
    ),
    Mutation(
        name="CH2 mapped onto PD12",
        old="if (ch == 2u) return SCOPE_FE_CH2_COUPLING_PIN;",
        new="if (ch == 2u) return SCOPE_FE_CH1_COUPLING_PIN;",
    ),
    Mutation(
        name="channel 0 accepted as CH1 (the 0-/1-based trap)",
        old="if (ch == 1u) return SCOPE_FE_CH1_COUPLING_PIN;",
        new="if (ch <= 1u) return SCOPE_FE_CH1_COUPLING_PIN;",
    ),
    Mutation(
        name="drivable-pin check accepts an AF nibble (EXMC A17, 2026-08-15)",
        old="return (nibble & 0x3u) != 0u && (nibble & 0xCu) == 0u;",
        new="return (nibble & 0x3u) != 0u;",
    ),
    Mutation(
        name="drivable-pin check accepts open-drain (a HIGH would float the coil)",
        old="return (nibble & 0x3u) != 0u && (nibble & 0xCu) == 0u;",
        new="return (nibble & 0x3u) != 0u && (nibble & 0x8u) == 0u;",
    ),
    Mutation(
        name="GND packed as code 2 in the 0x1E param (the pre-2026-10-02 packing)",
        old="return (c == COUPLING_AC) ? 1u : 0u;",
        new="return (uint8_t)((unsigned)c & 3u);",
    ),
    Mutation(
        name="CH2 coupling shifted into bit 1",
        old="param |= (uint8_t)(scope_fe_coupling_code(c2) << 2);",
        new="param |= (uint8_t)(scope_fe_coupling_code(c2) << 1);",
    ),
    Mutation(
        name="CH1/CH2 20M bits swapped",
        old="if (bw1) param |= 0x10u;\n    if (bw2) param |= 0x20u;",
        new="if (bw1) param |= 0x20u;\n    if (bw2) param |= 0x10u;",
    ),
    Mutation(
        name="CH2 coupling claimed MEASURED (it has never been benched)",
        old=": SCOPE_FE_TIER_PROVISIONAL; /* stock decode only */",
        new=": SCOPE_FE_TIER_MEASURED; /* stock decode only */",
    ),
    Mutation(
        name="software GND given the relay's tier (claims a hardware GND)",
        old="    if (c != COUPLING_DC && c != COUPLING_AC)\n        return SCOPE_FE_TIER_NONE;              /* GND is software */\n",
        new="",
    ),
    Mutation(
        name="20M limit claimed PROVISIONAL with no hardware path",
        old="scope_fe_tier_t scope_fe_bw_limit_tier(void)\n{\n    return SCOPE_FE_TIER_NONE;",
        new="scope_fe_tier_t scope_fe_bw_limit_tier(void)\n{\n    return SCOPE_FE_TIER_PROVISIONAL;",
    ),
)


def compile_and_run(source_text: str, workdir: Path, cflags: list[str]) -> subprocess.CompletedProcess:
    # Mirror the include layout the test expects: tests/../src/drivers/*.h,
    # with scope_state.h reachable through -I.
    drivers = workdir / "src" / "drivers"
    ui = workdir / "src" / "ui"
    tests = workdir / "tests"
    for d in (drivers, ui, tests):
        d.mkdir(parents=True, exist_ok=True)
    (drivers / "scope_frontend_map.c").write_text(source_text)
    shutil.copy(HDR, drivers / "scope_frontend_map.h")
    shutil.copy(STATE_H, ui / "scope_state.h")
    shutil.copy(TEST_C, tests / "test_scope_frontend_map.c")
    binary = workdir / "t"
    build = subprocess.run(
        ["gcc", *cflags, "-I", str(drivers), "-I", str(ui), "-o", str(binary),
         str(tests / "test_scope_frontend_map.c"), str(drivers / "scope_frontend_map.c")],
        capture_output=True, text=True,
    )
    if build.returncode != 0:
        raise BuildFailed(build.stderr)
    return subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)


class TestScopeFrontendMap(unittest.TestCase):
    def test_source_files_present(self):
        for path in (SRC, HDR, STATE_H, TEST_C):
            self.assertTrue(path.is_file(), f"missing {path}")

    def test_base_suite_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            proc = compile_and_run(SRC.read_text(), Path(tmp), BASE_CFLAGS)
        self.assertEqual(proc.returncode, 0,
                         f"base suite failed:\n{proc.stdout}\n{proc.stderr}")

    def test_unit_touches_no_registers(self):
        # The map must stay pure so the host suite can own it; registers live
        # in fpga.c. A GPIOD/USART2 reference here would also break the build.
        text = SRC.read_text()
        for needle in ("GPIOD->", "USART2->", "at32f403a_407.h", "->odt", "->scr", "->cfghr"):
            self.assertNotIn(needle, text, f"pure map references {needle}")

    def test_mutations_are_caught(self):
        base = SRC.read_text()
        for m in MUTATIONS:
            with self.subTest(mutation=m.name):
                self.assertEqual(base.count(m.old), 1,
                                 f"mutation string not found exactly once (refactor?): {m.name}")
                mutated = base.replace(m.old, m.new, 1)
                self.assertNotEqual(mutated, base, "replacement was a no-op")
                with tempfile.TemporaryDirectory() as tmp:
                    try:
                        proc = compile_and_run(mutated, Path(tmp), MUTANT_CFLAGS)
                    except BuildFailed as exc:
                        self.fail(f"mutant '{m.name}' does not compile, so it proves "
                                  f"nothing:\n{exc}")
                self.assertNotEqual(
                    proc.returncode, 0,
                    f"mutation '{m.name}' did NOT make the suite fail -- "
                    f"the decision is not tested.\n{proc.stdout}")


if __name__ == "__main__":
    if shutil.which("gcc") is None:
        # run_tests.py reports this form as a skip, by name, rather than a pass.
        print("skipped 'gcc not found: the scope front-end map host tests cannot run'")
        sys.exit(0)
    unittest.main(verbosity=2)
