/* SPDX-License-Identifier: Apache-2.0 */

// Developer updates replace only the inactive PebbleOS payload. The first
// 128 KiB (ROM image, partition table, NVS and selector) are USB-only.
#include <stdatomic.h>
#include <stddef.h>
#include <string.h>

#if defined(CONFIG_SOC_ESP32S3_IDLE_XTAL) || defined(CONFIG_SOC_ESP32S3_LIGHT_SLEEP)
#include <pbl/kernel/idle.h>
#include <pbl/kernel/time.h>
#include <pbl/logging/logging.h>
#include <pbl/soc/esp32s3/idle.h>

PBL_LOG_MODULE_DECLARE(service_firmware_update, CONFIG_SERVICE_FIRMWARE_UPDATE_LOG_LEVEL);
#endif

#include <pbl/crypto/sha256.h>
#include <pbl/drivers/flash.h>
#include <pbl/kernel/reboot.h>
#include <pbl/kernel/work.h>
#include <pbl/pp/endpoint.h>
#include <pbl/pp/protocol.h>
#include <pbl/pp/send.h>
#include <pbl/pp/session.h>
#include <pbl/services/battery/battery_state.h>
#include <pbl/util/byteorder.h>
#include <pbl/x4_ota.h>

#include "../battery/battery_log.h"

#define ENDPOINT    8181 // CoreApp FILE_INSTALL_MANAGER
#define CHUNK       1024
#define MARKER_SIZE 48

enum command {
  STATUS = 1,
  BEGIN,
  DATA,
  TRIAL,
  CONFIRM,
  RECENT_BATTERY,
  SLEEP_STATS
};
enum result {
  OK,
  INVALID,
  AUTH,
  LAYOUT,
  POWER,
  IO_ERROR,
  VERIFY,
  STATE
};
static struct pbl_bt_responsiveness_req s_fast;
static struct x4_ota_record s_current, s_next;
static uint32_t s_slot, s_offset;
static bool s_rebooting;
static uint8_t s_buffer[CHUNK];

static uint32_t prv_meta(unsigned slot) {
  return X4_OTA_META + slot * X4_OTA_SECTOR;
}

const char *x4_ota_slot_label(void) {
  const bool slot_b = X4_OTA_MMU[X4_OTA_A / X4_OTA_PAGE] == X4_OTA_B / X4_OTA_PAGE;
  struct x4_ota_record r;
  if (pbl_flash_read(FLASH, prv_meta(slot_b), &r, sizeof(r)) || r.magic != X4_OTA_MAGIC) {
    return "Unknown";
  }
  if (r.confirmed == X4_OTA_CONFIRMED) {
    return slot_b ? "B (confirmed)" : "A (confirmed)";
  }
  return slot_b ? "B (trial)" : "A (trial)";
}

static uint32_t prv_target(uint32_t offset) {
  if (s_slot) {
    return X4_OTA_A + offset;
  }
  return offset < X4_OTA_SPLIT ? X4_OTA_B + offset : X4_OTA_TAIL + offset - X4_OTA_SPLIT;
}

static void prv_reboot(struct pbl_work *work) {
  *X4_OTA_REQUEST = X4_OTA_MAGIC ^ s_next.generation;
  pbl_reboot();
}

static PBL_DELAYED_WORK_DEFINE(s_reboot, prv_reboot);

static bool prv_init(void) {
  if (s_current.magic) {
    return true;
  }
  const uint32_t page = X4_OTA_MMU[X4_OTA_A / X4_OTA_PAGE];
  if (page != X4_OTA_A / X4_OTA_PAGE && page != X4_OTA_B / X4_OTA_PAGE) {
    return false;
  }
  s_slot = page == X4_OTA_B / X4_OTA_PAGE;
  struct x4_ota_record r;
  if (pbl_flash_read(FLASH, prv_meta(s_slot), &r, sizeof(r)) || r.magic != X4_OTA_MAGIC ||
      r.header_crc != X4_OTA_CRC(0, &r, offsetof(struct x4_ota_record, header_crc))) {
    return false;
  }
  s_current = r;
  return true;
}

// A trial can boot and feed the watchdog yet never reestablish the phone link.
// Claim the trial before resetting so a simultaneous confirmation cannot race a reset.
enum trial_state { WATCHING, CONFIRMING, ACCEPTED, ROLLING_BACK };
static atomic_int s_trial_state;
static void prv_check_link(struct pbl_work *work);
static PBL_DELAYED_WORK_DEFINE(s_check_link, prv_check_link);

