/* SPDX-FileCopyrightText: 2026 Core Devices LLC */
/* SPDX-License-Identifier: Apache-2.0 */

// NimBLE to Espressif's on-chip controller, over its virtual HCI: whole H4 packets both ways,
// modeled on ESP-IDF's esp_nimble_hci.c. The controller calls back in its own thread.
//
// The controller is used once armed (btc arm, then a reset, or at every boot with
// ESP32C3_BT_ARMED_BY_DEFAULT) and if its last bring-up did not fail; the transport answers like
// the fake one otherwise, so the host still synchronises. That is decided once per boot.

#include <stdint.h>
#include <string.h>

#ifdef CONFIG_SOC_ESP32
#include <mbedtls/aes.h>
#include <pbl/kernel/mutex.h>
#endif
#include <pbl/kernel/sem.h>
#include <pbl/logging/logging.h>

#include <esp32c3_bt.h>

// clang-format off
#include <os/os_mbuf.h>
// clang-format on
#include "hci_fake.h"

#ifdef CONFIG_SOC_ESP32
#include <nimble/ble.h>
#include <os/endian.h>
#endif
#include <nimble/hci_common.h>
#include <nimble/transport.h>
#include <nimble/transport/hci_h4.h>
#include <nimble/transport_impl.h>

PBL_LOG_MODULE_DECLARE(nimble, CONFIG_NIMBLE_LOG_LEVEL);

#define VHCI_TIMEOUT_MS 2000U

static bool s_use_controller;
static bool s_real;
static PBL_SEM_DEFINE(s_send_avail, 1, 1);

#ifdef CONFIG_SOC_ESP32
// Original ESP32 BT 4.2 controller lacks BT 5.0 privacy mode and reliable controller RPA
// resolution (ESP-IDF forces BLE_HOST_BASED_PRIVACY on ESP32). Intercept resolving-list HCI
// commands here and resolve peer RPAs in LE connection complete events with AES-128 ah().
#define ESP32_RL_MAX 4U

struct esp32_rl_entry {
  bool used;
  uint8_t addr_type;
  uint8_t id_addr[6];
  uint8_t irk_be[16];
};

static PBL_MUTEX_DEFINE(s_rl_lock);
static struct esp32_rl_entry s_rl[ESP32_RL_MAX];
static bool s_rl_enabled;
static mbedtls_aes_context s_rl_aes;

static bool prv_irk_is_nonzero(const uint8_t irk[16]) {
  for (size_t i = 0U; i < 16U; i++) {
    if (irk[i] != 0U) {
      return true;
    }
  }
  return false;
}

static bool prv_rpa_match_locked(const uint8_t rpa[6], const uint8_t irk_be[16]) {
  uint8_t pt[16] = {0};
  uint8_t ct[16];

  pt[13] = rpa[5];
  pt[14] = rpa[4];
  pt[15] = rpa[3];

  mbedtls_aes_init(&s_rl_aes);
  mbedtls_aes_setkey_enc(&s_rl_aes, irk_be, 128U);
  int rc = mbedtls_aes_crypt_ecb(&s_rl_aes, MBEDTLS_AES_ENCRYPT, pt, ct);
  mbedtls_aes_free(&s_rl_aes);

  return rc == 0 && ct[15] == rpa[0] && ct[14] == rpa[1] && ct[13] == rpa[2];
}

static bool prv_esp32_resolve_rpa(const uint8_t rpa[6], uint8_t *id_type_out,
                                  uint8_t id_addr_out[6]) {
  if ((rpa[5] & 0xC0U) != 0x40U) {
    return false;
  }

  bool found = false;
  pbl_mutex_lock(&s_rl_lock, PBL_FOREVER);
  if (s_rl_enabled) {
    for (size_t i = 0U; i < ESP32_RL_MAX; i++) {
      if (s_rl[i].used && prv_rpa_match_locked(rpa, s_rl[i].irk_be)) {
        *id_type_out = s_rl[i].addr_type;
        memcpy(id_addr_out, s_rl[i].id_addr, 6U);
        found = true;
        break;
      }
    }
  }
  pbl_mutex_unlock(&s_rl_lock);
  return found;
}

