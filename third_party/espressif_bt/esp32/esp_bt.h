/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-FileCopyrightText: 2026 Core Devices LLC
 *
 * SPDX-License-Identifier: Apache-2.0
 */

// The ESP32 Bluetooth controller library's interface, from ESP-IDF 5.5.5
// components/bt/include/esp32/include/esp_bt.h, cut down to BLE only.

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define SOC_MEM_BT_DATA_START     0x3ffae6e0U
#define SOC_MEM_BT_DATA_END       0x3ffaff10U
#define SOC_MEM_BT_EM_BTDM0_START 0x3ffb0000U
#define SOC_MEM_BT_EM_BTDM0_END   0x3ffb09a8U
#define SOC_MEM_BT_EM_BLE_START   0x3ffb09a8U
#define SOC_MEM_BT_EM_BLE_END     0x3ffb1ddcU
#define SOC_MEM_BT_EM_BTDM1_START 0x3ffb1ddcU
#define SOC_MEM_BT_EM_BTDM1_END   0x3ffb2730U
#define SOC_MEM_BT_BSS_START      0x3ffb8000U
#define SOC_MEM_BT_BSS_END        0x3ffb9a20U
#define SOC_MEM_BT_MISC_START     0x3ffbdb28U
#define SOC_MEM_BT_MISC_END       0x3ffbdb5cU

#define ESP_BT_CONTROLLER_CONFIG_MAGIC_VAL 0x20250318U

typedef enum {
  ESP_BT_MODE_IDLE = 0x00,
  ESP_BT_MODE_BLE = 0x01,
  ESP_BT_MODE_CLASSIC_BT = 0x02,
  ESP_BT_MODE_BTDM = 0x03,
} esp_bt_mode_t;

typedef struct {
  uint16_t controller_task_stack_size;
  uint8_t controller_task_prio;
  uint8_t hci_uart_no;
  uint32_t hci_uart_baudrate;
  uint8_t scan_duplicate_mode;
  uint8_t scan_duplicate_type;
  uint16_t normal_adv_size;
  uint16_t mesh_adv_size;
  uint16_t send_adv_reserved_size;
  uint32_t controller_debug_flag;
  uint8_t mode;
  uint8_t ble_max_conn;
  uint8_t bt_max_acl_conn;
  uint8_t bt_sco_datapath;
  bool auto_latency;
  bool bt_legacy_auth_vs_evt;
  uint8_t bt_max_sync_conn;
  uint8_t ble_sca;
  uint8_t pcm_role;
  uint8_t pcm_polar;
  uint8_t pcm_fsyncshp;
  bool hli;
  uint8_t enc_key_sz_min;
  uint16_t dup_list_refresh_period;
  bool ble_scan_backoff;
  uint8_t ble_llcp_disc_flag;
  bool ble_aa_check;
  uint8_t ble_chan_ass_en;
  uint8_t ble_ping_en;
  uint32_t magic;
} esp_bt_controller_config_t;

static_assert(offsetof(esp_bt_controller_config_t, mode) == 20, "mode offset");
static_assert(offsetof(esp_bt_controller_config_t, hli) == 31, "hli offset");
static_assert(offsetof(esp_bt_controller_config_t, magic) == 44, "magic offset");
static_assert(sizeof(esp_bt_controller_config_t) == 48, "esp_bt_controller_config_t size");

typedef struct vhci_host_callback {
  void (*notify_host_send_available)(void);
  int (*notify_host_recv)(uint8_t *data, uint16_t len);
} vhci_host_callback_t;
