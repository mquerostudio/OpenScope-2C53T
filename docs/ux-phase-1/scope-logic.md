# UX phase 1 — leaf `scope-logic`: integration note

Branch `ux/leaf-scope-logic` (base `integration/2026-10-01`, `79fc800`).
Items 5 (probe x1/x10), 8 (AUTOSET) and 10 ("why not?") of
`UX/propuesta-ux-2026-10-02.md` §8, as **pure, host-tested modules**. None of
them touches `scope_ui.c`, `input_handler.c`, `status_bar.c`, `settings_ui.c`,
`main.c` or `scope_state.*`: the binding agent wires them. This note is the
list of call sites for that work.

Tiers used below: **MEASURED** (bench evidence cited), **PROVISIONAL**
(evidence partial), **NONE** (assumption, not measured here).

**Summary for the integrator.**

Commits, six in all:

1. Item 5 (`scope_probe`).
2. A `scope_freq` hang fix, found by the item 8 tests.
3. Item 8 (`scope_autoset`).
4. Item 10 (`scope_why`).
5. Fixes from the 2026-10-02 adversarial review:
   - `F_TRIG_CLAMPED` now follows the level control's real reach, through
     `scope_autoset_trigger_level()`;
   - two why texts no longer over-claim;
   - tests now kill every reviewer mutant.
6. This note, with the AUTOSET binding rewritten for concurrency: the
   display task measures, and the input task is the only writer.

Size, `guest-coldtrace-crumbs`, ARM `-Os`, measured at the branch head:

- The image is text 626164 (+112 vs 626052), data 8 (+0), bss 226608 (+0):
  **0 B of RAM**.
- The +112 is the cursor dV going through the probe, plus the `scope_freq`
  guard.
- The new modules are dropped by `--gc-sections` until called. When bound
  they add about 814 + 4323 + 3414 B of flash and 0 B of data/bss.
- Add what the binding keeps: 45 B of AUTOSET run state (49 B with the
  flag history; itemised under item 8) and 1 B for `freq_why`.

Gate: `python3 scripts/run_tests.py --strict` was re-run after the review
fixes. Firmware, bootloader (+high), stage0, stock_dispatcher,
bootloader_updater and high_layout_updater were built, and the local stock
image was linked into the gitignored `archive/` and unlinked afterwards.

- Result: 19/19 suites, 271 tests, 0 failures, 6 skips, so `--strict` exits 1.
- All 6 skips are `test_openscope_host.py`, because the `mcp` SDK is not
  installed for any Python here. It was not installed, since that is a
  download.

Not one line ran on hardware.

---

## Item 5 — probe x1/x10 (`src/ui/scope_probe.{c,h}`)

### What was true before

`ch->probe` is persisted (`settings_store.c:76/82/110/116`), cycled by SELECT
(`input_handler.c:525`) and the Oscilloscope sub-menu (`input_handler.c:69/78,
148/151`), shown as "1X"/"10X" (`settings_ui.c:169/177`) and mixed into the
redraw epoch (`main.c:320/326`). **Nothing that prints a volt read it.** The
only consumer is `fpga_scope_gain_param()` (`fpga.c:2117-2124`), which ORs
`0x10` into the USART gain byte; that byte is sent by `fpga_send_scope_sequence`
(`fpga.c:6433`) and two shell commands (`usb_debug.c:3999, 6979`), and
`fpga_scope_reinit()` returns before any of it in every `FPGA_WARM_HANDOFF_TEST`
image (`fpga.c:6410-6416`), i.e. the whole coldtrace family including
`guest-coldtrace-crumbs`. What the FPGA does with bit `0x10` in other builds is
**unknown (NONE)**.

### What the module does

`volts shown = counts x scope_cal volts/count x probe factor`, with four rules
(each a host test, `tests/test_scope_probe.c`):

1. **x1 is byte-identical** to `scope_cal_range_label()` for all 20
   (channel, range) entries — switching a call site changes nothing until x10.
2. **x10 multiplies volts only.** Ranges 0-3 (cal NONE) stay `--` / `Ncnt` at
   x10: counts are measured after the probe.
3. **The tier does not move with the probe.** `~` keeps its one meaning
   (scope_cal.h: the two channels disagree on that range).
4. **An out-of-domain probe value refuses** (factor 0 -> counts), never clamps.

x10 labels this produces (literal, pinned by the test):

| range | CH1 x1 | CH1 x10 | CH2 x1 | CH2 x10 |
|---|---|---|---|---|
| 4 | ~415mV | ~4.15V | ~279mV | ~2.79V |
| 5 | 643mV | 6.43V | 617mV | 6.17V |
| 6 | 1.26V | 12.64V | 1.23V | 12.28V |
| 7 | 2.60V | 26.03V | 2.47V | 24.67V |
| 8 | ~8.22V | ~82.15V | ~6.59V | ~65.86V |
| 9 | ~10.37V | ~103.7V | ~12.51V | ~125.1V |

**What x10 assumes (NONE):** a 10:1 probe divides by ten into the impedance it
was designed for (1 MOhm by convention). The 2C53T input impedance is not
measured anywhere in this repo. The factor is applied unmarked because the user
declared the probe; the gap is stated in the WHY-NOT text (item 10,
`SCOPE_WHY_PROBE_RATIO`).

**What cannot be volts at all:** `scope_cal` is gain only ("Not offset",
`scope_cal.h`). The count that means 0 V is wherever DAC1/TMR13 centred it, so
an **absolute** trigger level or vertical offset in volts would be invented.
Only count *differences* go through `scope_probe_format_counts()`.

### API

