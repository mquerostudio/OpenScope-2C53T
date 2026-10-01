/*
 * Host tests for SAVE -> SCRNnnnn.BMP: src/util/screenshot_store.c (BMP
 * stream, naming, status) and src/util/fat12.c (the FAT12 writer and its redo
 * journal), linked with the real region layer (src/drivers/flash_regions.c).
 *
 * Build / run (from firmware/):  make test-screenshot-store
 * Optional argument: a path. The suite then also writes volume "2:" after a
 * two-file save (bytes 0x200000..0xFFFFFF) to <path> and the two source
 * shadows to <path>.shadow, for scripts/test_screenshot_store.py to decode
 * with an independent Python FAT12/BMP reader.
 *
 * HARNESS
 * -------
 * Same NOR model as test_config_persist.c / test_flash_regions.c (erase sets
 * 0xFF, program only clears bits, a program never crosses a 256 B page), plus
 * a POWER CUT: at operation k (erases and programs counted together) the
 * operation is torn — half a sector erased, or half a page programmed — and
 * every later backend call fails, until reboot() rebinds the layer as a cold
 * boot would. Negative results are asserted as ZERO erases and ZERO programs.
 * A one-shot hook runs right after the program that covers a given address
 * ("something else disturbed the chip at this moment"), and reads are counted
 * so boot recovery can be held to reading only the journal header.
 *
 * Recovery after a cut goes through screenshot_store_recover(), the function
 * the display task runs at boot. "Stock" writes between the cut and that boot
 * (a root file, with or without a cluster in FAT sector 0) check that a
 * replay never overwrites somebody else's write (fat12.h, rule 5).
 *
 * The volume is a synthetic copy of what unit #3's dump holds in "2:" (boot
 * sector, 2 FATs x 2 sectors, 512-entry root with stock's four directories and
 * their long-name entries, clusters 2-8 in use, stale bytes in free clusters),
 * plus a foreign file ("HOST.TXT") whose clusters sit just below the scratch
 * window and whose FAT entries share bytes with the window's first entry.
 *
 * The decoding side (ref_*) is written independently of fat12.c: it walks the
 * raw model bytes with its own FAT12 and BMP readers.
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <stdbool.h>

#include "flash_regions.h"
#include "fat12.h"
#include "screenshot_store.h"

/* ═══════════════════════════════════════════════════════════════════
 * Harness
 * ═══════════════════════════════════════════════════════════════════ */

static int tests_run = 0, tests_failed = 0, current_failed = 0;

#define CHECK(cond, ...) do {                                   \
    if (!(cond)) {                                              \
        printf("  FAIL (line %d): ", __LINE__);                 \
        printf(__VA_ARGS__);                                    \
        printf("\n");                                           \
        current_failed++;                                       \
    }                                                           \
} while (0)

static void run(const char *name, void (*fn)(void))
{
    current_failed = 0;
    tests_run++;
    fn();
    if (current_failed) {
        tests_failed++;
        printf("FAIL  %s\n", name);
    } else {
        printf("ok    %s\n", name);
    }
}

/* ── volume "2:" geometry, as on the dump ── */
#define VOL       0x200000u
#define FAT1      0x201000u
#define FAT2      0x203000u
#define ROOT      0x205000u
#define DATA      0x209000u
#define SCRATCH   0xFA0000u
#define JOURNAL   0xFFA000u
#define SCR_END   0xFFD000u
#define SEC       4096u
#define CLUSTER_ADDR(n)  (DATA + ((uint32_t)(n) - 2u) * SEC)
#define WIN_FIRST 3481u
#define WIN_LAST  3570u

/* ═══════════════════════════════════════════════════════════════════
 * NOR model with power cuts
 * ═══════════════════════════════════════════════════════════════════ */

#define CHIP FLASH_REGION_CHIP_SIZE

static struct {
    uint8_t *mem;
    uint32_t erases, programs;
    uint32_t read_bytes;
    long     ops;        /* erases + programs since the last counter reset */
    long     cut_at;     /* -1 = never */
    bool     dead;
    /* One-shot hook: runs right after the first successful program that
     * covers hook_addr — "something else touched the chip at this moment". */
    uint32_t hook_addr;
    void   (*hook)(void);
} m;

static int m_read(void *ctx, uint32_t a, void *buf, uint32_t len)
{
    (void)ctx;
    if (m.dead) return -1;
    if (a >= CHIP || len > CHIP - a) { printf("MODEL VIOLATION: read 0x%X+%u\n", a, len); exit(3); }
    memcpy(buf, m.mem + a, len);
    m.read_bytes += len;
    return 0;
}

static int m_erase(void *ctx, uint32_t a)
{
    (void)ctx;
    if (m.dead) return -1;
    if (a % SEC || a >= CHIP) { printf("MODEL VIOLATION: erase 0x%X\n", a); exit(3); }
    if (m.cut_at >= 0 && m.ops == m.cut_at) {
        /* torn erase: one half of the sector made it */
        memset(m.mem + a + ((m.ops & 1) ? SEC / 2u : 0u), 0xFF, SEC / 2u);
        m.ops++;
        m.dead = true;
        return -1;
    }
    m.ops++;
    m.erases++;
    memset(m.mem + a, 0xFF, SEC);
    return 0;
}

static int m_program(void *ctx, uint32_t a, const void *data, uint32_t len)
{
    (void)ctx;
    const uint8_t *s = data;
    if (m.dead) return -1;
    if (a >= CHIP || len > CHIP - a || len == 0 || len > 256u || (a / 256u) != ((a + len - 1u) / 256u)) {
        printf("MODEL VIOLATION: program 0x%X+%u\n", a, len);
        exit(3);
    }
    uint32_t n = len;
    if (m.cut_at >= 0 && m.ops == m.cut_at) {
        n = len / 2u;                       /* torn program: half the bytes */
        m.dead = true;
    }
    for (uint32_t i = 0; i < n; i++) m.mem[a + i] &= s[i];
    m.ops++;
    if (m.dead) return -1;
    m.programs++;
    if (m.hook && m.hook_addr >= a && m.hook_addr < a + len) {
        void (*fn)(void) = m.hook;
        m.hook = NULL;
        fn();
    }
    return 0;
}

static const flash_region_backend_t backend = {
    .read = m_read, .erase_sector = m_erase, .program = m_program, .ctx = NULL,
};

static void counters_reset(void)
{
    m.erases = m.programs = m.read_bytes = 0; m.ops = 0; m.cut_at = -1; m.dead = false; m.hook = NULL;
}

/* Cold boot: flash survives, RAM state does not. */
static void reboot(void)
{
    counters_reset();
    if (flash_regions_init(&backend) != FLASH_REGION_OK) { printf("FATAL: bind\n"); exit(2); }
}

static uint8_t *snapshot(void)
{
    uint8_t *s = malloc(CHIP);
    if (!s) { printf("FATAL: alloc\n"); exit(2); }
    memcpy(s, m.mem, CHIP);
    return s;
}
static void restore(const uint8_t *s) { memcpy(m.mem, s, CHIP); }

/* ═══════════════════════════════════════════════════════════════════
 * A stock-like volume "2:"
 * ═══════════════════════════════════════════════════════════════════ */

static void le16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void le32(uint8_t *p, uint32_t v) { le16(p, (uint16_t)v); le16(p + 2, (uint16_t)(v >> 16)); }
static uint16_t g16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t g32(const uint8_t *p) { return g16(p) | ((uint32_t)g16(p + 2) << 16); }

static void fat_set_both(uint16_t n, uint16_t v)
{
    for (int c = 0; c < 2; c++) {
        uint8_t *f = m.mem + (c ? FAT2 : FAT1) + n + n / 2u;
        if (n & 1u) { f[0] = (uint8_t)((f[0] & 0x0F) | ((v & 0x0F) << 4)); f[1] = (uint8_t)(v >> 4); }
        else        { f[0] = (uint8_t)v; f[1] = (uint8_t)((f[1] & 0xF0) | ((v >> 8) & 0x0F)); }
    }
}

static void dirent_at(uint32_t slot, const char *name11, uint8_t attr, uint16_t cl, uint32_t size)
{
    uint8_t *e = m.mem + ROOT + slot * 32u;
    memset(e, 0, 32);
    memcpy(e, name11, 11);
    e[11] = attr;
    le16(e + 16, 0x5021); le16(e + 18, 0x5021); le16(e + 24, 0x5021);
    le16(e + 26, cl);
    le32(e + 28, size);
}

