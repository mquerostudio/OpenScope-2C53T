/*
 * screenshot_store.c — SAVE / `screen save`: the LCD shadow as SCRNnnnn.BMP
 * in FAT volume "2:". See screenshot_store.h (what and where) and fat12.h
 * (how the volume is written safely).
 */

#include "screenshot_store.h"
#include "flash_regions.h"

#include <string.h>

/* ═══════════════════════════════════════════════════════════════════
 * BMP
 * ═══════════════════════════════════════════════════════════════════ */

#define LE16(v) (uint8_t)(v), (uint8_t)((v) >> 8)
#define LE32(v) (uint8_t)(v), (uint8_t)((v) >> 8), (uint8_t)((v) >> 16), (uint8_t)((v) >> 24)

/* Everything before the palette is constant: rodata, not RAM. */
static const uint8_t bmp_fixed[54] = {
    /* BITMAPFILEHEADER */
    'B', 'M', LE32(SCREENSHOT_BMP_SIZE), LE16(0u), LE16(0u),
    LE32(SCREENSHOT_BMP_HEADER),                         /* pixel data offset  */
    /* BITMAPINFOHEADER */
    LE32(40u), LE32(SCREENSHOT_W),
    LE32(SCREENSHOT_H),                                  /* positive: bottom-up */
    LE16(1u),                                            /* planes             */
    LE16(4u),                                            /* bits per pixel     */
    LE32(0u),                                            /* BI_RGB             */
    LE32(SCREENSHOT_ROW_BYTES * SCREENSHOT_H),
    LE32(2835u), LE32(2835u),                            /* 72 dpi             */
    LE32(16u), LE32(16u),                                /* colours used/important */
};

/* Byte i of the header. Palette entries are B, G, R, 0, with the 5/6-bit to
 * 8-bit expansion the host decoders use (x*255//31, x*255//63), so a BMP and
 * a `screen dumpbin` of the same frame decode to the same RGB. */
static uint8_t bmp_header_byte(uint32_t i, const uint16_t pal565[16])
{
    if (i < sizeof bmp_fixed) return bmp_fixed[i];
    uint16_t c = pal565[(i - sizeof bmp_fixed) / 4u];
    switch ((i - sizeof bmp_fixed) % 4u) {
    case 0:  return (uint8_t)(((c & 0x1Fu) * 255u) / 31u);
    case 1:  return (uint8_t)((((c >> 5) & 0x3Fu) * 255u) / 63u);
    case 2:  return (uint8_t)((((c >> 11) & 0x1Fu) * 255u) / 31u);
    default: return 0u;
    }
}

void screenshot_bmp4_header(uint8_t out[SCREENSHOT_BMP_HEADER], const uint16_t pal565[16])
{
    for (uint32_t i = 0; i < SCREENSHOT_BMP_HEADER; i++) out[i] = bmp_header_byte(i, pal565);
}

/* fat12_create() content source: the header in 16-byte slices (so no 118 B
 * buffer sits on the stack under the flash chain), then the shadow's rows
 * from the bottom up (BMP row order), each row passed by pointer — 4 bpp with
 * the left pixel in the high nibble is already the BMP layout, and 160 B rows
 * need no padding. No pixel is copied. */
typedef struct {
    const uint16_t *pal;
    const uint8_t  *shadow;
    uint8_t         tmp[16];
} bmp_src_t;

static const uint8_t *bmp_src(void *ctx, uint32_t off, uint32_t *avail)
{
    bmp_src_t *s = (bmp_src_t *)ctx;
    if (off < SCREENSHOT_BMP_HEADER) {
        uint32_t n = SCREENSHOT_BMP_HEADER - off;
        if (n > sizeof s->tmp) n = sizeof s->tmp;
        for (uint32_t i = 0; i < n; i++) s->tmp[i] = bmp_header_byte(off + i, s->pal);
        *avail = n;
        return s->tmp;
    }
    uint32_t p = off - SCREENSHOT_BMP_HEADER;
    uint32_t row = p / SCREENSHOT_ROW_BYTES;
    uint32_t col = p % SCREENSHOT_ROW_BYTES;
    if (row >= SCREENSHOT_H) {
        *avail = 0;
        return NULL;
    }
    *avail = SCREENSHOT_ROW_BYTES - col;
    return s->shadow + (SCREENSHOT_H - 1u - row) * SCREENSHOT_ROW_BYTES + col;
}

