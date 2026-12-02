/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_layout.h"

#include <pbl/util/math.h>

// Up / Down pass over a stop this close.
#define SNAP_SLACK 4

int16_t index_layout_stack(IndexItem *items, int count, const IndexMetrics *m) {
  int16_t top = m->header_height + INDEX_GAP;
  for (int i = 0; i < count; i++) {
    items[i].y = top;
    top += items[i].h + INDEX_GAP;
  }
  const int16_t shift = PBL_MAX(0, m->dock_top - top);
  for (int i = 0; i < count; i++) {
    items[i].y += shift;
  }
  return top + shift;
}

int16_t index_layout_max_offset(int16_t content_height, const IndexMetrics *m) {
  return PBL_MAX(0, content_height - m->dock_top);
}

int16_t index_layout_clamp(int16_t offset, int16_t content_height, const IndexMetrics *m) {
  return PBL_CLAMP(offset, 0, index_layout_max_offset(content_height, m));
}

int16_t index_layout_rest_offset(const IndexItem *items, int count, int index,
                                 int16_t content_height, const IndexMetrics *m) {
  if (index < 0 || index >= count) {
    return index_layout_max_offset(content_height, m);
  }
  const IndexItem *item = &items[index];
  const IndexItem *query = index > 0 ? &items[index - 1] : nullptr;
  const int16_t peek = (query && query->type == IndexItemQuery)
                           ? query->y + query->h - m->line_height - INDEX_BUBBLE_TEXT_GAP
                           : item->y;
  return index_layout_clamp(
      PBL_MIN(item->y + item->h + INDEX_GAP - m->dock_top, peek - m->header_height - 4), content_height,
      m);
}

typedef struct {
  int16_t from;
  bool down;
  bool found;
  int16_t best;
} StopSearch;

static void prv_consider(StopSearch *s, int16_t stop) {
  const bool beyond = s->down ? stop > s->from + SNAP_SLACK : stop < s->from - SNAP_SLACK;
  const bool nearer = !s->found || (s->down ? stop < s->best : stop > s->best);
  if (beyond && nearer) {
    s->best = stop;
    s->found = true;
  }
}

bool index_layout_next_stop(const IndexItem *items, int count, int16_t content_height, int16_t from,
                            bool down, const IndexMetrics *m, int16_t *stop) {
  const int16_t header = m->header_height;
  // Where a page's first caps go, and a line's ink from caps to descenders.
  const int16_t reading = header - 1 + m->text_top - m->text_descender;
  const int16_t ink = m->line_height - m->text_top + m->text_descender;
  StopSearch s = {.from = from, .down = down};
  for (int i = 0; i < count; i++) {
    const IndexItem *item = &items[i];
    const int16_t top = index_layout_clamp(item->y - header - INDEX_GAP, content_height, m);
    const int16_t bottom =
        index_layout_clamp(item->y + item->h + INDEX_GAP - m->dock_top, content_height, m);
    prv_consider(&s, bottom);
    if (top >= bottom) {
      continue;
    }
    prv_consider(&s, top);
    const int16_t first =
        item->y + 1 + (item->type == IndexItemCard ? INDEX_CARD_TEXT_GAP : INDEX_BUBBLE_TEXT_GAP);
    int16_t at = top;
    for (int line = 0; line < item->lines; line++) {
      const int16_t caps = first + line * m->line_height;
      if (caps + ink <= at + m->dock_top) {
        continue; // shown whole at this stop
      }
      if (caps >= bottom + header) {
        break; // the item's bottom stop shows it
      }
      at = caps - reading;
      prv_consider(&s, index_layout_clamp(at, content_height, m));
    }
  }
  *stop = s.best;
  return s.found;
}

void index_layout_collapse_newlines(char *text) {
  char *out = text;
  for (const char *in = text; *in; in++) {
    if (*in == '\r') {
      continue;
    }
    if (*in == '\n' && (out == text || out[-1] == '\n')) {
      continue;
    }
    *out++ = *in;
  }
  while (out > text && out[-1] == '\n') {
    out--;
  }
  *out = '\0';
}

#endif