static void lfn_at(uint32_t slot, uint8_t ord)
{
    uint8_t *e = m.mem + ROOT + slot * 32u;
    memset(e, 0xFF, 32);
    e[0] = ord; e[11] = 0x0F; e[12] = 0; e[13] = 0x5A; e[26] = 0; e[27] = 0;
    e[1] = 'S'; e[2] = 0;
}

static void make_volume(bool dirty_scratch)
{
    if (m.mem == NULL) {
        m.mem = malloc(CHIP);
        if (!m.mem) { printf("FATAL: alloc\n"); exit(2); }
    }
    memset(m.mem, 0xFF, CHIP);
    memset(m.mem, 0x5A, 0x200000u);                    /* volume "3:" stand-in   */
    memset(m.mem + VOL, 0x00, DATA - VOL);             /* boot, FATs, root: zero */

    uint8_t *b = m.mem + VOL;                          /* boot sector            */
    b[0] = 0xEB; b[1] = 0x3C; b[2] = 0x90; memcpy(b + 3, "MSDOS5.0", 8);
    le16(b + 11, 4096); b[13] = 1; le16(b + 14, 1); b[16] = 2; le16(b + 17, 512);
    le16(b + 19, 3584); b[21] = 0xF8; le16(b + 22, 2); le16(b + 24, 1); le16(b + 26, 1);
    b[36] = 0x80; b[38] = 0x29; le32(b + 39, 0x02D26E55u);
    memcpy(b + 43, "NO NAME    ", 11); memcpy(b + 54, "FAT12   ", 8);
    b[510] = 0x55; b[511] = 0xAA;

    fat_set_both(0, 0xFF8); fat_set_both(1, 0xFFF);
    for (uint16_t c = 2; c <= 8; c++) fat_set_both(c, 0xFFF);
    /* A foreign two-cluster file right below the window: entry 3480 shares
     * FAT byte 5221 with the window's first entry (3481). */
    fat_set_both(3479, 3480); fat_set_both(3480, 0xFFF);

    lfn_at(0, 0x42); lfn_at(1, 0x01);
    dirent_at(2, "SYSTEM~1   ", 0x16, 2, 0);
    dirent_at(3, "LOGO       ", 0x10, 5, 0);
    lfn_at(4, 0x42); lfn_at(5, 0x01);
    dirent_at(6, "SCREEN~1   ", 0x10, 6, 0);
    lfn_at(7, 0x42); lfn_at(8, 0x01);
    dirent_at(9, "SCREEN~2   ", 0x16, 8, 0);
    dirent_at(10, "HOST    TXT", 0x20, 3479, 5000);

    for (uint16_t c = 2; c <= 8; c++) memset(m.mem + CLUSTER_ADDR(c), c == 7 ? 0xFF : 0x00, SEC);
    for (uint16_t c = 9; c <= 60; c++) memset(m.mem + CLUSTER_ADDR(c), 0xA5, SEC);  /* stale */
    memset(m.mem + CLUSTER_ADDR(3479), 0x48, 5000);
    memset(m.mem + 0xF00000u, 0x77, 0x20000u);         /* usercal + settings logs */
    memset(m.mem + 0xFFF000u, 0x00, SEC);              /* tail                    */
    if (dirty_scratch) memset(m.mem + SCRATCH, 0x3C, SCR_END - SCRATCH);
}

static void fresh(bool dirty_scratch)
{
    make_volume(dirty_scratch);
    reboot();
}

/* ═══════════════════════════════════════════════════════════════════
 * Independent readers (do not share code with fat12.c)
 * ═══════════════════════════════════════════════════════════════════ */

static uint16_t ref_fat(uint32_t fat_base, uint16_t n)
{
    const uint8_t *f = m.mem + fat_base + n + n / 2u;
    uint16_t w = (uint16_t)(f[0] | (f[1] << 8));
    return (n & 1u) ? (uint16_t)(w >> 4) : (uint16_t)(w & 0xFFF);
}

static const uint8_t *ref_find(const char *name11)
{
    for (uint32_t i = 0; i < 512u; i++) {
        const uint8_t *e = m.mem + ROOT + 32u * i;
        if (e[0] == 0x00) return NULL;
        if (e[0] == 0xE5 || e[11] == 0x0F) continue;
        if (memcmp(e, name11, 11) == 0) return e;
    }
    return NULL;
}

/* Assemble a file by its FAT1 chain. Returns malloc'd bytes or NULL. */
static uint8_t *ref_read(const uint8_t *e, uint32_t *size_out)
{
    uint32_t size = g32(e + 28);
    uint16_t c = g16(e + 26);
    uint32_t need = (size + SEC - 1u) / SEC, got = 0;
    uint8_t *buf = malloc(need * SEC + 1u);
    while (got < need) {
        if (c < 2u || c > 3576u) { free(buf); return NULL; }
        memcpy(buf + got * SEC, m.mem + CLUSTER_ADDR(c), SEC);
        got++;
        uint16_t nx = ref_fat(FAT1, c);
        if (got == need) { if (nx < 0xFF8u) { free(buf); return NULL; } break; }
        c = nx;
    }
    *size_out = size;
    return buf;
}

static const uint16_t PAL[16] = {   /* scripts/screenshot.py PALETTE_565 */
    0x0000, 0xFFFF, 0xF800, 0x07E0, 0x001F, 0xFFE0, 0x07FF, 0xF81F,
    0x2104, 0x8410, 0xFCA0, 0x055F, 0x2945, 0x18C3, 0x3186, 0x6BB0,
};

/* Decode a 4 bpp BMP back to the shadow layout; false on any header error. */
static bool ref_bmp_to_shadow(const uint8_t *f, uint32_t size, uint8_t *shadow_out)
{
    if (size != 38518u || f[0] != 'B' || f[1] != 'M' || g32(f + 2) != size) return false;
    uint32_t off = g32(f + 10);
    if (off != 118u || g32(f + 14) != 40u) return false;
    int32_t w = (int32_t)g32(f + 18), h = (int32_t)g32(f + 22);
    if (w != 320 || h != 240 || g16(f + 26) != 1 || g16(f + 28) != 4 || g32(f + 30) != 0) return false;
    if (g32(f + 46) != 16u) return false;
    for (int i = 0; i < 16; i++) {
        const uint8_t *q = f + 54 + 4 * i;
        uint16_t c = PAL[i];
        if (q[2] != ((c >> 11) & 31) * 255 / 31 || q[1] != ((c >> 5) & 63) * 255 / 63 ||
            q[0] != (c & 31) * 255 / 31 || q[3] != 0) return false;
    }
    uint32_t stride = ((uint32_t)w * 4u + 31u) / 32u * 4u;
    for (int y = 0; y < 240; y++) {                    /* bottom-up */
        const uint8_t *row = f + off + (uint32_t)(239 - y) * stride;
        for (int x = 0; x < 320; x++) {
            uint8_t idx = (x & 1) ? (row[x / 2] & 0x0F) : (row[x / 2] >> 4);
            uint8_t *d = &shadow_out[y * 160 + x / 2];
            if (x & 1) *d = (uint8_t)((*d & 0xF0) | idx); else *d = (uint8_t)((*d & 0x0F) | (idx << 4));
        }
    }
    return true;
}

static void make_shadow(uint8_t *s, uint32_t seed)
{
    for (uint32_t i = 0; i < 38400u; i++) {
        seed = seed * 1664525u + 1013904223u;
        s[i] = (uint8_t)(seed >> 24);
    }
    /* recognisable structure too: a white top row, a red left column */
    memset(s, 0x11, 160);
    for (int y = 0; y < 240; y++) s[y * 160] = (uint8_t)((s[y * 160] & 0x0F) | 0x20);
}

static bool file_matches(const char *name11, const uint8_t *shadow)
{
    const uint8_t *e = ref_find(name11);
    if (!e) return false;
    uint32_t size;
    uint8_t *f = ref_read(e, &size);
    if (!f) return false;
    uint8_t *dec = malloc(38400);
    bool ok = ref_bmp_to_shadow(f, size, dec) && memcmp(dec, shadow, 38400) == 0;
    free(dec);
    free(f);
    return ok;
}

static bool fats_equal(void) { return memcmp(m.mem + FAT1, m.mem + FAT2, 2 * SEC) == 0; }

/* Bytes the screenshot store may change: FAT1/FAT2 sector 1, root sector 0,
 * and scratch. Everything else must be byte-identical to `snap`. */
