/* SPDX-License-Identifier: Apache-2.0 */

#include "esp32s3.h"
#include "ff.h"

#include <errno.h>
#include <string.h>
#include <time.h>

#include <pbl/fs/sdcard.h>
#include <pbl/kernel/malloc.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/time.h>

static PBL_MUTEX_DEFINE(s_lock);
static FATFS s_volume;
static unsigned s_refs;
static FILINFO s_info;

struct sd_file {
  FIL file;
  char name[];
};

DWORD get_fattime(void) {
  const time_t now = pbl_realtime();
  struct tm utc;
  if (!gmtime_r(&now, &utc) || utc.tm_year < 80 || utc.tm_year > 207) {
    return (1u << 21) | (1u << 16);
  }
  return ((DWORD)(utc.tm_year - 80) << 25) | ((utc.tm_mon + 1) << 21) | (utc.tm_mday << 16) |
         (utc.tm_hour << 11) | (utc.tm_min << 5) | (utc.tm_sec / 2);
}

static int prv_error(FRESULT result) {
  switch (result) {
    case FR_OK:
      return 0;
    case FR_NO_FILE:
    case FR_NO_PATH:
      return -ENOENT;
    case FR_INVALID_NAME:
      return -EINVAL;
    case FR_NOT_READY:
    case FR_INVALID_OBJECT:
      return -ENODEV;
    case FR_EXIST:
      return -EEXIST;
    case FR_DENIED:
      return -EACCES;
    case FR_LOCKED:
      return -EBUSY;
    case FR_WRITE_PROTECTED:
      return -EROFS;
    case FR_TOO_MANY_OPEN_FILES:
      return -EMFILE;
    default:
      return -EIO;
  }
}

// Mount lazily. Never fall through to PFS when no card is present.
static int prv_acquire(void) {
  if (!s_refs) {
    int ret = sd_card_probe();
    if (!ret)
      ret = prv_error(f_mount(&s_volume, "", 1));
    if (ret) {
      f_unmount("");
      sd_card_release();
      return ret;
    }
  }
  s_refs++;
  return 0;
}

static void prv_release(void) {
  if (--s_refs == 0) {
    f_unmount("");
    sd_card_release();
  }
}

static int prv_open(struct pbl_fs_file *f, const char *name, uint32_t flags) {
  if (flags & PBL_FS_O_REPLACE)
    return -ENOTSUP;
  BYTE mode = 0;
  if (flags & PBL_FS_O_READ)
    mode |= FA_READ;
  if (flags & PBL_FS_O_WRITE)
    mode |= FA_WRITE;
  if (flags & PBL_FS_O_CREATE)
    mode |= (flags & PBL_SD_EXCLUSIVE) ? FA_CREATE_NEW : FA_OPEN_ALWAYS;
  struct sd_file *handle = pbl_malloc(sizeof(*handle) + strlen(name) + 1);
  if (!handle)
    return -ENOMEM;
  strcpy(handle->name, name);
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_acquire();
  if (!ret) {
    ret = prv_error(f_open(&handle->file, name, mode));
    if (ret)
      prv_release();
  }
  pbl_mutex_unlock(&s_lock);
  if (ret)
    pbl_free(handle);
  else {
    f->filep = handle;
    f->name = handle->name;
  }
  return ret;
}

static ssize_t prv_read(struct pbl_fs_file *f, void *buf, size_t len) {
  UINT count = 0;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_error(f_read(f->filep, buf, len, &count));
  pbl_mutex_unlock(&s_lock);
  return ret ? ret : (ssize_t)count;
}

static ssize_t prv_write(struct pbl_fs_file *f, const void *buf, size_t len) {
  UINT count = 0;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_error(f_write(f->filep, buf, len, &count));
  pbl_mutex_unlock(&s_lock);
  if (!ret && len && !count)
    return -ENOSPC;
  return ret ? ret : (ssize_t)count;
}

static off_t prv_offset(FSIZE_t value) {
  return value > INT32_MAX ? -EOVERFLOW : (off_t)value;
}

static off_t prv_size(struct pbl_fs_file *f) {
  FIL *fp = f->filep;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  off_t size = prv_offset(f_size(fp));
  pbl_mutex_unlock(&s_lock);
  return size;
}

static off_t prv_tell(struct pbl_fs_file *f) {
  FIL *fp = f->filep;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  off_t pos = prv_offset(f_tell(fp));
  pbl_mutex_unlock(&s_lock);
  return pos;
}

