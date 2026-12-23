// SPDX-License-Identifier: Apache-2.0
// Same scenes and gesture coordinates as the LilyGO bench prototype.
#include "lab.h"

#include "../panel.h"

#include "caret.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <pbl/kernel/delay.h>
#include <pbl/kernel/section.h>
#include <pbl/shell/shell.h>
#include <pbl/system/psram.h>
#include <pbl/util/math.h>
#define min       PBL_MIN
#define max       PBL_MAX
#define constrain PBL_CLAMP
enum {
  W = 540,
  H = 960,
  Bytes = 64800,
  Pitch = 120,
  BookPitch = 336
};
extern const uint8_t t5_layers[], t5_strips[];
extern const uint8_t t5_end[];
static uint8_t *images;
static bool load_images(void) {
  const size_t size = 1239616;
  images = pbl_psram_alloc(size);
  if (!images)
    return false;
  size_t used = 0, left = (uintptr_t)t5_end - (uintptr_t)t5_layers;
  const uint8_t *src = t5_layers;
  while (left) {
    unsigned cmd = *src++;
    --left;
    size_t n = cmd >= 128 ? cmd - 125 : cmd + 1;
    size_t count = cmd >= 128 ? 1 : n;
    if (n > size - used || count > left)
      return false;
    if (cmd >= 128)
      memset(images + used, *src, n);
    else
      memcpy(images + used, src, n);
    src += count;
    left -= count;
    used += n;
  }
  return used == size;
}
#define strips t5_strips
static uint8_t *buf, *scratch;
static unsigned depth = 10;
static const uint8_t *layer(int n) {
  return images + n * Bytes + (n >= 3 ? BookPitch * W : 0);
}
#include "quality.h"
#include "study.inc"
static void span(uint8_t *edges, int j, int x, int width) {
  edges[constrain(x, 0, W)] ^= 128 >> j;
  edges[constrain(x + width, 0, W)] ^= 128 >> j;
}
static void rect(int x, int y, int w, int h, bool black) {
  int end = min(y + h, H);
  if (h == 1 && y >= 0 && y < H) {
    int first = max(0, x), last = min(W, x + w);
    int mask = 128 >> (y & 7);
    if (first >= last)
      return;
    uint8_t *p = buf + (W - last) * Pitch + (y >> 3);
    if (black)
      for (int i = 0; i < last - first; ++i)
        p[i * Pitch] |= mask;
    else
      for (int i = 0; i < last - first; ++i)
        p[i * Pitch] &= ~mask;
    return;
  }
  for (int i = max(x, 0); i < min(x + w, W); i++) {
    uint8_t *p = buf + (W - 1 - i) * Pitch;
    int j = max(y, 0);
    while (j < end && (j & 7)) {
      uint8_t mask = 128 >> (j++ & 7);
      if (black)
        p[(j - 1) >> 3] |= mask;
      else
        p[(j - 1) >> 3] &= ~mask;
    }
    if (j + 8 <= end) {
      memset(p + j / 8, black ? 255 : 0, (end - j) / 8);
      j += (end - j) & ~7;
    }
    while (j < end) {
      uint8_t mask = 128 >> (j & 7);
      if (black)
        p[j / 8] |= mask;
      else
        p[j / 8] &= ~mask;
      ++j;
    }
  }
}
static void pointer(int x, int y) {
  for (int i = 0; i < 73; i++) {
    int w = i < 49 ? i + 1 : 16 - (i - 49);
    if (w > 0) {
      rect(x - 4, y + i, w + 8, 1, false);
      rect(x, y + i, w, 1, true);
    }
    if (i > 36) {
      int dx = (i - 36) / 2 + 13;
      rect(x + dx - 3, y + i, 25, 1, false);
      rect(x + dx, y + i, 19, 1, true);
    }
  }
}
static void scroll(int offset) {
  const uint8_t *book = images + 3 * Bytes;
  const unsigned shift = offset & 31;
  for (int x = 0; x < W; x++) {
    uint32_t *dst = (uint32_t *)(buf + x * Pitch + 24);
    const uint32_t *src = (const uint32_t *)(book + x * BookPitch) + (offset >> 5);
    uint32_t top = __builtin_bswap32(*src++);
    for (int j = 0; j < 18; j++) {
      const uint32_t low = __builtin_bswap32(*src++);
      const uint32_t bits = __builtin_bswap32((top << shift) | (low >> 1 >> (31 - shift)));
      if (j < 17)
        dst[j] = bits;
      else  // 70 bytes a row
        memcpy(dst + j, &bits, 2);
      top = low;
    }
  }
}
// Drawn across the panel's rows, so in internal RAM: 192 lines at a time
enum {
  Strips = 24
};
#ifndef CONFIG_SOC_POSIX
PBL_SECTION(".sram2.t5")
#endif
static uint8_t lane[W][Strips];
static void road(int t, int steering) {
  // Eight scanlines share a byte. Store just the start and end of
  // each horizontal span, then prefix-XOR once in native panel order.
  int bend = steering == 999 ? 130 * sinf(t * .019f) : steering;
  for (int y = 0, s = 0; y < 360; y += 8) {
    uint8_t edges[W + 1] = {};
    for (int j = 0; j < 8; j++) {
      int i = y + j, z = i + 22;
      int center = 270 + bend * (360 - i) * (360 - i) / 129600;
      int half = z * 4 / 5;
      int phase = 5500 / z + t / 5;

      span(edges, j, center - half, half * 2);
      if (phase % 14 < 8)
        span(edges, j, center - z / 34, 2 + z / 17);
      if (phase % 6 < 3) {
        span(edges, j, center - half - z / 8 - 3, 2 + z / 12);
        span(edges, j, center + half + z / 20, 2 + z / 12);
      }
    }
    uint8_t b = 0;
    for (int x = 0; x < W; ++x) {
      b ^= edges[x];
      lane[W - 1 - x][s] = b;
    }
    if (++s == Strips || y + 8 >= 360) {
      for (int x = 0; x < W; x++)
        memcpy(buf + x * Pitch + 54 + y / 8 + 1 - s, lane[x], s);
      s = 0;
    }
  }
}
static void draw(int scene, int frame, int ms) {
  if (scene != 3 || frame < 2)  // the road covers its last frame
    memcpy(buf, layer(scene), Bytes);
  switch (scene) {
    case 0: {
      float r = ms * .00165f;
      pointer(251 + 187 * sinf(r), 432 + 206 * sinf(2 * r + .35f));
      break;
    }
    case 1: {
      int pos = min((int)(sizeof(caret) / sizeof(caret[0])) - 1, ms * 24 / 1000);
      int x = caret[pos][0], y = caret[pos][1];
      rect(x, y - 2, W - x, 64, false);
      if (y + 62 < 765)
        rect(0, y + 62, W, 765 - y - 62, false);
      rect(x + 1, y + 2, 6, 47, true);
      break;
    }
    case 2:
      // End at a complete text line. Keep the footer and title stationary.
      scroll(min(539, (frame / (int)(depth)) * (int)(depth)));
      break;
    case 3:
      road(frame, 999);
      break;
    case 4: {
      const int periods[] = {1, 2, 3, 4, 5, 7};
      for (int i = 0; i < 6; i++) {
        const bool on = (frame / periods[i]) % 2;
        rect(on ? 110 : 278, 221 + i * 105, 154, 56, true);
        rect(458, 221 + i * 105, 42, 56, true);
      }
      break;
    }
  }
}
enum Tab {
  Type,
  Read,
  Draw,
  Move,
  Drive,
  Play
};
static int tab = -1;
static uint8_t *page, *inkPage;
static int offset = 0, cursorX = 222, cursorY = 330, steer = 0;
static unsigned distance = 0;
static int px = -1, py = -1, downY, startOffset;
static bool eraser = false, ignoreGesture = false, dirty = true, first = true;
static bool washUI;

