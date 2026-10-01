/*
 * OpenScope 2C53T - Which menu key each front-panel button is.
 *
 * PURE (ui.h's button ids + menu.h), so tests/test_menu.c checks the map the
 * device uses rather than a copy of it. menu_tree.c feeds every button but
 * POWER through here while the menu is open (POWER keeps its global meaning,
 * input_handler.c).
 *
 * THE MAP IS TOTAL. A button that is not one of the six menu keys becomes
 * MENU_KEY_OTHER and still reaches the navigator, which uses it to cancel a
 * pending confirmation and otherwise ignores it. Until 2026-10-02 those
 * buttons were dropped before the navigator saw them, so while "Firmware
 * update" waited for its second OK with the hint "any other key:Cancel",
 * SELECT, CH1, TRIGGER... changed nothing and the next OK still rebooted.
 */

#ifndef MENU_KEYS_H
#define MENU_KEYS_H

#include "ui.h"
#include "menu.h"

static inline menu_key_t menu_key_for_button(button_id_t b)
{
    switch (b) {
    case BTN_UP:    return MENU_KEY_UP;
    case BTN_DOWN:  return MENU_KEY_DOWN;
    case BTN_LEFT:  return MENU_KEY_LEFT;
    case BTN_RIGHT: return MENU_KEY_RIGHT;
    case BTN_OK:    return MENU_KEY_OK;
    case BTN_MENU:  return MENU_KEY_MENU;
    default:        return MENU_KEY_OTHER;   /* cancels a pending confirm */
    }
}

#endif /* MENU_KEYS_H */
