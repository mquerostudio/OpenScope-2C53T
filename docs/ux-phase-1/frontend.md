# UX phase 1, leaf `frontend`: coupling and 20M limit reach the hardware (piece 18, driver half)

Branch `ux/leaf-frontend`, based on `integration/2026-10-01` (`79fc800`).
This leaf adds the driver API, a boot restore, shell commands and a bench
protocol. It does **not** touch the menu or key bindings: those files belong to
the binding work (`input_handler.c`, `scope_ui.c`, `status_bar.c`,
`settings_ui.c`, `main.c`, `scope_state.c`). `scope_state.h` is untouched too.

## What the hardware has (evidence)

| control | hardware path | tier | evidence |
|---|---|---|---|
| CH1 DC/AC | relay on **PD12**, HIGH = DC | MEASURED | stock menu GPIOD BSRR/BRR `0x0800C846..0x0800C922`, boot `0x0802E24E`; bench 2026-08-15, both states (`fpga.c`, "AC/DC COUPLING RELAYS") |
| CH2 DC/AC | relay on **PD13**, HIGH = DC | PROVISIONAL | stock `0x0800C924..0x0800C93E`, boot `0x0802E262`; never measured on a unit |
| GND | **none** | NONE (software) | stock coupling is two-state: boolean NOT at `0x0800C83C`, labels `"AC","DC"` only at `0x0804C7C4`; PC12/PA15 are path selects, not disconnects (`fpga.c` relay table comment) |
| 20M limit | **none recovered** | NONE | stock row "20M Limit:" = `ms[8]/ms[9]`, toggled at `0x0800C826`, no GPIO/SPI3/USART write; the "config_bitfield_a bit 3/7" is the AT32 timer input-capture setup at `0x08040734`; SPI3 opcodes 01..09 carry nothing like it |

Full disassembly notes: `reverse_engineering/analysis_v120/stock_channel_menu_coupling_bw_2026-10-02.md`.
Older docs that said otherwise now carry a "CORRECTED 2026-10-02" note
(`FPGA_PROTOCOL_COMPLETE.md` §9, `SCOPE_CMD_PARAMETERS.md`, `HARDWARE_PINOUT.md`,
`CALIBRATION.md`, `analysis_v120/FPGA_TASK_ANALYSIS.md`).

## API (all channel arguments 1-based)

`firmware/src/drivers/fpga.h` (implemented in `fpga.c` after `fpga_apply_vdiv`):

| call | does | returns |
|---|---|---|
| `fpga_apply_coupling(ch, c)` | drives PD12/PD13 for DC/AC; GND holds DC and marks soft GND; records the value in force | `false` = **NOT SET**: bad argument, pin not a GP push-pull output in this build, or output latch did not read back |
| `fpga_coupling_in_force(ch)` | what the driver last applied | `COUPLING_COUNT` = never applied |
| `fpga_coupling_soft_gnd(ch)` | true when GND is in force | the binding's cue to draw the zero line and suppress measurements |
| `fpga_coupling_tier(ch)` | evidence tier of what is in force | `SCOPE_FE_TIER_{MEASURED,PROVISIONAL,NONE}` (NONE if never applied or GND) |
| `fpga_apply_bw_limit(ch, on)` | records the request; sends the legacy `0x1E` word unobeyed **only if USART2 is up** | `FPGA_BW_NOT_SENT` / `FPGA_BW_SENT_UNVERIFIED` / `FPGA_BW_REFUSED` |
| `fpga_bw_limit_requested(ch)`, `fpga_bw_limit_last_result(ch)` | what was asked / what happened | |
| `fpga_reconcile_coupling_after_arm()` | applies scope_state's coupling, adopts its 20M request (not transmitted) | called by fpga.c itself; the binding does not need it |

`firmware/src/drivers/scope_frontend_map.h` (pure, host-tested):
`scope_fe_bw_limit_tier()` (= NONE), `scope_fe_coupling_tier(ch, c)`,
`scope_fe_tier_tag(t)` → `""` / `"~"` / `"no hw"`.

