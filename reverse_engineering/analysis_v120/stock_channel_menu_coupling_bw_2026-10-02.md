# Stock's channel menu: Coupling is a two-state relay, "20M Limit" writes nothing, and `config_bitfield_a` is a timer (2026-10-02)

Desk work on `APP_2C53T_V1.2.0_251015.bin`, disassembled with
`arm-none-eabi-objdump -D -b binary -m arm -M force-thumb --adjust-vma=0x08007000`.
**All addresses are FLASH convention** (stock app linked at `0x08007000`).
State base `ms` = `0x200000F8`. Done for UX piece 18 (coupling and 20 MHz
limit to the hardware); consumer: `firmware/src/drivers/scope_frontend_map.h`.

> **2026-10-05:** that consumer no longer exists. In the merge of upstream
> `9170a50` into the UX branch, `scope_frontend_map.c/.h` and their test were
> removed in favour of upstream's `fpga_apply_coupling()` (EXP-70, bench
> measured on both channels), the one writer of PD12/PD13. The 20M row
> follows upstream too: greyed, "n/a" (`firmware/src/ui/coupling_row.h`).
> The findings below are unchanged.

## 1. The channel menu has five rows

Row labels, table at `0x08014198` (5 pointers per language, Chinese then English):

| row | zh | en | state byte (CH1 / CH2) |
|---|---|---|---|
| 0 | 通道开关: | `Channel:` | `ms[0x14]` bit 0 / bit 1 (channel mask) |
| 1 | 探头比例: | `Probe:` | `ms[6]` / `ms[7]` |
| 2 | 耦合类型: | `Coupling:` | `ms[0]` / `ms[1]` |
| 3 | FFT: | `FFT:` | `ms[10]` / `ms[11]` |
| 4 | 20M带宽限制: | `20M Limit:` | `ms[8]` / `ms[9]` |

How the bytes were tied to the rows:

- **Handler** (`0x0800BD60`, the scope settings handler of `desk_sweep_2026-08-15.md` §4).
  `0x0800BF3E`: `r0 = ms[0xF6A] & 0xF` (sub-menu type); TBH at `0x0800BF52` sends
  types 3 and 4 (the CH1 and CH2 menus) to `0x0800BF66`. There `r1 = ms[0xF6B]`
  (selected row, `cmp r1,#4; bhi` = five rows) and the TBH at `0x0800BF70`
  dispatches with `r0` still = 3 (CH1) / 4 (CH2):

  | row | target | operation |
  |---|---|---|
  | 0 | `0x0800BF7E` | edits `ms[0x14]` (channel mask) |
  | 1 | `0x0800C82E` | `ldrb r1,[r5+r0+3]!` → toggle `ms[6]`/`ms[7]` |
  | 2 | `0x0800C836` | `ldrb r1,[r5+r0-3]`; `clz`/`lsrs #5` at `0x0800C83C`/`0x0800C840` = **boolean NOT** → `ms[0]`/`ms[1]`; then GPIOD writes `0x0800C846..0x0800C93E` |
  | 3 | `0x0800C85E` | `ldrb r1,[r5+r0+7]!` → toggle `ms[10]`/`ms[11]` |
  | 4 | `0x0800C826` | `ldrb r1,[r5+r0+5]!` → toggle `ms[8]`/`ms[9]` |

  Rows 1, 3 and 4 share the toggle at `0x0800C864..0x0800C86C` (`ite eq` 0→1,
  else 0; `strb`) and branch to the common tail `0x0800CB1E`, which sets
  `ms[0xF69] = 1` and posts display selector `0x14` to the queue at `0x20002D6C`
  (`xQueueSend` via `0x08041CF0`, byte staged at `0x20002D53`). **No GPIO, SPI3
  (`0x20002D78`) or USART (`0x20002D74`) access on rows 1, 3, 4.**

- **Renderer** (`0x08013338`). `0x08013542..0x0801354A` sets `r0 = 1` for type 3,
  `2` for type 4; the per-row TBB at `0x08013558` reads `ms[0x14] & r0` (row 0),
  `ms[r0+5]` (row 1, value table `0x0804C7BC` = `"X1","X10"`), `ms[r0-1]` (row 2,
  value table `0x0804C7C4` = `"AC","DC"`), `ms[r0+9]` (row 3, value table
  `0x080141CC` = `"OFF","ON"`). That loop draws rows 0..3; row 4 is drawn elsewhere
  (not traced).

- **FFT consumer** of `ms[10]`/`ms[11]`: `0x080251E4` loops over the enabled
  channels, gates on `ms[10+ch] != 0` at `0x0802525A`, allocates 1024/512-byte
  buffers (`0x0803ACFC`), runs radix-2 butterflies (`0x080253E8..0x0802551E`), a
  bit-reversal pass driven by the table at `0x0806E4D0`, and `vsqrt` magnitudes
  (`0x08025600..`). So row 3 is the per-channel FFT, confirming the row↔byte map.

## 2. Coupling: two states, a real relay, no GND

- The toggle is a boolean NOT (`clz`/`lsrs`), the value table has exactly two
  entries (`"AC"` = 0, `"DC"` = 1; the next pointers are trigger-menu labels),
  so **stock has no GND coupling**.
