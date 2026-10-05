# UX phase 1, piece 22: the multimeter (leaf `meter`)

Branch `ux/leaf-meter`, based on `integration/2026-10-01` (`79fc800`). Design
doc section 5 (`UX/propuesta-ux-2026-10-02.md`) and the meter section of
`UX/ui-map-2026-10-02.md`.

This leaf does four things:

1. puts every meter function in the `guest-coldtrace-crumbs` image;
2. tags each function on screen with what is on record about it;
3. adds a REL model and the API a key binding needs;
4. fixes the meter screen defects that were still present.

It does not touch any key binding. The binding work calls the API listed in
section 4.

**Review round (2026-10-02).** An adversarial review found two majors and six
minors; section 7 lists each one and what changed. In short: the screen fixes
now live in pure, host-tested code (`meter_stats.c`, plus additions to
`meter_rel.c` and `meter_tier.c`); the LEFT/RIGHT must-have was wrong (see
section 4) and is replaced by `meter_ui_change_function()`; the 1.5 s
"recently painted" heuristic is gone; and the DCV bar scale and reason text no
longer advertise an unchecked range.

## 1. `FPGA_METER_SUBMODES` in `guest-coldtrace-crumbs`: yes

**Decision.** `-DFPGA_METER_SUBMODES=1` is added to `guest-coldtrace-crumbs`
only. `guest-coldtrace`, the release image, is unchanged.

**Why it is safe.** The Makefile's own 4-step acceptance list for the flag is
about one risk: the frontend is shared, so a meter visit could break the
scope. That risk has been checked on two units:

| Acceptance step | Evidence | Unit, code |
|---|---|---|
| 1. Scope captures | EXP-24: `SPI3 OK` 875 → 923. EXP-28: 15.7/s | #1, pre-#33 |
| 2. DCV reads correctly in meter mode | EXP-26: commanded `05 0C` reads 1.6144 V; auto mode read 1.6158 V (−0.088 %) | #1 |
| 3. Function posture differs | EXP-24: the `gpio scan` diff is non-empty for Ω, Continuity and Diode, and was empty before the flag | #1 |
| 4. Scope after a meter visit | EXP-24: the restore diff is empty after Diode (the most disruptive function), counter climbing. EXP-28: 16.0/s, and CH1 tracks a 0.5 to 3 Vpp sine linearly | #1 |
| 4, current transition code | EXP-205 §5f: 15.3 → 14.2/s, 0 timeouts. 8/8 scope→meter entries confirmed after the TE/RE fix | #2, post-#33 |

**What it costs.** No RAM: an `nm` diff of crumbs with and without the flag
shows identical RAM symbols. About 0.7 KB of code. Section 6 has the numbers.

**What is NOT on record.** These gaps remain, and are why the tags exist and
why `guest-coldtrace` stays unchanged:

- The current transition (PC11 restart, wait for the SoC, confirmed selector)
  has never been driven from the buttons. Every bench run used `mode meter N`
  from the shell, which calls the same function from the USB task.
- No post-#33 meter run exists on unit #1 or unit #3. EXP-29 and EXP-30 ran
  that image on unit #1, but only for scope work.
- No reading has ever been taken in AC volts, the four current functions,
  diode, or with a thermocouple.
- So the README's fold criterion ("becomes the default once validated on
  ours") is still open for `guest-coldtrace`.

The comment on the `guest-coldtrace-meter` target now records all of this
next to the flag it guards.

## 2. What the screen says about each function

`src/ui/meter_tier.c` holds this table, with the citations next to it.
`make test-meter-tier` pins it.

| # | Function | Tag | Evidence |
|---|---|---|---|
| 0 | DC Voltage | (none) | #1: 1.6158 V auto and 1.6144 V commanded, on a 1.61 V cell (EXP-23, EXP-26). #2: 3.862 V Li cell through this decoder (EXP-205). #3: 3.292 V on a 3V3 rail (EXP-60, read on the unit itself). These are cells, not a reference, and they span 1.6–3.9 V only: the reason text is `Checked 1.6-3.9V cells only; no ref DMM`. |
| 1 | AC Voltage | UNVERIFIED | Word accepted, frame seen (EXP-205 5c). No AC source ever applied. |
| 2–5 | DC mA, DC A, AC mA, AC A | UNVERIFIED | Words accepted, frames seen. No current source ever applied (EXP-205 6.2). |
| 6 | Resistance | (none) | #2 through this decoder: 0.17 Ω, 2.169 kΩ, 9.929 kΩ, 297.8 kΩ (EXP-206). #1 hand-decoded: 10 kΩ → 9.775 kΩ (EXP-27). ±5 % parts. |
| 7 | Continuity | (none) | #2: short → 0.17 Ω, 2.2 kΩ → OL (EXP-206). One unit. |
| 8 | Diode | NOT DECODED | Word accepted. The decoder rejects the frame (`reject=1`, EXP-206 §4), so the screen can only show `---`. |
| 9 | Capacitance | (none) | #2: 10 nF → 9.64 nF, 10 µF → 9.70 µF (EXP-206). One unit. |
| 10 | Temperature | UNVERIFIED | Open probes read 28–30 C, which is the SoC's internal sensor (EXP-205). No thermocouple ever attached. |