```c
float scope_probe_factor(probe_t);                                  /* 1, 10, 0 = refuse */
float scope_probe_volts_per_count(uint8_t ch, uint8_t range, probe_t);
float scope_probe_volts_per_div(uint8_t ch, uint8_t range, probe_t);
scope_cal_tier_t scope_probe_tier(uint8_t ch, uint8_t range, probe_t);
void  scope_probe_format_volts(float v, char *out, uint32_t n);     /* "643mV" "6.43V" "125.1V" */
void  scope_probe_range_label(uint8_t ch, uint8_t range, probe_t, char *out, uint32_t n); /* 10 B */
void  scope_probe_format_counts(uint8_t ch, uint8_t range, probe_t, float counts,
                                char *out, uint32_t n);             /* volts or "Ncnt", 12 B */
/* scope_cursor.h */
scope_cursor_reading_t scope_cursor_delta_v_probe(const scope_cursor_vmap_t *, probe_t, int32_t dy);
```

`scope_cursor_delta_v()` is unchanged in signature and behaviour (it is now
`..._probe(map, PROBE_1X, dy)`); the vmap struct is untouched, so the
`{ 0.0f, 0u, 0u }` initializer at `scope_ui.c:1383` needs no edit.

> **Superseded 2026-10-05 (merge with upstream `9170a50`).** Upstream
> (043926b) applies the probe factor inside `scope_cal_volts_per_count()`
> through a registered source, so P1-P6 below need no switch: the state line,
> popups, badges and `scope_cursor_delta_v()` already read at the probe tip.
> main.c registers `scope_probe_state_factor()`; the explicit-probe helpers in
> `scope_probe.c` now start from the BNC gain (`scope_cal_mv_per_count()`) so
> they cannot compound on the source. `test_scope_probe`'s end-to-end test pins
> "x10 scales exactly once". The shell's `fpga scope measure` / `fpga scope cal`
> print `probeN=x..`; the cal table stays at the BNC (`scope_cal_range_label_bnc`).
> The table is kept for the record.

### Call sites to switch (binding agent)

| # | File:line (base `79fc800`) | Today | Switch to |
|---|---|---|---|
| P1 | `status_bar.c:129` | `scope_cal_range_label(1u, ss->ch1.vdiv_idx, ...)` | `scope_probe_range_label(1u, ss->ch1.vdiv_idx, ss->ch1.probe, ...)` |
| P2 | `status_bar.c:158` | same for CH2 | same with `ss->ch2.probe` |
| P3 | `input_handler.c:586` (UP) and `:661` (DOWN) V/div popups | `scope_cal_range_label(active_channel+1, ...)` | `scope_probe_range_label(active_channel+1, ch->vdiv_idx, ch->probe, ...)` |
| P4 | `scope_ui.c:569-587` Vpp / Vrms badges | `k1 = scope_cal_volts_per_count(...)`, `fmt_volts`/`fmt_counts` | `scope_probe_format_counts(1u, ss->ch1.vdiv_idx, ss->ch1.probe, (float)m1.pp_robust, buf, sizeof buf)` and the same with `m1.ac_rms` |
| P5 | `scope_ui.c:628-629` CH2pp badge | `k2`, `fmt_volts`/`fmt_counts` | `scope_probe_format_counts(2u, ss->ch2.vdiv_idx, ss->ch2.probe, (float)m2.pp_robust, ...)` |
| P6 | `scope_ui.c:1395` cursor dV | `scope_cursor_delta_v(&vm, dy)` | `scope_cursor_delta_v_probe(&vm, vm.channel == 2u ? ss->ch2.probe : ss->ch1.probe, dy)` (channel 0 = no band: pixels, probe irrelevant) |
| P7 | the badge legend `scope_ui.c:643` | `"cnt=ADC raw  --=no tb/cal"` | unchanged; optionally append `x10` when either probe is x10 |
| — | trigger-level popup `input_handler.c:568` (UP) / `:643` (DOWN) (`"Trig %+d code %u"`) | counts | **leave in counts**: absolute level has no volts (no offset cal). A *relative* readout is allowed: `scope_probe_format_counts(src_ch, range, probe, (float)(code - 28) - m.mean, ...)` labelled e.g. `rel mean` |
| — | vertical offset / ground markers (`scope_ui.c:200-235`) | pixels; `position` is always 0 | nothing to switch: no offset readout exists, and none can be volts today |
| — | true-scale gate `scope_ui.c:1153-1154` | `scope_cal_true_scale_ok` | unchanged: probe-independent |
| — | shell/protocol `usb_debug.c:2949, 3318-3326, 3449-3553, 8385-8386` | input-referred volts | **recommend: stay input-referred** (bench scripts compare against the source at the BNC) and add a `probe=x1|x10` field so host and agent see the same factor the screen applies |

Behaviour changes the binding introduces, on purpose:

- **Rounding.** `fmt_volts()` (`scope_ui.c:396-403`) rounds to mV and then
  *truncates* to centivolts (1.2659 V -> `1.26V`); the module rounds once at
  the printed resolution (`1.27V`), the rule the status-bar labels already use
  (with truncation CH1 r8 would read `~8.21V` in the bar, mutant P3 below).
- **`~` in the badges** on PROVISIONAL ranges (the auto-measurements S4 ask,
  `docs/specs/scope/auto-measurements.md:59`).
- **Width.** font_small widths (measured with `font_small.c` advances):
  `Vrms` 28 px + `~103.7V` 43 px = 71 px in a 72 px badge interior — fits;
  `CH2pp` 37 px + a 7-char value 43 px = 80 px — **overlaps by 8 px** (it is
  already 2 px over today with `99.70V`). Shorten the label (`2pp`/`CH2`) or
  drop the badge pad when binding P5. The status bar is unchanged in width
  (`CH1:~103.7V DC` and `CH1:~10.37V DC` are both 87 px).

