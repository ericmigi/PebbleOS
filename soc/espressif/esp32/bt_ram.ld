/* SPDX-License-Identifier: Apache-2.0 */

/* ESP-IDF esp32/include/esp_bt.h and controller/esp32/bt.c define the
 * reserved ranges. Use the BR/EDR-only exchange buffer for a BLE-only build. */
MEMORY
{
    ESP32_BLE_FREE_EXCHANGE (rw) : ORIGIN = 0x3ffb2730, LENGTH = 0x58d0
    ESP32_BLE_FREE_DRAM (rw) : ORIGIN = 0x3ffb9a20, LENGTH = 0x4100
}

SECTIONS
{
    .esp32_ble_exchange_bss (NOLOAD) : ALIGN(16) {
        __esp32_ble_exchange_bss_start = .;
        *ssd1681.c.obj(.bss.dt_display_state)
        *samsa_runtime.c.obj(.bss.s_worker_arena .bss.s_worker_scratch)
        *bt.c.obj(.bss.s_ctrl_stack)
        *os_msys.c.obj(.bss.os_msys_1_data)
        *transport.c.obj(.bss.pool_acl_buf)
        *ble_att_svr.c.obj(.bss.ble_att_svr_prep_entry_mem)
        __esp32_ble_exchange_bss_end = .;
    } > ESP32_BLE_FREE_EXCHANGE

    .esp32_ble_dram_bss (NOLOAD) : ALIGN(16) {
        __esp32_ble_dram_bss_start = .;
        *init.c.obj(.bss.s_main_stack)
        *work.c.obj(.bss.s_sys_stack .bss.s_sys_high_stack)
        *sched.c.obj(.bss.s_idle_stack)
        *nimble_port_pebble.c.obj(.bss.s_host_stack)
        *ble_gattc.c.obj(.bss.ble_gattc_proc_mem)
        *ble_sm.c.obj(.bss.ble_sm_proc_mem)
        __esp32_ble_dram_bss_end = .;
    } > ESP32_BLE_FREE_DRAM
}

ASSERT(ORIGIN(ESP32_BLE_FREE_EXCHANGE) + LENGTH(ESP32_BLE_FREE_EXCHANGE) <= 0x3ffb8000,
       "ESP32 BLE exchange bank overlaps controller BSS");
ASSERT(ORIGIN(ESP32_BLE_FREE_DRAM) + LENGTH(ESP32_BLE_FREE_DRAM) <= 0x3ffbdb28,
       "ESP32 BLE DRAM bank overlaps controller scratch");
ASSERT(ORIGIN(RAM) >= 0x3ffbdb5c, "ESP32 kernel RAM overlaps controller scratch");
