/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#pragma once

#include "index_json.h"

#include <stdbool.h>
#include <stdint.h>

//! Room for TEXT (the phone caps it at 900 UTF-8 bytes) and its NUL.
#define INDEX_TEXT_SIZE 904

typedef enum {
  IndexItemQuery, //!< The user's question, right-aligned
  IndexItemReply, //!< Index's plain reply bubble
  IndexItemCard,  //!< A widget card with its icon
} IndexItemType;

//! A page entry. Geometry is in page coordinates (screen y at offset 0).
typedef struct {
  uint8_t type;   //!< IndexItemType
  uint8_t widget; //!< IndexWidget, for cards
  uint8_t lines;
  int16_t x, y, w, h;
  int16_t card; //!< A card's frame height; h adds the icon hanging below it
  // Drawing: 0 hidden, 85 / 170 / 255 grey to black as it reveals; rise: rows below its place.
  uint8_t shade;
  uint8_t text_shade;
  int8_t rise;
  char text[INDEX_TEXT_SIZE];
} IndexItem;

//! What the layout depends on: the screen's bands and the body font.
typedef struct {
  int16_t header_height;
  int16_t dock_top;
  int16_t line_height;
  int16_t text_top; //!< Rows above the first line's caps in its text box
  int16_t text_descender;
} IndexMetrics;

#define INDEX_GAP             8
#define INDEX_BUBBLE_TEXT_GAP 10
#define INDEX_CARD_TEXT_GAP   11

//! Stacks the items below the header; a short page sits down by the dock.
//! @return the page's height
int16_t index_layout_stack(IndexItem *items, int count, const IndexMetrics *m);

int16_t index_layout_max_offset(int16_t content_height, const IndexMetrics *m);

int16_t index_layout_clamp(int16_t offset, int16_t content_height, const IndexMetrics *m);

//! Where the page rests to show item `index`: its bottom above the dock or, if that would scroll
//! its question away, the question's last line under the header.
int16_t index_layout_rest_offset(const IndexItem *items, int count, int index,
                                 int16_t content_height, const IndexMetrics *m);

//! The next Up / Down stop from `from`. Every item stops with its bottom above the dock; one too
//! tall to show whole also stops at its top and a page of lines at a time.
//! @return false at the end
bool index_layout_next_stop(const IndexItem *items, int count, int16_t content_height, int16_t from,
                            bool down, const IndexMetrics *m, int16_t *stop);

//! Drops blank lines and leading / trailing newlines in place: a newline starts a line.
void index_layout_collapse_newlines(char *text);