static bool only_allowed_changed(const uint8_t *snap, uint32_t *bad_addr)
{
    static const uint32_t allow[][2] = {
        { 0x202000u, 0x203000u }, { 0x204000u, 0x206000u }, { SCRATCH, SCR_END },
    };
    uint32_t a = 0;
    for (int i = 0; i <= 3; i++) {
        uint32_t end = (i < 3) ? allow[i][0] : CHIP;
        if (memcmp(m.mem + a, snap + a, end - a) != 0) {
            for (uint32_t k = a; k < end; k++) if (m.mem[k] != snap[k]) { *bad_addr = k; break; }
            return false;
        }
        if (i < 3) a = allow[i][1];
    }
    return true;
}

static fat12_cfg_t cfg(void) { fat12_cfg_t c; screenshot_store_cfg(&c); return c; }

static screenshot_status_t save(const uint8_t *shadow, screenshot_result_t *r)
{
    fat12_cfg_t c = cfg();
    return screenshot_store_write(&c, shadow, PAL, r);
}

/* ═══════════════════════════════════════════════════════════════════
 * 1. BMP
 * ═══════════════════════════════════════════════════════════════════ */

static void test_bmp_header(void)
{
    uint8_t h[SCREENSHOT_BMP_HEADER];
    screenshot_bmp4_header(h, PAL);
    CHECK(h[0] == 'B' && h[1] == 'M', "magic");
    CHECK(g32(h + 2) == 38518u, "file size %u", g32(h + 2));
    CHECK(g32(h + 6) == 0u, "reserved");
    CHECK(g32(h + 10) == 118u, "pixel offset %u", g32(h + 10));
    CHECK(g32(h + 14) == 40u, "BITMAPINFOHEADER size");
    CHECK(g32(h + 18) == 320u && g32(h + 22) == 240u, "320x240, bottom-up (positive height)");
    CHECK(g16(h + 26) == 1u && g16(h + 28) == 4u, "1 plane, 4 bpp");
    CHECK(g32(h + 30) == 0u, "BI_RGB");
    CHECK(g32(h + 34) == 38400u, "image size");
    CHECK(g32(h + 46) == 16u, "16 colours used");
    /* Palette: BGR0 with the host decoders' expansion. 0xFCA0 (orange) is the
     * one where rounding vs truncation would differ: r=31 g=37 b=0. */
    const uint8_t *q = h + 54 + 4 * 10;
    CHECK(q[0] == 0 && q[1] == 37 * 255 / 63 && q[2] == 255 && q[3] == 0,
          "orange BGR0 = %u,%u,%u,%u", q[0], q[1], q[2], q[3]);
    q = h + 54 + 4 * 15;   /* 0x6BB0: r=13 g=29 b=16 */
    CHECK(q[0] == 16 * 255 / 31 && q[1] == 29 * 255 / 63 && q[2] == 13 * 255 / 31, "UI_BG BGR");
}

/* ═══════════════════════════════════════════════════════════════════
 * 2. Save, read back with an independent reader
 * ═══════════════════════════════════════════════════════════════════ */

static void test_save_roundtrip(void)
{
    fresh(false);
    uint8_t shadow[38400];
    make_shadow(shadow, 1);
    uint8_t *snap = snapshot();

    screenshot_result_t r;
    CHECK(save(shadow, &r) == SCREENSHOT_SAVED, "status %d", r.status);
    CHECK(strcmp(r.name, "SCRN0001.BMP") == 0, "name %s", r.name);
    CHECK(r.number == 1 && r.size == 38518u, "number %u size %u", r.number, r.size);
    CHECK(r.first_cluster == WIN_FIRST && r.addr == SCRATCH && r.contiguous,
          "cluster %u addr 0x%X contiguous %d", r.first_cluster, r.addr, r.contiguous);
    CHECK(file_matches("SCRN0001BMP", shadow), "file does not decode back to the shadow");

    /* directory entry fields */
    const uint8_t *e = ref_find("SCRN0001BMP");
    CHECK(e && e[11] == 0x20 && g16(e + 26) == WIN_FIRST && g32(e + 28) == 38518u, "dirent fields");
    CHECK(e && (e - (m.mem + ROOT)) / 32 == 11, "entry must take the first free slot (11)");

    /* FAT: both copies, the chain, and the neighbours that share bytes */
    CHECK(fats_equal(), "FAT copies differ after a save");
    for (uint16_t c = WIN_FIRST; c < WIN_FIRST + 9u; c++) CHECK(ref_fat(FAT1, c) == c + 1u, "chain at %u", c);
    CHECK(ref_fat(FAT1, WIN_FIRST + 9u) == 0xFFF, "end of chain");
    CHECK(ref_fat(FAT1, WIN_FIRST + 10u) == 0, "next cluster stays free");
    CHECK(ref_fat(FAT1, 3480) == 0xFFF && ref_fat(FAT1, 3479) == 3480,
          "foreign chain sharing FAT byte 5221 was altered");
    for (uint16_t c = 2; c <= 8; c++) CHECK(ref_fat(FAT1, c) == 0xFFF, "stock cluster %u", c);

    uint32_t bad = 0;
    CHECK(only_allowed_changed(snap, &bad), "byte outside the allowed sectors changed at 0x%06X", bad);
    CHECK(g32(m.mem + JOURNAL) == 0xFFFFFFFFu, "journal header not retired");
    free(snap);
}

static void test_dirty_scratch_is_erased_first(void)
{
    fresh(true);           /* stale bytes in every free scratch cluster */
    uint8_t shadow[38400];
    make_shadow(shadow, 2);
    screenshot_result_t r;
    CHECK(save(shadow, &r) == SCREENSHOT_SAVED, "status %d", r.status);
    CHECK(file_matches("SCRN0001BMP", shadow), "file over stale clusters does not decode");
}

/* ═══════════════════════════════════════════════════════════════════
 * 3. Numbering
 * ═══════════════════════════════════════════════════════════════════ */

static void test_numbering(void)
{
    fresh(false);
    uint8_t shadow[38400];
    make_shadow(shadow, 3);
    screenshot_result_t r;
    save(shadow, &r); CHECK(r.number == 1, "first %u", r.number);
    save(shadow, &r); CHECK(r.number == 2, "second %u", r.number);
    save(shadow, &r); CHECK(r.number == 3, "third %u", r.number);

    fat12_cfg_t c = cfg();
    CHECK(screenshot_store_delete(&c, "SCRN0002.BMP") == SCREENSHOT_SAVED, "delete 2");
    save(shadow, &r);
    CHECK(r.number == 4, "after deleting #2 the next must be max+1 = 4, got %u", r.number);
    CHECK(ref_find("SCRN0002BMP") == NULL, "deleted file still listed");
    CHECK(r.first_cluster == WIN_FIRST + 10u, "freed clusters are reused first-fit (got %u)", r.first_cluster);
    const uint8_t *e = ref_find("SCRN0004BMP");
    CHECK(e && (e - (m.mem + ROOT)) / 32 == 12, "the deleted slot (12) is reused");

    /* a number far ahead (e.g. a file a PC renamed) sets the next one;
     * slot 14 is the end-of-directory marker, so the entry goes there */
    dirent_at(14, "SCRN0041BMP", 0x20, 0, 0);
    save(shadow, &r);
    CHECK(r.number == 42, "after SCRN0041 expected 42, got %u", r.number);
}

static void test_numbering_wraps_to_lowest_unused(void)
{
    fresh(false);
    dirent_at(11, "SCRN9999BMP", 0x20, 0, 0);
    dirent_at(12, "SCRN0001BMP", 0x20, 0, 0);
    reboot();
    uint8_t shadow[38400];
    make_shadow(shadow, 4);
    screenshot_result_t r;
    CHECK(save(shadow, &r) == SCREENSHOT_SAVED, "status %d", r.status);
    CHECK(r.number == 2, "with 9999 taken the lowest unused (2) is next, got %u", r.number);
}

/* ═══════════════════════════════════════════════════════════════════
 * 4. Refusals — asserted as zero erases, zero programs, identical chip
 * ═══════════════════════════════════════════════════════════════════ */

