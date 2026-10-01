#include "persistence.h"
#include "shared_mem.h"
#include <string.h>

/* Persistence buffer uses shared memory pool (64KB of 150KB available) */
static uint8_t *persist_buf = 0;
static persist_mode_t current_mode = PERSIST_OFF;

/*
 * THE POOL OWNER IS THE AUTHORITY, NOT persist_buf (2026-10-02 review).
 *
 * The pool has several tenants (shared_mem.h): the FFT claims it on entering a
 * spectrum view, persistence for the time-view overlay and the X-Y phosphor,
 * the meter's waveform panel when it is free. A claim zeroes the pool and
 * takes it over WITHOUT telling the previous tenant, so persist_buf can still
 * point at a pool someone else now owns — and after persist_deinit() it is 0.
 * Every accessor below therefore goes through live_buf(): the buffer exists
 * only while it is non-zero AND persistence still owns the pool. Anything else
 * is "no buffer", and every caller treats that as "draw/record nothing".
 *
 * The bug this closes: Menu > Display > Persistence On then Off left
 * persist_buf = 0 while the X-Y view kept calling persist_decay() every frame,
 * i.e. memset(NULL, 0, 65920) — a write starting at 0x00000000 (the flash
 * alias on the AT32), a bus fault with the fault handlers enabled
 * (fault.c), and a halted unit in a guest build with the watchdog off.
 * tests/test_shared_pool.c replays that sequence.
 */
static uint8_t *live_buf(void)
{
    return (persist_buf != 0 && shared_mem_owner() == SHMEM_OWNER_PERSISTENCE)
           ? persist_buf : 0;
}

void persist_init(void)
{
    persist_buf = shared_mem_acquire(SHMEM_OWNER_PERSISTENCE);
    memset(persist_buf, 0, PERSIST_WIDTH * PERSIST_HEIGHT);
    current_mode = PERSIST_OFF;
}

void persist_deinit(void)
{
    /* Only give the pool back if it is still ours: a tenant that already
     * took it over must not be evicted by our release. */
    if (live_buf() != 0)
        shared_mem_release();
    persist_buf = 0;
    current_mode = PERSIST_OFF;
}

bool persist_is_initialized(void)
{
    return live_buf() != 0;
}

void persist_clear(void)
{
    uint8_t *b = live_buf();
    if (b)
        memset(b, 0, PERSIST_WIDTH * PERSIST_HEIGHT);
}

void persist_set_mode(persist_mode_t mode)
{
    if (mode < PERSIST_COUNT) {
        current_mode = mode;
    }
}

persist_mode_t persist_get_mode(void)
{
    return current_mode;
}

void persist_add_trace(const uint16_t *y_values, uint8_t color_index)
{
    uint16_t x, y;
    (void)color_index; /* Color is applied at render time, not stored in buffer */

    uint8_t *buf = live_buf();
    if (!buf || !y_values)
        return;

    for (x = 0; x < PERSIST_WIDTH; x++) {
        y = y_values[x];
        if (y >= PERSIST_HEIGHT) {
            continue;
        }

        /* Full intensity at the trace point */
        buf[y * PERSIST_WIDTH + x] = 255;

        /* Anti-aliased thickness: neighboring rows at reduced intensity */
        if (y > 0) {
            uint8_t *p = &buf[(y - 1) * PERSIST_WIDTH + x];
            if (*p < 192) {
                *p = 192;
            }
        }
        if (y + 1 < PERSIST_HEIGHT) {
            uint8_t *p = &buf[(y + 1) * PERSIST_WIDTH + x];
            if (*p < 192) {
                *p = 192;
            }
        }
    }
}

void persist_add_point(uint16_t x, uint16_t y)
{
    uint8_t *b = live_buf();
    if (!b || x >= PERSIST_WIDTH || y >= PERSIST_HEIGHT)
        return;
    b[y * PERSIST_WIDTH + x] = 255;
}

void persist_decay(void)
{
    uint8_t decay;
    uint32_t i;
    uint32_t total = PERSIST_WIDTH * PERSIST_HEIGHT;

    uint8_t *buf = live_buf();
    if (!buf)
        return;                          /* no buffer: nothing to fade */

    switch (current_mode) {
    case PERSIST_OFF:
        /* Clear everything each frame */
        memset(buf, 0, PERSIST_WIDTH * PERSIST_HEIGHT);
        return;
    case PERSIST_LOW:
        decay = 16;
        break;
    case PERSIST_MEDIUM:
        decay = 4;
        break;
    case PERSIST_HIGH:
        decay = 1;
        break;
    case PERSIST_INFINITE:
        /* No decay */
        return;
    default:
        return;
    }

    for (i = 0; i < total; i++) {
        if (buf[i] > decay) {
            buf[i] -= decay;
        } else {
            buf[i] = 0;
        }
    }
}

uint8_t persist_get_intensity(uint16_t x, uint16_t y)
{
    const uint8_t *b = live_buf();
    if (!b || x >= PERSIST_WIDTH || y >= PERSIST_HEIGHT) {
        return 0;
    }
    return b[y * PERSIST_WIDTH + x];
}

const uint8_t *persist_get_buffer(void)
{
    return live_buf();
}

uint16_t persist_intensity_to_color_ch1(uint8_t intensity)
{
    if (intensity == 0) {
        return 0x0000; /* Black */
    }
    /* Dim yellow to bright yellow */
    uint8_t r = intensity >> 3;  /* 0-31 */
    uint8_t g = intensity >> 2;  /* 0-63 */
    return (uint16_t)(r << 11) | (uint16_t)(g << 5); /* RGB565 yellow */
}

uint16_t persist_intensity_to_color_ch2(uint8_t intensity)
{
    if (intensity == 0) {
        return 0x0000; /* Black */
    }
    /* Dim cyan to bright cyan */
    uint8_t g = intensity >> 2;  /* 0-63 */
    uint8_t b = intensity >> 3;  /* 0-31 */
    return (uint16_t)(g << 5) | b; /* RGB565 cyan */
}
