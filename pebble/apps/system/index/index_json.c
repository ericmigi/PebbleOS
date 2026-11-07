/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#ifdef CONFIG_APP_INDEX

#include "index_json.h"

#include <string.h>

// Nesting deeper than this in a skipped value is taken as malformed.
#define MAX_DEPTH 8

typedef struct {
  const char *p;
  const char *end;
} Cursor;

typedef struct {
  char *buf;
  size_t size;
  size_t len;
} Out;

static void prv_ws(Cursor *c) {
  while (c->p < c->end && (*c->p == ' ' || *c->p == '\t' || *c->p == '\n' || *c->p == '\r')) {
    c->p++;
  }
}

static bool prv_take(Cursor *c, char ch) {
  prv_ws(c);
  if (c->p < c->end && *c->p == ch) {
    c->p++;
    return true;
  }
  return false;
}

static void prv_put(Out *out, const uint8_t *bytes, size_t n) {
  // A character that doesn't fit whole is left out, and so is everything after it.
  if (!out->buf || out->len + n >= out->size) {
    out->size = out->len + 1;
    return;
  }
  memcpy(out->buf + out->len, bytes, n);
  out->len += n;
}

static void prv_put_codepoint(Out *out, uint32_t cp) {
  uint8_t b[4];
  size_t n;
  if (cp < 0x80) {
    b[0] = cp;
    n = 1;
  } else if (cp < 0x800) {
    b[0] = 0xC0 | (cp >> 6);
    b[1] = 0x80 | (cp & 0x3F);
    n = 2;
  } else if (cp < 0x10000) {
    b[0] = 0xE0 | (cp >> 12);
    b[1] = 0x80 | ((cp >> 6) & 0x3F);
    b[2] = 0x80 | (cp & 0x3F);
    n = 3;
  } else {
    b[0] = 0xF0 | (cp >> 18);
    b[1] = 0x80 | ((cp >> 12) & 0x3F);
    b[2] = 0x80 | ((cp >> 6) & 0x3F);
    b[3] = 0x80 | (cp & 0x3F);
    n = 4;
  }
  prv_put(out, b, n);
}

static bool prv_hex4(Cursor *c, uint32_t *value) {
  if (c->end - c->p < 4) {
    return false;
  }
  uint32_t v = 0;
  for (int i = 0; i < 4; i++) {
    const char h = *c->p++;
    v <<= 4;
    if (h >= '0' && h <= '9') {
      v |= h - '0';
    } else if (h >= 'a' && h <= 'f') {
      v |= h - 'a' + 10;
    } else if (h >= 'A' && h <= 'F') {
      v |= h - 'A' + 10;
    } else {
      return false;
    }
  }
  *value = v;
  return true;
}

static size_t prv_utf8_length(uint8_t lead) {
  return lead < 0xC0 ? 1 : lead < 0xE0 ? 2 : lead < 0xF0 ? 3 : 4;
}

void index_utf8_trim(char *s) {
  size_t len = strlen(s);
  size_t lead = len;
  while (lead > 0 && ((uint8_t)s[lead - 1] & 0xC0) == 0x80) {
    lead--;
  }
  if (lead > 0 && (uint8_t)s[lead - 1] >= 0xC0 &&
      len - (lead - 1) < prv_utf8_length((uint8_t)s[lead - 1])) {
    s[lead - 1] = '\0';
  }
}

//! A string, unescaped into `buf` (NUL-terminated) unless it is NULL.
static bool prv_string(Cursor *c, char *buf, size_t size) {
  if (!prv_take(c, '"')) {
    return false;
  }
  Out out = {.buf = size ? buf : nullptr, .size = size};
  while (c->p < c->end) {
    const uint8_t ch = *c->p++;
    if (ch == '"') {
      if (out.buf) {
        out.buf[out.len] = '\0';
      }
      return true;
    }
    if (ch < 0x20) {
      return false;
    }
    if (ch != '\\') {
      // Raw UTF-8 goes a whole character at a time, so a cut never splits one.
      const size_t n = prv_utf8_length(ch);
      if ((size_t)(c->end - c->p) < n - 1) {
        return false;
      }
      prv_put(&out, (const uint8_t *)c->p - 1, n);
      c->p += n - 1;
      continue;
    }
    if (c->p >= c->end) {
      return false;
    }
    const char esc = *c->p++;
    uint32_t cp;
    switch (esc) {
      case '"':
      case '\\':
      case '/':
        cp = esc;
        break;
      case 'n':
        cp = '\n';
        break;
      case 't':
        cp = '\t';
        break;
      case 'r':
        cp = '\r';
        break;
      case 'b':
        cp = '\b';
        break;
      case 'f':
        cp = '\f';
        break;
      case 'u':
        if (!prv_hex4(c, &cp)) {
          return false;
        }
        if (cp >= 0xD800 && cp < 0xDC00) {
          uint32_t low;
          if (c->end - c->p >= 6 && c->p[0] == '\\' && c->p[1] == 'u') {
            c->p += 2;
            if (!prv_hex4(c, &low)) {
              return false;
            }
            cp = (low >= 0xDC00 && low < 0xE000) ? 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00)
                                                 : 0xFFFD;
          } else {
            cp = 0xFFFD;
          }
        } else if (cp >= 0xDC00 && cp < 0xE000) {
          cp = 0xFFFD;
        }
        if (cp == 0) {
          continue; // a NUL would end the C string
        }
        break;
      default:
        return false;
    }
    prv_put_codepoint(&out, cp);
  }
  return false;
}

