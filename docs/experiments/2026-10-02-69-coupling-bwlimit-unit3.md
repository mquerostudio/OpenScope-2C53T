# EXP-69 — do the coupling relay, the software GND and the 20M request do what the driver says, with no signal source?

- **Date:** 2026-10-02 (pre-registered before any run; nothing below has been run)
- **Unit:** unit #3 (V1.4)
- **Build:** `make guest-coldtrace-crumbs`, branch `ux/leaf-frontend` (UX piece 18, driver half); record `version` and the commit at run time
- **Status:** OPEN

## 1. Problem
UX piece 18 makes channel coupling and the 20 MHz limit reach the hardware. The
driver (`fpga_apply_coupling`, `fpga_apply_bw_limit`) is host-tested only. Three
claims need the unit, and none needs a signal generator:

- **A.** The AC/DC relay pins (PD12 CH1 / PD13 CH2, HIGH = DC) are driven by the
  new API on this unit and build, both channels, and the user's coupling survives
  a power cycle (boot restore).
- **B.** GND is *software*: the relay stays at DC, the record still carries the
  input, and every measurement of that channel is suppressed (and, once the menu
  binding lands, the trace is drawn flat at the channel zero).
- **C.** The 20 MHz limit has no recovered hardware path (tier NONE). The only
  thing the firmware can emit is the legacy `0x1E` USART word. Does that word, with
  the 20M bit set, change the wideband noise of CH1 at all?

**Deferred, stated:** AC vs DC *behaviour* (DC step passes, AC blocks it) needs a DC
source and is not part of this run. CH1 had that measured on 2026-08-15
(`firmware/src/drivers/fpga.c`, "AC/DC COUPLING RELAYS"); CH2 never has.

## 2. Hypotheses (with falsifiers)

**A — relay readback.**
- *Prediction:* `fpga scope coupling` reports `cfg=0x1` for PD12 and PD13 (general-purpose
  push-pull output, taken by `fpga_init`), and after each command
  `odr = idr = 1` for `dc` and `gnd`, `odr = idr = 0` for `ac`, with `driven` printed.
  Tier strings: CH1 `MEASURED`, CH2 `PROVISIONAL`, GND `NONE`.
- *Falsifiers:* `cfg` not `0x1` (the build did not take the pin — the apply must then
  print `NOT SET`, and printing `driven` would be a driver bug); `idr != odr` on an
  output (pad loaded or shorted — stop, do not repeat); `driven` with `odr` at the
  wrong level.
- *Boot restore prediction:* CH1 set to `ac`, CH2 to `gnd`, saved, power-cycled →
  `fpga scope coupling` after boot shows CH1 in force `AC` with PD12 `odr=0`, CH2 in
  force `GND` with PD13 `odr=1` and the soft-GND line. *Falsifier:* in force shows
  `DC`/`never applied`, or the pin level disagrees with the restored state.

