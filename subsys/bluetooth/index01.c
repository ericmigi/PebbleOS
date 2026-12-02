/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

#include <pbl/logging/logging.h>
#include <pebble/services/index_ring.h>
#include <pbl/util/math.h>

#include <host/ble_gap.h>
#include <host/ble_hs.h>
#include <host/ble_hs_adv.h>
#include <nimble/nimble_npl.h>
#include <nimble/nimble_port.h>

// Index 01 ring: service UUID 607B5C9B-3700-4E94-F44A-2DF900BCB0C3, manufacturer
// data = company ID (2) + fingerprint (4) + collection count (1) + flags (1).
static const ble_uuid128_t s_index01_uuid = BLE_UUID128_INIT(
    0xc3, 0xb0, 0xbc, 0x00, 0xf9, 0x2d, 0x4a, 0xf4, 0x94, 0x4e, 0x00, 0x37, 0x9b, 0x5c, 0x7b, 0x60);
#define INDEX01_FLAG_RECORDING 0x20
// While the button is down the ring sends only a fast beacon: manufacturer data of this one byte.
#define INDEX01_BEACON 0x01

#define INDEX01_MAX_RINGS 4

// Scan tuning: duty cycle = window / interval. See tools/index01_bench/README.md.
// The window only needs to catch the fast beacon, which the ring sends at 800 Hz.
#define INDEX01_SCAN_ITVL_MS     100
#define INDEX01_SCAN_WIN_MS      2.5
// Scan faster while a ring is held (so a release is heard quickly) and for a while after
// Index opens or answers (so a follow-up press is heard).
#define INDEX01_FAST_ITVL_MS     20
#define INDEX01_BOOST_MS         60000
// Keep the fast scan this long after a release, so the next press of a double click is heard.
#define INDEX01_LINGER_MS        1000
#define INDEX01_SCAN_FILTER_DUPS 0
#define INDEX01_SCAN_PASSIVE     1
// A held ring not heard for this long counts as released, in case it rotates its address
// mid-press. A weak ring can go unheard for seconds while held, so this matches Index's
// longest recording; the release adverts are caught by the fast scan.
#define INDEX01_STALE_MS         (2 * 60 * 1000)
#define INDEX01_STALE_CHECK_MS   500
// A ring held by the fast beacon is heard in every scan window, so this many silent windows
// mean it was released.
#define INDEX01_BEACON_MISSES    3

typedef struct {
  ble_addr_t addr;
  char name[24];
  uint32_t fingerprint;
  bool recording;
  ble_npl_time_t heard;   // last advert while recording
  bool beacon;            // held by the fast beacon
} Index01Ring;

// ponytail: small table keyed by address; a ring that rotates its random
// address shows up as a new entry.
static Index01Ring s_rings[INDEX01_MAX_RINGS];
static int s_num_rings;
static int s_next_slot;
// Table only touched on the host task; other tasks bump s_gen to have it cleared there.
static uint32_t s_table_gen;
static volatile uint32_t s_gen;
static volatile bool s_scan_wanted;
static volatile bool s_host_up;
static volatile uint32_t s_boost_until;
static volatile bool s_boosted;
// Host task only.
static ble_npl_time_t s_linger_until;
static bool s_lingering;
static uint32_t s_itvl_ms;
static struct ble_npl_callout s_speed_timer;
static bool s_speed_timer_ready;

static Index01Ring *prv_find_ring(const ble_addr_t *addr) {
  for (int i = 0; i < s_num_rings; i++) {
    if (ble_addr_cmp(&s_rings[i].addr, addr) == 0) {
      return &s_rings[i];
    }
  }
  return nullptr;
}

static bool prv_has_index01_uuid(const struct ble_hs_adv_fields *f) {
  for (int i = 0; i < f->num_uuids128; i++) {
    if (ble_uuid_cmp(&f->uuids128[i].u, &s_index01_uuid.u) == 0) {
      return true;
    }
  }
  return false;
}

static bool prv_any_recording(void) {
  for (int i = 0; i < s_num_rings; i++) {
    if (s_rings[i].recording) {
      return true;
    }
  }
  return false;
}

static int prv_index_scan_event(struct ble_gap_event *event, void *arg);
static void prv_request_speed(void);
static void prv_sync_scan(struct ble_npl_event *ev);

static int32_t prv_fast_left(void) {
  const int32_t boost = s_boosted ? (int32_t)(s_boost_until - ble_npl_time_get()) : 0;
  const int32_t linger = s_lingering ? (int32_t)(s_linger_until - ble_npl_time_get()) : 0;
  return PBL_MAX(boost, linger);
}

static uint32_t prv_wanted_itvl_ms(void) {
  return (prv_any_recording() || prv_fast_left() > 0) ? INDEX01_FAST_ITVL_MS
                                                      : INDEX01_SCAN_ITVL_MS;
}

static struct ble_npl_callout s_stale_timer;
static bool s_stale_timer_ready;

static uint32_t prv_beacon_gap_ms(void) {
  return INDEX01_BEACON_MISSES * PBL_MAX(s_itvl_ms, INDEX01_FAST_ITVL_MS);
}

