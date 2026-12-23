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
#include <pbl/kernel/section.h>
#include <pbl/kernel/sem.h>
#include <pbl/kernel/thread.h>
#include <pbl/shell/shell.h>
#include <pbl/system/psram.h>
#include <pbl/util/bits.h>
#include <pbl/util/math.h>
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

// Pixels in gate order. The compositor writes the target at any time, a word at once: the scanner
// decides for each pixel at each scan, so it needs no whole frame.
static struct {
  uint32_t bits[T5_COUNT];
  uint8_t mono[800][60];     // the compositor's rows, 1 is paper
  uint8_t levels[800][120];  // their grey detail, where detail[y]
  bool detail[800];
} *s_next;
// The same page with grey: its ink, then the pixels to turn back by one pulse, and by a second
static struct {
  uint32_t bits[T5_COUNT], grey[2][T5_COUNT];
} *s_fine;
static uint32_t *s_front, *s_back;  // the demo tabs' frames

// What to drive. The scanner takes a new one at the start of a scan, runs its count of scans down
// and then moves pixels to the goal, so a late controller never leaves a waveform half done.
enum drive_mode {
  MOVE,
  WASH,     // arg scans: black, white, rest; the ink is white after it
  CORRECT,  // arg 1: grey pulses on, from the first; -1 or -2: off, from the last
  PHASE,    // one scan of the demo's grey waveform
  SCRUB,    // one scan of a wash of the demo's text
};
struct drive {
  const uint32_t *goal;  // null is white
  uint8_t depth;         // pulses a transition
  bool msb;              // the goal's words are bytes with the first pixel on top
  enum drive_mode mode;
  int arg;
};
static struct drive s_ask, s_drive = {.depth = 10};
static atomic_bool s_asked;
static atomic_uint s_scans, s_quiet, s_mode;  // written by the scanner only
static bool s_moving;

// Motion state. What the scanner reads for every word is in internal RAM.
#ifdef CONFIG_SOC_POSIX
#define SRAM2
#else
#define SRAM2 PBL_SECTION(".sram2.t5")
#endif
static uint32_t s_ink[T5_COUNT];
static SRAM2 uint8_t s_left[T5_COUNT];
static uint32_t *s_active;
static struct t5_planes *s_planes;

// Grey starts when the compositor's pass for it arrives, 650 ms into a pause, or without one
#define GREY_IDLE_MS 700
#define SLEEP_MS     1300
static uint64_t s_refine_at;
static enum t5_quality s_quality = T5_AUTO;
static atomic_uint s_refines, s_tones, s_graded;

static struct pbl_thread s_thread;
PBL_THREAD_STACK_DEFINE(s_stack, 12288);
static struct pbl_mutex s_lock;
static struct pbl_sem s_wake;
static atomic_bool s_ready;
static bool s_refine;  // the UI's grey is to be computed
static bool s_clean, s_enabled, s_lab_dirty;
static atomic_bool s_pending, s_touched;  // the UI changed; a finger is on it
static unsigned s_corrected;              // grey pulses on the panel
static const uint32_t *s_goal;            // the UI's: s_next->bits or s_fine->bits
static atomic_uint s_updates, s_errors, s_cleans;
static atomic_bool s_powered;

#ifdef T5_SCAN_LOG
// Calibration builds: when each scan, power change and frame happened, for the t5scans command.
#include <pbl_arch_cycle.h>
struct scan_rec {
  uint32_t ms;      // uptime at the start
  uint32_t cycles;  // CPU cycles it took (S, P), or 0
  char kind;        // S scan, P panel power on, O power off, U frame handed over, changed
};
#define LOG_N 4096
static struct scan_rec *s_log, *s_scan_log;  // from core 0, from the scanner
static atomic_uint s_log_n, s_scan_log_n;
static uint64_t s_scan_clock;  // cycles: the uptime when the scanner started, plus its own count
static uint32_t s_scan_start;
static void prv_log(char kind, uint32_t ms, uint32_t cycles) {
  unsigned i = s_log_n;
  if (s_log && i < LOG_N) {
    s_log[i] = (struct scan_rec){ms, cycles, kind};
    s_log_n = i + 1;
  }
}
// D and L: touch down and lift, from drivers/touch/touch.c
void t5_scan_log(char kind, uint32_t cycles) {
  prv_log(kind, pbl_uptime_ms(), cycles);
}
#else
#define prv_log(kind, ms, cycles) ((void)0)
#endif

