# UX phase 1, leaf `buttons`: hold-to-accelerate (piece 9, driver half)

Branch `ux/leaf-buttons`, base `integration/2026-10-01` (79fc800).
Files: `firmware/src/drivers/button_scan.c/.h`, `firmware/tests/test_button_scan.c`,
two targets in `firmware/Makefile`. Nothing else is touched. The other half of
piece 9, "OK switches cursor", belongs to the key-map rewrite.

## What the driver gives consumers

The queue is unchanged. It still carries a bare `button_id_t`, and every
existing consumer receives the same events on the same scan ticks. The host
test checks this tick by tick against the pre-change ISR loop, transcribed
verbatim. What is new is three functions in `button_scan.h`:

| Function | Returns |
|---|---|
| `uint8_t button_event_repeats(button_id_t id)` | The **repeat ordinal** of the most recent event queued for `id`: 0 for the confirmed press (and for every injected/remote press), *n* for the *n*-th auto-repeat of a held UP/DOWN/LEFT/RIGHT. It saturates at 255. Other keys always read 0. Out-of-range ids read 0. |
| `uint8_t button_accel_step(uint8_t repeats)` | A suggested multiplier: 1, 2, 5 or 10 (table below). |
| `uint16_t button_debounce_tick(...)` | The pure per-tick state machine. The ISR and the host test call it. Consumers do not need it. |

### Semantics of the ordinal (read this before binding)

- The ISR writes the ordinal into a per-id latch **before** `xQueueSendFromISR`.
  `button_scan_inject()` writes 0 before `xQueueSend`. When the input task
  calls `button_event_repeats(id)` while handling a dequeued `id`, it gets that
  event's ordinal.
- One inexact case: if the consumer lags by a full repeat interval and a newer
  event for the same key is already queued, it reads the newer, larger ordinal
  of the same hold, so it can be at most one repeat ahead. It never reads a
  value from an older hold. A new press latches 0.
- The ISR writes and the task reads with single-byte accesses, which are atomic
  on the Cortex-M4. No critical section is needed.
- **Remote and agent presses never accelerate.** An injected press latches 0,
  so it always gives step x1. The protocol has no "hold", so an agent moves N
  units by sending N presses. A person holding the key gets the multiplier. This
  difference is deliberate: a remote press is one step, deterministically.
- **Release resets the count.** Any not-pressed tick clears the key, and the
  next press starts again at ordinal 0.

### Accelerator table (thresholds in ordinals; time is PROVISIONAL)

Ordinal *n* is queued `250 + 75*(n-1)` scan ticks after the confirmed press.
The press itself comes 70 ticks after first contact. The tick **rate** is not
measured (see the next section), so both readings are given:

| ordinal | step | after the press @500 Hz | @1 kHz |
|---|---|---|---|
| 0..4 | x1 | 0 .. 0.95 s | 0 .. 0.475 s |
| 5..10 | x2 | 1.10 .. 1.85 s | 0.55 .. 0.925 s |
| 11..17 | x5 | 2.00 .. 2.90 s | 1.00 .. 1.45 s |
| 18..255 | x10 | 3.05 s .. | 1.525 s .. |

The thresholds were chosen for the 500 Hz reading (about 1/2/3 s). If the
bench says 1 kHz, the binding owner can double the three thresholds
(`ACCEL_X*_FROM` in `button_scan.c`) to keep the same feel in seconds. The
host test pins 5/11/18 and the time table, so it must be updated in the same
commit.

## The tick rate is UNMEASURED: 500 Hz or 1 kHz

TMR3 is programmed with DIV=11999 and PR=19, so the rate is `TMR3CLK / 240000`
(`button_scan.c`, `button_scan_init`).

- **500 Hz** if TMR3CLK = PCLK1 = 120 MHz (APB1 = HCLK/2,
  `firmware/src/at32f403a_407_clock.c:79`). This is what the old source comment,
  `button_scan_algorithm.md` §"TMR3 Configuration", `ui-map-2026-10-02.md:44`
  (140 / 500 / 150 ms) and the task brief assume.
