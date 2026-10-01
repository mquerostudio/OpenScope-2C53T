# W25Q region layer (plan item C1)

Design note for `firmware/src/drivers/flash_regions.{c,h}`. The code comments are
the primary reference; this is the one-page version for anyone building on it
(C2 streaming screenshot, D1 module loader, user calibration).

## What it is

A static region table plus a bounds-checked allocator over the W25Q128JV. Not a
filesystem, no FatFS, ~600 lines including comments.

## What it is for

**Not wear.** 100,000 P/E cycles per 4 KB sector is ~274 years at one erase a
day. The hazard is a **stray erase destroying data we cannot regenerate**: the
stock UI assets and stock's FAT structures, plus whatever a unit we have never
dumped may carry. A sector erase is indivisible and irreversible, and
`flash_fs_raw_sector_erase(0)` will erase sector 0 without complaint.

> ⚠ **Correction (2026-08-14).** This paragraph used to say the protected data
> included "on a pristine unit the factory calibration under `3:/System file/`",
> and elsewhere this repo named that as `cal_ch1.bin` / `cal_ch2.bin`. **Those
> filenames were invented and no calibration file has been found on the W25Q at
> all** — `analysis_v120/w25q128_flash_map_2026-06-13.md` swept the whole 16 MB
> and found only UI JPEGs, screenshots, FAT metadata and an *empty*
> `9999.BIN`. The region layer's rule is unchanged and still right: never write
> into anything stock owns, enforced by address. Where per-device calibration
> lives (if it exists) is an open question —
> `reverse_engineering/analysis_v120/factory_cal_truth_2026-08-14.md`.

The guard rail goes in *before* the first automated writer exists, which is why
this is worth doing now: today nothing writes the W25Q at runtime.

## Region map

Derived from `reverse_engineering/analysis_v120/w25q128_flash_map_2026-06-13.md`
(a live 16 MB dump parsed offline) plus the two archived full-chip dumps
(2026-04-08 and 2026-05-30), which are byte-identical to each other.

| id | range | size | kind |
|---|---|---|---|
| `sysvol` | `0x000000`–`0x1FFFFF` | 2 MB | **read-only** — FatFS `3:`, UI JPEGs, `System file/` (incl. the empty `9999.BIN`) |
| `uservol` | `0x200000`–`0x201FFF` | 8 KB | **read-only** — FatFS `2:` boot sector + FAT1 sector 0 (every chain stock or a PC wrote) |
| `uv_fat1b` | `0x202000`–`0x202FFF` | 4 KB | read/write — FAT1 sector 1 of `2:` (screenshot store, journaled) |
| `uv_fat2a` | `0x203000`–`0x203FFF` | 4 KB | **read-only** — FAT2 sector 0 |
| `uv_fat2b` | `0x204000`–`0x204FFF` | 4 KB | read/write — FAT2 sector 1 (screenshot store, journaled) |
| `uv_root0` | `0x205000`–`0x205FFF` | 4 KB | read/write — root-dir sector 0, entries 0–127 (screenshot store, journaled) |
| `uv_data` | `0x206000`–`0xCFFFFF` | 11 MB | **read-only** — root-dir sectors 1–3 and stock's data clusters |
| `fwcache` | `0xD00000`–`0xEFFFFF` | 2 MB | read/write — A/B firmware-image cache (`fw_loader.c`) |
| `usercal` | `0xF00000`–`0xF0FFFF` | 64 KB | append log — user calibration overlay |
| `settings` | `0xF10000`–`0xF1FFFF` | 64 KB | append log — saved settings |
| `modules` | `0xF20000`–`0xF9FFFF` | 512 KB | read/write — module data assets |
| `scratch` | `0xFA0000`–`0xFFCFFF` | 372 KB | read/write — SAVE's screenshot clusters (`0xFA0000`–`0xFF9FFF`, 9 BMPs) + `fat12.c` journal (top 3 sectors) |
| `calbackup` | `0xFFD000`–`0xFFEFFF` | 8 KB | read/write — MCU factory-cal page mirror (`cal_backup.c`) |
| `tail` | `0xFFF000`–`0xFFFFFF` | 4 KB | **read-only** — programmed (4096 zero bytes), purpose unknown |

Why the writable window sits at the top: it is `0xFF`-erased in both archived
dumps, byte for byte; it is the far end of volume `2:`, which stock allocates
from the bottom; and the one programmed sector at the very top is left read-only
rather than assumed free.

