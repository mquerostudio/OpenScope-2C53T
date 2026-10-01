# UX phase 1 — leaf `scope-logic`: integration note

Branch `ux/leaf-scope-logic` (base `integration/2026-10-01`, `79fc800`).
Items 5 (probe x1/x10), 8 (AUTOSET) and 10 ("why not?") of
`UX/propuesta-ux-2026-10-02.md` §8, as **pure, host-tested modules**. None of
them touches `scope_ui.c`, `input_handler.c`, `status_bar.c`, `settings_ui.c`,
`main.c` or `scope_state.*`: the binding agent wires them. This note is the
list of call sites for that work.

Tiers used below: **MEASURED** (bench evidence cited), **PROVISIONAL**
(evidence partial), **NONE** (assumption, not measured here).

**Summary for the integrator.** Four commits: item 5 (`scope_probe`), a
`scope_freq` hang fix found by the item 8 tests, item 8 (`scope_autoset`),
item 10 (`scope_why`). `guest-coldtrace-crumbs`: text 626164 (+112 vs
626052), data 8 (+0), bss 226608 (+0) — **0 B of RAM**; the +112 is the cursor
dV going through the probe and the `scope_freq` guard. The new modules are
dropped by `--gc-sections` until called: when bound they add about 814 +
4245 + 3400 B of flash and 0 B of data/bss, plus what the binding keeps: 20 B
autoset session + run state, 1 B `freq_why`. Gate: `python3
scripts/run_tests.py --strict` with the binaries built and the local stock
image linked: 19/19 suites, 271 tests, 0 failures, 6 skips (all
`test_openscope_host.py`: the `mcp` SDK is not installed for any Python here;
not installed, as that is a download). Not one line ran on hardware.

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
P8 no-cal label `0mV` (27), P9 negative zero (1).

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
  **Aliases:** a frequency is not settled on until seen at two codes (one look
  from the next slower MEASURED code, then back); a frequency that changes
  with the code, or an A->B->A choice, triggers one re-measure at the fastest
  MEASURED code (`F_ALIAS`); a second bounce keeps the code (`F_TB_BOUNCE`).
  All channels flat: one look at ~2.5 kS/s (0x12) before NO SIGNAL — a 50 Hz
  square is a flat line in a 205 us record.