static void expect_refusal(screenshot_status_t want, const char *what)
{
    uint8_t shadow[38400];
    make_shadow(shadow, 5);
    uint8_t *snap = snapshot();
    counters_reset();
    screenshot_result_t r;
    screenshot_status_t st = save(shadow, &r);
    CHECK(st == want, "%s: status %d, expected %d", what, st, want);
    CHECK(m.erases == 0 && m.programs == 0, "%s: %u erases, %u programs", what, m.erases, m.programs);
    CHECK(memcmp(snap, m.mem, CHIP) == 0, "%s: chip changed", what);
    char pop[32];
    screenshot_popup_text(&r, pop, sizeof pop);
    CHECK(strncmp(pop, "Saved", 5) != 0, "%s: popup says \"%s\"", what, pop);
    free(snap);
}

static void test_tenth_save_is_no_space(void)
{
    fresh(false);
    uint8_t shadow[38400];
    for (int i = 1; i <= 9; i++) {
        make_shadow(shadow, 100u + (uint32_t)i);
        screenshot_result_t r;
        CHECK(save(shadow, &r) == SCREENSHOT_SAVED, "save %d: status %d", i, r.status);
    }
    expect_refusal(SCREENSHOT_NO_SPACE, "10th save");
    for (int i = 1; i <= 9; i++) {
        char n[12];
        snprintf(n, sizeof n, "SCRN%04dBMP", i);
        make_shadow(shadow, 100u + (uint32_t)i);
        CHECK(file_matches(n, shadow), "file %d damaged", i);
    }
    uint32_t files = 99;
    fat12_cfg_t c = cfg();
    CHECK(screenshot_store_list(&c, NULL, NULL, &files) == SCREENSHOT_SAVED && files == 0,
          "room for %u more", files);
}

static void test_root_sector_full_is_no_space(void)
{
    fresh(false);
    for (uint32_t s = 11; s < 128; s++) {
        char n[12];
        snprintf(n, sizeof n, "FILL%04uTXT", s);
        dirent_at(s, n, 0x20, 0, 0);
    }
    /* sector 1 of the root (slots 128+) is free but read-only: still no space */
    reboot();
    expect_refusal(SCREENSHOT_NO_SPACE, "root sector 0 full");
}

static void test_unbound_layer_is_not_writable(void)
{
    fresh(false);
    static const flash_region_t bad[2] = {
        { "a", 0x000000u, 0x2000u, FLASH_REGION_KIND_READONLY },
        { "b", 0x001000u, 0x2000u, FLASH_REGION_KIND_RW },
    };
    (void)flash_regions_init_table(&backend, bad, 2);   /* refused: layer dead */
    expect_refusal(SCREENSHOT_FAT_NOT_WRITABLE, "region layer not initialised");
}

static void test_bad_boot_sector_is_not_writable(void)
{
    fresh(false);
    m.mem[VOL + 511] = 0x00;
    expect_refusal(SCREENSHOT_FAT_NOT_WRITABLE, "no 55AA");
    fresh(false);
    le16(m.mem + VOL + 11, 512);
    expect_refusal(SCREENSHOT_FAT_NOT_WRITABLE, "512-byte sectors");
    fresh(false);
    le16(m.mem + VOL + 19, 0);            /* tot16 = 0 and tot32 = 0 */
    expect_refusal(SCREENSHOT_FAT_NOT_WRITABLE, "zero sectors");
    fresh(false);
    memset(m.mem + VOL, 0xFF, SEC);       /* erased boot sector */
    expect_refusal(SCREENSHOT_FAT_NOT_WRITABLE, "erased boot sector");
}

static void test_fat_copies_differ_is_not_writable(void)
{
    fresh(false);
    m.mem[FAT2 + 100] ^= 0x01;            /* in sector 0: far from our entries */
    expect_refusal(SCREENSHOT_FAT_NOT_WRITABLE, "FAT2 sector 0 differs");
    fresh(false);
    m.mem[FAT1 + SEC + 2000] ^= 0x10;     /* in the sector we would rewrite */
    expect_refusal(SCREENSHOT_FAT_NOT_WRITABLE, "FAT1 sector 1 differs");
}

static void test_journal_owned_by_a_file_is_not_writable(void)
{
    fresh(false);
    fat_set_both(3572, 0xFFF);            /* a PC put a file in the journal */
    memset(m.mem + JOURNAL, 0x11, 3 * SEC);
    expect_refusal(SCREENSHOT_FAT_NOT_WRITABLE, "journal clusters allocated");

    /* ...and the maintainer's way out must not be a way in (review
     * 2026-10-02): `screen journal` names the owner instead of promising a
     * discard, and `screen journal discard CONFIRM` refuses, writing nothing. */
    fat12_cfg_t c = cfg();
    fat12_journal_info_t ji;
    CHECK(fat12_journal_read(&c, &ji) == FAT12_OK && ji.state == FAT12_JNL_FOREIGN,
          "journal info state %d, expected FOREIGN", ji.state);
    counters_reset();
    CHECK(fat12_journal_discard(&c) == FAT12_ERR_NOT_WRITABLE, "discard erased a file's cluster");
    CHECK(m.erases == 0 && m.programs == 0 && m.mem[JOURNAL] == 0x11, "refused discard wrote");
}

static void test_readonly_metadata_is_not_writable(void)
{
    /* The region table, not fat12.c, decides: make FAT1 sector 1 read-only
     * and the writer must refuse before touching anything. */
    fresh(false);
    static flash_region_t hostile[FLASH_REGION_COUNT];
    memcpy(hostile, flash_region_table, sizeof hostile);
    hostile[FLASH_REGION_UV_FAT1B].kind = FLASH_REGION_KIND_READONLY;
    CHECK(flash_regions_init_table(&backend, hostile, FLASH_REGION_COUNT) == FLASH_REGION_OK, "init");
    expect_refusal(SCREENSHOT_FAT_NOT_WRITABLE, "FAT1 sector 1 read-only");

    fresh(false);
    memcpy(hostile, flash_region_table, sizeof hostile);
    hostile[FLASH_REGION_UV_ROOT0].kind = FLASH_REGION_KIND_READONLY;
    CHECK(flash_regions_init_table(&backend, hostile, FLASH_REGION_COUNT) == FLASH_REGION_OK, "init");
    expect_refusal(SCREENSHOT_NO_SPACE, "root sector 0 read-only");
}

static void test_window_spanning_two_fat_sectors_is_refused(void)
{
    fresh(false);
    fat12_cfg_t c = cfg();
    c.win_lo = CLUSTER_ADDR(2700);        /* entries 2700..2759 straddle byte 4096 */
    c.win_hi = CLUSTER_ADDR(2760);
    fat12_vol_t v;
    counters_reset();
    CHECK(fat12_mount(&v, &c) == FAT12_ERR_NOT_WRITABLE, "straddling window accepted");
    CHECK(m.erases == 0 && m.programs == 0, "refusal wrote");
}

/* CRC-32 (IEEE, reflected) — the journal's, written out independently. */
static uint32_t crc32_of(const uint8_t *d, uint32_t n)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t i = 0; i < n; i++) {
        crc ^= d[i];
        for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
    }
    return ~crc;
}

#define JNL_MAGIC_W  0x4C4E4A46u
#define MARK(i)      (JOURNAL + 64u + 4u * (i))     /* begin FAT2/FAT1/dir, done */

/* Program a version-2 header (11 words, CRC over the first 10) at JOURNAL. */
static void forge_header(const uint32_t w[10])
{
    uint8_t h[44];
    for (int i = 0; i < 10; i++) le32(h + 4 * i, w[i]);
    le32(h + 40, crc32_of(h, 40));
    memcpy(m.mem + JOURNAL, h, 44);
}

/* CRC-32 over the concatenation of whole sectors at the given addresses. */
static uint32_t crc32_sectors(const uint32_t *addr, int n)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (int k = 0; k < n; k++) {
        const uint8_t *d = m.mem + addr[k];
        for (uint32_t i = 0; i < SEC; i++) {
            crc ^= d[i];
            for (int b = 0; b < 8; b++) crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)-(int32_t)(crc & 1u));
        }
    }
    return ~crc;
}

