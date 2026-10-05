"""The firmware facts the MCP press gate stands on, held against the firmware
source, so a change there turns this red instead of silently opening the gate.

Below --level unsafe mcp_server.py lets every menu key through except those
that would fire a row the firmware marks dangerous (MENU_F_DANGER, reported
by GET_FOCUS as ROW_DANGER): OK on a marked confirm or action row, LEFT/RIGHT/
OK on a marked value row. That is only safe while:

1. the navigator (firmware/src/ui/menu.c) runs a CONFIRM row on OK, OK and on
   nothing else, and never runs or arms anything on LEFT/RIGHT. menu.c is
   pure C, so it is compiled here with menu_gate_check.c, which feeds every
   key from every kind of row, armed and not;
2. every row of the tree (firmware/src/ui/menu_tree.c) whose action
   (run_action) or value change (apply_value) writes flash, reboots, powers
   off or erases settings carries the mark, the rows the design marks with a
   warning sign are also confirm rows (two OKs for a person too), and nothing
   reached by a tool screen (tool_key, open_screen) does any of that. The
   mark is read from the row definitions themselves: the CONFD/ENUMD-style
   macros whose #define carries MENU_F_DANGER, or MENU_F_DANGER written in a
   row literal;
3. the menu owns every key but POWER while it is up (input_handler.c), so
   the grammar above is the whole story in mode 3; SAVE in meter mode
   toggles the debug overlay and requests no screenshot; and SAVE in siggen
   mode is refused by the generator's own key map (siggen_form.c
   siggen_key_plan(BTN_SAVE) is SIGGEN_DO_REFUSE "SAVE: scope only" on every
   row, compiled here with siggen_save_check.c), which input_handler.c runs
   before the general switch. Those are the two modes where the gate lets
   SAVE through (mcp_server.py SAVE_HARMLESS_MODES).

Each check has negative controls: a deliberately broken navigator, and
mutated copies of the source text, that must make it fail.
"""
from __future__ import annotations

import os
import re
import shutil
import subprocess
import tempfile
import unittest

HERE = os.path.dirname(os.path.abspath(__file__))
ROOT = os.path.abspath(os.path.join(HERE, "..", "..", ".."))
FW = os.path.join(ROOT, "firmware")
UI = os.path.join(ROOT, "firmware", "src", "ui")
SIGGEN_FORM = os.path.join(UI, "siggen_form.c")
TASKS = os.path.join(ROOT, "firmware", "src", "tasks")
MENU_TREE = os.path.join(UI, "menu_tree.c")
INPUT_HANDLER = os.path.join(TASKS, "input_handler.c")

# Calls that write MCU or W25Q flash, reboot, power off or erase settings
# (names from the firmware headers). settings_store_flush is not here: it is
# the routine commit every settings change ends in, menu or not.
DANGER = re.compile(
    r"\b(startup_mode_adjust|startup_mode_set|dfu_request_reboot|NVIC_SystemReset|"
    r"system_settings_reset|power_off_sequence|power_off_tail_begin|"
    r"cal_backup_restore|cal_backup_store|cal_backup_write_header|"
    r"flash_fs_raw_sector_erase|flash_fs_raw_write_block|flash_fs_write_atomic|"
    r"flash_regions_erase_abs|flash_regions_write_abs|"
    r"screenshot_request|screenshot_save\w*|screenshot_capture_bmp|screenshot_store_write|"
    r"screenshot_store_delete|screenshot_delete|screenshot_clear|screenshot_journal_discard)\s*\(")
# The rows the design marks with a warning sign (UX proposal 2026-10-02 §3).
WARNING_ROWS = ("R_SYS_STARTUP", "R_SYS_FWUPD", "R_SYS_RESET")


def read(path: str) -> str:
    with open(path) as f:
        return f.read()


def code_only(text: str) -> str:
    """Comments removed: a comment that names a call is not a call."""
    return re.sub(r"/\*.*?\*/|//[^\n]*", " ", text, flags=re.S)


def function_body(text: str, signature: str) -> str:
    """The text between the braces of the function whose definition starts
    with `signature`; "" when it is not there."""
    i = text.find(signature)
    if i < 0:
        return ""
    i = text.find("{", i)
    depth = 0
    for j in range(i, len(text)):
        if text[j] == "{":
            depth += 1
        elif text[j] == "}":
            depth -= 1
            if depth == 0:
                return text[i + 1:j]
    return ""