### Hardware verification (pre-registered)

| Check | Procedure | Prediction |
|---|---|---|
| H5.1 probe bit is display-only | Live signal on CH1, range 6, `guest-coldtrace-crumbs`; toggle x1/x10; read raw counts with `fpga scope measure` | counts unchanged (within read-to-read noise); only the printed volts change by exactly 10x. Repeat on plain `guest`: if counts move there, the FPGA honours bit `0x10` (`fpga.c:2121`) and a display-side x10 would double-apply in that build |
| H5.2 the x10 ratio | Same source, probe switch at 1X with setting x1, then 10X with setting x10, ranges chosen for >= 4 div | Vpp agree within the probe's ratio tolerance (~3%). A larger gap means the input is not ~1 MOhm and `SCOPE_WHY_PROBE_RATIO` becomes a measured caveat |

### Verified on host

`make test-scope-probe` (PASS) + `test-scope-cursor`, `test-scope-cal`.
Mutants, each run against a scratch copy and each **caught**: P1 factor
ignored (39 FAIL lines), P2 factor applied to counts (19), P3 truncating
formatter (18), P4 x10 demotes the tier (25), P5 bad probe clamps to x10 (13),
P6 unit chosen on the unrounded value (1), P7 cursor bypasses the probe (13),
P8 no-cal label `0mV` (27), P9 negative zero (1). Added after review: P10,
`-0cnt` for a count difference that rounds to zero (8). The reviewer's mutant
Pb survived P1-P9.

Cost: `scope_probe.o` 814 B text, 0 data, 0 bss. The crumbs image grows
**text +120 B, data +0, bss +0** (the cursor now goes through it); the rest is
dropped by `--gc-sections` until the binding calls it.

---

## Item 8 — AUTOSET (`src/ui/scope_autoset.{c,h}`)

### What was true before

`BTN_AUTO` in the scope time view only redraws (`input_handler.c:397-440`; the
FFT views keep `fft_auto_configure`, which this does not touch).

### What the module does

A pure decision step, iterated by the caller: measure -> `scope_autoset_step()`
-> apply -> wait for a fresh record -> again, until the status is terminal.
Statuses: `AGAIN` (NEEDS ANOTHER PASS), `DONE`, `NO_SIGNAL`, `CLIPPED`
(CLIPPED-STILL), `UNSETTLED` (pass budget spent; the last *measured*
configuration is kept). At most `SCOPE_AUTOSET_MAX_PASSES` = 8 calls.

Policy, each rule pinned by a test in `tests/test_scope_autoset.c`:

- **Vertical (per enabled channel).** Never a NONE-tier range while another
  exists (if none exists: keep, flag `CF_RANGE_NONE`). Clipped = >= 2 body
  samples at a rail (<= 1 or >= 254, as EXP-11 counted them,
  `docs/experiments/2026-08-18-11-low-ranges.md:61`): that range and every
  more sensitive one are struck for the press, step 1 (2 if both rails) less
  sensitive. Flat (< 6 counts): one jump to the most sensitive range. Else
  predict counts on every allowed range from the table gains and take the most
  sensitive <= 6 div (192 counts), aiming 5-6 div; a PROVISIONAL winner yields
  to a MEASURED range that still gives >= 2 div. A->B->A between two ranges
  stays put (`CF_OSCILLATION`). While the timebase is moving and the record
  holds < 2 crossings (a fraction of a period), the range may only go *less*
  sensitive.
- **Horizontal (from the first channel with a swing).** 2-4 periods on the
  320-sample screen. In-band MEASURED > in-band PROVISIONAL > closest
  (`F_TB_OUT_OF_BAND`, `F_TB_PROVISIONAL`). Frequency from `scope_freq` (the
  Freq badge's estimator); when it declines, the crossing count is a coarse
  direction only (`F_TB_ROUGH`, EXP-13: 5-50% out), about a decade per pass.
  **Aliases:** a frequency is not settled on until it has been seen at two
  codes. That takes one look from the next slower MEASURED code, after which
  the code is chosen afresh from there: the in-band hysteresis no longer
  applies once the code has moved, so an equal-or-better-tier code nearer 3
  periods can win. A frequency that changes with the code, or an A->B->A
  choice, triggers one re-measure at the fastest MEASURED code (`F_ALIAS`); a
  second bounce keeps the code (`F_TB_BOUNCE`).
  All channels flat: one look at ~2.5 kS/s (0x12) before NO SIGNAL — a 50 Hz
  square is a flat line in a 205 us record.
- **Trigger** (DONE/CLIPPED only, from the final record):
  - Source = that channel.
  - Level = its mid-level `(min+max+1)/2` in record counts.
  - Reg 0x08 = mid + 28 (EXP-55/56; `FPGA_ADC_OFFSET` `fpga.h:157`),
    saturating at 255 with `F_TRIG_CLAMPED`.
  - The UI level comes from `scope_autoset_trigger_level()`. It also raises
    `F_TRIG_CLAMPED` whenever the level control cannot reach the code within
    ±1. The control spans codes 4..252 (`fpga.c:3666-3674`), so the flag
    fires for a record mid-level above 225.
  - A CH2 source sets `F_TRIG_SOFT_ONLY`: reg 0x08 was measured on CH1 only
    (`scope_ui.c:1010-1016`), so only `trigger.source` should change.
- **NO SIGNAL** restores the user's ranges and timebase (except a range known
  to clip).

