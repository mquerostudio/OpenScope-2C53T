# UX phase 1, piece 19: signal generator (leaf `siggen`)

Branch `ux/leaf-siggen`, based on `integration/2026-10-01` (`79fc800`).
Image: `guest-coldtrace-crumbs`.

## 1. Result in one paragraph

The generator now really outputs in the shipped image, **on DAC2/PA5, not on
DAC1/PA4**. The task asked for DAC1 time-sharing by mode. That premise turned
out to be false for this hardware, and a DAC1 build would have shipped a
decorative OK key. The bench (unit #3, 2026-10-02, pre-registered,
[raw log](siggen-gen-output-probe-2026-10-02.log)) shows that the GEN connector
follows DAC2/PA5 and does not follow DAC1/PA4. So there is no time-sharing.
DAC1 (the CH1 offset) is never touched, the scope keeps running while the
generator is on, and **both CH1 and CH2 can watch the GEN output**. This
replaces the task's "CH1 cannot show it, CH2 can", which only held under the
DAC1 premise.

## 2. Why it was inert, exactly

- `664329d` (2026-08-12, "rework guest-warmtest…") put `siggen_enable()`
  (`signal_gen.c`) and `fpga_enter_siggen_mode()` (`fpga.c`) behind
  `FPGA_WARM_HANDOFF_TEST`. Every coldtrace image inherits that flag.
- Reason (a), stated in the commit and in the code: the old driver used
  DAC1/PA4, which is also the CH1 vertical-offset reference. Its stop path
  cleared D1EN, which left PA4 Hi-Z and killed capture for the rest of the
  boot. This was a specific pin conflict. It was **not** a measured wedge and
  **not** a DMA/timer or USB contention.
- Reason (b): `fpga_enter_siggen_mode()` sends USART2 frames and re-postures
  PC11/PC12/PE4-6. A USART-silent build must not do either.
- What dissolves them:
  - (a) disappears because the generator no longer uses DAC1.
  - (b) still holds. `fpga_enter_siggen_mode()` stays compiled out, and the
    DAC2 path needs none of it. Only its comment was corrected.

## 3. Evidence and tiers

