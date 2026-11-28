/* SPDX-License-Identifier: Apache-2.0 */

#include <errno.h>

#include <pbl/devicetree.h>
#include <pbl/drivers/audio.h>
#include <pbl/drivers/pinctrl.h>
#include <pbl/kernel/delay.h>
#include <pbl/kernel/irq.h>
#include <pbl/kernel/mmio.h>
#include <pbl/util/misc.h>

#include <devicetree/regs.h>

// The S3's PDM converter is only available on I2S0. GDMA RX channel 0 is reserved for it.
#define SYSTEM_CLK0   (PBL_DT_REG_SYSTEM + 0x18U)
#define SYSTEM_CLK1   (PBL_DT_REG_SYSTEM + 0x1cU)
#define SYSTEM_RESET0 (PBL_DT_REG_SYSTEM + 0x20U)
#define SYSTEM_RESET1 (PBL_DT_REG_SYSTEM + 0x24U)
#define SYSTEM_I2S0   PBL_BIT(4)
#define SYSTEM_GDMA   PBL_BIT(6)

#define I2S_RX_CONF      0x20U
#define I2S_RX_CONF1     0x28U
#define I2S_RX_CLK       0x30U
#define I2S_TX_CLK       0x34U
#define I2S_RX_FRAC      0x38U
#define I2S_RX_SLOTS     0x50U
#define I2S_RX_EOF_BYTES 0x64U
#define I2S_RESET        (PBL_BIT(0) | PBL_BIT(1))
#define I2S_START        PBL_BIT(2)
#define I2S_UPDATE       PBL_BIT(8)
#define I2S_PCM_BYPASS   PBL_BIT(12)
#define I2S_PDM          PBL_BIT(20)
#define I2S_PDM_TO_PCM   PBL_BIT(21)
#define I2S_CLOCK_ACTIVE PBL_BIT(26)
#define I2S_CLOCK_PLL160 PBL_BIT(28)
#define I2S_CLOCK_GATE   PBL_BIT(29)
#define I2S_RX_MCLK      PBL_BIT(29)

#define GDMA_REG(offset)    (PBL_DT_REG_GDMA + (offset))
#define GDMA_RX_CONF        GDMA_REG(0x00U)
#define GDMA_RX_CONF1       GDMA_REG(0x04U)
#define GDMA_RX_INT_STATUS  GDMA_REG(0x0cU)
#define GDMA_RX_INT_ENABLE  GDMA_REG(0x10U)
#define GDMA_RX_INT_CLEAR   GDMA_REG(0x14U)
#define GDMA_RX_LINK        GDMA_REG(0x20U)
#define GDMA_RX_EOF_DESC    GDMA_REG(0x28U)
#define GDMA_RX_PERIPH      GDMA_REG(0x48U)
#define GDMA_RX_RESET       PBL_BIT(0)
#define GDMA_RX_SUCCESS_EOF PBL_BIT(1)
#define GDMA_RX_LINK_STOP   PBL_BIT(21)
#define GDMA_RX_LINK_START  PBL_BIT(22)
#define GDMA_I2S0           3U

#define DMA_LINK_ADDRESS 0xfffffU
#define DMA_DESC_OWNED   PBL_BIT(31)
#define DMA_MAX_BYTES    4092U

struct esp32s3_dma_desc {
  uint32_t control;
  void *data;
  struct esp32s3_dma_desc *next;
};

struct esp32s3_i2s_state {
  struct esp32s3_dma_desc ring[PBL_AUDIO_MAX_PERIODS];
  uint8_t period;
};

struct esp32s3_i2s {
  struct pbl_audio_dai dai;
  struct pbl_pinctrl pinctrl;
  uintptr_t base;
  pbl_irq_t irq;
  struct esp32s3_i2s_state *state;
};

static const struct esp32s3_i2s *prv_device(const struct pbl_audio_dai *dai) {
  return PBL_CONTAINER_OF(dai, const struct esp32s3_i2s, dai);
}

