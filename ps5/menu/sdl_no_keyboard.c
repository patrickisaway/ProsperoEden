/*
 * PS5 Lichii - no keyboard for pacbrew's SDL2. Its PS5 video driver opens the on-screen keyboard (libSceImeDialog,
 * libSceKeyboard), modules a payload loads but a title does not, so their imports are null and SDL_Init calls null.
 * The menu is driven by the pad alone: these take the place of everything SDL_ps5keyboard.c.o defines, which then is
 * not linked.
 * SPDX-License-Identifier: GPL-3.0-or-later
 */

int PS5_Keyboard_Init(void) { return 0; }
int PS5_Keyboard_Open(void) { return 0; }
void PS5_Keyboard_Close(void) {}
void PS5_Keyboard_PumpEvents(void) {}
int PS5_HasScreenKeyboardSupport(void) { return 0; } /* (SDL_bool) */
int PS5_IsScreenKeyboardShown(void) { return 0; }
void PS5_ShowScreenKeyboard(void) {}
void PS5_HideScreenKeyboard(void) {}
