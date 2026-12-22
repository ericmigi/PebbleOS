// SPDX-License-Identifier: Apache-2.0
#include "grey.h"
#include "lab/lab.h"
#include "motion.h"
#include "panel.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <pbl/drivers/display.h>
#include <pbl/drivers/display/t5.h>
#include <pbl/drivers/touch/t5.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/sem.h>
#include <pbl/kernel/thread.h>
#include <pbl/shell/shell.h>
#include <pbl/system/psram.h>
#ifdef CONFIG_SOC_POSIX
#include <pbl/drivers/display/sdl.h>
#else
#include <pbl/devicetree.h>
#include <pbl/drivers/i2c.h>
struct t5_device {
  struct pbl_display display;
  struct pbl_i2c_dev io;
};
int t5_bus_init(struct pbl_i2c_dev io);
#endif

// Physical target in gate order. The compositor can submit during a scan.
struct frame {
  uint32_t bits[T5_COUNT], grey[2][T5_COUNT];
};
static struct frame *s_front;
static struct {
  uint32_t bits[T5_COUNT];
  uint8_t ink[800][480];
} *s_next;
static enum t5_quality s_quality = T5_AUTO;
static atomic_uint s_refines, s_tones, s_graded;

static struct t5_motion *s_history;
static struct t5_planes *s_planes;
static struct pbl_thread s_thread;
PBL_THREAD_STACK_DEFINE(s_stack, 12288);
static struct pbl_mutex s_lock;
static struct pbl_sem s_wake;
static atomic_bool s_ready;
static bool s_shaded, s_lab_dirty;
static bool s_pending, s_clean, s_enabled, s_moving;
static unsigned s_wash, s_depth = 10;
static int s_correct, s_phase = -1, s_scrub;
static atomic_uint s_updates, s_scans, s_errors, s_cleans;
static atomic_bool s_powered;
static atomic_uint s_duration;

void t5_prepare(int gate, struct t5_row *out) {
  if (s_wash) {
    memset(out->black, s_wash > 12 ? 255 : 0, sizeof out->black);
    memset(out->white, s_wash <= 12 && s_wash > 2 ? 255 : 0, sizeof out->white);
    return;
  }
  if (s_phase >= 0 || s_scrub) {
    memset(out, 0, sizeof *out);
    if (s_phase >= 0)
      t5_lab_drive(s_phase, gate, out->black, out->white);
    else {
      memset(out->black + 6, s_scrub > 12 ? 255 : 0, 72);
      memset(out->white + 6, s_scrub <= 12 && s_scrub > 2 ? 255 : 0, 72);
      if (s_scrub == 1)
        memset(s_history + gate * T5_WORDS + 6, 0, 18 * sizeof *s_history);
    }
    return;
  }
  for (int i = 0; i < T5_WORDS; ++i) {
    int idx = gate * T5_WORDS + i;
    uint32_t goal = s_front->bits[idx];
    if (s_correct) {
      uint32_t reverse = s_correct > 0 ? ~goal : goal;
      const uint32_t mask = s_front->grey[abs(s_correct) - 1][idx];
      out->black[i] = reverse & mask;
      out->white[i] = ~reverse & mask;
      continue;
    }
    struct t5_motion *s = &s_history[idx];
    uint32_t moving = t5_step(s, s_planes + idx, goal, s_depth);
    s_moving |= moving != 0;
    out->black[i] = moving & s->ink;
    out->white[i] = moving & ~s->ink;
  }
}

static bool prv_scan(void) {
  s_moving = false;
  if (t5_scan()) {
    ++s_errors;
    return false;
  }
  ++s_scans;
  return true;
}