static void prv_esp32_resolve_conn_evt(struct ble_hci_ev *ev) {
  if (ev->opcode != BLE_HCI_EVCODE_LE_META || ev->length < 1U) {
    return;
  }

  uint8_t id_type = 0U;
  uint8_t id_addr[6];

  if (ev->data[0] == BLE_HCI_LE_SUBEV_ENH_CONN_COMPLETE &&
      ev->length == sizeof(struct ble_hci_ev_le_subev_enh_conn_complete)) {
    struct ble_hci_ev_le_subev_enh_conn_complete *enh = (void *)ev->data;
    if (enh->status == BLE_ERR_SUCCESS && enh->peer_addr_type == BLE_ADDR_RANDOM &&
        prv_esp32_resolve_rpa(enh->peer_addr, &id_type, id_addr)) {
      memcpy(enh->peer_rpa, enh->peer_addr, 6U);
      enh->peer_addr_type = (uint8_t)(id_type + 2U);
      memcpy(enh->peer_addr, id_addr, 6U);
    }
  } else if (ev->data[0] == BLE_HCI_LE_SUBEV_CONN_COMPLETE &&
             ev->length == sizeof(struct ble_hci_ev_le_subev_conn_complete) &&
             sizeof(*ev) + sizeof(struct ble_hci_ev_le_subev_enh_conn_complete) <=
                 MYNEWT_VAL(BLE_TRANSPORT_EVT_SIZE)) {
    struct ble_hci_ev_le_subev_conn_complete conn;
    memcpy(&conn, ev->data, sizeof(conn));
    if (conn.status == BLE_ERR_SUCCESS && conn.peer_addr_type == BLE_ADDR_RANDOM &&
        prv_esp32_resolve_rpa(conn.peer_addr, &id_type, id_addr)) {
      struct ble_hci_ev_le_subev_enh_conn_complete *enh = (void *)ev->data;
      ev->length = sizeof(*enh);
      enh->subev_code = BLE_HCI_LE_SUBEV_ENH_CONN_COMPLETE;
      enh->status = conn.status;
      enh->conn_handle = conn.conn_handle;
      enh->role = conn.role;
      enh->peer_addr_type = (uint8_t)(id_type + 2U);
      memcpy(enh->peer_addr, id_addr, 6U);
      memset(enh->local_rpa, 0, sizeof(enh->local_rpa));
      memcpy(enh->peer_rpa, conn.peer_addr, 6U);
      enh->conn_itvl = conn.conn_itvl;
      enh->conn_latency = conn.conn_latency;
      enh->supervision_timeout = conn.supervision_timeout;
      enh->mca = conn.mca;
    }
  }
}

static int prv_esp32_reply_cc(struct ble_hci_cmd *cmd, uint8_t status, const uint8_t *rp,
                              uint8_t rp_len) {
  struct ble_hci_ev *ev = ble_transport_alloc_evt(0);
  int rc;

  if (ev == NULL) {
    ble_transport_free(cmd);
    return BLE_ERR_MEM_CAPACITY;
  }

  struct ble_hci_ev_command_complete *cc = (void *)ev->data;
  ev->opcode = BLE_HCI_EVCODE_COMMAND_COMPLETE;
  ev->length = (uint8_t)(sizeof(*cc) + rp_len);
  cc->num_packets = 1U;
  cc->opcode = cmd->opcode;
  cc->status = status;
  if (rp_len > 0U && rp != NULL) {
    memcpy(cc->return_params, rp, rp_len);
  }
  rc = ble_transport_to_hs_evt(ev);
  ble_transport_free(cmd);
  return rc;
}

