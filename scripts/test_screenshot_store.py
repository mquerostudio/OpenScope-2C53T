#!/usr/bin/env python3
"""SAVE -> SCRNnnnn.BMP: run the C suite, decode its volume in Python, and
prove the suite can fail.

WHAT THIS ADDS TO firmware/tests/test_screenshot_store.c
--------------------------------------------------------
1. An INDEPENDENT reader. The C suite writes volume "2:" after a two-file save
   to a temporary image; this file parses that image with its own FAT12 walker
   and its own 4 bpp BMP decoder (nothing shared with fat12.c or the C test's
   ref_* helpers) and requires both files to decode to the shadows that were
   saved. A spec misreading shared by the writer and the C-side reader cannot
   pass this.
2. Palette agreement. The BMP palette is lcd.c's lcd_shadow_palette[]; the
   host decoders (scripts/screenshot.py, tools/openscope_host/.../screen.py)
   and the C suite carry copies. All four must be the same 16 colours, or a
   saved BMP and a `screen dumpbin` of the same frame stop matching.
3. Mutations, same method as test_usb_evidence.py: copy the sources, weaken one
   guard, rebuild, and REQUIRE the C suite to go red. A mutant that still
   passes, a substitution string that is no longer found, and a mutant that
   does not compile are all failures here.
"""

from __future__ import annotations

import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest
from dataclasses import dataclass
from pathlib import Path

REPO = Path(__file__).resolve().parent.parent
FW = REPO / "firmware"
TEST_C = FW / "tests" / "test_screenshot_store.c"
SOURCES = {
    "screenshot_store.c": FW / "src" / "util" / "screenshot_store.c",
    "screenshot_store.h": FW / "src" / "util" / "screenshot_store.h",
    "fat12.c": FW / "src" / "util" / "fat12.c",
    "fat12.h": FW / "src" / "util" / "fat12.h",
    "flash_regions.c": FW / "src" / "drivers" / "flash_regions.c",
    "flash_regions.h": FW / "src" / "drivers" / "flash_regions.h",
}
CFLAGS = ["-std=c11", "-Wall", "-Wextra", "-Werror", "-O1", "-DSCREENSHOT_STORE_HOST_TEST"]
MUTANT_CFLAGS = ["-std=c11", "-Wall", "-Wextra", "-O1", "-DSCREENSHOT_STORE_HOST_TEST"]


class BuildFailed(Exception):
    """A mutant that does not compile proves nothing about the guard."""


def build(workdir: Path, flags: list[str]) -> Path:
    for name, src in SOURCES.items():
        if not (workdir / name).exists():
            shutil.copy(src, workdir / name)
    shutil.copy(TEST_C, workdir / "test_screenshot_store.c")
    binary = workdir / "test_screenshot_store"
    r = subprocess.run(
        ["gcc", *flags, f"-I{workdir}", "-o", str(binary),
         str(workdir / "test_screenshot_store.c"), str(workdir / "screenshot_store.c"),
         str(workdir / "fat12.c"), str(workdir / "flash_regions.c")],
        capture_output=True, text=True)
    if r.returncode != 0:
        raise BuildFailed(r.stderr[-2000:])
    return binary


# ── independent volume reader ───────────────────────────────────────────────