// Called after the fast preview settles. The scanner owns s_front. Release
// the input lock between strips so a finger can interrupt the conversion.
// No strip reaches the panel until the whole pass has succeeded.
static bool prv_refine(void) {
  const int8_t *noise = t5_noise();
  unsigned tones = 0, count = 0;
  for (int y = 0; y < T5_H; y += 32) {
    if (y) {
      pbl_mutex_unlock(&s_lock);
      pbl_mutex_lock(&s_lock, PBL_FOREVER);
      if (s_pending || s_lab_dirty || !s_enabled || s_clean)
        return false;
    }
    uint32_t dark[T5_W] = {0}, first[T5_W] = {0}, second[T5_W] = {0};
    for (int bit = 0; bit < 32; bit++) {
      int py = y + bit, sy = py * 5 / 6;
      int dy = py * 5 % 6 - 1;
      if (dy < 0)
        dy = 0;
      const uint8_t *row = s_next->ink[sy], *next = dy ? s_next->ink[sy + 1] : row;
      for (int x = 0; x < T5_W; x++) {
        unsigned level;
        if (s_quality == T5_FAST) {
          unsigned ink = row[x * 8 / 9];
          level = ink == 0 ? 4 : ink == 1 ? 3 : ink == 2 ? 1 : 0;
          tones |= 1u << (15 - ink * 5);
        } else {
          unsigned tone = t5_luminance(row, next, x, dy);
          tones |= 1u << tone;
          level = t5_anchor(tone, 128 + noise[(py & 63) * 64 + (x & 63)]);
        }
        uint32_t mask = 1u << bit;
        if (level <= 2)
          dark[x] |= mask;
        if (level && level != 4) {
          first[x] |= mask;
          if (level != 1)
            second[x] |= mask;
          ++count;
        }
      }
    }
    for (int x = 0; x < T5_W; x++) {
      int i = (T5_W - 1 - x) * T5_WORDS + y / 32;
      s_front->bits[i] = dark[x];
      s_front->grey[0][i] = first[x];
      s_front->grey[1][i] = second[x];
    }
  }
  s_tones = __builtin_popcount(tones);
  s_graded = count;
  ++s_refines;
  return true;
}

