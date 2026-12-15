/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include "../sdl/display_sdl_bottom.h"

#include <errno.h>
#include <string.h>

#include <pbl/drivers/display/ssd1677.h>
#include <pbl/drivers/display/uc8279_sim.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/spi.h>
#include <pbl/kernel/time.h>
#include <pbl/shell/shell.h>
#include <pbl/util/math.h>
#include <pbl/util/size.h>

// The controller addresses 800 sources by 600 gates; the glass shows the 480 gates from 120
#define SOURCES       800U
#define GATES         600U
#define ROW_BYTES     (SOURCES / 8U)
#define GATE_OFFSET   120U
#define VISIBLE_GATES 480U
// As mounted in the reader: 480 wide, 800 tall
#define VIEW_WIDTH  VISIBLE_GATES
#define VIEW_HEIGHT SOURCES

// Frames of drive that take the ink from one end to the other
#define INK_FULL 12

#define LUT_MAX 49U

enum {
  PIN_DC,
  PIN_RESET,
  PIN_BUSY,
  PIN_CS,
  PIN_COUNT
};

enum {
  CMD_PSR = 0x00,
  CMD_POF = 0x02,
  CMD_PON = 0x04,
  CMD_DTM1 = 0x10,
  CMD_DRF = 0x12,
  CMD_DTM2 = 0x13,
  CMD_LUT = 0x20,
  CMD_PLL = 0x30,
  CMD_CDI = 0x50,
  CMD_PTL = 0x90,
  CMD_PTIN = 0x91,
  CMD_PTOUT = 0x92,
};

static struct {
  bool pins[PIN_COUNT];
  uint8_t cmd;
  uint32_t count;
  uint8_t psr[2];
  uint8_t pll;
  uint8_t cdi;
  bool powered;
  bool partial;
  bool window_set;
  uint8_t ptl[9];
  // Bytes x0..x1 of gates y0..y1
  uint16_t x0, x1, y0, y1;
  uint8_t lut[5][LUT_MAX];
  uint8_t lut_len[5];
  uint64_t busy_until_ms;
  // What the driver did
  uint32_t full_refreshes;
  uint32_t full_scrubs;
  uint32_t partial_refreshes;
  uint32_t scans;
  uint32_t scan_frames;
  uint32_t plane_bytes;
  uint64_t busy_ms;
  // What a controller does not forgive
  uint32_t busy_violations;
  uint32_t unpowered_refreshes;
  uint32_t missing_tables;
  uint32_t missing_windows;
  uint32_t driven_while_held;
} s_sim;

// 1 = white
static uint8_t s_old[ROW_BYTES * GATES];
static uint8_t s_new[ROW_BYTES * GATES];
// 0 white to INK_FULL black, per visible pixel
static int8_t s_ink[SOURCES * VISIBLE_GATES];
static uint8_t s_view[VIEW_WIDTH * VIEW_HEIGHT];

static bool prv_busy(void) {
  return (uint64_t)pbl_uptime_ms() < s_sim.busy_until_ms;
}

static void prv_start_busy(uint32_t ms) {
  s_sim.busy_until_ms = (uint64_t)pbl_uptime_ms() + ms;
  s_sim.busy_ms += ms;
}

// The ink as the panel is mounted in the reader, in the window's four tones
static void prv_show(void) {
  static const uint8_t tones[4] = {0xffU, 0xeaU, 0xd5U, 0xc0U};
  for (unsigned y = 0; y < VIEW_HEIGHT; y++) {
    for (unsigned x = 0; x < VIEW_WIDTH; x++) {
      int ink = s_ink[(VISIBLE_GATES - 1U - x) * SOURCES + y];
      // Round half steps toward the middle so equal pulses off either rail yield grey.
      const int bias = ink > INK_FULL / 2 ? INK_FULL / 2 - 1 : INK_FULL / 2;
      s_view[y * VIEW_WIDTH + x] = tones[(ink * 3 + bias) / INK_FULL];
    }
  }
  display_sdl_bottom_update(s_view);
}

static bool prv_bit(const uint8_t *plane, unsigned gate, unsigned x) {
  return (plane[gate * ROW_BYTES + x / 8U] >> (7U - x % 8U)) & 1U;
}

static unsigned prv_frame_ms(void) {
  return s_sim.pll == 0x0fU ? 5U : 7U;
}