static void test_forged_journal_is_not_replayed(void)
{
    /* A header that is valid in every other respect — magic, version, its
     * own CRC, the CRCs of both (blank) payload sectors, old-image CRCs that
     * match what the named sectors hold, and the CRC of the metadata around
     * them — but names sectors outside the volume's writable metadata
     * (stock's FAT sector 0 of both copies) must not be applied, and the
     * evidence must stay where it is. Only the target check stands between
     * this header and two erased FAT sector 0s. */
    fresh(false);
    uint8_t ff[SEC];
    memset(ff, 0xFF, sizeof ff);
    uint32_t blank = crc32_of(ff, SEC);
    const uint32_t fat_old[1] = { FAT1 }, dir_old[1] = { ROOT };
    /* what fat12.c would cover for dir target ROOT: every metadata sector
     * but FAT1 sector 1, FAT2 sector 1 and ROOT, in address order */
    const uint32_t others[5] = { FAT1, FAT2, ROOT + SEC, ROOT + 2 * SEC, ROOT + 3 * SEC };
    uint32_t w[10] = { JNL_MAGIC_W, 2u, FAT1, FAT2, ROOT, blank, blank,
                       crc32_sectors(fat_old, 1), crc32_sectors(dir_old, 1),
                       crc32_sectors(others, 5) };
    forge_header(w);
    uint8_t keep[44];
    memcpy(keep, m.mem + JOURNAL, 44);
    reboot();
    expect_refusal(SCREENSHOT_FAT_NOT_WRITABLE, "forged journal header");
    CHECK(memcmp(m.mem + JOURNAL, keep, 44) == 0, "forged header was erased");

    /* A version-1 header (pre-release layout) is not a commitment: a mount
     * discards it and the save goes ahead. */
    fresh(false);
    uint8_t v1[32];
    uint32_t w1[7] = { JNL_MAGIC_W, 1u, FAT1 + SEC, FAT2 + SEC, ROOT, blank, blank };
    for (int i = 0; i < 7; i++) le32(v1 + 4 * i, w1[i]);
    le32(v1 + 28, crc32_of(v1, 28));
    memcpy(m.mem + JOURNAL, v1, 32);
    reboot();
    uint8_t shadow[38400];
    make_shadow(shadow, 6);
    screenshot_result_t r;
    CHECK(save(shadow, &r) == SCREENSHOT_SAVED, "v1 header blocked the save (%d)", r.status);
    CHECK(file_matches("SCRN0001BMP", shadow), "save after discarding v1");
}

/* ═══════════════════════════════════════════════════════════════════
 * 4b. A staged payload that changes after the commit (finding: apply_one
 *     erased the target before checking the payload)
 * ═══════════════════════════════════════════════════════════════════ */

/* Clear the lowest set bit of the first non-zero byte of the staged dir
 * image — what a stray read-modify-write of the scratch sector, or a bit
 * error, would do. */
static void disturb_dir_payload(void)
{
    uint8_t *p = m.mem + JOURNAL + 2u * SEC;
    for (uint32_t i = 0; i < SEC; i++) {
        if (p[i]) { p[i] &= (uint8_t)(p[i] - 1u); return; }
    }
}

static void test_payload_disturbed_after_commit(void)
{
    uint8_t s1[38400], s2[38400];
    make_shadow(s1, 61); make_shadow(s2, 62);
    screenshot_result_t r;

    /* (a) right after the header is programmed: nothing may be applied */
    fresh(false);
    CHECK(save(s1, &r) == SCREENSHOT_SAVED, "setup");
    uint8_t *snap = snapshot();
    m.hook_addr = JOURNAL;
    m.hook = disturb_dir_payload;
    CHECK(save(s2, &r) != SCREENSHOT_SAVED, "(a) save reported success");
    CHECK(memcmp(m.mem + FAT1, snap + FAT1, DATA - FAT1) == 0,
          "(a) metadata changed although a payload no longer matched its CRC");
    CHECK(g32(m.mem + JOURNAL) == JNL_MAGIC_W, "(a) the evidence (header) was erased");
    /* every later mount refuses and writes nothing... */
    reboot();
    uint8_t *snap2 = snapshot();
    fat12_cfg_t c = cfg();
    fat12_vol_t v;
    CHECK(fat12_mount(&v, &c) == FAT12_ERR_NOT_WRITABLE, "(a) mount accepted a bad payload");
    CHECK(m.erases == 0 && m.programs == 0 && memcmp(snap2, m.mem, CHIP) == 0, "(a) refusal wrote");
    /* ...until the maintainer discards the journal; the volume is intact */
    CHECK(fat12_journal_discard(&c) == FAT12_OK, "(a) discard");
    CHECK(fat12_mount(&v, &c) == FAT12_OK, "(a) mount after discard");
    CHECK(save(s2, &r) == SCREENSHOT_SAVED && file_matches("SCRN0002BMP", s2), "(a) save after discard");
    CHECK(file_matches("SCRN0001BMP", s1), "(a) existing file damaged");
    free(snap); free(snap2);

    /* (b) after both FATs are applied, before the directory: the root sector
     *     (stock's entries) must not be erased */
    fresh(false);
    CHECK(save(s1, &r) == SCREENSHOT_SAVED, "setup b");
    snap = snapshot();
    m.hook_addr = MARK(2);                 /* begin-dir mark */
    m.hook = disturb_dir_payload;
    CHECK(save(s2, &r) != SCREENSHOT_SAVED, "(b) save reported success");
    CHECK(m.hook == NULL, "(b) hook never ran: begin-dir mark not programmed");
    CHECK(memcmp(m.mem + ROOT, snap + ROOT, SEC) == 0,
          "(b) root sector 0 rewritten from a payload that no longer matched its CRC");
    free(snap);
}

/* ═══════════════════════════════════════════════════════════════════
 * 5. Power cut at every single erase and program
 * ═══════════════════════════════════════════════════════════════════ */

static void test_power_cut_at_every_step(void)
{
    uint8_t s1[38400], s2[38400], s3[38400];
    make_shadow(s1, 11); make_shadow(s2, 12); make_shadow(s3, 13);
    screenshot_result_t r;

    fresh(true);
    CHECK(save(s1, &r) == SCREENSHOT_SAVED, "setup save");
    uint8_t *before = snapshot();

    /* Dry run: how many operations does the second save take? */
    counters_reset();
    CHECK(save(s2, &r) == SCREENSHOT_SAVED, "dry run");
    long total = m.ops;
    CHECK(total > 300, "suspiciously few operations: %ld", total);

    int old_state = 0, new_state = 0;
    for (long k = 0; k < total; k++) {
        restore(before);
        reboot();
        m.cut_at = k;
        screenshot_status_t st = save(s2, &r);
        if (st == SCREENSHOT_SAVED) {
            CHECK(false, "cut at op %ld/%ld but the save reported success", k, total);
            break;
        }
        char pop[32];
        screenshot_popup_text(&r, pop, sizeof pop);
        if (strncmp(pop, "Saved", 5) == 0) { CHECK(false, "cut at %ld: popup \"%s\"", k, pop); break; }

        reboot();                                  /* power back on */
        fat12_cfg_t c = cfg();
        fat12_vol_t v;
        /* recovery runs at boot (screenshot_boot_recover -> this) */
        screenshot_status_t rs = screenshot_store_recover(&c);
        if (rs != SCREENSHOT_SAVED) { CHECK(false, "cut at op %ld: boot recovery -> %d", k, rs); break; }
        if (g32(m.mem + JOURNAL) != 0xFFFFFFFFu) { CHECK(false, "cut at %ld: boot left the journal", k); break; }
        c.no_recover = true;                       /* nothing may be left for a mount */
        fat12_status_t ms = fat12_mount(&v, &c);
        if (ms != FAT12_OK) { CHECK(false, "cut at op %ld: mount -> %s", k, fat12_strerror(ms)); break; }

        bool has2 = ref_find("SCRN0002BMP") != NULL;
        if (has2) {
            new_state++;
            if (!file_matches("SCRN0002BMP", s2)) { CHECK(false, "cut at %ld: new file corrupt", k); break; }
        } else {
            old_state++;
            /* old state means old metadata, byte for byte */
            if (memcmp(m.mem + FAT1, before + FAT1, DATA - FAT1) != 0) {
                CHECK(false, "cut at %ld: metadata changed without the file appearing", k);
                break;
            }
        }
        if (!fats_equal()) { CHECK(false, "cut at %ld: FAT copies differ after recovery", k); break; }
        if (!file_matches("SCRN0001BMP", s1)) { CHECK(false, "cut at %ld: existing file damaged", k); break; }
        uint32_t bad = 0;
        if (!only_allowed_changed(before, &bad)) {
            CHECK(false, "cut at %ld: byte 0x%06X outside the allowed sectors changed", k, bad);
            break;
        }
        if (g32(m.mem + JOURNAL) != 0xFFFFFFFFu) { CHECK(false, "cut at %ld: journal not retired", k); break; }

        /* and the volume is still usable */
        if ((k % 7) == 0) {
            st = save(s3, &r);
            if (st != SCREENSHOT_SAVED || !file_matches(has2 ? "SCRN0003BMP" : "SCRN0002BMP", s3)) {
                CHECK(false, "cut at %ld: next save failed (%d)", k, st);
                break;
            }
        }
    }
    printf("      %ld cut points: %d recovered to the old volume, %d to the new one\n",
           total, old_state, new_state);
    CHECK(old_state > 0 && new_state > 0, "both sides of the commit point must be exercised");
    free(before);
}

