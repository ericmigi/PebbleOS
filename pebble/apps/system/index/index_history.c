/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_history.h"

#include <string.h>

#define VERSION 1

size_t index_history_encode(const IndexItem *items, int count, uint8_t *buf, size_t size) {
  if (size < 2) {
    return 0;
  }
  size_t at = 2;
  for (int i = 0; i < count; i++) {
    const size_t len = strnlen(items[i].text, INDEX_TEXT_SIZE - 1);
    if (at + 4 + len > size) {
      return 0;
    }
    buf[at] = items[i].type;
    buf[at + 1] = items[i].widget;
    buf[at + 2] = len & 0xFF;
    buf[at + 3] = len >> 8;
    memcpy(&buf[at + 4], items[i].text, len);
    at += 4 + len;
  }
  buf[0] = VERSION;
  buf[1] = count;
  return at;
}

int index_history_decode(const uint8_t *buf, size_t len, IndexItem *items, int max) {
  if (len < 2 || buf[0] != VERSION) {
    return 0;
  }
  const int count = buf[1] < max ? buf[1] : max;
  size_t at = 2;
  int i = 0;
  for (; i < count; i++) {
    if (at + 4 > len) {
      break;
    }
    const uint8_t type = buf[at];
    const uint8_t widget = buf[at + 1];
    const size_t n = buf[at + 2] | (buf[at + 3] << 8);
    if (type > IndexItemCard || widget > IndexWidgetReminder || n >= INDEX_TEXT_SIZE ||
        at + 4 + n > len) {
      break;
    }
    items[i].type = type;
    items[i].widget = widget;
    memcpy(items[i].text, &buf[at + 4], n);
    items[i].text[n] = '\0';
    at += 4 + n;
  }
  return i & ~1;
}

#endif
