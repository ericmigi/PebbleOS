/* SPDX-License-Identifier: Apache-2.0 */
#pragma once
#include <pbl/fs/fs.h>
#include <pbl/fs/fs_sys.h>

// Fail if the destination exists, even when creating an empty file.
#define PBL_SD_EXCLUSIVE PBL_FS_O_FORMAT(0)
extern const struct pbl_fs_ops pbl_sd_ops;
