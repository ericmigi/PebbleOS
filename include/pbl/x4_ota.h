/* SPDX-License-Identifier: Apache-2.0 */
#pragma once

#define X4_OTA_A     0x20000
#define X4_OTA_B     0x600000
#define X4_OTA_TAIL  0x220000
#define X4_OTA_SPLIT 0x180000
#define X4_OTA_SIZE  0x1e0000
#define X4_OTA_META  0xfa5000

#define X4_OTA_KEY       (X4_OTA_META + 0x2000)
#define X4_OTA_MAGIC     0x584f5441
#define X4_OTA_CONFIRMED 0x41434b21
#define X4_OTA_REQUEST   ((volatile uint32_t *)0x50001fe0)
#define X4_OTA_MMU       ((volatile uint32_t *)0x600c5000)
#define X4_OTA_PAGE      65536
#define X4_OTA_SECTOR    4096

#ifndef __ASSEMBLER__
#include <stdint.h>

struct x4_ota_record {
  uint32_t magic;
  uint32_t generation;
  uint32_t size;
  uint32_t crc;
  uint8_t digest[32];
  uint32_t header_crc;
  uint32_t confirmed;
};

const char *x4_ota_slot_label(void);
void x4_ota_watch_trial(void);

static inline bool x4_ota_link_failed(unsigned *misses, bool connected) {
  *misses = connected ? 0U : *misses + 1U;
  return *misses >= 3U;
}

// ESP32-S3 ROM crc32_le, identical to zlib.crc32.
#define X4_OTA_CRC ((uint32_t (*)(uint32_t, const void *, uint32_t))0x40001c98)
#endif