def case_blocks(body: str, label=r"R_\w+"):
    """[(labels, code)] of a switch body: consecutive `case X:` labels with
    nothing between them share the code that follows the last one."""
    marks = list(re.finditer(rf"\bcase\s+({label})\s*:|\bdefault\s*:", body))
    out, group = [], []
    for k, m in enumerate(marks):
        group.append(m.group(1) or "default")
        end = marks[k + 1].start() if k + 1 < len(marks) else len(body)
        code = body[m.end():end]
        if code.strip():
            out.append((group, code))
            group = []
    return out


ROW_MACRO_DEF = re.compile(r"#define\s+(\w+)\(\s*lbl\s*,\s*id\b[^)]*\)\s*\{([^}\n]*)\}")


def row_marks(text: str) -> dict:
    """{row id: (kind macro or literal kind, marked)} for every row of the
    tree. `text` is code_only()'d menu_tree.c."""
    macros = {m.group(1): m.group(2) for m in ROW_MACRO_DEF.finditer(text)}
    rows = {}
    for name, body in macros.items():
        kind = re.search(r"MENU_ROW_(\w+)", body)
        for m in re.finditer(rf"\b{name}\(\s*(?:\"[^\"]*\"|\w+)\s*,\s*(R_\w+)", text):
            rows[m.group(1)] = (kind.group(1) if kind else "?", "MENU_F_DANGER" in body)
    for m in re.finditer(r"\{\s*(?:\"[^\"]*\"|\w+)\s*,\s*MENU_ROW_(\w+)\s*,\s*(R_\w+)\s*,\s*([^,]+),",
                         text):
        rows[m.group(2)] = (m.group(1), "MENU_F_DANGER" in m.group(3))
    return rows


def danger_cases(body: str):
    """[(labels, call name)] for every DANGER call in a switch body; a call
    outside any `case` comes back with labels []."""
    out = []
    blocks = case_blocks(body)
    first = re.search(r"\bcase\s+R_\w+\s*:", body)
    head = body[:first.start()] if first else body
    for m in DANGER.finditer(head):
        out.append(([], m.group(1)))
    for labels, code in blocks:
        for m in DANGER.finditer(code):
            out.append((labels, m.group(1)))
    return out


def menu_tree_violations(text: str) -> list:
    text = code_only(text)
    bad = []
    rows = row_marks(text)
    if len(rows) < 20 or not any(marked for _, marked in rows.values()):
        return [f"parsed {len(rows)} rows, {sum(m for _, m in rows.values())} marked: the row "
                "macros changed shape, re-check row_marks()"]
    for rid in WARNING_ROWS:
        kind, marked = rows.get(rid, ("missing", False))
        if kind != "CONFIRM":
            bad.append(f"{rid} is not a confirm row ({kind}): OK would run it in one press")
        if not marked:
            bad.append(f"{rid} lacks MENU_F_DANGER: the MCP gate would let an agent fire it")
    for fn, keys in (("static uint8_t run_action(", "OK"),
                     ("static uint8_t apply_value(", "LEFT/RIGHT/OK")):
        body = function_body(text, fn)
        name = fn.split()[-1] + ")"
        if not body:
            bad.append(f"{name} not found: re-check what each menu row does")
            continue
        for labels, call in danger_cases(body):
            if not labels:
                bad.append(f"{name} calls {call}() outside any row's case: every {keys} would act")
            for rid in labels:
                if rid == "default" or not rows.get(rid, ("", False))[1]:
                    bad.append(f"{name} case {rid} calls {call}() but the row lacks "
                               "MENU_F_DANGER: the MCP gate would let an agent fire it")
    fired = {rid for labels, _ in danger_cases(function_body(text, "static uint8_t run_action("))
             for rid in labels}
    if not {"R_SYS_STARTUP", "R_SYS_FWUPD"} <= fired:
        bad.append(f"the checker found the flash write/reboot rows {sorted(fired)} in "
                   "run_action, expected Startup on boot and Firmware update: parse broke")
    for fn in ("static uint8_t tool_key(", "static uint8_t open_screen("):
        body = function_body(text, fn)
        if not body:
            bad.append(f"{fn.split()[-1]}) not found: re-check what a tool-screen key reaches")
        elif DANGER.search(body):
            bad.append(f"{fn.split()[-1]}) calls {DANGER.search(body).group(1)}(): a tool-screen "
                       "key, which the MCP gate lets through, would act")
    return bad