What it does **not** claim: no volts for DC or the level (no offset cal); a
one-rail clip with a small swing is reported `CF_OFF_CENTRE` because no button
re-centres the offset reference (`fpga_apply_vdiv` drives relays only,
`fpga.c:3739-3751`; only the shell's `fpga scope center`).

### API

```c
void scope_autoset_begin(scope_autoset_session_t *, uint8_t ch1_range, uint8_t ch2_range, uint8_t tb_code);
void scope_autoset_chan_from_record(const uint8_t *rec, uint16_t n, bool enabled, uint8_t range_idx,
                                    float sample_rate_hz, scope_autoset_chan_t *out);  /* display task only */
scope_autoset_status_t scope_autoset_step(scope_autoset_session_t *, const scope_autoset_in_t *,
                                          scope_autoset_out_t *);
int16_t scope_autoset_level_for_code(uint8_t reg_code, uint8_t (*code_from_level)(int), bool *exact);
bool    scope_autoset_trigger_level(scope_autoset_out_t *out, uint8_t (*code_from_level)(int),
                                    int16_t *level);   /* the binding's way to the level: flags CLAMPED */
```

### Binding (intended call sites)

Revised after review on 2026-10-02. The first version ran the whole loop on
the display task, including the `fpga_apply_*` writes. That would have added
a second unsynchronised SPI3 writer, and it could stall the display task long
enough to trip its health deadline. The rules below replace it, and each one
cites its evidence.

#### Who does what

Each task keeps the one job it already has.

| | Display task (`main.c` loop, prio 1, `main.c:1079`) | Input task (`vInputTask`, prio 4, `main.c:1080`) |
|---|---|---|
| Today | The only caller of `scope_freq`: the Freq badge at `scope_ui.c:536-547`, which uses ~12 KB of static scratch and is not reentrant (`scope_freq.c:16-21`). | The only UI caller of `fpga_apply_vdiv/timebase/trigger_level` (`input_handler.c:567/580/642/655/753/832`). |
| During AUTO | Reads records, calls `scope_autoset_chan_from_record()` and `scope_autoset_step()`, and nothing else. It **never** calls `fpga_apply_*` and never writes `ss->`. | Applies each pass's `out` with those same writers. It owns start, cancel and end, and it is the only task that writes an `ss->` field AUTO changes. |

This split is required for three reasons:

- **The pause handshake has one owner at a time.** `fpga_acq_pause()` and
  `fpga_acq_resume()` share a single request/ack flag pair; it is not a
  counted lock (`fpga.c:4099-4121`). The acquisition task acks at its park
  point (`fpga.c:3872-3877`). Suppose the display task were pausing and the
  input task (prio 4) preempted it to pause too:
  1. The input task gets the ack, writes, and its `resume` clears the request.
  2. The display task, still polling, then sees the stale ack.
  3. It writes a register while acquisition runs again: interleaved CS
     frames, which is the defect the pause exists to stop.

  With every UI `fpga_apply_*` on the input task, the UI never pauses twice at
  once. The USB shell (prio 2) also pauses (`usb_debug.c:6062, 6576, 7171`, …).
  That overlap with the input task already exists, and this design does not
  add to it.
- **A pausing write blocks for up to 1 s** (`fpga.c:4109-4113`: 100 ×
  `vTaskDelay(10)`). On the display task that stops rendering. Two such writes
  in one loop iteration would also skip its health check-in (`main.c:583`)
  for the full stall deadline (`HEALTH_DEADLINE_MS` 2000, `watchdog.h:25`).
  On non-guest images the monitor would then stop feeding the ~3 s FWDGT
  (`watchdog.c:40-53`). Guest images skip the watchdog (`main.c:1126-1129`).
  On the input task the cost is what one key press costs today.
- **`scope_freq` stays on one task.** That is why measuring stays on the
  display task.

**At most one pausing write per pass, by construction.**

- An `AGAIN` pass changes ranges and at most the timebase. Ranges go through
  `fpga_apply_vdiv`, which drives relays as plain GPIO with no pause
  (`fpga.c:3739-3758`). The timebase is one pause.
- A terminal pass always has `out.tb_code == in.tb_code`. A pass that would
  move the timebase is `AGAIN` (`changed` in `scope_autoset_step`), and an
  out-of-passes pass echoes its inputs. Its only possible range change is a
  channel that found nothing going back to the user's range (`restore_range`
  on the terminal path), which is GPIO. So only the trigger register pauses.
- `NO_SIGNAL` restores, which is at most one timebase pause.
- `UNSETTLED` writes nothing.

#### Shared state (the binding's RAM, itemised)

| Variable | Bytes | Written by | Read by |
|---|---|---|---|
| `scope_autoset_session_t as` | 20 | Display only (`begin` and `step`) | Display; input reads `as.pass` for the popup in phase APPLY only |
| `scope_autoset_out_t as_out` | 16 | Display, only at the MEASURE→APPLY transition | Input, only in phase APPLY |
| `volatile uint8_t as_phase` (IDLE / START / MEASURE / APPLY) | 1 | Input: every transition except two | Both |
| | | Display: START→MEASURE and MEASURE→APPLY only, each inside `taskENTER_CRITICAL()` and only if the phase and epoch are still what it read | |
| `volatile uint8_t as_epoch` | 1 | Input: incremented on every start and every cancel | Display |
| `uint8_t as_gen` | 1 | Input, after each apply and at start | Display |
| `uint16_t as_t0` | 2 | Input | Input |
| Saved user settings (`r1`, `r2`, `tb`, `trigger.mode`) | 4 | Input at start | Input |
| *(optional)* `uint16_t as_hist[2]`: OR of `flags` and of both `ch_flags` across passes | 4 | Display, inside the same critical section | Input |
| **Total** | **45 (49 with history)** | | |

