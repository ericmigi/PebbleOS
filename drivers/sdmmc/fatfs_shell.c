/* SPDX-License-Identifier: Apache-2.0 */

#include "esp32s3.h"

#include <errno.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <pbl/fs/sdcard.h>
#include <pbl/shell/shell.h>
#ifdef CONFIG_DISPLAY_UC8279_X4
#include <pbl/drivers/display/ssd1677.h>
#endif

static int prv_path(char *buf, size_t len, const char *name) {
  int n = snprintf(buf, len, "/sdcard/%s", name);
  return n < 0 || (size_t)n >= len ? -ENAMETOOLONG : 0;
}

static int prv_info(const struct pbl_shell *sh, size_t argc, char **argv) {
  struct pbl_fs_dir dir;
  int ret = pbl_fs_opendir(&dir, "/sdcard");
  if (ret)
    return ret;
  const struct sd_card *c = sd_card_info();
  pbl_shell_print(sh, "%s, %" PRIu64 " sectors of 512 bytes, 1-bit 5 MHz, FAT/exFAT",
                  c->block_addressed ? "SDHC/SDXC" : "SDSC", c->sectors);
  pbl_shell_print(sh, "CID %08" PRIx32 "%08" PRIx32 "%08" PRIx32 "%08" PRIx32, c->cid[3], c->cid[2],
                  c->cid[1], c->cid[0]);
  return pbl_fs_closedir(&dir);
}

static int prv_ls(const struct pbl_shell *sh, size_t argc, char **argv) {
  struct pbl_fs_dir dir;
  char path[320];
  int ret = prv_path(path, sizeof(path), argc == 2 ? argv[1] : "");
  if (ret)
    return ret;
  ret = pbl_fs_opendir(&dir, path);
  if (ret)
    return ret;
  struct pbl_fs_dirent entry;
  while (!(ret = pbl_fs_readdir(&dir, &entry)) && entry.name[0]) {
    pbl_shell_print(sh, "%s%s  %zu", entry.name, entry.type == PBL_FS_DIR_ENTRY_DIR ? "/" : "",
                    entry.size);
  }
  pbl_fs_closedir(&dir);
  return ret;
}

static int prv_head(const struct pbl_shell *sh, size_t argc, char **argv) {
  char path[320];
  int ret = prv_path(path, sizeof(path), argv[1]);
  if (ret)
    return ret;
  struct pbl_fs_file f;
  ret = pbl_fs_open(&f, path, PBL_FS_O_READ);
  if (ret)
    return ret;
  uint8_t bytes[128];
  ssize_t n = pbl_fs_read(&f, bytes, sizeof(bytes));
  pbl_fs_close(&f);
  if (n < 0)
    return n;
  for (int i = 0; i < n; i += 16) {
    char hex[49] = {};
    for (int j = 0; j < 16 && i + j < n; j++)
      snprintf(hex + 3 * j, 4, "%02x ", bytes[i + j]);
    pbl_shell_print(sh, "%04x  %s", i, hex);
  }
  return 0;
}

PBL_SHELL_SUBCMD_SET_CREATE(sub_sd);
PBL_SHELL_CMD_REGISTER(sd, sub_sd, "SD card", nullptr);
PBL_SHELL_SUBCMD_ADD(sub_sd, info, nullptr, "Identify the mounted SD card", prv_info, 1, 0);
PBL_SHELL_SUBCMD_ADD(sub_sd, ls, nullptr, "List a FAT directory [path]", prv_ls, 1, 1);
PBL_SHELL_SUBCMD_ADD(sub_sd, head, nullptr, "Show first 128 file bytes in hex <path>", prv_head, 2,
                     0);

#ifdef CONFIG_DISPLAY_UC8279_X4
static int prv_read_image(void *ctx, unsigned plane, unsigned gate, uint8_t *data, unsigned gates) {
  ssize_t n = gates * 100;
  return pbl_fs_read(ctx, data, n) == n ? 0 : -EIO;
}

static int prv_show(const struct pbl_shell *sh, size_t argc, char **argv) {
  static const uint8_t magic[] = {'X', '4', 'P', '2', 1, 0, 0, 0};
  char path[320];
  int ret = prv_path(path, sizeof(path), argv[1]);
  if (ret)
    return ret;
  struct pbl_fs_file f;
  ret = pbl_fs_open(&f, path, PBL_FS_O_READ);
  if (ret)
    return ret;
  uint8_t header[sizeof(magic)];
  if (pbl_fs_size(&f) != 96008 || pbl_fs_read(&f, header, 8) != 8 ||
      memcmp(header, magic, sizeof(header)))
    ret = -EINVAL;
  else
    ret = pbl_display_uc8279_image(prv_read_image, &f);
  pbl_fs_close(&f);
  return ret;
}
PBL_SHELL_SUBCMD_ADD(sub_sd, show, nullptr, "Show a converted 480x800 X4P image", prv_show, 2, 0);
#endif