PBL_SECTION_RAM void t5_frame_begin(void) {
  if (s_asked) {
    s_drive = s_ask;
    s_quiet = 0;
    s_mode = s_drive.mode;
    s_asked = false;
  }
  s_moving = false;
#ifdef T5_SCAN_LOG
  const uint32_t now = arch_cycle_get_32();
  if (s_scan_start)
    s_scan_clock += now - s_scan_start;
  s_scan_start = now;
#endif
}

PBL_SECTION_RAM void t5_frame_end(void) {
#ifdef T5_SCAN_LOG
  const unsigned n = s_scan_log_n;
  if (n < LOG_N) {
    s_scan_log[n].ms = s_scan_clock >> 8;
    s_scan_log[n].cycles = arch_cycle_get_32() - s_scan_start;
    s_scan_log[n].kind = s_drive.mode == WASH ? 'W' : s_drive.mode == CORRECT ? 'C' : 'S';
    s_scan_log_n = n + 1;
  }
#endif
  if (s_drive.mode == WASH) {
    if (!--s_drive.arg)
      s_drive.mode = MOVE;
  } else if (s_drive.mode == CORRECT) {
    if (++s_drive.arg == 0 || s_drive.arg == 3)
      s_drive.mode = MOVE;
  } else {
    s_drive.mode = MOVE;
  }
  s_quiet = s_moving ? 0 : s_quiet + 1;
  s_mode = s_drive.mode;
  s_scans = s_scans + 1;
}

static PBL_ALWAYS_INLINE void prv_put(struct t5_row *out, bool msb, int i, uint32_t black, uint32_t white) {
#ifdef CONFIG_SOC_POSIX
  out->black[i] = black;
  out->white[i] = white;
#else
  const uint16_t *to = t5_spread[msb];
  out->out[i][0] = to[black & 255] | to[white & 255] << 1 |
                   (to[black >> 8 & 255] | to[white >> 8 & 255] << 1) << 16;
  out->out[i][1] = to[black >> 16 & 255] | to[white >> 16 & 255] << 1 |
                   (to[black >> 24] | to[white >> 24] << 1) << 16;
#endif
}
static PBL_ALWAYS_INLINE void prv_rest(struct t5_row *out, int i) {
#ifdef CONFIG_SOC_POSIX
  out->black[i] = out->white[i] = 0;
#else
  out->out[i][0] = out->out[i][1] = 0;
#endif
}

// One gate's row, about 20 us to do it in. Runs on core 1: no kernel calls, and nothing from flash
// (memset() is there).
PBL_SECTION_RAM bool t5_prepare(int gate, struct t5_row *out) {
  const int row = gate * T5_WORDS;
  uint32_t *ink = s_ink + row;
  uint8_t *left = s_left + row;
  const enum drive_mode mode = s_drive.mode;
  const bool msb = s_drive.msb;
  if (mode == WASH || mode == SCRUB) {
    const int from = mode == WASH ? 0 : 6, end = mode == WASH ? T5_WORDS : 24, phase = s_drive.arg;
    for (int i = 0; i < T5_WORDS; ++i) {
      prv_rest(out, i);
      if (i < from || i >= end)
        continue;
      if (phase > 2)
        prv_put(out, msb, i, phase > 12 ? UINT32_MAX : 0, phase > 12 ? 0 : UINT32_MAX);
      if (phase == 1) {
        ink[i] = 0;
        left[i] = 0;
      }
    }
    return msb;
  }
  if (mode == PHASE) {
    const uint32_t *black, *white;
    t5_lab_phase_row(s_drive.arg, gate, &black, &white);
    for (int i = 0; i < T5_WORDS; ++i)
      if (i >= 6 && i < 22)
        prv_put(out, false, i, black[i - 6], white[i - 6]);
      else
        prv_rest(out, i);
    return false;
  }
  const uint32_t *goal = s_drive.goal ? s_drive.goal + row : nullptr;
  uint32_t *active = s_active + row;
  struct t5_planes *planes = s_planes + row;
  const unsigned depth = s_drive.depth;
  uint32_t any = 0;
  if (mode == CORRECT) {
    // Pixels with a grey pulse to go stay as they are, the others move meanwhile
    const uint32_t *held = s_fine->grey[0] + row;
    const uint32_t *pulse = s_fine->grey[__builtin_abs(s_drive.arg) - 1] + row;
    for (int i = 0; i < T5_WORDS; ++i) {
      const uint32_t target = goal[i] ^ ((goal[i] ^ ink[i]) & held[i]);
      const uint32_t move = t5_step(ink + i, left + i, active + i, planes + i, target, depth);
      const uint32_t dark = s_drive.arg > 0 ? ~ink[i] : ink[i];
      any |= move;
      prv_put(out, msb, i, (move & ink[i]) | (dark & pulse[i]), (move & ~ink[i]) | (~dark & pulse[i]));
    }
  } else {
    for (int i = 0; i < T5_WORDS; ++i) {
      const uint32_t target = goal ? goal[i] : 0;
      if (target == ink[i] && !left[i]) {
        prv_rest(out, i);
        continue;
      }
      const uint32_t move = t5_step(ink + i, left + i, active + i, planes + i, target, depth);
      any |= move;
      prv_put(out, msb, i, move & ink[i], move & ~ink[i]);
    }
  }
  s_moving |= any != 0;
  return msb;
}