static void strip(int index, int y, int selection, int width) {
  for (int x = 0; x < W; ++x) {
    uint8_t *dest = buf + x * Pitch + y / 8;
    memcpy(dest, strips + (index * W + x) * 8, 8);
    if (selection >= 0 && (W - 1 - x) / width == selection)
      for (int j = 0; j < 8; j++)
        dest[j] ^= 255;
  }
}

// Keep the original tab glyphs, cropping five blank columns per side.
// The reclaimed space gives the app its own visible back control.
enum {
  BackWidth = 60,
  TabWidth = (W - BackWidth) / 6
};
static void demo_header(void) {
  rect(0, 0, BackWidth, 64, false);
  for (int y = -13; y <= 13; ++y)
    rect(20 + abs(y), 30 + y, 7, 1, true);
  for (int x = BackWidth; x < W; ++x) {
    int item = (x - BackWidth) / TabWidth;
    int src = item * 90 + 5 + (x - BackWidth) % TabWidth;
    uint8_t *dst = buf + (W - 1 - x) * Pitch;
    memcpy(dst, strips + (W - 1 - src) * 8, 8);
    if (item == tab)
      for (int j = 0; j < 8; ++j)
        dst[j] ^= 255;
  }
  rect(0, 63, W, 1, true);
}

static int scene, frame, phase = -1, scrub;
static uint64_t start;
static void switchTab(int index) {
  keys_cancel();
  px = py = -1;
  tab = index;
  dirty = first = washUI = true;
  scene = frame = scrub = 0;
  phase = -1;
  start = 0;
}
static void gesture(gt911_frame_t f) {
  if (ignoreGesture) {
    if (!f.count)
      ignoreGesture = false;
    return;
  }
  int x = f.pts[0].x, y = f.pts[0].y;
  if (!f.count) {
    if (tab == Type) {
      keys_input(&f);
    }
    if (tab == Read && px >= 0 && abs(py - downY) < 12) {
      offset = constrain(startOffset + (px < W / 2 ? -490 : 490), 0, 1764);
    }
    dirty = true;
    px = py = -1;
    return;
  }
  bool down = px < 0;
  if (down && (y < 64 || tab == Play)) {
    int item = x < BackWidth ? -1 : (x - BackWidth) / TabWidth;
    switchTab(tab == item || tab == Play ? -1 : item);
    ignoreGesture = true;
    return;
  }
  if (down) {
    downY = y;
    startOffset = offset;
  }
  if (tab == Type) {
    if (down && y < 120) {
      if (x < 132)
        washUI = true;
      if (x >= 164 && x < 376)
        keys_calibrate();
      if (x >= 410)
        keys_clear(f.ts_us);
      ignoreGesture = true;
    } else {
      for (int j = 0; j < f.count; ++j) {
        f.pts[j].x = f.pts[j].x * 8 / 9;
        f.pts[j].y = max(0, (int)(f.pts[j].y) - 60) * 8 / 9;
      }
      keys_input(&f);
    }
  } else if (tab == Read) {
    offset = constrain(startOffset + downY - y, 0, 1764);
  } else if (tab == Draw) {
    if (down && y < 128) {
      if (x >= 360)
        memset(inkPage, 0, Bytes);
      else
        eraser = x >= 180;
      ignoreGesture = true;
    } else {
      if (down) {
        px = x;
        py = y;
      }
      uint8_t *saved = buf;
      buf = inkPage;
      int count = max(1, max(abs(px - x), abs(py - y))), r = eraser ? 24 : 5;
      for (int j = 1; j <= count; ++j)
        rect(px + (x - px) * j / count - r, py + (y - py) * j / count - r, 2 * r, 2 * r, !eraser);
      buf = saved;
    }
  } else if (tab == Move) {
    cursorX = min(x, W - 54);
    cursorY = constrain(y - 78, 96, H - 76);
  } else if (tab == Drive) {
    steer = (x - W / 2) * 2 / 3;
  }
  px = x;
  py = y;
  dirty = true;
}
#include "key_blit.h"
static void keyboardPage() {
  // 480 x 800 at 9/8 scale. Transpose in eight-line strips so the source
  // rows fit in cache. Keep the conversation until a message changes.
  bool all = keys_render(page, (int64_t)pbl_uptime_ms() * 1000, first);
  keyboardBlit(page, scratch, all);
  memcpy(buf, scratch, Bytes);
}
static void render() {
  switch (tab) {
    case Type:
      keyboardPage();
      break;
    case Read:
      memcpy(buf, layer(2), Bytes);
      scroll(offset);
      break;
    case Draw:
      memcpy(buf, inkPage, Bytes);
      strip(1, 64, eraser ? 1 : 0, 180);
      break;
    case Move:
      memcpy(buf, layer(0), Bytes);
      pointer(cursorX, cursorY);
      break;
    case Drive:
      memcpy(buf, layer(3), Bytes);
      road(distance, steer);
      rect(0, 800, W, 160, false);
      strip(2, 832, -1, 90);
      break;
    default:
      break;
  }
  demo_header();
}

