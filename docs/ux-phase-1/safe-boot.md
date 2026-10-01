# Safe boot: faults reset, crash loops land in a USB-only safe mode

Branch `ux/leaf-safeboot`, 2026-10-02. Guest builds only (the shipped
`guest-coldtrace-crumbs` and every other `GUEST_BUILD` image). **Nothing here
has run on hardware yet**; see [What is not verified](#what-is-not-verified).

## Why

New UI code is about to be installed on an unattended unit over USB
(`scripts/cdc_flash.py`: `fwload` + `fwapply`). Before this change, in a guest
build:

- the IWDG is never armed (`main.c`, `#ifndef GUEST_BUILD watchdog_init()`),
- the fault handler wrote its `.noinit` record and then spun forever
  (`fault.c`, "Stop here rather than resetting"),
- the stack-overflow and malloc-failed hooks drew a red screen and spun forever
  (their comment "Watchdog will reset us" was false in guest builds),
- a `configASSERT` drew a red screen and reset — so an assert during boot reset
  straight into itself, forever.

Every one of those leaves the USB shell unreachable. The only ways back were a
power cycle or a MENU+power IAP recovery, both of which need a human.

## Behaviour

### Every fatal path counts and resets

`FAULT_RESET_ON_FAULT` (`firmware/src/drivers/fault.h`) defaults to **1 when
`GUEST_BUILD` is defined, 0 otherwise**. With 1, `fault_stop_or_reset()` ends
every fatal path:

| path | before | now (guest) |
|---|---|---|
| HardFault / MemManage / BusFault / UsageFault (`fault.c`) | record, spin | record (magic written), count, wait, reset |
| `configASSERT` (`watchdog.c` `fault_assert`) | red screen, reset | red screen, count, wait, reset |
| stack overflow hook (`main.c`) | red screen, spin | red screen, count, wait, reset |
| malloc-failed hook (`main.c`) | red screen, spin | red screen, count, wait, reset |

"Count" is one plain memory write to the crash streak (below). "Wait" is
~0.75 s: `DWT->CYCCNT` is used as an early exit only when `fault_init()` left it
running (DEMCR.TRCENA and DWT_CTRL.CYCCNTENA set); a fixed iteration count
(60 M) is the bound, so a debugger that stops CYCCNT cannot hang it. "Reset" is
SYSRESETREQ written to `SCB->AIRCR` with VECTKEY, PRIGROUP preserved, `__DSB()`
before and after — what CMSIS `NVIC_SystemReset()` does. The handler path
touches nothing but memory and core registers: no FreeRTOS, no LCD, no printf.

With `FAULT_RESET_ON_FAULT=0` (every non-guest build, or a guest build made with
`-DFAULT_RESET_ON_FAULT=0` for an SWD session) nothing changes: the fault
handler and the hooks halt, an assert resets at once (PR #13), there is no
streak and no safe mode, and `.noinit` keeps its old layout. Checked on the
default `make` image: `fault_capture_c` still ends in the same bare `b .` as
its parent, `.noinit` is still 0x94 bytes, no `safe_mode` symbol is linked
(text +100 B for the shell's `safe boot: not in this build` line and the
`SC_SAFE` checks, bss +0).

### The crash streak

`g_boot_streak`, 8 bytes in `.noinit`: `{count, check}` with
`check = ~count ^ 0x5AFEB007` (`firmware/src/util/safe_boot.c`).

- A record is trusted only if `check` matches **and** `count <= 255`. After a
  power cycle `.noinit` holds SRAM noise; noise, `{0,0}`, `{~0,~0}` and the
  `{n, ~n}` complement idiom all read as "no streak".
- Each fatal path stores `count + 1` (an untrusted record counts as 0;
  saturates at 255).
- `vOneSecondTimerCallback` (`main.c`, the existing 1 s timer) rewrites it as a
  valid zero once `uptime_seconds >= 20`. `uptime_seconds` starts at scheduler
  start, so the window opens after init (FPGA config included). One write per
  boot, not one per second.
- A torn write (a reset between the two stores) fails the check: a count can be
  lost, never invented.

### Safe mode

`safe_mode_boot_gate()` runs in `main()` immediately after
`system_clock_config()`. If the streak is **≥ 2** — the last two boots each
crashed before 20 s of uptime — it stores a valid zero (*consumes* the streak)
and never returns. What it then starts, and why:

| started | why safe mode needs it |
|---|---|
| clock tree (already up) | USB runs from the 48 MHz HICK with ACC trim; `delay_ms`, `usb_delay_*` and the RTOS tick assume 240 MHz |
| NVIC priority grouping (reset default) | nothing in `firmware/src` sets PRIGROUP, so a normal boot runs on the reset default too; the USB IRQ priority (6) and FreeRTOS's PRIGROUP check see the same encoding |
| PC9 power hold (already HIGH) | first lines of `main()`; `fwl_ram_install()` re-asserts it before erasing |
| GPIOA/B/D/E, IOMUX, XMC clocks | what `main()` enables next: LCD bus (D/E/XMC), PB8 and SPI2 (B/IOMUX) |
| LCD + PB8 backlight, one static screen | for whoever finds the unit; a verbatim copy of `main.c`'s proven bring-up |
| `flash_fs_init()` | creates the W25Q mutex; every `flash_fs_raw_*` the loader reaches returns ERR_MUTEX without it. SPI2 and the region binding are lazy |
| `usb_debug_init()` + the `usb_dbg` task | the CDC device; the task routes RX to `fw_loader` and lends it its scratch buffer |
| scheduler | the shell task, the loader's timeouts and the flash mutex all need it |

Not started: FPGA config, battery ADC/monitor, button scan (the POWER button
does nothing), DAC/siggen, settings restore, meter/display/input tasks, the
health timer, the 1 s timer, the IWDG. New RAM: 8 bytes (`.noinit`); in
`guest-coldtrace-crumbs` the one-byte safe-mode flag lands in existing `.bss`
padding.

The screen reads:

```
SAFE MODE
2 crashing boots in a row (<20s).
USB shell only. App, FPGA, buttons and
battery monitor are NOT running.

Reinstall firmware over USB
(scripts/cdc_flash.py, or fwswap),
or pinhole reset / power cycle to
try a normal boot again.

Last recorded fault (may be older):
USAGE pc=... lr=... cfsr=... t=...
```

"May be older": `g_fault` survives until the next fault overwrites it, and an
assert or a hook writes no fault record, so the last recorded fault can predate
the loop. The screen says "No fault record: assert/stack/heap?" when there is
none.

#### The shell in safe mode

- The banner is preceded by a `SAFE MODE: ...` block (streak, what is not
  running, the way out, uptime in safe mode, the last recorded fault). Per
  EXP-65 only the first 64 bytes of a banner reach a host that opens the port
  late, so `version` and `usbstat` print the same block; on a normal boot they
  print `safe boot: armed; crash streak N of 2 (cleared after 20 s up)`.
- Only rows flagged `SC_SAFE` run: `help`, `?`, `version`, `usbstat`,
  `usbstat heal`, `fwload`, `fwstat`, `fwapply`, `fwswap`, `fwcrumb`,
  `fwcrumb clear`. Everything else answers `'<cmd>' is off in SAFE MODE`. A row
  outside that set would reach FPGA, queue or acquisition state that was never
  created; a `configASSERT` there counts as a crash and throws the unit out of
  safe mode, into the image that crashes. `uptime` is refused too: the 1 s
  timer that advances it does not run.
- `scripts/test_shell_table.py` enforces it: every command `cdc_flash.py`
  sends carries `SC_SAFE`, the set above is pinned, no `SC_SAFE` handler
  references FPGA/SPI3/queue/meter/scope state, and the safe-mode text avoids
  the tokens `cdc_flash.py` waits or aborts on (`GO `, `fwload:`, `STAGED`,
  `ERROR`, `recovery`).
- The remote protocol (`esp_comm`) is untouched: same frame layout, and its
  providers read RAM only, so they answer WRONG_MODE / NO_DATA.

### Getting out

| action | result |
|---|---|
| `python3 scripts/cdc_flash.py <image>` (fwload + fwapply), or `fwswap a\|b` | installs and resets into the image; the streak was consumed on entry, so it boots normally |
| pinhole reset, USB attached | SRAM survives, streak is 0: a normal boot is tried. If the image still crashes, two more crashing boots bring safe mode back |
| pinhole reset, battery only | expected, not observed: the rail drops in reset (PC9 is released) and the unit powers off |
| power cycle | SRAM is lost, the streak reads as noise = no streak: a normal boot |
| MENU + power (factory IAP) | unchanged: the factory IAP is below 0x08007000 and nothing here touches it |

Entering consumes the streak on purpose. Left in place, safe mode would be
sticky across resets — including the SYSRESETREQ at the end of `fwapply`, so a
freshly installed image whose `.noinit` happened to sit at the same address
would boot straight back into safe mode. The cost: a crash *inside* safe mode
counts from zero, so one more normal boot is tried before safe mode returns.

### Timeline of a boot-time crash loop

1. Boot 1 crashes (say ~10 s after the shell starts) → streak 1, ~0.75 s,
   reset. The factory IAP runs and hands over to the app again.
2. Boot 2 crashes → streak 2, reset.
3. Boot 3: the gate sees 2, stores 0, paints the screen, USB enumerates and
   stays.

A unit that crashes **later than 20 s** after every boot keeps resetting and
never reaches safe mode (each crash starts a fresh streak of 1). It is
reachable over USB for those ~20+ s windows, but a ~600 KB `fwload` may not fit
in one. That is the documented limit of the 20 s window
(`test_late_crash_starts_fresh` pins it).

## Memory layout and the PR #48 evidence record

`.noinit` is placed after `.bss` and holds, in link order, `g_usb_ev` (52 B,
PR #48 / issue #39), `g_fault` (96 B), `g_boot_streak` (8 B).
`safe_mode.c` is listed after `fault.c` in `C_SOURCES` so the streak lands
last. In `guest-coldtrace-crumbs` this branch leaves `.bss` the same size, so:

| symbol | parent (79fc800) | this branch |
|---|---|---|
| `g_usb_ev` | 0x2003750c | 0x2003750c |
| `g_fault` | 0x20037540 | 0x20037540 |
| `g_boot_streak` | — | 0x200375a0 |
| `end` | 0x200375a0 | 0x200375a8 |

Installing this build over its parent therefore keeps the `usbstat`
"previous session" line. **Any build that changes `.bss` or `.data` size — the
menu rewrite will — moves all three**: the first boot after installing it reads
`previous session: none`, no previous fault, and no streak. That is the
expected direction for every one of them (nothing is invented), and it is why
EXP-65 suggested a fixed `.noinit` address as a follow-up.

The streak is the `.noinit` object nearest the initial MSP (`_estack`
0x20037FE0, 2624 bytes above it). `main()` runs its whole init on that stack
before the scheduler resets it. `-fstack-usage` puts every frame on the init
path at ≤ 136 B (`fault_init` 136, `safe_mode_boot_gate` 96, `fpga_init` 64,
`main` 56), and EXP-65's surviving `g_usb_ev` shows the stack never reached
2720 B on that build. Not measured at runtime for this one.

## Provoking it on the bench

No crash command was added. The existing build flag `FAULT_SELFTEST`
(`make guest-faulttest`) executes `udf #0` from the shell task ~10 s after the
shell starts (1000 loop passes of ~10 ms when idle; sooner with USB traffic) —
inside the 20 s window, so it reproduces the crash loop on its own. The
self-test is skipped in safe mode (it lives in the one task safe mode keeps),
so the unit stays there.

Use a unit where `fwapply` is proven (unit #3, EXP-62/65; `cdc_flash.py`'s
header still warns about unit #1). USB attached throughout.

1. Run a safe-boot guest image (this branch's `make guest-coldtrace-crumbs`)
   and cache it for the way back:
   `python3 scripts/cdc_flash.py firmware/build/firmware.bin --slot a --stage-only`.
   `version` should end with `safe boot: armed; crash streak 0 of 2`.
2. `make -C firmware guest-faulttest`, then
   `python3 scripts/cdc_flash.py firmware/build/firmware.bin --slot b`.
3. Expect: boot, shell up, ~10 s, the port drops (UsageFault), ~0.75 s, reset;
   the same again; then the SAFE MODE screen and a port that stays.
   About 30 s in total, depending on boot time.
4. `version` (or the banner): `SAFE MODE: 2 crashing boots in a row`, and
   `last recorded fault (may be older): USAGE pc=... cfsr=00010000` (UNDEFINSTR
   is CFSR bit 16). `status` → `'status' is off in SAFE MODE`.
5. Leave it a few minutes: it must still be in safe mode.
6. `fwswap a` → normal boot of the cached image; after 20 s `version` reads
   `crash streak 0 of 2`.
7. Optional: from step 5, a pinhole reset with USB attached should give two
   more crashing boots of the faulttest image and safe mode again.

A second candidate, **not verified**: `mem read` of an unmapped address from
the shell within 20 s of each boot. Which addresses fault on this AT32 (rather
than return garbage) has not been checked; verify one on the bench before
relying on it. The MCP server allows `mem read` only at `--level unsafe`
(`tools/openscope_host`); run it yourself with `python3 -m openscope shell`.
Safe mode itself refuses it.

The assert, stack-overflow and malloc-failed paths have no bench trigger and
are covered by reading the code only.

## Tests

- `make -C firmware test-safe-boot`: 15 host cases over the pure module — trust
  rule against 200 000 noise records, small counts with wrong checks, single bit
  flips and structured patterns; threshold exactly 2; first crash after noise
  stores 1; saturation; boot verdict and consumption; an end-to-end model of
  crash, crash, safe mode, reset retries; the 20 s window; one write per boot;
  late crashes never accumulate.
- `python3 scripts/test_safe_boot.py`: applies 12 single-guard mutants to
  `safe_boot.c` and requires the suite to fail on each; also checks the unit
  stays handler-safe (only its own header, no libc/RTOS/HAL calls). Registered
  in `scripts/run_tests.py`.
- `python3 scripts/test_shell_table.py`: the safe-mode invariants above, each
  checked against a mutant while writing them.

## What is not verified

Everything below is read from the source or the linker map; none of it has
run on a unit.

- That the fault handler's SYSRESETREQ goes through the factory IAP and back
  into the app with `.noinit` intact. The installer's identical SYSRESETREQ did
  (EXP-65), which is the basis for expecting it.
- The ~0.75 s wait (CYCCNT running at fault time is assumed; the no-CYCCNT
  iteration count is uncalibrated). A fault before `system_clock_config()`
  would wait ~22 s at the 8 MHz HICK.
- The safe-mode LCD screen (the bring-up is a copy of `main.c`'s, unchanged).
- USB enumeration, `fwload`, `fwapply` and `fwswap` from safe mode. The
  dependency set is traced from `cdc_flash.py`, `usb_debug.c` and
  `fw_loader.c`, not exercised.
- That no IWDG runs on guest units. Nothing feeds it in safe mode. Indirect
  evidence that it does not: guest units that faulted or hung (EXP-57's hung
  installer, the 2026-08-11 HardFault hunt) stayed frozen rather than resetting.
- Battery-only behaviour. Expected: the first crash's reset drops PC9 and the
  unit powers off, taking the streak with SRAM — safe boot is a USB-power
  feature. In safe mode on battery nothing monitors the cell and POWER does
  nothing; the pinhole reset turns it off.
- The assert, stack-overflow and malloc-failed paths (no trigger exists).
- MSP stack depth during `main()` versus the streak's address (static estimate
  only, above).

Not covered at all, by design:

- **Hangs.** A deadlock or infinite loop is not a fault. Guest builds still arm
  no IWDG, so a hung unit stays hung. The next step would be arming it in guest
  builds and counting IWDG resets (RCC reset-cause flags) as crashes.
- **Lockup.** A fault inside the fault handler (e.g. MSP overflow) locks the
  core; whether the AT32 resets on LOCKUP is unknown.
- **Late crash loops** (> 20 s after every boot), see the timeline above.
- **The assert red screen's advice.** `fault_display()` still says "hold
  POWER+PRM at boot for recovery", which is the HID bootloader's recovery, not
  the factory IAP's (MENU+power). It now precedes every assert reset in guest
  builds; the text is unchanged here.