// One refresh: the waveform of each pixel's cell, over the window
static void prv_refresh(void) {
  bool reg = (s_sim.psr[0] & 0x20U) != 0U;
  unsigned gate0 = 0, gate1 = GATES - 1U, x0 = 0, x1 = SOURCES - 1U;
  unsigned frames = 0;
  bool all_transition = true;

  if (!s_sim.powered) {
    s_sim.unpowered_refreshes++;
    return;
  }
  if (s_sim.partial) {
    if (!s_sim.window_set) {
      // Without PTL the partial refresh scans and draws nothing
      s_sim.missing_windows++;
      prv_start_busy(300);
      return;
    }
    gate0 = s_sim.y0;
    gate1 = s_sim.y1;
    x0 = s_sim.x0 * 8U;
    x1 = s_sim.x1 * 8U + 7U;
  }
  if (reg) {
    for (unsigned i = 0; i < 5; i++) {
      if (s_sim.lut_len[i] == 0U) {
        s_sim.missing_tables++;
        return;
      }
    }
    for (unsigned group = 0; group + 7U <= s_sim.lut_len[0]; group += 7U) {
      for (unsigned phase = 1; phase <= 4; phase++) {
        frames += s_sim.lut[0][group + phase] & 0x3fU;
      }
    }
  }

  for (unsigned gate = PBL_MAX(gate0, GATE_OFFSET); gate <= gate1 && gate < GATES; gate++) {
    for (unsigned x = x0; x <= x1; x++) {
      bool was_white = prv_bit(s_old, gate, x);
      bool white = prv_bit(s_new, gate, x);
      int8_t *ink = &s_ink[(gate - GATE_OFFSET) * SOURCES + x];
      if (!reg) {
        // The panel's own waveforms: the clean one draws every pixel, the differential one
        // those that change, each to its end
        all_transition &= was_white != white;
        if (!s_sim.partial || was_white != white) {
          *ink = white ? 0 : INK_FULL;
        }
        continue;
      }
      const uint8_t *table = s_sim.lut[was_white == white ? (white ? 1 : 4) : (white ? 2 : 3)];
      int level = *ink;
      for (unsigned group = 0; group + 7U <= LUT_MAX; group += 7U) {
        for (unsigned phase = 1; phase <= 4; phase++) {
          int n = table[group + phase] & 0x3fU;
          unsigned rail = table[group + phase] >> 6;
          if (rail == 0U || n == 0) {
            continue;
          }
          if (was_white == white) {
            s_sim.driven_while_held++;
          }
          level += rail == 1U ? n : -n;
        }
      }
      *ink = (int8_t)PBL_CLAMP(level, 0, INK_FULL);
    }
  }

  if (reg) {
    s_sim.scans++;
    s_sim.scan_frames += frames;
    prv_start_busy(3U + frames * prv_frame_ms());
  } else if (s_sim.partial) {
    s_sim.partial_refreshes++;
    prv_start_busy(280);
  } else {
    s_sim.full_refreshes++;
    s_sim.full_scrubs += all_transition;
    prv_start_busy(1400);
  }
  prv_show();
}

static void prv_command(uint8_t cmd) {
  s_sim.cmd = cmd;
  s_sim.count = 0;
  switch (cmd) {
    case CMD_PON:
      // Power on reloads the panel's own setting: its built-in waveforms
      s_sim.powered = true;
      s_sim.psr[0] &= (uint8_t)~0x20U;
      prv_start_busy(40);
      break;
    case CMD_POF:
      s_sim.powered = false;
      prv_start_busy(20);
      break;
    case CMD_PTIN:
      s_sim.partial = true;
      break;
    case CMD_PTOUT:
      s_sim.partial = false;
      s_sim.window_set = false;
      break;
    case CMD_DRF:
      prv_refresh();
      break;
    default:
      if (cmd >= CMD_LUT && cmd < CMD_LUT + 5U) {
        s_sim.lut_len[cmd - CMD_LUT] = 0;
        memset(s_sim.lut[cmd - CMD_LUT], 0, LUT_MAX);
      }
      break;
  }
}

static void prv_plane_byte(uint8_t *plane, uint8_t value) {
  unsigned x0 = s_sim.partial && s_sim.window_set ? s_sim.x0 : 0U;
  unsigned x1 = s_sim.partial && s_sim.window_set ? s_sim.x1 : ROW_BYTES - 1U;
  unsigned y0 = s_sim.partial && s_sim.window_set ? s_sim.y0 : 0U;
  unsigned y1 = s_sim.partial && s_sim.window_set ? s_sim.y1 : GATES - 1U;
  unsigned width = x1 - x0 + 1U;
  unsigned gate = y0 + s_sim.count / width;

  if (gate <= y1) {
    plane[gate * ROW_BYTES + x0 + s_sim.count % width] = value;
    s_sim.plane_bytes++;
  }
}