static void prv_worker(void *unused) {
  bool reset = true;
  unsigned corrected = 0, blank = 0;
  bool refine = false;
  for (;;) {
    pbl_sem_take(&s_wake, PBL_FOREVER);
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    bool start = s_enabled;
    pbl_mutex_unlock(&s_lock);
    if (!start)
      continue;
    uint64_t last = pbl_uptime_ms();
    unsigned quiet = 0;
    bool failed = t5_power(true) != 0;
    if (failed)
      ++s_errors;
    s_powered = !failed;
    uint64_t epoch = pbl_uptime_ms();
    unsigned tick = 0;
    while (!failed) {
      pbl_mutex_lock(&s_lock, PBL_FOREVER);
      bool enabled = s_enabled;
      if (!enabled) {
        pbl_mutex_unlock(&s_lock);
        break;
      }
      bool lab = t5_lab_tab() >= 0 && t5_lab_tick();
      bool overlay = t5_lab_tab() >= 0;
      bool wash = t5_lab_wash();
      if (wash || (s_clean && !overlay) || reset) {
        s_clean = reset = false;
        s_wash = 22;
        // Leave the clean white panel visible between playback scenes.
        blank = t5_lab_tab() == 5 ? 15 : 0;
        corrected = 0;
        quiet = 0;
        ++s_cleans;
      }
      bool pending = lab || s_lab_dirty || (s_pending && !overlay);
      if (pending && !corrected && !s_wash && !blank) {
        s_shaded = false;
        refine = !overlay && s_quality != T5_MONO;
        if (!overlay) {
          memcpy(s_front->bits, s_next->bits, sizeof s_front->bits);
          s_pending = false;
          if (!refine) {
            s_tones = 2;
            s_graded = 0;
          }
        }
        s_depth = overlay ? t5_lab_render(s_front->bits) : 10;
        s_phase = t5_lab_phase();
        s_scrub = t5_lab_scrub();
        s_lab_dirty = false;
        quiet = 0;
        last = pbl_uptime_ms();
      }
      if (refine && !pending && !s_wash && !blank && quiet >= 2) {
        if (!prv_refine()) {
          pbl_mutex_unlock(&s_lock);
          continue;
        }
        s_shaded = s_graded != 0;
        refine = false;
        quiet = 0;
      }
      bool keyboard = t5_lab_tab() == 0;
      pbl_mutex_unlock(&s_lock);

      if (!s_wash && !pending && quiet >= 5 && !keyboard) {
        uint64_t now = pbl_uptime_ms();
        if (now - last >= 1300)
          break;
        pbl_sem_take(&s_wake, PBL_MSEC(1300 - (now - last)));
        epoch = pbl_uptime_ms();
        tick = 0;
        continue;
      }
      if (keyboard && !s_wash && !pending && quiet >= 5) {
        if (pbl_uptime_ms() - last >= 1300)
          break;
        pbl_sem_take(&s_wake, PBL_MSEC(12));
        epoch = pbl_uptime_ms();
        tick = 0;
        continue;
      }
      s_correct = 0;
      if (s_wash) {
        failed = !prv_scan();
        if (!--s_wash) {
          s_phase = -1;
          s_scrub = 0;
          memset(s_history, 0, T5_COUNT * sizeof(*s_history));
          quiet = 0;
          last = pbl_uptime_ms();
        }
      } else if (blank) {
        --blank;
      } else if (pending && corrected) {
        // Undo the optical refinement before the next monochrome transition.
        s_correct = -(int)corrected;
        failed = !prv_scan();
        --corrected;
      } else {
        if (s_shaded && corrected < 2 && (quiet == 3 || quiet == 4)) {
          s_correct = ++corrected;
        }
        failed = !prv_scan();
        quiet = s_moving ? 0 : quiet + 1;
      }
      uint64_t now = pbl_uptime_ms();
      uint64_t deadline = epoch + (++tick * 1000ULL) / 84;
      if (now < deadline)
        pbl_sleep_ms(deadline - now);
      else if (now > deadline) {
        epoch = now;
        tick = 0;
      }
      if (tick == 84) {
        s_duration = pbl_uptime_ms() - epoch;
        epoch = pbl_uptime_ms();
        tick = 0;
      }
    }
    if (t5_power(false)) {
      ++s_errors;
      failed = true;
    }
    s_powered = false;
    if (failed || s_wash)
      reset = true;
    // Discard redundant wake tokens only while holding the producer lock.
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    if ((!s_lab_dirty && !s_clean && (!s_pending || t5_lab_tab() >= 0)) || !s_enabled)
      pbl_sem_take(&s_wake, PBL_NO_WAIT);
    pbl_mutex_unlock(&s_lock);
  }
}

static int prv_init(const struct pbl_display *disp) {
#ifdef CONFIG_SOC_POSIX
  t5_sim_init();
#else
  int ret = t5_bus_init(((const struct t5_device *)disp)->io);
  if (ret)
    return ret;
#endif
  s_history = pbl_psram_alloc(T5_COUNT * sizeof(*s_history));
  s_planes = pbl_psram_alloc(T5_COUNT * sizeof(*s_planes));
  s_front = pbl_psram_alloc(sizeof *s_front);
  s_next = pbl_psram_alloc(sizeof *s_next);
  if (!s_history || !s_planes || !s_front || !s_next)
    return -ENOMEM;
  if (!t5_lab_init())
    return -ENOMEM;
  memset(s_next, 0, sizeof *s_next);
  memset(s_front, 0, sizeof *s_front);
  pbl_sem_init(&s_wake, 0, 1);
  pbl_mutex_init(&s_lock);
  s_enabled = true;
  const struct pbl_thread_attr attr = {
    .name = "T5Scan",
    .entry = prv_worker,
    .prio = CONFIG_KERNEL_MAIN_THREAD_PRIO,
    .privileged = true,
    .stack = s_stack,
    .stack_size = sizeof s_stack
  };
  int result = pbl_thread_create(&s_thread, &attr);
  s_ready = !result;
  return result;
}
static int prv_enable(const struct pbl_display *disp) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_enabled = true;
  s_pending = true;
  pbl_sem_give(&s_wake);
  pbl_mutex_unlock(&s_lock);
  return 0;
}
static int prv_disable(const struct pbl_display *disp) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_enabled = false;
  pbl_sem_give(&s_wake);
  pbl_mutex_unlock(&s_lock);
  return 0;
}
static int prv_rotate(const struct pbl_display *d, bool rotated) {
  return rotated ? -ENOTSUP : 0;
}
static bool prv_animates(const struct pbl_display *d) {
  return true;
}

