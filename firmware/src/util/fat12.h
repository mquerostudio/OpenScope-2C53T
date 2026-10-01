/*
 * fat12.h — the smallest FAT12 file writer that can put a file into the W25Q's
 * volume "2:" without being able to damage anything else on the chip.
 *
 * WHY IT EXISTS
 * -------------
 * Until 2026-10-02 nothing in this firmware could write a FAT file:
 * flash_fs.c's f_open/f_write/f_mount are TODO stubs, and the region layer
 * (flash_regions.h) is deliberately not a filesystem. SAVE needs a file a PC
 * can open, in the volume stock already uses for screenshots (FatFS "2:",
 * base 0x200000, 4096 B sectors, 1 sector per cluster, 2 FATs, 512-entry root).
 *
 * WHAT IT CAN DO, AND NOTHING MORE
 * --------------------------------
 *   - create a file in the ROOT directory (8.3 name, no LFN);
 *   - delete a file it could have created;
 *   - list the root directory and follow a cluster chain.
 * Clusters are allocated ONLY inside a caller-given address window, and only
 * if both FAT copies say they are free. No subdirectories, no growth of an
 * existing file, no FAT32/FAT16, no 512-byte-sector volumes.
 *
 * HOW IT STAYS SAFE (read before changing)
 * ----------------------------------------
 *  1. Every byte goes through the region layer's absolute-address API, so the
 *     region table — not this file — decides what may change. On the device
 *     only three metadata sectors of "2:" are writable (FAT1 sector 1, FAT2
 *     sector 1, root-dir sector 0) plus the scratch region; stock's boot
 *     sector, its FAT sector 0 (every existing chain) and its data clusters
 *     are read-only by address.
 *  2. Metadata sectors cannot be programmed in place (free FAT entries and
 *     free directory slots are 0x00, and NOR only clears bits), so each change
 *     is a whole-sector rewrite. Those rewrites go through a REDO JOURNAL:
 *     both new sector images are written and verified in `journal`, a header
 *     with their CRCs commits them, and only then are the targets erased and
 *     rewritten. A power cut before the header leaves the volume as it was; a
 *     cut after it is finished by fat12_mount() on the next use — which the
 *     firmware makes the next BOOT (screenshot_boot_recover(), first thing
 *     the display task does). The window that remains: a cut while a target
 *     is being rewritten (~0.2-1.2 s per save) followed by booting a
 *     DIFFERENT firmware (stock) before OpenScope runs again; that firmware
 *     reads a torn sector and nothing here can prevent it. Every deliberate
 *     reset and power-off path waits for a save in flight first
 *     (screenshot_store_lock()), so only a real power loss or a hard reset can
 *     open it.
 *  3. Data clusters are written and verified BEFORE the metadata transaction,
 *     so a cut while writing data leaves clusters the FAT still calls free.
 *  4. fat12_mount() refuses (FAT12_ERR_NOT_WRITABLE) a volume whose geometry is
 *     not the one this code understands, whose two FAT copies differ, or whose
 *     metadata the region layer will not let it write. It does not repair.
 *  5. A replay never overwrites somebody else's write. A committed header can
 *     outlive its transaction (cut during the retire erase), and stock or a PC
 *     may write the volume before OpenScope mounts it again; replaying then
 *     would erase their entries. So the journal records, besides the new
 *     images: a DONE mark once every target is applied (never replay after
 *     it); a BEGIN mark before each target is touched; the CRCs of the old
 *     images; and a CRC of every other metadata sector (FAT sector 0 of both
 *     copies, root sectors 1-3 — where stock's and a PC's allocations land).
 *     Recovery replays only if that CRC is unchanged and every target it is
 *     not in the middle of rewriting is still exactly the old image (not yet
 *     begun) or the new one (finished). Anything else is a foreign write:
 *     refuse, keep the header as evidence (`screen journal`).
 *     Why not "bits are a superset of the old or new image" (2026-10-02
 *     review): free FAT entries and free directory slots are 0x00, so a
 *     foreign file added to them is a bit-superset of both images and would
 *     be replayed over.
 *
 * THE JOURNAL (3 sectors at cfg.journal)
 *   +0x0000  header: u32[11] = magic, version (2), fat1 target, fat2 target,
 *            dir target, crc(new FAT image), crc(new dir image),
 *            crc(old FAT image), crc(old dir image), crc(other metadata),
 *            crc(header[0..9])
 *   +0x0040  marks: u32[4] = begin FAT2, begin FAT1, begin dir, done; each
 *            0xFFFFFFFF until programmed to 0 (any other value = set: a torn
 *            program of a mark only ever clears bits)
 *   +0x1000  new FAT sector image (written to BOTH FAT copies)
 *   +0x2000  new root-dir sector image
 * Little-endian on flash (both the AT32 and every host we test on are LE).
 * A version-1 header (8 words, no marks; only ever written by pre-release
 * builds of this branch) reads as never committed and is discarded.
 *
 * PORTABILITY: plain C + flash_regions.h, so tests/test_screenshot_store.c runs
 * this exact file against a NOR model.
 */
