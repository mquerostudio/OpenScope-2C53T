# Merge of upstream `9170a50` into the UX phase 1 branch (2026-10-05)

Branch `ux/phase-1-merge2`, from `ux/phase-1-merge` (`f104bbe`), merged with
`git merge origin/main` (not rebased). Local only. Upstream added waveform mask
pass/fail (EXP-69), four control fixes (EXP-70: coupling relay, probe factor,
20M n/a, SAVE/PC12), `btn` injection and a bench regression runner. Those
changes are bench-validated on unit #1. This branch's equivalents were
host-tested only, so where the two overlap, upstream wins.

| Area | Resolution | Where |
|---|---|---|
| Coupling | Upstream `fpga_apply_coupling()` is the single writer. Our frontend leaf's driver, software GND, 20M word and shell writers are removed. The menu row drives the relay through `coupling_row.c` (label moves only on a readback-verified landing, a refusal reads `DC  AC NOT SET`), and so do the factory-reset push (`system_ctl.c` `push_scope_hw`) and the bench-only `fpga scope coupling-set` | `frontend.md`, `coupling_row.c`, `menu_tree.c` |
| 20M limit | Greyed, "No hardware path known (EXP-70)", value `n/a` (`test-coupling-row` pins both) | `coupling_row.h`, `menu_tree.c` |
| Probe | Upstream's scope_cal source is the one application point. main.c registers `scope_probe_state_factor()`. The explicit-probe helpers are BNC-based. `test_scope_probe` pins "x10 exactly once" end to end | `scope-logic.md`, `scope_probe.h` |
| SAVE | Our screenshot writer, reached from every scope view. It used to be unreachable from the time view, a pre-existing bug. Upstream's `FPGA_BENCH_SAVE_PC12` (bench images only) toggles PC12 instead | `input_handler.c` `scope_save_key()` |
| fw_loader | Both install trails: upstream's always-on record in BPR DT1..DT5, our optional `FWL_INSTALL_CRUMBS` in DT11..DT16 | `fw_loader.c` |
| Experiments | Upstream owns EXP-69/70. Our unrun 2026-10-02 EXP-69 protocol is withdrawn | `frontend.md` |

## Mask pass/fail in the UX key map (scope time view)

| Key | Does |
|---|---|
| AUTO | **Autoset since binder A (2026-10-05)**; it no longer touches the mask. Teach, cancel and clear moved to Menu > Tools > Mask pass/fail (Status, Teach from trace, Clear, Tolerance V/H, Stop on fail). AUTO refuses while a failure is held ("AUTO: OK resumes first") or a teach runs |
| MOVE | Cursors Time → Volts → Both → **Mask** (only while a mask exists) → back to V/div. `scope_focus_step(…, mask_exists)`, `SCOPE_FOCUS_MASK` |
| UP/DN in Mask focus | Vertical tolerance ±2 counts per tap (held: up to ±10, `scope_keys.h`). The popup shows the tolerance the mask acknowledged, or NOT SET |
| L/R in Mask focus | Horizontal tolerance ±1 sample per tap (held: ±2) |
| SEL in Mask focus | Toggle stop-on-fail (SEL otherwise opens Measurements) |
| OK | While a failed record is held: resume testing, in every view. Otherwise as before |
| MENU / TRIGGER / CH | Leave Mask focus like any borrowed focus |

The hint strip has two new sentences, `UP/DN:Tol V  L/R:Tol H  SEL:Stop on fail  MENU:Done`
and `MASK FAIL held  OK:Resume  Clear:Menu>Tools>Mask` (the hold wins over any
focus; it read `AUTO:Clear mask` until AUTO became autoset).
In the spectrum, split, waterfall and X-Y views a held failure reads
`MASK FAIL held  OK:Resume` (no AUTO: there it drives the FFT engine), so OK no
longer stops being RUN/STOP silently. While Mask focus owns the arrows the mask
readout in badge row 2 is boxed, like the state-line item of the other owners.
A mask cleared from the shell drops a Mask focus on the next key; until then the
hint and the boxes read it as base (`scope_focus_effective()`).
Badge row 2 belongs to the cursor readouts while cursors are on
(`scope_row2_is_badges()`): the mask readout's own refresh no longer paints over
the cursors=Both dV readout, it waits for the repaint that turns cursors off.
After a shell `mask clear` the legend is repainted where the badge layout last
put it (Display > Measurements can move it). The shell keeps
`btn` and `mask` (MCP levels: `mask` bench, `btn` unsafe-only).