void x4_ota_watch_trial(void) {
  if (prv_init() && s_current.confirmed != X4_OTA_CONFIRMED) {
    pbl_delayed_work_schedule(&pbl_sys_workq, &s_check_link, PBL_MSEC(120000));
  }
}

static void prv_check_link(struct pbl_work *work) {
  static unsigned misses;
  if (atomic_load(&s_trial_state) == ACCEPTED) {
    return;
  }
  if (x4_ota_link_failed(&misses, pbl_pp_session_get_system() != nullptr)) {
    int expected = WATCHING;
    if (atomic_compare_exchange_strong(&s_trial_state, &expected, ROLLING_BACK)) {
      // The selector consumed the one-shot request. A plain reset chooses the confirmed slot.
      pbl_reboot();
    }
  }
  pbl_delayed_work_reschedule(&pbl_sys_workq, &s_check_link, PBL_MSEC(30000));
}

static bool prv_auth(uint8_t op, const uint8_t *data, size_t size) {
  // HMAC-SHA256 over the operation and manifest. The USB-provisioned key
  // never travels over the developer connection.
  uint8_t pad[64] = {};
  if (pbl_flash_read(FLASH, X4_OTA_KEY, pad, 32)) {
    return false;
  }
  uint8_t difference = 0;
  for (unsigned i = 1; i < 32; i++) {
    difference |= pad[i] ^ pad[0];
  }
  if (!difference) {
    return false;
  }
  for (unsigned i = 0; i < sizeof(pad); i++) {
    pad[i] ^= 0x36;
  }
  uint8_t digest[32];
  struct pbl_sha256_ctx ctx;
  pbl_sha256_init(&ctx);
  pbl_sha256_update(&ctx, pad, sizeof(pad));
  pbl_sha256_update(&ctx, "X4OTA1", 6);
  pbl_sha256_update(&ctx, &op, 1);
  pbl_sha256_update(&ctx, data, size);
  pbl_sha256_final(&ctx, digest);
  for (unsigned i = 0; i < sizeof(pad); i++) {
    pad[i] ^= 0x36 ^ 0x5c;
  }
  pbl_sha256_init(&ctx);
  pbl_sha256_update(&ctx, pad, sizeof(pad));
  pbl_sha256_update(&ctx, digest, sizeof(digest));
  pbl_sha256_final(&ctx, digest);
  difference = 0;
  for (unsigned i = 0; i < sizeof(digest); i++) {
    difference |= digest[i] ^ data[size + i];
  }
  return !difference;
}

static bool prv_layout_matches(const uint8_t *expected) {
  // Normalize live CrossPoint NVS back to the packer's erased bytes.
  struct pbl_sha256_ctx ctx;
  pbl_sha256_init(&ctx);
  pbl_sha256_update(&ctx, (const void *)CONFIG_FLASH_BASE, 0x9000);
  memset(s_buffer, 0xff, CHUNK);
  for (unsigned i = 0x9000; i < 0x10000; i += CHUNK) {
    pbl_sha256_update(&ctx, s_buffer, CHUNK);
  }
  pbl_sha256_update(&ctx, (const void *)(CONFIG_FLASH_BASE + 0x10000), 0x10000);
  uint8_t digest[32];
  pbl_sha256_final(&ctx, digest);
  return !memcmp(digest, expected, 32);
}

static enum result prv_begin(const uint8_t *data) {
  if (s_current.confirmed != X4_OTA_CONFIRMED || s_current.generation == UINT32_MAX) {
    return STATE;
  }
  uint32_t size = pbl_get_le32(data);
  if (size <= MARKER_SIZE || size > X4_OTA_SIZE) {
    return INVALID;
  }
  if (!prv_auth(BEGIN, data, 68)) {
    return AUTH;
  }
  if (!prv_layout_matches(data + 36)) {
    return LAYOUT;
  }
  if (battery_get_charge_state().charge_percent < 25) {
    return POWER;
  }
  s_next = (struct x4_ota_record){
    .magic = X4_OTA_MAGIC,
    .size = size,
    .generation = s_current.generation + 1,
    .confirmed = UINT32_MAX
  };
  memcpy(s_next.digest, data + 4, 32);
  s_offset = 0;
  return OK;
}