/* ═══════════════════════════════════════════════════════════════════
 * Names
 * ═══════════════════════════════════════════════════════════════════ */

uint16_t screenshot_name_number(const uint8_t n[11])
{
    if (memcmp(n, "SCRN", 4) != 0 || memcmp(n + 8, "BMP", 3) != 0) return 0;
    uint16_t v = 0;
    for (int i = 4; i < 8; i++) {
        if (n[i] < '0' || n[i] > '9') return 0;
        v = (uint16_t)(v * 10u + (uint16_t)(n[i] - '0'));
    }
    return v;
}

static void make_name83(uint16_t num, uint8_t n[11])
{
    memcpy(n, "SCRN0000BMP", 11);
    for (int i = 7; i >= 4; i--) {
        n[i] = (uint8_t)('0' + num % 10u);
        num /= 10u;
    }
}

static void name83_to_str(const uint8_t n[11], char out[13])
{
    memcpy(out, n, 8);
    out[8] = '.';
    memcpy(out + 9, n + 8, 3);
    out[12] = '\0';
}

/* "SCRN0007.BMP" (any case) or "7" -> 7; 0 if neither. */
static uint16_t parse_name(const char *s)
{
    if (s == NULL) return 0;
    uint8_t n[11];
    size_t len = strlen(s);
    bool digits = len > 0 && len <= 4;
    for (size_t i = 0; digits && i < len; i++) digits = (s[i] >= '0' && s[i] <= '9');
    if (digits) {
        uint16_t v = 0;
        for (size_t i = 0; i < len; i++) v = (uint16_t)(v * 10u + (uint16_t)(s[i] - '0'));
        return v;
    }
    if (len != 12 || s[8] != '.') return 0;
    for (size_t i = 0, j = 0; i < 12; i++) {
        if (i == 8) continue;
        char c = s[i];
        if (c >= 'a' && c <= 'z') c = (char)(c - 'a' + 'A');
        n[j++] = (uint8_t)c;
    }
    return screenshot_name_number(n);
}

/* ═══════════════════════════════════════════════════════════════════
 * Status
 * ═══════════════════════════════════════════════════════════════════ */

const char *screenshot_status_text(screenshot_status_t st)
{
    switch (st) {
    case SCREENSHOT_SAVED:            return "Saved";
    case SCREENSHOT_NO_SPACE:         return "No space";
    case SCREENSHOT_FAT_NOT_WRITABLE: return "FAT not writable";
    case SCREENSHOT_BUSY:             return "Busy";
    case SCREENSHOT_WRITE_FAILED:     return "Write failed";
    case SCREENSHOT_NOT_FOUND:        return "Not found";
    case SCREENSHOT_PENDING:          return "Interrupted save pending";
    }
    return "Write failed";
}

void screenshot_popup_text(const screenshot_result_t *r, char *buf, size_t n)
{
    if (buf == NULL || n == 0) return;
    const char *a = screenshot_status_text(r ? r->status : SCREENSHOT_WRITE_FAILED);
    const char *b = "";
    if (r && r->status == SCREENSHOT_SAVED) {
        if (r->name[0] == '\0') {
            a = "Write failed";            /* never "Saved" without a file */
        } else {
            b = r->name;
        }
    }
    size_t i = 0;
    for (; a[i] && i + 1 < n; i++) buf[i] = a[i];
    if (*b && i + 1 < n) buf[i++] = ' ';
    for (size_t k = 0; b[k] && i + 1 < n; k++) buf[i++] = b[k];
    buf[i] = '\0';
}

