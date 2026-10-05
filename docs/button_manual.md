# OpenScope 2C53T - Button & Navigation Manual

Physical buttons: **MENU**, **AUTO**, **SAVE**, **CH1**, **CH2**, **PRM**, **SELECT**, **UP**, **DOWN**, **LEFT**, **RIGHT**, **OK**, **MOVE**

Emulator keys: `M`=MENU, `A`=AUTO, `S`=SAVE, `1`=CH1, `2`=CH2, `P`=PRM, `Space`=SELECT, Arrows, `Enter`=OK

---

## Mode Switching

The device has 4 modes, cycled by pressing **MENU**:

```
Oscilloscope  -->  Multimeter  -->  Signal Generator  -->  Settings
      ^                                                       |
      +-------------------------------------------------------+
```

If you're inside a Settings sub-menu, **MENU** goes back to the top-level Settings list first, then cycles to Oscilloscope on the next press.

---

## Oscilloscope Mode

### Channel Controls

| Button | Action |
|--------|--------|
| **CH1** | Select CH1 as active channel + cycle coupling (DC -> AC -> GND) |
| **CH2** | Select CH2 as active channel + cycle coupling (DC -> AC -> GND) |
| **SELECT** | Cycle probe setting (1X -> 10X) for active channel |

### Vertical / Horizontal

| Button | Action |
|--------|--------|
| **UP** | Increase V/div for active channel (zoom out vertically) |
| **DOWN** | Decrease V/div for active channel (zoom in vertically) |
| **LEFT** | Decrease timebase (faster sweep, zoom in horizontally) |
| **RIGHT** | Increase timebase (slower sweep, zoom out horizontally) |

V/div steps: 5mV, 10mV, 20mV, 50mV, 100mV, 200mV, 500mV, 1V, 2V, 5V

Timebase steps: 5ns, 10ns, 20ns, 50ns, 100ns, 200ns, 500ns, 1us, 2us, 5us, 10us, 20us, 50us, 100us, 200us, 500us, 1ms, 2ms, 5ms, 10ms, 20ms

### Trigger and MOVE

**MOVE** cycles what the arrow keys adjust (a popup names the stage):

| Stage | UP/DOWN | LEFT/RIGHT | SELECT |
|-------|---------|------------|--------|
| V/div (default) | V/div of the active channel | Timebase | Probe 1X/10X |
| Trig level | Trigger level (the dotted line) | Timebase | Probe 1X/10X |
| Position | V/div | Trigger point across the screen | Probe 1X/10X |
| Mask (only while a mask exists) | Mask vertical tolerance ±2 counts | Mask horizontal tolerance ±1 sample | Stop-on-fail on/off |

The trigger edge (Rising/Falling) is in Settings -> Oscilloscope Settings.
(Until 2026-09-22 this table said MOVE cycled the edge; it has not done so
since the trigger-level control landed.)

| Button | Action |
|--------|--------|
| **OK** | Toggle Run / Stop (or, while a mask failure is held, resume testing) |

### Mask pass/fail (time view)

| Button | Action |
|--------|--------|
| **AUTO** | No mask: teach one from the next 8 good captures. Teaching: cancel. Mask ready: turn it off |
| **MOVE** -> *Mask* | Adjust tolerances and stop-on-fail (table above) |
| **OK** | Resume after a held failure |

Every capture is then judged PASS / FAIL, or skipped with a reason (for example,
a setting changed since teaching). Dotted lines show the mask. Columns that
broke it turn red, and a strip along the bottom shows the verdict. The badge
row shows `P<n> F<n>`, `MASK skip: <why>`, or `FAIL ... HOLD-OK` while a
failure is held. Full design: `docs/specs/scope/mask-pass-fail.md`.

### Cursors

| Button | Action |
|--------|--------|
| **TRIGGER** | Cycle cursor mode: Off -> Vertical -> Horizontal -> Both -> Off |
| **UP/DOWN** | Move active cursor |
| **LEFT/RIGHT** | Switch between cursor pairs (V1/V2 or H1/H2) |

When cursors are active, UP/DOWN/LEFT/RIGHT control cursors instead of V/div and timebase. The cursor readout shows delta-time (dt), frequency (1/dt), and delta-voltage (dV).

### FFT / Spectrum Views

| Button | Action |
|--------|--------|
| **PRM** | Cycle view: Time -> FFT -> Split -> Waterfall -> Time |
| **SELECT** | Cycle FFT window function (in FFT/Split/Waterfall views) |
| **UP/DOWN** | Adjust reference level (+/- 5dB, in FFT views) |
| **LEFT/RIGHT** | Zoom in/out frequency range (in FFT views) |
| **AUTO** | Auto-configure FFT (in FFT views; in the time view AUTO is the mask key) |

Note: Entering an FFT view claims the shared memory pool (88KB). Returning to time view releases it.