def fat12_files(img: bytes) -> dict[str, bytes]:
    bps, spc, rsvd, nfats, rootn, tot16, media, fatsz = struct.unpack_from("<HBHBHHBH", img, 11)
    assert img[510:512] == b"\x55\xaa", "boot signature"
    fat = img[rsvd * bps:(rsvd + fatsz) * bps]
    fat2 = img[(rsvd + fatsz) * bps:(rsvd + 2 * fatsz) * bps]
    assert fat == fat2, "FAT copies differ"
    root_off = (rsvd + nfats * fatsz) * bps
    data_off = root_off + rootn * 32
    csize = spc * bps

    def nxt(n: int) -> int:
        v = struct.unpack_from("<H", fat, n * 3 // 2)[0]
        return v >> 4 if n & 1 else v & 0xFFF

    out = {}
    for i in range(rootn):
        e = img[root_off + 32 * i: root_off + 32 * (i + 1)]
        if e[0] == 0:
            break
        if e[0] == 0xE5 or e[11] == 0x0F or e[11] & 0x18:
            continue
        name = e[:8].decode("latin-1").rstrip() + "." + e[8:11].decode("latin-1").rstrip()
        clus, size = struct.unpack_from("<HI", e, 26)
        data = bytearray()
        c = clus
        while size and len(data) < size:
            assert 2 <= c < 0xFF7, f"{name}: bad cluster {c}"
            off = data_off + (c - 2) * csize
            data += img[off:off + csize]
            c = nxt(c)
        if size:
            assert c >= 0xFF8, f"{name}: chain longer than the file"
        out[name] = bytes(data[:size])
    return out


def bmp4_to_shadow(f: bytes, palette565: list[int]) -> bytes:
    """Decode a 4 bpp BI_RGB BMP to lcd.c's shadow layout (top row first,
    left pixel in the high nibble)."""
    assert f[:2] == b"BM"
    size, _, off = struct.unpack_from("<IIL", f, 2)
    hsz, w, h, planes, bpp, comp, _isz, _x, _y, used = struct.unpack_from("<IiiHHIIiiI", f, 14)
    assert (size, hsz, w, planes, bpp, comp) == (len(f), 40, 320, 1, 4, 0)
    ncol = used or 16
    pal = [f[14 + hsz + 4 * i: 14 + hsz + 4 * i + 4] for i in range(ncol)]
    for i, c in enumerate(palette565):
        r, g, b = (c >> 11) * 255 // 31, ((c >> 5) & 63) * 255 // 63, (c & 31) * 255 // 31
        assert pal[i] == bytes((b, g, r, 0)), f"palette entry {i}"
    stride = (w * 4 + 31) // 32 * 4
    rows = []
    for y in range(abs(h)):
        src_row = (abs(h) - 1 - y) if h > 0 else y
        rows.append(f[off + src_row * stride: off + src_row * stride + w // 2])
    return b"".join(rows)


# ── palette sources ─────────────────────────────────────────────────────────

def palette_from_lcd() -> list[int]:
    hdr = (FW / "src" / "drivers" / "lcd.h").read_text()
    defs = dict(re.findall(r"#define\s+(COLOR_\w+)\s+(0x[0-9A-Fa-f]+)", hdr))
    body = re.search(r"lcd_shadow_palette\[16\]\s*=\s*\{(.*?)\};",
                     (FW / "src" / "drivers" / "lcd.c").read_text(), re.S).group(1)
    names = re.findall(r"COLOR_\w+", body)
    return [int(defs[n], 16) for n in names]


def palette_from_py(path: Path) -> list[int]:
    m = re.search(r"PALETTE_565\s*=\s*\[(.*?)\]", path.read_text(), re.S)
    return [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]+", m.group(1))]


def palette_from_c_test() -> list[int]:
    m = re.search(r"PAL\[16\]\s*=\s*\{.*?\n(.*?)\};", TEST_C.read_text(), re.S)
    return [int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]+", m.group(1))]


@dataclass
class Mutation:
    name: str
    file: str
    old: str
    new: str


MUTATIONS: tuple[Mutation, ...] = (
    Mutation("journal bypassed: metadata applied without a committed header",
             "fat12.c",
             "    st = wr(j, raw, sizeof raw);\n    if (st != FAT12_OK) return st;\n",
             "    st = FAT12_OK;\n"),
    Mutation("FAT copies no longer compared at mount",
             "fat12.c",
             "if (memcmp(a, b, 32) != 0) return FAT12_ERR_NOT_WRITABLE;",
             "(void)0;"),
    Mutation("allocation ignores the window (starts at cluster 2)",
             "fat12.c",
             "for (uint16_t c = v->win_first; c <= v->win_last && t.count < need; c++) {",
             "for (uint16_t c = 2u; c <= v->win_last && t.count < need; c++) {"),
    Mutation("journal ownership check dropped",
             "fat12.c",
             "if (v0 != 0u && v1 != 0u) return FAT12_ERR_NOT_WRITABLE;",
             "(void)v0; (void)v1;"),
    Mutation("replay no longer checks the header's target sectors",
             "fat12.c",
             "        if (h[2] != v->fat_addr[0] + v->fat_sec || h[3] != v->fat_addr[1] + v->fat_sec ||\n"
             "            !dir_target_ok(v, h[4])) {\n"
             "            return FAT12_ERR_NOT_WRITABLE;\n"
             "        }\n",
             ""),
    Mutation("BMP rows written top-down under a bottom-up header",
             "screenshot_store.c",
             "return s->shadow + (SCREENSHOT_H - 1u - row) * SCREENSHOT_ROW_BYTES + col;",
             "return s->shadow + row * SCREENSHOT_ROW_BYTES + col;"),
    Mutation("numbering by count instead of max+1",
             "screenshot_store.c",
             "if (n > c->max) c->max = n;",
             "if (n) c->max++;"),
    Mutation("palette expansion rounds instead of truncating",
             "screenshot_store.c",
             "case 2:  return (uint8_t)((((c >> 11) & 0x1Fu) * 255u) / 31u);",
             "case 2:  return (uint8_t)((((c >> 11) & 0x1Fu) * 255u + 15u) / 31u);"),
    Mutation("an FAT12 odd entry's low nibble is not preserved",
             "fat12.c",
             "*p = (k == 0u) ? (uint8_t)((*p & 0x0Fu) | ((val & 0x0Fu) << 4))",
             "*p = (k == 0u) ? (uint8_t)(((val & 0x0Fu) << 4))"),
)


class ScreenshotStoreTests(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        if shutil.which("gcc") is None:
            raise unittest.SkipTest("gcc not found")
        cls.tmp = Path(tempfile.mkdtemp(prefix="scrn_store_"))
        cls.binary = build(cls.tmp, CFLAGS)
        cls.image = cls.tmp / "vol2.img"
        cls.run_result = subprocess.run([str(cls.binary), str(cls.image)],
                                        capture_output=True, text=True, timeout=300)

    @classmethod
    def tearDownClass(cls):
        shutil.rmtree(cls.tmp, ignore_errors=True)

    def test_c_suite_passes(self):
        self.assertEqual(self.run_result.returncode, 0,
                         self.run_result.stdout[-4000:] + self.run_result.stderr[-2000:])

    def test_independent_decode_of_the_volume(self):
        img = self.image.read_bytes()
        shadows = (self.tmp / "vol2.img.shadow").read_bytes()
        files = fat12_files(img)
        self.assertIn("SCRN0001.BMP", files)
        self.assertIn("SCRN0002.BMP", files)
        self.assertIn("HOST.TXT", files)          # the foreign file survived
        self.assertEqual(files["HOST.TXT"], b"\x48" * 5000)
        pal = palette_from_c_test()
        for i, name in enumerate(("SCRN0001.BMP", "SCRN0002.BMP")):
            self.assertEqual(len(files[name]), 38518)
            self.assertEqual(bmp4_to_shadow(files[name], pal), shadows[i * 38400:(i + 1) * 38400],
                             f"{name} does not decode to the saved shadow")

    def test_palettes_agree(self):
        lcd = palette_from_lcd()
        self.assertEqual(len(lcd), 16)
        self.assertEqual(palette_from_py(REPO / "scripts" / "screenshot.py"), lcd)
        self.assertEqual(palette_from_py(REPO / "tools" / "openscope_host" / "openscope" / "screen.py"), lcd)
        self.assertEqual(palette_from_c_test(), lcd)

    def test_makefile_target_exists(self):
        mk = (FW / "Makefile").read_text()
        self.assertIn("test-screenshot-store:", mk)

    def test_mutations_are_caught(self):
        failures = []
        for mu in MUTATIONS:
            with self.subTest(mutation=mu.name):
                work = Path(tempfile.mkdtemp(prefix="scrn_mut_"))
                try:
                    for name, src in SOURCES.items():
                        shutil.copy(src, work / name)
                    text = (work / mu.file).read_text()
                    if mu.old not in text:
                        failures.append(f"{mu.name}: substitution not found (code refactored?)")
                        continue
                    (work / mu.file).write_text(text.replace(mu.old, mu.new, 1))
                    try:
                        binary = build(work, MUTANT_CFLAGS)
                    except BuildFailed as e:
                        failures.append(f"{mu.name}: mutant does not compile\n{e}")
                        continue
                    r = subprocess.run([str(binary)], capture_output=True, text=True, timeout=300)
                    if r.returncode == 0:
                        failures.append(f"{mu.name}: SURVIVED (the suite stayed green)")
                finally:
                    shutil.rmtree(work, ignore_errors=True)
        self.assertEqual(failures, [], "\n".join(failures))


if __name__ == "__main__":
    unittest.main(verbosity=2)