static screenshot_status_t from_fat(fat12_status_t st)
{
    switch (st) {
    case FAT12_OK:               return SCREENSHOT_SAVED;
    case FAT12_ERR_NO_SPACE:     return SCREENSHOT_NO_SPACE;
    case FAT12_ERR_NOT_WRITABLE: return SCREENSHOT_FAT_NOT_WRITABLE;
    case FAT12_ERR_NOT_FOUND:    return SCREENSHOT_NOT_FOUND;
    case FAT12_ERR_PENDING:      return SCREENSHOT_PENDING;
    case FAT12_ERR_IO:
    case FAT12_ERR_EXISTS:
    case FAT12_ERR_BAD_ARG:      break;
    }
    return SCREENSHOT_WRITE_FAILED;
}

/* ═══════════════════════════════════════════════════════════════════
 * Store
 * ═══════════════════════════════════════════════════════════════════ */

void screenshot_store_cfg(fat12_cfg_t *cfg)
{
    const flash_region_t *uv = &flash_region_table[FLASH_REGION_USERVOL];
    const flash_region_t *sc = &flash_region_table[FLASH_REGION_SCRATCH];
    cfg->vol_base = uv->start;
    cfg->journal  = sc->start + sc->length - FAT12_JOURNAL_SECTORS * FAT12_SECTOR;
    cfg->win_lo   = sc->start;
    cfg->win_hi   = cfg->journal;
    cfg->yield    = NULL;
    cfg->no_recover = false;
}

bool screenshot_store_owns(uint32_t addr, uint32_t len)
{
    const flash_region_t *sc = &flash_region_table[FLASH_REGION_SCRATCH];
    uint32_t end = addr + len;
    if (len == 0u) return false;
    if (end < addr) return true;          /* wraps the address space: refuse */
    return addr < sc->start + sc->length && sc->start < end;
}

typedef struct {
    uint16_t max;
    uint16_t probe;      /* number being tested for use, 0 = none */
    bool     probe_used;
} number_ctx_t;

static bool number_cb(void *ctx, const fat12_dirent_t *e)
{
    number_ctx_t *c = (number_ctx_t *)ctx;
    uint16_t n = screenshot_name_number(e->name);
    if (n > c->max) c->max = n;
    if (c->probe != 0u && n == c->probe) {
        c->probe_used = true;
        return false;
    }
    return true;
}

/* One more than the highest SCRNnnnn.BMP; if SCRN9999.BMP exists, the lowest
 * unused number instead (each probe is a root walk; the root holds a few
 * dozen live entries at most, so this is cheap even in that corner). */
static fat12_status_t next_number(const fat12_vol_t *v, uint16_t *num)
{
    number_ctx_t c = { 0, 0, false };
    fat12_status_t st = fat12_scan_root(v, number_cb, &c);
    if (st != FAT12_OK) return st;
    if (c.max < 9999u) {
        *num = (uint16_t)(c.max + 1u);
        return FAT12_OK;
    }
    for (uint16_t n = 1; n <= 9999u; n++) {
        c.probe = n;
        c.probe_used = false;
        st = fat12_scan_root(v, number_cb, &c);
        if (st != FAT12_OK) return st;
        if (!c.probe_used) {
            *num = n;
            return FAT12_OK;
        }
    }
    return FAT12_ERR_NO_SPACE;
}

static void describe(const fat12_vol_t *v, const fat12_dirent_t *e, screenshot_result_t *r)
{
    r->number = screenshot_name_number(e->name);
    name83_to_str(e->name, r->name);
    r->size = e->size;
    r->first_cluster = e->first_cluster;
    r->addr = fat12_cluster_addr(v, e->first_cluster);
    r->contiguous = (r->addr != 0u);
    uint16_t c = e->first_cluster;
    for (uint32_t i = 0; r->contiguous && i < FAT12_MAX_CHAIN; i++) {
        uint16_t nx;
        if (fat12_next(v, c, &nx) != FAT12_OK) { r->contiguous = false; break; }
        if (nx >= 0xFF8u) break;
        if (nx != (uint16_t)(c + 1u)) r->contiguous = false;
        c = nx;
    }
}

