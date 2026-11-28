/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>

#include <pbl/drivers/audio/a7682e.h>
#include <pbl/drivers/gpio.h>
#include <pbl/drivers/pinctrl/esp32c3.h>
#include <pbl/drivers/uart.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/sem.h>
#include <pbl/kernel/thread.h>
#include <pbl/kernel/time.h>
#include <pbl/logging/logging.h>
#include <pbl/util/bits.h>
#include <pbl/util/math.h>

#include <dt-bindings/pinctrl/esp32s3-pinctrl.h>

#define WAV_FILENAME "pbltest.wav"
#define WAV_UPLOAD   "c:/" WAV_FILENAME
#define MAX_WAV_SIZE (64U * 1024U)
#define MODEM_BAUD   115200U
#define IDLE_MS      20000U

PBL_LOG_MODULE_DECLARE(driver_audio, CONFIG_DRIVER_AUDIO_LOG_LEVEL);

// LilyGO's cellular daughterboard uses GPIOs 7–9 for modem controls.
extern const struct pbl_uart dt_uart1;
extern const struct pbl_gpio_port dt_gpio;
static const struct pbl_gpio s_power = PBL_GPIO(&dt_gpio, 41, 0);
static const struct pbl_gpio s_key = PBL_GPIO(&dt_gpio, 40, 0);
static const struct pbl_gpio s_dtr = PBL_GPIO(&dt_gpio, 8, 0);
static const struct pbl_gpio s_uart_tx = PBL_GPIO(&dt_gpio, 10, 0);
static const struct pbl_gpio s_uart_rx = PBL_GPIO(&dt_gpio, 11, 0);

PBL_PINCTRL_STATE_DEFINE(s_uart_pins, ESP32C3_PINCTRL,
                         ESP32S3_PINMUX(10, ESP32S3_NOSIG, ESP32S3_SIG_U1TXD),
                         ESP32S3_PINMUX(11, ESP32S3_SIG_U1RXD, ESP32S3_NOSIG));
static const struct pbl_pinctrl s_uart_pinctrl = PBL_PINCTRL(&s_uart_pins, nullptr, 0);

static PBL_MUTEX_DEFINE(s_lock);
static PBL_SEM_DEFINE(s_queued, 0, 1);
static struct pbl_thread s_worker;
PBL_THREAD_STACK_DEFINE(s_stack, 3072);
static bool s_started;
static bool s_keep_warm;

struct playback {
  const void *wav;
  size_t size;
  uint32_t clip_id;
  bool play;
  void (*done)(int, void *);
  void *context;
};

static struct playback s_playback;
static char s_rx[512];
static atomic_uint s_rx_count;

static void prv_rx(const struct pbl_uart *uart, uint8_t byte, void *arg) {
  const unsigned count = atomic_load_explicit(&s_rx_count, memory_order_relaxed);
  if (count < sizeof(s_rx) - 1) {
    s_rx[count] = byte;
    atomic_store_explicit(&s_rx_count, count + 1, memory_order_release);
  }
}

static void prv_reset_reply(void) {
  pbl_irq_lock();
  atomic_store_explicit(&s_rx_count, 0, memory_order_relaxed);
  pbl_irq_unlock();
}

static void prv_send(const void *data, size_t size) {
  const uint8_t *bytes = data;
  for (size_t offset = 0; offset < size;) {
    const size_t end = PBL_MIN(size, offset + 256);
    while (offset < end) {
      pbl_uart_poll_out(&dt_uart1, bytes[offset++]);
    }
    if (offset < size) {
      pbl_sleep_ms(1);
    }
  }
  pbl_uart_flush(&dt_uart1);
}

static void prv_read_reply(char response[sizeof(s_rx)]) {
  const unsigned count = atomic_load_explicit(&s_rx_count, memory_order_acquire);
  memcpy(response, s_rx, count);
  response[count] = '\0';
}

static int prv_wait(const char *expected, unsigned timeout_ms) {
  const uint64_t deadline = pbl_uptime_ms() + timeout_ms;
  char response[sizeof(s_rx)];
  do {
    prv_read_reply(response);
    if (strstr(response, expected)) {
      return 0;
    }
    if (strstr(response, "ERROR")) {
      return -EIO;
    }
    pbl_sleep_ms(10);
  } while (pbl_uptime_ms() < deadline);
  return -ETIMEDOUT;
}