**Volume `2:` carve-out (2026-10-02, UX piece 16 — SAVE writes real files).**
`util/fat12.c` creates `SCRNnnnn.BMP` in the root of `2:` with clusters taken
only from `scratch`. Those clusters' FAT12 entries all sit in sector 1 of each
FAT, so the only metadata a save needs is FAT1 sector 1, FAT2 sector 1 and
root-dir sector 0 — exactly the three `uv_*` RW rows above, one sector each.
The boot sector, both FAT sector 0s (stock's chains), root sectors 1–3 and
every stock data cluster stay read-only by address. The three metadata sectors
cannot be programmed in place (free entries are `0x00`), so each save rewrites
them whole through a redo journal in the top three sectors of `scratch`. After
a power cut, OpenScope's next boot (the display task, before its first frame)
finishes or discards the transaction, leaving the old or the new volume, never
a torn sector (`tests/test_screenshot_store.c` cuts power at every one of a
save's ~739 erases and programs, recovers through the boot path, and checks
both outcomes). What the journal cannot cover: a cut while a target sector is
being rewritten (~0.2–1.2 s per save) followed by booting **stock** before
OpenScope runs again — stock then reads a torn FAT or root sector. Every
deliberate reset and power-off (MENU+POWER to stock, the POWER countdown,
Firmware Update, low-battery shutdown, `fwapply`/`fwswap`, `reboot
bootloader`) waits for a save in flight first, so only a real power loss or a
hard reset opens that window. A replay never overwrites somebody else's write:
the journal carries DONE/BEGIN marks, the old images' CRCs and a CRC of the
metadata around the targets, and recovery refuses (keeping the evidence for
`screen journal`) when stock or a PC has written the volume since — except in
the torn sector itself, which no journal without the old image can judge.
Files written there are visible to FatFS — and so to stock or a PC, which may
delete them.

**Stated trade-off:** that window is unallocated free space *inside* FAT volume
`2:`. Raw records there are invisible to FatFS, so a stock firmware writing
enough screenshots could allocate those clusters and overwrite **us**. The risk
runs in the safe direction — stock can clobber our data, we can never clobber
stock's. **Ready for bench validation**; changing the window is a one-line edit
in the table.

## Design rules

1. **Default deny.** Any address in no region is unwritable. Granting write
   access is an explicit table edit.
2. **Fail closed, never partially.** Everything is validated before a byte is
   touched. A range crossing a region boundary is an error, not a clamp — even
   when both regions are writable.
3. **No implicit erase.** `flash_region_write()` never erases. If a target bit
   must go 0→1 it returns `FLASH_REGION_ERR_NEEDS_ERASE` and writes nothing. A
   hidden read-modify-write *is* the stray-erase mechanism.
4. **Verify after write.** Every program is read back and compared. This project
   has already been bitten by writes that silently did nothing.

Plus: identical writes are elided (no erase, no program), blank sectors are not
re-erased, and a malformed region table refuses to initialise so every write
path fails closed rather than falling back to "no table, no restrictions".

## API sketch

```c
flash_regions_bind_w25q();                       /* device binding */
flash_region_read (id, off, buf, len);
flash_region_write(id, off, data, len);          /* no erase, elides no-ops */
flash_region_erase(id, off, len);                /* sector-aligned, explicit  */
flash_region_reset(id);
flash_regions_write_abs(addr, data, len);        /* absolute address variant  */
flash_regions_erase_abs(addr, len);
flash_regions_check_abs(addr, len);              /* policy question, no I/O   */
flash_region_append     (id, data, len);         /* record log                */
flash_region_read_latest(id, buf, cap, &len);
flash_region_log_info   (id, &used, &free, &records);
flash_regions_stats();                           /* refused / elided counters */
```

Append records are `[u16 magic][u16 len][u32 crc32][payload padded to 4]`. The
header is programmed **before** the payload so a torn write leaves a record of
known length whose CRC fails — the scanner steps over it and the log keeps
working. Appending a payload identical to the newest valid record is elided
entirely, which is what keeps a frequently-saved value off the erase path.

## Verification

`scripts/test_flash_regions.py` (in the `run_tests.py` gate) builds
`firmware/tests/test_flash_regions.c` against the real `flash_regions.c` and a
**NOR flash model** — erase sets `0xFF`, program can only clear bits, page
programs cannot cross a page boundary, every erase and program counted. Refusals
are asserted as *zero erases, zero programs and a byte-identical chip image*,
not merely as a return code.

The same suite then **deletes each guard in turn and requires the tests to go
red**. A mutation that still passes is reported as a failure, because it means
the test was not testing anything. This is deliberate: the project's recurring
failure mode is instruments that report confidently on state they cannot
observe.

## Deliberately left for a follow-up

- **No caller yet.** Nothing invokes `flash_regions_bind_w25q()`, so the linker
  garbage-collects the whole module today (guest text size is unchanged). The
  first writer — user cal, module store, or streaming screenshot — wires it in.
- **The raw primitives remain an unguarded escape hatch.** `flash_fs_raw_*` are
  maintainer bench diagnostics and are not policed, so locking them down would
  change `flash wtest` behaviour. The hook, if wanted, is a
  `flash_regions_check_abs()` call at the top of each public wrapper in
  `flash_fs.c`.
- **The append log rescans on every access** rather than caching a cursor.
  Bounded and rare (appends are user-action or shutdown events), but a full
  64 KB log costs a few thousand 8-byte reads to scan.
- **No bench validation.** Every result here is a host test. The writable window
  in particular has never been written on real hardware.