screenshot_status_t screenshot_store_write(const fat12_cfg_t *cfg, const uint8_t *shadow,
                                           const uint16_t pal565[16], screenshot_result_t *out)
{
    fat12_vol_t v;
    bmp_src_t src;
    uint8_t name[11];
    uint16_t num = 0;
    fat12_dirent_t e;

    memset(out, 0, sizeof *out);
    out->status = SCREENSHOT_WRITE_FAILED;
    if (cfg == NULL || shadow == NULL || pal565 == NULL) return out->status;

    fat12_status_t st = fat12_mount(&v, cfg);
    if (st == FAT12_OK) st = next_number(&v, &num);
    if (st == FAT12_OK) {
        make_name83(num, name);
        src.pal = pal565;
        src.shadow = shadow;
        st = fat12_create(&v, name, SCREENSHOT_BMP_SIZE, bmp_src, &src, &e);
    }
    out->status = from_fat(st);
    if (st == FAT12_OK) {
        describe(&v, &e, out);
    }
    return out->status;
}

typedef struct {
    const fat12_vol_t  *v;
    screenshot_list_fn  fn;
    void               *ctx;
} list_ctx_t;

static bool list_cb(void *ctx, const fat12_dirent_t *e)
{
    list_ctx_t *l = (list_ctx_t *)ctx;
    if (screenshot_name_number(e->name) == 0u) return true;
    screenshot_result_t r;
    memset(&r, 0, sizeof r);
    r.status = SCREENSHOT_SAVED;
    describe(l->v, e, &r);
    l->fn(l->ctx, &r);
    return true;
}

screenshot_status_t screenshot_store_list(const fat12_cfg_t *cfg, screenshot_list_fn fn,
                                          void *ctx, uint32_t *free_files)
{
    fat12_vol_t v;
    fat12_cfg_t ro = *cfg;
    ro.no_recover = true;          /* a listing never writes */
    fat12_status_t st = fat12_mount(&v, &ro);
    if (st == FAT12_OK && fn != NULL) {
        list_ctx_t l = { &v, fn, ctx };
        st = fat12_scan_root(&v, list_cb, &l);
    }
    if (st == FAT12_OK && free_files != NULL) {
        uint32_t clusters = 0;
        st = fat12_free_clusters(&v, &clusters);
        const uint32_t per = (SCREENSHOT_BMP_SIZE + FAT12_SECTOR - 1u) / FAT12_SECTOR;
        *free_files = clusters / per;
    }
    return st == FAT12_OK ? SCREENSHOT_SAVED : from_fat(st);
}

screenshot_status_t screenshot_store_recover(const fat12_cfg_t *cfg)
{
    fat12_journal_info_t ji;
    fat12_status_t st = fat12_journal_read(cfg, &ji);
    if (st == FAT12_OK && ji.state != FAT12_JNL_BLANK) {
        fat12_vol_t v;
        fat12_cfg_t rw = *cfg;
        rw.no_recover = false;
        st = fat12_mount(&v, &rw);
    }
    return st == FAT12_OK ? SCREENSHOT_SAVED : from_fat(st);
}

/* ── state byte ── */

bool screenshot_gate_request(volatile uint8_t *g)
{
    if (*g & (SCREENSHOT_GATE_BUSY | SCREENSHOT_GATE_QUEUED)) return false;
    *g = (uint8_t)(*g | SCREENSHOT_GATE_QUEUED);
    return true;
}

void screenshot_gate_cancel(volatile uint8_t *g)
{
    *g = (uint8_t)(*g & ~SCREENSHOT_GATE_QUEUED);
}

