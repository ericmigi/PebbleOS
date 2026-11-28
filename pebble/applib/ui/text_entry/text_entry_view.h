/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <pbl/services/event_service.h>

#include <applib/app_timer.h>
#include <applib/ui/text_entry/completion.h>
#include <applib/ui/ui.h>

#if defined(CONFIG_MIC) && defined(CONFIG_SERVICE_VOICE)
#define TEXT_ENTRY_VOICE
#endif

typedef struct TextEntryView {
  Window window;
  Layer canvas;
  EventServiceInfo key_events;
  const char *title;
  char *text;
  size_t capacity;
  size_t length;
  size_t caret;
  bool (*save)(const char *text, size_t length, void *context);
  void *context;
  const char *suggestions[TEXT_ENTRY_CANDIDATES];
  const char *status;
  AppTimer *refresh_timer;
  uint32_t session;
  size_t undo_caret;
  char undo_word[TEXT_ENTRY_WORD_MAX + 1];
#ifdef CONFIG_TOUCH
  GPoint touch_start;
  bool touch_active;
#endif
  uint8_t undo_inserted;
  bool keep_typed_word;
  uint8_t selected;
  uint8_t modifiers;
#ifdef TEXT_ENTRY_VOICE
  EventServiceInfo voice_events;
  EventServiceInfo voice_focus_events;
  AppTimer *voice_timer;
  VoiceSessionId voice_session;
  enum {
    TextEntryVoiceIdle,
    TextEntryVoiceConnecting,
    TextEntryVoiceRecording,
    TextEntryVoiceTranscribing,
  } voice_state;
#endif
} TextEntryView;

// text must contain a NUL-terminated buffer. A successful save pops the editor.
void text_entry_view_push(TextEntryView *view, const char *title, char *text, size_t capacity,
                          bool (*save)(const char *, size_t, void *), void *context);
