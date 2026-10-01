/*
 * fat12.c — minimal FAT12 file writer over the W25Q region layer.
 * See fat12.h for the scope, the safety argument and the journal layout.
 *
 * RAM: no static state at all. The largest buffer is one 64-byte stack chunk;
 * every sector-sized operation is streamed through it, so no 4 KB image is
 * ever held in RAM (the journal sectors ARE the staging copy). Stack matters
 * as much as static RAM: from screenshot_save() down through the region layer
 * and flash_fs the deepest path is ~1.1 KB (arm-none-eabi-gcc -Os
 * -fstack-usage, 2026-10-02), plus a 104 B exception frame. It runs on the
 * display task (SAVE) or the shell task (`screen save`), 3 KB each — never on
 * the 1.5 KB input task.
 */

#include "fat12.h"
#include "flash_regions.h"

#include <string.h>

#define CHUNK            64u    /* stack I/O unit; divides FAT12_SECTOR */
#define FAT12_MAX_CLUSTERS 4084u
#define EOC              0xFFFu
#define JNL_MAGIC        0x4C4E4A46u   /* "FJNL" */
#define JNL_VERSION      2u
#define JNL_WORDS        FAT12_JNL_WORDS
#define JNL_MARK_OFF     64u           /* marks: begin FAT2, begin FAT1, begin dir, done */
#define JNL_DONE         3u

/* Header word indices (fat12.h, THE JOURNAL). */
enum {
    H_MAGIC, H_VERSION, H_FAT1, H_FAT2, H_DIR,
    H_FAT_NEW, H_DIR_NEW, H_FAT_OLD, H_DIR_OLD, H_OTHERS, H_CRC
};
_Static_assert(H_CRC + 1 == JNL_WORDS, "header layout");
_Static_assert(JNL_WORDS * 4u <= JNL_MARK_OFF, "marks overlap the header");

/* ═══════════════════════════════════════════════════════════════════
 * Small helpers
 * ═══════════════════════════════════════════════════════════════════ */

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}
static void wr16(uint8_t *p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24);
}

static uint32_t crc32_update(uint32_t crc, const uint8_t *d, uint32_t n)
{
    for (uint32_t i = 0; i < n; i++) {
        crc ^= d[i];
        for (int b = 0; b < 8; b++) {
            uint32_t mask = (uint32_t)-(int32_t)(crc & 1u);
            crc = (crc >> 1) ^ (0xEDB88320u & mask);
        }
    }
    return crc;
}

static void yield(const fat12_vol_t *v)
{
    if (v->cfg.yield) {
        v->cfg.yield();
    }
}

static fat12_status_t rd(uint32_t addr, void *buf, uint32_t len)
{
    return flash_regions_read_abs(addr, buf, len) == FLASH_REGION_OK ? FAT12_OK : FAT12_ERR_IO;
}

static fat12_status_t wr(uint32_t addr, const void *buf, uint32_t len)
{
    return flash_regions_write_abs(addr, buf, len) == FLASH_REGION_OK ? FAT12_OK : FAT12_ERR_IO;
}

static fat12_status_t erase(uint32_t addr)
{
    return flash_regions_erase_abs(addr, FAT12_SECTOR) == FLASH_REGION_OK ? FAT12_OK : FAT12_ERR_IO;
}

static bool writable(uint32_t addr, uint32_t len)
{
    return flash_regions_check_abs(addr, len) == FLASH_REGION_OK;
}

/* FAT12 entry n occupies bytes n*3/2 and n*3/2+1 of the FAT. */
static uint32_t fat_byte(uint16_t n) { return (uint32_t)n + ((uint32_t)n >> 1); }

static fat12_status_t fat_get(const fat12_vol_t *v, int copy, uint16_t n, uint16_t *val)
{
    uint8_t b[2];
    fat12_status_t st = rd(v->fat_addr[copy] + fat_byte(n), b, 2);
    if (st != FAT12_OK) return st;
    uint16_t w = rd16(b);
    *val = (n & 1u) ? (uint16_t)(w >> 4) : (uint16_t)(w & 0x0FFFu);
    return FAT12_OK;
}

uint32_t fat12_cluster_addr(const fat12_vol_t *v, uint16_t cluster)
{
    if (cluster < 2u || cluster > v->max_cluster) return 0u;
    return v->data_addr + (uint32_t)(cluster - 2u) * FAT12_SECTOR;
}

static bool in_window(const fat12_vol_t *v, uint16_t c)
{
    return c >= v->win_first && c <= v->win_last;
}

const char *fat12_strerror(fat12_status_t st)
{
    switch (st) {
    case FAT12_OK:               return "ok";
    case FAT12_ERR_NOT_WRITABLE: return "FAT not writable";
    case FAT12_ERR_NO_SPACE:     return "no space";
    case FAT12_ERR_IO:           return "flash write failed";
    case FAT12_ERR_NOT_FOUND:    return "not found";
    case FAT12_ERR_EXISTS:       return "already exists";
    case FAT12_ERR_BAD_ARG:      return "bad argument";
    case FAT12_ERR_PENDING:      return "interrupted save pending";
    }
    return "unknown";
}

/* ═══════════════════════════════════════════════════════════════════
 * Patches: what changes inside a metadata sector image
 * ═══════════════════════════════════════════════════════════════════ */

