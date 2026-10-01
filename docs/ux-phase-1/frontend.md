# UX phase 1, leaf `frontend`: coupling and 20M limit reach the hardware (piece 18, driver half)

Branch `ux/leaf-frontend`, based on `integration/2026-10-01` (`79fc800`).
This leaf adds the driver API, a gated boot restore, shell commands and a bench
protocol. It does **not** touch the menu or key bindings: those files belong to
the binding work (`input_handler.c`, `scope_ui.c`, `status_bar.c`,
`settings_ui.c`, `main.c`, `scope_state.c`). `scope_state.h` is untouched too.

## Merge-order rule (read this first)

Until the binding lands, every runtime coupling change in the tree moves **only
the label**: the CH1/CH2 hard buttons (`input_handler.c` :267-:290,
`scope_cycle_coupling()`), the settings rows (`osc_settings_adjust()` cases 0/3,
:65/:74) and the OK path (:147/:150). If the boot restore drove the persisted
coupling to the relay, one CH1 press after a boot that restored AC would show
"DC" over a relay in AC. That is the 2026-08-15 trap (label DC, relay AC, the
~9 Hz high-pass), and it could not happen before this leaf.

So the boot restore is a build flag, **off by default**:

- `FPGA_COUPLING_BOOT_RESTORE` (`firmware/Makefile`: `FPGA_COUPLING_BOOT_RESTORE ?= 0`;
  fallback `0` in `fpga.h`).
- **Off:** the post-restore reconcile writes nothing to GPIOD. Every build boots
  with the PD12/PD13 posture it had at `79fc800`:
  - the warm-handoff family drives DC at `fpga_init`, now also recorded as in
    force, through two same-level BSRR writes;
  - other builds leave the pins alone.
  The persisted `chX.coupling` label is left as it is, and
  `fpga scope coupling` prints it next to what is in force, with
  `LABEL != IN FORCE` when they differ.
- **On:** `fpga_reconcile_frontend_after_arm()` applies the persisted coupling
  after `settings_store_init()`.
- **The binding sets it to 1 in the same commit** that routes every
  user-initiated coupling change (CH1/CH2 buttons, menu rows, OK path) through
  `fpga_apply_coupling()`. Never one without the other. The rule is in
  `fpga.h` next to the flag.
- `guest-fidelity2` (`FPGA_FIDELITY_DRIVE_UNCOVERED`) is never restored, flag
  or not. It holds PD13 LOW on purpose (`fpga.c` :5662) to mimic stock's
  pre-config posture.

Until then the leaf is safe to flash for the shell-driven EXP-69 run. The rule
for that run: **do not press CH1/CH2 and do not enter the channel menu.**

## What the hardware has (evidence)

| control | hardware path | tier | evidence |
|---|---|---|---|
| CH1 DC/AC | relay on **PD12**, HIGH = DC | MEASURED | stock menu GPIOD BSRR/BRR `0x0800C846..0x0800C922`, boot `0x0802E24E`; bench 2026-08-15, both states (`fpga.c`, "AC/DC COUPLING RELAYS") |
| CH2 DC/AC | relay on **PD13**, HIGH = DC | PROVISIONAL | stock `0x0800C924..0x0800C93E`, boot `0x0802E262`; never measured on a unit |
| GND | **none** | NONE (software) | stock coupling is two-state: boolean NOT at `0x0800C83C`, labels `"AC","DC"` only at `0x0804C7C4`; PC12/PA15 are path selects, not disconnects (`fpga.c` relay table comment) |
| 20M limit | **none recovered** | NONE | stock row "20M Limit:" = `ms[8]/ms[9]`, toggled at `0x0800C826`, no GPIO/SPI3/USART write; the "config_bitfield_a bit 3/7" is the AT32 timer input-capture setup at `0x08040734`; SPI3 opcodes 01..09 carry nothing like it |

Full disassembly notes: `reverse_engineering/analysis_v120/stock_channel_menu_coupling_bw_2026-10-02.md`.
Older docs that said otherwise now carry a "CORRECTED 2026-10-02" note
(`FPGA_PROTOCOL_COMPLETE.md` §9, `SCOPE_CMD_PARAMETERS.md`, `HARDWARE_PINOUT.md`,
`CALIBRATION.md`, `analysis_v120/FPGA_TASK_ANALYSIS.md`).