static off_t prv_seek(struct pbl_fs_file *f, off_t offset, int whence) {
  FIL *fp = f->filep;
  off_t result = -EINVAL;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int64_t pos = offset;
  if (whence == PBL_FS_SEEK_CUR)
    pos += (int64_t)f_tell(fp);
  else if (whence == PBL_FS_SEEK_END)
    pos += (int64_t)f_size(fp);
  else if (whence != PBL_FS_SEEK_SET)
    goto out;
  if (pos >= 0 && pos <= INT32_MAX && (uint64_t)pos <= f_size(fp)) {
    int ret = prv_error(f_lseek(fp, pos));
    result = ret ? ret : prv_offset(f_tell(fp));
  }
out:
  pbl_mutex_unlock(&s_lock);
  return result;
}

static int prv_sync(struct pbl_fs_file *f) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_error(f_sync(f->filep));
  pbl_mutex_unlock(&s_lock);
  return ret;
}

static int prv_close(struct pbl_fs_file *f) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_error(f_close(f->filep));
  prv_release();
  pbl_mutex_unlock(&s_lock);
  pbl_free(f->filep);
  return ret;
}

static int prv_opendir(struct pbl_fs_dir *dir, const char *name) {
  DIR *d = pbl_malloc(sizeof(*d));
  if (!d)
    return -ENOMEM;
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_acquire();
  if (!ret) {
    ret = prv_error(f_opendir(d, name));
    if (ret)
      prv_release();
  }
  pbl_mutex_unlock(&s_lock);
  if (ret)
    pbl_free(d);
  else
    dir->dirp = d;
  return ret;
}

static int prv_entry(struct pbl_fs_dirent *entry) {
  if (!s_info.fname[0]) {
    *entry = (struct pbl_fs_dirent){0};
    return 0;
  }
  if (s_info.fsize > SIZE_MAX)
    return -EOVERFLOW;
  entry->type = (s_info.fattrib & AM_DIR) ? PBL_FS_DIR_ENTRY_DIR : PBL_FS_DIR_ENTRY_FILE;
  entry->size = s_info.fsize;
  strcpy(entry->name, s_info.fname);
  return 0;
}

static int prv_readdir(struct pbl_fs_dir *dir, struct pbl_fs_dirent *entry) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_error(f_readdir(dir->dirp, &s_info));
  if (!ret)
    ret = prv_entry(entry);
  pbl_mutex_unlock(&s_lock);
  return ret;
}

static int prv_closedir(struct pbl_fs_dir *dir) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_error(f_closedir(dir->dirp));
  prv_release();
  pbl_mutex_unlock(&s_lock);
  pbl_free(dir->dirp);
  return ret;
}

static int prv_stat(struct pbl_fs_mount *mp, const char *name, struct pbl_fs_dirent *entry) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_acquire();
  if (!ret) {
    ret = prv_error(f_stat(name, &s_info));
    if (!ret)
      ret = prv_entry(entry);
    prv_release();
  }
  pbl_mutex_unlock(&s_lock);
  return ret;
}

static int prv_mkdir(struct pbl_fs_mount *mp, const char *name) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_acquire();
  if (!ret) {
    ret = prv_error(f_mkdir(name));
    prv_release();
  }
  pbl_mutex_unlock(&s_lock);
  return ret;
}

static int prv_rename(struct pbl_fs_mount *mp, const char *from, const char *to) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_acquire();
  if (!ret) {
    ret = prv_error(f_rename(from, to));
    prv_release();
  }
  pbl_mutex_unlock(&s_lock);
  return ret;
}

static int prv_unlink(struct pbl_fs_mount *mp, const char *name) {
  pbl_mutex_lock(&s_lock, PBL_FOREVER);
  int ret = prv_acquire();
  if (!ret) {
    ret = prv_error(f_unlink(name));
    prv_release();
  }
  pbl_mutex_unlock(&s_lock);
  return ret;
}

const struct pbl_fs_ops pbl_sd_ops = {
  .mkdir = prv_mkdir,
  .rename = prv_rename,
  .unlink = prv_unlink,
  .open = prv_open,
  .close = prv_close,
  .read = prv_read,
  .write = prv_write,
  .sync = prv_sync,
  .lseek = prv_seek,
  .size = prv_size,
  .tell = prv_tell,
  .opendir = prv_opendir,
  .readdir = prv_readdir,
  .closedir = prv_closedir,
  .stat = prv_stat,
};
