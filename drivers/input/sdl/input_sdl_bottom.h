/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stdint.h>

enum {
  INPUT_SDL_KEY_BACK,
  INPUT_SDL_KEY_UP,
  INPUT_SDL_KEY_SELECT,
  INPUT_SDL_KEY_DOWN,
};

//! A key was pressed or released. Called by the bottom, on the main thread.
void input_sdl_key_changed(int key, bool pressed);

//! True when an on-screen keyboard wants raw text characters from the host keyboard.
bool input_sdl_text_active(void);

//! Deliver a single ASCII character ('\b', '\r', 0x1b, or 0x20..0x7e) from the host keyboard.
void input_sdl_text_char(uint8_t ch);