static bool prv_esp32_intercept_cmd(struct ble_hci_cmd *cmd, int *rc_out) {
  const uint16_t op = le16toh(cmd->opcode);

  if (op == BLE_HCI_OP(BLE_HCI_OGF_CTLR_BASEBAND, BLE_HCI_OCF_CB_RESET)) {
    pbl_mutex_lock(&s_rl_lock, PBL_FOREVER);
    memset(s_rl, 0, sizeof(s_rl));
    s_rl_enabled = false;
    pbl_mutex_unlock(&s_rl_lock);
    return false;
  }

  switch (op) {
    case BLE_HCI_OP(BLE_HCI_OGF_LE, BLE_HCI_OCF_LE_ADD_RESOLV_LIST): {
      uint8_t status = BLE_ERR_INV_HCI_CMD_PARMS;
      if (cmd->length == sizeof(struct ble_hci_le_add_resolv_list_cp)) {
        const struct ble_hci_le_add_resolv_list_cp *cp = (const void *)cmd->data;
        status = BLE_ERR_SUCCESS;
        if (prv_irk_is_nonzero(cp->peer_irk)) {
          pbl_mutex_lock(&s_rl_lock, PBL_FOREVER);
          struct esp32_rl_entry *slot = NULL;
          for (size_t i = 0U; i < ESP32_RL_MAX; i++) {
            if (s_rl[i].used && s_rl[i].addr_type == cp->peer_addr_type &&
                memcmp(s_rl[i].id_addr, cp->peer_id_addr, 6U) == 0) {
              slot = &s_rl[i];
              break;
            }
            if (!s_rl[i].used && slot == NULL) {
              slot = &s_rl[i];
            }
          }
          if (slot != NULL) {
            slot->used = true;
            slot->addr_type = cp->peer_addr_type;
            memcpy(slot->id_addr, cp->peer_id_addr, 6U);
            for (size_t i = 0U; i < 16U; i++) {
              slot->irk_be[i] = cp->peer_irk[15U - i];
            }
          } else {
            status = BLE_ERR_MEM_CAPACITY;
          }
          pbl_mutex_unlock(&s_rl_lock);
        }
      }
      *rc_out = prv_esp32_reply_cc(cmd, status, NULL, 0U);
      return true;
    }
    case BLE_HCI_OP(BLE_HCI_OGF_LE, BLE_HCI_OCF_LE_RMV_RESOLV_LIST): {
      if (cmd->length == sizeof(struct ble_hci_le_rmv_resolve_list_cp)) {
        const struct ble_hci_le_rmv_resolve_list_cp *cp = (const void *)cmd->data;
        pbl_mutex_lock(&s_rl_lock, PBL_FOREVER);
        for (size_t i = 0U; i < ESP32_RL_MAX; i++) {
          if (s_rl[i].used && s_rl[i].addr_type == cp->peer_addr_type &&
              memcmp(s_rl[i].id_addr, cp->peer_id_addr, 6U) == 0) {
            s_rl[i].used = false;
          }
        }
        pbl_mutex_unlock(&s_rl_lock);
      }
      *rc_out = prv_esp32_reply_cc(cmd, BLE_ERR_SUCCESS, NULL, 0U);
      return true;
    }
    case BLE_HCI_OP(BLE_HCI_OGF_LE, BLE_HCI_OCF_LE_CLR_RESOLV_LIST):
      pbl_mutex_lock(&s_rl_lock, PBL_FOREVER);
      memset(s_rl, 0, sizeof(s_rl));
      pbl_mutex_unlock(&s_rl_lock);
      *rc_out = prv_esp32_reply_cc(cmd, BLE_ERR_SUCCESS, NULL, 0U);
      return true;
    case BLE_HCI_OP(BLE_HCI_OGF_LE, BLE_HCI_OCF_LE_RD_RESOLV_LIST_SIZE): {
      const uint8_t size = ESP32_RL_MAX;
      *rc_out = prv_esp32_reply_cc(cmd, BLE_ERR_SUCCESS, &size, sizeof(size));
      return true;
    }
    case BLE_HCI_OP(BLE_HCI_OGF_LE, BLE_HCI_OCF_LE_SET_ADDR_RES_EN):
      pbl_mutex_lock(&s_rl_lock, PBL_FOREVER);
      s_rl_enabled = (cmd->length >= 1U && cmd->data[0] != 0U);
      pbl_mutex_unlock(&s_rl_lock);
      *rc_out = prv_esp32_reply_cc(cmd, BLE_ERR_SUCCESS, NULL, 0U);
      return true;
    case BLE_HCI_OP(BLE_HCI_OGF_LE, BLE_HCI_OCF_LE_SET_RPA_TMO):
    case BLE_HCI_OP(BLE_HCI_OGF_LE, BLE_HCI_OCF_LE_SET_PRIVACY_MODE):
      *rc_out = prv_esp32_reply_cc(cmd, BLE_ERR_SUCCESS, NULL, 0U);
      return true;
    default:
      return false;
  }
}
#endif

static void prv_send_available(void) {
  pbl_sem_give(&s_send_avail);
}