static void prv_data(uint8_t value) {
  switch (s_sim.cmd) {
    case CMD_PSR:
      if (s_sim.count < 2U) {
        s_sim.psr[s_sim.count] = value;
      }
      break;
    case CMD_PLL:
      s_sim.pll = value;
      break;
    case CMD_CDI:
      s_sim.cdi = value;
      break;
    case CMD_PTL:
      if (s_sim.count < sizeof(s_sim.ptl)) {
        s_sim.ptl[s_sim.count] = value;
      }
      if (s_sim.count == sizeof(s_sim.ptl) - 1U) {
        const uint8_t *p = s_sim.ptl;
        s_sim.x0 = (uint16_t)(((p[0] << 8) | p[1]) / 8U);
        s_sim.x1 = (uint16_t)(((p[2] << 8) | p[3]) / 8U);
        s_sim.y0 = (uint16_t)((p[4] << 8) | p[5]);
        s_sim.y1 = (uint16_t)((p[6] << 8) | p[7]);
        s_sim.window_set = s_sim.x0 <= s_sim.x1 && s_sim.x1 < ROW_BYTES && s_sim.y0 <= s_sim.y1 &&
                           s_sim.y1 < GATES;
      }
      break;
    case CMD_DTM1:
      prv_plane_byte(s_old, value);
      break;
    case CMD_DTM2:
      prv_plane_byte(s_new, value);
      break;
    default:
      if (s_sim.cmd >= CMD_LUT && s_sim.cmd < CMD_LUT + 5U && s_sim.count < LUT_MAX) {
        s_sim.lut[s_sim.cmd - CMD_LUT][s_sim.count] = value;
        s_sim.lut_len[s_sim.cmd - CMD_LUT] = (uint8_t)(s_sim.count + 1U);
      }
      break;
  }
  s_sim.count++;
}

// --- the bus and the lines the driver sees -------------------------------------------------

static int prv_gpio_configure(const struct pbl_gpio_port *port, uint8_t pin, uint32_t flags) {
  if (flags & PBL_GPIO_OUTPUT) {
    s_sim.pins[pin] = (flags & PBL_GPIO_OUTPUT_INIT_HIGH) != 0U;
  }
  return 0;
}

static int prv_gpio_get(const struct pbl_gpio_port *port, uint8_t pin) {
  // BUSY_N is low while the controller works
  return pin == PIN_BUSY ? !prv_busy() : s_sim.pins[pin];
}

static int prv_gpio_set(const struct pbl_gpio_port *port, uint8_t pin, bool level) {
  s_sim.pins[pin] = level;
  return 0;
}

static const struct pbl_gpio_port_ops s_gpio_ops = {
  .configure = prv_gpio_configure,
  .get = prv_gpio_get,
  .set = prv_gpio_set,
};

static int prv_gpio_init(const struct pbl_device *dev) {
  return 0;
}

PBL_DEVICE_STATE_DEFINE(s_sim_gpio);
static const struct pbl_gpio_port s_sim_gpio = PBL_GPIO_PORT_INIT(
    s_sim_gpio, "epd-gpio", prv_gpio_init, nullptr, &s_gpio_ops, PIN_COUNT, nullptr);
PBL_DEVICE_REGISTER(s_sim_gpio, &s_sim_gpio.dev);

static int prv_spi_init(const struct pbl_spi_bus *bus) {
  // The glass comes up white, as the planes
  memset(s_old, 0xff, sizeof(s_old));
  memset(s_new, 0xff, sizeof(s_new));
  display_sdl_bottom_set_geometry(VIEW_WIDTH, VIEW_HEIGHT, nullptr);
  prv_show();
  return 0;
}

static int prv_spi_configure(const struct pbl_spi_bus *bus, const struct pbl_spi_dev *dev) {
  return 0;
}

static void prv_spi_enable(const struct pbl_spi_bus *bus) {
}

static int prv_spi_start(const struct pbl_spi_bus *bus, const struct pbl_spi_xfer *xfer) {
  const uint8_t *tx = xfer->tx_buf;
  if (prv_busy()) {
    s_sim.busy_violations++;
  }
  for (uint32_t i = 0; tx != nullptr && i < xfer->len; i++) {
    if (s_sim.pins[PIN_DC]) {
      prv_data(tx[i]);
    } else {
      prv_command(tx[i]);
    }
  }
  pbl_spi_bus_complete(bus, 0);
  return 0;
}

static const struct pbl_spi_bus_ops s_spi_ops = {
  .init = prv_spi_init,
  .configure = prv_spi_configure,
  .enable = prv_spi_enable,
  .disable = prv_spi_enable,
  .start = prv_spi_start,
};