**B — software GND.** Stimulus: a fingertip on the CH1 probe tip (mains pickup, no
instrument). Range: the most sensitive range with a cal tier (`fpga scope cal`;
r6 on unit #3 per EXP-67) so Vpp/Vrms print numbers when not grounded.
- *Prediction B1 (it is software):* raw `pp1` in GND within ±30% of raw `pp1` in DC
  on the same touch, and ≥ 5 counts in both.
  *Falsifier:* `pp1` ≤ 2 counts in GND while ≥ 5 in DC → something in hardware
  grounds the input, contradicting `stock_channel_menu_coupling_bw_2026-10-02.md` §2.
- *Prediction B2 (measurements suppressed):* in GND, every `M` line has
  `Vpp1_uV=- Vrms1_uV=- per1_smp100=- f1_mHz=- rise1_smp100=- fall1_smp100=-` and
  `duty1_pm=0`, preceded by `CH1 soft GND: CH1 badge values suppressed`; in DC the
  same fields carry numbers. *Falsifier:* any number in GND.
- *Prediction B3:* `gnd → dc` restores numbers on the first `M` line after the command.
- *Prediction B4 (only once the menu binding has landed; until then N/A, not negative):*
  in GND, a `screen dumpbin` shows every CH1-coloured pixel in the plot area on the
  row `SCOPE_MID_Y - position` ±1 (the CH1 ground-marker row): the drawn trace's
  mean collapses to the channel zero and its peak-to-peak is ≤ 2 px, while the
  record (raw `pp1`) still shows the touch.

**C — 20M legacy word.** Honest prior, stated before running: **NULL is expected**
(no hardware writer in stock; the word goes out unobeyed and the meter SoC is known
to discard unobeyed words; it is unknown whether USART2 reaches the FPGA at all).
- *Effect criterion (pre-registered):* median pair ratio r = σd(ON)/σd(OFF) ≤ 0.85,
  **and** ≥ 17 of 20 pairs with r < 1 (one-sided sign test p ≈ 0.0013), **and** the
  median outside the A/A band (below).
- *Null criterion:* median r in [0.95, 1.05] **and** inside the A/A band.
- *Otherwise:* inconclusive (report, do not promote or retire anything).
- *Why 0.85 is a fair bar:* a real 20 MHz limit on a ~50 MHz front end
  (`docs/ideas/landscape.md`) cuts white-noise σ by ≈ √(20/50) ≈ 0.63 at full rate,
  and σd (first differences, high-frequency weighted) by more.

## 3. Procedure

**Preconditions verified by readback** (not assumed):
| what | expected | measured |
|---|---|---|
| `version` | `guest-coldtrace-crumbs` build of `ux/leaf-frontend` | |
| `fpga scope coupling` (no args) | PD12 `cfg=0x1`, PD13 `cfg=0x1`, both in force `DC` | |
| `settings` | `storage bound: YES`, `writes enabled: YES` | |
| records update (C) | `fpga scope measure 3`: `pp1` changes between reads | |
| USART2 up (C) | `fpga scope bwlimit 1 on` prints `UEN=1 TE=1` and `SENT unobeyed` | |
| noise above quantisation (C) | OFF-state σd ≥ 2.0 counts, record mean in 20..235 | |

**A.** For ch in 1, 2: `fpga scope coupling <ch> dc`, `... ac`, `... gnd`, `... dc`;
log every line. Listen for a relay click on dc↔ac (weak evidence; note it, do not
score it). Then: `fpga scope coupling 1 ac`, `fpga scope coupling 2 gnd`; make the
store capture it (one key press that returns to the same screen, wait > the settle
window, `settings` shows `writes ok` +1 — if not, use a mode change, which flushes);
power off with POWER, power on, `fpga scope coupling`. Restore `dc` on both after.

**B.** `fpga scope vdiv 1 6` (or the range chosen above), touch the CH1 tip, then
alternate `fpga scope coupling 1 dc` / `... gnd` four times, each followed by
`fpga scope measure 5`. Keep the touch constant; log every `M` line.

**C.** CH1 only (the CH2 readout is unresolved, `spi3_runtime_dispatch_2026-08-15.md`).
Floating input, probe attached, untouched, nothing moved during the run.
1. `fpga usart on`. `fpga scope timebase 00`; if records do not update, step the code
   up (01, 02, …) until they do; use the first code that does and record it. The
   sample rate does not need to be known: σ of noise is rate-independent.
2. Range: start at `fpga scope vdiv 1 0`; move up until the record mean is in
   20..235 (not railed).
3. Per read: `spi3 opread 04 1023 dump` (parks the acquisition task). The window
   clocks the opcode and two 0xFF before the dump, i.e. the echo, the dummy and
   sample 0 (`usb_debug.c` `spi3_opread_window`; stock framing in
   `spi3_runtime_dispatch_2026-08-15.md`), so the 1023 dumped bytes are samples
   1..1023: keep them as x. Compute
   σd = RMS(x[i+1]−x[i]) / √2 (primary: insensitive to mains, drift and a single
   seam) and σ = RMS(x − mean) (secondary). One *arm* = 5 reads, its value = mean σd.
   **Staleness rule (pre-registered):** `spi3 opread` snapshots the capture memory
   directly and the engine holds a record ~189 ms before it rolls (EXP-53), so
   consecutive dumps can be the same record. Within an arm, each dump must differ
   from the previous one in ≥ 10 % of its 1023 samples; a dump that does not is
   stale and is re-taken after a further 250 ms. Three stale re-takes in one arm
   void that pair (logged, not dropped silently). Five copies of one record would
   give a fake-tight A/A band.
4. **A/A control first:** 20 pairs where *both* arms run `fpga scope bwlimit 1 off`
   before reading (so the USART traffic is identical to the test). Wait 200 ms
   after each command. The A/A band = median ± 2×MAD of the 20 A/A ratios.
5. **Test:** 20 pairs, ON arm after `fpga scope bwlimit 1 on`, OFF arm after
   `fpga scope bwlimit 1 off`, 200 ms wait each; **order alternates** (pair 1 ON→OFF,
   pair 2 OFF→ON, …) so a monotonic drift cancels instead of looking like an effect.
   Every command's reply must say `SENT unobeyed`; one `NOT SENT` voids that pair.
6. End with `fpga scope bwlimit 1 off`, `fpga usart off`.

## 4. Control
| control | expected | measured | passed? |
|---|---|---|---|
| A: `cfg` readback before any command | PD12/PD13 `0x1` | | |
| B: DC arm shows numbers (the suppression is not just "always `-`") | Vpp1/Vrms1 numeric in DC | | |
| B: touch present in both arms | `pp1` ≥ 5 counts in DC | | |
| C: A/A ratios | median within [0.95, 1.05]; band width recorded | | |
| C: quantisation floor | OFF σd ≥ 2.0 counts | | |
| C: transmission | every bwlimit reply `SENT unobeyed`, UEN=1 TE=1 | | |

> If a control fails, that part is **VOID, not negative**. In particular, C with
> USART2 dark, or with σd < 2 counts, says nothing about the 20M word.

## 5. Results
(empty — fill from the logs; raw lines verbatim, screen observations labelled weak)

## 6. Blind spots
- **A** reads the MCU side (CFGHR, ODR, IDR). The relay coil and contacts have no sense
  line: a dead relay or a cut trace reads back exactly like a working one. The DC-step
  test (deferred) is what sees the contacts.
- **B** proves the driver/shell contract. Without the binding, B4 cannot run, and the
  screen is what the user sees.
- **C** cannot separate "the bit is ignored" from "the word is never decoded" from
  "USART2 does not reach the FPGA". A null closes only the *legacy word*, not the
  existence of some other 20M mechanism (e.g. stock's display-selector-0x14 path,
  untraced). If the FPGA decimates by averaging at the chosen code, analog bandwidth
  is masked and a real limit could read as null. A floating input's spectrum is
  pickup-dominated; σd discounts mains but not broadband RF pickup, which a 20M
  limit would also cut — so an effect would still be an effect.
- One unit, one evening, one range.

## 7. Conclusion
- **Established:**
- **Excluded:**
- **NOT excluded (explicitly):**
- **Follow-up:** AC/DC behaviour with a DC source (both channels; CH2 has never been
  measured). If C is null: a rise-time test with a fast edge (10–90 % ≈ 0.35/BW: ~17 ns
  at 20 MHz vs ~7 ns at 50 MHz) needs a source and the fastest code, and is the
  stronger test of any future 20M mechanism.