`as_gen` holds the low byte of `fpga_acq_frame_generation()`, and `as_t0` the
low 16 bits of `xTaskGetTickCount()` (1 kHz tick, `include/FreeRTOSConfig.h:25`).
Both are compared modulo their width, which is safe because the display checks
every loop (≤ 50 ms, `main.c:494`) and the timeout below is far shorter than
the 65 s wrap.

Why the epoch: suppose a cancel and a new start both land while the display
task is inside `step()`. The phase then reads the same, but the result belongs
to the cancelled session. The epoch comparison discards it. The session `as`
is touched only by the display task (`begin` in START, `step` in MEASURE), so
a restart can never `memset` it under a running `step`.

#### Sequence

1. **Start** (input task, `input_handler.c:397-440`, `BTN_AUTO` with
   `MODE_OSCILLOSCOPE` and `scope_view == SCOPE_VIEW_TIME`, while
   `as_phase == IDLE`):
   - Save `ss->ch1.vdiv_idx`, `ss->ch2.vdiv_idx`, `fpga_acq_rate_idx_get()` and
     `ss->trigger.mode`.
   - Set `ss->trigger.mode = TRIG_AUTO`. The acquisition task reads it
     directly (`fpga.c:3918-3919`), so no register write is needed.
   - Set `as_gen` and `as_t0`, then `as_epoch++` and `as_phase = START`.
   - Show the popup `scope_why_autoset_title(SCOPE_AUTOSET_AGAIN)`.

   Leave the FFT branch as it is.
2. **Begin** (display task, each loop, after drawing): on START, call
   `scope_autoset_begin(&as, saved r1, r2, tb)`. Then move to MEASURE, under
   the critical section with the epoch check. On a mismatch, do nothing: a
   cancel leaves IDLE, and a restart leaves START, which the next loop
   re-begins.
3. **Measure** (display task): only in MEASURE, and only when
   `(uint8_t)(fpga_acq_frame_generation() - as_gen) >= 4` and the generation
   is even. That means two commits after the stamp: the first may have been in
   flight across the apply. Then:
   - For each channel, call:

     ```c
     scope_autoset_chan_from_record((const uint8_t *)fpga_get_chN_buf(),
                                    FPGA_ADC_BUF_SIZE, ss->chN.enabled,
                                    ss->chN.vdiv_idx,
                                    scope_timebase_sample_rate(fpga_acq_rate_idx_get()),
                                    &in.ch[n]);
     ```

     The cast is needed because `fpga_get_chN_buf()` returns
     `const volatile uint8_t *` (`fpga.h:765`), as at the badges'
     `scope_ui.c:543-547`. Use the same generation-retry loop.
   - Set `in.tb_code = fpga_acq_rate_idx_get()` and `in.tables = NULL`.
   - Call `scope_autoset_step(&as, &in, &tmp)`.
   - Then, under `taskENTER_CRITICAL()`: if the epoch and the phase still
     match, set `as_out = tmp`, OR `tmp`'s flags into `as_hist`, and set
     `as_phase = APPLY`. Otherwise drop `tmp`.

   `in` (64 B) and `tmp` (16 B) are display-stack locals. The display stack is
   768 words (`main.c:1079`); check the stack high-water mark on the bench.
4. **Apply** (input task, on every pass of its loop, i.e. after
   `xQueueReceive` returns or times out at 100 ms, `main.c:752-757`): when
   `as_phase == APPLY`, copy `as_out` into a local `o`, then:
   - **Ranges.** For each channel whose range changed, call
     `fpga_apply_vdiv(n+1, r)`, then set `ss->chN.vdiv_idx = r`.
   - **Timebase.** Compare `o.tb_code` with **`fpga_acq_rate_idx_get()`**
     (the code in force), not with `ss->timebase_idx`. If it differs:
     - if `fpga_apply_timebase(code)` succeeds, set `ss->timebase_idx = code`;
     - if it fails, end the session as in step 6 but **without** retrying a
       timebase write in that tick. That pause has already cost up to 1 s,
       and a second one would reach the input task's 2000 ms health deadline.
       Keep the code in force, set `ss->timebase_idx =
       fpga_acq_rate_idx_get()`, restore the ranges (GPIO) and the mode, and
       show `SCOPE_WHY_NOT_APPLIED` ("NOT SET").
   - **`AGAIN`:** set `as_gen` and `as_t0` to now, set `as_phase = MEASURE`,
     and show "AUTO n/8" with `n = as.pass`.
   - **`DONE` or `CLIPPED`:**
     1. Set `ss->trigger.source = o.trig_source`.
     2. Then:

        ```c
        int16_t lv;
        if (scope_autoset_trigger_level(&o, fpga_trigger_code_from_level, &lv)) {
            if (fpga_apply_trigger_level(lv)) ss->trigger.level = lv;
            else /* level not placed: "NOT SET" in the result popup */;
        }
        ```

        `scope_autoset_trigger_level()` is the only way to get the level. It
        ORs `F_TRIG_CLAMPED` into `o.flags` when the control cannot reach the
        code (codes 4..252 only). The binding therefore has no
        `exact == false` case to remember.
     3. It returns false for a CH2 source (`F_TRIG_SOFT_ONLY`). Then set
        `trigger.source` and **leave `ss->trigger.level` as it is.**
        - The software trigger already thresholds at the record's own midline
          plus the user's offset, `(mn+mx)/2 + level*256/206`
          (`scope_ui.c:1047-1067`).
        - Writing a level without writing reg 0x08 would also make
          `ss->trigger.level` disagree with the code in force
          (`fpga_acq_trig_code_get()`, which the trigger marker draws,
          `scope_ui.c:818-830`).
   - **Any terminal status:** set the trigger mode (next section), set
     `as_phase = IDLE`, and show the popup
     `scope_why_autoset_title(o.status)` with the why text
     `scope_why_autoset(&o)`. If the history is kept, pass a copy of `o` with
     `as_hist` ORed into `flags` / `ch_flags`.
