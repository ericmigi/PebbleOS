/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_history.h"

#include <stdbool.h>
#include <string.h>

#define VERSION 1

int index_history_turns(const IndexItem *items, int count, int *queries, int max) {
  int found = 0;
  for (int i = count - 1; i >= 1 && found < max;) {
    if (items[i - 1].type == IndexItemQuery && items[i].type != IndexItemQuery) {
      queries[found++] = i - 1;
      i -= 2;
    } else {
      i--;
    }
  }
  for (int a = 0, b = found - 1; a < b; a++, b--) {
    const int swap = queries[a];
    queries[a] = queries[b];
    queries[b] = swap;
  }
  return found;
}

static bool prv_put(const IndexItem *item, uint8_t *buf, size_t size, size_t *at) {
  const size_t len = strnlen(item->text, INDEX_TEXT_SIZE - 1);
  if (*at + 4 + len > size) {
    return false;
  }
  buf[*at] = item->type;
  buf[*at + 1] = item->widget;
  buf[*at + 2] = len & 0xFF;
  buf[*at + 3] = len >> 8;
  memcpy(&buf[*at + 4], item->text, len);
  *at += 4 + len;
  return true;
}

size_t index_history_encode(const IndexItem *items, const int *queries, int turns, uint8_t *buf,
                            size_t size) {
  if (size < 2) {
    return 0;
  }
  size_t at = 2;
  for (int i = 0; i < turns; i++) {
    if (!prv_put(&items[queries[i]], buf, size, &at) ||
        !prv_put(&items[queries[i] + 1], buf, size, &at)) {
      return 0;
    }
  }
  buf[0] = VERSION;
  buf[1] = 2 * turns;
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
