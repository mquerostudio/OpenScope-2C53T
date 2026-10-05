"""MCP server: lets an LLM agent (Claude Code, Claude Desktop, …) drive an
OpenScope 2C53T through the same API as the `openscope` CLI.

    uv run --no-project --python 3.12 --with mcp --with pyserial python -m openscope.mcp_server [--port P] [--level L]

Claude Code:
    claude mcp add openscope -- uv run --no-project --python 3.12 --with mcp \
        --with pyserial --directory <repo>/tools/openscope_host python -m openscope.mcp_server

Safety: the debug shell can erase flash (`fwapply`, `flash wtest`), park the
FPGA or desynchronise acquisition. Whoever starts the server picks how much
of it the agent may reach (device.py owns the tables):

    --level readonly   READ_ONLY_SHELL only (the default)
    --level bench      + BENCH_SHELL: scope/acquisition settings and reads
    --level unsafe     the whole shell, for bench work with a human watching

scope_shell never sends NEVER_SHELL (see NEVER_SHELL_WHAT) at any level, and
scope_press refuses POWER at every level. Below `unsafe`, scope_press refuses
in the device menu only the keys that would fire a row the firmware marks
dangerous (MENU_F_DANGER, set on the row's definition in menu_tree.c and
reported by GET_FOCUS): today Menu > System > Startup on boot (OK, OK rewrites
an MCU flash sector; greyed in warm-handoff/guest builds), Firmware update
("Reboot" in guest builds; OK, OK reboots, ending the session) and Reset
settings (OK, OK erases the saved settings). Which keys fire a marked row
follows from its kind: OK on a confirm or action row, LEFT/RIGHT/OK on a value
row. Every other key works in the menu, so an agent can change mode (MENU,
LEFT/RIGHT on the Mode row, MENU) and any value, as a person would. The focus
is read right before each OK/LEFT/RIGHT and only once the scope reports that
it has finished handling every earlier key. Firmware without GET_FOCUS gets
the older, coarser gate: OK/LEFT/RIGHT refused while STATUS reports mode 3,
because older images' Settings menu rewrote the boot sector on LEFT/RIGHT and
ran the FPGA SPI Scanner on OK. Also below `unsafe`, SAVE is
refused unless the scope is in meter or siggen mode (there it writes
nothing): everywhere else SAVE writes a SCRNnnnn.BMP into the W25Q FAT
volume (the effect `screen save` is NEVER_SHELL for). At --level unsafe only POWER is filtered. `--allow-raw-shell` is a
deprecated alias for `--level unsafe`.
"""
from __future__ import annotations

import argparse
import sys
import threading
import time
from typing import Callable, List, Optional

from . import proto
from .device import Device, DeviceError, Nak
from .link import NoDevice
from .screen import png_bytes

# What an agent may run at each level (device.py owns the lists).
from .device import (BENCH_ARG_RULES, BENCH_SHELL, NEVER_SHELL,  # noqa: E402
                     NEVER_SHELL_WHAT, READ_ONLY_SHELL, SHELL_LEVELS, shell_refusal)


class Refused(RuntimeError):
    """A safety refusal (level, deny-list, POWER): reaches the agent as a
    ToolError like every other expected outcome, never as a server fault."""


class _Unsettled(Exception):
    """The scope kept reporting that it was still handling earlier keys."""


#: Menu screens other than the row list (ui_menu_screen_t): About and the
#: three tools, where OK and MENU only go back to the list and no key writes
#: anything (test_gate_premises.py holds tool_key/open_screen to that). An
#: unknown screen is refused.
SAFE_TOOL_SCREENS = (2, 4, 5, 6)
MENU_MODE = 3

#: The rows the firmware marks MENU_F_DANGER today (menu_tree.c). The gate
#: reads the mark from GET_FOCUS, not this text; this is only what the
#: refusals tell the agent.
DANGER_ROWS_WHAT = ("Startup on boot (writes an MCU flash sector), Firmware update - "
                    "\"Reboot\" in guest builds - (reboots, ending the session) and Reset "
                    "settings (erases the saved settings)")