static int prv_command(const char *command, const char *expected, unsigned timeout_ms) {
  prv_reset_reply();
  prv_send(command, strlen(command));
  return prv_wait(expected, timeout_ms);
}

static void prv_uart_clock(void) {
  // UART1 is clocked from the 40 MHz crystal, with no first-stage divider.
  const uintptr_t base = 0x60010000;
  pbl_modifyl(PBL_GENMASK(21, 0), (3U << 20) | PBL_BIT(22) | PBL_BIT(24) | PBL_BIT(25),
              base + 0x78);
  // 40 MHz / 115200 = 347 + 4/16.
  pbl_writel(347U | (4U << 20), base + 0x14);
  pbl_modifyl(0, PBL_BIT(31), base + 0x80);
}

static int prv_boot(void) {
  int ret = pbl_gpio_configure(&s_power, PBL_GPIO_OUTPUT_HIGH);
  if (ret == 0) {
    ret = pbl_gpio_configure(&s_key, PBL_GPIO_OUTPUT_LOW);
  }
  if (ret == 0) {
    ret = pbl_gpio_configure(&s_dtr, PBL_GPIO_OUTPUT_LOW);
  }
  if (ret != 0) {
    return ret;
  }

  pbl_sleep_ms(180);
  if (prv_command("AT\r", "\r\nOK", 160) == 0) {
    return 0;
  }
  (void)pbl_gpio_set_raw(&s_key, true);
  pbl_sleep_ms(100);
  (void)pbl_gpio_set_raw(&s_key, false);
  pbl_sleep_ms(2500);

  const uint64_t deadline = pbl_uptime_ms() + 10000;
  do {
    ret = prv_command("AT\r", "OK", 500);
    if (ret == 0) {
      return 0;
    }
  } while (pbl_uptime_ms() < deadline);
  PBL_LOG_WRN("A7682E probe read %u bytes", atomic_load(&s_rx_count));
  return ret;
}

static void prv_remove_clip(void) {
  if (prv_command("AT+FSCD=C:/\r", "\r\nOK", 1000) == 0) {
    (void)prv_command("AT+FSDEL=" WAV_FILENAME "\r", "\r\nOK", 1000);
  }
}

static void prv_max_output_gain(void) {
  char response[sizeof(s_rx)];
  // Gain is saved by the modem. Avoid writing its settings again when already at maximum.
  if (prv_command("AT+COUTGAIN?\r", "\r\nOK", 1000) == 0) {
    prv_read_reply(response);
    if (strstr(response, "+COUTGAIN: 7")) {
      return;
    }
  }
  const int ret = prv_command("AT+COUTGAIN=7\r", "\r\nOK", 1000);
  if (ret != 0) {
    PBL_LOG_WRN("A7682E could not set maximum output gain (%d)", ret);
  }
}

static int prv_power_on(void) {
  int ret = pbl_pinctrl_select_state(&s_uart_pinctrl, PBL_PINCTRL_STATE_DEFAULT);
  if (ret == 0) {
    ret = pbl_device_init(&dt_uart1.dev);
  }
  if (ret == 0) {
    ret = pbl_uart_configure(&dt_uart1, &(struct pbl_uart_config){.baudrate = MODEM_BAUD});
  }
  if (ret == 0) {
    ret = pbl_uart_rx_enable(&dt_uart1, prv_rx, nullptr);
  }
  if (ret != 0) {
    return ret;
  }

  prv_uart_clock();
  ret = prv_boot();
  if (ret == 0) {
    ret = prv_command("AT+CSDVC=3\r", "\r\nOK", 1000);
  }
  if (ret != 0) {
    PBL_LOG_WRN("A7682E did not initialize for audio (%d)", ret);
    return ret;
  }
  prv_max_output_gain();

  return 0;
}

static void prv_power_off(bool ready) {
  if (ready) {
    prv_remove_clip();
    (void)prv_command("AT+CPOF\r", "\r\nOK", 1000);
  }
  (void)pbl_uart_rx_disable(&dt_uart1);
  (void)pbl_gpio_set_raw(&s_power, false);
  (void)pbl_gpio_configure(&s_dtr, PBL_GPIO_INPUT);
  (void)pbl_gpio_configure(&s_key, PBL_GPIO_INPUT);
  (void)pbl_gpio_configure(&s_uart_tx, PBL_GPIO_INPUT | PBL_GPIO_PULL_DOWN);
  (void)pbl_gpio_configure(&s_uart_rx, PBL_GPIO_INPUT | PBL_GPIO_PULL_DOWN);
}