| Claim | Tier | Source |
|---|---|---|
| GEN does not follow DAC1/PA4 | MEASURED | Probe log part A. `trig raw` 1448→2648: CH1 +84.85 counts (positive control), CH2 +0.07. The June negative fits this too: `analysis_v120/trig_dac_bench_2026-06-13.md:20-22` saw 0 VAC at the jack with the old DAC1 generator on. |
| GEN follows DAC2/PA5, linearly | MEASURED (static codes only) | Probe log part B. D2DTH12R = 1024/2048/3072 gives CH2 135.63/156.24/176.96 counts (sd 0.03). With DAC2 disabled (the boot state) CH2 reads 196.35. |
| Stock's bring-up: PA5 analog; DAC ch2 with TSEL=TMR7, TEN, buffer on, DMAEN, EN; DMA2 CH4 flex = DAC2 into D2DTH12R; TMR7 TRGO | STATIC (V1) | `reverse_engineering/analysis_v120/init_function_decompile.txt:3166-3305` (line-by-line in `dac_output.c`). `TIMING_AND_STATE_MACHINES.md:116` independently records `DAC_CR \|= 0x10150000`, the same ch2 bits. Ripcord rate routine: `FUN_08022d40_ripcord_reconcile_2026-06-13.md`. |
| The timed path (TMR7 + DMA2 CH4 + this firmware's register values) produces the waveform at the GEN connector | **NONE** (host-tested only) | The bench drove DAC2 statically. See §8. |
| TMR7 clock = 240 MHz (APB1 /2, ×2 rule) | PROVISIONAL | Artery example `at_start_f407/examples/tmr/oc_low/readme.txt:13` plus its `main.c:80,89` (APB1 /8 gives tmr2clk = sysclk/4). Stock divides SYSCLK for TMR7 (decompile 3178-3209). The old DAC1 driver assumed 120 MHz, which would make every frequency 2x. |
| Volts (amplitude, offset) | PROVISIONAL | These are DAC-pin volts against a nominal 3.3 V reference. The output stage between PA5 and GEN has unknown gain, polarity and offset. The screen and the info-bar text mark them with "~". |

## 4. What changed

- **`src/drivers/dac_output.c/.h`**: rewritten. The generator moves to DAC2/PA5
  + TMR7 + DMA2 CH4 (flexible request DAC2), in stock's register order. PSIZE
  is 32-bit, as stock (the old driver used 16-bit).
  - At boot only clocks and the stopped TMR7/DMA are set up. PA5 and the DAC
    CTRL ch2 half stay at reset, the measured boot state.
  - OFF returns to that boot state: ch2 half cleared, PA5 floating input.
  - New `dac_output_hold()` re-renders the cycle without dropping the pin.
  - DAC CTRL is shared: every write here is a read-modify-write of bits 16..31
    under PRIMASK.
  - The public API that `main.c`/`fpga.c` use (`init`, `stop`, `is_running`)
    is unchanged. `dac_output_start()` now takes `(samples, div, pr)`, and its
    only caller is `signal_gen.c`.
- **`src/drivers/scope_trigger.c/.h`**: its DAC CTRL RMW (bits 0..15) is now
  masked the same way. The "shares DAC1 with siggen" comment is corrected.
- **`src/dsp/siggen_plan.c/.h`** (new, pure):
  - timer-clock rule;
  - rate planner: N ≤ 256 samples per cycle, DIV, PR; reports the **exact**
    output frequency in mHz;
  - digit-wise frequency stepping;
  - formatting.
- **`src/dsp/signal_gen.c/.h`**: the model.
  - Every setter re-plans and, if the output is on, re-renders and restarts
    the DAC. This includes `siggen_cycle_waveform` (ui-map §4 bug) and
    `siggen_set_duty_cycle`.
  - `output_enabled` is published as "requested AND the driver is running". A
    stop issued elsewhere shows as OFF, and a later setter does not quietly
    restart it.
  - All shapes span the full swing, so the rectified sines no longer report
    twice their real Vpp.
  - Noise is a stateless per-index hash, so the buffer and the preview match.
  - Clip flag; persistence pack/unpack; info-bar summary.
  - New build flag `SIGGEN_OUTPUT_ENABLE` (default 1). With 0 the model, screen
    and persistence work, OK refuses, and the screen says "OUTPUT N/A / off in
    this build".
- **`src/ui/siggen_form.c`** (new, no drawing): focus row, frequency digit
  cursor, key-map hint, presets, and the `siggen_ui_*` actions in §5.
- **`src/ui/siggen_ui.c/.h`**: the drawing.
  - The preview plots the very DAC codes of the buffer, so steps and clipping
    are visible.
  - Rows: Wave / Freq (fixed-position digits plus the exact "out" frequency) /
    ~Ampl / ~Offset with its DC centre / Duty.
  - A plan line (N, DAC update rate), then OUTPUT ON/OFF with "GEN = DAC2/PA5"
    and "~V: pin, amp uncal".
  - The hint line is now at y=211, inside the panel. The old one at y=232 was
    never drawn because `font.c:33-34` clips it.
  - The 560-byte static `preview_buf` is gone.
- **`src/util/settings_store.c`**: additive. One call in capture
  (`siggen_persist_get`) and one in apply (`siggen_persist_set`).
- **`src/drivers/fpga.c`**: comments only, at the DAC1 arm and in the
  siggen-entry guard.
- **`CLAUDE.md`** (DAC1 pin row) and **`modules/README.md`** (siggen row):
  corrected the false "shares DAC1" claims.
- **`Makefile`**:
  - `siggen_form.c` and `siggen_plan.c` added to `C_SOURCES`;
  - new `test-siggen` target (three binaries);
  - the `test-config-persist` link line now also links the generator, a DAC
    double and `-lm`, because `settings_store.c` now calls it.

## 5. API for the key binding (files I did not touch)

`input_handler.c`, in `MODE_SIGNAL_GEN`. The recommended "form" map follows
the owner's menu grammar: UP/DOWN move, LEFT/RIGHT change, OK applies.

| Key | Call | Note |
|---|---|---|
| (once, at init) | `siggen_ui_use_form_keys(true)` | Switches the on-screen hint and focus marker to this map. Until it is called, the hint describes the **current base** bindings, which this branch leaves untouched. |
| UP / DOWN | `siggen_ui_row_step(-1 / +1)` | Rows Wave, Freq, Ampl, Offset, and Duty only for square/pulse. |
| LEFT / RIGHT | `siggen_ui_adjust(-1 / +1)` | Per row: waveform ±1; frequency digit ±1 with carry and saturation; amplitude ±0.1 V; offset ±0.05 V; duty ±10 %. |
| SELECT | `siggen_ui_digit_step(+1)` | Moves the frequency digit one place right (finer) and wraps from 0.1 Hz back to 10 kHz. |
| OK | `siggen_ui_toggle_output()` | Really starts and stops DAC2. |
| PRM | `siggen_ui_freq_preset_next()` | 1 → 10 → 100 → 1k → 10k → 25k → 1 Hz, as today. |
| after each | `send_cmd(dq, DCMD_DRAW_SIGGEN)` | But see the redraw-gate line below. |

- **`main.c` `siggen_ui_epoch()` (one additive line):**
  `h = redraw_epoch_mix(h, siggen_ui_view_epoch());`
  - Without it, a focus or digit move changes nothing in `siggen_config_t`, so
    the gate skips the repaint.
  - The alternative is to send `DCMD_REDRAW_ALL` for row and digit moves.
- **`status_bar.c:174-179` (hardcoded "Sine 1.000kHz" / "3.3Vpp"):** replace it
  with `siggen_format_summary(buf, sizeof buf)`. That returns, for example,
  `Sine 1.000kHz ~3.30Vpp OFF`, using the **actual** frequency. It is 150 px
  wide in `font_small`.
- **Optional, a status-bar indicator in other modes:** the output keeps running
  when you leave the generator screen in the shipped image (§6). Call
  `siggen_get_config()->output_enabled` to show "GEN" in scope/meter.
- **Menu (piece 1):** "Mode ▸ Generator" needs nothing new. If the menu wants a
  "Generator output" row, call `siggen_enable(bool)` and
  `siggen_output_available()`.
- **Bench/remote:** `siggen_get_plan()` gives `samples`, `tmr_div`, `tmr_pr`
  and `actual_mhz`.

The legacy APIs the base `input_handler.c` uses still exist and now really
refresh the DAC:

- `siggen_amplitude_up/down` (preset steps);
- `siggen_duty_cycle_up/down`;
- `siggen_cycle_waveform`;
- `siggen_set_frequency`;
- `siggen_enable`.

## 6. Behaviour worth knowing

- **Output across mode changes.**
  - In `FPGA_WARM_HANDOFF_TEST` images (all coldtrace builds),
    `fpga_enter_scope_mode()` returns before its `dac_output_stop()`, so the
    output keeps running while you look at the scope. That is the feature:
    GEN goes into a probe.
  - In the meter there is one exception: `FPGA_METER_SUBMODES` builds call
    `fpga_set_meter_mode()`, which stops the DAC. Non-warm builds do the same
    on scope or meter entry. In both cases the model reports OFF honestly and
    does not auto-restart.
- **Boot and OFF state.** PA5 is a floating input and DAC2 is disabled. That
  is exactly the state the probe measured at ~196 counts on CH2 (the June note
  saw ~3.245 VDC). An image whose user never presses OK drives nothing new.
  - Stock instead parks an enabled DAC2 at code 0. Its jack level is
    unmeasured, so we did not adopt it.
- **Never persisted:** output state. A power cycle always comes up OFF.
- **Persisted** (no new bytes, no `CONFIG_VERSION` bump; the v3 record already
  had these fields): `siggen_waveform`, `siggen_frequency`,
  `siggen_amplitude`, `siggen_offset`.
  - The duty cycle rides in the high nibble of `siggen_waveform`, as a signed
    offset from 50 % in 10 % steps. Sine at 50 % packs to 0, so the
    `config_init_defaults()` image is reproduced byte for byte and an
    untouched device never writes.
  - Invalid or NaN fields fall back to defaults.
  - A factory reset (other agent) that applies defaults through
    `settings_store_apply` resets the generator too. Nothing extra is needed.
- **Frequency accuracy.**
  - The screen always shows what the registers produce.
  - Single-cycle buffers at a 1 MS/s update cap leave about 240 ticks per
    sample near 25 kHz, so the worst sweep error is 281 ppm (19 965.7 Hz).
    The 1 MS/s cap is a design choice, not a measured DAC limit.
  - Round values are exact: 1 kHz, 10 kHz and 25 kHz are exact, and 0.1 Hz is
    within 3 ppm.

## 7. Budget and build

`make guest-coldtrace-crumbs -j8` (needs a missing or empty `firmware/build`
first; see the note below):

```
   text    data     bss     dec     hex filename
 628516       8  226064  854588   d0a3c build/firmware.elf     (this branch)
 626052       8  226608  852668   d02bc build/firmware.elf     (base 79fc800)
```

- RAM: data +0 (`.data` section 0x670 both), bss **−544 B**. Net RAM change
  is −544 B: `preview_buf` −560, old DDS state −12, new plan/flags +~28.
  - The `int16_t temp[256]` that the old `siggen_update_dac()` put on the
    384-word input-task stack is gone too (−512 B of stack peak).
- Flash: text +2 464 B.
- Build note: the target's `clean all` races under `-j` when `build/` already
  exists. `make` skips the order-only `mkdir`, then `rm -rf build` removes it.
  Use `rm -rf build` first. This is pre-existing and was not changed here.

## 8. Tests

- `make test-siggen` builds three binaries:
  - `test_siggen`: plan, model and the DAC refresh contract against
    `tests/fake_dac_output.c`, which records `start(N, DIV, PR)` and the
    buffer; persistence packing; the form model. 219 checks.
  - `test_siggen_nooutput`: `SIGGEN_OUTPUT_ENABLE=0`. 6 checks.
  - `test_siggen_persist`: through the real `settings_store.c`. 11 checks.
  - All pass.
- Also green: `test-config-persist` (22), `test-redraw-gate`, `test-trig-edge`,
  `test-fft-live`, `test-scope-timebase/cal/cursor/measure/freq`.
- `python3 scripts/run_tests.py --strict`: 19/19 suites, 271 tests pass, 6
  skipped.
  - All 6 skips are `test_openscope_host.py` MCP-SDK tests. They need Python
    ≥ 3.10 with `mcp`, and this Mac's `python3` is 3.9 without it.
  - `--strict` exits 1 for that reason alone.
  - The other skips were cleared by building the bootloader, updaters, stage0
    and dispatcher, and by symlinking the stock archive into the worktree
    (gitignored).
- **Mutants.** Each was applied to a scratch copy, then `make test-siggen` was
  run. All 13 went red. First failure for each:

| # | Mutant | First failure |
|---|---|---|
| M1 | period one tick long | `1 kHz: N=129, expected 250` |
| M2 | no ×2 timer clock | `APB1/2 must double to 240 MHz` |
| M3 | `cycle_waveform` without refresh | `cycle_waveform did not refresh the DAC` |
| M4 | no driver sync in `get_config` | `model hides a stop made elsewhere` |
| M5 | duty pack without bias | `packed wave/duty 0x50, default 0x00` |
| M6 | amplitude unchecked on restore | `negative amplitude must fall back to 3.3 V` |
| M7 | min error beats most samples | `440000 mHz: N=222 also meets tolerance but N=215 was chosen` |
| M8 | setter restarts a foreign-stopped output | `a setter restarted an output stopped elsewhere` |
| M9 | capture drops siggen | `waveform 0` (persist test) |
| M10 | apply drops siggen | `waveform 0` (persist test) |
| M11 | `output_available()` ignores flag | `output must report unavailable` |
| M12 | `set_duty_cycle` without refresh | `set_duty_cycle did not refresh` |
| M13 | hint offers OK without output | `hint must not offer OK: …` |

**Host-verified only:** plan math, register values handed to the driver,
buffer contents, refresh contract, persistence, hints.

**Not verifiable on host:** the timed DAC2 path on silicon, the TMR7 clock
rule, the output stage, and the scope staying undisturbed.

## 9. Pre-registered bench check (for the unit, tomorrow)

### Setup

- Flash this branch's `guest-coldtrace-crumbs`.
- CH2 ×1 probe on GEN, CH1 BNC open. Use the same CH2 range as the probe log
  so the counts compare.
- Read registers with `mem read <hex addr> 1`. Always use **hex** addresses: a
  decimal address faulted the MCU in the probe session.

### B0. Boot, before OK

| Check | Expected |
|---|---|
| `0x40007400` (DAC CTRL) | `0x0000003D` (ch2 half zero) |
| `0x40010800` (GPIOA CFGLR) | nibble 5 = `4` (log: `0x89404944`) |
| CH2 | ≈ 196 counts (log: 196.35) |

A difference means the boot state changed. That would be a regression.

### B1. OK, default Sine 1 kHz 3.3 Vpp

| Check | Expected |
|---|---|
| DAC CTRL | `0x1015003D` (ch2 = EN, TEN, TSEL=TMR7, DMAEN; buffer on). Stock's own `DAC_CR \|= 0x10150000`. |
| `0x40001428` (TMR7 DIV) | `0` |
| `0x4000142C` (TMR7 PR) | `959` (`0x3BF`) |
| `0x40001400` (TMR7 CTRL1) | bit0 = 1 |
| `0x40020444` (DMA2 CH4 CTRL) | `0x000006B1` |
| `0x4002044C` (DMA2 CH4 paddr) | `0x40007414` |
| `0x400204A0` (DMA2 src_sel0) | bits 31:24 = `0x06` |
| `0x400204A4` (DMA2 src_sel1) | bit 24 set |
| CH2 trace | a sine at **1.000 kHz**. The screen shows `N 250  250000 S/s` and `out 1000.000 Hz`. |
| CH2 amplitude | from the log's 20.67 counts per 1024 codes: code 0 → ≈ 115 counts, code 4095 → ≈ 198. So ≈ 83 counts pp, centred ≈ 156. |

Refutation criteria:

- **2.000 kHz or 500 Hz** on CH2: the timer-clock rule (§3) is wrong, not the
  DDS.
- **No trace** while the registers match: the timed path is the problem.
  Check the DMA2 flex mapping and `dtcnt` decrementing.
- **Flat-topped near 196 counts**: the output stage saturates near the rail.
  The usable range is then smaller than 0..4095 codes.

### B2. Frequency and shape

| Setting | Expected |
|---|---|
| PRM → 10 kHz | DIV 0, PR 239, N 100 |
| PRM → 25 kHz | DIV 0, PR 239, N 40; CH2 at 25.0 kHz |
| 25 kHz amplitude | pre-registered ≥ 80 % of the 1 kHz pp. If less, the DAC or output-stage bandwidth is below 1 MS/s: lower `SIGGEN_MAX_SAMPLE_RATE`. |
| 0.1 Hz | DIV 143, PR 65103, N 256 |

- Square at 30 % duty: CH2 duty ≈ 30 %.

### B3. Scope undisturbed (the regression check)

- With the generator ON, the scope's SPI3 OK counter keeps climbing. The CH1
  trace is still live.
- `fpga scope center` still moves the CH1 mean.
- `0x40007408` (DAC1 data) reads the same before and after an ON/OFF cycle
  (`0x800` at boot).
- Probe GEN with **CH1** too: it must show the same waveform. The old premise
  said CH1 could not.

### B4. OFF

- DAC CTRL back to `0x0000003D`.
- CFGLR nibble 5 back to `4`.
- CH2 back to ≈ 196 counts.

### B5. Persistence

1. Set Square, 30 %, 432.1 Hz (shows `out 432.104 Hz`, N 194), ~1.2 V.
2. Wait > 2 s, press any key, then power off and on.
3. Expected after the power cycle: the same settings, and **OUTPUT OFF**.

### B6. After the bench

- If B1–B4 pass: retier "timed path" to MEASURED in `dac_output.c`, here and in
  `CLAUDE.md`.
- If the volts are then calibrated against a DMM, drop the "~".

## 10. Open items / risks

- **Output-stage calibration.** "~" stays on the volts until someone measures
  GEN volts against a DMM (gain, offset, polarity). The DAC reference also
  tracks the analog supply.
- **DMA2 flexible mode** is enabled controller-wide, as stock does. Nothing
  else in this firmware uses DMA2 today. A future DMA2 user must set its own
  flex request.
- **Stale planning docs, left for their owners:**
  - `docs/dev_plan_2026-09-22.md:49-53` (the decision is answered here:
    neither time-share nor accept, because the generator was never on DAC1);
  - `docs/specs/README.md` siggen row;
  - `docs/stock_vs_openscope.md:83,258`.
- **Process note.** During this session a second writer edited this worktree
  for a few minutes (03:30–03:37): it imported the bench log and changed the
  OFF semantics, the `g_on` handling and the "~" volts. Its edits were kept
  and finished, then built and tested as one change. That included a
  duplicated `C_SOURCES` pair in the Makefile, which is now removed.
