# Merge of upstream `9170a50` into the UX phase 1 branch (2026-10-05)

Branch `ux/phase-1-merge2`, from `ux/phase-1-merge` (`f104bbe`), merged with
`git merge origin/main` (not rebased). Local only. Upstream added waveform mask
pass/fail (EXP-69), four control fixes (EXP-70: coupling relay, probe factor,
20M n/a, SAVE/PC12), `btn` injection and a bench regression runner. Those
changes are bench-validated on unit #1. This branch's equivalents were
host-tested only, so where the two overlap, upstream wins.

| Area | Resolution | Where |
|---|---|---|
| Coupling | Upstream `fpga_apply_coupling()` is the single writer. Our frontend leaf's driver, software GND, 20M word and shell writers are removed. The menu row drives the relay | `frontend.md`, `menu_tree.c` |
| 20M limit | Greyed, "No hardware path known (EXP-70)", value `n/a` | `menu_tree.c` |
| Probe | Upstream's scope_cal source is the one application point. main.c registers `scope_probe_state_factor()`. The explicit-probe helpers are BNC-based. `test_scope_probe` pins "x10 exactly once" end to end | `scope-logic.md`, `scope_probe.h` |
| SAVE | Our screenshot writer, reached from every scope view. It used to be unreachable from the time view, a pre-existing bug. Upstream's `FPGA_BENCH_SAVE_PC12` (bench images only) toggles PC12 instead | `input_handler.c` `scope_save_key()` |
| fw_loader | Both install trails: upstream's always-on record in BPR DT1..DT5, our optional `FWL_INSTALL_CRUMBS` in DT11..DT16 | `fw_loader.c` |
| Experiments | Upstream owns EXP-69/70. Our unrun 2026-10-02 EXP-69 protocol is withdrawn | `frontend.md` |

## Mask pass/fail in the UX key map (scope time view)

| Key | Does |
|---|---|
| AUTO | Teach a mask when there is none, cancel a teach in progress, clear a finished mask. **For now**: the UX binding later gives AUTO to autoset and moves mask teaching into the menu |
| MOVE | Cursors Time → Volts → Both → **Mask** (only while a mask exists) → back to V/div. `scope_focus_step(…, mask_exists)`, `SCOPE_FOCUS_MASK` |
| UP/DN in Mask focus | Vertical tolerance ±2 counts. The popup shows the tolerance the mask acknowledged, or NOT SET |
| L/R in Mask focus | Horizontal tolerance ±1 sample |
| SEL in Mask focus | Toggle stop-on-fail (SEL otherwise opens Measurements) |
| OK | While a failed record is held: resume testing, in every view. Otherwise as before |
| MENU / TRIGGER / CH | Leave Mask focus like any borrowed focus |

The hint strip has two new sentences, `UP/DN:Tol V  L/R:Tol H  SEL:Stop on fail  MENU:Done`
and `MASK FAIL held  OK:Resume  AUTO:Clear mask` (the hold wins over any focus).
A mask cleared from the shell drops a Mask focus on the next key. The shell keeps
`btn` and `mask` (MCP levels: `mask` bench, `btn` unsafe-only).

## Budget (`make guest-coldtrace-crumbs`, text / data / bss)

- f104bbe: 657500 / 8 / 226144
- this branch: 665332 / 8 / 226212 (+7832 text, +68 bss: upstream's mask state)
- `make guest-coldtrace`: upstream main 631232 / 8 / 227900, this branch 664148 / 8 / 227748
  (upstream has no `-crumbs` target)

## Verified

Verified on the host only. No hardware has run any of it.

- `scripts/run_tests.py -v`: 22/22 suites, 294 tests. The 6 skips are all "mcp SDK
  not installed (needs Python >= 3.10)".
- All 40 `make test-*` targets pass, including the new `test-mask-pf`.
- `guest-coldtrace-crumbs`, `guest-coldtrace` and `guest-warmtest` build with the
  warning set unchanged. The gate's builds (app, guest, emu, hwtest, bootloader)
  also pass.

## Open

- `scripts/coupling_bench.py` (upstream EXP-70) toggles coupling with `btn ch1` /
  `btn ch2`. In this key map those keys select the channel or open its submenu,
  so this firmware does not run the script as written. Before any regression on a
  unit, port it to the menu path (Channel > Coupling). Decision 1 also allows a
  separate bench command that calls the single writer.
- `scripts/mask_bench.py` leg H is ported to this key map (TRIGGER for position,
  MOVE x4 for Mask), but it has not been run.
- The base hint strip does not name AUTO (= mask key for now): the line is
  310/316 px. This goes away when the binding moves mask teaching into the menu.
- `docs/specs/scope/mask-pass-fail.md` (upstream) describes upstream's MOVE path.
  This note has the UX one.
- On builds whose PD12/PD13 are not GPIO outputs (plain `make`, `emu`), a
  persisted AC label survives the boot reconcile. That is upstream's behaviour.
- `fpga_apply_coupling()` is 0-based and `fpga_apply_vdiv()` is 1-based. `fpga.h`
  documents this; the two are worth unifying later.
