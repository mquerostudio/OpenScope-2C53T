/*
 * safe_boot.h — the crash-streak record behind safe mode (docs/ux-phase-1/safe-boot.md).
 *
 * WHY
 * ---------------------------------------------------------------------------
 * Guest builds (the shipped image, under the factory IAP) never arm the IWDG.
 * Until this change a fault therefore froze the unit for good, and a boot-time
 * configASSERT reset it straight into the same assert, forever. Neither leaves
 * the USB shell reachable, so new firmware installed on an unattended unit
 * could strand it until someone held MENU through a pinhole reset.
 *
 * Now every fatal path (fault handler, assert, stack-overflow and malloc-failed
 * hooks) counts itself here and resets. A boot that then runs healthy for
 * SAFE_BOOT_HEALTHY_S seconds clears the count. If SAFE_BOOT_THRESHOLD boots in
 * a row each crash inside that window, the next boot skips the application and
 * comes up as the USB shell alone (drivers/safe_mode.c), which is enough to
 * reinstall firmware with scripts/cdc_flash.py.
 *
 * This file is the HARDWARE-FREE half: encoding, validation and the policy,
 * host-tested in tests/test_safe_boot.c and mutation-checked by
 * scripts/test_safe_boot.py. The .noinit instance and everything that touches
 * hardware are in drivers/safe_mode.c.
 *
 * TRUST RULE
 * ---------------------------------------------------------------------------
 * The record lives in .noinit, so after a cold power-up it holds SRAM noise.
 * Noise must read as "no streak" — otherwise a power cycle could land in safe
 * mode, and a power cycle is documented as the way OUT of it. A record is
 * believed only when check == ~count ^ SAFE_BOOT_KEY AND count <=
 * SAFE_BOOT_COUNT_MAX. A random pair of words passes the check with
 * probability 2^-32, and the count bound cuts that by a further 2^24. The KEY
 * matters for structured memory, which is not random:
 * {n, ~n} (a value next to its complement) is a common integrity idiom, and
 * the uniform patterns {0,0} and {~0,~0} are what erased or never-written
 * SRAM tends to look like; none of them validates.
 *
 * Every function takes and returns the record BY VALUE. The instance is
 * volatile (the fault handler writes it); copying in and out keeps that
 * qualifier honest instead of casting it away.
 */

#ifndef SAFE_BOOT_H
#define SAFE_BOOT_H

#include <stdbool.h>
#include <stdint.h>

#define SAFE_BOOT_KEY        0x5AFEB007u /* "SAFE BOOT"; makes {n, ~n} invalid */
#define SAFE_BOOT_THRESHOLD  2u          /* consecutive crashing boots -> safe mode */
#define SAFE_BOOT_HEALTHY_S  20u         /* uptime that ends a streak */
#define SAFE_BOOT_COUNT_MAX  255u        /* saturation, and part of the trust rule */

/* Two words, 8 bytes of .noinit. */
typedef struct {
    uint32_t count;   /* crashing boots in a row (0 = none) */
    uint32_t check;   /* safe_boot_check_of(count) */
} safe_boot_streak_t;

/* What boot does with the record. */
typedef struct {
    bool               enter;   /* run safe mode instead of the application */
    uint32_t           streak;  /* the count that was read (0 when invalid) */
    safe_boot_streak_t next;    /* what to store back: entering CONSUMES the
                                 * streak, so any later reset (pinhole, fwapply,
                                 * fwswap) retries a normal boot */
} safe_boot_verdict_t;

uint32_t           safe_boot_check_of(uint32_t count);
safe_boot_streak_t safe_boot_encode(uint32_t count);
bool               safe_boot_valid(safe_boot_streak_t s);

/* The trusted count; 0 for anything that fails the trust rule. */
uint32_t           safe_boot_count(safe_boot_streak_t s);

/* One more crashing boot: an invalid record counts as 0, so the first crash
 * after a power-up stores 1. Saturates at SAFE_BOOT_COUNT_MAX. */
safe_boot_streak_t safe_boot_after_crash(safe_boot_streak_t s);

bool               safe_boot_should_enter(safe_boot_streak_t s);
safe_boot_verdict_t safe_boot_at_boot(safe_boot_streak_t s);

/* True when the record must be rewritten as a valid zero: the boot has been
 * up SAFE_BOOT_HEALTHY_S seconds and the record is not already a valid zero
 * (so a healthy unit writes it once, not every second). */
bool               safe_boot_should_clear(safe_boot_streak_t s, uint32_t uptime_s);

#endif /* SAFE_BOOT_H */
