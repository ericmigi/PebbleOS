// SPDX-License-Identifier: Apache-2.0
#include "lab/lab.h"
#include "motion.h"
#include "panel.h"

#include <errno.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <pbl/drivers/display.h>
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
  uint32_t bits[T5_COUNT], grey[T5_COUNT];
};
static struct frame *s_next, *s_front;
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
      out->black[i] = reverse & s_front->grey[idx];
      out->white[i] = ~reverse & s_front->grey[idx];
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

static void prv_worker(void *unused) {
  bool reset = true;
  unsigned corrected = 0, blank = 0;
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
      bool lab = t5_lab_tick();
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
        if (!overlay) {
          memcpy(s_front, s_next, sizeof *s_next);
          for (unsigned j = 0; j < T5_COUNT; j++)
            if (s_front->grey[j]) {
              s_shaded = true;
              break;
            }
          s_pending = false;
        }
        s_depth = t5_lab_render(s_front->bits);
        s_phase = t5_lab_phase();
        s_scrub = t5_lab_scrub();
        s_lab_dirty = false;
        quiet = 0;
        last = pbl_uptime_ms();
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
        s_correct = -1;
        failed = !prv_scan();
        --corrected;
      } else {
        if (s_shaded && (quiet == 3 || quiet == 4)) {
          s_correct = 1;
          ++corrected;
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
  for (unsigned y = y0; y <= y1; ++y) {
    uint8_t levels[120];
    const bool detail = grey && buf->detail->row(buf->detail, y, levels);
    const uint8_t *src = buf->data + buf->pitch * y;
    for (unsigned py = 60 + (y * 9 + 7) / 8; py < 60 + ((y + 1) * 9 + 7) / 8; ++py) {
      uint32_t mask = 1u << (py % 32);
      for (unsigned px = 0; px < T5_W; px++) {
        unsigned x = px * 8 / 9, i = (T5_W - 1 - px) * T5_WORDS + py / 32;
        unsigned level = detail ? (levels[x / 4] >> (2 * (x % 4))) & 3 : 0;
        bool shade = level == 1 || level == 2;
        bool dark = shade ? level == 2 : !(src[x / 8] & (1u << (x % 8)));
        s_next->bits[i] = (s_next->bits[i] & ~mask) | (dark ? mask : 0);
        s_next->grey[i] = (s_next->grey[i] & ~mask) | (shade ? mask : 0);
      }
    }
  }
  ++s_updates;
  s_pending = true;
  if (t5_lab_tab() < 0)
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
