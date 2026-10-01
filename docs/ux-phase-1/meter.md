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
| 0 | DC Voltage | (none) | #1: 1.6158 V auto and 1.6144 V commanded, on a 1.61 V cell (EXP-23, EXP-26). #2: 3.862 V Li cell through this decoder (EXP-205). #3: 3.292 V on a 3V3 rail (EXP-60, read on the unit itself). These are cells, not a reference. |
| 1 | AC Voltage | UNVERIFIED | Word accepted, frame seen (EXP-205 5c). No AC source ever applied. |
| 2–5 | DC mA, DC A, AC mA, AC A | UNVERIFIED | Words accepted, frames seen. No current source ever applied (EXP-205 6.2). |
| 6 | Resistance | (none) | #2 through this decoder: 0.17 Ω, 2.169 kΩ, 9.929 kΩ, 297.8 kΩ (EXP-206). #1 hand-decoded: 10 kΩ → 9.775 kΩ (EXP-27). ±5 % parts. |
| 7 | Continuity | (none) | #2: short → 0.17 Ω, 2.2 kΩ → OL (EXP-206). One unit. |
| 8 | Diode | NOT DECODED | Word accepted. The decoder rejects the frame (`reject=1`, EXP-206 §4), so the screen can only show `---`. |
| 9 | Capacitance | (none) | #2: 10 nF → 9.64 nF, 10 µF → 9.70 µF (EXP-206). One unit. |
| 10 | Temperature | UNVERIFIED | Open probes read 28–30 C, which is the SoC's internal sensor (EXP-205). No thermocouple ever attached. |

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

## 3. Screen fixes (all in `src/ui/meter_ui.c`)

| Defect (source) | Before | Now |
|---|---|---|
| Function index (ui-map §3; design doc §5) | `N/10` over 11 functions; Capacitance and Temperature both printed `10/10` | `1/11` … `11/11` (`meter_submode_index_text`, tested) |
| `>` arrow covered (ui-map §3, v0.4.0 screenshot; design doc §5) | DCV/ACV drew the arrow, then cleared the unit area over it | Arrows are drawn after the unit area. A unit wider than 60 px (`MOhm`) drops to `font_medium`, so it never runs under the arrow |
| Invisible "AUTO DMM" (design doc §5; ui-map §1) | Popup only drawn on the scope screen; meter redraw suspended during the scan with nothing on screen | `AUTO SCAN` banner, painted by the `DCMD_DRAW_METER` that AUTO already sends; it stays up until the scan ends |
| Silent transition | `---` for ~1.4 s after every function change with no reason given | `SWITCHING` banner while `fpga_meter_transition_busy()`. The 1 s heartbeat (`meter_screen_needs_periodic_redraw`) takes it down even if no reading follows; only a banner drawn within the last 1.5 s counts |
| Meter fragments over another mode's screen (found here; a consequence of the flag) | On MENU into the meter, the transition's `meter_data_invalidate()` bumps `display_update_count`, so main.c draws the meter while the LCD still shows the previous mode. The draw is partial, because the retained state is from the last visit | If the screen was not painted in the last 1.5 s and a transition is running, the whole content area is repainted. Real fix: the MENU reorder in section 4 |
| "Auto Range" only when true (design doc §5; ui-map §7) | `Auto DCV`, `Auto 20kOhm`, `Auto 200mA`, `200 Ohm`, `Thermo` | `Auto` where the SoC picks the range: no range word exists in the word table and none is sent, and the bands visibly move (EXP-206). No range block for Continuity, Diode or Temperature. The `status_bar.c` literal is the binding's (section 4) |
| Bar label (ui-map §3) | DCV/ACV printed `Auto` over a fixed 20 V / 200 V scale; the bar mixed units (2168 Ω against a 20 kΩ scale = full) | Label = scale (`20V`, `200V`, …). The fill is converted into the bar's unit |
| Continuity badge (found here; EXP-206 frames) | `OPEN` beside 0.17 Ω | SHORT, OPEN or nothing, as in section 2 |
| MIN/MAX/AVG in mixed units (found here) | Short (0.17 Ω) then 10 kΩ printed `MIN 0.17 kOhm`. OL, `---` and ERR (value 0.0) dragged MIN to zero, which is wishlist T1 #3, the stock defect | Kept in the unit of the first reading, every reading converted into it. Only live numbers are accumulated. Printed at that reading's resolution, rounded |
| HOLD | Held value printed with 2 truncated decimals under the live unit | Held with its own unit and decimals |
| Fuse layout (ui-map §6) | `reading.value` passed as mV whatever its unit: a DCV reading in V was 1000× low, a Resistance reading was used as a voltage drop | Live DCV only, converted to mV. Otherwise the screen says `Needs a live DC Voltage reading` |
| Header comment | "3 layouts" | 4 layouts |
| Dead fake data | `demo_value` / `demo_bar_pct` columns (`13.82`, `120.3`, …) never read | Removed |

Already fixed upstream before this leaf, and confirmed present in the code:
the title/label collision, "Not in this firmware build" in the wave panel,
and the debug label (dev_plan 2026-09-22, lines 143–158).

## 4. API for the key and menu binding