static int prv_update(const struct pbl_display *disp, const struct pbl_display_buffer *buf,
                      uint16_t y0, uint16_t y1) {
  const bool grey = buf->detail && buf->detail->grey;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  bool changed = false;
  for (unsigned y = y0; y <= y1; ++y) {
    uint8_t levels[120];
    const bool detail = grey && buf->detail->row(buf->detail, y, levels);
    const uint8_t *src = buf->data + buf->pitch * y;
    uint8_t *ink = s_next->ink[y];
    bool dirty = false;
    for (unsigned x = 0; x < 480; x++) {
      unsigned level = detail ? (levels[x / 4] >> (2 * (x % 4))) & 3 : 0;
      if (!level)
        level = (src[x / 8] & (1u << (x % 8))) ? 0 : 3;
      dirty |= ink[x] != level;
      ink[x] = level;
    }
    if (!dirty)
      continue;
    changed = true;
    for (unsigned py = (y * 6 + 4) / 5; py < ((y + 1) * 6 + 4) / 5; py++) {
      uint32_t mask = 1u << (py % 32);
      for (unsigned px = 0; px < T5_W; px++) {
        unsigned i = (T5_W - 1 - px) * T5_WORDS + py / 32;
        s_next->bits[i] = (s_next->bits[i] & ~mask) | (ink[px * 8 / 9] >= 2 ? mask : 0);
      }
    }
  }
  ++s_updates;
  s_pending |= changed;
  if (s_pending && t5_lab_tab() < 0)
    pbl_sem_give(&s_wake);
  pbl_mutex_unlock(&s_lock);
  pbl_display_complete(disp, 0);
  return 0;
}
static int prv_clear(const struct pbl_display *d) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  memset(s_next, 0, sizeof *s_next);
  s_clean = t5_lab_tab() < 0;
  s_pending = true;
  pbl_sem_give(&s_wake);
  pbl_mutex_unlock(&s_lock);
  return 0;
}
void t5_keyboard_adjust(int *x, int *y) {
  if (!s_ready)
    return;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  keys_adjust(x, y);
  pbl_mutex_unlock(&s_lock);
}
bool t5_input(gt911_frame_t f) {
  if (!s_ready)
    return false;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  bool captured = t5_lab_input(f);
  if (captured) {
    s_lab_dirty = true;
    pbl_sem_give(&s_wake);
  }
  pbl_mutex_unlock(&s_lock);
  return captured;
}
bool t5_demo_active(void) {
  if (!s_ready)
    return false;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  bool active = t5_lab_tab() >= 0;
  pbl_mutex_unlock(&s_lock);
  return active;
}

void t5_demo_show(bool show) {
  if (!s_ready)
    return;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (show || t5_lab_tab() >= 0) {
    t5_lab_select(show ? 0 : -1);
    s_lab_dirty = true;
    pbl_sem_give(&s_wake);
  }
  pbl_mutex_unlock(&s_lock);
}

static const char *const tabs[] = {"os", "type", "read", "draw", "move", "drive", "play"};
static int prv_demo(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (argc != 2 || !s_ready)
    return -EINVAL;
  for (int i = 0; i < 7; i++)
    if (!strcmp(argv[1], tabs[i])) {
      pbl_mutex_lock(&s_lock, PBL_FOREVER);
      t5_lab_select(i - 1);
      s_lab_dirty = true;
      pbl_sem_give(&s_wake);
      pbl_mutex_unlock(&s_lock);
      return 0;
    }
  return -EINVAL;
}
PBL_SHELL_CMD_REGISTER(t5demo, nullptr, "os type read draw move drive play", prv_demo);
enum t5_quality t5_grey_mode(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  enum t5_quality mode = s_quality;
  pbl_mutex_unlock(&s_lock);
  return mode;
}