def input_handler_violations(text: str) -> list:
    text = code_only(text)
    bad = []
    body = function_body(text, "uint8_t input_handle_button(")
    if not body:
        return ["input_handle_button() not found"]
    menu = body.find("ui_menu_handle_key(")
    firsts = [i for i in (body.find("switch (button)"), body.find("scope_time_key(")) if i >= 0]
    if menu < 0 or not firsts or menu > min(firsts) or \
            not re.search(r"current_mode\s*==\s*MODE_SETTINGS\s*&&\s*button\s*!=\s*BTN_POWER",
                          body[:menu]):
        bad.append("the menu no longer receives every key but POWER first while it is up "
                   "(MODE_SETTINGS): the MCP gate's reading of mode 3 assumes it does")
    saves = [code for labels, code in case_blocks(body, r"BTN_\w+") if "BTN_SAVE" in labels]
    if not saves:
        return bad + ["no `case BTN_SAVE:` in input_handle_button()"]
    m = re.search(r"if\s*\(\s*current_mode\s*==\s*MODE_MULTIMETER\s*\)\s*\{", saves[-1])
    meter = function_body(saves[-1][m.start():], "if") if m else ""
    if not meter:
        bad.append("SAVE has no meter-mode branch: re-review SAVE_HARMLESS_MODES in mcp_server.py")
    elif re.search(r"screenshot|DCMD_SCREENSHOT", meter) or DANGER.search(meter):
        bad.append("SAVE in meter mode now writes (screenshot): drop \"meter\" from "
                   "SAVE_HARMLESS_MODES in mcp_server.py")
    elif "meter_toggle_debug_overlay" not in meter:
        bad.append("SAVE in meter mode no longer toggles the debug overlay: re-review "
                   "SAVE_HARMLESS_MODES in mcp_server.py")
    return bad


def siggen_route_violations(text: str) -> list:
    """input_handler.c must hand every generator key but POWER to siggen_key()
    (the siggen_form.c map) before the general switch, and siggen_key() must
    not itself write anything."""
    text = code_only(text)
    bad = []
    body = function_body(text, "uint8_t input_handle_button(")
    if not body:
        return ["input_handle_button() not found"]
    route = re.search(r"button\s*!=\s*BTN_POWER\s*&&\s*\(\s*current_mode\s*==\s*MODE_SIGNAL_GEN\b"
                      r"[^;]*?\?\s*siggen_key\(button\)", body, flags=re.S)
    general = body.find("switch (button)")
    if not route or (general >= 0 and route.start() > general):
        bad.append("siggen mode no longer hands its keys to siggen_key() before the general "
                   "switch: re-review \"siggen\" in SAVE_HARMLESS_MODES in mcp_server.py")
    sk = function_body(text, "static uint8_t siggen_key(")
    if not sk:
        bad.append("siggen_key() not found")
    elif DANGER.search(sk):
        bad.append(f"siggen_key() calls {DANGER.search(sk).group(1)}(): SAVE in siggen mode "
                   "may write; drop \"siggen\" from SAVE_HARMLESS_MODES in mcp_server.py")
    return bad