typedef struct {
    uint16_t cluster[FAT12_MAX_CHAIN];  /* the chain, in order              */
    uint8_t  count;
    bool     release;                   /* delete: every entry -> 0 (free)  */
    uint32_t dir_target;              /* root-dir sector to rewrite          */
    uint32_t dir_off;                 /* entry offset inside that sector     */
    uint8_t  dirent[FAT12_DIRENT_SIZE];
} txn_t;

/* Apply the FAT entry changes to `buf`, which holds FAT bytes
 * [fat_off, fat_off+len). Each FAT12 byte belongs to one or two entries and
 * an entry's two bytes are updated independently, so a chunk boundary (or a
 * sector boundary) between them needs no special case. */
static void patch_fat(const txn_t *t, uint8_t *buf, uint32_t fat_off, uint32_t len)
{
    for (uint8_t i = 0; i < t->count; i++) {
        uint16_t n = t->cluster[i];
        uint16_t val = t->release ? 0u
                     : (i + 1u < t->count) ? t->cluster[i + 1u] : (uint16_t)EOC;
        uint32_t b0 = fat_byte(n);
        for (uint32_t k = 0; k < 2u; k++) {
            uint32_t pos = b0 + k;
            if (pos < fat_off || pos >= fat_off + len) continue;
            uint8_t *p = &buf[pos - fat_off];
            if ((n & 1u) == 0u) {
                *p = (k == 0u) ? (uint8_t)(val & 0xFFu)
                               : (uint8_t)((*p & 0xF0u) | ((val >> 8) & 0x0Fu));
            } else {
                *p = (k == 0u) ? (uint8_t)((*p & 0x0Fu) | ((val & 0x0Fu) << 4))
                               : (uint8_t)((val >> 4) & 0xFFu);
            }
        }
    }
}

static void patch_dir(const txn_t *t, uint8_t *buf, uint32_t sec_off, uint32_t len)
{
    for (uint32_t k = 0; k < FAT12_DIRENT_SIZE; k++) {
        uint32_t pos = t->dir_off + k;
        if (pos >= sec_off && pos < sec_off + len) {
            buf[pos - sec_off] = t->dirent[k];
        }
    }
}

/* ═══════════════════════════════════════════════════════════════════
 * Journal
 * ═══════════════════════════════════════════════════════════════════ */

/* Stream `src` sector through a patch into the (erased) payload sector `dst`.
 * Returns the CRC of what was written (*crc_new) and of what was read before
 * patching (*crc_old). kind 0 = FAT image, 1 = dir image. */
static fat12_status_t stage(const fat12_vol_t *v, const txn_t *t, int kind,
                            uint32_t src, uint32_t dst, uint32_t *crc_new, uint32_t *crc_old)
{
    uint8_t buf[CHUNK];
    uint32_t crc = 0xFFFFFFFFu, old = 0xFFFFFFFFu;
    fat12_status_t st = erase(dst);
    if (st != FAT12_OK) return st;
    for (uint32_t off = 0; off < FAT12_SECTOR; off += CHUNK) {
        st = rd(src + off, buf, CHUNK);
        if (st != FAT12_OK) return st;
        old = crc32_update(old, buf, CHUNK);
        if (kind == 0) patch_fat(t, buf, v->fat_sec + off, CHUNK);
        else           patch_dir(t, buf, off, CHUNK);
        crc = crc32_update(crc, buf, CHUNK);
        st = wr(dst + off, buf, CHUNK);
        if (st != FAT12_OK) return st;
    }
    *crc_new = ~crc;
    *crc_old = ~old;
    return FAT12_OK;
}

static fat12_status_t sector_crc(uint32_t addr, uint32_t *crc_out)
{
    uint8_t buf[CHUNK];
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t off = 0; off < FAT12_SECTOR; off += CHUNK) {
        fat12_status_t st = rd(addr + off, buf, CHUNK);
        if (st != FAT12_OK) return st;
        crc = crc32_update(crc, buf, CHUNK);
    }
    *crc_out = ~crc;
    return FAT12_OK;
}

/* The three targets in apply order: FAT2 first, then FAT1, then the
 * directory — if anything outside this code ever reads a half-applied state,
 * the copy hosts actually use (FAT1) and the entry that makes the file
 * visible are the last to change. FAT2 and FAT1 share one payload. */
static uint32_t tgt_addr(const uint32_t h[JNL_WORDS], uint32_t i)
{
    return i == 0u ? h[H_FAT2] : i == 1u ? h[H_FAT1] : h[H_DIR];
}
static uint32_t tgt_payload(uint32_t j, uint32_t i)
{
    return j + (i < 2u ? 1u : 2u) * FAT12_SECTOR;
}
static uint32_t tgt_new(const uint32_t h[JNL_WORDS], uint32_t i)
{
    return i < 2u ? h[H_FAT_NEW] : h[H_DIR_NEW];
}
static uint32_t tgt_old(const uint32_t h[JNL_WORDS], uint32_t i)
{
    return i < 2u ? h[H_FAT_OLD] : h[H_DIR_OLD];
}