static enum result prv_data(const uint8_t *data, size_t len) {
  if (!s_next.size || pbl_get_le32(data) != s_offset || len > s_next.size - s_offset ||
      (len != CHUNK && len != s_next.size - s_offset)) {
    return INVALID;
  }
  data += 4;
  if (!s_offset) {
    // Includes the board tag, entry jump and the resource pack's version.
    if (memcmp(data, (const void *)(CONFIG_FLASH_BASE + X4_OTA_A), MARKER_SIZE)) {
      return LAYOUT;
    }
    if (pbl_flash_erase(FLASH, prv_meta(s_slot ^ 1), X4_OTA_SECTOR)) {
      return IO_ERROR;
    }
  }
  uint32_t addr = prv_target(s_offset);
  if (!(s_offset % X4_OTA_SECTOR) && pbl_flash_erase(FLASH, addr, X4_OTA_SECTOR)) {
    return IO_ERROR;
  }
  if (pbl_flash_write(FLASH, addr, data, len)) {
    return IO_ERROR;
  }
  s_offset += len;
  return OK;
}

static enum result prv_trial(const uint8_t *digest) {
  if (!s_next.size || s_next.size != s_offset || memcmp(s_next.digest, digest, 32)) {
    return STATE;
  }
  struct pbl_sha256_ctx ctx;
  pbl_sha256_init(&ctx);
  uint32_t crc = 0;
  for (uint32_t i = 0; i < s_offset; i += CHUNK) {
    size_t len = s_offset - i < CHUNK ? s_offset - i : CHUNK;
    if (pbl_flash_read(FLASH, prv_target(i), s_buffer, len)) {
      return IO_ERROR;
    }
    pbl_sha256_update(&ctx, s_buffer, len);
    crc = X4_OTA_CRC(crc, s_buffer, len);
  }
  uint8_t actual[32];
  pbl_sha256_final(&ctx, actual);
  if (memcmp(actual, digest, 32)) {
    return VERIFY;
  }
  s_next.crc = crc;
  s_next.header_crc = X4_OTA_CRC(0, &s_next, offsetof(struct x4_ota_record, header_crc));
  const uint32_t addr = prv_meta(s_slot ^ 1);
  if (pbl_flash_write(FLASH, addr, &s_next, sizeof(s_next)) ||
      pbl_flash_read(FLASH, addr, s_buffer, sizeof(s_next)) ||
      memcmp(s_buffer, &s_next, sizeof(s_next))) {
    return IO_ERROR;
  }
  return OK;
}

static enum result prv_confirm(const uint8_t *data) {
  if (!prv_auth(CONFIRM, data, 32)) {
    return AUTH;
  }
  if (memcmp(data, s_current.digest, 32)) {
    return VERIFY;
  }
  if (s_current.confirmed == X4_OTA_CONFIRMED) {
    return OK;
  }
  int expected = WATCHING;
  if (!atomic_compare_exchange_strong(&s_trial_state, &expected, CONFIRMING)) {
    return STATE;
  }
  const uint32_t ack = X4_OTA_CONFIRMED;
  const uint32_t addr = prv_meta(s_slot) + offsetof(struct x4_ota_record, confirmed);
  uint32_t readback;
  if (pbl_flash_write(FLASH, addr, &ack, sizeof(ack)) ||
      pbl_flash_read(FLASH, addr, &readback, sizeof(readback)) || readback != ack) {
    atomic_store(&s_trial_state, WATCHING);
    return IO_ERROR;
  }
  s_current.confirmed = ack;
  atomic_store(&s_trial_state, ACCEPTED);
  return OK;
}

