/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "input_sdl_bottom.h"

#include <sdl_bottom.h>

static int prv_sdl_key_to_key(SDL_Keycode key) {
  switch (key) {
    case SDLK_LEFT:
    case SDLK_BACKSPACE:
    case SDLK_ESCAPE:
    case SDLK_q:
      return INPUT_SDL_KEY_BACK;
    case SDLK_UP:
    case SDLK_w:
      return INPUT_SDL_KEY_UP;
    case SDLK_RIGHT:
    case SDLK_RETURN:
    case SDLK_SPACE:
    case SDLK_s:
      return INPUT_SDL_KEY_SELECT;
    case SDLK_DOWN:
    case SDLK_x:
      return INPUT_SDL_KEY_DOWN;
    default:
      return -1;
  }
}

static void prv_handle_event(const SDL_Event *event) {
  if (input_sdl_text_active()) {
    if (event->type == SDL_TEXTINPUT) {
      for (const char *p = event->text.text; *p; p++) {
        uint8_t c = (uint8_t)*p;
        if (c >= 0x20 && c <= 0x7e) {
          input_sdl_text_char(c);
        }
      }
      return;
    }
    if (event->type == SDL_KEYDOWN) {
      if (event->key.keysym.mod & (KMOD_CTRL | KMOD_GUI | KMOD_ALT)) {
        return;
      }
      switch (event->key.keysym.sym) {
        case SDLK_BACKSPACE:
          input_sdl_text_char('\b');
          return;
        case SDLK_RETURN:
        case SDLK_KP_ENTER:
          if (!event->key.repeat) {
            input_sdl_text_char('\r');
          }
          return;
        case SDLK_ESCAPE:
          if (!event->key.repeat) {
            input_sdl_text_char(0x1b);
          }
          return;
        default:
          return;
      }
    }
    return;
  }

  if ((event->type != SDL_KEYDOWN && event->type != SDL_KEYUP) || event->key.repeat) {
    return;
  }
  // Leave Ctrl+Q (quit) and other shortcuts alone.
  if (event->type == SDL_KEYDOWN && (event->key.keysym.mod & (KMOD_CTRL | KMOD_GUI | KMOD_ALT))) {
    return;
  }
  const int key = prv_sdl_key_to_key(event->key.keysym.sym);
  if (key >= 0) {
    input_sdl_key_changed(key, event->type == SDL_KEYDOWN);
  }
}

SDL_EVENT_HANDLER(prv_handle_event)