static int prv_upload(const struct playback *job) {
  prv_remove_clip();
  char command[64];
  snprintf(command, sizeof(command), "AT+CFTRANRX=\"" WAV_UPLOAD "\",%zu\r", job->size);
  int ret = prv_command(command, ">", 1500);
  if (ret == 0) {
    prv_reset_reply();
    prv_send(job->wav, job->size);
    ret = prv_wait("\r\nOK", 1500);
  }
  if (ret != 0) {
    PBL_LOG_WRN("A7682E WAV upload failed (%d)", ret);
  }
  return ret;
}

static int prv_play_file(void) {
  const int ret = prv_command("AT+CCMXPLAY=\"" WAV_UPLOAD "\",0,0\r", "audio play stop", 12000);
  if (ret != 0) {
    PBL_LOG_WRN("A7682E WAV playback failed (%d)", ret);
    (void)prv_command("AT+CCMXSTOP\r", "\r\nOK", 1000);
  }
  return ret;
}

static void prv_worker(void *unused) {
  bool ready = false;
  uint32_t cached_clip = 0;
  for (;;) {
    const int wake = pbl_sem_take(&s_queued, ready ? PBL_MSEC(IDLE_MS) : PBL_FOREVER);
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    const struct playback job = s_playback;
    const bool warm = s_keep_warm;
    pbl_mutex_unlock(&s_lock);

    if (!job.wav && (wake != 0 || !warm)) {
      if (ready) {
        prv_power_off(true);
        ready = false;
        cached_clip = 0;
      }
      continue;
    }

    int result = 0;
    if (!ready) {
      result = prv_power_on();
      ready = result == 0;
      if (!ready) {
        prv_power_off(false);
      }
    }
    if (!job.wav) {
      continue;
    }
    if (result == 0 && (!job.clip_id || job.clip_id != cached_clip)) {
      result = prv_upload(&job);
      cached_clip = result == 0 ? job.clip_id : 0;
    }
    if (result == 0 && job.play) {
      result = prv_play_file();
    }
    if (result != 0) {
      cached_clip = 0;
    }
    pbl_mutex_lock(&s_lock, PBL_FOREVER);
    s_playback.wav = nullptr;
    const bool keep = s_keep_warm;
    pbl_mutex_unlock(&s_lock);
    job.done(result, job.context);
    if (ready && (!keep || result != 0)) {
      prv_power_off(true);
      ready = false;
      cached_clip = 0;
    }
  }
}

static int prv_start_worker(void) {
  if (s_started) {
    return 0;
  }
  const struct pbl_thread_attr attr = {
    .name = "A7682E Audio",
    .entry = prv_worker,
    .prio = 2,
    .privileged = true,
    .stack = s_stack,
    .stack_size = sizeof(s_stack),
  };
  const int ret = pbl_thread_create(&s_worker, &attr);
  s_started = ret == 0;
  return ret;
}

int pbl_audio_a7682e_warmup(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const int ret = prv_start_worker();
  if (ret == 0) {
    s_keep_warm = true;
    pbl_sem_give(&s_queued);
  }
  pbl_mutex_unlock(&s_lock);
  return ret;
}

void pbl_audio_a7682e_cooldown(void) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  if (s_started && s_keep_warm) {
    s_keep_warm = false;
    pbl_sem_give(&s_queued);
  }
  pbl_mutex_unlock(&s_lock);
}

int pbl_audio_a7682e_cached_wav(uint32_t clip_id, const void *wav, size_t size, bool play,
                                void (*done)(int, void *), void *context) {
  if (!wav || !done || size < 44 || size > MAX_WAV_SIZE || memcmp(wav, "RIFF", 4) != 0 ||
      memcmp((const uint8_t *)wav + 8, "WAVE", 4) != 0) {
    return -EINVAL;
  }

  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  const int ret = s_playback.wav ? -EBUSY : prv_start_worker();
  if (ret == 0) {
    s_playback = (struct playback){
      .wav = wav,
      .size = size,
      .clip_id = clip_id,
      .play = play,
      .done = done,
      .context = context,
    };
    pbl_sem_give(&s_queued);
  }
  pbl_mutex_unlock(&s_lock);
  return ret;
}

int pbl_audio_a7682e_play_wav(const void *wav, size_t size, void (*done)(int, void *),
                              void *context) {
  return pbl_audio_a7682e_cached_wav(0, wav, size, true, done, context);
}
