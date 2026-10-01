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
 * RAM: zero bytes of new static state except one busy flag; the pixels are
 * streamed straight from the shadow into flash (fat12.c's 128-byte chunk).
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
 * directory order). *free_files gets how many more screenshots fit. */
typedef void (*screenshot_list_fn)(void *ctx, const screenshot_result_t *file);
screenshot_status_t screenshot_store_list(const fat12_cfg_t *cfg, screenshot_list_fn fn,
                                          void *ctx, uint32_t *free_files);

/* Delete "SCRNnnnn.BMP" (case-insensitive). Only files in the screenshot
 * window can be deleted; anything else is FAT_NOT_WRITABLE. */
screenshot_status_t screenshot_store_delete(const fat12_cfg_t *cfg, const char *name);

/* "SCRNnnnn.BMP" <-> number. Returns 0 when `name` is not that pattern. */
uint16_t screenshot_name_number(const uint8_t name83[11]);

const char *screenshot_status_text(screenshot_status_t st);

/* What the SAVE popup says: "Saved SCRN0007.BMP", or the status text. Never
 * "Saved" without a file. */
void screenshot_popup_text(const screenshot_result_t *r, char *buf, size_t n);

/* ── Device part (FreeRTOS; not built in host tests) ──────────────── */

/* Freeze the display (ui_modal_active), write the shadow, unfreeze. Safe to
 * call from the input task (SAVE) and the shell task (`screen save`); a
 * second caller while one save runs gets SCREENSHOT_BUSY. The caller owns the
 * repaint afterwards (DCMD_REDRAW_ALL), as every ui_modal_active owner does. */
screenshot_status_t screenshot_save(screenshot_result_t *out);
screenshot_status_t screenshot_list(screenshot_list_fn fn, void *ctx, uint32_t *free_files);
screenshot_status_t screenshot_delete(const char *name);

#endif /* SCREENSHOT_STORE_H */
