# UX phase 1, leaf `frontend` (piece 18): superseded by upstream EXP-70

Status since the merge of upstream `9170a50` into `ux/phase-1-merge2`
(2026-10-05): **this leaf's driver is gone.** Upstream solved the same problem
first and validated it on hardware, so its implementation is the one in the tree.

| What the leaf had | What the tree has now | Why |
|---|---|---|
| `fpga_apply_coupling(ch 1-based, c)` with an in-force record, `fpga_coupling_in_force()`, a verified-on-every-call view, `scope_frontend_map.{c,h}` (pure, host-tested) | Upstream `fpga_apply_coupling(ch 0-based, c)` in `fpga.c`: the single writer of PD12/PD13 after `fpga_init`, verified by readback; `fpga_reconcile_frontend_after_arm()` applies the restored coupling at boot | Upstream EXP-70 (`docs/experiments/2026-10-03-70-coupling-and-save-were-inert-or-wrong.md`): bench-validated on unit #1 with a signal source, both channels, isolation included. Ours was host-tested only |
| Software GND (relay held DC, flat line, measurements suppressed) | **Dropped.** GND is not offered; a restored GND boots as DC | Upstream's decision: no ground path for the input is known, so a GND label over a live input is the same lie as "AC" over a DC relay |
| `fpga_apply_bw_limit()` queuing the legacy `0x1E` word, `fpga scope bwlimit` with wire readback | **Dropped.** Menu > Channel > 20 MHz limit is greyed: "No hardware path known (EXP-70)", value `n/a` | Upstream: the 20M setting's only consumer was an unobeyed USART bit. This leaf's disassembly reached the same conclusion (`reverse_engineering/analysis_v120/stock_channel_menu_coupling_bw_2026-10-02.md`) |
| `FPGA_COUPLING_BOOT_RESTORE` (off until the binding) | Removed | Upstream restores at boot unconditionally, and every user path now goes through the single writer |
| Shell `fpga scope coupling [<1\|2> <dc\|ac\|gnd>]` | Upstream's read-only `fpga scope coupling` (label beside the PD12/PD13 pin mode and level, AGREE/DISAGREE). Change it with the buttons or `btn` | A second writer is a second place for label and relay to disagree |
| EXP-69 protocol `2026-10-02-69-coupling-bwlimit-unit3.md` (pre-registered, never run) | Deleted. EXP-69/70 belong to upstream | Claim A is covered by upstream EXP-70; B (software GND) and C (the `0x1E` 20M word) test code that no longer exists |

## How coupling reaches the relay in the UX key map

- **Menu > CH1/CH2 > Coupling** (`menu_tree.c`): DC/AC only. `apply_value()` calls
  `fpga_apply_coupling(ch0, v)`; the label changes only when it returns true,
  otherwise the row reads e.g. `DC  AC NOT SET`.
- The **CH1/CH2 keys** select the channel (second press opens its submenu); they do
  not cycle coupling as upstream's keys do. This is the UX proposal's key map.
- The state line does not print coupling: it is already 3 px short in the worst
  case (`status_bar.c`). Where coupling shows on the bar is left to the binding.

## What is still only on the host

Nothing of this leaf runs on the unit any more. The reverse-engineering notes
(`stock_channel_menu_coupling_bw_2026-10-02.md` and the "CORRECTED 2026-10-02"
notes in `FPGA_PROTOCOL_COMPLETE.md`, `SCOPE_CMD_PARAMETERS.md`,
`HARDWARE_PINOUT.md`, `CALIBRATION.md`, `analysis_v120/FPGA_TASK_ANALYSIS.md`) stay:
they are evidence, and they agree with upstream.