const uint8_t *t5_lab_commands;
bool t5_lab_init(void) {
  if (!load_images() || !study_init())
    return false;
  page = pbl_psram_alloc(144000);
  inkPage = pbl_psram_alloc(Bytes);
  scratch = pbl_psram_alloc(Bytes);
  if (!page || !inkPage || !scratch)
    return false;
  memset(inkPage, 0, Bytes);
  keys_init(page + 96000);
  keys_load_profile((int8_t[]){1, 6, 10, 8, -9});
  t5_lab_commands = commands;
  return true;
}
int t5_lab_tab(void) {
  return tab;
}
void t5_lab_select(int n) {
  ignoreGesture = false;
  switchTab(n);
}
bool t5_lab_input(gt911_frame_t f) {
  // A drag starting inside PebbleOS must deliver its lift there too.
  static bool captured, held;
  if (f.count && !held)
    captured = tab >= 0;
  held = f.count != 0;
  if (!captured)
    return false;
  gesture(f);
  if (!f.count)
    captured = false;
  return true;
}
static const int duration[] = {4300, 5250, 6500, 4400, 5200, 1100, 1100, 1100, 1100, 2200, 2800};
bool t5_lab_tick(void) {
  uint64_t now = pbl_uptime_ms();
  if (tab == Type)
    dirty |= keys_tick(now * 1000);
  if (tab == Play && start &&
      now - start >= (unsigned)duration[scene] + (scene == 2 ? 1610 : 460)) {
    if (++scene == 11)
      switchTab(Type);
    start = 0;
    frame = scrub = 0;
    phase = -1;
    washUI = true;
  }
  return dirty || tab == Play || (tab == Drive && px >= 0);
}
bool t5_lab_wash(void) {
  bool value = washUI;
  washUI = false;
  return value;
}
static const char *const names[] = {"pointer", "typing", "scroll", "road", "lanes", "blue",
                                    "bayer", "noise", "error", "grey", "anchors"};
