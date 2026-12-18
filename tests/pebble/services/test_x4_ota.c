/* SPDX-License-Identifier: Apache-2.0 */

#include <stddef.h>
#include <string.h>

#include <pbl/crc/crc.h>
#include <pbl/x4_ota.h>

#include <clar.h>

uint32_t x4_test_request, x4_test_mmu[256];
_Alignas(4) uint8_t x4_test_flash[0x1000000];
void x4_select(void);

static struct x4_ota_record *prv_record(unsigned slot) {
  return (void *)&x4_test_flash[X4_OTA_META + slot * X4_OTA_SECTOR];
}

static void prv_image(unsigned slot, uint32_t generation, uint32_t ack) {
  struct x4_ota_record *r = prv_record(slot);
  *r = (struct x4_ota_record){
    .generation = generation,
    .magic = X4_OTA_MAGIC,
    .size = X4_OTA_SIZE,
    .confirmed = ack
  };
  if (!slot) {
    r->crc = pbl_crc32(0, &x4_test_flash[X4_OTA_A], X4_OTA_SIZE);
  } else {
    uint32_t crc = pbl_crc32(0, &x4_test_flash[X4_OTA_B], X4_OTA_SPLIT);
    r->crc = pbl_crc32(crc, &x4_test_flash[X4_OTA_TAIL], X4_OTA_SIZE - X4_OTA_SPLIT);
  }
  r->header_crc = pbl_crc32(0, r, offsetof(struct x4_ota_record, header_crc));
}

static void prv_boot(uint32_t page) {
  for (unsigned i = 0; i < 256; ++i) {
    x4_test_mmu[i] = i;
  }
  x4_select();
  cl_assert_equal_i(x4_test_request, 0);
  cl_assert_equal_i(x4_test_mmu[2], page);
  cl_assert_equal_i(x4_test_mmu[1], 1);
  if (page == 96) {
    cl_assert_equal_i(x4_test_mmu[25], 119);
    cl_assert_equal_i(x4_test_mmu[26], 34);
    cl_assert_equal_i(x4_test_mmu[31], 39);
  }
}

void test_x4_ota__initialize(void) {
  memset(x4_test_flash, 0xff, sizeof(x4_test_flash));
  x4_test_request = 0;
  prv_image(0, 1, X4_OTA_CONFIRMED);
}

void test_x4_ota__unconfirmed_trial_runs_once(void) {
  prv_boot(2);
  prv_image(1, 2, UINT32_MAX);
  prv_boot(2);
  x4_test_request = X4_OTA_MAGIC ^ 2;
  prv_boot(96);
  prv_boot(2);
  prv_record(1)->confirmed = 0x41434bff;
  prv_boot(2);
  prv_record(1)->confirmed = X4_OTA_CONFIRMED;
  prv_boot(96);
  prv_image(0, 3, UINT32_MAX);
  x4_test_request = X4_OTA_MAGIC ^ 3;
  prv_boot(2);
  prv_boot(96);
}

void test_x4_ota__torn_writes_and_bad_payloads(void) {
  prv_image(1, 2, X4_OTA_CONFIRMED);
  prv_record(1)->size--;
  prv_boot(2);
  prv_record(1)->size++;
  x4_test_flash[X4_OTA_TAIL] ^= 1;
  prv_boot(2);
  x4_test_flash[X4_OTA_TAIL] ^= 1;
  prv_image(0, 3, X4_OTA_CONFIRMED);
  prv_boot(2);
  x4_test_flash[X4_OTA_A] ^= 1;
  prv_boot(96);
  x4_test_flash[X4_OTA_B] ^= 1;
  prv_boot(0);
}

void test_x4_ota__trial_link_recovery(void) {
  unsigned misses = 0;
  cl_assert(!x4_ota_link_failed(&misses, false));
  cl_assert(!x4_ota_link_failed(&misses, false));
  cl_assert(!x4_ota_link_failed(&misses, true));
  cl_assert_equal_i(misses, 0);
  cl_assert(!x4_ota_link_failed(&misses, false));
  cl_assert(!x4_ota_link_failed(&misses, false));
  cl_assert(x4_ota_link_failed(&misses, false));
}
