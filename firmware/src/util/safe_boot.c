/*
 * safe_boot.c — crash-streak record and safe-mode policy. See safe_boot.h.
 *
 * Pure C: no HAL, no FreeRTOS, no libc, no section attributes (the .noinit
 * instance is declared by drivers/safe_mode.c). It is called from the fault
 * handler, which may touch nothing but memory and core registers, so it must
 * stay that way. Built and tested on the host by tests/test_safe_boot.c.
 */

#include "safe_boot.h"

_Static_assert(sizeof(safe_boot_streak_t) == 8u,
               "two words: count and check, no padding for noise to hide in");
_Static_assert(SAFE_BOOT_THRESHOLD >= 2u,
               "a single crash must never be enough: one unlucky fault is not a loop");
_Static_assert(SAFE_BOOT_THRESHOLD <= SAFE_BOOT_COUNT_MAX,
               "a saturated streak must still be over the threshold");

uint32_t safe_boot_check_of(uint32_t count)
{
    return ~count ^ SAFE_BOOT_KEY;
}

safe_boot_streak_t safe_boot_encode(uint32_t count)
{
    safe_boot_streak_t s;
    s.count = count;
    s.check = safe_boot_check_of(count);
    return s;
}

bool safe_boot_valid(safe_boot_streak_t s)
{
    if (s.check != safe_boot_check_of(s.count)) {
        return false;
    }
    if (s.count > SAFE_BOOT_COUNT_MAX) {
        return false;
    }
    return true;
}

uint32_t safe_boot_count(safe_boot_streak_t s)
{
    return safe_boot_valid(s) ? s.count : 0u;
}

safe_boot_streak_t safe_boot_after_crash(safe_boot_streak_t s)
{
    uint32_t n = safe_boot_count(s);
    if (n < SAFE_BOOT_COUNT_MAX) {
        n++;
    }
    return safe_boot_encode(n);
}

bool safe_boot_should_enter(safe_boot_streak_t s)
{
    return safe_boot_count(s) >= SAFE_BOOT_THRESHOLD;
}

safe_boot_verdict_t safe_boot_at_boot(safe_boot_streak_t s)
{
    safe_boot_verdict_t v;
    v.streak = safe_boot_count(s);
    v.enter = safe_boot_should_enter(s);
    /* Entering consumes the streak. Leaving it in place would make safe mode
     * sticky across resets — including the SYSRESETREQ that fwapply/fwswap end
     * with, so a freshly installed image whose .noinit happens to sit where
     * this one's does would boot straight back into safe mode. A crash inside
     * safe mode then counts from zero: one more normal boot is tried before
     * safe mode comes back. Not entering leaves the record exactly as found. */
    v.next = v.enter ? safe_boot_encode(0u) : s;
    return v;
}

bool safe_boot_should_clear(safe_boot_streak_t s, uint32_t uptime_s)
{
    if (uptime_s < SAFE_BOOT_HEALTHY_S) {
        return false;
    }
    return !(safe_boot_valid(s) && s.count == 0u);
}
