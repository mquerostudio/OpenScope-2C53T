#!/usr/bin/env python3
"""Static invariants of the debug-shell command table (usb_debug.c).

The table replaced a ~110-entry if/strcmp dispatch chain on 2026-08-20
(structural audit item 8.9). Its whole value is that one row binds a
command's name, handler, bus-safety flag and help text together — these
tests fail the suite if that binding rots:

  1. every row's handler function is defined in the file;
  2. every non-alias row carries help text (an alias row is an extra name
     for a handler that already has a helped row);
  3. row names are unique;
  4. THE ONE THAT BITES: any handler that drives the raw SPI3 bus
     (spi3_raw_xfer directly, or via cmd_spi3_acqread_one) must either be
     flagged SC_SPI3 (dispatcher parks the acquisition task, audit P0.1)
     or park internally with fpga_acq_pause(). Before the table existed,
     seven shell commands silently drove the bus under a running acq task.
  5. SAFE MODE (docs/ux-phase-1/safe-boot.md): the dispatcher refuses every
     row without SC_SAFE while only USB, the W25Q mutex and the shell task
     exist. Every command scripts/cdc_flash.py sends must carry it — or safe
     mode cannot reinstall firmware, which is its whole job — and no SC_SAFE
     handler may reach the FPGA, SPI3, queues or meter state that safe mode
     never created (a configASSERT there would count as a crash and throw the
     unit out of safe mode).
"""
import re
import unittest
from pathlib import Path

SRC = Path(__file__).resolve().parent.parent / "firmware/src/drivers/usb_debug.c"

ROW_RE = re.compile(
    r'CMD_([AV])\("(?P<name>[^"]+)",\s*(?P<fn>\w+),\s*(?P<flags>[^,]+),\s*'
    r'(?P<help>NULL|")',
    re.S)


def parse():
    text = SRC.read_text()
    rows = []
    for m in re.finditer(
            r'CMD_([AV])\(\s*"([^"]+)",\s*(\w+),\s*([A-Z0-9_ |]+?),\s*(NULL|")',
            text):
        rows.append({
            "kind": m.group(1),
            "name": m.group(2),
            "fn": m.group(3),
            "flags": m.group(4).strip(),
            "has_help": m.group(5) != "NULL",
        })
    # drop the two macro-definition pseudo-matches if the regex ever catches
    rows = [r for r in rows if r["fn"] != "fn"]
    return text, rows