- `0x0800C846`: `ms[0] != 0` → GPIOD BSRR (`0x40011410`) = `0x1000` (PD12 HIGH),
  else GPIOD BRR (`0x40011414`) = `0x1000` (`0x0800C916..0x0800C922`); `ms[1]`
  → `0x2000` (PD13) the same way (`0x0800C924..0x0800C93E`).
- Boot restore, same polarity, twice: `0x0802C58E..` and `0x0802E24E..0x0802E272`
  (the latter right after `gpio_mux_portc_porte(ms[2])` / `gpio_mux_porta_portb(ms[3])`
  at `0x0802E242`/`0x0802E24A`, i.e. ranges first, then coupling).
- Bench: CH1 both states measured 2026-08-15 (`firmware/src/drivers/fpga.c`,
  "AC/DC COUPLING RELAYS" block). CH2 (PD13): stock decode only.
- PC12 / PA15 are input-PATH selects, not a disconnect (bench 2026-08-15:
  ~30× attenuation, not silence; `fpga.c` relay-table comment). Nothing else in
  the front end is a known "ground the input" switch.

## 3. "20M Limit": no hardware writer recovered

- Readers of `ms[8]`/`ms[9]` found: the config serializer (`0x08029624`,
  `0x08029632`: packed as `ms[8] | ms[9]<<8` next to `ms[0xF64]` into the save
  buffer) and the boot restore (`0x0802CE54`, `0x0802CE58`: `strb` from the saved
  word). Neither is followed by a GPIO, SPI3-queue or USART-queue write.
- The FPGA's runtime SPI3 command set is opcodes `01..09` (+`0A`), none of which
  carries a bandwidth bit (`spi3_runtime_dispatch_2026-08-15.md`).
- **Method and its limits.** Every function that materialises `0x200000F8` with
  `movw/movt` was scanned for immediate-offset byte loads at +8..+11. The image
  has no literal-pool copy of these addresses (the only `0x200000FF`/`0x20000100`
  words lie inside the FPGA bitstream blob, `0x08055D1C..`). **Not covered:**
  register-offset loads (`ldrb rX,[rY,rZ]`), a state pointer passed in as an
  argument, the row-4 drawing path, and the handler of display selector `0x14`
  (reached through the dispatch table). So: *no writer recovered*, not *proven
  absent*. It is possible stock's 20M Limit is itself cosmetic; it is also
  possible the selector-0x14 path transmits it.

## 4. `config_bitfield_a` bit 1/3/5/7 is the AT32 timer input-capture setup

`FPGA_PROTOCOL_COMPLETE.md` §9, `SCOPE_CMD_PARAMETERS.md` and
`HARDWARE_PINOUT.md` "AC/DC Coupling" read the routine at legacy `0x08039734`
(flash **`0x08040734`**) as a scope-channel config writer: bit 1/5 = AC/DC,
bit 3/7 = BW limit. Its body is the AT32 HAL `tmr_input_channel_init()`
(an older two-argument variant that clears the input divider):

| stock `0x08040734` | AT32 HAL (`at32f403a_407_tmr.c`) |
|---|---|
| TBB on `param[0]` ∈ {0,2,4,6}; 1/3/5 return | `TMR_SELECT_CHANNEL_1/2/3/4` = 0/2/4/6 (1C/2C/3C = 1/3/5) |
| `+0x20` bits {1,3} / {5,7} / {9,11} / {13} ← `param[1]` bit 0, bit 1 | `cctrl` C*x*P / C*x*CP ← `input_polarity_select` (rising 0, falling 1, both 3); channel 4 has no C4CP |
| `+0x18`/`+0x1C` 2-bit field ← `param[2]`, 4-bit field ← `param[3]` | `cm1`/`cm2` C*x*C ← `input_mapped_select`, C*x*DF ← `input_filter_value` |
| clear `0xC` / `0xC00` | C*x*IDIV (divider) |
| `+0x20 \|= 0x1 / 0x10 / 0x100 / 0x1000` | C*x*EN = TRUE |

Corroborated by its callers passing TMR base addresses (`fpga_task_annotated.c`
note on this function; `usart_tx_config_writer_ripcord_reconcile_2026-06-13.md`
§1: zero peripheral access in the body, register-image writes only). **There is
no coupling or bandwidth bit here.** The same correction applies to the AC/DC
claim: coupling is the PD12/PD13 relay, driven directly by the menu (§2).

## 5. What this means for the firmware

- Coupling DC/AC → PD12/PD13, CH1 MEASURED, CH2 PROVISIONAL.
- GND → software (relay held at DC, zero line drawn, measurements suppressed).
- 20M Limit → tier NONE. The legacy `0x1E` USART word (`fpga.c`,
  `FPGA_CMD_COUPLING`) has a project-guessed `cmd_hi` packing and is only an
  experiment.

> **Update 2026-10-05 (merge with upstream `9170a50`).** Upstream EXP-70
> (`docs/experiments/2026-10-03-70-coupling-and-save-were-inert-or-wrong.md`)
> drives PD12/PD13 through one writer and validated it on unit #1, both
> channels. It drops GND (no ground path, so no software GND either) and shows
> the 20M limit as "n/a". The firmware follows upstream; the planned EXP-69 run
> of this leaf was withdrawn (that number is upstream's mask experiment).
> See `docs/ux-phase-1/frontend.md`.