/* Make `target` equal to `payload` (whose CRC is `crc`). Skips the erase when
 * the target already matches, so a replay after a cut mid-apply only redoes
 * the sectors that are not finished.
 *
 * The payload is checked against `crc` BEFORE the target is erased (review
 * 2026-10-02): checking only while streaming it would have erased stock's
 * root entries and then written whatever the payload had become — a
 * disturbed scratch sector, or a NOR bit error since staging — with the
 * header still committed. A payload that no longer matches leaves the target
 * untouched and the transaction stuck (FAT12_ERR_IO here, NOT_WRITABLE at
 * every later mount) until `screen journal discard CONFIRM`. */
static fat12_status_t apply_one(uint32_t target, uint32_t payload, uint32_t crc)
{
    uint8_t a[CHUNK];
    uint32_t have;
    fat12_status_t st = sector_crc(target, &have);
    if (st != FAT12_OK) return st;
    if (have == crc) {
        return FAT12_OK;      /* already applied (CRC-32 identity, 2^-32) */
    }
    st = sector_crc(payload, &have);
    if (st != FAT12_OK) return st;
    if (have != crc) return FAT12_ERR_IO;
    st = erase(target);
    if (st != FAT12_OK) return st;
    uint32_t c = 0xFFFFFFFFu;
    for (uint32_t off = 0; off < FAT12_SECTOR; off += CHUNK) {
        st = rd(payload + off, a, CHUNK);
        if (st != FAT12_OK) return st;
        c = crc32_update(c, a, CHUNK);
        st = wr(target + off, a, CHUNK);
        if (st != FAT12_OK) return st;
    }
    return (~c == crc) ? FAT12_OK : FAT12_ERR_IO;
}

static bool mark_is_set(uint32_t w) { return w != 0xFFFFFFFFu; }

/* Program mark `i` (0..2 begin target i, JNL_DONE done) unless it is already
 * set. A torn program of a mark clears some bits, which reads as set. */
static fat12_status_t set_mark(uint32_t j, uint32_t i)
{
    uint8_t b[4];
    fat12_status_t st = rd(j + JNL_MARK_OFF + 4u * i, b, 4);
    if (st != FAT12_OK) return st;
    if (mark_is_set(rd32(b))) return FAT12_OK;
    memset(b, 0, sizeof b);
    return wr(j + JNL_MARK_OFF + 4u * i, b, 4);
}

/* Apply a committed transaction: BEGIN mark, then target, for each target in
 * order; DONE once all three are verified. Both payloads are checked before
 * the first target is touched, so a payload that changed after the header
 * was programmed leaves every target as it was. */
static fat12_status_t apply_journal(const fat12_vol_t *v, const uint32_t h[JNL_WORDS])
{
    uint32_t j = v->cfg.journal, c;
    fat12_status_t st;
    for (uint32_t i = 1u; i <= 2u; i++) {
        st = sector_crc(tgt_payload(j, i), &c);
        if (st != FAT12_OK) return st;
        if (c != tgt_new(h, i)) return FAT12_ERR_IO;
    }
    for (uint32_t i = 0; i < 3u; i++) {
        st = set_mark(j, i);
        if (st != FAT12_OK) return st;
        st = apply_one(tgt_addr(h, i), tgt_payload(j, i), tgt_new(h, i));
        if (st != FAT12_OK) return st;
        yield(v);
    }
    return set_mark(j, JNL_DONE);
}

static bool dir_target_ok(const fat12_vol_t *v, uint32_t a)
{
    return a >= v->root_addr && a < v->data_addr && ((a - v->root_addr) % FAT12_SECTOR) == 0u;
}

/* CRC of every metadata sector a transaction on `dir_target` depends on but
 * does not rewrite: both FAT copies and the whole root directory, minus FAT1
 * sector fat_sec, FAT2 sector fat_sec and the dir target. Stock's and a PC's
 * allocations and frees land here (stock allocates from cluster 2 upwards,
 * FAT sector 0), so a change means somebody else wrote the volume. */
static fat12_status_t others_crc(const fat12_vol_t *v, uint32_t dir_target, uint32_t *out)
{
    uint8_t buf[CHUNK];
    uint32_t crc = 0xFFFFFFFFu;
    for (uint32_t a = v->fat_addr[0]; a < v->data_addr; a += FAT12_SECTOR) {
        if (a == v->fat_addr[0] + v->fat_sec || a == v->fat_addr[1] + v->fat_sec ||
            a == dir_target) {
            continue;
        }
        for (uint32_t off = 0; off < FAT12_SECTOR; off += CHUNK) {
            fat12_status_t st = rd(a + off, buf, CHUNK);
            if (st != FAT12_OK) return st;
            crc = crc32_update(crc, buf, CHUNK);
        }
    }
    *out = ~crc;
    return FAT12_OK;
}

/* Header + marks as they sit on flash. */
typedef struct {
    uint32_t h[JNL_WORDS];
    uint32_t mark[FAT12_JNL_MARKS];
    bool     blank;       /* header and marks all 0xFF */
    bool     committed;   /* magic, version and header CRC all good */
} jnl_t;