class TestSiggenSave(unittest.TestCase):
    """Premise 3, generator half: siggen_key_plan(BTN_SAVE) refuses, compiled."""

    @classmethod
    def setUpClass(cls):
        cls.cc = shutil.which("cc") or shutil.which("gcc")
        if cls.cc is None:
            raise unittest.SkipTest("no C compiler for siggen_save_check.c")
        cls.tmp = tempfile.mkdtemp()
        cls.form = read(SIGGEN_FORM)

    def build_and_run(self, form_path: str) -> subprocess.CompletedProcess:
        exe = os.path.join(self.tmp, "ssc")
        inc = []
        for d in ("src/dsp", "src/ui", "src/drivers", "src/util", "src/fonts", "tests"):
            inc += ["-I", os.path.join(FW, d)]
        subprocess.run([self.cc, "-std=c11", "-Wall", "-Wextra", "-Werror", *inc,
                        os.path.join(HERE, "siggen_save_check.c"),
                        os.path.join(FW, "src", "dsp", "signal_gen.c"),
                        os.path.join(FW, "src", "dsp", "siggen_plan.c"),
                        form_path,
                        os.path.join(FW, "tests", "fake_dac_output.c"), "-lm", "-o", exe],
                       check=True)
        return subprocess.run([exe], capture_output=True, text=True)

    def test_siggen_save_is_refused(self):
        r = self.build_and_run(SIGGEN_FORM)
        self.assertEqual(r.returncode, 0, r.stdout)

    def test_a_save_that_acts_is_caught(self):
        refuse = 'return plan(SIGGEN_DO_REFUSE, 0, "SAVE: scope only");'
        self.assertEqual(self.form.count(refuse), 1, "SAVE's plan line moved: re-aim the mutants")
        for name, new in (("falls through to the general switch", "return plan(SIGGEN_DO_NONE, 0, NULL);"),
                          ("toggles the output", "return plan(SIGGEN_DO_OUTPUT, 0, NULL);")):
            with self.subTest(mutant=name):
                path = os.path.join(self.tmp, "siggen_form.c")
                with open(path, "w") as f:
                    f.write(self.form.replace(refuse, new, 1))
                r = self.build_and_run(path)
                self.assertNotEqual(r.returncode, 0, f"mutant '{name}' was NOT caught")

    def test_siggen_keys_reach_the_generator_map(self):
        self.assertEqual(siggen_route_violations(read(INPUT_HANDLER)), [])

    def test_a_lost_route_is_caught(self):
        text = read(INPUT_HANDLER)
        old = "(current_mode == MODE_SIGNAL_GEN || current_mode == MODE_MULTIMETER)"
        self.assertEqual(text.count(old), 1)
        mutant = text.replace(old, "(current_mode == MODE_MULTIMETER)", 1)
        self.assertTrue(any("siggen_key()" in v for v in siggen_route_violations(mutant)))
        sig = "static uint8_t siggen_key(button_id_t b)\n{"
        self.assertEqual(text.count(sig), 1)
        mutant = text.replace(sig, sig + "\n    (void)screenshot_request();", 1)
        self.assertTrue(any("SAVE_HARMLESS_MODES" in v for v in siggen_route_violations(mutant)))


class TestMenuGrammar(unittest.TestCase):
    """P1-P4 of menu_gate_check.c against the real menu.c."""

    @classmethod
    def setUpClass(cls):
        cls.cc = shutil.which("cc") or shutil.which("gcc")
        if cls.cc is None:
            raise unittest.SkipTest("no C compiler for menu_gate_check.c")
        cls.tmp = tempfile.mkdtemp()

    def build_and_run(self, mutant: int) -> subprocess.CompletedProcess:
        exe = os.path.join(self.tmp, f"mgc{mutant}")
        subprocess.run([self.cc, "-std=gnu11", "-Wall", "-Wextra", "-Werror",
                        f"-DGATE_MUTANT={mutant}", "-I", UI,
                        os.path.join(HERE, "menu_gate_check.c"), os.path.join(UI, "menu.c"),
                        "-o", exe], check=True)
        return subprocess.run([exe], capture_output=True, text=True)

    def test_navigator_keeps_the_promises(self):
        r = self.build_and_run(0)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertRegex(r.stdout, r"\b(\d+) cases, 0 broken")
        self.assertGreaterEqual(int(re.search(r"(\d+) cases", r.stdout).group(1)), 40)

    def test_a_broken_navigator_is_caught(self):
        for mutant, promise in ((1, "P2"), (2, "P1"), (3, "P3"), (4, "P4")):
            r = self.build_and_run(mutant)
            self.assertNotEqual(r.returncode, 0, f"mutant {mutant} not caught:\n{r.stdout}")
            self.assertIn(f"BROKEN {promise}", r.stdout)