def fires_danger(f: "proto.Focus", key: str) -> Optional[bool]:
    """Would `key` (OK, LEFT or RIGHT) fire the selected row's dangerous
    effect? From the menu grammar (firmware/src/ui/menu.h; the premises test
    compiles menu.c to hold it): OK runs or arms a CONFIRM or ACTION row and
    steps a value row; LEFT/RIGHT change a value row and do nothing on
    CONFIRM/ACTION/INFO rows (RIGHT opens a submenu). False for a row without
    the danger mark; None for a marked row of a kind this host does not know."""
    if not (f.menu_open and f.screen == proto.MENU_SCREEN_LIST and f.danger):
        return False
    if f.row_kind in (proto.ROW_SUBMENU, proto.ROW_INFO):
        return False
    if key == "OK":
        return True if f.row_kind in (proto.ROW_CONFIRM, proto.ROW_ACTION, proto.ROW_ENUM) else None
    if f.row_kind == proto.ROW_ENUM:
        return True
    return False if f.row_kind in (proto.ROW_CONFIRM, proto.ROW_ACTION) else None


def menu_refusal(f: "proto.Focus", key: str, level: str) -> Optional[str]:
    """Why `key` (OK, LEFT or RIGHT) must not be pressed now at `level`
    (below unsafe), or None. `f` must be settled: it then is the state the
    key will meet. Only a key that would fire a row the firmware marks
    dangerous (ROW_DANGER) is refused; the kind of row says which keys fire
    it (fires_danger). Reports the firmware does not make
    (a row armed that is not a confirm row, a menu reported open with no
    row, an unknown screen or a marked row of an unknown kind) fail closed."""
    if f.mode != MENU_MODE:
        return None                     # no menu: OK is RUN/STOP, arrows are V/div, ...
    head = f"{key} refused at --level {level}: "
    if not f.menu_open:
        return (head + "the scope reports its menu (mode 3) but no menu row is selected, so "
                f"what {key} would do is unknown. UP or DOWN brings the rows back; then "
                f"{key} is checked again.")
    if f.screen != proto.MENU_SCREEN_LIST:
        if f.screen in SAFE_TOOL_SCREENS:
            return None                 # About / a tool screen: nothing there writes
        return (head + f"the menu shows screen {f.screen}, which this host does not know. "
                "MENU goes back to the row list.")
    if f.armed and f.row_kind != proto.ROW_CONFIRM:
        return (head + f"the scope reports {f.where} ({f.kind_name}) as armed, which only a "
                "confirm row can be; the report is not trusted. MENU cancels.")
    fires = fires_danger(f, key)
    if fires is False:
        return None
    greyed = f" (greyed on this unit: {f.disabled_reason})" if f.disabled_reason else ""
    does = f': "{f.consequence}"' if f.consequence else ""
    tail = (f"Rows marked dangerous by the firmware - today {DANGER_ROWS_WHAT} - are refused "
            "below --level unsafe; every other row works (UP/DOWN move, LEFT/RIGHT change a "
            "value, OK opens, steps or runs, MENU goes back). Ask the human to do it on the "
            "scope, or start the server with --level unsafe.")
    if fires is None:
        return (head + f"{f.where} is marked dangerous and is a menu row of kind "
                f"{f.row_kind}, which this host does not know, so which keys fire it is "
                "unknown. " + tail)
    if f.armed:
        return (head + f"{f.where} is ARMED: a second OK would run it{does}. Any other key "
                "(MENU, UP, DOWN) cancels it and does nothing else. " + tail)
    if f.row_kind == proto.ROW_CONFIRM:
        what = f"a confirm row{greyed}: OK arms it and a second OK runs it{does}"
    elif f.row_kind == proto.ROW_ENUM:
        what = (f"a value row whose change writes flash, reboots or erases{greyed}: "
                f"LEFT, RIGHT and OK change it{does}")
    else:
        what = f"an action row{greyed}: OK runs it{does}"
    return head + f"the menu's selection is {f.where}, {what}. " + tail