unsigned t5_scans(void) {
  return s_scans;
}

static void prv_unpack(int y, uint8_t *ink) {
  const uint8_t *mono = s_next->mono[y], *levels = s_next->detail[y] ? s_next->levels[y] : nullptr;
  for (int x = 0; x < 480; x++) {
    unsigned level = levels ? (levels[x / 4] >> (2 * (x % 4))) & 3 : 0;
    ink[x] = level ? level : (mono[x / 8] >> (x % 8)) & 1 ? 0 : 3;
  }
}

// Called once the UI is idle, below the apps' priority, into s_fine. Release
// the input lock between strips so a finger can interrupt the conversion.
// No strip reaches the panel until the whole pass has succeeded.
static bool prv_refine(void) {
  uint8_t inks[2][480];
  int have = -1;
  const int8_t *noise = t5_noise();
  unsigned tones = 0, count = 0;
  for (int y = 0; y < T5_H; y += 32) {
    if (y) {
      pbl_mutex_unlock(&s_lock);
      pbl_mutex_lock(&s_lock, PBL_FOREVER);
      if (s_pending || s_touched || s_lab_dirty || !s_enabled || s_clean)
        return false;
      have = -1;  // the compositor may have sent new detail
    }
    uint32_t dark[T5_W] = {0}, first[T5_W] = {0}, second[T5_W] = {0};
    for (int bit = 0; bit < 32; bit++) {
      int py = y + bit, sy = py * 5 / 6;
      int dy = py * 5 % 6 - 1;
      if (dy < 0)
        dy = 0;
      if (sy != have) {
        if (sy != have + 1 || have < 0)
          prv_unpack(sy, inks[sy & 1]);
        if (sy + 1 < 800)
          prv_unpack(sy + 1, inks[~sy & 1]);
        have = sy;
      }
      const uint8_t *row = inks[sy & 1], *next = dy ? inks[~sy & 1] : row;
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
      s_fine->bits[i] = dark[x];
      s_fine->grey[0][i] = first[x];
      s_fine->grey[1][i] = second[x];
    }
  }
  s_tones = __builtin_popcount(tones);
  s_graded = count;
  ++s_refines;
  return true;
}

// The scanner can take up to a scan to answer
static void prv_ask(struct drive drive) {
  while (s_asked && !t5_failed())
    pbl_sleep_ms(1);
  s_ask = drive;
  s_asked = true;
}
static void prv_taken(void) {
  while (s_asked && !t5_failed())
    pbl_sleep_ms(1);
}
static void prv_done(void) {
  while ((s_asked || s_mode != MOVE) && !t5_failed())
    pbl_sleep_ms(1);
}
static void prv_wash(const uint32_t *goal, bool msb) {
  prv_ask((struct drive){.goal = goal, .depth = 10, .msb = msb, .mode = WASH, .arg = 22});
  prv_done();
  s_corrected = 0;
  ++s_cleans;
}
static void prv_aim(const uint32_t *goal) {
  if (s_corrected)
    prv_ask((struct drive){
      .goal = goal, .depth = 10, .mode = CORRECT, .arg = -(int)s_corrected});
  else
    prv_ask((struct drive){.goal = goal, .depth = 10});
  s_corrected = 0;
  s_goal = goal;
  prv_done();
}