static void test_power_cut_during_delete(void)
{
    uint8_t s1[38400], s2[38400];
    make_shadow(s1, 51); make_shadow(s2, 52);
    screenshot_result_t r;
    fresh(false);
    save(s1, &r);
    save(s2, &r);
    uint8_t *before = snapshot();
    fat12_cfg_t c = cfg();

    counters_reset();
    CHECK(screenshot_store_delete(&c, "SCRN0001.BMP") == SCREENSHOT_SAVED, "dry run");
    long total = m.ops;

    int kept = 0, gone = 0;
    for (long k = 0; k < total; k++) {
        restore(before);
        reboot();
        m.cut_at = k;
        if (screenshot_store_delete(&c, "SCRN0001.BMP") == SCREENSHOT_SAVED) {
            CHECK(false, "cut at %ld reported success", k);
            break;
        }
        reboot();
        fat12_vol_t v;
        if (fat12_mount(&v, &c) != FAT12_OK) { CHECK(false, "cut at %ld: mount refused", k); break; }
        bool present = ref_find("SCRN0001BMP") != NULL;
        if (present) {
            kept++;
            if (!file_matches("SCRN0001BMP", s1)) { CHECK(false, "cut at %ld: file torn", k); break; }
        } else {
            gone++;
            for (uint16_t cl = WIN_FIRST; cl < WIN_FIRST + 10u; cl++) {
                if (ref_fat(FAT1, cl) != 0) { CHECK(false, "cut at %ld: cluster %u leaked", k, cl); break; }
            }
        }
        if (!fats_equal() || !file_matches("SCRN0002BMP", s2)) {
            CHECK(false, "cut at %ld: FATs differ or the other file was damaged", k);
            break;
        }
    }
    printf("      %ld cut points: file kept %d, file deleted %d\n", total, kept, gone);
    CHECK(kept > 0 && gone > 0, "both sides of the commit point must be exercised");
    free(before);
}

/* ═══════════════════════════════════════════════════════════════════
 * 5b. A replay never overwrites somebody else's write (fat12.h, rule 5)
 * ═══════════════════════════════════════════════════════════════════ */

/* What stock (or a PC through stock's USB drive) does to the volume: a new
 * root file in the first free slot of the root — FatFS takes the first entry
 * whose first byte is 0x00 or 0xE5, so a torn (0xFF) sector 0 pushes it into
 * sector 1. `alloc` also gives it cluster 9 in both FATs — sector 0, where
 * stock allocates — otherwise it is a zero-length file (directory only).
 * Returns the slot, or -1. */
static int foreign_root_file(const char *name11, bool alloc)
{
    for (uint32_t slot = 0; slot < 512; slot++) {
        uint8_t b0 = m.mem[ROOT + slot * 32u];
        if (b0 == 0x00 || b0 == 0xE5) {
            dirent_at(slot, name11, 0x20, alloc ? 9 : 0, alloc ? 100 : 0);
            if (alloc) {
                fat_set_both(9, 0xFFF);
                memset(m.mem + CLUSTER_ADDR(9), 0x42, 100);
            }
            return (int)slot;
        }
    }
    return -1;
}

static bool foreign_intact(const char *name11, bool alloc)
{
    const uint8_t *e = ref_find(name11);
    if (e == NULL) return false;
    return !alloc || (ref_fat(FAT1, 9) == 0xFFF && g16(e + 26) == 9);
}

static void test_stale_header_after_completion_is_not_replayed(void)
{
    /* The review's repro (stale.c): a save whose three targets were applied
     * and verified, cut during the retire erase so the committed header
     * survives; stock then adds a root file; OpenScope boots. Replaying the
     * old payload would erase stock's entry. The foreign file here touches
     * root sector 0 only (zero-length), so neither the other-metadata CRC
     * nor the old/new classification can see it: the DONE mark has to. */
    uint8_t s1[38400], s2[38400];
    make_shadow(s1, 71); make_shadow(s2, 72);
    screenshot_result_t r;
    fresh(false);
    CHECK(save(s1, &r) == SCREENSHOT_SAVED, "setup");
    uint8_t *before = snapshot();
    counters_reset();
    CHECK(save(s2, &r) == SCREENSHOT_SAVED, "dry run");
    long total = m.ops;
    int found = 0;
    for (long k = total - 1; k >= total - 2 && !found; k--) {
        restore(before);
        reboot();
        m.cut_at = k;
        (void)save(s2, &r);
        if (g32(m.mem + JOURNAL) == JNL_MAGIC_W && ref_find("SCRN0002BMP")) found = 1;
    }
    CHECK(found, "could not leave a committed, fully applied header behind");
    CHECK(g32(m.mem + MARK(3)) != 0xFFFFFFFFu, "the surviving header has no DONE mark");
    int slot = foreign_root_file("EMPTY   TXT", false);
    CHECK(slot >= 0, "no free slot for the foreign file");
    reboot();
    fat12_cfg_t c = cfg();
    CHECK(screenshot_store_recover(&c) == SCREENSHOT_SAVED, "boot recovery refused a DONE header");
    CHECK(foreign_intact("EMPTY   TXT", false), "stale replay erased stock's root entry (slot %d)", slot);
    CHECK(file_matches("SCRN0002BMP", s2) && file_matches("SCRN0001BMP", s1), "files damaged");
    CHECK(g32(m.mem + JOURNAL) == 0xFFFFFFFFu, "header not retired");
    free(before);
}

/* Cut a save at every operation, let "stock" write the volume, then boot
 * OpenScope. The foreign write must survive whenever it can: always when it
 * allocates in FAT sector 0 (other-metadata CRC), and whenever the root
 * sector was not the target being rewritten at the cut when it touches
 * root sector 0 only (old/new classification). In the one case nothing can
 * tell apart — stock wrote into the very sector the cut left torn — it is
 * counted, not asserted. A refusal must write nothing. */
static void foreign_sweep(bool alloc, const char *label)
{
    uint8_t s1[38400], s2[38400];
    make_shadow(s1, 81); make_shadow(s2, 82);
    screenshot_result_t r;
    fresh(false);
    CHECK(save(s1, &r) == SCREENSHOT_SAVED, "%s: setup", label);
    uint8_t *before = snapshot();
    counters_reset();
    CHECK(save(s2, &r) == SCREENSHOT_SAVED, "%s: dry run", label);
    long total = m.ops;

    int survived = 0, refused = 0, torn_target = 0;
    for (long k = 0; k < total; k++) {
        restore(before);
        reboot();
        m.cut_at = k;
        (void)save(s2, &r);
        bool committed = g32(m.mem + JOURNAL) == JNL_MAGIC_W;
        bool dir_in_flight = committed && g32(m.mem + MARK(2)) != 0xFFFFFFFFu &&
                             g32(m.mem + MARK(3)) == 0xFFFFFFFFu;
        int fslot = foreign_root_file("FOREIGN TXT", alloc);
        if (fslot < 0) { CHECK(false, "%s: no slot", label); break; }
        uint32_t fent = ROOT + (uint32_t)fslot * 32u;

        reboot();
        fat12_cfg_t c = cfg();
        screenshot_status_t rs = screenshot_store_recover(&c);
        if (rs != SCREENSHOT_SAVED) {
            refused++;
            /* every change goes through m_erase/m_program: none = untouched */
            if (m.erases != 0 || m.programs != 0) {
                CHECK(false, "%s: cut at %ld: refusal wrote (%u erases, %u programs)",
                      label, k, m.erases, m.programs);
                break;
            }
        }
        if (foreign_intact("FOREIGN TXT", alloc)) {
            survived++;
        } else if (!alloc && dir_in_flight) {
            torn_target++;
        } else {
            CHECK(false, "%s: cut at %ld/%ld: recovery overwrote the foreign file "
                  "(committed %d, dir in flight %d)", label, k, total, committed, dir_in_flight);
            break;
        }
        /* Outside the store's sectors, only the foreign write itself may
         * have changed anything: its directory entry (root sector 1 when a
         * torn sector 0 pushed it there) and, with `alloc`, FAT entry 9 and
         * cluster 9. Checked byte by byte against `before`. */
        bool stray = false;
        for (uint32_t blk = 0; blk < CHIP && !stray; blk += SEC) {
            if (memcmp(m.mem + blk, before + blk, SEC) == 0) continue;
            for (uint32_t a = blk; a < blk + SEC && !stray; a++) {
                if (m.mem[a] == before[a]) continue;
                bool ok = (a >= 0x202000u && a < 0x203000u) || (a >= 0x204000u && a < 0x206000u) ||
                          (a >= SCRATCH && a < SCR_END) || (a >= fent && a < fent + 32u);
                if (alloc) {
                    ok = ok || (a >= FAT1 && a < FAT1 + 16u) || (a >= FAT2 && a < FAT2 + 16u) ||
                         (a >= CLUSTER_ADDR(9) && a < CLUSTER_ADDR(10));
                }
                if (!ok) {
                    CHECK(false, "%s: cut at %ld: byte 0x%06X outside the allowed sectors", label, k, a);
                    stray = true;
                }
            }
        }
        if (stray) break;
    }
    printf("      %s: %ld cut points: foreign file kept %d (recovery refused %d), "
           "lost only in the torn-target window %d\n", label, total, survived, refused, torn_target);
    CHECK(refused > 0, "%s: no cut point exercised a refusal", label);
    if (alloc) CHECK(torn_target == 0, "%s: an allocating foreign write was lost", label);
    free(before);
}

