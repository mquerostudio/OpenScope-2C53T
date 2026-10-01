# EXP-69 — do the coupling relay, the software GND and the 20M request do what the driver says, with no signal source?

- **Date:** 2026-10-02 (pre-registered before any run; nothing below has been run)
- **Unit:** unit #3 (V1.4)
- **Build:** `make guest-coldtrace-crumbs`, branch `ux/leaf-frontend` (UX piece 18, driver half); record `version` and the commit at run time.
  The default build has `FPGA_COUPLING_BOOT_RESTORE=0` (relays boot DC; see `docs/ux-phase-1/frontend.md`, merge-order rule).
  Only the optional restore arm A2r needs a second image: `make guest-coldtrace-crumbs FPGA_COUPLING_BOOT_RESTORE=1`.
- **Operator rule for the whole run:** do **not** press CH1/CH2 and do not enter the channel menu. Until the binding lands those move only the label (`scope_cycle_coupling()`), so the label and the relay would disagree, and the `fpga scope coupling` readback would be measuring a state the run did not set.
- **Status:** OPEN

## 1. Problem
UX piece 18 makes channel coupling and the 20 MHz limit reach the hardware. The
driver (`fpga_apply_coupling`, `fpga_apply_bw_limit`) is host-tested only. Three
claims need the unit, and none needs a signal generator:

- **A.** The AC/DC relay pins (PD12 CH1 / PD13 CH2, HIGH = DC) are driven by the
  new API on this unit and build, on both channels. With the boot restore off
  (the default), the relays boot DC whatever was stored, and the readback says
  so. With it on (optional arm A2r), the stored coupling comes back. If another
  writer moves the pin, the in-force report says "unknown" instead of keeping a
  stale value.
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
- *A2 — default build, boot restore OFF:* CH1 set to `ac`, CH2 to `gnd`, saved, power-cycled.
  - *Prediction:* `fpga scope coupling` after boot prints
    `boot restore of the persisted coupling: OFF`. Both channels are in force `DC`
    with `odr=idr=1`. The labels read `AC` / `GND` (stored), each line ends
    `LABEL != IN FORCE`, and there is no soft-GND line.
  - *Falsifier:* either relay LOW after boot, or in force `AC`/`GND`. That would
    mean the reconcile drove the stored value with the flag off.
- *A2r — optional, restore build (`FPGA_COUPLING_BOOT_RESTORE=1`) only:* same
  steps.
  - *Prediction:* `boot restore ... ON`. CH1 in force `AC` with PD12 `odr=0`; CH2
    in force `GND` with PD13 `odr=1` and the soft-GND line. Neither line says
    `LABEL != IN FORCE`.
  - *Falsifier:* in force `DC` or `never applied`, or a pin level that disagrees
    with the restored state.
  - Flash the default image back afterwards.
- *A3 — stale record (verification rule):* `fpga scope coupling 1 ac`, then
  `gpio set D12 1` (another writer moves the latch; the relay clicks back to DC),
  then `fpga scope coupling`.
  - *Prediction:* CH1 `in force=unknown`, followed by
    `record said AC but the pin no longer matches it`, tier `NONE`, and
    `LABEL != IN FORCE`.
  - Then `fpga scope coupling 1 dc` brings back in force `DC` with no extra line.
  - *Falsifier:* in force still `AC` with `odr=1`.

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
  in GND, take a `screen dumpbin`. Every CH1-coloured pixel in the plot area,
  excluding the ground-marker arrow and glyph at x < 12, lies on the CH1
  **band-mid** row ±1. That row is **69** with both channels on (CH1 band 18..120)
  and **121** with CH1 alone (band 18..224). It is not `SCOPE_MID_Y - position`:
  neither renderer applies `position`; see the per-layout table in
  `docs/ux-phase-1/frontend.md`, item 3. The record (raw `pp1`) still shows the
  touch. Record which layout was on screen.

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
| `fpga scope coupling` (no args), **first command after the first boot** | `boot restore ... OFF`; PD12 `cfg=0x1`, PD13 `cfg=0x1`, both in force `DC`, `odr=idr=1`; record the stored labels (if a line says `LABEL != IN FORCE`, the stored config held AC/GND: note it, then `fpga scope coupling 1 dc` and `... 2 dc` so the labels match before A) | |
| `settings` | `storage bound: YES`, `writes enabled: YES` | |
| records update (C) | `fpga scope measure 3`: `pp1` changes between reads | |
| USART2 up and the word on the wire (C) | `fpga scope bwlimit 1 on` prints `UEN=1 TE=1`, `QUEUED unobeyed`, then `tx_count` +1, `pump idx=10/10 TDBEIEN=0`, `frame: 00 00 10 1E 00 00 00 00 00 2E` and `wire=YES` | |
| noise above quantisation (C) | OFF-state σd ≥ 2.0 counts, record mean in 20..235 | |