class ScopeSession:
    """One lazily opened Device shared by all tool calls, serialised by a lock."""

    def __init__(self, port: Optional[str] = None, level: str = "readonly",
                 opener=Device.open, *, allow_raw_shell: bool = False,
                 sleep: Callable[[float], None] = time.sleep):
        if allow_raw_shell:                 # deprecated spelling of level="unsafe"
            level = "unsafe"
        if level not in SHELL_LEVELS:
            raise ValueError(f"unknown level {level!r} (one of {', '.join(SHELL_LEVELS)})")
        self.port = port
        self.level = level
        self._opener = opener
        self._sleep = sleep
        self._dev: Optional[Device] = None
        self._lock = threading.Lock()
        self._last_frame_id: Optional[int] = None

    def _device(self) -> Device:
        if self._dev is None:
            self._dev = self._opener(self.port)
        return self._dev

    def _call(self, fn):
        with self._lock:
            try:
                return fn(self._device())
            except NoDevice as e:
                self._dev = None
                raise RuntimeError(f"{e}. Is the scope plugged in and running OpenScope?") from None
            except Nak as e:
                raise RuntimeError(str(e)) from None
            except (DeviceError, proto.ProtocolError, OSError) as e:
                self._drop()        # the next call reopens instead of reusing a dead port
                raise RuntimeError(f"device error: {e}") from None

    def _drop(self) -> None:
        if self._dev is not None:
            try:
                self._dev.close()
            finally:
                self._dev = None

    # ── tools ────────────────────────────────────────────────────
    def info(self) -> dict:
        def run(dev: Device) -> dict:
            st = dev.status()
            try:
                menu = self._menu_info(dev.focus())
            except (Nak, proto.ProtocolError) as e:     # the rest of the status still stands
                menu = {"reported": False, "note": f"GET_FOCUS failed: {e}"}
            return {
                "port": dev.link.port,
                "firmware": dev.ping(),
                "protocol_version": st.proto_version,
                "mode": st.mode_name,
                "battery_pct": st.battery_pct if st.battery_known else None,
                "battery_mv": st.battery_mv if st.battery_known else None,
                "charging": st.charging,
                "battery_critical": st.battery_critical,
                "capture_ready": st.capture_ready,
                "uptime_s": round(st.uptime_ms / 1000, 1),
                "usb_tx_stalls": st.usb_tx_stalls,
                "usb_self_heals": st.usb_heals,
                "menu": menu,
            }
        return self._call(run)

    def _menu_info(self, f: Optional["proto.Focus"]) -> dict:
        """The device menu as GET_FOCUS reports it, for scope_info."""
        if f is None:
            return {"reported": False,
                    "note": "this firmware does not report the menu focus (no GET_FOCUS): "
                            "below --level unsafe OK, LEFT and RIGHT are refused whenever "
                            "the menu is open"}
        if f.mode != MENU_MODE:
            return {"open": False}
        out = {"open": f.menu_open, "returns_to": f.return_mode_name}
        if not f.menu_open:
            return out
        out.update(screen=f.screen_name, page=f.page, row=f.label, row_kind=f.kind_name,
                   armed=f.armed)
        if f.disabled_reason:
            out["greyed"] = f.disabled_reason
        if f.consequence:
            out["consequence"] = f.consequence
        out["dangerous"] = f.danger
        if self.level != "unsafe" and f.settled:
            out["ok_allowed"] = menu_refusal(f, "OK", self.level) is None
            out["left_right_allowed"] = menu_refusal(f, "LEFT", self.level) is None
        elif self.level != "unsafe":
            out["ok_allowed"] = out["left_right_allowed"] = None
        if not f.settled:
            out["note"] = "the scope was still handling earlier keys: this may be stale"
        return out

    def meter(self) -> dict:
        def run(dev: Device) -> dict:
            m = dev.meter()
            return {
                "value": m.value, "unit": m.unit, "display": m.display, "result": m.result,
                "raw_bcd": m.raw_bcd, "decimal_pos": m.decimal_pos, "update_count": m.update_count,
                "submode": m.submode, "ac": m.ac, "autorange": m.autorange, "hold": m.hold,
                "note": "absolute accuracy is unverified on this unit; raw_bcd is what the meter chip reported",
            }
        return self._call(run)

    def waveform(self, channels: Optional[List[int]] = None) -> dict:
        """One capture as header + raw samples + a compact summary per channel.
        Refusals are explained, never papered over: no capture yet, wrong
        mode, unmeasured volts or rate all say what is missing and why."""
        try:
            mask = proto.channel_mask(channels if channels else [1])
        except ValueError as e:
            raise RuntimeError(str(e)) from None

        def run(dev: Device) -> dict:
            try:
                waves = dev.waveform(mask)
            except Nak as e:
                name = proto.ERRORS.get(e.code, "")
                raise RuntimeError(f"{e}: {proto.NAK_HINTS.get(name, 'refused')}") from None
            fid = waves[0].frame_id
            notes = [
                "samples are raw unsigned 8-bit ADC counts (0..255); calibrated=false: this unit has "
                "no calibration, so there are no absolute volts",
                f"samples[0:{waves[0].head_skip}] are a known record-head defect; the summary uses "
                "the rest",
            ]
            if waves[0].time_ordered:
                notes.append("record is time-ordered: the hardware trigger is at index 512")
            else:
                notes.append("record is not time-ordered: the trigger position in it is unknown")
            if fid == self._last_frame_id:
                notes.append("same frame_id as the previous call: no new capture since then "
                             "(acquisition stopped or held: RUN/STOP, SINGLE, or NORMAL without a trigger)")
            self._last_frame_id = fid
            return {
                "frame_id": fid,
                "channels": [dict(w.header(), summary=w.summary(), samples=list(w.samples))
                             for w in waves],
                "notes": notes,
            }
        return self._call(run)

    #: The modes where SAVE writes nothing: in meter mode it toggles the debug
    #: overlay; in siggen mode the generator's key map refuses it with the
    #: popup "SAVE: scope only". Everywhere else (the scope; the menu's mode
    #: is "settings", where an older or newer image may differ) it erases and
    #: rewrites FAT and root-directory sectors of the stock W25Q volume "2:".
    #: tests/test_gate_premises.py premise 3 holds input_handler.c to the
    #: meter half and siggen_form.c's siggen_key_plan(BTN_SAVE) to the siggen
    #: half.
    SAVE_HARMLESS_MODES = ("meter", "siggen")
    #: How long a gated press waits for the scope to finish the keys pressed
    #: before it (GET_FOCUS `settled`). A BUTTON is ACKed once queued, and one
    #: key can hold the input task for seconds: a meter function change, or
    #: MENU closing into the meter, runs a transition of ~1.4 s and up to
    #: ~4.7 s on a meter SoC wake timeout (fpga.c; MENU first waits for an AUTO
    #: scan left mid-way); Trigger > Level parks acquisition for its register
    #: write; closing the menu commits settings to the W25Q. Without the wait,
    #: OK could be judged on a row that queued arrows were about to leave.
    SETTLE_TIMEOUT_S = 6.0
    SETTLE_POLL_S = 0.05
    #: Buttons gated below --level unsafe (POWER is refused outright). All
    #: four wait for a settled focus: SAVE for the mode, the others for the row.
    GATED = ("SAVE", "OK", "LEFT", "RIGHT")

    def press(self, buttons: List[str]) -> str:
        """POWER is refused at every level. Below `unsafe`:

        - In the device menu OK, LEFT and RIGHT are refused only where they
          would fire a row the firmware marks dangerous (GET_FOCUS
          ROW_DANGER: Startup on boot rewrites an MCU flash sector, Firmware
          update reboots, Reset settings erases the saved settings): OK on a
          marked confirm or action row (armed or not), LEFT/RIGHT/OK on a
          marked value row. The focus is read right before each such key and
          only once the scope reports `settled` (every earlier key handled),
          so `DOWN OK` is judged on the row DOWN lands on.
        - SAVE is refused unless the scope is in meter or siggen mode (the
          debug overlay; the popup "SAVE: scope only"): anywhere else it
          writes a SCRNnnnn.BMP into the stock W25Q FAT volume (FAT1/FAT2
          sector 1 and root sector 0 are erased and rewritten), the effect
          `screen save` is never sent over MCP for.
        - Firmware without GET_FOCUS gets the older gate: OK, LEFT and RIGHT
          are refused while STATUS reports mode 3 (older Settings menus
          rewrote flash on LEFT/RIGHT and ran the FPGA sweep on OK).

        A sequence is cut at the refused key, naming what already acted. At
        `unsafe` nothing but POWER is filtered."""
        ids = [proto.button_id(b) for b in buttons]      # validate all before pressing any
        if proto.BUTTONS["POWER"] in ids:
            raise Refused("POWER is refused at every --level: it can switch the scope off and "
                          "end the session. If it is really needed, ask the human at the bench.")

        def run(dev: Device) -> str:
            done = []
            for i, b in enumerate(buttons):
                key = b.upper()
                already = ("pressed " + " ".join(done) + "; ") if done else ""
                if self.level != "unsafe" and key in self.GATED:
                    try:
                        why = self._gate(dev, key)
                    except Exception as e:      # the state could not be read: fail closed
                        rest = " ".join(x.upper() for x in buttons[i + 1:]) or "-"
                        raise DeviceError(f"{already or 'nothing pressed before; '}{key} NOT "
                                          f"pressed: could not read the scope's state before it "
                                          f"({e}); remaining not sent: {rest}") from None
                    if why:
                        raise Refused(already + why)
                try:
                    dev.press(b)
                except Exception as e:
                    # Say exactly what already acted, so a retry does not press it twice.
                    # Only a NAK proves this button did not act; a lost reply or a
                    # port lost after the write means it may well have.
                    already = already or "nothing pressed before; "
                    if isinstance(e, Nak) and e.cmd == proto.CMD_BUTTON:   # the press's own refusal
                        this = f"{key} NOT pressed ({e})"
                    else:
                        this = (f"{key} MAY OR MAY NOT have been pressed ({e}) - "
                                "take a screenshot before retrying")
                    rest = " ".join(x.upper() for x in buttons[len(done) + 1:]) or "-"
                    raise DeviceError(f"{already}{this}; remaining not sent: {rest}") from None
                done.append(key)
            return "pressed " + " ".join(done)
        return self._call(run)

    def _settled_focus(self, dev: Device) -> Optional["proto.Focus"]:
        """GET_FOCUS once the scope has handled every earlier key; None when
        the firmware has no GET_FOCUS. Raises _Unsettled after the timeout."""
        f = dev.focus()
        # Counted in polls, not by summing floats: 120 x 0.05 s sums to
        # 5.9999..., which would buy one poll more than the timeout.
        polls = round(self.SETTLE_TIMEOUT_S / self.SETTLE_POLL_S)
        while f is not None and not f.settled:
            if polls <= 0:
                raise _Unsettled()
            self._sleep(self.SETTLE_POLL_S)
            polls -= 1
            f = dev.focus()
            if f is None:
                raise DeviceError("GET_FOCUS stopped answering between two reads")
        return f

    def _gate(self, dev: Device, key: str) -> Optional[str]:
        """Why `key` must not be pressed now (below unsafe), or None."""
        try:
            f = self._settled_focus(dev)
        except _Unsettled:
            return (f"{key} refused: after {self.SETTLE_TIMEOUT_S:.0f} s the scope was still "
                    "handling the keys pressed before it (one can hold it for seconds: a meter "
                    "function change takes ~1.4 s and up to ~4.7 s, a trigger-level write or a "
                    "settings commit less), so what it would act on is not known yet. "
                    f"{key} and anything after it were not sent; take a screenshot and try again.")
        if key == "SAVE":
            mode = f.mode_name if f is not None else dev.status().mode_name
            if mode in self.SAVE_HARMLESS_MODES:
                return None
            return (f"SAVE refused at --level {self.level}: the scope is in "
                    f"{mode} mode, where SAVE writes a SCRNnnnn.BMP file into the "
                    "stock firmware's W25Q FAT volume (it erases and rewrites FAT and "
                    "root-directory sectors) - the effect `screen save` is never sent "
                    "over MCP for. In meter mode SAVE only toggles the debug overlay, "
                    "in siggen mode it only says \"SAVE: scope only\"; both are allowed. "
                    "Use scope_screenshot to see the screen; start the server with "
                    "--level unsafe to save files.")
        if f is None:                           # firmware without GET_FOCUS
            return self._old_menu_refusal(dev, key)
        return menu_refusal(f, key, self.level)

    def _old_menu_refusal(self, dev: Device, key: str) -> Optional[str]:
        """The gate for firmware without GET_FOCUS: it cannot say which row is
        selected, nor which menu it has (older images' Settings menu rewrote
        flash on LEFT/RIGHT), so OK/LEFT/RIGHT are refused anywhere in it."""
        if dev.status().mode_name != "settings":
            return None
        return (f"{key} refused at --level {self.level}: the scope is in its menu (STATUS "
                "mode 3) and this firmware does not report which row is selected (no "
                "GET_FOCUS), so a key that acts on a row is refused anywhere in it: OK "
                "confirms rows that rewrite the MCU's boot-mode flash sector (Startup on "
                "boot) or reboot the scope (Firmware update, \"Reboot\" in guest builds), "
                "and on older images LEFT/RIGHT rewrote that sector too. MENU/UP/DOWN still "
                "work; MENU at the top closes the menu. To change mode: at --level bench use "
                "scope_shell \"mode scope\" or \"mode meter\"; at readonly ask the human; "
                "--level unsafe allows MENU, LEFT/RIGHT on the Mode row, MENU. Firmware with "
                "GET_FOCUS refuses only the rows it marks dangerous.")

    def shell(self, command: str) -> str:
        why = shell_refusal(command, self.level)
        if why:
            raise Refused(why)
        cmd = " ".join(command.split())     # exactly the line shell_refusal() checked
        return self._call(lambda dev: dev.shell(cmd, timeout=5.0))

    def screenshot_png(self, scale: int = 2) -> bytes:
        if not 1 <= scale <= 4:
            raise RuntimeError("scale must be 1..4")
        s = self._call(lambda dev: dev.screenshot())
        self.last_screenshot_torn = s.torn
        return png_bytes(s.w, s.h, s.indexed4, scale, s.palette)


