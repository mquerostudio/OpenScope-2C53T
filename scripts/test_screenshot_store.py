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
2. Palette agreement. The BMP palette is the ACTIVE THEME's palette since
   2026-10-05 (lcd_shadow_palette565(); before theme_init() lcd.c's fixed
   lcd_shadow_palette[]). `screen dumpbin` / `screen dump` send it first as a
   SCREENPAL line and the host decoders use it; their copies of the fixed
   table (scripts/screenshot.py, tools/openscope_host/.../screen.py,
   scripts/openscope_live_debug.py) and the C suite's are the fallback and
   must equal lcd.c's, or a saved BMP and a dump of the same frame from older
   firmware stop matching. The SCREENPAL ordering (before the header, inside
   the freeze) has its own negative controls.
3. Mutations, same method as test_usb_evidence.py: copy the sources, weaken one
   guard, rebuild, and REQUIRE the C suite to go red. A mutant that still
   passes, a substitution string that is no longer found, and a mutant that
   does not compile are all failures here.
4. Every deliberate reset or power-off in firmware/src (MENU+POWER, the POWER
   countdown, Settings > Firmware Update, low-battery shutdown, fwapply,
   fwswap, reboot bootloader) takes screenshot_store_lock() first, so none
   can cut a save mid-apply; dropping any one lock call must turn it red.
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
             "if (v0 != 0u && v1 != 0u) *owned = true;",
             "(void)v0; (void)v1;"),
    Mutation("replay no longer checks the header's target sectors",
             "fat12.c",
             "        if (s.h[H_FAT1] != v->fat_addr[0] + v->fat_sec ||\n"
             "            s.h[H_FAT2] != v->fat_addr[1] + v->fat_sec ||\n"
             "            !dir_target_ok(v, s.h[H_DIR])) {\n"
             "            return FAT12_ERR_NOT_WRITABLE;\n"
             "        }\n",
             ""),
    # ── review 2026-10-02 ──
    Mutation("apply_one erases the target before checking its payload",
             "fat12.c",
             "    st = sector_crc(payload, &have);\n"
             "    if (st != FAT12_OK) return st;\n"
             "    if (have != crc) return FAT12_ERR_IO;\n",
             ""),
    Mutation("payloads not checked before the first target is touched",
             "fat12.c",
             "        if (c != tgt_new(h, i)) return FAT12_ERR_IO;\n",
             ""),
    Mutation("DONE mark ignored: a finished transaction is replayed",
             "fat12.c",
             "    if (s.committed && mark_is_set(s.mark[JNL_DONE])) {\n"
             "        return erase(j);      /* applied and verified: only the retire was cut */\n"
             "    }\n",
             ""),
    Mutation("other-metadata CRC not compared before a replay",
             "fat12.c",
             "        if (c != s.h[H_OTHERS]) return FAT12_ERR_NOT_WRITABLE;\n",
             ""),
    Mutation("old/new classification of the targets dropped",
             "fat12.c",
             "            if (c != (((int)i < torn) ? tgt_new(s.h, i) : tgt_old(s.h, i))) {\n"
             "                return FAT12_ERR_NOT_WRITABLE;\n"
             "            }\n",
             ""),
    Mutation("BEGIN marks not written",
             "fat12.c",
             "        st = set_mark(j, i);\n        if (st != FAT12_OK) return st;\n",
             ""),
    Mutation("read-only mount recovers anyway",
             "fat12.c",
             "    if (v->cfg.no_recover) return FAT12_ERR_PENDING;\n",
             ""),
    Mutation("screen ls mounts read-write",
             "screenshot_store.c",
             "    ro.no_recover = true;          /* a listing never writes */\n",
             ""),
    Mutation("boot recovery does nothing",
             "screenshot_store.c",
             "    if (st == FAT12_OK && ji.state != FAT12_JNL_BLANK) {",
             "    if (st == FAT12_OK && ji.state != FAT12_JNL_BLANK && 0) {"),
    Mutation("a save may begin while another modal owner paints",
             "screenshot_store.c",
             "    if (freeze && *modal != 0u) return false;      /* someone else is painting */\n",
             ""),
    Mutation("a save gives back a snapshot instead of its reference",
             "screenshot_store.c",
             "    if (freeze && *modal != 0u) *modal = (uint8_t)(*modal - 1u);",
             "    if (freeze) *modal = 0u;"),
    Mutation("a double SAVE press queues two saves",
             "screenshot_store.c",
             "    if (*g & (SCREENSHOT_GATE_BUSY | SCREENSHOT_GATE_QUEUED)) return false;",
             "    if (*g & SCREENSHOT_GATE_BUSY) return false;"),
    Mutation("screen journal discard erases a file's journal clusters",
             "fat12.c",
             "    if (owned) return FAT12_ERR_NOT_WRITABLE;   /* a file's clusters: not ours to erase */\n",
             ""),
    Mutation("the wtest guard leaves the journal sectors out",
             "screenshot_store.c",
             "    return addr < sc->start + sc->length && sc->start < end;",
             "    return addr < sc->start + sc->length - 3u * 4096u && sc->start < end;"),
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