**DC volts outside 1.6–3.9 V.** Two things are open, and the screen does not
pretend otherwise:

- **Above 10 V.** `docs/specs/README.md` lists "DCV >10 V | S1 (known-wrong)".
  CLAUDE.md (2026-06-05) says live 32 V frames now render 31.96 V, but the
  only decode above 10 V on record is a host fixture
  (`test_meter_data.c`, `dcv_live_32v`) with no known source cited
  (`meter_stock_multiplier_tables_2026_06_05.md` lists it as a decode
  example). This leaf does not settle which document is right.
- **The 0.2 V class.** A 0.200 V source decoded as 0.4366 V on unit #1
  (`live_dmm_visual_validation_2026_06_05.md`). That frame now fails closed
  to `---` (`dcv_live_0200_bare_class_bit_fails_closed`).

The tier stays per function (no per-reading tag), the reason text names the
checked band, and the DC volts bar scale is 10 V instead of 20 V, so the
scale does not advertise the open range. A reading above 10 V pegs the bar.
Hardware item 13 is the measurement that would settle it.

**Where the tags appear.** In the Full layout the tag sits in the top
indicator row, after REL and HOLD. In Chart and Stats it sits on rows 45–57.
That is the free band between the compact reading and the first content row.

**Builds without the flag.** In a warm-handoff build without
`FPGA_METER_SUBMODES`, such as `guest-coldtrace`, every function except DC
volts shows `NOT IN BUILD`. The menu should grey those out
(`meter_ui_submode_available()`).

**Two calls were conservative choices:**

- **Temperature is UNVERIFIED, not untagged.** The function exists to read a
  thermocouple, and that path has never been exercised. A plausible ambient
  reading from the internal sensor does not check it.
- **The Continuity badge never claims SHORT from a number.** This is the
  advisor's one point I did not take; it is ambiguous, so I took the
  conservative side. The rule is:
  - **OPEN** is shown only on OL, which is the SoC's own above-threshold answer.
  - **SHORT** is shown only on the stock continuity marker.
  - **A plain number gets no badge.** The SoC's threshold is unmeasured. DMM
    chips commonly show a resistance well above their beep threshold in this
    function, so "a number means short" would be an invented threshold.

  The old code drew **OPEN next to 0.17 Ω**. That frame is now a test fixture.

## 3. Screen fixes (`src/ui/meter_ui.c` and the pure models it calls)