def shell_tool_description(level: str) -> str:
    """scope_shell's description: what this server's level lets the agent run."""
    never = ", ".join(NEVER_SHELL)
    head = "Run one debug-shell command and return its text output. "
    if level == "readonly":
        body = (f"This server runs at --level readonly (the default): only "
                f"{', '.join(READ_ONLY_SHELL)} are allowed. ")
    elif level == "bench":
        body = (f"This server runs at --level bench: the read-only commands "
                f"({', '.join(READ_ONLY_SHELL)}) plus these bench commands and their "
                f"arguments: {', '.join(BENCH_SHELL)}. Argument limits at bench: "
                + "; ".join(f"{n} takes {r[1]}" for n, r in BENCH_ARG_RULES.items())
                + ". They change scope/acquisition settings or read; anything else "
                "needs --level unsafe. ")
    else:
        body = ("This server runs at --level unsafe: every shell command except the list "
                "below. Raw commands can desynchronise the FPGA or the acquisition; "
                "a human should be watching. ")
    return (head + body
            + "Levels (readonly < bench < unsafe) are chosen by whoever starts the server. "
            + f"scope_shell never sends these at any level ({NEVER_SHELL_WHAT}): {never}. "
            + "This list covers the shell only; for front-panel presses see scope_press.")


def build_server(session: ScopeSession):
    # The SDK resolves tool annotations in this module's namespace (this file
    # uses `from __future__ import annotations`), so Image must be global.
    global Image
    try:                                    # mcp >= 2: FastMCP was renamed MCPServer
        from mcp.server.mcpserver import Image, MCPServer as Server
    except ImportError:                     # mcp 1.x
        from mcp.server.fastmcp import FastMCP as Server, Image
    from mcp.types import ToolAnnotations
    try:                                    # mcp >= 2: only a ToolError's message reaches
        from mcp.server.mcpserver.exceptions import ToolError   # the model; any other
    except ImportError:                     # exception is reported as a bare
        ToolError = RuntimeError            # "Error executing tool <name>"

    read_only = ToolAnnotations(readOnlyHint=True, openWorldHint=False)
    mcp = Server("openscope")

    def expected(fn):
        """Device refusals (not in meter mode, queue full, no device), safety
        refusals (level, deny-list, POWER) and bad arguments (an unknown
        button name) are outcomes the agent must read and act on, not
        server faults."""
        def run(*a, **kw):
            try:
                return fn(*a, **kw)
            except (RuntimeError, ValueError) as e:
                raise ToolError(str(e)) from None
        return run

    @mcp.tool(annotations=read_only)
    def scope_info() -> dict:
        """Status of the OpenScope 2C53T: firmware build, current mode (scope/meter/
        siggen/settings - "settings" means the device menu or one of its tool screens is
        open over another mode), battery, whether real capture data exists yet, USB
        health, and "menu": while the menu is open, its selected page and row, the row's
        kind (submenu/value/action/confirm/info), whether the firmware marks it dangerous
        (flash write, reboot, erase), whether a confirm row is armed, why a greyed row is
        greyed, the mode it closes into, and ok_allowed / left_right_allowed (whether
        scope_press would accept those keys there at this server's level)."""
        return expected(lambda: session.info())()

    @mcp.tool(annotations=read_only)
    def scope_meter() -> dict:
        """Current multimeter reading (the scope must be in meter mode; the release
        coldtrace build measures DC volts). update_count increases ~4 times a second;
        call again to see whether the value moved. NOT_READY means no reading yet;
        UNSUPPORTED_IN_MODE means the scope is not in meter mode. MENU no longer cycles
        modes: the mode is the first row of the device menu. To switch: scope_press MENU,
        then RIGHT/LEFT until the Mode row reads Meter, then MENU (closing the menu applies
        it). On firmware that does not report the menu focus (scope_info "menu" says
        so) LEFT/RIGHT are refused in the menu below --level unsafe: there use scope_shell
        "mode meter" at --level bench, or ask the human."""
        return expected(lambda: session.meter())()

    @mcp.tool(annotations=read_only)
    def scope_waveform(channels: Optional[List[int]] = None) -> dict:
        """One captured waveform per channel ([1], [2] or [1, 2]; default [1]), both from
        the same capture (same frame_id). Each channel: header (sample rate and volts/div
        only where bench-measured, else null with the reason), a summary (min/max/mean
        counts, approximate Vpp, period and frequency estimate - computed after the
        record-head defect), and the 1024 raw ADC-count samples. Call again: a new
        frame_id means a new capture. NO_CAPTURE_DATA means the scope has no real capture
        (it never sends its demo trace); UNSUPPORTED_IN_MODE means it is not in scope mode -
        if scope_info says "settings", the device menu is open: MENU closes it (a press per
        level) and returns to the mode it was opened from."""
        return expected(lambda: session.waveform(channels))()

    @mcp.tool(annotations=ToolAnnotations(readOnlyHint=False, destructiveHint=False,
                                          idempotentHint=False, openWorldHint=False))
    def scope_press(buttons: List[str]) -> str:
        """Press front-panel buttons in order, like a person would. Names: CH1 CH2 MOVE
        SELECT TRIGGER PRM AUTO SAVE MENU UP DOWN LEFT RIGHT OK. POWER is refused at
        every server level (it can switch the scope off and end the session).
        The device menu is STATUS mode 3 ("settings"): MENU opens it from any mode (in
        the scope it first hands back arrows that TRIGGER or MOVE borrowed), and in the
        scope CH1/CH2 pressed twice, SELECT and PRM open it at a submenu. In it UP/DOWN
        select, LEFT/RIGHT change a value row in place (RIGHT also opens a submenu), OK
        opens a submenu, steps a value or runs a tool, a confirm row fires only on OK, OK
        (any other key cancels), MENU goes back and at the top closes the menu. Change mode
        with MENU, LEFT/RIGHT on the Mode row, MENU. Below --level unsafe the menu works
        except for the rows the firmware marks dangerous - today "Startup on boot" erases
        and rewrites an MCU flash sector, "Firmware update" reboots the scope (ending the
        session; guest builds label it "Reboot"), "Reset settings" erases the saved
        settings: OK is refused on them (armed or not), and LEFT/RIGHT too on a marked
        value row. scope_info's "menu" shows the selected row, whether it is dangerous and
        whether OK and LEFT/RIGHT are allowed there. Each key is judged on the row the
        scope has really reached: the server waits until the scope has handled the keys
        before it. A person pressing the panel between that check and the press can still
        move the selection. On firmware that does not report the menu focus, OK, LEFT and
        RIGHT are refused anywhere in the menu below unsafe (older images' Settings menu
        rewrote that flash sector on LEFT/RIGHT and ran an hour-long "FPGA SPI Scanner" on
        OK); there change mode with scope_shell "mode scope" / "mode meter" at --level
        bench, or ask the human. Also below unsafe, SAVE is refused unless the scope is in
        meter or siggen mode (STATUS mode 1, where it only toggles the debug overlay, or 2,
        where it only shows "SAVE: scope only"): in scope mode
        it writes a SCRNnnnn.BMP file into the stock firmware's W25Q FAT volume - use
        scope_screenshot to see the screen instead. At unsafe nothing but POWER is
        filtered: do not fire those rows unless the human asked for it.
        Take a screenshot afterwards to see the effect."""
        return expected(lambda: session.press(buttons))()

    @mcp.tool(annotations=read_only)
    def scope_screenshot(scale: int = 2) -> Image:
        """The scope's screen (320x240, transport CRC-checked, 16-colour palette so
        colours are approximate). scale 1..4 enlarges it. On a live trace the frame
        can be slightly torn (the trace moved during the ~1 s transfer)."""
        return Image(data=expected(session.screenshot_png)(scale), format="png")

    @mcp.tool(description=shell_tool_description(session.level),
              annotations=ToolAnnotations(readOnlyHint=session.level == "readonly",
                                          destructiveHint=session.level == "unsafe",
                                          idempotentHint=False, openWorldHint=False))
    def scope_shell(command: str) -> str:
        return expected(lambda: session.shell(command))()

    return mcp