PBL_SPI_BUS_STATE_DEFINE(s_sim_spi, PBL_GPIO(&s_sim_gpio, PIN_CS, 0));
static const struct pbl_spi_bus s_sim_spi =
    PBL_SPI_BUS_INIT(s_sim_spi, "epd-spi", nullptr, &s_spi_ops);
PBL_DEVICE_REGISTER(s_sim_spi, &s_sim_spi.dev);

// The X4 Pro's display node: 480 x 800 at scale 1 on the 480 x 800 panel, turned 270 degrees
PBL_DISPLAY_SSD1677_DEFINE(pbl_display_uc8279_sim, "display", &s_sim_spi, 0, 16000000, 0U,
                           PBL_GPIO(&s_sim_gpio, PIN_DC, 0),
                           PBL_GPIO(&s_sim_gpio, PIN_RESET, PBL_GPIO_ACTIVE_LOW),
                           PBL_GPIO(&s_sim_gpio, PIN_BUSY, 0), 480, 800, 480, 800, 1, 270, 20, 3,
                           true, 34, 65, 168, 50, 10, true, 150, 15000);
PBL_DEVICE_DEPENDS(pbl_display_uc8279_sim, &pbl_display_uc8279_sim.dev, &s_sim_gpio.dev);

// --- what the model saw --------------------------------------------------------------------

// The reader's external RAM, for the code that takes its bulk state from it
static uint8_t s_psram[8U << 20];
static size_t s_psram_taken;

size_t pbl_psram_size(void) {
  return sizeof(s_psram);
}

size_t pbl_psram_free(void) {
  return sizeof(s_psram) - s_psram_taken;
}

void *pbl_psram_alloc(size_t size) {
  size = (size + 3U) & ~(size_t)3U;
  if (size == 0U || size > sizeof(s_psram) - s_psram_taken) {
    return nullptr;
  }
  void *mem = &s_psram[s_psram_taken];
  s_psram_taken += size;
  return mem;
}

static int prv_cmd_epdsim(const struct pbl_shell *sh, size_t argc, char **argv) {
  if (argc == 3 && strcmp(argv[1], "shot") == 0) {
    return display_sdl_bottom_save(argv[2]) == 0 ? 0 : -EIO;
  }
  if (argc == 2 && strcmp(argv[1], "reset") == 0) {
    s_sim.full_refreshes = s_sim.partial_refreshes = s_sim.scans = s_sim.scan_frames = 0;
    s_sim.full_scrubs = 0;
    s_sim.busy_violations = s_sim.unpowered_refreshes = 0;
    s_sim.missing_tables = s_sim.missing_windows = s_sim.driven_while_held = 0;
    s_sim.plane_bytes = 0;
    s_sim.busy_ms = 0;
    return 0;
  }
  if (argc != 1) {
    pbl_shell_error(sh, "epdsim [reset|shot FILE.bmp]");
    return -EINVAL;
  }

  // Settled: both planes agree, and every pixel's ink is at the end its plane bit names
  unsigned in_flight = 0, short_ink = 0;
  for (unsigned gate = GATE_OFFSET; gate < GATES; gate++) {
    for (unsigned x = 0; x < SOURCES; x++) {
      bool white = prv_bit(s_new, gate, x);
      in_flight += prv_bit(s_old, gate, x) != white;
      short_ink += s_ink[(gate - GATE_OFFSET) * SOURCES + x] != (white ? 0 : INK_FULL);
    }
  }
  pbl_shell_print(sh, "refreshes: %u clean, %u differential, %u scans of %u frames",
                  (unsigned)s_sim.full_refreshes, (unsigned)s_sim.partial_refreshes,
                  (unsigned)s_sim.scans, (unsigned)s_sim.scan_frames);
  pbl_shell_print(sh, "%u clean refreshes drove every visible pixel through a transition",
                  (unsigned)s_sim.full_scrubs);
  pbl_shell_print(sh, "plane bytes %u, busy %u ms, power %s", (unsigned)s_sim.plane_bytes,
                  (unsigned)s_sim.busy_ms, s_sim.powered ? "on" : "off");
  pbl_shell_print(sh, "pixels: %u with planes apart, %u short of their tone", in_flight, short_ink);
  pbl_shell_print(sh, "faults: %u busy, %u unpowered, %u tables, %u windows, %u held pixels driven",
                  (unsigned)s_sim.busy_violations, (unsigned)s_sim.unpowered_refreshes,
                  (unsigned)s_sim.missing_tables, (unsigned)s_sim.missing_windows,
                  (unsigned)s_sim.driven_while_held);
  return 0;
}

PBL_SHELL_CMD_REGISTER(epdsim, nullptr, "Simulated UC8279: refreshes, ink and faults",
                       prv_cmd_epdsim);