# ── every deliberate reset / power-off waits for the store ──────────────────
#
# A reset or a power-off while a save rewrites FAT1/FAT2 sector 1 or root
# sector 0 tears stock's volume "2:"; if the next firmware to boot is not
# OpenScope (MENU+POWER is how the owner goes back to stock), nothing repairs
# it. So every call site below must take screenshot_store_lock() first —
# after any previous reset site in the same function, so one lock cannot
# vouch for two paths. Review 2026-10-02 (findings 3 and 6a).
# system_power_off() (tasks/system_ctl.c, from ux/leaf-system) is the shared
# orderly power-off: a call to it is a power-off site for its caller, which
# must hold the store first (the POWER countdown does). Its definition is not
# a call, hence the lookbehind.
RESET_CALL = re.compile(
    r"NVIC_SystemReset\(\)|dfu_request_reboot\(\)|fw_loader_apply\(\)|"
    r"fw_loader_install_slot\(|GPIOC->clr = \(1U << 9\)|"
    r"(?<!void )system_power_off\(")
LOCK_CALL = "screenshot_store_lock("
RESET_EXEMPT = {
    "drivers/watchdog.c": "the deadline reset: the system is already wedged, nothing can wait",
    "drivers/dfu_boot.c": "defines dfu_request_reboot(); its callers lock",
    "drivers/fw_loader.c": "the installer itself; its callers (fwapply/fwswap) lock",
}


def strip_comments(text: str) -> str:
    """C comments to spaces, offsets preserved (string literals are left as
    they are: no reset call is spelled inside one)."""
    def blank(m: re.Match) -> str:
        return re.sub(r"[^\n]", " ", m.group(0))
    return re.sub(r"/\*.*?\*/|//[^\n]*", blank, text, flags=re.S)


def reset_site_texts() -> dict[str, str]:
    src = FW / "src"
    out = {}
    for f in sorted(src.rglob("*.c")):
        rel = f.relative_to(src).as_posix()
        if rel.startswith("attic/") or rel in RESET_EXEMPT:
            continue
        text = f.read_text(errors="replace")
        if RESET_CALL.search(strip_comments(text)):
            out[rel] = text
    return out