static bool prv_number(Cursor *c, int64_t *value) {
  prv_ws(c);
  const bool negative = c->p < c->end && *c->p == '-';
  if (negative) {
    c->p++;
  }
  if (c->p >= c->end || *c->p < '0' || *c->p > '9') {
    return false;
  }
  int64_t v = 0;
  while (c->p < c->end && *c->p >= '0' && *c->p <= '9') {
    if (v < INT64_MAX / 10) {
      v = v * 10 + (*c->p - '0');
    }
    c->p++;
  }
  // A fraction or exponent is skipped: only whole numbers are used.
  while (c->p < c->end && (strchr(".eE+-", *c->p) || (*c->p >= '0' && *c->p <= '9'))) {
    c->p++;
  }
  *value = negative ? -v : v;
  return true;
}

static bool prv_literal(Cursor *c, const char *word) {
  const size_t n = strlen(word);
  if ((size_t)(c->end - c->p) < n || memcmp(c->p, word, n) != 0) {
    return false;
  }
  c->p += n;
  return true;
}

static bool prv_skip(Cursor *c, int depth) {
  prv_ws(c);
  if (c->p >= c->end || depth > MAX_DEPTH) {
    return false;
  }
  const char open = *c->p;
  if (open == '"') {
    return prv_string(c, nullptr, 0);
  }
  if (open == '{' || open == '[') {
    const char close = open == '{' ? '}' : ']';
    c->p++;
    if (prv_take(c, close)) {
      return true;
    }
    do {
      if (open == '{' && (!prv_string(c, nullptr, 0) || !prv_take(c, ':'))) {
        return false;
      }
      if (!prv_skip(c, depth + 1)) {
        return false;
      }
    } while (prv_take(c, ','));
    return prv_take(c, close);
  }
  int64_t ignored;
  return prv_literal(c, "true") || prv_literal(c, "false") || prv_literal(c, "null") ||
         prv_number(c, &ignored);
}

static bool prv_key_is(const char *key, const char *p, const char *end) {
  const size_t n = strlen(key);
  return (size_t)(end - p) == n && memcmp(p, key, n) == 0;
}

static bool prv_card(Cursor *c, IndexCard *card) {
  if (card->text_size) {
    card->text[0] = '\0';
  }
  if (card->confirm_size) {
    card->confirm[0] = '\0';
  }
  card->widget = IndexWidgetNone;
  card->rid = 0;
  bool has_text = false;
  if (!prv_take(c, '{')) {
    return false;
  }
  if (prv_take(c, '}')) {
    return false;
  }
  do {
    // Keys are short and unescaped: compare them in place.
    prv_ws(c);
    const char *key = c->p + 1;
    if (!prv_string(c, nullptr, 0)) {
      return false;
    }
    const char *key_end = c->p - 1;
    if (!prv_take(c, ':')) {
      return false;
    }
    prv_ws(c);
    const bool is_string = c->p < c->end && *c->p == '"';
    if (is_string && prv_key_is("text", key, key_end)) {
      if (!prv_string(c, card->text, card->text_size)) {
        return false;
      }
      has_text = true;
    } else if (is_string && prv_key_is("confirm", key, key_end)) {
      if (!prv_string(c, card->confirm, card->confirm_size)) {
        return false;
      }
    } else if (is_string && prv_key_is("widget", key, key_end)) {
      char name[12];
      if (!prv_string(c, name, sizeof(name))) {
        return false;
      }
      card->widget = strcmp(name, "beeper") == 0     ? IndexWidgetBeeper
                     : strcmp(name, "reminder") == 0 ? IndexWidgetReminder
                                                     : IndexWidgetNone;
    } else if (!is_string && prv_key_is("rid", key, key_end)) {
      int64_t rid;
      if (!prv_number(c, &rid)) {
        return false;
      }
      card->rid = (int32_t)rid;
    } else if (!prv_skip(c, 1)) {
      return false;
    }
  } while (prv_take(c, ','));
  return prv_take(c, '}') && has_text;
}

static bool prv_done(Cursor *c) {
  prv_ws(c);
  return c->p == c->end;
}

bool index_json_parse_card(const char *json, size_t len, IndexCard *card) {
  Cursor c = {.p = json, .end = json + len};
  return prv_card(&c, card) && prv_done(&c);
}

bool index_json_parse_turn(const char *json, size_t len, char *question, size_t question_size,
                           IndexCard *card) {
  Cursor c = {.p = json, .end = json + len};
  return prv_take(&c, '[') && prv_string(&c, question, question_size) && prv_take(&c, ',') &&
         prv_card(&c, card) && prv_take(&c, ']') && prv_done(&c);
}

#endif