- **Trigger** (DONE/CLIPPED only, from the final record): source = that
  channel, level = its mid-level `(min+max+1)/2` in record counts, reg 0x08 =
  mid + 28 (EXP-55/56; `FPGA_ADC_OFFSET` `fpga.h:157`). CH2 source sets
  `F_TRIG_SOFT_ONLY`: reg 0x08 was measured on CH1 only (`scope_ui.c:1010-1016`),
  so only `trigger.source` should change.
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
```

### Binding (intended call sites)

1. **`input_handler.c:397-440`, BTN_AUTO, `MODE_OSCILLOSCOPE` and
   `scope_view == SCOPE_VIEW_TIME`:** do not run it here. Post a request
   (e.g. a new `DCMD_AUTOSET` in `ui.h`, or a flag) to the display task,
   because `scope_autoset_chan_from_record()` calls `scope_freq`, whose 12 KB
   scratch is not reentrant (`scope_freq.c:16-21`) and is already used by the
   Freq badge on the display task. Leave the FFT branch as it is.
2. **Display task (`main.c` loop), on the request:** `static
   scope_autoset_session_t as;` (20 B) and a small run state (pass active,
   generation stamp). `scope_autoset_begin(&as, ss->ch1.vdiv_idx,
   ss->ch2.vdiv_idx, fpga_acq_rate_idx_get())`; set `ss->trigger.mode =
   TRIG_AUTO` for the duration (NORMAL with a stale level would starve the
   next pass of a record); stamp `g = fpga_acq_frame_generation()`.
3. **Each time the generation has advanced by >= 2 commits past the stamp**
   (the first commit after a change may have been in flight; at 0x14 a
   record is ~2 s plus the ~189 ms hold, EXP-53): fill `in.ch[n]` with
   `scope_autoset_chan_from_record(fpga_get_chN_buf(), FPGA_ADC_BUF_SIZE,
   ss->chN.enabled, ss->chN.vdiv_idx,
   scope_timebase_sample_rate(fpga_acq_rate_idx_get()), &in.ch[n])` (inside
   the same generation-retry loop the badges use), `in.tb_code =
   fpga_acq_rate_idx_get()`, `in.tables = NULL`; `st =
   scope_autoset_step(&as, &in, &out)`.
4. **Apply:** for each channel whose range changed, `ss->chN.vdiv_idx = r;
   fpga_apply_vdiv(n+1, r)`; if the code changed, `if
   (fpga_apply_timebase(code)) ss->timebase_idx = code; else` stop with "NOT
   SET". On DONE/CLIPPED with `trig_valid`: `ss->trigger.source =
   out.trig_source`; unless `F_TRIG_SOFT_ONLY`, `lv =
   scope_autoset_level_for_code(out.trig_reg_code,
   fpga_trigger_code_from_level, &exact); ss->trigger.level = lv;
   fpga_apply_trigger_level(lv)`. Restamp the generation.
5. **Feedback:** popup "AUTO n/8" while `AGAIN`; the final popup and the
   OK-on-value "why" text come from item 10
   (`scope_why_autoset()`).
6. Add `_Static_assert((int)FPGA_ADC_OFFSET ==
   -SCOPE_AUTOSET_TRIG_OFFSET_CODES, ...)` in a file that sees both headers.
7. **Flags describe THIS pass only.** `F_ALIAS`, `F_TB_FROM_NONE`,
   `CF_FROM_NONE_RANGE` (and an `CF_OFF_CENTRE` seen mid-way) are set on the
   pass that moves and are absent from the terminal `out`, so
   `SCOPE_WHY_AUTO_ALIAS` is only reachable if the binding keeps a running OR
   of `flags` / `ch_flags` across passes and hands that to
   `scope_why_autoset()`. Do that if the history should reach the why text
   (4 bytes).

RAM for the binding: 20 B session + a few bytes of run state. The module
itself: `scope_autoset.o` 4225 B text, **0 data, 0 bss**.

### Found on the way: `scope_freq` hang (separate commit)

The closed-loop tests drive slow signals through fast timebases. A record
holding < 1 cycle puts the spectral peak in bin 1; `analyse()` then took
`sqrtf()` of bin 0's raw (negative) real part, NaN propagated into the
harmonic comb and the loop never ended. Reproduced directly (0.14-period sine,
`peak=1 re0=-5.76 a=nan`). The Freq badge runs this on every live record, so
the shipped image can stall its display task on a slow signal at a fast
timebase. Fixed (`fft_re[0] = 0`, plus an `fbin > 0` guard), regression test
with a SIGALRM watchdog; bench fixtures unchanged (63/9 and 52/8, 0 wrong).

### Hardware verification (pre-registered)

| Check | Procedure | Prediction |
|---|---|---|
| H8.1 1 kHz sine, 1 Vpp, from r9 / 0x08 | Kode Dot or JDS into CH1, AUTO | DONE in <= 6 passes; CH1 r4 (`~` on the label, PROVISIONAL); 0x0D (125 kS/s, 2.56 periods on screen); trigger marker mid-swing |
| H8.2 2 Vpp 1 kHz | same | r5 (MEASURED) chosen over r4 |
| H8.3 50 Hz square 5 Vpp from 0x0B | same | slow-code look at 0x12, then r6 / 0x11, DONE |
| H8.4 nothing connected | AUTO | NO SIGNAL, ranges and timebase back to what they were |
| H8.5 100 kHz from 0x10 | same | must NOT settle at 0x10 (80 Hz alias); ends on 0x07/0x08 with `F_ALIAS` |
| H8.6 real offset | a 0.3 Vpp sine with the channel NOT centred (skip `fpga scope center`) | either DONE on a non-railing range, or CLIPPED with `CF_OFF_CENTRE` — never DONE on a railed record |
| H8.7 the hang | Freq badge on: 1 kHz sine at 0x08 on the pre-fix image vs this one | pre-fix: the screen can freeze (display task spinning); fixed: badge shows `--` |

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
`scope_why.o` 3400 B text, **0 data, 0 bss**.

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
   codes; the binding should also either revert `timebase_idx` on failure or
   refuse Hz on mismatch like the FFT.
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
2.6 cycles, broadband noise). Mutants W1-W9 all caught (list in the test
header).

### Hardware verification

Nothing here touches hardware. What needs the unit: that each documented
trigger produces the marker the classifier assumes — e.g. H10.1 at code 0x03
the H= label reads `--` and OK gives "Rate not measured at this timebase";
H10.2 a 1 kHz sine at 0x08: Freq `--`, OK gives "< 4 periods in record";
H10.3 range 2: Vpp `Ncnt`, OK gives "No cal for this range (tier NONE)".
Screenshots via `scripts/screenshot.py` on a HELD screen.
