#!/usr/bin/env python3
"""Build and run the safe-boot crash-streak host tests, then prove they can fail.

WHY THE SECOND HALF EXISTS
--------------------------
The crash-streak record (firmware/src/util/safe_boot.c, docs/ux-phase-1/
safe-boot.md) decides, at every boot, whether the unit runs the application or
comes up as a USB-only shell. Get the trust rule wrong and a power cycle -- the
documented way OUT of safe mode -- can land a healthy unit IN it; get the
threshold or the consumption wrong and a crash loop never ends, or never stops
being safe mode. A guard nobody has seen fail is a guard nobody knows works.

So, same method as test_usb_evidence.py: for each guard, copy the source,
weaken the guard, rebuild, and REQUIRE firmware/tests/test_safe_boot.c to go
red. A mutation that still passes is a failure here. A substitution string that
is no longer found (the code was refactored) fails loudly instead of skipping,
and so does a mutant that does not compile (a build failure proves nothing
about the guard).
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
SRC = REPO / "firmware" / "src" / "util" / "safe_boot.c"
HDR = REPO / "firmware" / "src" / "util" / "safe_boot.h"
TEST_C = REPO / "firmware" / "tests" / "test_safe_boot.c"

BASE_CFLAGS = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O1"]
MUTANT_CFLAGS = ["-std=c11", "-Wall", "-Wextra", "-O1"]   # a mutant may leave an unused name


class BuildFailed(Exception):
    """A mutant that does not compile proves nothing about the guard."""


@dataclass
class Mutation:
    """One guard, weakened. The C suite must exit non-zero against it."""

    name: str
    old: str
    new: str


MUTATIONS: tuple[Mutation, ...] = (
    Mutation(
        name="check compare dropped -> a small noise count is trusted",
        old="if (s.check != safe_boot_check_of(s.count)) {\n        return false;\n    }",
        new="if (0) {\n        return false;\n    }",
    ),
    Mutation(
        name="KEY dropped -> {n, ~n} (the complement idiom) reads as a streak of n",
        old="return ~count ^ SAFE_BOOT_KEY;",
        new="return ~count;",
    ),
    Mutation(
        name="count bound dropped -> a matching check with a huge count is trusted",
        old="if (s.count > SAFE_BOOT_COUNT_MAX) {\n        return false;\n    }",
        new="if (0) {\n        return false;\n    }",
    ),
    Mutation(
        name="threshold off by one (>) -> two crashing boots do not enter safe mode",
        old="return safe_boot_count(s) >= SAFE_BOOT_THRESHOLD;",
        new="return safe_boot_count(s) > SAFE_BOOT_THRESHOLD;",
    ),
    Mutation(
        name="threshold of one -> a single unlucky fault enters safe mode",
        old="return safe_boot_count(s) >= SAFE_BOOT_THRESHOLD;",
        new="return safe_boot_count(s) >= 1u;",
    ),
    Mutation(
        name="raw count trusted on a crash -> noise after power-up becomes a streak",
        old="uint32_t n = safe_boot_count(s);",
        new="uint32_t n = s.count;",
    ),
    Mutation(
        name="saturation removed -> a long loop leaves the trust rule and reads as zero",
        old="if (n < SAFE_BOOT_COUNT_MAX) {\n        n++;\n    }",
        new="n++;",
    ),
    Mutation(
        name="entering does not consume -> fwapply's reset boots straight back into safe mode",
        old="v.next = v.enter ? safe_boot_encode(0u) : s;",
        new="v.next = s;",
    ),
    Mutation(
        name="not entering resets the count -> crashes never accumulate",
        old="v.next = v.enter ? safe_boot_encode(0u) : s;",
        new="v.next = safe_boot_encode(0u);",
    ),
    Mutation(
        name="healthy window ignored -> a streak is cleared before the boot proved anything",
        old="if (uptime_s < SAFE_BOOT_HEALTHY_S) {\n        return false;\n    }",
        new="if (0) {\n        return false;\n    }",
    ),
    Mutation(
        name="clear rewrites a valid zero every second",
        old="return !(safe_boot_valid(s) && s.count == 0u);",
        new="return true;",
    ),
    Mutation(
        name="clear skips noise -> the record stays undefined after a healthy boot",
        old="return !(safe_boot_valid(s) && s.count == 0u);",
        new="return safe_boot_valid(s) && s.count != 0u;",
    ),
)


def compile_and_run(source_text: str, workdir: Path, cflags: list[str]) -> subprocess.CompletedProcess:
    (workdir / "safe_boot.c").write_text(source_text)
    shutil.copy(HDR, workdir / "safe_boot.h")
    shutil.copy(TEST_C, workdir / "test_safe_boot.c")
    binary = workdir / "t"
    build = subprocess.run(
        ["gcc", *cflags, "-o", str(binary),
         str(workdir / "test_safe_boot.c"), str(workdir / "safe_boot.c"),
         "-I", str(workdir)],
        capture_output=True, text=True,
    )
    if build.returncode != 0:
        raise BuildFailed(build.stderr)
    return subprocess.run([str(binary)], capture_output=True, text=True, timeout=60)


class TestSafeBoot(unittest.TestCase):
    def test_source_files_present(self):
        for path in (SRC, HDR, TEST_C):
            self.assertTrue(path.is_file(), f"missing {path}")

    def test_base_suite_passes(self):
        with tempfile.TemporaryDirectory() as tmp:
            proc = compile_and_run(SRC.read_text(), Path(tmp), BASE_CFLAGS)
        self.assertEqual(proc.returncode, 0,
                         f"base suite failed:\n{proc.stdout}\n{proc.stderr}")

    def test_unit_is_handler_safe(self):
        # The fault handler calls this unit (drivers/safe_mode.c) and may touch
        # nothing but memory and core registers: no section placement (that is
        # the firmware's, and Mach-O clang rejects it), no FreeRTOS, no HAL, no
        # libc. A call to memset/printf from here would run inside HardFault.
        text = SRC.read_text()
        code = re.sub(r"/\*.*?\*/", "", text, flags=re.S)      # comments may name them
        code = re.sub(r"//[^\n]*", "", code)
        self.assertNotIn("section(", code)
        includes = re.findall(r'^\s*#\s*include\s*([<"][^>"]+[>"])', code, flags=re.M)
        self.assertEqual(includes, ['"safe_boot.h"'],
                         "safe_boot.c may include only its own header (handler-safe)")
        for banned in ("memset", "memcpy", "printf", "xTask", "vTask", "NVIC_", "SCB->"):
            self.assertNotIn(banned, code, f"safe_boot.c must stay handler-safe: {banned}")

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
                    f"mutation '{m.name}' did NOT make the suite fail — "
                    f"the guard is not tested.\n{proc.stdout}")


if __name__ == "__main__":
    if shutil.which("gcc") is None:
        # run_tests.py reports this form as a skip, by name, rather than a pass.
        print("skipped 'gcc not found: the safe-boot host tests cannot run'")
        sys.exit(0)
    unittest.main(verbosity=2)