5. **Pass timeout** (input task): if `as_phase` is START or MEASURE and
   `(uint16_t)(now - as_t0) > 6000` ms, end the session as a cancel with
   `SCOPE_WHY_NO_CAPTURE`. The 6 s is two records at the slowest code (0x14,
   500.2 S/s, `scope_timebase.c:68`, gives 2.05 s per 1024 samples) plus the
   ~189 ms hold (`docs/dev_plan_2026-09-12.md:133`), with margin. The timeout
   is required, not defensive: the generation counter stays at 0 when the
   staging alloc failed (`fpga.h:773-774`), so the freshness check in step 3
   would never pass.
6. **Cancel** (input task): while `as_phase != IDLE`, **any key** reaching
   `input_handle_button()` is consumed as a cancel and does not perform its
   normal action. That includes AUTO again and MENU. The precedent is meter
   autoselect, cancelled by AUTO (`input_handler.c:398-403`) and by MENU
   (`:237`). To cancel:
   - Set `as_epoch++` and `as_phase = IDLE`.
   - Restore the saved ranges (`fpga_apply_vdiv`) and the timebase if the code
     in force differs (`fpga_apply_timebase`; that is one pause at most). On
     failure, set `ss->timebase_idx = fpga_acq_rate_idx_get()` so the label
     matches the code in force, and show "NOT SET".
   - Restore the saved trigger mode.
   - Show the popup "AUTO CANCEL".
   - Nothing else was changed: the level is written only at a terminal pass,
     which ends the session.
7. Add `_Static_assert((int)FPGA_ADC_OFFSET ==
   -SCOPE_AUTOSET_TRIG_OFFSET_CODES, ...)` in a file that sees both headers.

#### Trigger mode

- **During the passes it is forced to AUTO.** Under NORMAL, a level computed
  for the previous range can hold the acquisition and starve the next pass of
  a record.
- **At the end, the saved mode is restored, with one exception:**
  - On cancel, NOT SET, pass timeout or `NO_SIGNAL`: the user's ranges,
    timebase and mode all come back.
  - On `DONE`/`CLIPPED` where the CH1 level was placed (helper true, write ok,
    `F_TRIG_CLAMPED` clear): the level now sits on this signal's mid-swing, so
    NORMAL/SINGLE will fire.
  - **Exception:** the saved mode is NORMAL or SINGLE, and the level was *not*
    placed on this signal. That covers `UNSETTLED`, a CH2 source,
    `F_TRIG_CLAMPED`, or a failed level write. Then **stay in AUTO** and say so
    in the result popup ("Trig AUTO").

  The reason for the exception: NORMAL/SINGLE complete a capture on the FPGA's
  reg-0x08 crossing (`fpga.c:3724-3727`, EXP-41), which is measured on CH1 only
  (EXP-55/56, `scope_ui.c:1010-1016`). In these cases the register holds a
  level that was not placed on this signal, so restoring NORMAL can freeze the
  screen on the record from before autoset.

#### Flags

Flags describe one pass only. `F_ALIAS`, `F_TB_FROM_NONE`,
`CF_FROM_NONE_RANGE` and a `CF_OFF_CENTRE` seen part-way are set on the pass
that moves, and they are absent from the terminal `out`. `SCOPE_WHY_AUTO_ALIAS`
is therefore reachable only if the binding keeps `as_hist` (4 B, above).