static void test_foreign_alloc_after_cut_is_never_overwritten(void)
{
    foreign_sweep(true, "alloc in FAT sector 0");
}

static void test_foreign_root_write_after_cut(void)
{
    foreign_sweep(false, "root sector 0 only");
}

static void test_boot_recovery_reads_only_the_header(void)
{
    fresh(false);
    uint8_t s[38400];
    make_shadow(s, 91);
    screenshot_result_t r;
    CHECK(save(s, &r) == SCREENSHOT_SAVED, "setup");
    reboot();
    fat12_cfg_t c = cfg();
    CHECK(screenshot_store_recover(&c) == SCREENSHOT_SAVED, "recover on a blank journal");
    CHECK(m.erases == 0 && m.programs == 0, "recover with nothing pending wrote");
    CHECK(m.read_bytes <= 128u, "recover with nothing pending read %u bytes", m.read_bytes);
}

static void test_list_is_read_only(void)
{
    /* Leave a committed transaction pending (cut right after the header). */
    uint8_t s1[38400], s2[38400];
    make_shadow(s1, 92); make_shadow(s2, 93);
    screenshot_result_t r;
    fresh(false);
    CHECK(save(s1, &r) == SCREENSHOT_SAVED, "setup");
    /* the first cut point that leaves a whole header and no DONE mark */
    long k;
    uint8_t *base = snapshot();
    for (k = 0; k < 2000; k++) {
        restore(base); reboot(); m.cut_at = k;
        (void)save(s2, &r);
        if (g32(m.mem + JOURNAL) == JNL_MAGIC_W && g32(m.mem + JOURNAL + 40) != 0xFFFFFFFFu &&
            g32(m.mem + MARK(3)) == 0xFFFFFFFFu) break;
    }
    CHECK(k < 2000, "could not leave a pending header");
    reboot();
    uint8_t *snap = snapshot();
    fat12_cfg_t c = cfg();
    uint32_t room = 0;
    CHECK(screenshot_store_list(&c, NULL, NULL, &room) == SCREENSHOT_PENDING, "ls did not report pending");
    CHECK(m.erases == 0 && m.programs == 0 && memcmp(snap, m.mem, CHIP) == 0, "ls wrote");
    CHECK(screenshot_store_recover(&c) == SCREENSHOT_SAVED, "boot recovery");
    CHECK(screenshot_store_list(&c, NULL, NULL, &room) == SCREENSHOT_SAVED, "ls after recovery");
    CHECK(file_matches("SCRN0002BMP", s2), "the pending save was not finished by recovery");
    free(snap); free(base);
}

static void test_journal_info(void)
{
    fresh(false);
    fat12_cfg_t c = cfg();
    fat12_journal_info_t ji;
    CHECK(fat12_journal_read(&c, &ji) == FAT12_OK && ji.state == FAT12_JNL_BLANK, "blank");
    memset(m.mem + JOURNAL, 0x00, 8);
    CHECK(fat12_journal_read(&c, &ji) == FAT12_OK && ji.state == FAT12_JNL_UNCOMMITTED, "garbage");
    uint32_t w[10] = { JNL_MAGIC_W, 2u, FAT1 + SEC, FAT2 + SEC, ROOT, 1, 2, 3, 4, 5 };
    memset(m.mem + JOURNAL, 0xFF, SEC);
    forge_header(w);
    CHECK(fat12_journal_read(&c, &ji) == FAT12_OK && ji.state == FAT12_JNL_COMMITTED, "committed");
    CHECK(ji.hdr[2] == FAT1 + SEC && ji.mark[0] == 0xFFFFFFFFu, "fields");
    memset(m.mem + MARK(3), 0, 4);
    CHECK(fat12_journal_read(&c, &ji) == FAT12_OK && ji.state == FAT12_JNL_DONE, "done");
    counters_reset();
    CHECK(fat12_journal_discard(&c) == FAT12_OK && m.erases == 1, "discard erases one sector");
    CHECK(fat12_journal_read(&c, &ji) == FAT12_OK && ji.state == FAT12_JNL_BLANK, "blank after discard");
}

/* ═══════════════════════════════════════════════════════════════════
 * 5c. The store's state byte: one queued SAVE, no save under another
 *     modal owner, a modal COUNT (findings 7 and 8)
 * ═══════════════════════════════════════════════════════════════════ */

static void test_gate(void)
{
    volatile uint8_t g = 0, modal = 0;

    /* a double press is one request */
    CHECK(screenshot_gate_request(&g), "first press");
    CHECK(!screenshot_gate_request(&g), "second press while queued accepted");
    /* the display task consumes it */
    CHECK(screenshot_gate_begin(&g, &modal, true, true), "queued save could not begin");
    CHECK(g == SCREENSHOT_GATE_BUSY && modal == 1, "begin: g=%u modal=%u", g, modal);
    CHECK(!screenshot_gate_request(&g), "press while saving accepted");
    CHECK(!screenshot_gate_begin(&g, &modal, false, false), "second operation while busy");
    screenshot_gate_end(&g, &modal, true);
    CHECK(g == 0 && modal == 0, "end: g=%u modal=%u", g, modal);

    /* a request the queue refused is given back */
    CHECK(screenshot_gate_request(&g), "press");
    screenshot_gate_cancel(&g);
    CHECK(g == 0 && screenshot_gate_request(&g), "cancelled request still claimed");
    screenshot_gate_cancel(&g);

    /* POWER overlay owns the screen: a save is refused and touches nothing */
    modal = 1;
    CHECK(!screenshot_gate_begin(&g, &modal, true, false), "save under the POWER overlay");
    CHECK(g == 0 && modal == 1, "refused save changed state: g=%u modal=%u", g, modal);
    /* ...a listing (no screen) is not */
    CHECK(screenshot_gate_begin(&g, &modal, false, false), "ls under a modal refused");
    screenshot_gate_end(&g, &modal, false);
    CHECK(modal == 1, "ls changed the modal count");

    /* A save gives back exactly its own reference — never a snapshot taken
     * at its start. The old bool code restored `false` here while another
     * owner still held the screen (and `true` after one had let go, which
     * froze the display for good). */
    modal = 0;
    CHECK(screenshot_gate_begin(&g, &modal, true, false), "save");
    modal = (uint8_t)(modal + 1u);           /* another owner takes the screen */
    screenshot_gate_end(&g, &modal, true);
    CHECK(modal == 1, "save end left modal %u while another owner holds it", modal);
    modal = (uint8_t)(modal - 1u);           /* ...which then releases it      */
    CHECK(modal == 0, "modal count %u after both owners released", modal);
}

static void test_store_owns_scratch(void)
{
    CHECK(screenshot_store_owns(SCRATCH, SEC), "first window cluster");
    CHECK(screenshot_store_owns(JOURNAL, SEC), "journal header");
    CHECK(screenshot_store_owns(SCR_END - SEC, SEC), "last journal sector");
    CHECK(!screenshot_store_owns(SCRATCH - SEC, SEC), "modules (below scratch)");
    CHECK(!screenshot_store_owns(SCR_END, SEC), "calbackup (above scratch)");
    CHECK(screenshot_store_owns(SCRATCH - SEC, 2u * SEC), "range straddling into scratch");
    CHECK(!screenshot_store_owns(0x200000u, SEC), "volume boot sector is not the store's");
}