### Run Control

| Button | Action |
|--------|--------|
| **OK** | Toggle acquisition Run / Stop (shows popup) |

---

## Multimeter Mode

(UX phase 1 key map, `firmware/src/ui/meter_keys.c`; the bottom bar names the
keys that act on the current view.)

### Keys

| Button | Full / Chart / Stats | Fuse view |
|--------|----------------------|-----------|
| **LEFT / RIGHT** | Previous / next function. Functions this build cannot select (`NOT IN BUILD`) are skipped. Refused, with a popup, during an AUTO scan or a running function change; a key queued during a change is dropped | Fuse type |
| **UP / DOWN** | Nothing (popup says so) | Fuse rating; on the Scan page UP raises / DOWN lowers the threshold |
| **OK** | Next view: Full -> Chart -> Stats -> Fuse -> Full | Same |
| **PRM** | REL on/off: zeros at the live reading (refused with no live reading, and in Continuity/Diode) | Nothing (popup) |
| **TRIGGER** | HOLD on/off | Nothing (popup) |
| **SELECT** | Reset min/max/avg ("Stats cleared") | Next fuse page (Detail / Multi / Scan) |
| **AUTO** | AUTO scan of the functions (again to cancel) | Same |
| **SAVE** | Debug overlay | Same |
| **MENU** | Opens the menu (the Mode row switches modes) | Same |
| **CH1 / CH2 / MOVE** | Nothing; a popup says where they act | Same |

A function change takes ~1.4 s (`SWITCHING` banner). Functions that have never
been checked on the bench carry a tag (`UNVERIFIED`, `NOT DECODED`) and, in the
Full view, a line saying why.

### 11 Sub-modes

```
0: DC Voltage       6: Resistance
1: AC Voltage       7: Continuity
2: DC Current (mA)  8: Diode Test
3: DC Current (A)   9: Capacitance
4: AC Current (mA) 10: Temperature
5: AC Current (A)
```

### 4 Display Layouts

- **Full** — Large digits, bar graph, min/max/avg, range info. Classic DMM.
- **Chart** — Compact reading on top, scrolling strip chart below with auto-scaling Y axis. Shows measurement trend over time.
- **Stats** — Compact reading, min/max/avg/peak-to-peak statistics, and histogram of reading distribution.
- **Fuse** — Fuse current tester (Detail / Multi / Scan pages).

---

## Signal Generator Mode

(UX phase 1 key map, `firmware/src/ui/siggen_form.c`: the menu's grammar. The
hint line inside the panel names the keys for the focused field.)

| Button | Action |
|--------|--------|
| **UP / DOWN** | Previous / next field: Wave, Freq, Ampl, Offset, Duty (Duty only for Square and Pulse) |
| **LEFT / RIGHT** | Change the field: waveform; frequency digit (with carry, 0.1 Hz .. 25 kHz); amplitude 0.1 V; offset 0.05 V; duty 10 %. Held, Freq/Ampl/Offset speed up x2, x5, x10 |
| **SELECT** | Next (finer) frequency digit, on the Freq field; wraps from 0.1 Hz to 10 kHz |
| **OK** | Output ON / OFF (DAC2/PA5, the GEN jack); a popup says why if it cannot start |
| **PRM** | Frequency presets: 1 -> 10 -> 100 -> 1k -> 10k -> 25k -> 1 Hz |
| **MENU** | Opens the menu |
| **Other keys** | Nothing; a popup says why |

The Freq row shows the exact output frequency ("out ... Hz"). Volts carry
"~" (DAC-pin volts, output stage uncalibrated). OFF is not 0 V at the jack: it
idles at ~3.2 V DC. Bench: the `siggen` shell command.

### Waveforms

```
Sine -> Square -> Triangle -> Sawtooth -> Full-Rect Sine -> Half-Rect Sine -> Pulse -> Noise
```

---

## Settings Mode

### Top-Level Menu

```
> Oscilloscope Settings    [sub-menu]
  Sound and Light
  Auto Shutdown
  Display Mode             [cycles theme]
  Math / Persist           [sub-menu]
  Component Tester         [sub-menu]
  Bode Plot                [sub-menu]
  Startup on Boot
  About                    [info screen]
  FPGA SPI Scanner
  Firmware Update          [USB HID bootloader]
  Factory Reset
```

### Navigation

| Button | Action |
|--------|--------|
| **UP** | Move selection up |
| **DOWN** | Move selection down |
| **OK** | Enter sub-menu or toggle selected option |
| **MENU** | Back to top-level (from sub-menu) or cycle to Oscilloscope mode |

### Theme (Menu > Display > Theme, LEFT/RIGHT to change)

```
Instrument -> Outdoor -> Light -> Classic Green -> Night Red -> (wraps)
```