static int prv_init(const struct pbl_audio_dai *dai) {
  const struct esp32s3_i2s *dev = prv_device(dai);

  pbl_modifyl(0, SYSTEM_GDMA, SYSTEM_CLK1);
  pbl_modifyl(SYSTEM_GDMA, 0, SYSTEM_RESET1);

  return pbl_pinctrl_select_state(&dev->pinctrl, PBL_PINCTRL_STATE_DEFAULT);
}

static void prv_get_caps(const struct pbl_audio_dai *dai, struct pbl_audio_caps *caps) {
  *caps = (struct pbl_audio_caps){
    .rates = PBL_AUDIO_RATE_16000,
    .min_channels = 1,
    .max_channels = 1,
  };
}

static void prv_capture_clock(uintptr_t base) {
  // PLL160 / (19 + 17/32) / 8 / 64 = 16 kHz. The first divider lives in the MCLK block.
  const uint32_t clock = I2S_CLOCK_ACTIVE | I2S_CLOCK_PLL160 | I2S_RX_MCLK;
  const uint32_t fraction = PBL_BIT(27) | (1U << 18) | (2U << 9) | 15U;

  pbl_writel(I2S_CLOCK_GATE, base + I2S_TX_CLK);
  // The S3 needs a temporary integer divider of 2 before reprogramming the fraction.
  pbl_writel(clock | 2U, base + I2S_RX_CLK);
  pbl_writel(1U << 9, base + I2S_RX_FRAC);
  pbl_writel(fraction, base + I2S_RX_FRAC);
  pbl_writel(clock | 19U, base + I2S_RX_CLK);
}

static void prv_irq(const struct esp32s3_i2s *dev) {
  const uint32_t status = pbl_readl(GDMA_RX_INT_STATUS);
  const uint32_t completed = pbl_readl(GDMA_RX_EOF_DESC) & DMA_LINK_ADDRESS;
  const struct pbl_audio *audio = pbl_audio_dai_card(&dev->dai);
  const uint8_t periods = audio->state->stream.periods;

  pbl_writel(status, GDMA_RX_INT_CLEAR);
  if ((status & GDMA_RX_SUCCESS_EOF) == 0 || !pbl_audio_is_running(audio)) {
    return;
  }

  for (uint8_t i = 0; i < periods; i++) {
    const uint8_t period = dev->state->period;
    const uintptr_t desc = (uintptr_t)&dev->state->ring[period];
    dev->state->period = (period + 1U) % periods;
    pbl_audio_period_elapsed(audio);
    if ((desc & DMA_LINK_ADDRESS) == completed) {
      break;
    }
  }
}