bool screenshot_gate_begin(volatile uint8_t *g, volatile uint8_t *modal, bool freeze, bool consume)
{
    if (*g & SCREENSHOT_GATE_BUSY) return false;
    if (freeze && *modal != 0u) return false;      /* someone else is painting */
    uint8_t v = (uint8_t)(*g | SCREENSHOT_GATE_BUSY);
    if (consume) v = (uint8_t)(v & ~SCREENSHOT_GATE_QUEUED);
    *g = v;
    if (freeze) *modal = (uint8_t)(*modal + 1u);
    return true;
}

void screenshot_gate_end(volatile uint8_t *g, volatile uint8_t *modal, bool freeze)
{
    *g = (uint8_t)(*g & ~SCREENSHOT_GATE_BUSY);
    if (freeze && *modal != 0u) *modal = (uint8_t)(*modal - 1u);
}

screenshot_status_t screenshot_store_delete(const fat12_cfg_t *cfg, const char *name)
{
    uint16_t num = parse_name(name);
    if (num == 0u) return SCREENSHOT_NOT_FOUND;
    uint8_t n83[11];
    make_name83(num, n83);
    fat12_vol_t v;
    fat12_status_t st = fat12_mount(&v, cfg);
    if (st == FAT12_OK) st = fat12_delete(&v, n83);
    return st == FAT12_OK ? SCREENSHOT_SAVED : from_fat(st);
}

/* ═══════════════════════════════════════════════════════════════════
 * Device glue
 * ═══════════════════════════════════════════════════════════════════ */

#ifndef SCREENSHOT_STORE_HOST_TEST

#include "FreeRTOS.h"
#include "task.h"
#include "ui.h"
#include "lcd.h"
#include "watchdog.h"

_Static_assert(LCD_WIDTH == SCREENSHOT_W && LCD_HEIGHT == SCREENSHOT_H,
               "BMP geometry must match the LCD");
_Static_assert(LCD_SHADOW_STRIDE == SCREENSHOT_ROW_BYTES && LCD_SHADOW_HEIGHT == SCREENSHOT_H,
               "BMP rows are streamed straight from lcd_shadow");

static volatile uint8_t s_state;   /* SCREENSHOT_GATE_*: the only static this feature adds */

static bool begin(bool freeze, bool consume)
{
    bool ok;
    taskENTER_CRITICAL();
    ok = screenshot_gate_begin(&s_state, &ui_modal_active, freeze, consume);
    taskEXIT_CRITICAL();
    return ok;
}

static void end(bool freeze)
{
    taskENTER_CRITICAL();
    screenshot_gate_end(&s_state, &ui_modal_active, freeze);
    taskEXIT_CRITICAL();
}

bool screenshot_request(void)
{
    bool ok;
    taskENTER_CRITICAL();
    ok = screenshot_gate_request(&s_state);
    taskEXIT_CRITICAL();
    return ok;
}

void screenshot_request_cancel(void)
{
    taskENTER_CRITICAL();
    screenshot_gate_cancel(&s_state);
    taskEXIT_CRITICAL();
}

/* Between sector-sized steps: keep the calling task's watchdog slot fresh and
 * let lower-priority tasks run. A save is ~17 erases; at the W25Q's 400 ms
 * worst case per erase it would otherwise outlast HEALTH_DEADLINE_MS. */
static void save_yield(void)
{
    health_checkin_current();
    vTaskDelay(1);
}

static bool storage_ready(fat12_cfg_t *cfg)
{
    /* settings_store_init() binds the region layer at boot; the emulator build
     * deliberately leaves it unbound (no W25Q model), which lands here. */
    if (!flash_regions_ready()) return false;
    screenshot_store_cfg(cfg);
    cfg->yield = save_yield;
    return true;
}