static fat12_status_t jnl_read(uint32_t j, jnl_t *s)
{
    uint8_t raw[JNL_WORDS * 4u];
    uint8_t mk[FAT12_JNL_MARKS * 4u];
    fat12_status_t st = rd(j, raw, sizeof raw);
    if (st == FAT12_OK) st = rd(j + JNL_MARK_OFF, mk, sizeof mk);
    if (st != FAT12_OK) return st;
    s->blank = true;
    for (uint32_t i = 0; i < sizeof raw; i++) if (raw[i] != 0xFFu) s->blank = false;
    for (uint32_t i = 0; i < sizeof mk; i++)  if (mk[i] != 0xFFu)  s->blank = false;
    for (uint32_t i = 0; i < JNL_WORDS; i++) s->h[i] = rd32(raw + 4u * i);
    for (uint32_t i = 0; i < FAT12_JNL_MARKS; i++) s->mark[i] = rd32(mk + 4u * i);
    s->committed = s->h[H_MAGIC] == JNL_MAGIC && s->h[H_VERSION] == JNL_VERSION &&
                   ~crc32_update(0xFFFFFFFFu, raw, 4u * H_CRC) == s->h[H_CRC];
    return FAT12_OK;
}

/* Called by mount. A valid header means a committed transaction that may not
 * have been applied: finish it — unless the evidence says somebody else has
 * written the volume since (fat12.h, rule 5). Anything else in the header
 * sector is a transaction that never committed: discard it. */
static fat12_status_t journal_recover(const fat12_vol_t *v)
{
    jnl_t s;
    uint32_t j = v->cfg.journal, c;
    fat12_status_t st = jnl_read(j, &s);
    if (st != FAT12_OK) return st;
    if (s.blank) return FAT12_OK;
    if (v->cfg.no_recover) return FAT12_ERR_PENDING;

    if (s.committed && mark_is_set(s.mark[JNL_DONE])) {
        return erase(j);      /* applied and verified: only the retire was cut */
    }
    if (s.committed) {
        /* A committed header must name exactly the sectors this volume's
         * geometry says, and its payloads must still carry their CRCs. If not,
         * refuse rather than guess: the evidence stays where it is. */
        if (s.h[H_FAT1] != v->fat_addr[0] + v->fat_sec ||
            s.h[H_FAT2] != v->fat_addr[1] + v->fat_sec ||
            !dir_target_ok(v, s.h[H_DIR])) {
            return FAT12_ERR_NOT_WRITABLE;
        }
        for (uint32_t i = 1u; i <= 2u; i++) {
            if (sector_crc(tgt_payload(j, i), &c) != FAT12_OK) return FAT12_ERR_IO;
            if (c != tgt_new(s.h, i)) return FAT12_ERR_NOT_WRITABLE;
        }
        /* Nobody else wrote the metadata around the targets... */
        if (others_crc(v, s.h[H_DIR], &c) != FAT12_OK) return FAT12_ERR_IO;
        if (c != s.h[H_OTHERS]) return FAT12_ERR_NOT_WRITABLE;
        /* ...nor the targets themselves: the last BEGUN target may be torn
         * (anything goes); every target before it must be the new image,
         * every target after it still the old one. */
        int torn = -1;
        for (uint32_t i = 0; i < 3u; i++) {
            if (mark_is_set(s.mark[i])) torn = (int)i;
        }
        for (uint32_t i = 0; i < 3u; i++) {
            if ((int)i == torn) continue;
            if (sector_crc(tgt_addr(s.h, i), &c) != FAT12_OK) return FAT12_ERR_IO;
            if (c != (((int)i < torn) ? tgt_new(s.h, i) : tgt_old(s.h, i))) {
                return FAT12_ERR_NOT_WRITABLE;
            }
        }
        st = apply_journal(v, s.h);
        if (st != FAT12_OK) return st;
    }
    /* Retire (or discard a torn, never-committed header). */
    return erase(j);
}

/* The one way metadata changes. */
static fat12_status_t commit(const fat12_vol_t *v, const txn_t *t)
{
    uint32_t j = v->cfg.journal;
    uint32_t h[JNL_WORDS];
    fat12_status_t st;

    if (!dir_target_ok(v, t->dir_target)) return FAT12_ERR_BAD_ARG;

    /* The header sector is blank after every mount (journal_recover retires
     * it); make sure, because programming a header over stale bytes would
     * either fail or commit garbage. */
    st = erase(j);
    if (st != FAT12_OK) return st;

    st = stage(v, t, 0, v->fat_addr[0] + v->fat_sec, j + FAT12_SECTOR,
               &h[H_FAT_NEW], &h[H_FAT_OLD]);
    if (st != FAT12_OK) return st;
    yield(v);
    st = stage(v, t, 1, t->dir_target, j + 2u * FAT12_SECTOR, &h[H_DIR_NEW], &h[H_DIR_OLD]);
    if (st != FAT12_OK) return st;
    yield(v);
    st = others_crc(v, t->dir_target, &h[H_OTHERS]);
    if (st != FAT12_OK) return st;

    uint8_t raw[JNL_WORDS * 4u];
    h[H_MAGIC]   = JNL_MAGIC;
    h[H_VERSION] = JNL_VERSION;
    h[H_FAT1]    = v->fat_addr[0] + v->fat_sec;
    h[H_FAT2]    = v->fat_addr[1] + v->fat_sec;
    h[H_DIR]     = t->dir_target;
    for (uint32_t i = 0; i < H_CRC; i++) wr32(raw + 4u * i, h[i]);
    h[H_CRC] = ~crc32_update(0xFFFFFFFFu, raw, 4u * H_CRC);
    wr32(raw + 4u * H_CRC, h[H_CRC]);

    /* COMMIT POINT. Before this program the volume is unchanged; after it,
     * journal_recover() will finish the transaction whatever happens next. */
    st = wr(j, raw, sizeof raw);
    if (st != FAT12_OK) return st;

    st = apply_journal(v, h);
    if (st != FAT12_OK) return st;
    return erase(j);   /* retire */
}

