/* SPDX-License-Identifier: Apache-2.0 */

// Runs before C startup, from the fixed page at 0x10000. No globals or library calls.
#include <stddef.h>

#include <pbl/x4_ota.h>

#if UNITTEST
#include <pbl/crc/crc.h>

extern uint32_t x4_test_request, x4_test_mmu[256];
extern uint8_t x4_test_flash[];
#undef X4_OTA_MMU
#undef X4_OTA_REQUEST
#undef X4_OTA_CRC
#define X4_OTA_CRC     pbl_crc32
#define X4_OTA_MMU     x4_test_mmu
#define X4_OTA_REQUEST (&x4_test_request)
#define MAPPED(offset) ((const void *)&x4_test_flash[offset])
#define SYNC_MMU()     ((void)0)
#else
#define MAPPED(offset) ((const void *)(0x3c000000U + (offset)))
#define SYNC_MMU()     __asm volatile("memw; isync" ::: "memory")
#endif

static bool prv_valid(const struct x4_ota_record *r) {
  return r->magic == X4_OTA_MAGIC && r->size > 48 && r->size <= X4_OTA_SIZE &&
         r->header_crc == X4_OTA_CRC(0, r, offsetof(struct x4_ota_record, header_crc));
}

static bool prv_intact(unsigned slot, const struct x4_ota_record *r) {
  if (!slot) {
    return r->crc == X4_OTA_CRC(0, MAPPED(X4_OTA_A), r->size);
  }
  const uint32_t first = r->size < X4_OTA_SPLIT ? r->size : X4_OTA_SPLIT;
  uint32_t crc = X4_OTA_CRC(0, MAPPED(X4_OTA_B), first);
  if (r->size > first) {
    crc = X4_OTA_CRC(crc, MAPPED(X4_OTA_TAIL), r->size - first);
  }
  return crc == r->crc;
}

void x4_select(void) {
  const uint32_t request = *X4_OTA_REQUEST;
  *X4_OTA_REQUEST = 0;
  // The existing first stage maps only the first 6 MiB.
  for (unsigned i = X4_OTA_B / X4_OTA_PAGE; i < (X4_OTA_B + X4_OTA_SPLIT) / X4_OTA_PAGE; ++i) {
    X4_OTA_MMU[i] = i;
  }
  X4_OTA_MMU[X4_OTA_META / X4_OTA_PAGE] = X4_OTA_META / X4_OTA_PAGE;
  SYNC_MMU();

  const struct x4_ota_record *records[2] = {
    MAPPED(X4_OTA_META), MAPPED(X4_OTA_META + X4_OTA_SECTOR)
  };
  unsigned preferred = 0;
  uint32_t generation = 0;
  for (unsigned i = 0; i < 2; ++i) {
    const struct x4_ota_record *r = records[i];
    if (prv_valid(r) && r->generation > generation &&
        (r->confirmed == X4_OTA_CONFIRMED || request == (X4_OTA_MAGIC ^ r->generation))) {
      generation = r->generation;
      preferred = i;
    }
  }

  for (unsigned attempt = 0; attempt < 2; ++attempt) {
    const unsigned slot = preferred ^ attempt;
    const struct x4_ota_record *r = records[slot];
    if (!prv_valid(r) || (attempt && r->confirmed != X4_OTA_CONFIRMED) ||
        (!attempt && !generation) || !prv_intact(slot, r)) {
      continue;
    }
    if (slot) {
      for (unsigned i = 0; i < X4_OTA_SIZE / X4_OTA_PAGE; i++) {
        const unsigned page = i < X4_OTA_SPLIT / X4_OTA_PAGE
                                  ? X4_OTA_B / X4_OTA_PAGE + i
                                  : X4_OTA_TAIL / X4_OTA_PAGE + i - X4_OTA_SPLIT / X4_OTA_PAGE;
        X4_OTA_MMU[X4_OTA_A / X4_OTA_PAGE + i] = page;
      }
      SYNC_MMU();
      // Discard any data cached while checking a corrupt primary image.
#if !UNITTEST
      ((void (*)(void))0x400016e0)();
#endif
    }
    return;
  }
  // Neither slot verified. Remain in the USB-recoverable selector.
#if UNITTEST
  X4_OTA_MMU[X4_OTA_A / X4_OTA_PAGE] = 0;
#else
  for (;;) {
    __asm volatile("waiti 0");
  }
#endif
}