- **1 kHz** if the AT32 clocks APB1 timers at 2 x PCLK1 when the APB1 prescaler
  is not 1, as the STM32F1 does. `reverse_engineering/analysis_v120/master_init_decode_diff_2026-06-13.md:463`
  argues for this. Artery's own examples contradict each other:
  - `project/at_start_f403a/examples/rtc/lick_calibration/src/main.c:208` uses `apb1_freq * 2` for TMR5.
  - `examples/tmr/oc_toggle_tmr3/src/main.c:107,116` reaches its stated 12 MHz only if TMR3CLK = 120 MHz.

  Both examples use the same 240 MHz / APB1/2 clock config.

At 1 kHz the debounce is 70 ms, the first repeat 250 ms and the cadence 75 ms
(13.3 repeats/s), half of every figure quoted so far. Nothing on disk settles
it. The driver now counts scan ticks in `s_scan_ticks` (4 bytes) so the rate
can be measured with the existing `mem read` shell command (procedure in
"Hardware verification"). TMR3 `DIV` is deliberately **not** changed:
changing it would change debounce and repeat timing for every consumer, and
that decision needs the measurement first.

## Intended call sites (for the key-map / binding work)

Read the ordinal once, at the top of the handler, before anything that can
block:

```c
/* input_handler.c, input_handle_button() (line 225 at 79fc800), first lines */
const uint8_t k = button_accel_step(button_event_repeats(button));
```

The alternative is `main.c:752`, right after `xQueueReceive`, passing `k`
down. Either works. Do not read it after a blocking call, because the latch
can move on.

| Where (79fc800 line numbers) | Today | With acceleration |
|---|---|---|
| Cursor move, UP `input_handler.c:549` / DOWN `:624` | `scope_cursor_move(∓4)` | `scope_cursor_move(∓(int16_t)(B * k))`. With B = 1 px a hold reaches 10 px/event. B = 2 keeps today's coarse feel at ~x2. The new map also moves cursors with LEFT/RIGHT (`:704`/`:786` today switch cursor, which becomes OK's job): same call. |
| Trigger level, UP `:561` / DOWN `:636` | `scope_adjust_trigger_level(ss, ±1)` steps ±5 on a ±100 scale (`scope_state.c:170-175`) | Pass `±k`. Passing it unchanged makes x10 equal 50 counts, half the range per event. **Suggestion only:** drop the helper's internal `* 5` so the steps run 1..10. This has a side effect: a single tap would move 1 count instead of today's 5, a behaviour change for every press, not just holds. That is the key-map owner's call (their file). Keep the single writer `fpga_apply_trigger_level()` per event. |
| Trigger position, LEFT `:738` / RIGHT `:817` | `trig_x ∓ 16` px | `trig_x ∓ (B * k)` with B ≈ 2 px (2..20 px per event), clamp unchanged. |
| Siggen frequency (piece 19, "free frequency") | Preset cycle only (`:471`) | New control: a digit-or-decade step times `k`. The consumer decides the base. |
| Channel offset / position (piece 3) | No control today | Same pattern as the cursor. |
| Menu numeric value rows (piece 1, LEFT/RIGHT on a value) | — | May use `k`. |

**Must NOT accelerate** (one press = one rung or row, auto-repeat stays):

- V/div ladder (`:574`/`:649`, `scope_adjust_vdiv(ch, ±1)`).
- Time/div ladder (`:746`/`:825`, `scope_adjust_timebase(ss, ±1)`).
- Menu row navigation (UP/DOWN in settings, `:532-545`).
- The siggen amplitude ladder {0.1 .. 3.3 Vpp}.
- The fuse rating list.
- Mode or view cycles.

## Inherited quirks, kept on purpose (no behaviour change)

1. A single not-pressed scan tick mid-hold resets the key. A one-tick contact
   dropout re-confirms as a new press 70 ticks later, with the ordinal back
   at 0.
2. The repeat counter saturates at 0xFFFE, and `(0xFFFE-250) % 75 != 0`, so
   auto-repeat stops after 65,534 ticks of continuous hold (131 s @500 Hz,
   65.5 s @1 kHz) until release. The host test shows the old ISR emitting 872
   events in a 70,000-tick hold, the last at tick 65,570, and the new code
   matching it.