static uint32_t prv_stale_check_ms(void) {
  for (int i = 0; i < s_num_rings; i++) {
    if (s_rings[i].recording && s_rings[i].beacon) {
      return prv_beacon_gap_ms() / INDEX01_BEACON_MISSES;
    }
  }
  return INDEX01_STALE_CHECK_MS;
}

static void prv_set_recording(Index01Ring *ring, bool recording) {
  // One input for all rings: held while any of them is held.
  bool was_held = prv_any_recording();
  ring->recording = recording;
  if (prv_any_recording() != was_held && s_table_gen == s_gen) {
    index_ring_report(!was_held);
  }
  if (recording) {
    ring->heard = ble_npl_time_get();
    ble_npl_callout_reset(&s_stale_timer, ble_npl_time_ms_to_ticks32(prv_stale_check_ms()));
  } else {
    s_linger_until = ble_npl_time_get() + ble_npl_time_ms_to_ticks32(INDEX01_LINGER_MS);
    s_lingering = true;
  }
  prv_request_speed();
}

// Host task, every prv_stale_check_ms() while a ring is held.
static void prv_stale_check(struct ble_npl_event *ev) {
  const ble_npl_time_t now = ble_npl_time_get();
  for (int i = 0; i < s_num_rings; i++) {
    Index01Ring *ring = &s_rings[i];
    const uint32_t stale_ms = ring->beacon ? prv_beacon_gap_ms() : INDEX01_STALE_MS;
    if (ring->recording && now - ring->heard >= ble_npl_time_ms_to_ticks32(stale_ms)) {
      PBL_LOG_INFO("Index 01 #%d not heard while held: released", i);
      prv_set_recording(ring, false);
    }
  }
  if (prv_any_recording()) {
    ble_npl_callout_reset(&s_stale_timer, ble_npl_time_ms_to_ticks32(prv_stale_check_ms()));
  }
}

static int prv_start_scan(uint32_t itvl_ms) {
  uint8_t own_addr_type;
  int rc = ble_hs_id_infer_auto(0, &own_addr_type);
  if (rc != 0) {
    return rc;
  }

  const struct ble_gap_disc_params params = {
    .itvl = BLE_GAP_SCAN_ITVL_MS(itvl_ms),
    .window = BLE_GAP_SCAN_WIN_MS(INDEX01_SCAN_WIN_MS),
    .filter_duplicates = INDEX01_SCAN_FILTER_DUPS,
    .passive = INDEX01_SCAN_PASSIVE,
  };
  return ble_gap_disc(own_addr_type, BLE_HS_FOREVER, &params, prv_index_scan_event, nullptr);
}

static int prv_index_scan_event(struct ble_gap_event *event, void *arg) {
  if (event->type == BLE_GAP_EVENT_DISC_COMPLETE) {
    // The host ends discovery when it preempts GAP, e.g. to update the
    // resolving list after bonding; resume it.
    PBL_LOG_INFO("Index 01 scan ended reason=%d", event->disc_complete.reason);
    s_itvl_ms = 0;
    prv_sync_scan(nullptr);
    return 0;
  }
  if (event->type != BLE_GAP_EVENT_DISC || !s_host_up || !s_scan_wanted) {
    return 0;
  }

  if (s_table_gen != s_gen) {
    s_table_gen = s_gen;
    s_num_rings = 0;
    s_next_slot = 0;
  }

  struct ble_hs_adv_fields f;
  if (ble_hs_adv_parse_fields(&f, event->disc.data, event->disc.length_data) != 0) {
    return 0;
  }

  const ble_addr_t *addr = &event->disc.addr;
  Index01Ring *ring = prv_find_ring(addr);

  const bool beacon = f.mfg_data != NULL && f.mfg_data_len == 1 && f.mfg_data[0] == INDEX01_BEACON;
  // UUID, name and manufacturer data may arrive in separate ADV / SCAN_RSP packets. A short scan
  // window rarely catches a normal advert, so the beacon alone also identifies a ring.
  if (ring == nullptr) {
    if (!beacon && !prv_has_index01_uuid(&f)) {
      return 0;
    }
    // Rings rotate their random address; once full, reuse the oldest slot.
    if (s_num_rings < INDEX01_MAX_RINGS) {
      s_num_rings++;
    }
    ring = &s_rings[s_next_slot];
    s_next_slot = (s_next_slot + 1) % INDEX01_MAX_RINGS;
    *ring = (Index01Ring){.addr = *addr};
    char addr_str[18];
    snprintf(addr_str, sizeof(addr_str), "%02x:%02x:%02x:%02x:%02x:%02x", addr->val[5],
             addr->val[4], addr->val[3], addr->val[2], addr->val[1], addr->val[0]);
    PBL_LOG_INFO("Index 01 #%d found addr=%s type=%u rssi=%d", (int)(ring - s_rings), addr_str,
                 addr->type, event->disc.rssi);
  }

  if (f.name != NULL && ring->name[0] == '\0') {
    size_t len = PBL_MIN(f.name_len, sizeof(ring->name) - 1);
    memcpy(ring->name, f.name, len);
    ring->name[len] = '\0';
    PBL_LOG_DBG("Index 01 #%d name='%s'", (int)(ring - s_rings), ring->name);
  }

  if (!beacon) {
    if (f.mfg_data == NULL || f.mfg_data_len < 8) {
      return 0;
    }
    uint32_t fingerprint = f.mfg_data[2] | (f.mfg_data[3] << 8) | (f.mfg_data[4] << 16) |
                           ((uint32_t)f.mfg_data[5] << 24);
    if (fingerprint != ring->fingerprint) {
      ring->fingerprint = fingerprint;
      PBL_LOG_DBG("Index 01 #%d company=0x%04x fingerprint=0x%08" PRIx32, (int)(ring - s_rings),
                  f.mfg_data[0] | (f.mfg_data[1] << 8), fingerprint);
    }
  }

  if (!s_stale_timer_ready) {
    ble_npl_callout_init(&s_stale_timer, nimble_port_get_dflt_eventq(), prv_stale_check, nullptr);
    s_stale_timer_ready = true;
  }
  bool recording = beacon || (f.mfg_data[7] & INDEX01_FLAG_RECORDING) != 0;
  if (recording) {
    ring->beacon = beacon;
  }
  if (recording && ring->recording) {
    const ble_npl_time_t now = ble_npl_time_get();
    if (now - ring->heard >= ble_npl_time_ms_to_ticks32(1000)) {
      PBL_LOG_INFO("Index 01 #%d heard after %d ms", (int)(ring - s_rings),
                   (int)ble_npl_time_ticks_to_ms32(now - ring->heard));
    }
    ring->heard = now;
  }
  if (recording != ring->recording) {
    prv_set_recording(ring, recording);
    PBL_LOG_INFO("Index 01 #%d '%s' button %s rssi=%d flags=0x%02x", (int)(ring - s_rings),
                ring->name, recording ? "DOWN" : "UP", event->disc.rssi,
                beacon ? INDEX01_BEACON : f.mfg_data[7]);
  }
  return 0;
}