/* ═══════════════════════════════════════════════════════════════════
 * 6. Delete, list, popup
 * ═══════════════════════════════════════════════════════════════════ */

static void test_delete(void)
{
    fresh(false);
    uint8_t s[38400];
    make_shadow(s, 21);
    screenshot_result_t r;
    save(s, &r);
    save(s, &r);
    fat12_cfg_t c = cfg();
    uint8_t *snap = snapshot();
    CHECK(screenshot_store_delete(&c, "scrn0001.bmp") == SCREENSHOT_SAVED, "delete by lowercase name");
    CHECK(ref_find("SCRN0001BMP") == NULL, "still there");
    CHECK(m.mem[ROOT + 11 * 32] == 0xE5, "slot not marked deleted");
    for (uint16_t k = WIN_FIRST; k < WIN_FIRST + 10u; k++) CHECK(ref_fat(FAT1, k) == 0, "cluster %u not freed", k);
    CHECK(fats_equal(), "FATs differ after delete");
    CHECK(file_matches("SCRN0002BMP", s), "the other file was damaged");
    uint32_t bad = 0;
    CHECK(only_allowed_changed(snap, &bad), "delete changed 0x%06X", bad);
    free(snap);

    CHECK(screenshot_store_delete(&c, "2") == SCREENSHOT_SAVED, "delete by number");
    CHECK(screenshot_store_delete(&c, "SCRN0002.BMP") == SCREENSHOT_NOT_FOUND, "double delete");
    CHECK(screenshot_store_delete(&c, "HOST.TXT") == SCREENSHOT_NOT_FOUND, "non-screenshot name");

    /* a SCRN name whose clusters are not in the window is not ours to delete */
    dirent_at(13, "SCRN0077BMP", 0x20, 3479, 5000);
    snap = snapshot();
    counters_reset();
    CHECK(screenshot_store_delete(&c, "SCRN0077.BMP") == SCREENSHOT_FAT_NOT_WRITABLE, "foreign chain deleted");
    CHECK(m.erases == 0 && m.programs == 0 && memcmp(snap, m.mem, CHIP) == 0, "refused delete wrote");
    free(snap);
}

typedef struct { int n; uint16_t nums[16]; } list_acc_t;
static void list_cb(void *ctx, const screenshot_result_t *f)
{
    list_acc_t *a = ctx;
    if (a->n < 16) a->nums[a->n] = f->number;
    a->n++;
}

static void test_list(void)
{
    fresh(false);
    uint8_t s[38400];
    make_shadow(s, 31);
    screenshot_result_t r;
    save(s, &r); save(s, &r); save(s, &r);
    list_acc_t a = { 0, { 0 } };
    uint32_t room = 0;
    fat12_cfg_t c = cfg();
    CHECK(screenshot_store_list(&c, list_cb, &a, &room) == SCREENSHOT_SAVED, "list");
    CHECK(a.n == 3 && a.nums[0] == 1 && a.nums[2] == 3, "listed %d", a.n);
    CHECK(room == 6, "room for %u, expected 6", room);
}

static void test_popup_text(void)
{
    screenshot_result_t r;
    char b[32];
    memset(&r, 0, sizeof r);
    r.status = SCREENSHOT_SAVED;
    strcpy(r.name, "SCRN0007.BMP");
    screenshot_popup_text(&r, b, sizeof b);
    CHECK(strcmp(b, "Saved SCRN0007.BMP") == 0, "\"%s\"", b);
    r.name[0] = '\0';
    screenshot_popup_text(&r, b, sizeof b);
    CHECK(strcmp(b, "Write failed") == 0, "Saved without a file: \"%s\"", b);
    r.status = SCREENSHOT_NO_SPACE;        screenshot_popup_text(&r, b, sizeof b);
    CHECK(strcmp(b, "No space") == 0, "\"%s\"", b);
    r.status = SCREENSHOT_FAT_NOT_WRITABLE; screenshot_popup_text(&r, b, sizeof b);
    CHECK(strcmp(b, "FAT not writable") == 0, "\"%s\"", b);
    r.status = SCREENSHOT_BUSY;            screenshot_popup_text(&r, b, sizeof b);
    CHECK(strcmp(b, "Busy") == 0, "\"%s\"", b);
    r.status = SCREENSHOT_WRITE_FAILED;    screenshot_popup_text(&r, b, sizeof b);
    CHECK(strcmp(b, "Write failed") == 0, "\"%s\"", b);
    screenshot_popup_text(&r, b, 4);
    CHECK(strlen(b) == 3, "truncation");
}

/* ═══════════════════════════════════════════════════════════════════
 * Image for the independent Python decoder
 * ═══════════════════════════════════════════════════════════════════ */

static int dump_image(const char *path)
{
    uint8_t s1[38400], s2[38400];
    make_shadow(s1, 41); make_shadow(s2, 42);
    fresh(false);
    screenshot_result_t r;
    if (save(s1, &r) != SCREENSHOT_SAVED || save(s2, &r) != SCREENSHOT_SAVED) return 1;
    FILE *f = fopen(path, "wb");
    if (!f) return 1;
    fwrite(m.mem + VOL, 1, CHIP - VOL, f);
    fclose(f);
    char sp[512];
    snprintf(sp, sizeof sp, "%s.shadow", path);
    f = fopen(sp, "wb");
    if (!f) return 1;
    fwrite(s1, 1, sizeof s1, f);
    fwrite(s2, 1, sizeof s2, f);
    fclose(f);
    return 0;
}

int main(int argc, char **argv)
{
    printf("screenshot store: BMP + FAT12 writer + journal (NOR model)\n");
    run("BMP header fields and palette", test_bmp_header);
    run("save -> independent FAT12/BMP decode == shadow", test_save_roundtrip);
    run("stale bytes in free clusters are erased first", test_dirty_scratch_is_erased_first);
    run("numbering is max+1, deleted slot reused", test_numbering);
    run("numbering falls back to the lowest unused", test_numbering_wraps_to_lowest_unused);
    run("10th save: No space, zero writes", test_tenth_save_is_no_space);
    run("root sector 0 full: No space, zero writes", test_root_sector_full_is_no_space);
    run("unbound region layer: FAT not writable", test_unbound_layer_is_not_writable);
    run("unknown boot sector: FAT not writable", test_bad_boot_sector_is_not_writable);
    run("FAT copies differ: FAT not writable", test_fat_copies_differ_is_not_writable);
    run("journal clusters owned by a file: refused", test_journal_owned_by_a_file_is_not_writable);
    run("read-only metadata in the table: refused", test_readonly_metadata_is_not_writable);
    run("window across two FAT sectors: refused", test_window_spanning_two_fat_sectors_is_refused);
    run("forged journal header is not replayed", test_forged_journal_is_not_replayed);
    run("payload changed after commit: no target erased", test_payload_disturbed_after_commit);
    run("power cut at every erase/program recovers at boot", test_power_cut_at_every_step);
    run("power cut at every step of a delete recovers", test_power_cut_during_delete);
    run("stale DONE header + stock root write: no replay", test_stale_header_after_completion_is_not_replayed);
    run("cut + stock allocation: never overwritten", test_foreign_alloc_after_cut_is_never_overwritten);
    run("cut + stock root-only write: kept unless torn", test_foreign_root_write_after_cut);
    run("boot recovery reads only the header", test_boot_recovery_reads_only_the_header);
    run("screen ls is read-only, reports pending", test_list_is_read_only);
    run("journal info / discard", test_journal_info);
    run("state byte: one request, no save under a modal", test_gate);
    run("wtest guard: scratch belongs to the store", test_store_owns_scratch);
    run("delete frees chain, refuses foreign chains", test_delete);
    run("list + room", test_list);
    run("popup text", test_popup_text);

    int rc = 0;
    if (argc > 1) {
        rc = dump_image(argv[1]);
        printf("%s volume image -> %s\n", rc ? "FAILED to write" : "wrote", argv[1]);
    }
    printf("\n%d/%d tests passed\n", tests_run - tests_failed, tests_run);
    free(m.mem);
    return (tests_failed || rc) ? 1 : 0;
}