Instrument is the default. A setting saved before 2026-10-05 as Dark Blue
loads as Instrument, High Contrast as Light.

### Font (Menu > Display > Font, LEFT/RIGHT to change)

```
Classic <-> Modern
```

Modern is the default: DM Sans (SIL Open Font License 1.1,
`firmware/src/fonts/README.md`) cut to the same line heights and baselines
as the original lettering, with fixed-width digits, so nothing on screen
moves when you switch. Classic, the original lettering, remains as an
option.

### Icons (Menu > Display > Icons, LEFT/RIGHT to change)

```
Off <-> On
```

On is the default: small icons instead of text tags -- battery level and
charging bolt, PC link, GEN output, trigger edge, channel coupling (AC and
DC) and a square/triangle for STOP/RUN; the padlock and the warning sign
appear next to HOLD and the meter's UNVERIFIED/NOT DECODED tags, whose
words stay. Off, the original text tags, remains as an option. Both rows
are saved with the other settings; a fresh unit, a factory reset and
settings saved by an earlier image all come up Modern with icons On.

### Startup on Boot (OK/LEFT/RIGHT to cycle)

```
Scope <-> Meter
```

Fresh or erased settings default to `Meter`: the application starts in
Multimeter mode and configures the DMM frontend immediately after FPGA
initialization. Selecting `Scope` keeps the normal oscilloscope startup path.

### Oscilloscope Settings Sub-menu (depth 1)

```
> CH1 Coupling      [DC / AC / GND]
  CH1 Probe         [1X / 10X]
  CH1 20M Limit     [ON / OFF]
  CH2 Coupling      [DC / AC / GND]
  CH2 Probe         [1X / 10X]
  CH2 20M Limit     [ON / OFF]
  Trigger Mode      [Auto / Normal / Single]
  Trigger Edge      [Rising / Falling]
```

Press **OK** on any item to cycle its value. **MENU** to go back.

### Math / Persist Sub-menu (depth 3)

```
> Math Channel      [Off / A+B / A-B / A*B / A/B / Max / Min]
  Persistence       [On / Off]
  Back
```

- **Math Channel**: OK cycles through math operations, then back to Off
- **Persistence**: OK toggles on/off. Enabling persistence claims the shared memory pool (evicts FFT if active)

### Component Tester (depth 4)

| Button | Action |
|--------|--------|
| **SELECT** | Cycle component type |
| **OK** | Enter Resistor Calculator |

### Resistor Color Band Calculator (depth 5)

Interactive graphical resistor with 4 color bands (Digit 1, Digit 2, Multiplier, Tolerance).

| Button | Action |
|--------|--------|
| **LEFT/RIGHT** | Move between bands |
| **UP/DOWN** | Change selected band's color |
| **SELECT** | Simulate measurement and show pass/fail |
| **OK** | Back to Component Tester |

Calculates expected resistance from color bands, then compares against measured value showing deviation percentage and PASS/FAIL against the selected tolerance.

### About Screen (depth 2)

Shows device info, pool status, heap free, license. **MENU** or **OK** to go back.

---

## Quick Reference Card

```
+--------+------------------+------------------+------------------+------------------+
|  Key   |   Oscilloscope   |    Multimeter    |    Signal Gen    |     Settings     |
+--------+------------------+------------------+------------------+------------------+
| MENU   | -> Multimeter    | Menu             | Menu             | Back / -> Scope  |
| CH1    | Coupling DC/AC   |        -         |        -         |        -         |
| CH2    | Coupling DC/AC   |        -         |        -         |        -         |
| UP     | V/div up         | Fuse rating      | Previous field   | Selection up     |
| DOWN   | V/div down       | Fuse rating      | Next field       | Selection down   |
| LEFT   | Timebase down    | Prev function    | Value down       |        -         |
| RIGHT  | Timebase up      | Next function    | Value up         |        -         |
| OK     | Run/Stop         | Next view        | Output on/off    | Enter / Toggle   |
| PRM    | Cycle FFT views  | REL on/off       | Freq presets     |        -         |
| SELECT | Probe 1X/10X     | Reset min/max    | Next freq digit  | Cycle comp type  |
| MOVE   | Trigger edge     |        -         |        -         |        -         |
| TRIGGER| Cursor mode      | Toggle HOLD      |        -         |        -         |
| AUTO   | FFT auto-config  | AUTO scan        |        -         |        -         |
| SAVE   | Screenshot       | Debug overlay    |        -         | Screenshot       |
+--------+------------------+------------------+------------------+------------------+

Note: When cursors are active in Oscilloscope mode, UP/DOWN moves the cursor
and LEFT/RIGHT switches cursor selection (overrides V/div and timebase).
The Multimeter and Signal Gen columns follow the UX phase 1 key map (2026-10-05);
the other columns are upstream's and are not updated here.
```