// The grey pass, with the lock. Any input ends it before a pulse of it is on the panel.
static void prv_shade(void) {
#ifdef T5_SCAN_LOG
  uint32_t r0 = arch_cycle_get_32(), rms = pbl_uptime_ms();
#endif
  s_refine = s_touched = false;
  pbl_thread_prio_set(&s_thread, CONFIG_APP_THREAD_PRIO - 1);
  const bool fined = prv_refine();
  pbl_thread_prio_set(&s_thread, CONFIG_KERNEL_MAIN_THREAD_PRIO);
  s_refine |= !fined;
  prv_log(fined ? 'R' : 'r', rms, arch_cycle_get_32() - r0);
  pbl_mutex_unlock(&s_lock);
  if (!fined)
    return;
  prv_aim(s_fine->bits);
  prv_log('G', pbl_uptime_ms(), 0);
  while (s_quiet < 3 && !s_pending && !s_touched && !t5_failed())
    pbl_sleep_ms(1);
  if (s_pending || s_touched) {
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    s_refine = true;
    pbl_mutex_unlock(&s_lock);
    prv_aim(s_next->bits);
  } else if (s_graded) {
    prv_ask((struct drive){.goal = s_goal, .depth = 10, .mode = CORRECT, .arg = 1});
    s_corrected = 2;
    prv_done();
  }
}

// Panel on, scanner running: until there has been nothing to do for a while
static void prv_show(bool *wash) {
  static bool lab;
  uint64_t last = pbl_uptime_ms();
  while (!t5_failed()) {
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    if (!s_enabled) {
      pbl_mutex_unlock(&s_lock);
      return;
    }
    const uint64_t now = pbl_uptime_ms();
    const int tab = t5_lab_tab();
    const bool draw = tab >= 0 && (t5_lab_tick() || s_lab_dirty);
    *wash |= t5_lab_wash() || lab != (tab >= 0) || (s_clean && tab < 0);
    s_refine |= lab && tab < 0 && s_quality != T5_MONO;  // the UI may not draw again by itself
    lab = tab >= 0;
    s_clean &= lab;
    s_lab_dirty &= lab;
    if (*wash) {
      pbl_mutex_unlock(&s_lock);
      s_goal = s_next->bits;
      if (tab == 5) {  // between playback scenes: ink off, the wash, then a white panel for a while
        prv_ask((struct drive){.depth = 10, .msb = true});
        prv_taken();
        while (s_quiet < 2 && !t5_failed())
          pbl_sleep_ms(1);
      }
      prv_wash(lab ? nullptr : s_goal, lab);
      if (tab == 5) {
        const unsigned from = s_scans;
        while (s_scans - from < 27 && !t5_failed())
          pbl_sleep_ms(1);
      }
      *wash = false;
      last = pbl_uptime_ms();
      continue;
    }
    if (draw) {
      struct drive drive = {.goal = s_back, .msb = true};
      const bool drawn = t5_lab_render(s_back, &drive.depth);
      if (!drawn)
        drive.goal = s_front;
      if (t5_lab_phase() >= 0) {
        drive.mode = PHASE;
        drive.arg = t5_lab_phase();
      } else if (t5_lab_scrub()) {
        drive.mode = SCRUB;
        drive.arg = t5_lab_scrub();
      }
      s_lab_dirty = false;
      pbl_mutex_unlock(&s_lock);
      prv_ask(drive);
      prv_taken();
      if (drawn) {
        s_back = s_front;
        s_front = (uint32_t *)drive.goal;
      }
      last = pbl_uptime_ms();
      prv_log('F', last, 0);
      continue;
    }
    if (!lab && s_pending) {
      s_pending = false;
      s_refine = s_quality != T5_MONO;
      if (!s_refine) {
        s_tones = 2;
        s_graded = 0;
      }
      pbl_mutex_unlock(&s_lock);
      if (s_goal != s_next->bits)
        prv_aim(s_next->bits);
      last = now;
      continue;
    }
    if (!lab && s_refine && now >= s_refine_at) {
      if (s_goal != s_next->bits) {  // off s_fine before it is written again
        pbl_mutex_unlock(&s_lock);
        prv_aim(s_next->bits);
      } else {
        prv_shade();
      }
      last = pbl_uptime_ms();
      continue;
    }
    const uint64_t until = !lab && s_refine ? s_refine_at : last + SLEEP_MS;
    pbl_mutex_unlock(&s_lock);
    if (now >= until && s_quiet)
      return;
    // The keyboard's timers need a look at least once a scan
    const unsigned wait = now >= until ? 1 : until - now;
    pbl_sem_take(&s_wake, PBL_MSEC(tab == 0 && wait > 12 ? 12 : wait));
  }
}