/* ═══════════════════════════════════════════════════════════════════
 * Journal inspection (`screen journal`)
 * ═══════════════════════════════════════════════════════════════════ */

static fat12_status_t parse_volume(fat12_vol_t *v, const fat12_cfg_t *cfg);
static fat12_status_t journal_foreign(const fat12_vol_t *v, bool *owned);

static bool journal_cfg_ok(const fat12_cfg_t *cfg)
{
    return cfg != NULL && (cfg->journal % FAT12_SECTOR) == 0u &&
           cfg->journal <= FLASH_REGION_CHIP_SIZE - FAT12_JOURNAL_SECTORS * FAT12_SECTOR;
}

fat12_status_t fat12_journal_read(const fat12_cfg_t *cfg, fat12_journal_info_t *out)
{
    jnl_t s;
    if (out == NULL || !journal_cfg_ok(cfg)) return FAT12_ERR_BAD_ARG;
    if (!flash_regions_ready()) return FAT12_ERR_NOT_WRITABLE;
    fat12_status_t st = jnl_read(cfg->journal, &s);
    if (st != FAT12_OK) return st;
    memcpy(out->hdr, s.h, sizeof out->hdr);
    memcpy(out->mark, s.mark, sizeof out->mark);
    out->state = s.blank ? FAT12_JNL_BLANK
               : !s.committed ? FAT12_JNL_UNCOMMITTED
               : mark_is_set(s.mark[JNL_DONE]) ? FAT12_JNL_DONE
               : FAT12_JNL_COMMITTED;
    if (out->state != FAT12_JNL_BLANK) {
        /* Bytes there may be a file's, not a transaction's (a PC wrote one
         * into those clusters through stock's USB drive). Say so: "discarded
         * by the next mount" would be false — the mount refuses. */
        fat12_vol_t v;
        bool owned = false;
        if (parse_volume(&v, cfg) == FAT12_OK && journal_foreign(&v, &owned) == FAT12_OK && owned) {
            out->state = FAT12_JNL_FOREIGN;
        }
    }
    return FAT12_OK;
}

fat12_status_t fat12_journal_discard(const fat12_cfg_t *cfg)
{
    fat12_vol_t v;
    bool owned;
    if (!journal_cfg_ok(cfg)) return FAT12_ERR_BAD_ARG;
    /* The same checks a mount makes before its recovery may erase the
     * header sector: a volume we understand, a region table that agrees, and
     * journal clusters no file owns. Refuse rather than erase a PC's file. */
    fat12_status_t st = parse_volume(&v, cfg);
    if (st != FAT12_OK) return st;
    st = journal_foreign(&v, &owned);
    if (st != FAT12_OK) return st;
    if (owned) return FAT12_ERR_NOT_WRITABLE;   /* a file's clusters: not ours to erase */
    return erase(cfg->journal);
}

/* ═══════════════════════════════════════════════════════════════════
 * Mount
 * ═══════════════════════════════════════════════════════════════════ */

/* Everything a mount checks before it may touch the journal: geometry,
 * window, journal placement, and the region layer's consent. Reads only. */