static int prv_start(const struct pbl_audio_dai *dai, const struct pbl_audio_stream *stream,
                     int32_t gain_mdb, bool mute) {
  const struct esp32s3_i2s *dev = prv_device(dai);
  const struct pbl_audio *audio = pbl_audio_dai_card(dai);
  if (stream->period_frames > DMA_MAX_BYTES / sizeof(int16_t) || stream->period_frames % 2U != 0) {
    return -EINVAL;
  }
  const uint32_t bytes = stream->period_frames * sizeof(int16_t);

  struct esp32s3_dma_desc *ring = dev->state->ring;
  dev->state->period = 0;
  for (uint8_t i = 0; i < stream->periods; i++) {
    ring[i] = (struct esp32s3_dma_desc){
      .control = DMA_DESC_OWNED | bytes,
      .data = pbl_audio_period(audio, i),
      .next = &ring[(i + 1U) % stream->periods],
    };
  }

  pbl_modifyl(0, SYSTEM_I2S0, SYSTEM_CLK0);
  pbl_modifyl(0, SYSTEM_I2S0, SYSTEM_RESET0);
  pbl_modifyl(SYSTEM_I2S0, 0, SYSTEM_RESET0);
  prv_capture_clock(dev->base);

  // 16-bit samples, one active PDM slot on data line 0. BCLK divides MCLK by 8.
  const uint32_t conf = I2S_PDM | I2S_PDM_TO_PCM | I2S_PCM_BYPASS;
  const uint32_t width = 15U;
  const uint32_t conf1 = (width << 24) | (width << 18) | (width << 13) | (7U << 7);
  pbl_writel(I2S_RESET, dev->base + I2S_RX_CONF);
  pbl_writel(conf, dev->base + I2S_RX_CONF);
  pbl_writel(conf1, dev->base + I2S_RX_CONF1);
  pbl_writel(PBL_BIT(16) | PBL_BIT(0), dev->base + I2S_RX_SLOTS);
  pbl_writel(bytes, dev->base + I2S_RX_EOF_BYTES);
  pbl_writel(conf | I2S_UPDATE, dev->base + I2S_RX_CONF);
  int ret = PBL_POLL_BUSY_US((pbl_readl(dev->base + I2S_RX_CONF) & I2S_UPDATE) == 0, 1, 1000);
  if (ret != 0) {
    pbl_modifyl(SYSTEM_I2S0, 0, SYSTEM_CLK0);
    return ret;
  }

  // The ring is in internal SRAM. Ownership checks stay off so RX can wrap without rearming.
  pbl_writel(GDMA_RX_RESET, GDMA_RX_CONF);
  pbl_writel(0, GDMA_RX_CONF);
  pbl_writel(0, GDMA_RX_CONF1);
  pbl_writel(GDMA_I2S0, GDMA_RX_PERIPH);
  pbl_writel(UINT32_MAX, GDMA_RX_INT_CLEAR);
  pbl_writel(GDMA_RX_SUCCESS_EOF, GDMA_RX_INT_ENABLE);
  pbl_irq_enable(dev->irq);
  __asm__ volatile("memw" ::: "memory");
  pbl_writel(((uintptr_t)ring & DMA_LINK_ADDRESS) | GDMA_RX_LINK_START, GDMA_RX_LINK);
  pbl_writel(conf | I2S_START, dev->base + I2S_RX_CONF);

  return 0;
}

static int prv_stop(const struct pbl_audio_dai *dai) {
  const struct esp32s3_i2s *dev = prv_device(dai);

  pbl_irq_disable(dev->irq);
  pbl_writel(0, GDMA_RX_INT_ENABLE);
  pbl_writel(0, dev->base + I2S_RX_CONF);
  pbl_writel(GDMA_RX_LINK_STOP, GDMA_RX_LINK);
  pbl_writel(GDMA_RX_RESET, GDMA_RX_CONF);
  pbl_writel(0, GDMA_RX_CONF);
  pbl_writel(UINT32_MAX, GDMA_RX_INT_CLEAR);
  pbl_modifyl(SYSTEM_I2S0, 0, SYSTEM_CLK0);

  return 0;
}

static const struct pbl_audio_dai_ops s_ops = {
  .init = prv_init,
  .get_caps = prv_get_caps,
  .start = prv_start,
  .stop = prv_stop,
};

#define PBL_AUDIO_ESP32S3_I2S_DEFINE(sym, name, reg, irq_num, pins)           \
  PBL_AUDIO_DAI_STATE_DEFINE(sym);                                            \
  static struct esp32s3_i2s_state sym##_hw_state;                             \
  PBL_DEVICE_INSTANCE(sym, struct esp32s3_i2s, struct pbl_audio_dai, dai){    \
    .dai = PBL_AUDIO_DAI_INIT(sym, name, nullptr, &s_ops, PBL_AUDIO_CAPTURE), \
    .pinctrl = PBL_PINCTRL(pins, nullptr, reg),                               \
    .base = reg,                                                              \
    .irq = irq_num,                                                           \
    .state = &sym##_hw_state,                                                 \
  };                                                                          \
  PBL_IRQ_CONNECT_NUM(irq_num, 0, prv_irq, &sym##_inst, 0);                   \
  PBL_DEVICE_REGISTER(sym, &sym##_inst.dai.dev)

#include PBL_DT_INSTANCES(esp_esp32s3_i2s)