static void prv_worker(void *unused) {
  bool wash = true;  // what the panel shows is unknown
  for (;;) {
    pbl_sem_take(&s_wake, PBL_FOREVER);
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    // A wake left from work that was done while the panel was on
    const bool start = s_enabled && (wash || s_pending || s_refine || s_clean || s_lab_dirty);
    pbl_mutex_unlock(&s_lock);
    if (!start)
      continue;
#ifdef T5_SCAN_LOG
    uint32_t c0 = arch_cycle_get_32(), ms = pbl_uptime_ms();
#endif
    bool failed = t5_power(true) != 0;
    prv_log('P', ms, arch_cycle_get_32() - c0);
    if (!failed) {
      s_powered = true;
#ifdef T5_SCAN_LOG
      s_scan_clock = pbl_uptime_ms() * 240000ULL;
      s_scan_start = 0;
#endif
      if (wash) {  // a scan that failed can leave its request behind
        s_asked = false;
        s_drive = (struct drive){.depth = 10};
      }
      t5_run(true);
      prv_show(&wash);
      t5_run(false);
      failed = t5_failed();
    }
    prv_log('O', pbl_uptime_ms(), 0);
    failed |= t5_power(false) != 0;
    s_powered = false;
    s_errors += failed;
    wash |= failed;
  }
}

static void prv_blank(void) {
  memset(s_next, 0, sizeof *s_next);
  memset(s_next->mono, 255, sizeof s_next->mono);
}

// With the lock: something to do, and a grey pass running below the apps should see it and stop
static void prv_wake(void) {
  pbl_thread_prio_set(&s_thread, CONFIG_KERNEL_MAIN_THREAD_PRIO);
  pbl_sem_give(&s_wake);
}

static int prv_init(const struct pbl_display *disp) {
#ifdef CONFIG_SOC_POSIX
  t5_sim_init();
#else
  int ret = t5_bus_init(((const struct t5_device *)disp)->io);
  if (ret)
    return ret;
#endif
  s_active = pbl_psram_alloc(T5_COUNT * sizeof(*s_active));
  s_planes = pbl_psram_alloc(T5_COUNT * sizeof(*s_planes));
  s_front = pbl_psram_alloc(T5_COUNT * sizeof(*s_front));
  s_back = pbl_psram_alloc(T5_COUNT * sizeof(*s_back));
  s_next = pbl_psram_alloc(sizeof *s_next);
  s_fine = pbl_psram_alloc(sizeof *s_fine);
  if (!s_active || !s_planes || !s_front || !s_back || !s_next || !s_fine)
    return -ENOMEM;
  if (!t5_lab_init())
    return -ENOMEM;
  prv_blank();
  memset(s_left, 0, sizeof s_left);
#ifdef T5_SCAN_LOG
  s_log = pbl_psram_alloc(LOG_N * sizeof(*s_log));
  s_scan_log = pbl_psram_alloc(LOG_N * sizeof(*s_scan_log));
  if (!s_log || !s_scan_log)
    return -ENOMEM;
#endif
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
  prv_wake();
  pbl_mutex_unlock(&s_lock);
  return 0;
}
static int prv_disable(const struct pbl_display *disp) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_enabled = false;
  prv_wake();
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
  const bool later = buf->detail && buf->detail->prepare_grey;
#ifdef T5_SCAN_LOG
  uint32_t u0 = arch_cycle_get_32(), ums = pbl_uptime_ms(), urows = 0;