## Intended call sites for the binding

1. **Channel short menu, "Coupling" row** (UX doc §2: second press on CH1/CH2),
   and today's equivalents `input_handler.c` `osc_settings_adjust()` cases 0/3
   (:65-:76), the OK path cases 0/3 (:147/:150) and `BTN_CH1`/`BTN_CH2` (:267-:290):
   ```c
   coupling_t next = (coupling_t)((ch_state->coupling + COUPLING_COUNT + dir) % COUPLING_COUNT);
   if (fpga_apply_coupling(ch, next)) {
       ch_state->coupling = next;          /* same split as fpga_apply_vdiv */
       /* popup: "CH1 AC", "CH2 ~AC" (provisional tilde), "CH1 GND sw" */
   } else {
       /* popup: "CH1 AC NOT SET" -- state unchanged */
   }
   ```
   Replace the bare `scope_cycle_coupling()` / `ss->chX.coupling = ...` mutations:
   they move the label and nothing else (the decorative-control bug, EXP-17 shape).
2. **"20M" row** (`osc_settings_adjust()` cases 2/5 :71/:80, OK path :149/:152):
   ```c
   bool on = !ch_state->bw_limit;
   (void)fpga_apply_bw_limit(ch, on);      /* records; may send the legacy word */
   ch_state->bw_limit = on;
   /* value label: "ON no hw" / "OFF" -- tier NONE, use scope_fe_tier_tag(scope_fe_bw_limit_tier()) */
   ```
   `settings_ui.c` :171/:179 should show the tag next to ON. Do not label it as
   filtering anything: nothing is known to filter.
3. **Trace renderer** (`scope_ui.c` `draw_scope_live_frame()` :2128 and
   `draw_demo_waveform()` :1097): when `fpga_coupling_soft_gnd(ch)`, do not draw
   that channel's record; draw a flat line at its zero,
   `y = SCOPE_MID_Y - ss->chX.position` (the same y `draw_ground_markers()` uses, :204).
4. **Badges / measurements** (`scope_ui.c` record helper :315-:335 and
   `draw_measurement_badges()` :484, plus any status-bar values): for a soft-GND
   channel show `-` (or `GND`) for Vpp/Vrms/freq/duty. The record still carries
   the input — the relay is held at DC — so computing a badge would report a live
   signal on a channel the user grounded. The shell already does this
   (`fpga scope measure`, `usb_debug.c` :3595).
5. **Channel label in the info bar** (`status_bar.c` `draw_info_bar()` :86): coupling
   text plus `scope_fe_tier_tag(fpga_coupling_tier(ch))`, e.g. `DC`, `~AC` (CH2), `GND`.
6. **Boot**: nothing to add. `main.c` already calls
   `fpga_reconcile_frontend_after_arm()` after `settings_store_init()`
   (`main.c` :1061); it now ends with the coupling restore (`fpga.c` :4894).
   A persisted GND restores as soft GND.
7. `scope_state.c` `scope_cycle_coupling()` / `scope_toggle_bw_limit()` can stay as
   pure state helpers, but every caller that means "the user changed it" must go
   through the apply calls above.

## Conservative choices (ambiguities resolved here)

- **GND relay state = DC.** The boot default and the state with the most bench
  evidence; GND↔DC never clicks the relay. AC would block DC but would still pass
  the AC part, so it is not a ground either.
- **20M tier NONE, not PROVISIONAL.** The computed task said "send the documented
  bit, tier PROVISIONAL". The "documented bit" turned out to be a timer
  input-capture polarity bit (`0x08040734` = AT32 `tmr_input_channel_init`), and
  stock's own 20M row writes nothing recoverable. Calling that PROVISIONAL would
  claim hardware behaviour with no evidence. The legacy `0x1E` word is still sent
  when USART2 is up, so EXP-69 can test it; a positive result there is what would
  promote the tier.