## Which builds can drive the relays

Only the `FPGA_WARM_HANDOFF_TEST` family configures PD12/PD13 as general-purpose
push-pull outputs in `fpga_init`. That family includes `guest-coldtrace-crumbs`.
In every other build (plain `make`, `guest`, `emu`, ...) PD12 can still be EXMC
A17 (AF). There `fpga_apply_coupling()` refuses **every** value, GND included:
GND's contract includes "relay held at DC", which a pin we cannot drive does not
honour. On those builds `fpga_coupling_in_force()` stays `COUPLING_COUNT`
(unknown). The label rule below turns that into `?` with a flag, never into the
requested value. Exceptions at runtime: `fpga reinit strap_pd1213=…` takes both
pins, and `guest-fidelity2` takes PD13.

## API (all channel arguments 1-based)

`firmware/src/drivers/fpga.h` (implemented in `fpga.c` after `fpga_apply_vdiv`):

| call | does | returns |
|---|---|---|
| `fpga_apply_coupling(ch, c)` | drives PD12/PD13 for DC/AC; GND holds DC and marks soft GND; records the value in force | `false` = **NOT SET**: bad argument, pin not a GP push-pull output in this build, or the output latch did not read back (the record then becomes unknown) |
| `fpga_coupling_in_force(ch)` | what is in force, **verified against the pin on every call**: the record is believed only while the CFGHR nibble is still a GP push-pull output and ODT holds the level the recorded coupling drives | `COUPLING_COUNT` = unknown (never applied in this build, or another writer moved/re-postured the pin: the strap, the shell gpio writer, a bench init) |
| `fpga_coupling_recorded(ch)` | the record alone, unverified (for the shell's diagnosis) | |
| `fpga_coupling_soft_gnd(ch)` | true only when GND is **in force** (verified) | the binding's cue for the flat line and the suppression below |
| `fpga_coupling_tier(ch)` | evidence tier of what is in force | `SCOPE_FE_TIER_{MEASURED,PROVISIONAL,NONE}`; NONE if unknown or GND |
| `fpga_apply_bw_limit(ch, on)` | records the request; queues the legacy `0x1E` word unobeyed **only if USART2 is up** | `FPGA_BW_NOT_SENT` / `FPGA_BW_QUEUED` / `FPGA_BW_REFUSED`. **QUEUED is not "on the wire"** (EXP-25); `fpga scope bwlimit` reads the wire back |
| `fpga_bw_limit_requested(ch)`, `fpga_bw_limit_last_result(ch)` | what was asked / what happened | |
| `fpga_reconcile_coupling_after_arm()` | adopts the persisted 20M request (recorded, not sent); with `FPGA_COUPLING_BOOT_RESTORE` also applies the persisted coupling | called by fpga.c itself; the binding does not need it |

`firmware/src/drivers/scope_frontend_map.h` (pure, host-tested):

- `scope_fe_bw_limit_tier()` (= NONE) and `scope_fe_coupling_tier(ch, c)`.
- `scope_fe_tier_tag(t)` returns `""`, `"~"` or `"no hw"`.
- **`scope_fe_coupling_view(ch, requested, in_force)`** returns `{shown, not_set, tier}`, the label rule as code:
  - `shown` is the in-force value, or `COUPLING_COUNT` meaning unknown;
  - `not_set` is true whenever the request is not what is in force, or the in-force value is unknown;
  - `tier` belongs to `shown`.

## Intended call sites for the binding

0. **The label rule (applies to every item below).** The screen draws what
   `fpga_coupling_in_force()` says, **never `ss->chX.coupling`**. Use
   `scope_fe_coupling_view(ch, ss->chX.coupling, fpga_coupling_in_force(ch))`:
   - print `coupling_labels[v.shown]`, or `?` when `v.shown == COUPLING_COUNT`;
   - then `scope_fe_tier_tag(v.tier)`;
   - when `v.not_set`, mark it: `!` in the info bar, `NOT SET` in a popup.

   Example: with the flag off, a persisted AC boots as `DC!`. On a build that
   cannot drive the relay, a persisted GND shows `?no hw!`, never `GND`, and the
   trace stays live, because the soft GND is not in force.
1. **Channel short menu, "Coupling" row** (UX doc §2: second press on CH1/CH2),
   and today's equivalents `input_handler.c` `osc_settings_adjust()` cases 0/3
   (:65-:76), the OK path cases 0/3 (:147/:150) and `BTN_CH1`/`BTN_CH2` (:267-:290):
   ```c
   coupling_t next = (coupling_t)((ch_state->coupling + COUPLING_COUNT + dir) % COUPLING_COUNT);
   if (fpga_apply_coupling(ch, next)) {
       ch_state->coupling = next;          /* same split as fpga_apply_vdiv */
       /* popup: "CH1 AC", "CH2 ~AC" (provisional tilde), "CH1 GND sw" */
   } else {
       /* popup: "CH1 AC NOT SET" -- state unchanged */
   }
   ```
   Replace the bare `scope_cycle_coupling()` and `ss->chX.coupling = ...`
   mutations. They move the label and nothing else (the decorative-control bug,
   EXP-17 shape). **This is the commit that also sets
   `FPGA_COUPLING_BOOT_RESTORE ?= 1`.**
2. **"20M" row** (`osc_settings_adjust()` cases 2/5 :71/:80, OK path :149/:152):
   ```c
   bool on = !ch_state->bw_limit;
   (void)fpga_apply_bw_limit(ch, on);      /* records; may queue the legacy word */
   ch_state->bw_limit = on;
   /* value label: "ON no hw" / "OFF" -- tier NONE, use scope_fe_tier_tag(scope_fe_bw_limit_tier()) */
   ```
   `settings_ui.c` :171/:179 should show the tag next to ON. Do not label it as
   filtering anything: nothing is known to filter.
3. **Trace renderer, soft-GND channel.** Applies when `fpga_coupling_soft_gnd(ch)`
   is true, in both `draw_demo_waveform()` (:1097, full path) and
   `draw_scope_live_frame()` (:2128, live path).
   - Do not draw that channel's record. Draw a flat line across the plot at the
     **band mid** of the band the channel occupies, `(y_top + y_bot) / 2`.
   - Do **not** use `SCOPE_MID_Y - position`. Neither renderer applies
     `position` (the live path says so explicitly, :2172), so that row can land
     in the other channel's band.
   - The band mid is also the row `draw_channel_fixed()` maps the centred
     baseline (count 128) to, so the line sits where a true-scale trace of 0 V
     would sit.
   - With `SCOPE_TOP = 18`, `SCOPE_BOT = 224` and `SCOPE_MID_Y = 121`:

   | layout | CH1 band | CH1 flat row | CH2 band | CH2 flat row |
   |---|---|---|---|---|
   | both channels on (split, :1158-:1164, :2180-:2182) | 18..120 | **69** | 122..224 | **173** |
   | one channel on (:1165-:1172, :2183-:2186) | 18..224 | **121** | 18..224 | **121** |

   - The same rows apply under autofit (the default) and true scale.
   - In autofit, a "zero" has no volts meaning; the band mid is the only
     position that cannot be mistaken for a measured level.
   - Both rows lie above the badge rows (`BADGE_ROW2_Y` = 193 without the debug
     overlay), so the live path paints them.
   - The ground-marker arrow (`draw_ground_markers()` :200, x 0..3, plus the
     "1"/"2" glyph) stays where it is; it is not part of the trace.
4. **Cursor readout for a soft-GND band.** Call
   `vband_note(slot, ch, range, y_top, y_bot, 0.0f)` for that band.
   `counts_per_pixel = 0` turns the band off for the readout (:802), so a
   ΔV cursor in it reports pixels instead of converting through the scale of a
   record the user grounded (:1385).
5. **Trigger, soft-GND source.** The software trigger picks the CH1/CH2 buffer
   by `trigger.source` with no GND check (:1142-:1145 and :2143-:2145). When the
   source is soft GND, use `toff = 0` (free-run). A grounded source has no
   crossing, which is what AUTO does on a real scope.
   The trigger-level dotted line (`trigger_marker_y_full()` :851, live :2191)
   should sit at the flat row or be hidden.
   **Limitation, state it:** the hardware trigger (the FPGA comparator against
   DAC1) still sees the live input, because the relay is at DC. In NORMAL/SINGLE
   it can still fire on the real signal. The soft GND does not and cannot ground
   the trigger.
6. **FFT.** `fft_prepare_input()` (:2390) always reads CH1. When CH1 is soft GND,
   do not compute or draw a spectrum. Draw `CH1 GND` in the FFT region, the way
   `draw_fft_region()` (:2466) draws "FFT: waiting for capture". The spectrum of
   the live record would be a measurement of a channel the user grounded.
7. **Badges / measurements** (`scope_ui.c` record helper :315-:335 and
   `draw_measurement_badges()` :484, plus any status-bar values): for a soft-GND
   channel show `-` (or `GND`) for Vpp/Vrms/freq/duty. The record still carries
   the input, because the relay is held at DC, so computing a badge would report
   a live signal on a channel the user grounded. The shell already does this
   (`fpga scope measure`, `usb_debug.c` :3693). Decide from
   `fpga_coupling_soft_gnd()`, never from `ss->chX.coupling == COUPLING_GND`.
8. **Channel label in the info bar** (`status_bar.c` `draw_info_bar()` :86): the
   view from item 0. For example `DC`, `~AC` (CH2), `GND`, `DC!`, `?no hw!`.
9. **Boot.** Nothing to add in `main.c`. `main.c` :1061 already calls
   `fpga_reconcile_frontend_after_arm()` after `settings_store_init()`; it ends
   with `fpga_reconcile_coupling_after_arm()` (`fpga.c` :4927 → :3932).
   - With the flag **off** (today), the relays boot DC and a persisted AC/GND is
     a label only; item 0 shows it as `DC!`.
   - With the flag **on** (the binding's commit), a persisted GND restores as
     soft GND only on a build that can drive the relays (see "Which builds" above).
     Elsewhere the apply refuses and item 0 shows `?no hw!`.
10. `scope_state.c` `scope_cycle_coupling()` / `scope_toggle_bw_limit()` can stay
    as pure state helpers, but every caller that means "the user changed it" must
    go through the apply calls above.

## Conservative choices (ambiguities resolved here)

- **Boot restore off until the binding** (merge-order rule above). This trades a
  pre-existing mismatch (a persisted AC label over a DC relay, exactly what
  `79fc800` did) for not introducing the inverse one (a DC label over an AC relay).
  The relay posture at boot is bit-for-bit the base's.
- **GND relay state = DC.** It is the boot default and the state with the most
  bench evidence, and GND↔DC never clicks the relay. AC would block DC but would
  still pass the AC part, so it is not a ground either.
- **GND refused where the relay cannot be driven**, not recorded as "software
  only". This keeps one contract for every coupling value, and no channel can get
  stuck in a GND it cannot leave. The label rule shows the result honestly.
- **In force is verified, not remembered.** A record that another writer has
  silently overtaken reads as unknown, so a stale soft GND cannot keep a trace
  flattened. `fpga reinit strap_pd1213` also clears the record explicitly.
- **20M tier NONE, not PROVISIONAL.** The computed task said "send the documented
  bit, tier PROVISIONAL". The "documented bit" turned out to be a timer
  input-capture polarity bit (`0x08040734` = AT32 `tmr_input_channel_init`), and
  stock's own 20M row writes nothing recoverable. The review traced selector
  `0x14` (`0x0804BE74[0x14]` = `0x08010585`) to a menu redraw, not a TX path.
  Calling the 20M limit PROVISIONAL would claim hardware behaviour with no
  evidence. The legacy `0x1E` word is still queued when USART2 is up, so EXP-69
  can test it; a positive result there is what would promote the tier.
- **20M at boot: recorded, not transmitted.** The reconcile runs pre-scheduler on
  every build. Sending an unverified word would add boot USART traffic to builds
  that never carried it.
- **Apply refuses instead of taking the pin.** On builds outside the warm-handoff
  family PD12 may still be EXMC A17 (AF), where a write silently does nothing.
  The apply returns false ("NOT SET") rather than re-posture an analog front end
  nobody has benched in that build.
- **Legacy `0x1E` packing**: unchanged for DC/AC/20M. The software GND now packs
  as DC; it used to send code 2, a value stock's two-state coupling never had.
  This changes the wire only in non-coldtrace builds, and only for GND.
- **Shell names** follow the existing family: `fpga scope coupling` and
  `fpga scope bwlimit`, not `scope coupling`.

## Shell (bench path before the binding lands)

```
fpga scope coupling                 # boot-restore flag; per channel: label, in force (verified),
                                    #   PD12/13 cfg nibble, ODR, IDR, tier, "LABEL != IN FORCE"
fpga scope coupling 1 ac            # drive + readback; updates scope_state on success
fpga scope coupling 1 gnd           # relay held DC, soft GND flagged
fpga scope bwlimit                  # requests, last result, tier, current 0x1E cmd_hi
fpga scope bwlimit 1 on             # word, USART2 CTRL1 UEN/TE, NOT SENT / QUEUED, then the wire
                                    #   readback: tx_count before->after, pump idx/TDBEIEN, the
                                    #   frame bytes, and wire=YES / NO / UNCONFIRMED
fpga usart on                       # (existing) bring USART2 up so the word can be queued at all
```

`wire=YES` requires all three of the following:
- the newest `0x1E` frame in the control TX ring was built after the command;
- it is the newest frame of all, so the pump state is its own;
- the USART2 ISR drained it: `tx_index` = 10 and TDBEIEN clear.

A masked ISR (EXP-205's dark-wire state) shows `wire=NO` with the frame built but
`idx=0` and TDBEIEN still set. The polled pump (builds without dvom_TX) is not
read back and reports `wire=UNCONFIRMED`.

## MCP host levels

`tools/openscope_host`: `fpga scope coupling` is in `BENCH_SHELL` (same class as
`fpga scope range` / `vdiv`: a fixed relay pair, volatile); `fpga scope bwlimit`
is reviewed unsafe-only (it can put the legacy word on USART2, like `fpga usart`).

## Budget and tests

- `make guest-coldtrace-crumbs`: text 630172 (+4120), data 8 (+0), bss 226616 (+8)
  vs base 626052 / 8 / 226608. New RAM is 6 bytes of state plus 2 of alignment;
  the review fixes added no RAM. Same 9 warnings as base.
  `make guest-coldtrace-crumbs FPGA_COUPLING_BOOT_RESTORE=1` also builds clean;
  its reconcile carries the two apply calls and the default's carries none
  (checked in the disassembly).
- `make test-scope-frontend-map`, and `scripts/test_scope_frontend_map.py`:
  23 source mutants, each of which must fail the suite. 11 were added for the
  review; they include the reviewer's survivor (a never-applied channel flagged
  as soft GND), record encode/decode, the CFGHR nibble shift, a stale record
  believed after a latch move or a re-posture, and a label that shows the
  request. Registered in `scripts/run_tests.py`.
- Full gate, `python3 scripts/run_tests.py --strict`, run after building the app,
  the bootloader (low and high), stage0, stock_dispatcher, bootloader_updater and
  high_layout_updater:
  - 20/20 suites pass, 275 tests;
  - `--strict` exits 1 only for the 6 skips, all
    `mcp SDK not installed (needs Python >= 3.10)`;
  - the stock archive is present, so the flash-switcher, caplog and hybrid-patch
    suites ran.

  Neighbouring Makefile targets pass: test-config-persist, test-scope-cal,
  -timebase, -measure, -cursor, -freq, test-fpga-meter-plan, test-meter,
  test-redraw-gate, test-fft-live, test-trig-edge, test-usb-evidence,
  test-fw-loader, test-remote-proto.
- Verified on host only:
  - the pure mapping, packing and tiers;
  - the drivable-pin check, the verification rule and the label view;
  - the build.
- Not verified anywhere yet:
  - that the relay moves on unit #3 at runtime. PD12 was bench-confirmed on
    2026-08-15 by driving the pin directly on that month's bench unit, not
    through this function, and never on unit #3;
  - CH2/PD13 at all;
  - anything about the 20M limit.

  See `docs/experiments/2026-10-02-69-coupling-bwlimit-unit3.md`.