#ifndef FAT12_H
#define FAT12_H

#include <stdint.h>
#include <stdbool.h>

#define FAT12_SECTOR           4096u
#define FAT12_MAX_CHAIN        16u      /* clusters per file this writer handles (64 KB) */
#define FAT12_JOURNAL_SECTORS  3u
#define FAT12_JNL_WORDS        11u      /* header words, see THE JOURNAL above   */
#define FAT12_JNL_MARKS        4u       /* begin FAT2, begin FAT1, begin dir, done */
#define FAT12_DIRENT_SIZE      32u
#define FAT12_ATTR_ARCHIVE     0x20u

typedef enum {
    FAT12_OK = 0,
    FAT12_ERR_NOT_WRITABLE,   /* no volume, unknown geometry, FAT copies differ,
                                 or the region layer refuses the metadata    */
    FAT12_ERR_NO_SPACE,       /* window has too few free clusters, or the
                                 writable root-dir sector has no free slot   */
    FAT12_ERR_IO,             /* a flash operation failed or did not verify  */
    FAT12_ERR_NOT_FOUND,
    FAT12_ERR_EXISTS,
    FAT12_ERR_BAD_ARG,
    FAT12_ERR_PENDING,        /* read-only mount: an interrupted transaction
                                 is waiting in the journal (nothing written) */
} fat12_status_t;

typedef struct {
    uint32_t vol_base;   /* absolute address of the boot sector              */
    uint32_t win_lo;     /* clusters are allocated only if their sector lies */
    uint32_t win_hi;     /*   in [win_lo, win_hi) — sector-aligned           */
    uint32_t journal;    /* FAT12_JOURNAL_SECTORS sectors, sector-aligned    */
    void   (*yield)(void);  /* optional: called between sector-sized steps  */
    bool     no_recover; /* read-only mount: never finish or discard a
                            journal transaction; report FAT12_ERR_PENDING  */
} fat12_cfg_t;

typedef struct {
    fat12_cfg_t cfg;
    uint32_t fat_addr[2];    /* start of each FAT copy                     */
    uint32_t fat_bytes;      /* bytes per FAT copy                         */
    uint32_t root_addr;      /* first root-dir sector                      */
    uint32_t data_addr;      /* cluster 2                                  */
    uint32_t vol_end;        /* exclusive                                  */
    uint32_t fat_sec;        /* offset, inside a FAT copy, of the sector    */
                             /* that holds every window cluster's entry     */
    uint16_t root_entries;
    uint16_t max_cluster;    /* highest valid cluster number               */
    uint16_t win_first;      /* first / last cluster inside the window     */
    uint16_t win_last;
    uint8_t  media;
} fat12_vol_t;

/* A root-directory entry as the walker reports it. */
typedef struct {
    uint8_t  name[11];       /* 8.3, space padded, as on disk              */
    uint8_t  attr;
    uint16_t first_cluster;
    uint32_t size;
    uint16_t slot;           /* index in the root directory                */
} fat12_dirent_t;