- **20M at boot: recorded, not transmitted.** The reconcile runs pre-scheduler on
  every build; sending an unverified word would add boot USART traffic to builds
  that never carried it.
- **Apply refuses instead of taking the pin.** Only the scope-init family
  (`FPGA_WARM_HANDOFF_TEST`, which includes `guest-coldtrace-crumbs`) configures
  PD12/PD13 as outputs. On other builds PD12 may still be EXMC A17 (AF), where a
  write silently does nothing; the apply returns false ("NOT SET") rather than
  re-posture an analog front end nobody has benched in that build.
- **One historical build where the boot reconcile now moves a pin:** `guest-fidelity2`
  (`FPGA_FIDELITY_DRIVE_UNCOVERED`, `fpga.c` :5620-:5622) configures PD13 as a GP
  output driven LOW to mimic stock's pre-config posture. That makes CH2's apply
  succeed there, so `fpga_reconcile_frontend_after_arm()` now drives PD13 HIGH (DC)
  after the restore. It happens after config entry, in an Exp F/R bench image;
  left as is and noted. Likewise `fpga reinit strap_pd1213=…` takes both pins at
  runtime, after which the apply works on any build.
- **Legacy `0x1E` packing**: unchanged for DC/AC/20M; the software GND now packs
  as DC (it used to send code 2, a value stock's two-state coupling never had).
  This changes the wire only in non-coldtrace builds, only for GND.
- **Shell names** follow the existing family: `fpga scope coupling`,
  `fpga scope bwlimit` (not `scope coupling`).

## Shell (bench path before the binding lands)

```
fpga scope coupling                 # both channels: in force, PD12/13 cfg nibble, ODR, IDR, tier
fpga scope coupling 1 ac            # drive + readback; updates scope_state on success
fpga scope coupling 1 gnd           # relay held DC, soft GND flagged
fpga scope bwlimit                  # requests, last result, tier, current 0x1E cmd_hi
fpga scope bwlimit 1 on             # prints the word, USART2 CTRL1 UEN/TE, NOT SENT / SENT
fpga usart on                       # (existing) bring USART2 up so the word can leave the MCU
```

## MCP host levels

`tools/openscope_host`: `fpga scope coupling` is in `BENCH_SHELL` (same class as
`fpga scope range` / `vdiv`: a fixed relay pair, volatile); `fpga scope bwlimit`
is reviewed unsafe-only (it can put the legacy word on USART2, like `fpga usart`).

## Budget and tests

- `make guest-coldtrace-crumbs`: text 628724 (+2672), data 8 (+0), bss 226616 (+8)
  vs base 626052 / 8 / 226608. New RAM: 6 bytes of state (+2 alignment).
- `make test-scope-frontend-map` (new) and `scripts/test_scope_frontend_map.py`
  (12 source mutants, each must fail the suite; registered in `scripts/run_tests.py`).
- Full gate `python3 scripts/run_tests.py --strict`: 20/20 suites pass, 275 tests;
  6 skips, all `mcp SDK not installed (needs Python >= 3.10)` (this Mac's python3
  is 3.9 and no other interpreter has the SDK). Neighbouring Makefile targets
  pass: test-config-persist, test-scope-cal, -timebase, -measure, -cursor, -freq,
  test-fpga-meter-plan, test-meter, test-redraw-gate, test-fft-live,
  test-trig-edge, test-usb-evidence, test-fw-loader, test-remote-proto.
- Verified on host only: the pure mapping, packing, tiers, drivable-pin check and
  the build. Not verified anywhere yet: that the relay moves on unit #3 at runtime
  (PD12 was bench-confirmed on 2026-08-15 by driving the pin directly on that
  month's bench unit, not through this function, and never on unit #3), CH2/PD13 at all, and anything about the 20M limit. See
  `docs/experiments/2026-10-02-69-coupling-bwlimit-unit3.md`.