class TestMenuTree(unittest.TestCase):
    def setUp(self):
        self.text = read(MENU_TREE)

    def test_dangerous_rows_are_marked(self):
        self.assertEqual(menu_tree_violations(self.text), [])

    def test_the_marks_are_read_from_the_rows(self):
        rows = row_marks(code_only(self.text))
        self.assertEqual(rows["R_SYS_STARTUP"], ("CONFIRM", True))
        self.assertEqual(rows["R_SYS_RESET"], ("CONFIRM", True))
        self.assertEqual(rows["R_MODE"], ("ENUM", False))
        self.assertEqual(rows["R_T_COMP"], ("ACTION", False))
        self.assertEqual(sorted(r for r, (_, m) in rows.items() if m), sorted(WARNING_ROWS))

    def test_an_unmarked_dangerous_row_is_caught(self):
        m = re.search(r"\bCONFD\((\s*\"Startup on boot\",\s*R_SYS_STARTUP)", self.text)
        self.assertIsNotNone(m, "the Startup on boot row moved: update this control")
        unmarked = self.text[:m.start()] + "CONF(" + m.group(1) + self.text[m.end():]
        v = menu_tree_violations(unmarked)
        self.assertTrue(any("R_SYS_STARTUP lacks MENU_F_DANGER" in x for x in v), v)
        self.assertTrue(any("case R_SYS_STARTUP calls startup_mode_adjust" in x for x in v), v)

    def test_a_one_press_dangerous_row_is_caught(self):
        m = re.search(r"\bCONFD\((\s*\"Startup on boot\",\s*R_SYS_STARTUP),\s*\"[^\"]*\"\)",
                      self.text)
        one_ok = self.text[:m.start()] + "ACT(" + m.group(1) + ")" + self.text[m.end():]
        self.assertTrue(any("R_SYS_STARTUP is not a confirm row" in x
                            for x in menu_tree_violations(one_ok)))

    def test_an_action_row_that_reboots_is_caught(self):
        i = self.text.index("case R_T_COMP:")
        mutant = self.text[:i] + "case R_T_COMP: dfu_request_reboot();\n    " + \
            self.text[i + len("case R_T_COMP:"):]
        self.assertTrue(any("case R_T_COMP calls dfu_request_reboot" in v
                            for v in menu_tree_violations(mutant)))

    def test_a_value_change_that_writes_flash_must_be_marked(self):
        """The case the task names: a value row whose change writes MCU
        flash. Unmarked it is caught; marked ENUMD it is what the gate
        expects (LEFT/RIGHT/OK refused on it)."""
        case = "    case R_SCALE:   ss->true_scale = (v != 0u);  break;"
        self.assertIn(case, self.text)
        mutant = self.text.replace(case, "    case R_SCALE:   startup_mode_adjust(1);  break;", 1)
        self.assertTrue(any("apply_value() case R_SCALE calls startup_mode_adjust" in v
                            for v in menu_tree_violations(mutant)))
        row = 'ENUMR("Scale",       R_SCALE),'
        self.assertIn(row, mutant)
        marked = mutant.replace(row, 'ENUMD("Scale",       R_SCALE),', 1)
        self.assertEqual([v for v in menu_tree_violations(marked) if "R_SCALE" in v], [])
        literal = mutant.replace(row, '{ "Scale", MENU_ROW_ENUM, R_SCALE, MENU_F_DANGER, NULL, NULL },', 1)
        self.assertEqual([v for v in menu_tree_violations(literal) if "R_SCALE" in v], [])

    def test_a_flash_write_outside_any_case_is_caught(self):
        sig = "static uint8_t apply_value(uint8_t id, uint8_t v)\n{"
        self.assertIn(sig, self.text)
        mutant = self.text.replace(sig, sig + "\n    startup_mode_adjust(1);", 1)
        self.assertTrue(any("outside any row's case" in v for v in menu_tree_violations(mutant)))

    def test_a_tool_screen_that_writes_is_caught(self):
        sig = "static uint8_t tool_key(button_id_t b)\n{"
        self.assertIn(sig, self.text)
        mutant = self.text.replace(sig, sig + "\n    (void)screenshot_request();", 1)
        self.assertTrue(any("tool_key" in v for v in menu_tree_violations(mutant)))


class TestInputHandler(unittest.TestCase):
    def setUp(self):
        self.text = read(INPUT_HANDLER)

    def test_menu_owns_its_keys_and_meter_save_writes_nothing(self):
        self.assertEqual(input_handler_violations(self.text), [])

    def test_meter_save_turned_screenshot_is_caught(self):
        self.assertIn("meter_toggle_debug_overlay();", self.text)
        mutant = self.text.replace("meter_toggle_debug_overlay();", "(void)screenshot_request();", 1)
        self.assertTrue(any("SAVE_HARMLESS_MODES" in v for v in input_handler_violations(mutant)))

    def test_a_key_taken_before_the_menu_is_caught(self):
        body_start = self.text.index("uint8_t input_handle_button(")
        brace = self.text.index("{", body_start) + 1
        mutant = self.text[:brace] + "\n    switch (button) { default: break; }" + self.text[brace:]
        self.assertTrue(any("every key but POWER" in v for v in input_handler_violations(mutant)))


if __name__ == "__main__":
    unittest.main(verbosity=2)