void t5_set_grey_mode(enum t5_quality mode) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_quality != mode) {
    s_quality = mode;
    s_pending = true;
    if (t5_lab_tab() < 0)
      pbl_sem_give(&s_wake);
  }
  pbl_mutex_unlock(&s_lock);
}

void t5_refresh(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_clean = s_pending = true;
  pbl_sem_give(&s_wake);
  pbl_mutex_unlock(&s_lock);
}

static const char *const modes[] = {"mono", "fast", "auto"};
static int prv_grey(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (!s_ready)
    return -ENODEV;
  if (argc > 2)
    return -EINVAL;
  unsigned mode = 0;
  if (argc == 2) {
    while (mode < 3 && strcmp(argv[1], modes[mode]))
      mode++;
    if (mode == 3)
      return -EINVAL;
  }
  if (argc == 2)
    t5_set_grey_mode(mode);
  mode = t5_grey_mode();
  pbl_shell_print(sh, "UI %s target_tones=%u corrected_px=%u refinements=%u", modes[mode],
                  (unsigned)s_tones, (unsigned)s_graded, (unsigned)s_refines);
  return 0;
}
PBL_SHELL_CMD_REGISTER(t5grey, nullptr, "UI quality: mono fast auto", prv_grey);
static int prv_status(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (!s_ready)
    return -ENODEV;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int tab = t5_lab_tab();
  pbl_mutex_unlock(&s_lock);
  pbl_shell_print(sh, "tab=%s", tabs[tab + 1]);
  pbl_shell_print(sh,
                  "ED047TC1 540x960 scans=%u updates=%u errors=%u clean=%u powered=%u last84_ms=%u",
                  (unsigned)s_scans, (unsigned)s_updates, (unsigned)s_errors, (unsigned)s_cleans,
                  (unsigned)s_powered, (unsigned)s_duration);
  return 0;
}
PBL_SHELL_CMD_REGISTER(t5ink, nullptr, "T5 panel counters", prv_status);
#define T5_OPS                \
  {.init = prv_init,          \
   .enable = prv_enable,      \
   .disable = prv_disable,    \
   .set_rotated = prv_rotate, \
   .update = prv_update,      \
   .clear = prv_clear,        \
   .animates = prv_animates}
#ifdef CONFIG_SOC_POSIX
const struct pbl_display_ops pbl_display_sdl_ops = T5_OPS;
PBL_DISPLAY_SDL_DEFINE(pbl_display_sdl, "t5", 480, 800, PBL_DISPLAY_FORMAT_MONO);
#else
static const struct pbl_display_ops s_ops = T5_OPS;
#define T5_DISPLAY_DEFINE(sym, bus, addr)                                                          \
  PBL_DISPLAY_STATE_DEFINE(sym);                                                                   \
  PBL_DEVICE_INSTANCE(sym, struct t5_device, struct pbl_display, display) {                        \
    .display = PBL_DISPLAY_INIT(sym, "t5", &(bus)->dev, &s_ops, 480, 800, PBL_DISPLAY_FORMAT_MONO, \
                                false),                                                            \
    .io = PBL_I2C_DEV(bus, addr)                                                                   \
  }
#include PBL_DT_INSTANCES(lilygo_t5_ed047tc1)
#endif
bool t5_button(bool home, bool pressed) {
  static bool grab[2];
  if (!s_ready)
    return false;
  if (!pressed)
    return grab[home];
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int tab = t5_lab_tab();
  grab[home] = tab >= 0;
  if (grab[home]) {
    t5_lab_select(home || tab == 5 ? -1 : (tab + 1) % 5);
    s_lab_dirty = true;
    pbl_sem_give(&s_wake);
  }
  pbl_mutex_unlock(&s_lock);
  return grab[home];
}