static screenshot_status_t save(screenshot_result_t *out, bool consume)
{
    fat12_cfg_t cfg;
    memset(out, 0, sizeof *out);
    /* Freeze: holding a modal reference makes the display task draw nothing,
     * so the shadow cannot change under the writer (which streams it by
     * pointer and verifies every byte against it). Refused while another
     * modal owner paints — the POWER overlay draws from the input task. */
    if (!begin(true, consume)) {
        if (consume) screenshot_request_cancel();
        out->status = SCREENSHOT_BUSY;
        return out->status;
    }
    if (!storage_ready(&cfg)) {
        out->status = SCREENSHOT_FAT_NOT_WRITABLE;
    } else {
        /* A frame already in flight (shell caller) finishes first — the same
         * 120 ms the POWER overlay uses. */
        vTaskDelay(pdMS_TO_TICKS(120));
        (void)screenshot_store_write(&cfg, lcd_shadow_bits(), lcd_shadow_palette565(), out);
    }
    end(true);
    return out->status;
}

screenshot_status_t screenshot_save(screenshot_result_t *out)
{
    return save(out, false);
}

screenshot_status_t screenshot_save_request(screenshot_result_t *out)
{
    return save(out, true);
}

screenshot_status_t screenshot_list(screenshot_list_fn fn, void *ctx, uint32_t *free_files)
{
    fat12_cfg_t cfg;
    if (!begin(false, false)) return SCREENSHOT_BUSY;
    screenshot_status_t st = storage_ready(&cfg)
        ? screenshot_store_list(&cfg, fn, ctx, free_files)
        : SCREENSHOT_FAT_NOT_WRITABLE;
    end(false);
    return st;
}

screenshot_status_t screenshot_delete(const char *name)
{
    fat12_cfg_t cfg;
    if (!begin(false, false)) return SCREENSHOT_BUSY;
    screenshot_status_t st = storage_ready(&cfg)
        ? screenshot_store_delete(&cfg, name)
        : SCREENSHOT_FAT_NOT_WRITABLE;
    end(false);
    return st;
}

screenshot_status_t screenshot_journal_info(fat12_journal_info_t *out)
{
    fat12_cfg_t cfg;
    if (!begin(false, false)) return SCREENSHOT_BUSY;
    screenshot_status_t st = SCREENSHOT_FAT_NOT_WRITABLE;
    if (storage_ready(&cfg)) {
        fat12_status_t fs = fat12_journal_read(&cfg, out);
        st = (fs == FAT12_OK) ? SCREENSHOT_SAVED : from_fat(fs);
    }
    end(false);
    return st;
}

screenshot_status_t screenshot_journal_discard(void)
{
    fat12_cfg_t cfg;
    if (!begin(false, false)) return SCREENSHOT_BUSY;
    screenshot_status_t st = SCREENSHOT_FAT_NOT_WRITABLE;
    if (storage_ready(&cfg)) {
        fat12_status_t fs = fat12_journal_discard(&cfg);
        st = (fs == FAT12_OK) ? SCREENSHOT_SAVED : from_fat(fs);
    }
    end(false);
    return st;
}

void screenshot_boot_recover(void)
{
    fat12_cfg_t cfg;
    /* Wait, do not skip: a shell `screen ls` that got there first is
     * read-only and would leave a cut transaction where it is. */
    if (!screenshot_store_lock(SCREENSHOT_LOCK_TIMEOUT_MS)) return;
    if (storage_ready(&cfg)) {
        (void)screenshot_store_recover(&cfg);
    }
    screenshot_store_unlock();
}

bool screenshot_store_lock(uint32_t timeout_ms)
{
    TickType_t t0 = xTaskGetTickCount();
    for (;;) {
        bool ok;
        taskENTER_CRITICAL();
        ok = (s_state & SCREENSHOT_GATE_BUSY) == 0u;
        if (ok) s_state = (uint8_t)(s_state | SCREENSHOT_GATE_BUSY);
        taskEXIT_CRITICAL();
        if (ok) return true;
        if ((xTaskGetTickCount() - t0) >= pdMS_TO_TICKS(timeout_ms)) return false;
        health_checkin_current();
        vTaskDelay(pdMS_TO_TICKS(10));
    }
}

void screenshot_store_unlock(void)
{
    end(false);
}

#endif /* SCREENSHOT_STORE_HOST_TEST */