## Budget (`make guest-coldtrace-crumbs`, text / data / bss)

- f104bbe: 657500 / 8 / 226144
- this branch: 666304 / 8 / 226212 (+8804 text, +68 bss: upstream's mask state;
  the review fixes of 2026-10-05 cost +972 text, 0 bss)
- `make guest-coldtrace`: upstream main 631232 / 8 / 227900, this branch 665108 / 8 / 227748
  (upstream has no `-crumbs` target)

## Verified

Verified on the host only. No hardware has run any of it.

- `scripts/run_tests.py -v`: 22/22 suites, 294 tests. The 6 skips are all "mcp SDK
  not installed (needs Python >= 3.10)".
- All 41 `make test-*` targets pass, including the new `test-mask-pf` and
  `test-coupling-row` (Coupling/20M rows against a stub relay writer).
- `guest-coldtrace-crumbs`, `guest-coldtrace` and `guest-warmtest` build with the
  warning set unchanged. The gate's builds (app, guest, emu, hwtest, bootloader)
  also pass.

## Open

- `scripts/coupling_bench.py` (upstream EXP-70) drove coupling with `btn ch1` /
  `btn ch2` and the probe with `btn select`. In this key map CH selects the
  channel or opens its submenu, SELECT opens Measurements, and the menu then owns
  every key, so the script as upstream wrote it would walk into the menu. It now
  uses two bench-only shell commands, `fpga scope coupling-set <1|2> dc|ac|gnd`
  (the menu row's setter, `coupling_row_set()`, so `fpga_apply_coupling()` stays
  the one writer) and `fpga scope probe <1|2> 1|10` (the Probe row's field). Not
  run on hardware. It does not cover the menu key walk to those rows (host only:
  `test-menu`, `test-coupling-row`). `bench_regression.py` runs it unchanged.
- `scripts/mask_bench.py` leg H teaches and clears through Menu > Tools > Mask
  since binder A (`menu_mask_row()`), and one RIGHT moves the trigger column
  4 px (a tap; it was 16). Before that it was ported to this key map (TRIGGER for position,
  MOVE pressed until `mask status` reports move-focus `mask`, at most 6 times,
  since the number of presses depends on the cursor mode left set; the Mask-focus
  keys are pressed only once it is reached, else leg H fails without them). Not run.
- The base hint strip does not name AUTO (autoset since binder A): with
  `AUTO:Set` the line is 340 px of 316 even with single spaces, and AUTO does
  what is printed on it and answers with a popup. `test_hints` pins the width.
- Upstream text kept as-is (decision 6) that contradicts this tree. The PR that
  proposes the UX upstream must update these together:
  - `README.md` "Screenshot capture (BMP)" row (says nothing writes the FAT
    volume and SAVE says "not in this build") and the "SAVE does nothing" line:
    here SAVE writes a BMP to the W25Q FAT (decision 3).
  - `docs/button_manual.md` (CH1/CH2 cycle coupling, SELECT cycles the probe,
    and its MOVE / key tables): upstream's key map, not this one.
  - `docs/specs/scope/mask-pass-fail.md`, the "from the buttons" paragraph
    (MOVE -> Position -> Mask): the UX path is the table above.
- On builds whose PD12/PD13 are not GPIO outputs (plain `make`, `emu`), a
  persisted AC label survives the boot reconcile. That is upstream's behaviour.
  The menu row and the factory-reset push show such a refusal as NOT SET; after
  a reset that reads `DC  DC NOT SET` (asked = label), odd but honest.
- `fpga_apply_coupling()` is 0-based and `fpga_apply_vdiv()` is 1-based. `fpga.h`
  documents this; the two are worth unifying later.