**A.**
1. For ch in 1, 2: `fpga scope coupling <ch> dc`, `... ac`, `... gnd`, `... dc`.
   Log every line. Listen for a relay click on dc↔ac (weak evidence; note it, do
   not score it).
2. A3: `fpga scope coupling 1 ac`, `gpio set D12 1`, `fpga scope coupling`, then
   `fpga scope coupling 1 dc`.
3. A2: `fpga scope coupling 1 ac`, `fpga scope coupling 2 gnd`.
4. Make the store capture it. Use one key press that returns to the same screen
   and is **not** CH1/CH2 or the channel menu. Wait longer than the settle window
   and check that `settings` shows `writes ok` +1. If it does not, use a mode
   change, which flushes.
5. Power off with POWER, power on, then `fpga scope coupling`.
6. Restore `dc` on both afterwards. That also brings the labels back to DC for
   the next boot.
7. A2r (optional): flash the restore image, repeat steps 3–6, then flash the
   default image back.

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
   Every command's reply must end `wire=YES`. One `NOT SENT`, `wire=NO` or
   `wire=UNCONFIRMED` voids that pair, logged and not dropped silently.
   `QUEUED` alone is not transmission: it is what EXP-25 mistook for it.
6. End with `fpga scope bwlimit 1 off`, `fpga usart off`.

## 4. Control
| control | expected | measured | passed? |
|---|---|---|---|
| A: `cfg` readback before any command | PD12/PD13 `0x1` | | |
| B: DC arm shows numbers (the suppression is not just "always `-`") | Vpp1/Vrms1 numeric in DC | | |
| B: touch present in both arms | `pp1` ≥ 5 counts in DC | | |
| C: A/A ratios | median within [0.95, 1.05]; band width recorded | | |
| C: quantisation floor | OFF σd ≥ 2.0 counts | | |
| A: first-boot readback | boot restore OFF, both in force DC (labels noted) | | |
| A: operator rule | CH1/CH2 and the channel menu untouched for the whole run | | |
| C: transmission (EXP-25 rule: the TX readback, not a status) | every bwlimit reply: UEN=1 TE=1; `tx_count` +1; `frame: 00 00 <hi> 1E 00 00 00 00 00 <hi+0x1E>` with `<hi>` = 0x10 (ON) / 0x00 (OFF) for CH1 with CH2 off-20M and both DC; `pump idx=10/10 TDBEIEN=0`; `wire=YES` | | |

> If a control fails, that part is **VOID, not negative**. In particular, C with
> USART2 dark, or with σd < 2 counts, says nothing about the 20M word.

## 5. Results
(empty — fill from the logs; raw lines verbatim, screen observations labelled weak)

## 6. Blind spots
- **A** reads the MCU side (CFGHR, ODR, IDR). The relay coil and contacts have no sense
  line: a dead relay or a cut trace reads back exactly like a working one. The DC-step
  test (deferred) is what sees the contacts.
- **B** proves the driver/shell contract. Without the binding, B4 cannot run, and the
  screen is what the user sees. The soft GND does not ground the **hardware**
  trigger: the FPGA comparator still sees the live input (relay at DC), so
  NORMAL/SINGLE can fire on the real signal while CH1 shows GND. Nothing here
  tests that; it is stated in the integration note.
- **A2r** needs a second image. If it is skipped, the restore path is verified on
  host and in the disassembly only (the reconcile carries the two apply calls in
  the restore build and none in the default build), not on the unit.
- **C's wire check** sees the MCU side: the ISR handed all ten bytes to the
  shifter. It cannot see PA2 itself or the FPGA end; a logic analyser on PA2
  would.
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