Everything below is declared in `src/ui/meter_ui.h`. The pure models are in
`meter_rel.h` and `meter_tier.h`. None of these calls block or draw. Send
`DCMD_DRAW_METER` after each one, as the meter keys do today.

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

**LEFT/RIGHT, meter branch (`input_handler.c:681`, `:763`).** Use
`meter_submode = meter_ui_step_submode(meter_submode, -1 / +1);` and keep
`meter_reset_minmaxavg(); fpga_set_meter_mode(meter_submode);`.

Must-have: drop or coalesce LEFT/RIGHT while `fpga_meter_transition_busy()`.
`fpga_set_meter_mode()` runs in the input task and blocks it for about
1.4–1.6 s (`fpga_meter_wait_for_soc`, 1380 ms on unit #2). If RIGHT
auto-repeats at 150 ms, several presses queue into the 15-deep input queue
and become one transition after another.

**MENU into meter (`input_handler.c:236-263`).** Must-have once the flag is
on. Today `fpga_set_meter_mode()` runs **before**
`send_cmd(dq, DCMD_REDRAW_ALL)`. The transition's `meter_data_invalidate()`
bumps `display_update_count`, so main.c paints the meter during those ~1.4 s.
The status and info bars still show the previous mode until the redraw
arrives.

meter_ui.c now repaints the whole content area in that case, so the result is
coherent but the bars are wrong. Send the redraw first: the meter screen and
its bars appear at once, with `SWITCHING`.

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

**main.c.** Nothing is required. Optionally, delete the
`meter_rel_enabled` / `meter_rel_reference` globals (`main.c:68-69`) when
main.c is next touched: they are only a mirror now, and nothing reads them.

## 5. Verified on host vs needs the unit

### Verified on host (no hardware)

- **`make test-meter`** (aggregate) is green. It now includes `test-meter-rel`
  and `test-meter-tier`. These run the EXP-205/206 frame bytes through the
  shipped decoder (`meter_data.c`).
- **Negative controls in-test.** These broken variants are all caught:
  - REL arming on 0.0 with no reading;
  - REL subtracting across units;
  - REL using two truncated decimals;
  - a tier table that ignores the build;
  - a tier table with every function marked checked;
  - the old continuity rule (`not short = OPEN`);
  - an invented threshold (`any number = SHORT`).
- **Sed mutants of the shipped sources.** Eleven, all red; the commit message
  has the list.
- **Builds.** The `guest-coldtrace-crumbs` image builds; the gate builds
  `make`, `guest`, `emu`, hwtest and bootloader with the warning ratchet.
- **`scripts/validate_dmm_goal.py --skip-live --skip-software`** passes its
  static contracts, including the meter_ui.c submode surface.

### Not verified: needs the real unit

This list is pre-registered. Run it on unit #3 with crumbs + flag, using the
buttons, not the shell.

1. **The Makefile 4 steps, driven by MENU.**
   - Predict: `SPI3 OK` climbs before and after.
   - Predict: CH1 still tracks a source.
   - Predict: `meter hdr` shows `transition ok=1 tries=1`, with `wake_ms` in
     1300–1500.
   - Fail if there is a wake timeout, or the scope rate drops > 20 %.
2. **SWITCHING banner.**
   - Predict: it appears on every LEFT/RIGHT.
   - Predict: it is gone ≤ 1 s after the first reading of the new function,
     or ≤ 1 s after a timeout.
   - **On MENU entry, before the binding's reorder:** a complete meter content
     area with `SWITCHING`, under a status bar that still names the old mode,
     for ~1.4 s; then the full redraw.
   - **Fail** if meter fragments are seen over the scope trace.
3. **LEFT/RIGHT cascade.** Hold RIGHT for 2 s.
   - Predict: several queued transitions, about 1.5 s each.
   - This is a known defect until the binding coalesces.
   - Record the count.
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
10. **Fuse layout.**
    - In DCV with mV across a fuse, the numbers are consistent with mV.
    - In Ω, the "Needs a live DC Voltage reading" message.
11. **MIN/MAX in Ω.** Short, then 10 kΩ.
    - Predict: `MIN 0.17 Ohm` and `MAX ~9924 Ohm`.
    - It must not read `kOhm` for the short.
12. **HOLD in DCV.** The lock keeps 4 decimals and the unit `V`.

## 6. Size and RAM

`arm-none-eabi-size build/firmware.elf`, `make guest-coldtrace-crumbs -j8`:

| | text | data | bss |
|---|---|---|---|
| Base `79fc800` | 626052 | 8 | 226608 |
| This branch (UI + flag) | 629252 | 8 | 226616 |
| Δ | +3200 | 0 | **+8** |

**New statics: 20 B, against one removed 16 B array.** The added statics are:

- `meter_rel_state`: 8 B;
- the last-draw tick and its flag: 5 B;
- stats unit and decimals: 3 B;
- hold unit and decimals: 3 B;
- the banner flag: 1 B.

A 16 B `static char adjusted_str[16]` is gone; its text buffer is now on the
display task's stack. The section grows 8 B after alignment. Free RAM is
229376 − 226624 = 2752 B, against 2760 B at base.

**`make -j8` race.** The target is `clean all`, so under `-j8` it sometimes
races `rm -rf build` against the first compiles ("can't create build/x.o").
It is pre-existing. Re-running succeeds.
