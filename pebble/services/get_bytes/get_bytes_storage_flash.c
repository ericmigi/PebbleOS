/* SPDX-FileCopyrightText: 2024 Google LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <string.h>

#include <pbl/drivers/flash.h>
#include <pbl/kernel/malloc.h>
#ifdef CONFIG_X4_READER_OTA
#include <pbl/x4_ota.h>
#endif
#include <pbl/services/get_bytes/get_bytes_storage.h>

bool gb_storage_flash_setup(GetBytesStorage *storage, GetBytesObjectType object_type,
                            GetBytesStorageInfo *info) {
  const uint32_t size = pbl_flash_get_geometry(FLASH)->size;
  if (!info->flash_len || info->flash_start_addr >= size ||
      info->flash_len > size - info->flash_start_addr) {
    return false;
  }
#ifdef CONFIG_X4_READER_OTA
  if (info->flash_start_addr < X4_OTA_KEY + X4_OTA_SECTOR &&
      info->flash_start_addr + info->flash_len > X4_OTA_KEY) {
    return false;
  }
#endif
  storage->impl_data = pbl_zalloc_check(sizeof(*info));
  memcpy(storage->impl_data, info, sizeof(*info));

  return true;
}

GetBytesInfoErrorCode gb_storage_flash_get_size(GetBytesStorage *storage, uint32_t *size) {
  *size = ((GetBytesStorageInfo *)storage->impl_data)->flash_len;
  return GET_BYTES_OK;
}

bool gb_storage_flash_read_next_chunk(GetBytesStorage *storage, uint8_t *buffer, uint32_t len) {
  uint32_t start_offset = ((GetBytesStorageInfo *)storage->impl_data)->flash_start_addr;
  pbl_flash_read(FLASH, storage->current_offset + start_offset, buffer, len);
  storage->current_offset += len;
  return true;
}

void gb_storage_flash_cleanup(GetBytesStorage *storage, bool successful) {
  pbl_free(storage->impl_data);
}