static enum result prv_command(uint8_t op, const uint8_t *data, size_t len) {
  if (s_rebooting || !prv_init()) {
    return STATE;
  }
  switch (op) {
    case STATUS:
#ifdef CONFIG_SOC_ESP32S3_LIGHT_SLEEP
      if (!len) {
        static uint64_t next;
        const uint64_t now = pbl_uptime_ms();
        if (now >= next) {
          next = now + 60000U;
          const struct esp32s3_sleep_stats stats = esp32s3_sleep_stats();
          PBL_LOG_INFO("Light sleep: %u/%u ms, wakes %u, rejects %u, faults %u",
                       (unsigned)(stats.ticks / 16000U), (unsigned)now, (unsigned)stats.wakes,
                       (unsigned)stats.rejects, (unsigned)stats.faults);
        }
      }
#endif
#ifdef CONFIG_SOC_ESP32S3_IDLE_XTAL
      if (len == 0 && pbl_uptime_ms() >= 60000) {
        static bool reported;
        if (!reported) {
          reported = true;
          PBL_LOG_INFO("Trial idle: xtal10 %u ms, wfi %u ms, uptime %u ms",
                       (unsigned)(pbl_idle_residency_us(SOC_ESP32S3_IDLE_XTAL) / 1000),
                       (unsigned)(pbl_idle_residency_us(SOC_ESP32S3_IDLE_WFI) / 1000),
                       (unsigned)pbl_uptime_ms());
        }
      }
#endif
      return len == 0 ? OK : INVALID;
    case BEGIN:
      return len == 100 ? prv_begin(data) : INVALID;
    case DATA:
      return len > 4 && len <= CHUNK + 4 ? prv_data(data, len - 4) : INVALID;
    case TRIAL:
      return len == 32 ? prv_trial(data) : INVALID;
    case CONFIRM:
      return len == 64 ? prv_confirm(data) : INVALID;
    default:
      return INVALID;
  }
}

static void prv_receive(struct pbl_pp_session *session, const uint8_t *msg, size_t len) {
  if (len < 5 || !pbl_pp_session_is_system(session)) {
    return;
  }
#if defined(CONFIG_SERVICE_BATTERY_LOG) && !defined(CONFIG_RELEASE)
#ifdef CONFIG_SOC_ESP32S3_LIGHT_SLEEP
  if (msg[0] == SLEEP_STATS && len == 5) {
    const struct esp32s3_sleep_stats s = esp32s3_sleep_stats();
    const uint32_t fields[] = {
      1, (uint32_t)pbl_uptime_ms(), (uint32_t)(s.ticks / 16000U), s.wakes, s.rejects, s.faults,
      s.disconnects, s.timeouts, s.last_reason, s.last_drop_ms, s.retries, s.late, s.stalled,
      s.interval, s.latency, s.reset_cause, s.flags, s.wait_ms, s.radio_windows, s.max_sleep_us,
    };
    uint8_t report[11 + sizeof(fields)] = {2, 0xe6};
    memcpy(report + 6, msg, 5);
    for (size_t i = 0; i < sizeof(fields) / sizeof(fields[0]); i++) {
      pbl_put_le32(fields[i], report + 11 + 4 * i);
    }
    pbl_pp_send(session, PBL_PP_ENDPOINT_GET_BYTES, report, sizeof(report),
                PBL_PP_DEFAULT_TIMEOUT_MS);
    return;
  }
#endif
  if (msg[0] == RECENT_BATTERY && len == 5) {
    // A single GET_BYTES reply avoids raising BLE responsiveness for a bank download.
    uint8_t recent[11 + 128] = {2, 0xe5};
    memcpy(recent + 6, msg, 5);
    size_t bytes = battery_log_recent(recent + 11, sizeof(recent) - 11);
    pbl_pp_send(session, PBL_PP_ENDPOINT_GET_BYTES, recent, 11 + bytes, PBL_PP_DEFAULT_TIMEOUT_MS);
    return;
  }
#endif
  enum result result = prv_command(msg[0], msg + 5, len - 5);
  // CoreApp forwards only decoded replies. Return the status record as
  // GET_BYTES object data (transaction 0xe4, offset 0) for its developer relay.
  uint8_t frame[6 + 47] = {2, 0xe4};
  uint8_t *reply = frame + 6;
  memcpy(reply, msg, 5);
  reply[5] = result;
  reply[6] = s_slot;
  pbl_put_le32(s_offset, reply + 7);
  pbl_put_le32(X4_OTA_SIZE, reply + 11);
  memcpy(reply + 15, s_current.digest, 32);
  if (result == OK && (msg[0] == BEGIN || msg[0] == DATA)) {
    pbl_pp_session_set_responsiveness(session, &s_fast, PBL_BT_RESPONSE_TIME_MIN, 10);
  }
  if (!pbl_pp_send(session, PBL_PP_ENDPOINT_GET_BYTES, frame, sizeof(frame),
                   PBL_PP_DEFAULT_TIMEOUT_MS) &&
      result == OK && msg[0] == TRIAL) {
    s_rebooting = true;
    pbl_delayed_work_reschedule(&pbl_sys_workq, &s_reboot, PBL_MSEC(1200));
  }
}

PBL_PP_ENDPOINT_DEFINE(ENDPOINT, PBL_PP_ACCESS_PRIVATE, prv_receive);