// Host task, the only place discovery starts or stops: brings it in line with what's wanted.
// s_itvl_ms is the running scan's interval, 0 when stopped.
static void prv_sync_scan(struct ble_npl_event *ev) {
  if (s_lingering && (int32_t)(s_linger_until - ble_npl_time_get()) <= 0) {
    s_lingering = false;
  }
  const int32_t fast_left = prv_fast_left();
  if (fast_left > 0) {
    ble_npl_callout_reset(&s_speed_timer, (ble_npl_time_t)fast_left);
  }
  if (!s_host_up) {
    return;
  }
  const uint32_t want = s_scan_wanted ? prv_wanted_itvl_ms() : 0;
  if (want == s_itvl_ms) {
    return;
  }
  int rc = 0;
  if (s_itvl_ms != 0) {
    // The cancel ends discovery without a DISC_COMPLETE event.
    rc = ble_gap_disc_cancel();
    if (rc == 0 || rc == BLE_HS_EALREADY) {
      s_itvl_ms = 0;
      rc = 0;
    }
  }
  if (rc == 0 && want != 0) {
    rc = prv_start_scan(want);
    if (rc == 0) {
      s_itvl_ms = want;
    }
  }
  PBL_LOG_INFO("Index 01 scan every %d ms rc=%d", (int)s_itvl_ms, rc);
  if (rc != 0) {
    ble_npl_callout_reset(&s_speed_timer, ble_npl_time_ms_to_ticks32(1000));
  }
}

// Any task, also scan callbacks: the restart runs on the host task.
static void prv_request_speed(void) {
  if (s_speed_timer_ready) {
    ble_npl_callout_reset(&s_speed_timer, 0);
  }
}

void pbl_bt_index01_boost(bool on) {
  s_boost_until = ble_npl_time_get() + ble_npl_time_ms_to_ticks32(INDEX01_BOOST_MS);
  s_boosted = on;
  prv_request_speed();
}

void pbl_bt_index01_scan_set(bool enabled) {
  if (enabled == s_scan_wanted) {
    return;
  }
  if (!enabled) {
    s_gen++;
  }
  s_scan_wanted = enabled;
  prv_request_speed();
}

void pbl_bt_index01_handle_host_synced(void) {
  if (!s_speed_timer_ready) {
    ble_npl_callout_init(&s_speed_timer, nimble_port_get_dflt_eventq(), prv_sync_scan, nullptr);
    s_speed_timer_ready = true;
  }
  s_host_up = true;
  s_itvl_ms = 0;
  if (index_ring_get_scan_enabled()) {
    s_scan_wanted = true;
  }
  prv_sync_scan(nullptr);
}

// Before the host stops: no restart on its DISC_COMPLETE, no reports from late advertisements.
void pbl_bt_index01_handle_host_stopping(void) {
  s_host_up = false;
}

// Once no scan callback can run any more.
void pbl_bt_index01_handle_host_stopped(void) {
  s_host_up = false;
  s_itvl_ms = 0;
  s_gen++;
  index_ring_report(false);
}
