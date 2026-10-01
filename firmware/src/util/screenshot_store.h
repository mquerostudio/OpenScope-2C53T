/*
 * screenshot_store.h — SAVE writes the screen to the W25Q as a real BMP file.
 *
 * WHAT IS SAVED
 *   The LCD's 4-bit shadow (lcd.c: every pixel the firmware draws, rounded to
 *   the 16-colour palette — the same source as `screen dumpbin`), as a
 *   320x240, 4 bits/pixel, 16-colour indexed BMP (BITMAPINFOHEADER, BI_RGB,
 *   bottom-up rows): 118 B header + 38,400 B pixels = 38,518 B. The palette is
 *   lcd.c's, expanded to 8 bits exactly as scripts/screenshot.py and
 *   tools/openscope_host/openscope/screen.py expand it, so a BMP and a USB
 *   dump of the same frame decode to the same RGB.
 *
 * WHERE
 *   Root directory of FAT12 volume "2:" (the stock screenshot volume, base
 *   0x200000), named SCRN0001.BMP, SCRN0002.BMP, ... (one more than the
 *   highest SCRNnnnn.BMP present). Clusters come only from the scratch
 *   region (0xFA0000..0xFFA000, 90 clusters = 9 files); its top three
 *   sectors are fat12.c's journal. See fat12.h for why that is safe.
 *
 * WHO SEES THE FILE
 *   This firmware's USB is CDC only — it has no mass-storage interface — so
 *   the volume is not visible as a drive while OpenScope runs. The file is
 *   visible to anything that mounts the W25Q's volume "2:" afterwards (the
 *   stock firmware's USB drive, maksidze's FLASH dump guest, a full-chip dump
 *   opened with mtools), and from this firmware via the shell:
 *   `screen save` / `screen ls` / `screen rm`, plus scripts/flash_capture.py
 *   to pull the bytes. There is therefore no host-cache coherency problem to
 *   solve today; if a mass-storage interface is ever added, it must not let a
 *   PC hold the volume mounted read-write while this code writes it (expose
 *   it read-only, and report a media change after each save).
 *
 * RAM: zero bytes of new static state except one state byte (busy +
 * queued); the pixels are streamed straight from the shadow into flash
 * (fat12.c's 64-byte chunk).
 *
 * WHO RUNS IT (stack: the write chain is ~1.1 KB plus a 104 B exception
 * frame, -fstack-usage 2026-10-02)
 *   SAVE          the display task (3 KB), via DCMD_SCREENSHOT
 *   screen ...    the usb_dbg shell task (768 words = 3 KB)
 *   boot recovery the display task, before its first frame
 * NEVER the input task: it has 384 words (1,536 B) in all.
 */
#ifndef SCREENSHOT_STORE_H
#define SCREENSHOT_STORE_H

#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>

#include "fat12.h"

#define SCREENSHOT_W            320u
#define SCREENSHOT_H            240u
#define SCREENSHOT_ROW_BYTES    (SCREENSHOT_W / 2u)       /* 4 bpp, no padding */
#define SCREENSHOT_BMP_HEADER   118u                      /* 14 + 40 + 16*4    */
#define SCREENSHOT_BMP_SIZE     (SCREENSHOT_BMP_HEADER + SCREENSHOT_ROW_BYTES * SCREENSHOT_H)

typedef enum {
    SCREENSHOT_SAVED = 0,
    SCREENSHOT_NO_SPACE,          /* "No space"         */
    SCREENSHOT_FAT_NOT_WRITABLE,  /* "FAT not writable" */
    SCREENSHOT_BUSY,              /* "Busy"             */
    SCREENSHOT_WRITE_FAILED,      /* "Write failed"     */
    SCREENSHOT_NOT_FOUND,         /* `screen rm` only   */
    SCREENSHOT_PENDING,           /* `screen ls` only: an interrupted save
                                     waits in the journal (ls never writes) */
} screenshot_status_t;

typedef struct {
    screenshot_status_t status;
    uint16_t number;          /* n of SCRNnnnn.BMP (0 = none)               */
    char     name[13];        /* "SCRN0007.BMP"                             */
    uint32_t size;            /* bytes                                      */
    uint16_t first_cluster;
    uint32_t addr;            /* flash address of the first cluster         */
    bool     contiguous;      /* the whole file is [addr, addr+size)        */
} screenshot_result_t;

/* ── Pure part (host-tested in tests/test_screenshot_store.c) ─────── */

/* The 118-byte BMP header + palette for a SCREENSHOT_W x SCREENSHOT_H 4 bpp
 * image, palette given as RGB565. */
void screenshot_bmp4_header(uint8_t out[SCREENSHOT_BMP_HEADER], const uint16_t pal565[16]);

/* The volume / window / journal this firmware uses, from flash_region_table. */
void screenshot_store_cfg(fat12_cfg_t *cfg);

/* Write `shadow` (SCREENSHOT_H rows of SCREENSHOT_ROW_BYTES, top row first,
 * left pixel in the high nibble — lcd.c's layout) as the next SCRNnnnn.BMP.
 * Mounts the volume itself. *out (required) gets the status and the file. */