static struct {
  unsigned scans, frames, ms;
} runs[11];
void t5_lab_report(const struct pbl_shell *sh) {
  for (int i = 0; i < 11; i++)
    if (runs[i].ms)
      pbl_shell_print(sh, "END %s scans %u frames %u missed %u ms %u Hz %u.%02u", names[i],
                      runs[i].scans, runs[i].frames, runs[i].scans - runs[i].frames, runs[i].ms,
                      runs[i].scans * 1000 / runs[i].ms, runs[i].scans * 100000 / runs[i].ms % 100);
}
// Draw the next frame into bits, first pixel of a byte on top. False: the last one still holds.
bool t5_lab_render(uint32_t *bits, uint8_t *pulses) {
  static unsigned scans0, frames;
  bool drawn = true;
  buf = (uint8_t *)bits;
  depth = 10;
  if (tab == Play) {
    if (!start)
      start = pbl_uptime_ms();
    int ms = (int)(pbl_uptime_ms() - start) - 200;
    if (ms < 0) {
      frames = 0;
      runs[scene].ms = 0;
    } else if (ms < duration[scene]) {
      if (!frames++)
        scans0 = t5_scans();
    } else if (!runs[scene].ms) {
      runs[scene].ms = ms;
      runs[scene].scans = t5_scans() - scans0;
      runs[scene].frames = frames;
    }
    if (scene == 2)
      depth = 7;
    else if (scene == 4)
      depth = 5;
    phase = -1;
    scrub = 0;
    if (scene >= 5) {
      drawn = !frame;
      if (drawn)
        study_page(scene - 5);
      if (scene == 9 && frame >= 12 && frame < 34)
        phase = frame - 12;
      if (scene == 10 && frame >= 70 && frame < 72)
        phase = 22 + frame - 70;
      frame++;
    } else if (ms < duration[scene])
      draw(scene, ms < 0 ? 0 : frame++, max(ms, 0));
    else if (scene != 2)
      drawn = false;
    else {
      drawn = false;
      // Let the last seven-pulse scroll finish, then restore only the text.
      if (frame < 10000)
        frame = 10000;
      int t = frame++ - 10000 - 17;
      if (t >= 0 && t < 22)
        scrub = 22 - t;
    }
  } else {
    if (tab == Drive && px >= 0)
      distance = (distance + 1) % 420000;
    render();
  }
  first = dirty = false;
  *pulses = depth;
  return drawn;
}

// State for the scan is latched under the producer lock.
int t5_lab_phase(void) {
  return phase;
}
int t5_lab_scrub(void) {
  return scrub;
}
const int8_t *t5_noise(void) {
  return (const int8_t *)(images + Picture + Pixels);
}