def parse_args(argv=None) -> argparse.Namespace:
    """Arguments with `level` resolved. Warnings go to stderr: stdout is the
    MCP JSON-RPC stream."""
    ap = argparse.ArgumentParser(prog="openscope-mcp")
    ap.add_argument("--port")
    ap.add_argument("--level", choices=SHELL_LEVELS, default=None,
                    help="what scope_shell may run: readonly (default; status-type reads), "
                         "bench (+ scope/acquisition settings and measurement reads), "
                         "unsafe (whole shell, human watching). scope_shell never sends "
                         f"{NEVER_SHELL_WHAT} at any level, and scope_press refuses POWER; "
                         "below unsafe it also refuses SAVE outside meter/siggen mode (a W25Q "
                         "file write) and, in the device menu, the keys that would fire a "
                         "row the firmware marks dangerous (Startup on boot flash write, "
                         "Firmware update reboot, Reset settings); firmware without "
                         "GET_FOCUS gets OK/LEFT/RIGHT refused anywhere in the menu.")
    ap.add_argument("--allow-raw-shell", action="store_true",
                    help="deprecated alias for --level unsafe")
    a = ap.parse_args(argv)
    if a.allow_raw_shell:
        if a.level not in (None, "unsafe"):
            ap.error(f"--allow-raw-shell means --level unsafe; it conflicts with --level {a.level}")
        sys.stderr.write("openscope-mcp: --allow-raw-shell is deprecated, use --level unsafe. "
                         "It no longer lifts the POWER refusal, and scope_shell still "
                         "never sends the deny-listed commands (fwapply, flash writes, "
                         "reboot, gpio set, ...).\n")
        a.level = "unsafe"
    if a.level is None:
        a.level = "readonly"
    return a


def main(argv=None) -> int:
    a = parse_args(argv)
    build_server(ScopeSession(a.port, a.level)).run()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