screenshot_status_t screenshot_store_write(const fat12_cfg_t *cfg, const uint8_t *shadow,
                                           const uint16_t pal565[16], screenshot_result_t *out);

/* Listing: calls fn once per SCRNnnnn.BMP in the root (number order is the
 * directory order). *free_files gets how many more screenshots fit.
 * READ-ONLY: it mounts with no_recover, so a pending journal transaction is
 * reported as SCREENSHOT_PENDING and left for SAVE / the next boot. */
typedef void (*screenshot_list_fn)(void *ctx, const screenshot_result_t *file);
screenshot_status_t screenshot_store_list(const fat12_cfg_t *cfg, screenshot_list_fn fn,
                                          void *ctx, uint32_t *free_files);

/* Boot: finish (or discard, or refuse) whatever a cut left in the journal.
 * Reads only the journal header when nothing is pending — the common case. */
screenshot_status_t screenshot_store_recover(const fat12_cfg_t *cfg);

/* `flash wtest` and friends: true when [addr, addr+len) touches the store's
 * sectors (the scratch region: screenshot clusters + journal). */
bool screenshot_store_owns(uint32_t addr, uint32_t len);

/* Delete "SCRNnnnn.BMP" (case-insensitive). Only files in the screenshot
 * window can be deleted; anything else is FAT_NOT_WRITABLE. */
screenshot_status_t screenshot_store_delete(const fat12_cfg_t *cfg, const char *name);

/* "SCRNnnnn.BMP" <-> number. Returns 0 when `name` is not that pattern. */
uint16_t screenshot_name_number(const uint8_t name83[11]);

const char *screenshot_status_text(screenshot_status_t st);

/* What the SAVE popup says: "Saved SCRN0007.BMP", or the status text. Never
 * "Saved" without a file. */
void screenshot_popup_text(const screenshot_result_t *r, char *buf, size_t n);

/* ── The store's state byte (pure, so the tests drive it) ──────────
 * BUSY: a save, list, delete, recovery — or a lock holder (a reset or
 * power-off path) — owns the store. QUEUED: SAVE was pressed and its
 * DCMD_SCREENSHOT is in the display queue. A save also needs the screen:
 * it is refused while any other modal owner (the POWER overlay) paints, and
 * it holds one modal reference itself — a counter, never a snapshot that is
 * written back (review 2026-10-02: restoring a stale `true` froze the
 * display for good). Device callers wrap these in a critical section. */
#define SCREENSHOT_GATE_BUSY    0x01u
#define SCREENSHOT_GATE_QUEUED  0x02u

/* SAVE pressed: claim the one queued request. False while a request is
 * queued or the store is busy (a double press is one save, not two). */
bool screenshot_gate_request(volatile uint8_t *g);
/* The queued request will not run (queue full, dropped under a modal). */
void screenshot_gate_cancel(volatile uint8_t *g);
/* Start an operation. `freeze`: it streams the screen, so it needs
 * *modal == 0 and takes a modal reference. `consume`: it is the queued
 * request (clears QUEUED). False = busy, nothing changed. */
bool screenshot_gate_begin(volatile uint8_t *g, volatile uint8_t *modal, bool freeze, bool consume);
void screenshot_gate_end(volatile uint8_t *g, volatile uint8_t *modal, bool freeze);

/* ── Device part (FreeRTOS; not built in host tests) ──────────────── */

/* Freeze the display (one ui_modal_active reference), write the shadow,
 * release. Runs on the display task (SAVE, via DCMD_SCREENSHOT) or the shell
 * task (`screen save`) — never the input task (stack, see the top of this
 * file). SCREENSHOT_BUSY when another store operation runs or another modal
 * owner is painting. The caller owns the repaint afterwards. */
screenshot_status_t screenshot_save(screenshot_result_t *out);
/* The display task's half of SAVE: screenshot_save() that consumes the
 * queued request (and cancels it when the store is busy). */
screenshot_status_t screenshot_save_request(screenshot_result_t *out);
/* The input task's half: false = "Busy" (already queued or running). */
bool screenshot_request(void);
void screenshot_request_cancel(void);

screenshot_status_t screenshot_list(screenshot_list_fn fn, void *ctx, uint32_t *free_files);
screenshot_status_t screenshot_delete(const char *name);
screenshot_status_t screenshot_journal_info(fat12_journal_info_t *out);
screenshot_status_t screenshot_journal_discard(void);

/* First thing the display task does (3 KB stack; main() runs on a 1 KB MSP,
 * too small for the mount chain): screenshot_store_recover() under the busy
 * flag, so a cut save is finished before anything else can touch "2:" and
 * before the user can switch to another firmware from this one. */
void screenshot_boot_recover(void);

/* Every deliberate reset or power-off calls this first: wait (polling, up to
 * timeout_ms, checking in with the watchdog) until no store operation runs,
 * then hold the store so none can start. A reset never gives it back;
 * a path that turns out not to reset (POWER released, fwapply refused) calls
 * screenshot_store_unlock(). False = timed out (a save still running). */
bool screenshot_store_lock(uint32_t timeout_ms);
void screenshot_store_unlock(void);
#define SCREENSHOT_LOCK_TIMEOUT_MS  10000u   /* > the ~8 s worst-case save */

#endif /* SCREENSHOT_STORE_H */