static fat12_status_t parse_volume(fat12_vol_t *v, const fat12_cfg_t *cfg)
{
    uint8_t bs[36];
    uint8_t sig[2];

    memset(v, 0, sizeof *v);
    v->cfg = *cfg;

    if (!flash_regions_ready()) return FAT12_ERR_NOT_WRITABLE;
    if (rd(cfg->vol_base, bs, sizeof bs) != FAT12_OK ||
        rd(cfg->vol_base + 510u, sig, 2) != FAT12_OK) {
        return FAT12_ERR_NOT_WRITABLE;
    }

    /* ── Boot sector: only the geometry this code was written for ── */
    uint16_t bps    = rd16(bs + 11);
    uint8_t  spc    = bs[13];
    uint16_t rsvd   = rd16(bs + 14);
    uint8_t  nfats  = bs[16];
    uint16_t rootn  = rd16(bs + 17);
    uint32_t tot    = rd16(bs + 19);
    uint8_t  media  = bs[21];
    uint16_t fatsz  = rd16(bs + 22);
    if (tot == 0u) tot = rd32(bs + 32);

    if ((bs[0] != 0xEBu && bs[0] != 0xE9u) || sig[0] != 0x55u || sig[1] != 0xAAu ||
        bps != FAT12_SECTOR || spc != 1u || rsvd == 0u || nfats != 2u ||
        rootn == 0u || (rootn % (FAT12_SECTOR / FAT12_DIRENT_SIZE)) != 0u ||
        fatsz == 0u || media < 0xF0u || tot == 0u) {
        return FAT12_ERR_NOT_WRITABLE;
    }
    uint32_t root_secs = (uint32_t)rootn * FAT12_DIRENT_SIZE / FAT12_SECTOR;
    uint32_t meta_secs = rsvd + 2u * fatsz + root_secs;
    if (tot <= meta_secs) return FAT12_ERR_NOT_WRITABLE;
    uint32_t clusters = tot - meta_secs;
    if (clusters >= FAT12_MAX_CLUSTERS + 1u) return FAT12_ERR_NOT_WRITABLE;   /* FAT16+ */

    v->fat_addr[0]  = cfg->vol_base + rsvd * FAT12_SECTOR;
    v->fat_addr[1]  = v->fat_addr[0] + (uint32_t)fatsz * FAT12_SECTOR;
    v->fat_bytes    = (uint32_t)fatsz * FAT12_SECTOR;
    v->root_addr    = v->fat_addr[1] + (uint32_t)fatsz * FAT12_SECTOR;
    v->data_addr    = v->root_addr + root_secs * FAT12_SECTOR;
    v->root_entries = rootn;
    v->max_cluster  = (uint16_t)(clusters + 1u);
    v->media        = media;
    if (tot > (FLASH_REGION_CHIP_SIZE - cfg->vol_base) / FAT12_SECTOR) return FAT12_ERR_NOT_WRITABLE;
    v->vol_end      = cfg->vol_base + tot * FAT12_SECTOR;
    if (fat_byte(v->max_cluster) + 2u > v->fat_bytes) return FAT12_ERR_NOT_WRITABLE;

    /* ── Window: sector-aligned, inside the data area, and every window
     *    cluster's FAT entry inside ONE FAT sector (so a transaction rewrites
     *    exactly one sector per FAT copy) ── */
    if ((cfg->win_lo % FAT12_SECTOR) || (cfg->win_hi % FAT12_SECTOR) ||
        cfg->win_lo < v->data_addr || cfg->win_hi > v->vol_end || cfg->win_lo >= cfg->win_hi) {
        return FAT12_ERR_NOT_WRITABLE;
    }
    v->win_first = (uint16_t)((cfg->win_lo - v->data_addr) / FAT12_SECTOR + 2u);
    v->win_last  = (uint16_t)((cfg->win_hi - v->data_addr) / FAT12_SECTOR + 1u);
    uint32_t first_sec = fat_byte(v->win_first) / FAT12_SECTOR;
    uint32_t last_sec  = (fat_byte(v->win_last) + 1u) / FAT12_SECTOR;
    if (first_sec != last_sec) return FAT12_ERR_NOT_WRITABLE;
    v->fat_sec = first_sec * FAT12_SECTOR;

    /* ── Journal: sector-aligned, clear of the window and the metadata ── */
    uint32_t jend = cfg->journal + FAT12_JOURNAL_SECTORS * FAT12_SECTOR;
    if ((cfg->journal % FAT12_SECTOR) || jend > FLASH_REGION_CHIP_SIZE || jend < cfg->journal ||
        (cfg->journal < cfg->win_hi && cfg->win_lo < jend) ||
        (cfg->journal < v->data_addr && cfg->vol_base < jend)) {
        return FAT12_ERR_NOT_WRITABLE;
    }

    /* ── The region layer must agree, before anything is written ── */
    if (!writable(v->fat_addr[0] + v->fat_sec, FAT12_SECTOR) ||
        !writable(v->fat_addr[1] + v->fat_sec, FAT12_SECTOR) ||
        !writable(cfg->journal, FAT12_JOURNAL_SECTORS * FAT12_SECTOR) ||
        !writable(cfg->win_lo, cfg->win_hi - cfg->win_lo)) {
        return FAT12_ERR_NOT_WRITABLE;
    }

    return FAT12_OK;
}

/* If the journal lives inside the volume, nobody else may own it. Checked
 * BEFORE anything erases the header sector (recovery, `screen journal
 * discard`): if a PC had put a file there, that erase would destroy it. A PC
 * allocates in both FAT copies; our own transactions never allocate journal
 * clusters, and a cut leaves at most ONE copy's sector torn (they are applied
 * one after the other), so "allocated in both" is the test. Found by the
 * power-cut sweep: a cut mid-erase of FAT1's sector reads as every cluster
 * allocated in FAT1 alone. */
static fat12_status_t journal_foreign(const fat12_vol_t *v, bool *owned)
{
    uint32_t jend = v->cfg.journal + FAT12_JOURNAL_SECTORS * FAT12_SECTOR;
    *owned = false;
    for (uint32_t a = v->cfg.journal; a < jend; a += FAT12_SECTOR) {
        if (a >= v->data_addr && a < v->vol_end) {
            uint16_t c = (uint16_t)((a - v->data_addr) / FAT12_SECTOR + 2u), v0, v1;
            if (fat_get(v, 0, c, &v0) != FAT12_OK || fat_get(v, 1, c, &v1) != FAT12_OK) {
                return FAT12_ERR_IO;
            }
            if (v0 != 0u && v1 != 0u) *owned = true;
        }
    }
    return FAT12_OK;
}

