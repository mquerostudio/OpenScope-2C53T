# openscope — host tool for the OpenScope 2C53T remote protocol

Implements the host side of [`docs/design/remote_protocol.md`](../../docs/design/remote_protocol.md) (issue #10).
Core needs only `pyserial`; screenshots need no extra packages either.

```bash
cd tools/openscope_host
python3 -m openscope ports              # which port it would use (USB 2e3c:5740)
python3 -m openscope info               # firmware, protocol, mode, menu row, battery, USB health
python3 -m openscope press MENU OK      # inject button presses
python3 -m openscope meter --count 0 --log m.csv   # log the multimeter (~4 Hz) until Ctrl-C
python3 -m openscope scope --frames 10 --channels 1,2 --out cap.csv   # captures (raw counts); .npz needs numpy
python3 -m openscope shell usbstat      # run one ASCII debug-shell command
python3 -m openscope screenshot s.png   # device framebuffer, CRC-checked
```

Exit codes: 0 ok, 1 no device (one-line message, no traceback), 2 device refused or error.

Waveforms are raw unsigned ADC counts. A frame carries the bench-measured sample rate and
volts/div of its timebase code and range (bench unit #1, 0 where none was measured) and flags
saying how far to trust them; there is no per-unit calibration and no measured zero point, so
counts give amplitudes (Vpp), not absolute volts. `NO_CAPTURE_DATA` means the scope has no real
capture — it never sends its demo trace. `scope --frames N` counts only new captures (new
`frame_id`) and gives up, keeping what it got, when acquisition is stopped or held.

## Layers
| module | job |
|---|---|
| `proto.py` | framing, incremental `Decoder` (resyncs on garbage, never accepts a truncated frame), STATUS / METER / WAVEFORM / FOCUS codecs, waveform summary |
| `link.py` | port discovery by VID:PID, reopen after the port vanishes |
| `device.py` | one method per request; stateless; one retry after a replug (e.g. the firmware's CDC self-heal, #39) |
| `cli.py` | the `openscope` command |

## Tests (no hardware)
```bash
python3 tests/test_proto.py        # framing + rejection paths + a mutation
python3 tests/test_end_to_end.py   # host tool vs the REAL firmware esp_comm.c (compiled into a shim, via ctypes)
python3 tests/test_mcp_server.py   # MCP levels and press gate, with mutants of the gate that must be caught
python3 tests/test_gate_premises.py  # the firmware facts the press gate stands on (menu.c compiled, menu_tree.c, input_handler.c)
```
The end-to-end suite checks the §6 acceptance criteria against the firmware's own parser and encoder: `info` shows the live mode and battery and follows a mode change, "no device" is a clean exit 1, button presses reach the injector, a full input queue is a NAK and not a false success, the ASCII shell keeps working next to the protocol, and an abandoned frame does not poison the next request.

## MCP server (LLM agents)
`openscope/mcp_server.py` exposes `scope_info`, `scope_meter`, `scope_waveform`, `scope_press`, `scope_screenshot` and `scope_shell` over MCP (stdio). It needs the `mcp` SDK (Python >= 3.10):

```bash
claude mcp add openscope -- uv run --no-project --python 3.12 --with mcp --with pyserial \
    --directory "$PWD" python -m openscope.mcp_server
```

The debug shell can erase flash (`fwapply`, `flash wtest`) or desynchronise the FPGA, so whoever starts the server picks how much of it `scope_shell` may reach with `--level` (append it to the command above). The lists live in `openscope/device.py`:

| `--level` | `scope_shell` accepts | use |
|---|---|---|
| `readonly` (default) | `READ_ONLY_SHELL`, exact: `version` `status` `uptime` `usbstat` `fwstat` `fwcrumb` `help` | any agent session |
| `bench` | readonly + `BENCH_SHELL`: scope/acquisition setters and reads the experiment scripts use (`fpga scope timebase\|range\|center\|vdiv\|trigmode\|level\|…`, `trig`, `trig2`, `mode`, the EXP acquisition knobs, `fpga scope measure\|freq`, `spi3 read\|frame`, `gpio read\|scan`, meter/cal/flash reads; `spi3 opread` only with the channel-read opcodes `04`/`05`, since others write FPGA registers or hit the config port) | experiments, someone nearby |
| `unsafe` | every shell command except the deny-list | bench work with a human watching |

`scope_shell` never sends these at any level (`NEVER_SHELL`; the rule is flash writes, boot changes, resets, writes to caller-chosen addresses or pins, FPGA run-pin pulses and SPI3 pin takeover, while fixed frontend pin patterns such as `meter mux-arms` stay at unsafe): `fwload` `fwapply` `fwswap` `fwcrumb clear` `cal backup` `cal restore` `flash wtest` `screen save` `screen rm` `screen journal` `mem write` `mode startup` `reboot` `gpio set` `gpio mode` `bench restore` `spi3 armtest` `fpga dbgclk` `fpga dbgarm` `fpga reinit` (its `<a-e><pin>` option pulses any pin LOW, `c9` = PC9 power hold) `fpga busrelease` `fpga busreacquire` `fpga configbb` `spi3 edgecap`, plus the reserved names `flash erase` `flash write` `iap` `dfu` `reset`; lines with control or non-ASCII characters (the firmware's line editor would rewrite them after the check) or over 127 characters. `scope_press` refuses the POWER button at every level. Run those yourself with `python3 -m openscope shell …` / `press`. Every refusal reaches the agent as a tool error that says why and which level, if any, would allow it. `--allow-raw-shell` still works as a deprecated alias for `--level unsafe` (it warns on stderr and no longer lifts POWER).

The levels gate the shell; the front panel gets one gate of its own. `scope_press` is available at every level, readonly included, and refuses POWER at every level. Below `unsafe` it refuses only what writes or ends the session, as a person would be asked to confirm it:

| key | refused below `unsafe` when | why |
|---|---|---|
| OK | the device menu's selected row is marked **dangerous** by the firmware and is a confirm, action or value row (armed or not) | today the marked rows are the three confirm rows of Menu > System: **Startup on boot** erases and rewrites an MCU flash sector (the effect `mode startup` is denied for; greyed in warm-handoff/guest builds), **Firmware update** (**Reboot** in guest builds) reboots the scope (the effect `reboot`/`dfu` are denied for), **Reset settings** erases the saved settings. The menu itself runs them only on OK, OK |
| LEFT, RIGHT | the selected row is a marked **value** row | a value row whose change writes flash, reboots or erases (none in today's tree; the mark is ready for one, `ENUMD` in `menu_tree.c`). On a marked confirm or action row LEFT/RIGHT do nothing and pass |
| SAVE | the scope is not in meter or siggen mode | in scope mode it writes `SCRNnnnn.BMP` into the stock firmware's W25Q FAT volume `2:` (FAT1/FAT2 sector 1 and root sector 0 erased and rewritten), the effect `screen save` is denied for; in meter mode it only toggles the debug overlay, in siggen mode it only shows "SAVE: scope only" |
| POWER | always, at every level | it can switch the scope off |

Everything else works, in the menu too: UP/DOWN select, LEFT/RIGHT change a value (RIGHT also opens a submenu), OK opens a submenu, steps a value, opens a tool or About, MENU goes back and at the top closes the menu. So an agent changes mode the way a person does — `MENU`, `LEFT`/`RIGHT` on the Mode row, `MENU` — at any level. The danger mark is a flag on the row's own definition in `firmware/src/ui/menu_tree.c` (`MENU_F_DANGER`, via `CONFD(...)` / `ENUMD(...)`), so a new row declares itself where it is written; the host has no table of rows. The server reads the selected row, its kind and its mark from the protocol's `GET_FOCUS` (`docs/design/remote_protocol.md` §3.8), right before each OK, LEFT, RIGHT (and SAVE), and only once the scope reports **settled**: a press is acknowledged when it is queued, and one key can keep the scope busy for seconds (a meter function change or MENU into the meter: ~1.4 s, up to ~4.7 s on a meter SoC wake timeout; a trigger-level write, a settings commit), so `DOWN DOWN OK` is judged on the row the DOWNs really reach. It waits up to 6 s for that, then refuses. A refusal names the row, what its second OK would do, and what already acted; a sequence is cut at the refused key. `scope_info` reports the same `menu` (page, row, kind, `dangerous`, armed, greyed reason, the mode it closes into, `ok_allowed`, `left_right_allowed`). The check and the press are two requests: a person pressing the panel in between can still move the selection.

Firmware without `GET_FOCUS` (images before UX piece 23, 2026-10-05) gets the older, coarser gate: OK, LEFT and RIGHT are refused whenever STATUS reports mode 3, because the host cannot see the row, and older images' Settings menu rewrote the boot sector on LEFT/RIGHT on **Startup on Boot** and started a sweep of over an hour on OK on **FPGA SPI Scanner**. There, below `unsafe`, the mode cannot be changed from the panel: at `bench` use `scope_shell "mode scope"` / `"mode meter"`, at `readonly` ask the human. At `unsafe` nothing but POWER is filtered; the tool description tells the agent so.

What the gate assumes about the firmware is tested against the firmware source (`tests/test_gate_premises.py`): the navigator runs a confirm row only on OK, OK and never acts on LEFT/RIGHT (`menu.c`, compiled); every row whose action or value change writes flash, reboots, powers off or erases settings carries the danger mark, the design's warning-sign rows are also confirm rows, and no tool-screen key does any of that (`menu_tree.c`); the menu takes every key but POWER while it is up, and SAVE in meter mode writes nothing (`input_handler.c`); SAVE in siggen mode is refused by the generator's own key map (`siggen_form.c` `siggen_key_plan`), which `input_handler.c` runs before the general switch. A firmware change that breaks one of these turns that suite red instead of silently opening the gate.