| Defect (source) | Before | Now |
|---|---|---|
| Function index (ui-map §3; design doc §5) | `N/10` over 11 functions; Capacitance and Temperature both printed `10/10` | `1/11` … `11/11` (`meter_submode_index_text`, tested) |
| `>` arrow covered (ui-map §3, v0.4.0 screenshot; design doc §5) | DCV/ACV drew the arrow, then cleared the unit area over it | Arrows are drawn after the unit area. A unit wider than 60 px (`MOhm`) drops to `font_medium`, so it never runs under the arrow |
| Invisible "AUTO DMM" (design doc §5; ui-map §1) | Popup only drawn on the scope screen; meter redraw suspended during the scan with nothing on screen | `AUTO SCAN` banner, painted by the `DCMD_DRAW_METER` that AUTO already sends; it stays up until the scan ends |
| Silent transition | `---` for ~1.4 s after every function change with no reason given | `SWITCHING` banner while `fpga_meter_transition_busy()`. The 1 s heartbeat (`meter_screen_needs_periodic_redraw`) takes it down even if no reading follows |
| Meter fragments over another mode's screen (found here; a consequence of the flag) | On MENU into the meter, the transition's `meter_data_invalidate()` bumps `display_update_count`, so main.c draws the meter while the LCD still shows the previous mode. The draw is partial, because the retained state is from the last visit | Every draw while a transition runs, and the first draw after a banner, repaints the whole content area. No timing heuristic: the first version used "painted in the last 1.5 s", which leaving and cycling MENU back within 1.5 s defeated (review). Cost: a function change inside the meter already cleared fully once; it now also clears fully on the 1 s heartbeat draw during the transition and on the first draw after the banner, so two more blanks per ~1.4 s change (about one per second on a 5 s wake timeout), on a screen that shows `---` and SWITCHING anyway. Real fix: the MENU reorder in section 4 |
| "Auto Range" only when true (design doc §5; ui-map §7) | `Auto DCV`, `Auto 20kOhm`, `Auto 200mA`, `200 Ohm`, `Thermo` | `Auto` where the SoC picks the range: no range word exists in the word table and none is sent, and the bands visibly move (EXP-206). No range block for Continuity, Diode or Temperature. The `status_bar.c` literal is the binding's (section 4) |
| Bar label (ui-map §3) | DCV/ACV printed `Auto` over a fixed 20 V / 200 V scale; the fill was `reading.value` over a fixed number whatever its unit (the decoder's `bar_fraction`, and the REL/HOLD path), so 0.17 Ω filled the 20 kΩ bar as if it were 0.17 kΩ | Label = scale (`10V` for DCV, see section 2; `200V`, …). The fill is converted into the bar's unit: `meter_bar_fraction()` in `meter_rel.c`, host-tested |
| Continuity badge (found here; EXP-206 frames) | `OPEN` beside 0.17 Ω | SHORT, OPEN or nothing, as in section 2 |
| MIN/MAX/AVG in mixed units (found here) | Short (0.17 Ω) then 10 kΩ printed `MIN 0.17 kOhm`. OL, `---` and ERR (value 0.0) dragged MIN to zero, which is wishlist T1 #3, the stock defect. After 10 000 readings AVG re-normalised to one sample, so the next reading weighed one half | `meter_stats.c`, host-tested. Readings accumulate in the family's base unit; only live numbers count; AVG is a running mean. All statistics print in one unit, the unit of the finest-resolution reading (stepped up only if a value would not fit): MIN and MAX at the resolution of the reading that set them, P-P at the coarser of the two, AVG at the finest. Short and 10 kΩ, in either order: `MIN 0.17`, `MAX 9924`, unit `Ohm`. The first version used the first reading's unit, which printed the short as `0.000 kOhm` when the session started on the resistor (review) |
| HOLD | Held value printed with 2 truncated decimals under the live unit | Held with its own unit and decimals. Its stability threshold used `prev × 0.5 %` with a 0.001 floor, so a negative reading always got the floor; it now uses the magnitude of `prev` |
| Fuse layout (ui-map §6) | `reading.value` passed as mV whatever its unit: a DCV reading in V was 1000× low, a Resistance reading was used as a voltage drop | Live DC volts only, converted to mV: `meter_fuse_input_mv()` in `meter_rel.c`, host-tested (AC volts and Diode readings are in V too, and are refused). Otherwise the screen says `Needs a live DC Voltage reading` |
| LEFT/RIGHT landing on functions this build cannot select | `(meter_submode + 1) % 11` | `meter_submode_step()` in `meter_tier.c`, host-tested; `meter_ui_change_function()` uses it |
| Header comment | "3 layouts" | 4 layouts |
| Dead fake data | `demo_value` / `demo_bar_pct` columns (`13.82`, `120.3`, …) never read | Removed |

Already fixed upstream before this leaf, and confirmed present in the code:
the title/label collision, "Not in this firmware build" in the wave panel,
and the debug label (dev_plan 2026-09-22, lines 143–158).

## 4. API for the key and menu binding

Everything below is declared in `src/ui/meter_ui.h`. The pure models are in
`meter_rel.h`, `meter_stats.h` and `meter_tier.h`. None of these calls draw,
and only `meter_ui_change_function()` blocks (it runs the transition, as
LEFT/RIGHT do today). Send `DCMD_DRAW_METER` after each one, as the meter
keys do today.

| Call | Purpose |
|---|---|
| `meter_rel_result_t meter_ui_rel_toggle(void)` | The REL key. Turns REL on at the live reading, or off. Refuses with `METER_REL_NO_READING` (`---`, OL, ERR, a settling frame) or `METER_REL_NOT_HERE` (Continuity, Diode) |
| `meter_ui_rel_rezero()`, `meter_ui_rel_clear()`, `meter_ui_rel_active()` | Re-zero, off, and state query. REL also clears itself when the function changes |
| `const char *meter_rel_result_text(r)` | Popup text: `REL on` / `REL off` / `REL: no reading` / `REL: n/a here` |
| `bool meter_ui_submode_available(s)` | Whether the menu offers the function (false = grey) |
| `const char *meter_ui_submode_tag(s)` | `""` / `UNVERIFIED` / `NOT DECODED` / `NOT IN BUILD` |
| `const char *meter_ui_submode_why(s)` | One line (≤ 40 chars) for "why?" |
| `const char *meter_ui_range_text(s)` | `Auto` or `""` |
| `uint8_t meter_ui_step_submode(from, ±1)` | Next or previous available function, wrapping |
| `meter_fn_key_t meter_ui_change_function(±1)` | The function key. Refuses with `AUTO_RUNNING`, `BUSY`, `STALE` or `NO_OTHER`; otherwise steps, resets MIN/MAX/AVG and runs the transition (**blocks** ~1.4 s, up to ~5 s on a wake timeout) |
| `const char *meter_fn_key_text(r)` | Popup for a refused key: `AUTO scan on` / `Switching...` / `Only DCV built`; `""` for a dropped repeat |
| `void meter_ui_transition_done(void)` | Call after any transition the binding runs itself (MENU into the meter) |

**Status 2026-10-05: bound** (branch `ux/bind2-c`). The key map is the pure
`meter_key_plan()` in `src/ui/meter_keys.c` (host-tested by `make
test-meter-keys`, part of `test-meter`), and `input_handler.c` `meter_key()`
executes it: LEFT/RIGHT = `meter_ui_change_function(±1)` (skips NOT IN BUILD;
refusals pop up `meter_fn_key_text()`), PRM = REL, TRIGGER = HOLD, OK = next
view, SELECT = clear stats / fuse page, UP/DOWN = fuse rating (Scan: UP
raises the threshold), MENU = menu, AUTO and SAVE unchanged. Popups are
visible over the meter (`mode_popup.h`; the reading holds still under one),
the info bar shows the function name plus a per-view hint (`meter_key_hint`;
no more literal "Auto Range" / "<L/R>"), and the Full view prints the
"TAG: why" line for tagged functions. MENU into the meter (review fix
2026-10-05): `menu_tree.c` `enter_mode_hooks` only marks the entry owed;
`input_handler.c` queues the repaint and then runs
`meter_ui_enter_function()`, which waits (pure `meter_entry_step()`, 20 ms
poll with health check-ins, bounded at 12 s; on a timeout no transition
runs), runs `fpga_set_meter_mode(meter_submode)` and calls
`meter_ui_transition_done()` on every path. A settings reset with the meter
current goes through the same function. Tested by `make test-meter-tier`
(timeline replay, three broken waits) and `scripts/test_meter_entry_glue.py`
(the call sites, as text, with mutations). The call-site text below is the
original proposal, kept for the record.

### Intended call sites

**REL key.** I propose **PRM** in meter mode. Today PRM does nothing in the
meter (`input_handler.c:445`, the `BTN_PRM` case, which sits inside
`#ifdef FEATURE_FFT`). CH1, CH2 and MOVE are also unbound there. TRIGGER
stays HOLD, as the design doc asks.

```c
} else if (current_mode == MODE_MULTIMETER) {
    meter_rel_result_t r = meter_ui_rel_toggle();
    scope_show_popup(meter_rel_result_text(r)); /* visible once piece 17 lands */
    cmd = DCMD_DRAW_METER;
    send_cmd(dq, cmd);
}
```

The hint strip reads "PRM Rel". The REL tag on screen is drawn by
`meter_ui.c`. While popups stay scope-only, a refused REL shows up only as
"no REL tag appeared".

**LEFT/RIGHT, meter branch (`input_handler.c:681`, `:763`).** Must-have once
the flag is on. Replace the three lines
`meter_submode = …; meter_reset_minmaxavg(); fpga_set_meter_mode(meter_submode);`
with:

```c
} else {
    meter_fn_key_t r = meter_ui_change_function(+1);   /* -1 for LEFT */
    const char *t = meter_fn_key_text(r);
    if (t[0] != '\0') scope_show_popup(t);             /* once piece 17 lands */
}
send_cmd(dq, cmd);
```

Why this and not "drop LEFT/RIGHT while `fpga_meter_transition_busy()`", which
the first version of this note listed (and the review repeated): that check
never catches the input task's own queued keys.

- `fpga_set_meter_mode()` runs **in** the input task and blocks it for the
  transition: about 1.4 s (1380 ms on unit #2, EXP-205), up to about 5 s on a
  wake timeout (3000 ms wait + 200 ms settle + 5 × 300 ms selector tries,
  `fpga.c` `fpga_apply_meter_transition`).
- Meanwhile the scan ISR keeps queueing auto-repeats every 150 ms
  (`button_scan.c:216-223`) into the 15-deep queue, which carries no
  timestamps.
- The busy flag is cleared before the handler returns (`fpga.c:6732`), so when
  `main.c:752` dequeues the next RIGHT, `fpga_meter_transition_busy()` is
  already false.

`meter_ui_change_function()` therefore also drops a key that arrives within
300 ms (2 × the repeat interval) of the previous change's end: it was queued
during it. Held, RIGHT still steps, about once per transition + 0.3 s;
released, it stops after the change in progress. A deliberate second press
inside 300 ms of a change ending is dropped too. The gate is
`meter_fn_key_gate()` in `meter_tier.c`, host-tested with the queue replayed.

It also refuses during the AUTO scan (`AUTO scan on`). That task runs its own
transitions (`meter_autoselect.c:126-138`), and the transition is not
re-entrant: `meter_transition_busy` is a plain bool, and the transport
suspend/resume would interleave. Cancelling the scan first, as MENU does, is
not enough: `meter_autoselect_cancel()` only sets a flag, which the scan
polls every 100 ms between steps and never inside a transition, and on a
cancel while the meter is still the current mode the scan runs one more
transition back to the original function (`meter_autoselect.c:199-204`).

**MENU into meter (`input_handler.c:236-263`).** Must-have once the flag is
on. Three things, in this order:

```c
if (current_mode == MODE_MULTIMETER) {
    send_cmd(dq, DCMD_REDRAW_ALL);                 /* bars and screen at once */
    while (meter_autoselect_is_running() || fpga_meter_transition_busy())
        vTaskDelay(pdMS_TO_TICKS(20));             /* a scan left mid-way */
    fpga_set_meter_mode(meter_submode);
    meter_ui_transition_done();                    /* keys queued meanwhile are STALE */
}
```

- Today `fpga_set_meter_mode()` runs **before** `send_cmd(dq, DCMD_REDRAW_ALL)`.
  The transition's `meter_data_invalidate()` bumps `display_update_count`, so
  main.c paints the meter during those ~1.4 s while the status and info bars
  still show the previous mode. meter_ui.c repaints the whole content area in
  that case, so the result is coherent but the bars are wrong.
- The wait covers MENU out of the meter during an AUTO scan and back in
  within the scan: MENU's cancel is cooperative (above), so without it the
  input task's transition would run concurrently with the scan's. Worst case
  it waits for the scan's transition plus its revert, each ~1.4 s (up to
  ~5 s on a wake timeout).

**Menu ▸ Mode ▸ Meter functions.** For each `s`, show `meter_submode_name(s)`
and `meter_ui_submode_tag(s)`, greyed when `!meter_ui_submode_available(s)`.

**OK on the reading ("why?", design principle 4).** Pop up
`meter_ui_submode_why(meter_submode)`.

**Info bar (`status_bar.c:166-173`).** Replace the literal `"Auto Range"`
with `meter_ui_range_text(meter_submode)`. It returns empty for Continuity,
Diode and Temperature. The tag can sit at the same spot. Today the bar also
prints `<L/R>`; that remains true only if LEFT/RIGHT stay the function keys.

**AUTO in meter (`input_handler.c:397-410`).** The `AUTO DMM` popup is no
longer needed for visibility. `AUTO ERR` still has no on-screen form outside
popups.

**Stale button documentation.** `docs/button_manual.md:92` and `:256` still
say AUTO toggles REL in the meter (the ui-map lists them as stale). REL on
PRM, as proposed above, supersedes them; the docs pass should update both
rows to "AUTO: AUTO scan" and add "PRM: REL".

**main.c.** Nothing is required. Optionally, delete the
`meter_rel_enabled` / `meter_rel_reference` globals (`main.c:68-69`) when
main.c is next touched: they are only a mirror now, and nothing reads them.

## 5. Verified on host vs needs the unit

### Verified on host (no hardware)

- **`make test-meter`** (aggregate) is green. It includes `test-meter-rel`,
  `test-meter-tier` and `test-meter-stats`. All three run EXP-205/206 frame
  bytes through the shipped decoder (`meter_data.c`) and link the same
  objects the firmware does.
- **What the pure models pin, each with negative controls in-test** (broken
  variants that must be, and are, caught):
  - `test-meter-rel`: REL (arms on 0.0 with no reading; subtracts across
    units; two truncated decimals); a NORMAL reading is the only number (no
    result-class guard: the stock continuity marker, synthesized with
    test_meter_data.c's segment table, carries unit "Ohm"); the bar and the
    fuse input in their own unit (raw value over the scale; raw value as mV).
  - `test-meter-tier`: tiers (ignores the build; everything checked); the
    continuity badge (`not short = OPEN`; `any number = SHORT`); the DCV
    reason names its band; the function step (modulo-11 wrap); the
    function-key gate, replaying a held RIGHT's queue (refuse only while
    busy).
  - `test-meter-stats`: both orders of the EXP-206 short and 10 kΩ, OL in
    between, nF/uF, a cell then 31.96 V, a value too wide for the finest unit,
    a family change, a mean past 10 000 readings (the raw accumulator; the
    first-reading-unit rule).
- **Sed mutants of the shipped sources: 29, all red, each against a fresh
  build.** The review's three (fuse mV exponent; stats unit conversion; step
  without availability), re-applied as equivalents where that code now
  lives, and its surviving guard mutant (result class); 14 more over
  `meter_stats.c`, the key gate, the bar, the fuse input and the DCV reason;
  and the 11 of the first round (REL capture, delta and formatter; tiers, REL
  policy, badge, index), reconstructed from their descriptions (the original
  sed expressions are not on record) and run on this tree. Two of the 14
  survived at first (the stats model's own non-number guard; the fuse
  input's function check); a check was added for each, and both are red.
- **Builds.** `guest-coldtrace-crumbs` and `guest-coldtrace` build. In
  `python3 scripts/run_tests.py --strict`, `test_firmware_build.py` (its
  BuildSpecs: `make`, `make guest`, `make emu`, hwtest, bootloader, with the
  warning ratchet) passes 7/7; the gate prints 19/19 suites, 271 tests, and
  exits 1 only for 6 skips ("mcp SDK not installed (needs Python >= 3.10)").
- **`scripts/validate_dmm_goal.py --skip-live --skip-software`** passes,
  including the meter_ui.c submode-surface contract.

**Still untested on host: the glue in `meter_ui.c`.** Which view each draw
hands the models, the layouts, HOLD's capture, the full-repaint rule, and the
order of steps inside `meter_ui_change_function()` (it calls FreeRTOS and the
FPGA driver). Hardware items 2, 3, 9, 10, 11 and 12 are their checks.

### Not verified: needs the real unit

This list is pre-registered. Run it on unit #3 with crumbs + flag, using the
buttons, not the shell.

**Operator warnings until the binding lands** (input_handler.c still calls
`fpga_set_meter_mode()` directly). *Superseded 2026-10-05 for LEFT/RIGHT and
AUTO: the binding routes them through `meter_ui_change_function()`, which
refuses during the AUTO scan and drops keys queued during a change. The MENU
warning (leave and re-enter during a scan) still holds until
`enter_mode_hooks()` waits for the scan, binder A's file.*

- Do not hold or auto-repeat LEFT/RIGHT in the meter, except for item 3.
  Each queued key is one more transition: ~1.4 s each, up to ~5 s on a wake
  timeout, and MENU and POWER wait behind them in the queue.
- Do not press LEFT/RIGHT during an AUTO scan: that runs a second,
  concurrent transition (not re-entrant). Worst case, the SoC's function and
  the screen's disagree and the reading shows `---` until the next change.
- Do not leave the meter during an AUTO scan and cycle MENU back in before
  it ends, for the same reason.
- None of this can reset the unit: `watchdog_init()` is skipped in
  GUEST_BUILD (`main.c:1124-1130`) and `health_check()` only feeds it.

1. **The Makefile 4 steps, driven by MENU.**
   - Predict: `SPI3 OK` climbs before and after.
   - Predict: CH1 still tracks a source.
   - Predict: `meter hdr` shows `transition ok=1 tries=1`, with `wake_ms` in
     1300–1500.
   - Fail if there is a wake timeout, or the scope rate drops > 20 %.
2. **SWITCHING banner and screen integrity.**
   - Predict: the banner appears on every LEFT/RIGHT.
   - Predict: it is gone ≤ 1 s after the first reading of the new function,
     or ≤ 1 s after a timeout.
   - **On MENU entry, before the binding's reorder:** a complete meter content
     area with `SWITCHING`, under a status bar that still names the old mode,
     for ~1.4 s; then the full redraw.
   - **Leave the meter and cycle MENU back in within 1.5 s** (4 presses):
     predict the same complete content area. This is the case the old 1.5 s
     heuristic got wrong.
   - **Fail** if meter fragments are seen over another mode's screen.
3. **LEFT/RIGHT cascade, today's binding.** Hold RIGHT for 2 s, once.
   - Predict: several queued transitions, about 1.5 s each, continuing after
     release. Record the count. Known defect until the binding uses
     `meter_ui_change_function()`.
   - After the binding: predict one change about every 1.7 s while held, and
     none after release beyond the one in progress.
4. **Tags.**
   - Predict: no tag on DCV, Ω, Continuity, Capacitance.
   - Predict: `UNVERIFIED` on ACV, the four current functions and Temperature.
   - Predict: `NOT DECODED` and `---` on Diode.
   - Check with protocol screenshots.
5. **REL on a cell in DCV.**
   - Predict: the `REL` tag, then `0.0000`, with 4 decimals kept as the cell
     drifts.
   - With open leads in Ω (OL), REL refuses: no tag.
6. **Lead null in Ω.**
   - Short the leads, REL → `0.00`.
   - Then 10 kΩ → the reading minus the leads, within the last digit.
7. **Continuity threshold.** Place 10, 47, 100 and 470 Ω in Continuity.
   - Record where the SoC switches from a number to OL.
   - Record whether the stock marker (SHORT) ever appears.
   - No prediction: this is the measurement that would let a number light
     SHORT and beep.
8. **Index and arrows.**
   - `1/11` … `11/11`.
   - The `>` is complete in DCV and ACV.
9. **AUTO in meter.**
   - The `AUTO SCAN` banner stays up for the scan: 2 candidates, each a
     ~1.4 s transition plus the 2.5 s wait.
   - It is gone afterwards.
   - After the binding: LEFT/RIGHT during the scan shows `AUTO scan on` and
     changes nothing.
10. **Fuse layout.**
    - In DCV with mV across a fuse, the numbers are consistent with mV.
    - In Ω and in ACV, the "Needs a live DC Voltage reading" message.
11. **MIN/MAX in Ω, both orders.** Short then 10 kΩ; reset (SELECT); 10 kΩ
    then short.
    - Predict, both orders, Full layout: `MIN 0.17`, `MAX ~9924` (no
      decimals), AVG with 2 decimals, one unit `Ohm` on all three rows.
    - Fail if the short reads `0.000` or anything in `kOhm`, or MIN reads
      `0.00` after an OL.
12. **HOLD in DCV.** The lock keeps 4 decimals and the unit `V`. Reverse the
    leads on the cell: HOLD locks on the negative reading too.
13. **DCV outside the checked band.** 12 V and 30 V from a supply read by a
    reference meter, and 0.200 V.
    - No prediction for the values: this is the measurement that would close
      or confirm specs row "DCV >10 V" and the 0.2 V class (section 2).
      Record reading against reference.
    - Predict the bar pegged above 10 V, and either `---` or a number at
      0.200 V (record which).
14. **Stack headroom.** After a session that covers all four layouts, REL on
    and off, five LEFT/RIGHT changes and one AUTO scan, read the health table
    (no shell command prints it, and the settings panel that would,
    `draw_health_panel()`, has no caller): `mem read <health_tasks> 10`, the
    address from `arm-none-eabi-nm build/firmware.elf | grep -w health_tasks`
    of the flashed image (`0x2000ea40` in this branch's crumbs image, so
    `mem read 0x2000ea40 10`). Entries are 20 B: name, handle, last check-in,
    `stack_hwm` in words, registered. Slot 0 is `display` (768-word stack),
    slot 1 is `key` (384 words).
    - Static frames (`-fstack-usage`, crumbs CFLAGS): `draw_meter_screen`
      416 B (base 352, first round 408). The deepest meter chain on the
      display task is about 750 B of its 3072 B: `draw_meter_screen` 416 →
      `draw_fuse_screen` 144 → `font_draw_string_center` 24 →
      `font_draw_string` 40 → `font_draw_char` 56 → `lcd_blit_rect` 40. On
      the input task: `meter_ui_live_view` 112 B (REL) and
      `meter_ui_change_function` 32 B before the driver's transition, which
      LEFT/RIGHT already run there today.
    - Predict: `display` HWM ≥ 128 words, `key` HWM ≥ 64 words. Fail below.

Also open, and not answerable on host: `wake_ms` on a second unit (the 3 s
timeout has 2.2× margin measured on unit #2 only), and any reading for AC
volts, the current functions, diode or a thermocouple.

## 6. Size and RAM

`arm-none-eabi-size build/firmware.elf`, `make guest-coldtrace-crumbs -j8`:

| | text | data | bss |
|---|---|---|---|
| Base `79fc800` | 626052 | 8 | 226608 |
| First round (`9549464`) | 629252 | 8 | 226616 |
| This branch, after the review | 629972 | 8 | 226616 |
| Δ vs base | +3920 | 0 | **+8** |

Free RAM is 229376 − 226624 = 2752 B, against 2760 B at base. The release
image `guest-coldtrace` (no flag) links too: bss 228144 → 228152, the same
+8 B.

**Statics in `meter_ui.o`: 2346 B against 2336 B at base (+10 B; +8 B after
the linker packs them).** The pure modules (`meter_rel.o`, `meter_stats.o`,
`meter_tier.o`) hold no RAM: their tables are `const`. Added: the REL
instance (8 B), the statistics model (24 B, replacing the base's 17 B of
min/max/sum/count/valid), the chart's unit (2 B), HOLD's unit and decimals
(3 B), the banner flag (1 B), and the end of the last function change (4 B +
1 B flag). Removed: the base's 16 B `adjusted_str` (its text is on the
display task's stack now) and the first round's 5 B of "last painted" time.

**`make -j8` race.** The target is `clean all`, so under `-j8` it sometimes
races `rm -rf build` against the first compiles ("can't create build/x.o").
It is pre-existing. Re-running succeeds.

## 7. Review findings and what changed

| # | Finding | Change |
|---|---|---|
| Major 1 | The meter_ui.c fixes had no host test; three mutants of them passed every target | Stats, bar, fuse input and step moved into pure code (`meter_stats.c`; `meter_rel.c`; `meter_tier.c`) with tests and negative controls. The review's three mutants, re-applied to the new homes, are red. The glue left in meter_ui.c is listed in section 5 as untested on host |
| Major 2 | The flag makes LEFT/RIGHT, MENU and AUTO real blocking transitions; held keys cascade; LEFT/RIGHT during AUTO runs two transitions at once | `meter_ui_change_function()` refuses during AUTO, during another task's transition, and for keys queued during the previous change (the note's old "drop while busy" could not catch those: section 4). MENU entry: wait for the scan and any transition, then `meter_ui_transition_done()`. Operator warnings in section 5. The driver's transition is left as it is: a refusing guard there would silently drop the scan's final `fpga_set_meter_mode()`, and a waiting one is another blocking change with no bench run behind it |
| Minor 1 | No test exercised the result-class guard | Stock continuity-marker frame (synthetic, packed with test_meter_data.c's segment table) and a struct-built OL with a unit: both must not be numbers. The review's mutant is red |
| Minor 2 | The 1.5 s "recently painted" proxy fails on a fast MENU cycle back into the meter | Proxy removed: every draw during a transition, and the first after a banner, is a full repaint |
| Minor 3 | MIN/MAX printed at the first reading's resolution and unit; 10 kΩ first lost the short | The finest-resolution unit, each statistic at its own resolution (section 3); both orders tested and on the hardware list |
| Minor 4 | DCV untagged above 10 V under a `20V` bar | Bar scale 10 V; the reason text names the checked band (1.6–3.9 V); section 2 records the disagreement between CLAUDE.md and the specs README without settling it; hardware item 13 |
| Minor 5 | `docs/button_manual.md:92`, `:256` still say AUTO = REL | Named in section 4 for the docs pass |
| Minor 6 | Display-task stack frame grew; unchecked on the device | Measured statically (section 5, item 14) and pre-registered with the real read-out path: `mem read` of `health_tasks`, since nothing prints `stack_hwm` |