**RAM for the binding:** 45 B static, or 49 B with the history (table above).
Stack only for `in`/`tmp` on the display task and `o` on the input task. The
module itself: `scope_autoset.o` 4323 B text, **0 data, 0 bss** (ARM `-Os`,
measured on this branch's head).

### Found on the way: `scope_freq` hang (separate commit)

The closed-loop tests drive slow signals through fast timebases. A record
holding < 1 cycle puts the spectral peak in bin 1; `analyse()` then took
`sqrtf()` of bin 0's raw (negative) real part, NaN propagated into the
harmonic comb and the loop never ended. Reproduced directly (0.14-period sine,
`peak=1 re0=-5.76 a=nan`). The Freq badge runs this on every live record, so
the shipped image can stall its display task on a slow signal at a fast
timebase. Fixed (`fft_re[0] = 0`, plus an `fbin > 0` guard), regression test
with a SIGALRM watchdog; bench fixtures unchanged (63/9 and 52/8, 0 wrong).

What a stall does on the unit depends on the image. This is from code, not
observed:

- **Guest images** (including `guest-coldtrace-crumbs`) never start the
  watchdog (`main.c:1126-1129`). A spinning display task (prio 1) is never
  reset, so the screen freezes until a power cycle.
- **Non-guest images:** the 500 ms health timer runs in the timer service task
  at the top priority (`main.c:1112-1116`; `configTIMER_TASK_PRIORITY`
  `include/FreeRTOSConfig.h:53`), so it keeps running while the display
  spins. The display's check-in (`main.c:583`) stops, so after
  `HEALTH_DEADLINE_MS` 2000 (`watchdog.h:25`) the monitor stops feeding the
  ~3 s FWDGT (`watchdog.c:40-53`). Expect a reset about 3-5 s after the
  freeze.

### Verified on host

`make test-scope-autoset` PASS: the closed loop through the firmware's own
`scope_measure` and `scope_freq`, plus direct-drive cases. Mutants A1-A16 (the
implementer's) were all caught. The review then found seven independent
single-line mutants that survived. Each now has a test that fails on it (FAIL
lines in brackets; scratch copy, `build/` deleted before every make):

| Mutant | Change | FAIL lines |
|---|---|---|
| A17 (Ab) | trigger record code = mean instead of `(min+max+1)/2`, caught by a 10% duty square plus the ±4 tolerance tightened to ±2 | 1 |
| A18 (Ad) | "partial period" = `cycles < 1`, caught by a one-crossing record | 1 |
| A19 (Ae) | rails counted over the record head, caught by zeros in the head (`hw.head_junk`) | 3 |
| A20 (Af) | both-rails two-range step disabled | 1 |
| A21 (Ah) | `F_NO_FREQ` never set | 1 |
| A22 (Aj) | hysteresis tier clause dropped | 2 |
| A23 (Ak) | reg > 255 saturation disabled, so the code wraps low | 3 |
| A24-A26 | `scope_autoset_trigger_level()` never flags / offers a level for a CH2 source / flags everything | 2 / 1 / 3 |

Two notes on these:

- **Aj was not caught by the first test written for it.** A PROVISIONAL
  in-band start with a MEASURED code also in band ends on the MEASURED code
  either way, because the two-code look re-chooses afresh. The clause only
  matters when the frequency is already verified on arrival at a PROVISIONAL
  in-band code. `test_verified_provisional_code_still_yields` builds exactly
  that: a 4% estimate drift across a band edge.
- **Ah and Ak still pass `test-scope-why`**, since that suite builds its
  `out` structs by hand. They are caught by `test-scope-autoset`.

### Hardware verification (pre-registered)

| Check | Procedure | Prediction |
|---|---|---|
| H8.1 1 kHz sine, 1 Vpp, from r9 / 0x08 | Kode Dot or JDS into CH1, AUTO | DONE in <= 6 passes; CH1 r4 (`~` on the label, PROVISIONAL); 0x0D (125 kS/s, 2.56 periods on screen); trigger marker mid-swing |
| H8.2 2 Vpp 1 kHz | same | r5 (MEASURED) chosen over r4 |
| H8.3 50 Hz square 5 Vpp from 0x0B | same | slow-code look at 0x12, then r6 / 0x11, DONE |
| H8.4 nothing connected | AUTO | NO SIGNAL, ranges and timebase back to what they were |
| H8.5 100 kHz from 0x10 | same | must NOT settle at 0x10 (80 Hz alias); ends on 0x07/0x08 with `F_ALIAS` |
| H8.6 real offset | a 0.3 Vpp sine with the channel NOT centred (skip `fpga scope center`) | either DONE on a non-railing range, or CLIPPED with `CF_OFF_CENTRE` — never DONE on a railed record |
| H8.7 the hang | Freq badge on: 1 kHz sine at 0x08 on the pre-fix image vs this one | pre-fix `guest-coldtrace-crumbs`: the screen freezes and stays frozen (no watchdog in guest builds, `main.c:1126-1129`); a pre-fix non-guest image would instead reset ~3-5 s after the freeze. Fixed image: badge shows `--`, screen live |

The simulator assumes ranges 0-3 read 255 (EXP-11), table gains exact on
MEASURED rows, +/-1 count noise, a decimating (not averaging) front end at
slow codes — the last is **NONE (not known)**; the slow-code look is ordered
after the range search so an averaging front end cannot hide a fast signal
behind it.

---

## Item 10 — "why not?" (`src/ui/scope_why.{c,h}`)

### What it does

A cause enum (`scope_why_t`, 40 causes), a const two-line text per cause
(<= 38 chars per line, ASCII, <= 316 px in font_small measured with the real
glyph advances), and pure classifiers that look at exactly the state the
renderer used. Popup titles for AUTO fit the 200 px popup in font_large.
`scope_why.o` 3414 B text, **0 data, 0 bss**.

### Every marker on the screen today, and its classifier

| Marker | Where (base `79fc800`) | Causes | Call |
|---|---|---|---|
| V/div `--` / `~` | `status_bar.c:129/158`, popups `input_handler.c:586/661` | CAL_NONE, CAL_PROVISIONAL, (x10 plain: PROBE_RATIO) | `scope_why_vdiv(ch, range, probe)` |
| `H=--` / `H=~` | `status_bar.c:148-150` | RATE_NONE, RATE_PROVISIONAL | `scope_why_timebase(code)` |
| Freq `--` | `scope_ui.c:536-565` | CH_OFF, NO_CAPTURE, RATE_MISMATCH, RATE_NONE, FREQ_NO_PEAK, FREQ_FEW_PERIODS, FREQ_NOT_SHARP (answered: OK / RATE_PROVISIONAL) | `scope_why_freq(have1, ss->ch1.enabled, ss->timebase_idx, fpga_acq_rate_idx_get(), fe, &fr)` |
| Per `--` / `Nsmp` | `scope_ui.c:605-624` | the Freq cause for `Nsmp`; TOO_SMALL / FEW_CROSSINGS for `--` | `scope_why_period(have1, en, freq_hz > 0, freq_why, &m1)` |
| Vpp / Vrms / CH2pp `--` / `Ncnt` | `scope_ui.c:569-633` | CH_OFF, NO_CAPTURE, CAL_NONE, CLIPPED, CAL_PROVISIONAL, PROBE_RATIO | `scope_why_amplitude(have, en, ch, range, probe, scope_why_record_clipped(buf, FPGA_ADC_BUF_SIZE))` |
| Duty `--` | `scope_ui.c:590-598` | TOO_SMALL | `scope_why_duty(have1, en, &m1)` |
| cursor `dt=Nsmp`, `1/dt=--`, `dV=Ncnt`, `dV=Npx`, `~` | `scope_ui.c:1351-1405` | RATE_NONE, CURSOR_SAME_COL, CAL_NONE, CURSOR_NO_SCALE, RATE/CAL_PROVISIONAL, PROBE_RATIO | `scope_why_cursor(&reading, dx, probe)` |
| FFT `pk bin N  --`, axis `--` | `scope_ui.c:2382-2388, 2606` | RATE_MISMATCH, RATE_NONE | `scope_why_fft(ss->timebase_idx, fpga_acq_rate_idx_get())` |
| `SPI3:-- n` | `scope_ui.c:2087` | SPI3_TIMEOUT | constant |
| `DEMO` / `DEMO trace` | `scope_ui.c:1177-1245, 643-648` | DEMO | constant |
| `... NOT SET` | `input_handler.c:568/643, 588/663, 758/837` | NOT_APPLIED | constant |
| `Trig %+d  code %u` | `input_handler.c:568/643` | NO_OFFSET_CAL (why it is in codes) | constant |
| AUTO result | item 8 | 19 AUTO causes by status and flag priority | `scope_why_autoset(&out)`, title `scope_why_autoset_title(st)` |

Meter `---` / `OL` / `ERR` are the meter leaf's.

### Binding (intended)

- **OK on a selected value** (UX proposal §1.4, §4): the binding agent owns
  focus/selection. On OK over a badge or label, draw `scope_why_line(w, 0)` and
  `scope_why_line(w, 1)` in font_small in a 320 x ~30 box (the 200 px
  font_large popup is too narrow for 38-char lines). `SCOPE_WHY_OK` means
  "nothing to explain" — show nothing or the value's source.
- **Freq badge state:** keep **1 byte** `static uint8_t freq_why` updated every
  frame from the same `scope_freq_estimate()` call (`scope_ui.c:536-547`), so
  the reason survives the 8-frame hold. That is the only RAM this item needs.
- **AUTO:** popup `scope_why_autoset_title(st)`; OK on it (or a second line)
  shows `scope_why_autoset(&out)`.
- The badge legend `"cnt=ADC raw  --=no tb/cal"` (`scope_ui.c:643`) can become
  `"OK: why"` once selection exists.

### Found on the way (reported, not changed — other files)

1. **Freq / Per / cursor dt trust the display code even when the FPGA is not
   running it.** When `fpga_apply_timebase()` fails, `input_handler.c:746-758`
   (and `:825-837`) has already moved `ss->timebase_idx`, so the H= label, the
   Freq badge, Per and cursor dt all use a rate that is not in force (a 2-2.5x
   error per step). The FFT refuses on exactly this (`scope_ui.c:2382-2388`);
   the badges do not. `scope_why_freq()` reports RATE_MISMATCH when given both
   codes, even when the badge printed a number. Its text, "Display and FPGA
   timebase differ / Hz from the shown rate is not valid", is true whether or
   not the badge refuses; it was reworded after review, because the first
   version claimed a refusal the badge does not make. The binding should still
   either revert `timebase_idx` on failure or refuse Hz on a mismatch, as the
   FFT does.
2. **Vpp on a clipped record is a lower bound printed as a plain number.**
   `scope_why_amplitude()` explains it (CLIPPED); refusing or marking it
   (`>1.23V`) is a display decision for the binding.
3. **Below ~3 bins the sharpness gate cannot fail.** The harmonic comb's
   +/-1-bin windows tile the whole spectrum when the fundamental bin is under
   3, so sharpness reads 1.00 even under heavy noise (measured: 2.6 cycles,
   +/-30 counts noise, 1.00). MIN_BIN = 4 is the only protection there; at
   4-6 bins the gate is weakened (3/bin coverage). For the Freq owner.

### Verified on host

`make test-scope-why` PASS: text limits and per-cause unique keywords; the
classifier agrees with the marker the real formatter printed for every
(channel, range, probe), every timebase code, every cursor case; the freq
causes reproduced on real `scope_freq_estimate()` refusals (flat, 0.15 period,
2.6 cycles, broadband noise). Mutants W1-W9 are all caught (list in the test
header). W10 was added after review: `scope_autoset_trigger_level()` never
flagging an unreachable code is now caught here as well, through the helper
the binding uses.

Two texts were reworded after review because they claimed more than the code
does:

- `AUTO_NO_SIGNAL` line 2 is now "Flat on the ranges and timebases tried". It
  was "every range and timebase", but autoset tries the current range, one
  jump to the most sensitive range, and one slow code.
- `RATE_MISMATCH` line 2: see item 1 above.

### Hardware verification

Nothing here touches hardware. What needs the unit: that each documented
trigger produces the marker the classifier assumes — e.g. H10.1 at code 0x03
the H= label reads `--` and OK gives "Rate not measured at this timebase";
H10.2 a 1 kHz sine at 0x08: Freq `--`, OK gives "< 4 periods in record";
H10.3 range 2: Vpp `Ncnt`, OK gives "No cal for this range (tier NONE)".
Screenshots via `scripts/screenshot.py` on a HELD screen.