fat12_status_t fat12_mount(fat12_vol_t *v, const fat12_cfg_t *cfg)
{
    if (v == NULL || cfg == NULL) return FAT12_ERR_BAD_ARG;
    fat12_status_t st = parse_volume(v, cfg);
    if (st != FAT12_OK) return st;

    bool owned;
    st = journal_foreign(v, &owned);
    if (st != FAT12_OK) return st;
    if (owned) return FAT12_ERR_NOT_WRITABLE;

    /* ── Finish (or discard) an interrupted transaction ── */
    st = journal_recover(v);
    if (st == FAT12_ERR_IO || st == FAT12_ERR_PENDING) return st;
    if (st != FAT12_OK) return FAT12_ERR_NOT_WRITABLE;

    /* ── The two FAT copies must agree byte for byte ── */
    for (uint32_t off = 0; off < v->fat_bytes; off += 32u) {
        uint8_t a[32], b[32];
        if (rd(v->fat_addr[0] + off, a, 32) != FAT12_OK ||
            rd(v->fat_addr[1] + off, b, 32) != FAT12_OK) {
            return FAT12_ERR_IO;
        }
        if (memcmp(a, b, 32) != 0) return FAT12_ERR_NOT_WRITABLE;
        if (off == 0u && (a[0] != v->media || a[1] != 0xFFu || a[2] != 0xFFu)) {
            return FAT12_ERR_NOT_WRITABLE;
        }
    }

    return FAT12_OK;
}

/* ═══════════════════════════════════════════════════════════════════
 * Directory
 * ═══════════════════════════════════════════════════════════════════ */

static bool live_entry(const uint8_t *e)
{
    return e[0] != 0x00u && e[0] != 0xE5u && e[11] != 0x0Fu && (e[11] & 0x08u) == 0u;
}

/* Walk the root. If `free_slot` is non-NULL it receives the first reusable
 * slot (deleted or end-of-directory), or 0xFFFF if the root is full. */
static fat12_status_t walk_root(const fat12_vol_t *v, fat12_dir_fn fn, void *ctx,
                                uint16_t *free_slot)
{
    uint8_t buf[CHUNK];
    const uint32_t per = CHUNK / FAT12_DIRENT_SIZE;
    if (free_slot) *free_slot = 0xFFFFu;

    for (uint32_t slot = 0; slot < v->root_entries; slot += per) {
        fat12_status_t st = rd(v->root_addr + slot * FAT12_DIRENT_SIZE, buf, CHUNK);
        if (st != FAT12_OK) return st;
        for (uint32_t k = 0; k < per; k++) {
            const uint8_t *e = buf + k * FAT12_DIRENT_SIZE;
            if (e[0] == 0x00u) {            /* end of directory */
                if (free_slot && *free_slot == 0xFFFFu) *free_slot = (uint16_t)(slot + k);
                return FAT12_OK;
            }
            if (e[0] == 0xE5u) {
                if (free_slot && *free_slot == 0xFFFFu) *free_slot = (uint16_t)(slot + k);
                continue;
            }
            if (!live_entry(e) || fn == NULL) continue;
            fat12_dirent_t d;
            memcpy(d.name, e, 11);
            d.attr = e[11];
            d.first_cluster = rd16(e + 26);
            d.size = rd32(e + 28);
            d.slot = (uint16_t)(slot + k);
            if (!fn(ctx, &d)) return FAT12_OK;
        }
    }
    return FAT12_OK;
}

fat12_status_t fat12_scan_root(const fat12_vol_t *v, fat12_dir_fn fn, void *ctx)
{
    if (v == NULL || fn == NULL) return FAT12_ERR_BAD_ARG;
    return walk_root(v, fn, ctx, NULL);
}

typedef struct {
    const uint8_t *name;
    fat12_dirent_t hit;
    bool found;
} find_ctx_t;

static bool find_cb(void *ctx, const fat12_dirent_t *e)
{
    find_ctx_t *f = (find_ctx_t *)ctx;
    if (memcmp(e->name, f->name, 11) == 0 && (e->attr & 0x10u) == 0u) {
        f->hit = *e;
        f->found = true;
        return false;
    }
    return true;
}

/* ═══════════════════════════════════════════════════════════════════
 * Clusters
 * ═══════════════════════════════════════════════════════════════════ */

fat12_status_t fat12_next(const fat12_vol_t *v, uint16_t cluster, uint16_t *next)
{
    if (v == NULL || next == NULL || cluster < 2u || cluster > v->max_cluster) {
        return FAT12_ERR_BAD_ARG;
    }
    return fat_get(v, 0, cluster, next);
}

fat12_status_t fat12_free_clusters(const fat12_vol_t *v, uint32_t *count)
{
    if (v == NULL || count == NULL) return FAT12_ERR_BAD_ARG;
    *count = 0;
    for (uint16_t c = v->win_first; c <= v->win_last; c++) {
        uint16_t val;
        fat12_status_t st = fat_get(v, 0, c, &val);
        if (st != FAT12_OK) return st;
        if (val == 0u) (*count)++;
    }
    return FAT12_OK;
}

/* ═══════════════════════════════════════════════════════════════════
 * Create / delete
 * ═══════════════════════════════════════════════════════════════════ */

/* No RTC on this instrument (stock has none either: its own directories in
 * "2:" are stamped 2020-01-01 00:00). Use the same fixed stamp. */
#define FAT_DATE_2020_01_01  (uint16_t)(((2020u - 1980u) << 9) | (1u << 5) | 1u)

