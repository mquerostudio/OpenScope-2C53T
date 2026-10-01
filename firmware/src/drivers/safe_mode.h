/*
 * safe_mode.h — crash-loop breaker: the target half of util/safe_boot.c.
 * Behaviour, bench procedure and limits: docs/ux-phase-1/safe-boot.md.
 *
 * Exists only where fatal paths reset (FAULT_RESET_ON_FAULT, fault.h: guest
 * builds by default). Everywhere else every entry point below is an empty
 * inline, nothing is linked, and .noinit keeps its old layout.
 *
 * This header is included by fault.c, whose handler must not call FreeRTOS
 * (fault.c records the version that did and died of it). Keep it to
 * stdint/stdbool plus fault.h.
 */

#ifndef SAFE_MODE_H
#define SAFE_MODE_H

#include <stdbool.h>
#include <stdint.h>

#include "fault.h"   /* FAULT_RESET_ON_FAULT */

#if FAULT_RESET_ON_FAULT

/* One more crashing boot. Called by fault_stop_or_reset() from the fault
 * handler, the assert path and the two FreeRTOS hooks, just before reset.
 * Plain memory writes only (handler-safe). */
void safe_mode_note_crash(void);

/* main(), immediately after system_clock_config(): if the last
 * SAFE_BOOT_THRESHOLD boots each crashed within SAFE_BOOT_HEALTHY_S seconds,
 * consume the streak and run the USB-only safe mode. Does not return then;
 * returns at once otherwise. */
void safe_mode_boot_gate(void);

/* The 1-second timer: clears the streak once the boot has been up
 * SAFE_BOOT_HEALTHY_S seconds (one write). */
void safe_mode_healthy_tick(uint32_t uptime_s);

/* For the shell: is this boot safe mode, and with what streak did it enter;
 * the live trusted count (normal boots). */
bool     safe_mode_active(void);
uint32_t safe_mode_entry_streak(void);
uint32_t safe_mode_streak_now(void);

#else

static inline void     safe_mode_note_crash(void) { }
static inline void     safe_mode_boot_gate(void) { }
static inline void     safe_mode_healthy_tick(uint32_t uptime_s) { (void)uptime_s; }
static inline bool     safe_mode_active(void) { return false; }
static inline uint32_t safe_mode_entry_streak(void) { return 0u; }
static inline uint32_t safe_mode_streak_now(void) { return 0u; }

#endif /* FAULT_RESET_ON_FAULT */

#endif /* SAFE_MODE_H */