#endif
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  bool changed = false, shade = false;
  uint16_t blocks[T5_WORDS] = {0};  // to convert: 32 columns of the page a bit, 32 panel rows a word
  for (unsigned y = y0; y <= y1; ++y) {
    // Work on what differs: comparing a row costs far less than converting it
    const uint32_t *src = (const uint32_t *)(buf->data + buf->pitch * y);
    uint32_t *mono = (uint32_t *)s_next->mono[y];
    unsigned words = 0;
    for (unsigned w = 0; w < 15; w++)
      if (src[w] != mono[w]) {
        mono[w] = src[w];
        words |= PBL_BIT(w);
      }
    const bool dirty = words != 0;
    blocks[(y * 6 + 4) / 5 / 32] |= words;
    blocks[((y + 1) * 6 - 1) / 5 / 32] |= words;
#ifdef T5_SCAN_LOG
    urows += dirty;
#endif
    changed |= dirty;
    // Grey comes in a pass of its own once the UI is idle. Until then a row that did not change
    // keeps the grey it has, unless this frame has none to come.
    uint8_t levels[120];
    const bool detail = grey && buf->detail->row(buf->detail, y, levels);
    if (grey ? detail != s_next->detail[y] || (detail && memcmp(levels, s_next->levels[y], 120))
             : s_next->detail[y] && (dirty || !later)) {
      s_next->detail[y] = detail;
      if (detail)
        memcpy(s_next->levels[y], levels, sizeof levels);
      shade = true;
    }
  }
  // Down the page first: a block's 36 gates stay in the cache
  for (unsigned w = 0; changed && w < 15; ++w)
    for (unsigned block = 0; block < T5_WORDS; ++block)
      if (blocks[block] & PBL_BIT(w))
        t5_convert(s_next->bits, buf->data, buf->pitch, w, block);
  if (!grey && !later)  // no pass to come: rows this frame does not cover lose their grey too
    for (unsigned y = 0; y < 800; ++y)
      if (s_next->detail[y]) {
        s_next->detail[y] = false;
        shade = true;
      }
  ++s_updates;
  if (changed) {   // U: cycles spent converting; then u: rows y0..y1 given << 16 | rows changed
    prv_log('U', ums, arch_cycle_get_32() - u0);
    prv_log('u', (y1 - y0 + 1) << 16 | urows, 0);
  } else {
    prv_log('n', ums, arch_cycle_get_32() - u0);
  }
  if (changed)
    s_pending = true;
  s_refine |= shade && s_quality != T5_MONO;
  s_refine_at = pbl_uptime_ms() + (grey ? 0 : GREY_IDLE_MS);
  if ((s_pending || s_refine) && t5_lab_tab() < 0)
    prv_wake();
  pbl_mutex_unlock(&s_lock);
  pbl_display_complete(disp, 0);
  return 0;
}
static int prv_clear(const struct pbl_display *d) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  prv_blank();
  s_clean = t5_lab_tab() < 0;
  s_pending = true;
  prv_wake();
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
    prv_wake();
  } else if (f.count) {
    s_touched = true;  // whatever it does, the page is about to change: no grey now
    s_refine_at = PBL_MAX(s_refine_at, pbl_uptime_ms() + GREY_IDLE_MS);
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
    prv_wake();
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
      prv_wake();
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
      prv_wake();
  }
  pbl_mutex_unlock(&s_lock);
}

void t5_refresh(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  s_clean = s_pending = true;
  prv_wake();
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
                  "ED047TC1 540x960 scans=%u updates=%u errors=%u clean=%u powered=%u",
                  (unsigned)s_scans, (unsigned)s_updates, (unsigned)s_errors, (unsigned)s_cleans,
                  (unsigned)s_powered);
  t5_lab_report(sh);
  return 0;
}
PBL_SHELL_CMD_REGISTER(t5ink, nullptr, "T5 panel counters", prv_status);
#ifdef T5_SCAN_LOG
static int prv_scans(const struct pbl_shell *sh, size_t argc, char **argv) {
  const unsigned n = PBL_MIN(s_log_n, LOG_N), m = PBL_MIN(s_scan_log_n, LOG_N);
  pbl_shell_print(sh, "t5scans %u records, now %u ms: kind, uptime ms, cycles", n + m,
                  (unsigned)pbl_uptime_ms());
  for (unsigned i = 0, j = 0; i < n || j < m;) {
    const unsigned at = j < m ? ((uint64_t)s_scan_log[j].ms << 8) / 240000U : 0;
    if (j == m || (i < n && s_log[i].ms <= at)) {
      pbl_shell_print(sh, "%c %u %u", s_log[i].kind, (unsigned)s_log[i].ms,
                      (unsigned)s_log[i].cycles);
      ++i;
    } else {
      pbl_shell_print(sh, "%c %u %u", s_scan_log[j].kind, at, (unsigned)s_scan_log[j].cycles);
      ++j;
    }
  }
  pbl_shell_print(sh, "t5scans end");
  s_log_n = 0;
  s_scan_log_n = 0;
  return 0;
}
PBL_SHELL_CMD_REGISTER(t5scans, nullptr, "Print and clear the scan log", prv_scans);
#endif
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
    prv_wake();
  }
  pbl_mutex_unlock(&s_lock);
  return grab[home];
}