fat12_status_t fat12_create(const fat12_vol_t *v, const uint8_t name[11], uint32_t size,
                            fat12_src_fn src, void *ctx, fat12_dirent_t *out)
{
    if (v == NULL || name == NULL || src == NULL || size == 0u ||
        size > FAT12_MAX_CHAIN * FAT12_SECTOR) {
        return FAT12_ERR_BAD_ARG;
    }

    /* 1. Name must be new; find the slot. */
    find_ctx_t f = { .name = name, .found = false };
    uint16_t slot;
    fat12_status_t st = walk_root(v, find_cb, &f, &slot);
    if (st != FAT12_OK) return st;
    if (f.found) return FAT12_ERR_EXISTS;
    if (slot == 0xFFFFu) return FAT12_ERR_NO_SPACE;

    txn_t t;
    memset(&t, 0, sizeof t);
    uint32_t dir_byte = (uint32_t)slot * FAT12_DIRENT_SIZE;
    t.dir_target = v->root_addr + (dir_byte / FAT12_SECTOR) * FAT12_SECTOR;
    t.dir_off    = dir_byte % FAT12_SECTOR;
    /* The writable part of the directory is full even if later sectors are
     * not: those sectors are stock's, and the region layer says so. */
    if (!writable(t.dir_target, FAT12_SECTOR)) return FAT12_ERR_NO_SPACE;

    /* 2. Allocate inside the window, first fit. */
    uint8_t need = (uint8_t)((size + FAT12_SECTOR - 1u) / FAT12_SECTOR);
    for (uint16_t c = v->win_first; c <= v->win_last && t.count < need; c++) {
        uint16_t val;
        st = fat_get(v, 0, c, &val);
        if (st != FAT12_OK) return st;
        if (val == 0u) t.cluster[t.count++] = c;
    }
    if (t.count < need) return FAT12_ERR_NO_SPACE;

    /* 3. Data first. Until the commit these clusters are free in both FATs,
     *    so a cut here leaves nothing behind but erased-and-rewritten free
     *    space. Every write is verified by the region layer. */
    uint32_t off = 0;
    for (uint8_t i = 0; i < need; i++) {
        uint32_t base = fat12_cluster_addr(v, t.cluster[i]);
        st = erase(base);
        if (st != FAT12_OK) return st;
        uint32_t end = off + FAT12_SECTOR;
        if (end > size) end = size;
        while (off < end) {
            uint32_t avail = 0;
            const uint8_t *p = src(ctx, off, &avail);
            if (p == NULL || avail == 0u) return FAT12_ERR_BAD_ARG;
            uint32_t n = end - off;
            if (n > avail) n = avail;
            st = wr(base + (off % FAT12_SECTOR), p, n);
            if (st != FAT12_OK) return st;
            off += n;
        }
        yield(v);
    }

    /* 4. Directory entry. */
    memcpy(t.dirent, name, 11);
    t.dirent[11] = FAT12_ATTR_ARCHIVE;
    wr16(t.dirent + 16, FAT_DATE_2020_01_01);   /* created  */
    wr16(t.dirent + 18, FAT_DATE_2020_01_01);   /* accessed */
    wr16(t.dirent + 24, FAT_DATE_2020_01_01);   /* written  */
    wr16(t.dirent + 26, t.cluster[0]);
    wr32(t.dirent + 28, size);

    /* 5. Metadata, atomically. */
    st = commit(v, &t);
    if (st != FAT12_OK) return st;

    if (out) {
        memcpy(out->name, name, 11);
        out->attr = FAT12_ATTR_ARCHIVE;
        out->first_cluster = t.cluster[0];
        out->size = size;
        out->slot = slot;
    }
    return FAT12_OK;
}

fat12_status_t fat12_delete(const fat12_vol_t *v, const uint8_t name[11])
{
    if (v == NULL || name == NULL) return FAT12_ERR_BAD_ARG;

    find_ctx_t f = { .name = name, .found = false };
    fat12_status_t st = walk_root(v, find_cb, &f, NULL);
    if (st != FAT12_OK) return st;
    if (!f.found) return FAT12_ERR_NOT_FOUND;

    txn_t t;
    memset(&t, 0, sizeof t);
    t.release = true;
    uint32_t dir_byte = (uint32_t)f.hit.slot * FAT12_DIRENT_SIZE;
    t.dir_target = v->root_addr + (dir_byte / FAT12_SECTOR) * FAT12_SECTOR;
    t.dir_off    = dir_byte % FAT12_SECTOR;
    if (!writable(t.dir_target, FAT12_SECTOR)) return FAT12_ERR_NOT_WRITABLE;

    /* Follow the chain; every cluster must be one this code could have
     * allocated, and the chain must end where a FAT12 chain ends. */
    uint16_t c = f.hit.first_cluster;
    while (c != 0u) {
        if (!in_window(v, c) || t.count >= FAT12_MAX_CHAIN) return FAT12_ERR_NOT_WRITABLE;
        for (uint8_t i = 0; i < t.count; i++) {
            if (t.cluster[i] == c) return FAT12_ERR_NOT_WRITABLE;   /* loop */
        }
        uint16_t nx;
        st = fat_get(v, 0, c, &nx);
        if (st != FAT12_OK) return st;
        t.cluster[t.count++] = c;
        if (nx >= 0xFF8u) break;
        if (nx < 2u || nx > v->max_cluster) return FAT12_ERR_NOT_WRITABLE;
        c = nx;
    }

    /* Re-read the entry bytes so the deleted slot keeps everything but its
     * first byte, exactly as any FAT implementation leaves it. */
    st = rd(t.dir_target + t.dir_off, t.dirent, FAT12_DIRENT_SIZE);
    if (st != FAT12_OK) return st;
    t.dirent[0] = 0xE5u;

    return commit(v, &t);
}