/* File content source for fat12_create(): return a pointer to the bytes at
 * file offset `off` and set *avail to how many contiguous bytes are readable
 * there (>= 1). The writer never asks past the size it was given. */
typedef const uint8_t *(*fat12_src_fn)(void *ctx, uint32_t off, uint32_t *avail);

/* Root walker callback: return false to stop early. Only live entries are
 * reported (not free/deleted slots, not long-name fragments). */
typedef bool (*fat12_dir_fn)(void *ctx, const fat12_dirent_t *e);

/* Parse and check the volume, finish an interrupted journal transaction, and
 * check the two FAT copies agree. Must succeed before any other call.
 * With cfg->no_recover nothing is ever written: a non-blank journal header
 * returns FAT12_ERR_PENDING instead of being finished or discarded. */
fat12_status_t fat12_mount(fat12_vol_t *v, const fat12_cfg_t *cfg);

/* The journal header as it sits on flash, for `screen journal`. Needs only
 * cfg->journal and a bound region layer — no mount, so it works exactly when
 * a mount refuses. */
typedef enum {
    FAT12_JNL_BLANK = 0,      /* nothing pending                             */
    FAT12_JNL_UNCOMMITTED,    /* torn or foreign bytes: discarded on mount   */
    FAT12_JNL_COMMITTED,      /* a transaction a mount will finish (or refuse) */
    FAT12_JNL_DONE,           /* applied; a mount only retires it            */
    FAT12_JNL_FOREIGN,        /* the journal clusters belong to a file in the
                                 volume: a mount refuses, discard refuses    */
} fat12_jnl_state_t;

typedef struct {
    fat12_jnl_state_t state;
    uint32_t hdr[FAT12_JNL_WORDS];
    uint32_t mark[FAT12_JNL_MARKS];
} fat12_journal_info_t;

fat12_status_t fat12_journal_read(const fat12_cfg_t *cfg, fat12_journal_info_t *out);

/* Erase the journal header sector: the pending transaction is abandoned and
 * the volume is left exactly as it is. The maintainer's way out of a
 * refusal (`screen journal discard CONFIRM`); never called automatically.
 * Refuses (FAT12_ERR_NOT_WRITABLE, nothing written) unless the volume parses
 * and no file owns the journal clusters — the checks a mount makes before
 * its own recovery erases that sector. */
fat12_status_t fat12_journal_discard(const fat12_cfg_t *cfg);

fat12_status_t fat12_scan_root(const fat12_vol_t *v, fat12_dir_fn fn, void *ctx);

/* Free clusters inside the window. */
fat12_status_t fat12_free_clusters(const fat12_vol_t *v, uint32_t *count);

/* Create `name` (11-byte 8.3 form) in the root with `size` bytes from `src`.
 * On success *out (optional) describes the new entry. Never overwrites: an
 * existing name is FAT12_ERR_EXISTS. */
fat12_status_t fat12_create(const fat12_vol_t *v, const uint8_t name[11], uint32_t size,
                            fat12_src_fn src, void *ctx, fat12_dirent_t *out);

/* Delete `name` from the root. Refuses (FAT12_ERR_NOT_WRITABLE) a file any of
 * whose clusters lie outside the window — i.e. anything this code did not
 * write — and a chain it cannot follow. Data clusters are not erased. */
fat12_status_t fat12_delete(const fat12_vol_t *v, const uint8_t name[11]);

/* Next cluster of a chain (>= 0xFF8 = end of chain). Reads FAT copy 1. */
fat12_status_t fat12_next(const fat12_vol_t *v, uint16_t cluster, uint16_t *next);

/* Absolute flash address of a cluster (0 if out of range). */
uint32_t fat12_cluster_addr(const fat12_vol_t *v, uint16_t cluster);

const char *fat12_strerror(fat12_status_t st);

#endif /* FAT12_H */