class ShellTableInvariants(unittest.TestCase):
    @classmethod
    def setUpClass(cls):
        cls.text, cls.rows = parse()
        assert len(cls.rows) > 90, f"table parse broke: {len(cls.rows)} rows"

    def test_handlers_defined(self):
        missing = [r["fn"] for r in self.rows
                   if not re.search(r"static void %s\(" % r["fn"], self.text)]
        self.assertEqual(missing, [])

    def test_help_present_on_non_alias_rows(self):
        helped = {r["fn"] for r in self.rows if r["has_help"]}
        naked = [r["name"] for r in self.rows
                 if not r["has_help"] and r["fn"] not in helped]
        self.assertEqual(naked, [],
                         "rows with no help and no helped sibling row")

    def test_names_unique(self):
        names = [r["name"] for r in self.rows]
        dupes = sorted({n for n in names if names.count(n) > 1})
        self.assertEqual(dupes, [])

    def _bodies(self):
        """fn name -> body text, for every static function in the file.
        Function bodies end at the first close-brace in column 0, which
        holds for this file's uniform style."""
        if not hasattr(self, "_body_cache"):
            self._body_cache = {}
            # Lazy prefix so the captured word is the identifier directly
            # before '(' — a greedy [\w ]+ here backtracks to single letters.
            for m in re.finditer(
                    r"^static [^(\n]*?(\w+)\(([^;{)]*)\)\s*\n\{(.*?)\n\}",
                    self.text, re.S | re.M):
                self._body_cache[m.group(1)] = m.group(3)
        return self._body_cache

    def test_raw_spi3_users_are_flagged_or_park(self):
        bodies = self._bodies()
        # Transitive closure: a function is a bus user if its body touches
        # the raw bus itself, or calls any local function that is one. This
        # catches indirection like cmd_spi3_gowin -> spi3_gowin_read_reg ->
        # spi3_raw_xfer (the first negative control missed exactly that).
        def touches_bus(body):
            return ("spi3_raw_xfer" in body
                    or "0x40003C" in body)          # SPI3 register block
        users = {fn for fn, b in bodies.items() if touches_bus(b)}
        changed = True
        while changed:
            changed = False
            for fn, b in bodies.items():
                if fn in users:
                    continue
                if any(re.search(r"\b%s\s*\(" % u, b) for u in users):
                    users.add(fn)
                    changed = True

        offenders = []
        for r in self.rows:
            if r["fn"] not in users:
                continue
            flagged = "SC_SPI3" in r["flags"]
            parks = "fpga_acq_pause" in bodies.get(r["fn"], "")
            if not (flagged or parks):
                offenders.append(r["name"])
        self.assertEqual(offenders, [],
                         "raw-SPI3 shell commands neither SC_SPI3-flagged nor "
                         "parking internally — the exact hole audit P0.1 closed")

    def test_needargs_only_on_arg_handlers(self):
        bad = [r["name"] for r in self.rows
               if "SC_NEEDARGS" in r["flags"] and r["kind"] != "A"]
        self.assertEqual(bad, [])

    # ── 5. safe mode ────────────────────────────────────────────────────

    CDC_FLASH = SRC.parents[3] / "scripts" / "cdc_flash.py"

    def _cdc_flash_commands(self):
        """Shell command words cdc_flash.py writes: s.write(f"fwload ...")."""
        text = self.CDC_FLASH.read_text()
        return set(re.findall(r'\.write\(\s*f?b?"([a-z][a-z]*)[ \\]', text))

    def test_cdc_flash_parse_finds_its_commands(self):
        # Negative control for the parser below: if it found nothing, the
        # coverage test would pass vacuously.
        found = self._cdc_flash_commands()
        self.assertTrue({"fwload", "fwapply"} <= found, f"parsed {found!r}")

    def test_safe_mode_covers_cdc_flash(self):
        safe = {r["name"] for r in self.rows if "SC_SAFE" in r["flags"]}
        missing = sorted(self._cdc_flash_commands() - safe)
        self.assertEqual(missing, [],
                         "commands scripts/cdc_flash.py sends that SAFE MODE refuses")

    def test_safe_mode_set_is_the_documented_one(self):
        # Pinned so a row added to safe mode is a decision, not a drive-by:
        # update docs/ux-phase-1/safe-boot.md with it.
        safe = {r["name"] for r in self.rows if "SC_SAFE" in r["flags"]}
        self.assertEqual(safe, {
            "help", "?", "version", "usbstat", "usbstat heal",
            "fwload", "fwstat", "fwapply", "fwswap", "fwcrumb", "fwcrumb clear",
        })

    def test_safe_mode_text_avoids_cdc_flash_tokens(self):
        # cdc_flash.py waits for "GO ", "fwload:", "STAGED", "recovery" and
        # aborts a transfer on "ERROR" anywhere in what the device says. The
        # safe-mode lines can reach it mid-wait (banner, refusals), so none
        # of their literals may contain one.
        bodies = self._bodies()
        tokens = ("GO ", "fwload:", "STAGED", "ERROR", "recovery")
        checked = 0
        hits = []
        for fn in ("usb_print_safe_boot", "dispatch_command", "cmd_help",
                   "shell_send_banner"):
            body = bodies.get(fn, "")
            self.assertTrue(body, f"no body found for {fn}")
            for lit in re.findall(r'"((?:[^"\\\n]|\\.)*)"', body):
                checked += 1
                hits += [(fn, lit) for t in tokens if t in lit]
        self.assertGreater(checked, 5, "literal extraction broke")
        self.assertEqual(hits, [])

    def test_safe_rows_never_reach_uncreated_state(self):
        bodies = self._bodies()
        banned = ("fpga", "spi3_", "xQueue", "meter_", "button_", "scope_",
                  "siggen", "uptime_seconds", "settings_store")
        offenders = []
        for r in self.rows:
            if "SC_SAFE" not in r["flags"]:
                continue
            if "SC_SPI3" in r["flags"]:
                offenders.append((r["name"], "SC_SPI3"))
            body = bodies.get(r["fn"], "")
            self.assertTrue(body, f"no body found for {r['fn']}")
            for tok in banned:
                if tok in body:
                    offenders.append((r["name"], tok))
        self.assertEqual(offenders, [])


if __name__ == "__main__":
    unittest.main(verbosity=2)