static int prv_recv(uint8_t *data, uint16_t len) {
  if (len < 1U) {
    return 0;
  }

  if (data[0] == HCI_H4_EVT) {
    const uint16_t totlen = sizeof(struct ble_hci_ev) + (len > 2U ? data[2] : 0U);
    bool discardable;
    struct ble_hci_ev *ev;

    if (len < 3U || totlen > len - 1U || totlen > MYNEWT_VAL(BLE_TRANSPORT_EVT_SIZE)) {
      PBL_LOG_ERR("HCI event of %u bytes dropped", len);
      return 0;
    }
    // Advertising reports may be dropped when out of buffers
    discardable =
        data[1] == BLE_HCI_EVCODE_LE_META && len > 3U && data[3] == BLE_HCI_LE_SUBEV_ADV_RPT;
    ev = ble_transport_alloc_evt(discardable);
    if (ev == NULL) {
      if (!discardable) {
        PBL_LOG_ERR("EVT alloc failed");
      }
      return 0;
    }
    memcpy(ev, &data[1], totlen);
#ifdef CONFIG_SOC_ESP32
    prv_esp32_resolve_conn_evt(ev);
#endif
    (void)ble_transport_to_hs_evt(ev);
  } else if (data[0] == HCI_H4_ACL) {
    struct os_mbuf *om;

    // The header, then a payload of at most BLE_TRANSPORT_ACL_SIZE, its length in bytes 3-4
    if (len - 1U < BLE_HCI_DATA_HDR_SZ ||
        len - 1U - BLE_HCI_DATA_HDR_SZ > MYNEWT_VAL(BLE_TRANSPORT_ACL_SIZE) ||
        (uint16_t)(data[3] | (data[4] << 8)) != len - 1U - BLE_HCI_DATA_HDR_SZ) {
      PBL_LOG_ERR("HCI ACL of %u bytes dropped", len);
      return 0;
    }
    om = ble_transport_alloc_acl_from_ll();
    if (om == NULL) {
      PBL_LOG_ERR("ACL alloc failed");
      return 0;
    }
    if (os_mbuf_append(om, &data[1], len - 1U) != 0) {
      os_mbuf_free_chain(om);
      return 0;
    }
    (void)ble_transport_to_hs_acl(om);
  }

  return 0;
}

static const struct esp32c3_bt_vhci_callbacks s_vhci_cb = {
  .send_available = prv_send_available,
  .recv = prv_recv,
};

void ble_transport_ll_init(void) {
  // Defer hardware initialization until the host starts, including at boot in airplane mode.
  s_use_controller = esp32c3_bt_armed() && !esp32c3_bt_failed();
  if (!s_use_controller) {
    PBL_LOG_DBG("Espressif controller unarmed or unavailable: fake HCI");
  }
}

int nimble_port_pebble_hci_resume(void) {
  if (!s_use_controller) {
    return 0;
  }
  int ret = esp32c3_bt_start();
  if (ret == 0) {
    ret = esp32c3_bt_vhci_register(&s_vhci_cb);
  }
  if (ret != 0) {
    PBL_LOG_ERR("Espressif controller unavailable (%d)", ret);
    if (!s_real) {
      s_use_controller = false;
      return 0;
    }
    return ret;
  }

  s_real = true;
  if (esp32c3_bt_vhci_send_available()) {
    pbl_sem_give(&s_send_avail);
  }
  return 0;
}

void nimble_port_pebble_hci_suspend(void) {
  if (s_real && esp32c3_bt_controller_disable() != 0) {
    PBL_LOG_ERR("Bluetooth controller did not suspend");
  }
}

static int prv_send(uint8_t *pkt, uint16_t len) {
  if (pbl_sem_take(&s_send_avail, PBL_MSEC(VHCI_TIMEOUT_MS)) != 0) {
    return BLE_ERR_MEM_CAPACITY;
  }
  esp32c3_bt_vhci_send(pkt, len);
  return 0;
}

int ble_transport_to_ll_cmd_impl(void *buf) {
  struct ble_hci_cmd *cmd = buf;
  uint8_t pkt[1U + sizeof(*cmd) + UINT8_MAX];
  uint16_t len;
  int rc;

  if (!s_real) {
    return hci_fake_cmd(buf);
  }
#ifdef CONFIG_SOC_ESP32
  if (prv_esp32_intercept_cmd(cmd, &rc)) {
    return rc;
  }
#endif

  len = (uint16_t)(sizeof(*cmd) + cmd->length);
  pkt[0] = HCI_H4_CMD;
  memcpy(&pkt[1], cmd, len);
  ble_transport_free(buf);

  rc = prv_send(pkt, len + 1U);
  if (rc != 0) {
    PBL_LOG_ERR("HCI command not sent (%d)", rc);
  }
  return rc;
}

int ble_transport_to_ll_acl_impl(struct os_mbuf *om) {
  uint8_t pkt[1U + MYNEWT_VAL(BLE_TRANSPORT_ACL_SIZE) + BLE_HCI_DATA_HDR_SZ];
  uint16_t len = OS_MBUF_PKTLEN(om);
  int rc = 0;

  if (s_real && len > 0U && len <= sizeof(pkt) - 1U) {
    pkt[0] = HCI_H4_ACL;
    (void)os_mbuf_copydata(om, 0, len, &pkt[1]);
    rc = prv_send(pkt, len + 1U);
  }
  os_mbuf_free_chain(om);

  return rc;
}

int ble_transport_to_ll_iso_impl(struct os_mbuf *om) {
  os_mbuf_free_chain(om);
  return 0;
}