def reset_sites_without_lock(texts: dict[str, str]) -> list[str]:
    bad = []
    for rel, text in texts.items():
        code = strip_comments(text)
        for m in RESET_CALL.finditer(code):
            fn_start = code.rfind("\n}", 0, m.start())
            seg = code[fn_start + 1 if fn_start >= 0 else 0:m.start()]
            prev_reset = max((x.end() for x in RESET_CALL.finditer(seg)), default=-1)
            lock = seg.rfind(LOCK_CALL)
            if lock < 0 or lock < prev_reset:
                line = code.count("\n", 0, m.start()) + 1
                bad.append(f"{rel}:{line}: {m.group(0)} without screenshot_store_lock() before it")
    return bad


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
        live = (REPO / "scripts" / "openscope_live_debug.py").read_text()
        m = re.search(r"SHADOW_PALETTE_RGB565\s*=\s*\((.*?)\)", live, re.S)
        self.assertEqual([int(x, 16) for x in re.findall(r"0x[0-9A-Fa-f]+", m.group(1))], lcd)

    # ── the palette follows the theme (UX phase 2, 2026-10-05) ──────────────
    # The shadow quantises to the ACTIVE theme's palette, so the fixed table
    # above is only the pre-theme / old-firmware fallback. The dumps must say
    # which palette drew them, and the hosts must use what they say.

    @staticmethod
    def dump_sends_palette_first(src: str, func: str, header: str) -> bool:
        """In `func`, screen_send_palette() runs before the `header` printf
        (and, for dumpbin, inside the freeze, so the frame cannot change
        theme between the palette line and the pixels)."""
        start = src.index("static void %s(" % func)
        end = src.index("\nstatic ", start + 1)
        body = src[start:end]
        if "screen_send_palette();" not in body or header not in body:
            return False
        p, h = body.index("screen_send_palette();"), body.index(header)
        if p > h:
            return False
        if "ui_freeze_begin()" in body and body.index("ui_freeze_begin()") > p:
            return False
        return True

    def test_dumps_send_the_active_palette_first(self):
        usb = (FW / "src" / "drivers" / "usb_debug.c").read_text()
        self.assertTrue(self.dump_sends_palette_first(usb, "cmd_screen_dumpbin", '"SCREENBIN x='))
        self.assertTrue(self.dump_sends_palette_first(usb, "cmd_screen_dump", '"SCREENDUMP x='))
        helper = usb[usb.index("static void screen_send_palette(void)"):]
        helper = helper[:helper.index("\n}\n")]
        self.assertIn("lcd_shadow_palette565()", helper)
        self.assertIn('"SCREENPAL"', helper)
        lcd = (FW / "src" / "drivers" / "lcd.c").read_text()
        # the shadow's index lookup and the BMP/dump palette are the same table
        self.assertIn("theme_active_palette ? theme_active_palette : lcd_shadow_palette", lcd)
        self.assertRegex(lcd, r"lcd_shadow_palette565\(void\)\s*\{\s*return lcd_shadow_active_palette\(\);")
        self.assertRegex(lcd, r"uint16_t p = pal\[i\];")

    def test_palette_order_check_can_fail(self):
        usb = (FW / "src" / "drivers" / "usb_debug.c").read_text()
        start = usb.index("static void cmd_screen_dumpbin(")
        end = usb.index("\nstatic ", start + 1)
        body = usb[start:end]
        call = "    screen_send_palette();\n"
        self.assertEqual(body.count(call), 1)
        without = body.replace(call, "", 1)
        # mutant 1: the palette line sent AFTER the header
        h = without.index('usb_debug_printf("SCREENBIN x=')
        after = without.index(";\n", h) + 2
        late = without[:after] + call + without[after:]
        # mutant 2: sent before the freeze is taken
        f = without.index("    const bool frozen = ui_freeze_begin();\n")
        early = without[:f] + call + without[f:]
        # mutant 3: not sent at all
        for name, mutant in (("after header", late), ("before freeze", early), ("dropped", without)):
            with self.subTest(name):
                src = usb[:start] + mutant + usb[end:]
                self.assertFalse(self.dump_sends_palette_first(src, "cmd_screen_dumpbin", '"SCREENBIN x='))

    def test_screenshot_py_decodes_with_the_sent_palette(self):
        try:
            import importlib.util
            spec = importlib.util.spec_from_file_location("screenshot_mod", REPO / "scripts" / "screenshot.py")
            mod = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(mod)
        except ImportError as e:            # pyserial / Pillow absent
            self.skipTest(f"screenshot.py needs {e.name}")
        pal = [0xF79D] + [0x0001 * i for i in range(1, 16)]
        buf = b"noise\r\nSCREENPAL" + b"".join(b" %04X" % c for c in pal) + b"\r\n"
        self.assertEqual(mod.parse_palette(buf), pal)
        self.assertIsNone(mod.parse_palette(b"SCREENPAL 0000 FFFF\r\n"))
        img = mod.to_image(2, 1, bytes([0x0F]), mod.parse_palette(buf))
        self.assertEqual(img.getpixel((0, 0)), mod.rgb(0xF79D))     # theme background, index 0
        self.assertEqual(img.getpixel((1, 0)), mod.rgb(pal[15]))
        old = mod.to_image(2, 1, bytes([0x0F]))                      # no SCREENPAL: fixed table
        self.assertEqual(old.getpixel((0, 0)), mod.rgb(mod.PALETTE_565[0]))

    def test_makefile_target_exists(self):
        mk = (FW / "Makefile").read_text()
        self.assertIn("test-screenshot-store:", mk)

    def test_every_reset_site_locks_the_store(self):
        texts = reset_site_texts()
        # the paths the review named, so a refactor cannot hide them
        for rel in ("tasks/input_handler.c", "drivers/usb_debug.c", "ui/status_bar.c"):
            self.assertIn(rel, texts, f"{rel}: no reset/power-off call found (pattern drift?)")
        sites = sum(len(RESET_CALL.findall(strip_comments(t))) for t in texts.values())
        self.assertGreaterEqual(sites, 7, "fewer reset/power-off sites than reviewed")
        self.assertEqual(reset_sites_without_lock(texts), [])

    def test_reset_site_check_catches_a_missing_lock(self):
        """Mutation sweep for the check above: drop each lock call in turn;
        the check must then name a site."""
        texts = reset_site_texts()
        mutated = 0
        for rel, text in texts.items():
            code = strip_comments(text)
            for m in re.finditer(re.escape(LOCK_CALL), code):
                close = code.index(")", m.end())
                bad_text = text[:m.start()] + "1" + text[close + 1:]
                mutated += 1
                found = reset_sites_without_lock({**texts, rel: bad_text})
                self.assertTrue(found, f"{rel}: removing the lock at offset {m.start()} went unnoticed")
        self.assertGreaterEqual(mutated, 7)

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
