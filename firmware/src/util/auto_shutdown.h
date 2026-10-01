/*
 * auto_shutdown.h — the idle timer behind "Auto power-off" (System menu).
 *
 * Pure: no FreeRTOS, no GPIO, no flash. The caller passes the time and says
 * whether something forbids a power-off right now; this module only answers
 * "is it time". tasks/system_ctl.c owns the device side: it ticks this from the
 * input task, computes the inhibitors (util/power_off.h: charging, a USB host
 * enumerated, firmware install running, debugger attached, a modal on screen),
 * and on "yes" runs the same orderly power-off as holding POWER (settings flush
 * first, then PC9 LOW).
 *
 * PERSISTED in device_config_t.auto_shutdown_mins (a v3 field that existed,
 * defaulted to 30 and was round-tripped but never applied before this module),
 * through settings_store capture/apply — so no record layout change.
 *
 * OFF BY DEFAULT, and Off for every record written before this module: those
 * records all hold the old default 30, which no person ever chose (nothing
 * offered the setting), so applying it would switch every updated unit off
 * after 30 idle minutes with no control to stop it. settings_store_apply()
 * recognises such a record by its display_brightness, which the same builds
 * wrote as 80 — a value no build since can write (sound_light.h levels are
 * 25/50/75/100) — and applies Off; the first saved change rewrites both
 * fields. The setting is reached from the System menu (the menu leaf) and the
 * `autooff` shell command.
 *
 * The timeout is minutes, one of AUTO_SHUTDOWN_OPTIONS (0 = Off). A stored
 * value that is not an option reads as Off: an unknown number must never make
 * the device switch itself off.
 *
 * ACTIVITY is any button press, physical or a remote BUTTON (both arrive
 * through the input queue). While inhibited, the idle window keeps restarting,
 * so the full timeout runs again from the moment the inhibitor clears — a unit
 * unplugged after two hours on USB does not switch itself off a second later.
 *
 * Time is milliseconds from a free-running counter (the FreeRTOS tick), and
 * every comparison is an unsigned difference, so the counter wrapping (49.7
 * days) costs nothing.
 */
#ifndef AUTO_SHUTDOWN_H
#define AUTO_SHUTDOWN_H

#include <stdint.h>
#include <stdbool.h>

/* The menu's choices, in order: Off, 5, 15, 30, 60 minutes. */
#define AUTO_SHUTDOWN_OPTION_COUNT    5u
#define AUTO_SHUTDOWN_DEFAULT_MINUTES 0u    /* Off: config_init_defaults(). A unit
                                             * powers itself off only after a
                                             * person chose a timeout */

/* The current timeout in minutes, 0 = Off. */
uint8_t auto_shutdown_get_minutes(void);

/* Set the timeout. Returns false — and sets Off — when `minutes` is not one of
 * the options. Does not touch the idle window (every caller is a button press,
 * which is activity of its own). */
bool auto_shutdown_set_minutes(uint8_t minutes);

/* Menu LEFT/RIGHT: the previous (dir < 0) or next (dir > 0) option, wrapping
 * (60 -> Off -> 5). Applies it and returns the new value. */
uint8_t auto_shutdown_step(int dir);

/* Option i (0..AUTO_SHUTDOWN_OPTION_COUNT-1) in minutes, or 0 out of range. */
uint8_t auto_shutdown_option(uint8_t i);

/* The `autooff` shell argument: "off", or decimal minutes that are one of the
 * options, ended by the string's end or a space. Returns false — leaving
 * *minutes alone — for anything else, so a typo changes nothing (where
 * auto_shutdown_set_minutes() would read it as Off). */
bool auto_shutdown_parse(const char *s, uint8_t *minutes);

/* Short label for a value: "Off", "5 min", "15 min", "30 min", "60 min"
 * ("Off" for anything that is not an option). Static strings. */
const char *auto_shutdown_label(uint8_t minutes);

/* A button press (physical or remote) at now_ms. */
void auto_shutdown_activity(uint32_t now_ms);

/* Call periodically (the input task calls it every <= 100 ms). Returns true
 * exactly once when the device has been idle for the timeout and nothing
 * inhibits it; the caller then powers off. Off, or `inhibited`, restarts the
 * idle window and returns false. After firing it stays quiet until the next
 * activity. */
bool auto_shutdown_tick(uint32_t now_ms, bool inhibited);

/* Milliseconds until it would fire if nothing happens, 0 if due or fired,
 * UINT32_MAX when Off. For a status line or a "powering off in" warning. */
uint32_t auto_shutdown_remaining_ms(uint32_t now_ms);

#endif /* AUTO_SHUTDOWN_H */