Fixing either would change what existing consumers receive. If wanted, do it
as its own reviewed change.

## Cost

`make guest-coldtrace-crumbs`, against 79fc800 (text 626052, data 8, bss 226608):

- text +120 B
- data 0
- bss +24 B (symbols: `s_event_repeats` 16 B + `s_scan_ticks` 4 B; the rest is section alignment)

`button_accel_step` and `button_event_repeats` are garbage-collected until a
caller exists, and then cost a few dozen bytes of flash. There is no new task
and no new buffer. The ISR keeps the same per-key state (15 B debounce + 30 B
repeat). The ordinal is derived from the existing repeat counter, not stored
per key.

## Tests

`make -C firmware test-button-scan`, `tests/test_button_scan.c`, 873 checks:

- Debounce at exactly 70, for all 15 keys.
- A 69-tick tap never confirms.
- A one-tick dropout restarts the count.
- Only the arrows repeat.
- Cadence 70, 320, 395, ... with ordinals 0, 1, 2, ...
- The ordinal resets on release.
- Two arrows keep independent clocks.
- The ordinal saturates at 255 rather than wrapping.
- **Tick-identical emits against the verbatim pre-change ISR**: 3 x 1 M random
  ticks over all 15 keys (about 50 k events each), a 70,000-tick hold and an
  all-keys hold.
- Accelerator thresholds, the time table above, and a displacement table.

Negative controls: 8 state-machine mutants and 3 accelerator mutants, all
caught. Separately, 10 mutations of the real `button_scan.c` were tried; 9
turn the default target red. The tenth, removing the accessor's bounds check,
is caught by `make test-button-scan-san`, which runs the same test under
ASan and UBSan. The oracle was checked mechanically: diffed against
`git show 79fc800:firmware/src/drivers/button_scan.c` lines 48-58 and 207-229,
it differs only in the two `xQueueSendFromISR` lines that became
`sent |= mask`.

## Hardware verification (pre-registered, not done: no hardware in this session)

1. **Tick rate (settles every ms figure).**
   - Take the address from the ELF of the image **actually flashed**. It
     moves between images; on this branch's `guest-coldtrace-crumbs` build it
     was `0x2000EAB0`. Get it with
     `arm-none-eabi-nm firmware/build/firmware.elf | grep s_scan_ticks`.
   - Read the 32-bit counter twice, about 10 s apart, noting the host time
     of each read:
     `python3 -m openscope shell "mem read 0x2000EAB0"`.
     The shell's `mem read <hex_addr> [count]` prints 32-bit words
     (`usb_debug.c:1801`, row at `:7885`). Through the MCP `scope_shell` it
     is only allowed at `--level unsafe`, because `mem read` has no address
     guard (`tools/openscope_host/tests/test_mcp_server.py:422-426`). The
     operator CLI is the intended path.
   - Prediction: Δcount / Δt ≈ **500 /s** means 500 Hz; ≈ **1000 /s** means
     1 kHz. Anything more than ±2 % from both means the timer is not
     configured as we think, so stop.
   - The result turns the time columns above from PROVISIONAL into MEASURED.
2. **No regression for current consumers** (before any binding).
   - With today's map, hold RIGHT in scope base state.
   - The time/div should step once on press, then repeat. The first repeat
     comes 0.5 s after the press at 500 Hz (0.25 s at 1 kHz), then every
     0.15 s (0.075 s).
   - It must look exactly as on 79fc800, because the event stream is unchanged.
3. **Acceleration** (after the binding lands; cursor with B = 1 px).
   - Hold RIGHT from contact and count the units moved.
   - Predicted units (events), from the host test's table:

     | hold from contact | @500 Hz | @1 kHz |
     |---|---|---|
     | 1 s | 4 (4) | 17 (11) |
     | 2 s | 17 (11) | 112 (24) |
     | 3 s | 47 (17) | 242 (37) |

   - Human release timing gives about one event of slack.
   - A remote `press RIGHT` must always move exactly 1 unit.
