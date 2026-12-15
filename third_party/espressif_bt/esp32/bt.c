/*
 * SPDX-FileCopyrightText: 2015-2026 Espressif Systems (Shanghai) CO LTD
 * SPDX-FileCopyrightText: 2026 Core Devices LLC
 *
 * SPDX-License-Identifier: Apache-2.0
 */

// OS adaptation of the original ESP32 Bluetooth LE controller library, derived
// from ESP-IDF 5.5.5 components/bt/controller/esp32/bt.c: BLE only, single
// connection, optional modem sleep on the main crystal, no Wi-Fi coexistence.

#include "esp_bt.h"
#include "phy.h"

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <pbl/drivers/mcu.h>
#include <pbl/drivers/rng.h>
#include <pbl/kernel/assert.h>
#include <pbl/kernel/delay.h>
#ifdef CONFIG_SOC_ESP32_IDLE_XTAL_2M
#include <pbl/kernel/idle.h>
#endif
#include <pbl/kernel/irq.h>
#include <pbl/kernel/malloc.h>
#include <pbl/kernel/msgq.h>
#include <pbl/kernel/mutex.h>
#include <pbl/kernel/sem.h>
#include <pbl/kernel/thread.h>
#include <pbl/kernel/time.h>
#include <pbl/logging/logging.h>
#ifdef CONFIG_SOC_ESP32_IDLE_XTAL_2M
#include <pbl/soc/esp32/idle.h>
#endif

#include <devicetree/regs.h>
#include <esp32_intr.h>
#include <esp32c3_bt.h>

PBL_LOG_MODULE_DEFINE(espressif_bt, CONFIG_ESP32C3_BT_LOG_LEVEL);

#define OSI_FUNCS_TIME_BLOCKING 0xffffffffU
#define OSI_VERSION             0x00010005U
#define OSI_MAGIC_VALUE         0xFADEBEADU

#define BTDM_CFG_SCAN_DUPLICATE_OPTIONS (1U << 3)
#define BTDM_CFG_SEND_ADV_RESERVED_SIZE (1U << 4)
#define BTDM_MODEM_SLEEP_MODE_NONE      0U
#define BTDM_MODEM_SLEEP_MODE_ORIG      1U
#define BTDM_LPCLK_SEL_XTAL             0U
// 40 MHz XTAL / (79 + 1) = 500 kHz -> 2 us per low-power cycle.
#define BTDM_LPCLK_XTAL_DIV (40U * 2U - 1U)

#define BTDM_MIN_SLEEP_DURATION  12U
#define BTDM_MODEM_WAKE_UP_DELAY 4U

// FreeRTOS's pdPASS and pdFAIL
#define OSI_OK   1
#define OSI_FAIL 0

typedef void (*xt_handler)(void *arg);
typedef void (*coex_func_cb_t)(uint32_t event, int sched_cnt);

struct osi_funcs_t {
  uint32_t _version;
  xt_handler (*_set_isr)(int n, xt_handler f, void *arg);
  void (*_ints_on)(unsigned int mask);
  void (*_interrupt_disable)(void);
  void (*_interrupt_restore)(void);
  void (*_task_yield)(void);
  void (*_task_yield_from_isr)(void);
  void *(*_semphr_create)(uint32_t max, uint32_t init);
  void (*_semphr_delete)(void *semphr);
  int32_t (*_semphr_take_from_isr)(void *semphr, void *hptw);
  int32_t (*_semphr_give_from_isr)(void *semphr, void *hptw);
  int32_t (*_semphr_take)(void *semphr, uint32_t block_time_ms);
  int32_t (*_semphr_give)(void *semphr);
  void *(*_mutex_create)(void);
  void (*_mutex_delete)(void *mutex);
  int32_t (*_mutex_lock)(void *mutex);
  int32_t (*_mutex_unlock)(void *mutex);
  void *(*_queue_create)(uint32_t queue_len, uint32_t item_size);
  void (*_queue_delete)(void *queue);
  int32_t (*_queue_send)(void *queue, void *item, uint32_t block_time_ms);
  int32_t (*_queue_send_from_isr)(void *queue, void *item, void *hptw);
  int32_t (*_queue_recv)(void *queue, void *item, uint32_t block_time_ms);
  int32_t (*_queue_recv_from_isr)(void *queue, void *item, void *hptw);
  int32_t (*_task_create)(void *task_func, const char *name, uint32_t stack_depth, void *param,
                          uint32_t prio, void *task_handle, uint32_t core_id);
  void (*_task_delete)(void *task_handle);
  bool (*_is_in_isr)(void);
  int (*_cause_sw_intr_to_core)(int core_id, int intr_no);
  void *(*_malloc)(size_t size);
  void *(*_malloc_internal)(size_t size);
  void (*_free)(void *p);
  int32_t (*_read_efuse_mac)(uint8_t mac[6]);
  void (*_srand)(unsigned int seed);
  int (*_rand)(void);
  uint32_t (*_btdm_lpcycles_2_us)(uint32_t cycles);
  uint32_t (*_btdm_us_2_lpcycles)(uint32_t us);
  bool (*_btdm_sleep_check_duration)(int32_t *slot_cnt);
  void (*_btdm_sleep_enter_phase1)(uint32_t lpcycles);
  void (*_btdm_sleep_enter_phase2)(void);
  void (*_btdm_sleep_exit_phase1)(void);
  void (*_btdm_sleep_exit_phase2)(void);
  void (*_btdm_sleep_exit_phase3)(void);
  bool (*_coex_bt_wakeup_request)(void);
  void (*_coex_bt_wakeup_request_end)(void);
  int (*_coex_bt_request)(uint32_t event, uint32_t latency, uint32_t duration);
  int (*_coex_bt_release)(uint32_t event);
  int (*_coex_register_bt_cb)(coex_func_cb_t cb);
  uint32_t (*_coex_bb_reset_lock)(void);
  void (*_coex_bb_reset_unlock)(uint32_t restore);
  int (*_coex_schm_register_btdm_callback)(void *callback);
  void (*_coex_schm_status_bit_clear)(uint32_t type, uint32_t status);
  void (*_coex_schm_status_bit_set)(uint32_t type, uint32_t status);
  uint32_t (*_coex_schm_interval_get)(void);
  uint8_t (*_coex_schm_curr_period_get)(void);
  void *(*_coex_schm_curr_phase_get)(void);
  int (*_coex_wifi_channel_get)(uint8_t *primary, uint8_t *secondary);
  int (*_coex_register_wifi_channel_change_callback)(void *cb);
  xt_handler (*_set_isr_l3)(int n, xt_handler f, void *arg);
  void (*_interrupt_l3_disable)(void);
  void (*_interrupt_l3_restore)(void);
  void *(*_customer_queue_create)(uint32_t queue_len, uint32_t item_size);
  int (*_coex_version_get)(unsigned int *major, unsigned int *minor, unsigned int *patch);
  void (*_patch_apply)(void);
  uint32_t _magic;
};

static_assert(offsetof(struct osi_funcs_t, _set_isr) == 4, "_set_isr offset");
static_assert(offsetof(struct osi_funcs_t, _ints_on) == 8, "_ints_on offset");
static_assert(offsetof(struct osi_funcs_t, _cause_sw_intr_to_core) == 104, "sw_intr offset");
static_assert(offsetof(struct osi_funcs_t, _set_isr_l3) == 224, "_set_isr_l3 offset");
static_assert(offsetof(struct osi_funcs_t, _interrupt_l3_disable) == 228, "_interrupt_l3_disable");
static_assert(offsetof(struct osi_funcs_t, _interrupt_l3_restore) == 232, "_interrupt_l3_restore");
static_assert(offsetof(struct osi_funcs_t, _patch_apply) == 244, "_patch_apply offset");
static_assert(offsetof(struct osi_funcs_t, _magic) == 248, "_magic offset");
static_assert(sizeof(struct osi_funcs_t) == 63 * 4, "osi_funcs_t size");

extern int btdm_osi_funcs_register(void *osi_funcs);
extern int btdm_controller_init(uint32_t config_mask, esp_bt_controller_config_t *config_opts);
extern int btdm_controller_enable(esp_bt_mode_t mode);
extern void btdm_controller_disable(void);
extern uint8_t btdm_controller_get_mode(void);
extern const char *btdm_controller_get_compile_version(void);
extern void btdm_rf_bb_init_phase2(void);
extern void btdm_controller_set_sleep_mode(uint8_t mode);
extern bool btdm_power_state_active(void);
static void prv_xtal2m_set_blocked(bool block) {
#ifdef CONFIG_SOC_ESP32_IDLE_XTAL_2M
  static bool s_blocked;

  pbl_irq_lock();
  if (block != s_blocked) {
    if (block) {
      pbl_idle_state_block(SOC_ESP32_IDLE_XTAL_2M);
    } else {
      pbl_idle_state_release(SOC_ESP32_IDLE_XTAL_2M);
    }
    s_blocked = block;
  }
  pbl_irq_unlock();
#else
  (void)block;
#endif
}

static void prv_bt_clear_sleep(void) {
#ifdef CONFIG_SOC_ESP32_IDLE_XTAL_2M
  esp32_idle_bt_clear_sleep();
#endif
}

static void prv_bt_set_enabled(bool enabled) {
#ifdef CONFIG_SOC_ESP32_IDLE_XTAL_2M
  esp32_idle_bt_set_enabled(enabled);
#else
  (void)enabled;
#endif
}

#ifdef CONFIG_ESP32S3_BT_MODEM_SLEEP
static void prv_bt_set_sleep_us(uint32_t sleep_us) {
#ifdef CONFIG_SOC_ESP32_IDLE_XTAL_2M
  esp32_idle_bt_set_sleep_us(sleep_us);
#else
  (void)sleep_us;
#endif
}
extern void btdm_controller_enable_sleep(bool enable);
extern bool btdm_lpclk_select_src(uint32_t sel);
extern bool btdm_lpclk_set_div(uint32_t div);
extern void btdm_wakeup_request(void);
extern void btdm_in_wakeup_requesting_set(bool requesting);
extern int btdm_dispatch_work_to_controller(void (*cb)(void *), void *arg, bool blocking);

static PBL_MUTEX_DEFINE(s_wake_lock);
static PBL_SEM_DEFINE(s_wake_requested, 0, 1);
static uint32_t s_modem_sleeps;

uint32_t esp32s3_bt_modem_sleep_count(void) {
  return __atomic_load_n(&s_modem_sleeps, __ATOMIC_RELAXED);
}

static void prv_wake_from_controller(void *arg) {
  (void)arg;
  prv_xtal2m_set_blocked(true);
  prv_bt_clear_sleep();
  btdm_wakeup_request();
  pbl_sem_give(&s_wake_requested);
}

static bool prv_request_wake(void) {
  btdm_in_wakeup_requesting_set(true);
  if (!btdm_power_state_active()) {
    if (btdm_dispatch_work_to_controller(prv_wake_from_controller, nullptr, true) != 0) {
      btdm_in_wakeup_requesting_set(false);
      return false;
    }
    (void)pbl_sem_take(&s_wake_requested, PBL_FOREVER);
  }
  return true;
}
#endif

extern bool API_vhci_host_check_send_available(void);
extern void API_vhci_host_send_packet(uint8_t *data, uint16_t len);
extern int API_vhci_host_register_callback(const vhci_host_callback_t *callback);

extern void sdk_config_set_bt_pll_track_enable(bool enable);
extern void sdk_config_set_uart_flow_ctrl_enable(bool enable);
extern void config_btdm_funcs_reset(void);
extern void config_ble_funcs_reset(void);

extern void bt_stack_enableCoexVsCmd(bool en);
extern void scan_stack_enableAdvFlowCtrlVsCmd(bool en);
extern void adv_stack_enableClearLegacyAdvVsCmd(bool en);
extern void advFilter_stack_enableDupExcListVsCmd(bool en);
extern void arr_stack_enableMultiConnVsCmd(bool en);

// ROM data symbols from esp32.rom.ld
extern char _data_start_btdm;
extern char _data_end_btdm;
extern uint32_t _data_start_btdm_rom;

static enum {
  BTDM_STATUS_IDLE,
  BTDM_STATUS_INITED,
  BTDM_STATUS_ENABLED,
} btdm_controller_status;

static struct osi_funcs_t *osi_funcs_p;

static struct {
  int line;
  xt_handler fn;
  void *arg;
  uint32_t count;
} s_intr[4];
static uint32_t s_intr_count;

static void prv_intr_trampoline(void *arg) {
  const uint32_t idx = (uint32_t)(uintptr_t)arg;
  s_intr[idx].count++;
  s_intr[idx].fn(s_intr[idx].arg);
}

static xt_handler set_isr_wrapper(int n, xt_handler f, void *arg) {
  for (uint32_t i = 0; i < s_intr_count; i++) {
    if (s_intr[i].line == n) {
      xt_handler prev = s_intr[i].fn;
      s_intr[i].fn = f;
      s_intr[i].arg = arg;
      esp32_cpu_intr_set(n, f != nullptr ? prv_intr_trampoline : nullptr, (void *)(uintptr_t)i);
      return prev;
    }
  }
  if (f == nullptr || s_intr_count >= 4U) {
    return esp32_cpu_intr_set(n, f, arg);
  }
  const uint32_t idx = s_intr_count++;
  s_intr[idx].line = n;
  s_intr[idx].fn = f;
  s_intr[idx].arg = arg;
  s_intr[idx].count = 0;
  return esp32_cpu_intr_set(n, prv_intr_trampoline, (void *)(uintptr_t)idx);
}

static void ints_on_wrapper(unsigned int mask) {
  esp32_cpu_intr_enable(mask);
}

static void interrupt_disable_wrapper(void) {
  pbl_irq_lock();
}

static void interrupt_restore_wrapper(void) {
  pbl_irq_unlock();
}

static void task_yield_from_isr(void) {
}

static pbl_timeout_t prv_timeout(uint32_t block_time_ms) {
  return block_time_ms == OSI_FUNCS_TIME_BLOCKING ? PBL_FOREVER : PBL_MSEC(block_time_ms);
}

static void *semphr_create_wrapper(uint32_t max, uint32_t init) {
  struct pbl_sem *semphr = pbl_malloc(sizeof(*semphr));
  PBL_ASSERTN(semphr != nullptr);
  pbl_sem_init(semphr, init, max);
  return semphr;
}

static void semphr_delete_wrapper(void *semphr) {
  if (semphr == nullptr) {
    return;
  }
  pbl_sem_deinit(semphr);
  pbl_free(semphr);
}

static int32_t semphr_take_from_isr_wrapper(void *semphr, void *hptw) {
  if (hptw != nullptr) {
    *(int *)hptw = 0;
  }
  return pbl_sem_take(semphr, PBL_NO_WAIT) == 0 ? OSI_OK : OSI_FAIL;
}

static int32_t prv_sem_give(struct pbl_sem *s) {
  int32_t ret = OSI_FAIL;
  pbl_irq_lock();
  if (pbl_sem_count(s) < s->limit) {
    pbl_sem_give(s);
    ret = OSI_OK;
  }
  pbl_irq_unlock();
  return ret;
}

static int32_t semphr_give_from_isr_wrapper(void *semphr, void *hptw) {
  if (hptw != nullptr) {
    *(int *)hptw = 0;
  }
  return prv_sem_give(semphr);
}

static int32_t semphr_take_wrapper(void *semphr, uint32_t block_time_ms) {
  return pbl_sem_take(semphr, prv_timeout(block_time_ms)) == 0 ? OSI_OK : OSI_FAIL;
}

static int32_t semphr_give_wrapper(void *semphr) {
  return prv_sem_give(semphr);
}

static void *mutex_create_wrapper(void) {
  struct pbl_mutex *mutex = pbl_malloc(sizeof(*mutex));
  PBL_ASSERTN(mutex != nullptr);
  pbl_mutex_init(mutex);
  return mutex;
}

static void mutex_delete_wrapper(void *mutex) {
  if (mutex == nullptr) {
    return;
  }
  pbl_mutex_deinit(mutex);
  pbl_free(mutex);
}

static int32_t mutex_lock_wrapper(void *mutex) {
  return pbl_mutex_lock(mutex, PBL_FOREVER) == 0 ? OSI_OK : OSI_FAIL;
}

static int32_t mutex_unlock_wrapper(void *mutex) {
  pbl_mutex_unlock(mutex);
  return OSI_OK;
}

struct btdm_queue {
  struct pbl_msgq q;
  uint8_t buf[];
};

static void *queue_create_wrapper(uint32_t queue_len, uint32_t item_size) {
  struct btdm_queue *queue = pbl_malloc(sizeof(*queue) + queue_len * item_size);
  PBL_ASSERTN(queue != nullptr);
  pbl_msgq_init(&queue->q, queue->buf, item_size, queue_len);
  return queue;
}

static void queue_delete_wrapper(void *queue) {
  struct btdm_queue *queue_item = queue;
  if (queue_item != nullptr) {
    pbl_msgq_deinit(&queue_item->q);
    pbl_free(queue_item);
  }
}

static int32_t queue_send_wrapper(void *queue, void *item, uint32_t block_time_ms) {
  return pbl_msgq_put(&((struct btdm_queue *)queue)->q, item, prv_timeout(block_time_ms)) == 0
             ? OSI_OK
             : OSI_FAIL;
}

static int32_t queue_send_from_isr_wrapper(void *queue, void *item, void *hptw) {
  if (hptw != nullptr) {
    *(int *)hptw = 0;
  }
  return pbl_msgq_put(&((struct btdm_queue *)queue)->q, item, PBL_NO_WAIT) == 0 ? OSI_OK : OSI_FAIL;
}

static int32_t queue_recv_wrapper(void *queue, void *item, uint32_t block_time_ms) {
  return pbl_msgq_get(&((struct btdm_queue *)queue)->q, item, prv_timeout(block_time_ms)) == 0
             ? OSI_OK
             : OSI_FAIL;
}

static int32_t queue_recv_from_isr_wrapper(void *queue, void *item, void *hptw) {
  if (hptw != nullptr) {
    *(int *)hptw = 0;
  }
  return pbl_msgq_get(&((struct btdm_queue *)queue)->q, item, PBL_NO_WAIT) == 0 ? OSI_OK : OSI_FAIL;
}

static struct pbl_thread s_ctrl_thread;
PBL_THREAD_STACK_DEFINE(s_ctrl_stack, CONFIG_ESP32C3_BT_CONTROLLER_STACK_SIZE);
static bool s_ctrl_thread_used;

static int32_t task_create_wrapper(void *task_func, const char *name, uint32_t stack_depth,
                                   void *param, uint32_t prio, void *task_handle,
                                   uint32_t core_id) {
  (void)core_id;
  PBL_LOG_DBG("task %s: %lu bytes, prio %lu", name, (unsigned long)stack_depth,
              (unsigned long)prio);
  if (s_ctrl_thread_used || stack_depth > CONFIG_ESP32C3_BT_CONTROLLER_STACK_SIZE) {
    PBL_LOG_ERR("cannot create task %s", name);
    return OSI_FAIL;
  }

  const struct pbl_thread_attr attr = {
    .name = name,
    .entry = (pbl_thread_entry_t)task_func,
    .arg = param,
    .prio = CONFIG_ESP32C3_BT_CONTROLLER_PRIO,
    .privileged = true,
    .stack = s_ctrl_stack,
    .stack_size = sizeof(s_ctrl_stack),
  };

  s_ctrl_thread_used = true;
  (void)pbl_thread_create(&s_ctrl_thread, &attr);
  if (task_handle != nullptr) {
    *(void **)task_handle = &s_ctrl_thread;
  }
  return OSI_OK;
}

static void task_delete_wrapper(void *task_handle) {
  pbl_thread_abort(task_handle);
}

static bool is_in_isr_wrapper(void) {
  return pbl_in_isr();
}

static int cause_sw_intr_to_core_wrapper(int core_id, int intr_no) {
  (void)core_id;
  esp32_cpu_intr_trigger(intr_no);
  return 0;
}

static void *malloc_wrapper(size_t size) {
  void *p = pbl_malloc(size);
  if (p == nullptr) {
    PBL_LOG_ERR("BT malloc(%u) failed", (unsigned)size);
  }
  return p;
}

static void free_wrapper(void *p) {
  pbl_free(p);
}

static int32_t read_mac_wrapper(uint8_t mac[6]) {
  size_t len = 6;
  int ret = mcu_get_serial(mac, &len);
  if (ret != 0 || len != 6) {
    return -EIO;
  }
  mac[5] += 2;
  PBL_LOG_INFO("Bluetooth MAC: %02x:%02x:%02x:%02x:%02x:%02x", mac[0], mac[1], mac[2], mac[3],
               mac[4], mac[5]);
  return 0;
}

static void srand_wrapper(unsigned int seed) {
  (void)seed;
}

static int rand_wrapper(void) {
  uint32_t r = 0;
  (void)rng_rand(&r);
  return (int)r;
}

static uint32_t btdm_lpcycles_2_us(uint32_t cycles) {
  return cycles * 2U;
}

static uint32_t btdm_us_2_lpcycles(uint32_t us) {
  return us / 2U;
}

static bool btdm_sleep_check_duration(int32_t *slot_cnt) {
  if (*slot_cnt < (int32_t)BTDM_MIN_SLEEP_DURATION) {
    return false;
  }
  *slot_cnt -= (int32_t)BTDM_MODEM_WAKE_UP_DELAY;
  return true;
}

static void btdm_sleep_enter_phase1_wrapper(uint32_t lpcycles) {
#ifdef CONFIG_ESP32S3_BT_MODEM_SLEEP
  prv_bt_set_sleep_us(btdm_lpcycles_2_us(lpcycles));
#else
  (void)lpcycles;
#endif
}

static void btdm_sleep_enter_phase2_wrapper(void) {
#ifdef CONFIG_ESP32S3_BT_MODEM_SLEEP
  esp_phy_disable(PHY_MODEM_BT);
  __atomic_add_fetch(&s_modem_sleeps, 1, __ATOMIC_RELAXED);
  prv_xtal2m_set_blocked(false);
#endif
}

static void btdm_sleep_exit_phase3_wrapper(void) {
#ifdef CONFIG_ESP32S3_BT_MODEM_SLEEP
  prv_xtal2m_set_blocked(true);
  prv_bt_clear_sleep();
  esp_phy_enable(PHY_MODEM_BT);
  btdm_rf_bb_init_phase2();
#endif
}

static bool coex_bt_wakeup_request(void) {
  return false;
}

static void coex_bt_wakeup_request_end(void) {
}

static int coex_bt_request_wrapper(uint32_t event, uint32_t latency, uint32_t duration) {
  (void)event;
  (void)latency;
  (void)duration;
  return 0;
}

static int coex_bt_release_wrapper(uint32_t event) {
  (void)event;
  return 0;
}

static int coex_register_bt_cb_wrapper(coex_func_cb_t cb) {
  (void)cb;
  return 0;
}

static uint32_t coex_bb_reset_lock_wrapper(void) {
  return 0;
}

static void coex_bb_reset_unlock_wrapper(uint32_t restore) {
  (void)restore;
}

static int coex_schm_register_btdm_callback_wrapper(void *callback) {
  (void)callback;
  return 0;
}

static void coex_schm_status_bit_clear_wrapper(uint32_t type, uint32_t status) {
  (void)type;
  (void)status;
}

static void coex_schm_status_bit_set_wrapper(uint32_t type, uint32_t status) {
  (void)type;
  (void)status;
}

static uint32_t coex_schm_interval_get_wrapper(void) {
  return 0;
}

static uint8_t coex_schm_curr_period_get_wrapper(void) {
  return 1;
}

static void *coex_schm_curr_phase_get_wrapper(void) {
  return nullptr;
}

static int coex_wifi_channel_get_wrapper(uint8_t *primary, uint8_t *secondary) {
  (void)primary;
  (void)secondary;
  return -1;
}

static int coex_register_wifi_channel_change_callback_wrapper(void *cb) {
  (void)cb;
  return -1;
}

static int coex_version_get_wrapper(unsigned int *major, unsigned int *minor, unsigned int *patch) {
  (void)major;
  (void)minor;
  (void)patch;
  return -1;
}

static void patch_apply(void) {
  config_btdm_funcs_reset();
  config_ble_funcs_reset();
}

static const struct osi_funcs_t osi_funcs_ro = {
  ._version = OSI_VERSION,
  ._set_isr = set_isr_wrapper,
  ._ints_on = ints_on_wrapper,
  ._interrupt_disable = interrupt_disable_wrapper,
  ._interrupt_restore = interrupt_restore_wrapper,
  ._task_yield = pbl_thread_yield,
  ._task_yield_from_isr = task_yield_from_isr,
  ._semphr_create = semphr_create_wrapper,
  ._semphr_delete = semphr_delete_wrapper,
  ._semphr_take_from_isr = semphr_take_from_isr_wrapper,
  ._semphr_give_from_isr = semphr_give_from_isr_wrapper,
  ._semphr_take = semphr_take_wrapper,
  ._semphr_give = semphr_give_wrapper,
  ._mutex_create = mutex_create_wrapper,
  ._mutex_delete = mutex_delete_wrapper,
  ._mutex_lock = mutex_lock_wrapper,
  ._mutex_unlock = mutex_unlock_wrapper,
  ._queue_create = queue_create_wrapper,
  ._queue_delete = queue_delete_wrapper,
  ._queue_send = queue_send_wrapper,
  ._queue_send_from_isr = queue_send_from_isr_wrapper,
  ._queue_recv = queue_recv_wrapper,
  ._queue_recv_from_isr = queue_recv_from_isr_wrapper,
  ._task_create = task_create_wrapper,
  ._task_delete = task_delete_wrapper,
  ._is_in_isr = is_in_isr_wrapper,
  ._cause_sw_intr_to_core = cause_sw_intr_to_core_wrapper,
  ._malloc = malloc_wrapper,
  ._malloc_internal = malloc_wrapper,
  ._free = free_wrapper,
  ._read_efuse_mac = read_mac_wrapper,
  ._srand = srand_wrapper,
  ._rand = rand_wrapper,
  ._btdm_lpcycles_2_us = btdm_lpcycles_2_us,
  ._btdm_us_2_lpcycles = btdm_us_2_lpcycles,
  ._btdm_sleep_check_duration = btdm_sleep_check_duration,
  ._btdm_sleep_enter_phase1 = btdm_sleep_enter_phase1_wrapper,
  ._btdm_sleep_enter_phase2 = btdm_sleep_enter_phase2_wrapper,
  ._btdm_sleep_exit_phase1 = nullptr,
  ._btdm_sleep_exit_phase2 = nullptr,
  ._btdm_sleep_exit_phase3 = btdm_sleep_exit_phase3_wrapper,
  ._coex_bt_wakeup_request = coex_bt_wakeup_request,
  ._coex_bt_wakeup_request_end = coex_bt_wakeup_request_end,
  ._coex_bt_request = coex_bt_request_wrapper,
  ._coex_bt_release = coex_bt_release_wrapper,
  ._coex_register_bt_cb = coex_register_bt_cb_wrapper,
  ._coex_bb_reset_lock = coex_bb_reset_lock_wrapper,
  ._coex_bb_reset_unlock = coex_bb_reset_unlock_wrapper,
  ._coex_schm_register_btdm_callback = coex_schm_register_btdm_callback_wrapper,
  ._coex_schm_status_bit_clear = coex_schm_status_bit_clear_wrapper,
  ._coex_schm_status_bit_set = coex_schm_status_bit_set_wrapper,
  ._coex_schm_interval_get = coex_schm_interval_get_wrapper,
  ._coex_schm_curr_period_get = coex_schm_curr_period_get_wrapper,
  ._coex_schm_curr_phase_get = coex_schm_curr_phase_get_wrapper,
  ._coex_wifi_channel_get = coex_wifi_channel_get_wrapper,
  ._coex_register_wifi_channel_change_callback = coex_register_wifi_channel_change_callback_wrapper,
  ._set_isr_l3 = set_isr_wrapper,
  ._interrupt_l3_disable = interrupt_disable_wrapper,
  ._interrupt_l3_restore = interrupt_restore_wrapper,
  ._customer_queue_create = nullptr,
  ._coex_version_get = coex_version_get_wrapper,
  ._patch_apply = patch_apply,
  ._magic = OSI_MAGIC_VALUE,
};

// Initialize only the ROM .data and BLE-mode EM/BSS/misc regions; leave BR/EDR
// exchange memory (0x3ffb2730..0x3ffb8000) and free DRAM untouched for PebbleOS.
static void btdm_controller_mem_init(void) {
  memcpy(&_data_start_btdm, (void *)_data_start_btdm_rom, &_data_end_btdm - &_data_start_btdm);
  memset((void *)SOC_MEM_BT_EM_BTDM0_START, 0, SOC_MEM_BT_EM_BTDM1_END - SOC_MEM_BT_EM_BTDM0_START);
  memset((void *)SOC_MEM_BT_BSS_START, 0, SOC_MEM_BT_BSS_END - SOC_MEM_BT_BSS_START);
  memset((void *)SOC_MEM_BT_MISC_START, 0, SOC_MEM_BT_MISC_END - SOC_MEM_BT_MISC_START);
}

uint32_t esp_bt_measured_cpu_mhz(void) {
  return PBL_DT_PROP_CPU0_CLOCK_FREQUENCY / 1000000U;
}

void esp32c3_bt_timing_stats(uint32_t *isr_max_us, uint32_t *wake_max_us) {
  *isr_max_us = 0;
  *wake_max_us = 0;
}

bool esp32c3_bt_intr_stats(uint32_t i, uint32_t *source, uint32_t *count) {
  if (i >= s_intr_count) {
    return false;
  }
  *source = (uint32_t)s_intr[i].line;
  *count = s_intr[i].count;
  return true;
}

int esp32c3_bt_controller_init(void) {
  if (btdm_controller_status == BTDM_STATUS_INITED) {
    return 0;
  }
  if (btdm_controller_status != BTDM_STATUS_IDLE) {
    return -EALREADY;
  }

  osi_funcs_p = pbl_malloc(sizeof(struct osi_funcs_t));
  if (osi_funcs_p == nullptr) {
    return -ENOMEM;
  }
  memcpy(osi_funcs_p, &osi_funcs_ro, sizeof(struct osi_funcs_t));

  esp_bt_init_stage(EspBtStage_Osi);
  if (btdm_osi_funcs_register(osi_funcs_p) != 0) {
    return -EINVAL;
  }

  PBL_LOG_INFO("BT controller compile version [%s]", btdm_controller_get_compile_version());

  esp_bt_init_stage(EspBtStage_Power);
  esp_wifi_bt_power_domain_on();

  esp_bt_init_stage(EspBtStage_Rom);
  btdm_controller_mem_init();

  esp_bt_init_stage(EspBtStage_Clocks);
  periph_bt_module_enable();
  esp_bt_init_stage(EspBtStage_Reset);
  periph_bt_module_reset();

  sdk_config_set_uart_flow_ctrl_enable(false);
#ifdef CONFIG_ESP32S3_BT_MODEM_SLEEP
  if (!btdm_lpclk_select_src(BTDM_LPCLK_SEL_XTAL) || !btdm_lpclk_set_div(BTDM_LPCLK_XTAL_DIV)) {
    return -EIO;
  }
  btdm_controller_set_sleep_mode(BTDM_MODEM_SLEEP_MODE_ORIG);
#else
  btdm_controller_set_sleep_mode(BTDM_MODEM_SLEEP_MODE_NONE);
#endif

  esp_bt_controller_config_t cfg = {
    .controller_task_stack_size = CONFIG_ESP32C3_BT_CONTROLLER_STACK_SIZE,
    .controller_task_prio = CONFIG_ESP32C3_BT_CONTROLLER_PRIO,
    .hci_uart_no = 1,
    .hci_uart_baudrate = 921600,
    .scan_duplicate_mode = 0,
    .scan_duplicate_type = 0,
    .normal_adv_size = 10,
    .mesh_adv_size = 0,
    .send_adv_reserved_size = 1000,
    .controller_debug_flag = 0,
    .mode = ESP_BT_MODE_BLE,
    .ble_max_conn = 1,
    .bt_max_acl_conn = 0,
    .bt_sco_datapath = 0,
    .auto_latency = false,
    .bt_legacy_auth_vs_evt = false,
    .bt_max_sync_conn = 0,
    .ble_sca = 1, // 250 ppm
    .pcm_role = 0,
    .pcm_polar = 0,
    .pcm_fsyncshp = 0,
    .hli = false,
    .enc_key_sz_min = 7,
    .dup_list_refresh_period = 0,
    .ble_scan_backoff = false,
    .ble_llcp_disc_flag = 0,
    .ble_aa_check = false,
    .ble_chan_ass_en = 1,
    .ble_ping_en = 1,
    .magic = ESP_BT_CONTROLLER_CONFIG_MAGIC_VAL,
  };

  esp_bt_init_stage(EspBtStage_ControllerInit);
  const uint32_t cfg_mask = BTDM_CFG_SCAN_DUPLICATE_OPTIONS | BTDM_CFG_SEND_ADV_RESERVED_SIZE;
  int err = btdm_controller_init(cfg_mask, &cfg);
  if (err != 0) {
    PBL_LOG_ERR("btdm_controller_init %d", err);
    return -ENOMEM;
  }

  esp_bt_init_stage(EspBtStage_Features);
  bt_stack_enableCoexVsCmd(true);
  scan_stack_enableAdvFlowCtrlVsCmd(true);
  adv_stack_enableClearLegacyAdvVsCmd(true);
  advFilter_stack_enableDupExcListVsCmd(true);
  arr_stack_enableMultiConnVsCmd(true);

  btdm_controller_status = BTDM_STATUS_INITED;
  return 0;
}

int esp32c3_bt_controller_enable(void) {
  if (btdm_controller_status != BTDM_STATUS_INITED) {
    return -EINVAL;
  }
  if (btdm_controller_get_mode() != ESP_BT_MODE_BLE) {
    PBL_LOG_ERR("controller mode %d", btdm_controller_get_mode());
    return -EINVAL;
  }

  esp_bt_init_stage(EspBtStage_Phy);
  prv_bt_set_enabled(true);
  prv_xtal2m_set_blocked(true);
  esp_phy_enable(PHY_MODEM_BT);
#ifdef CONFIG_ESP32S3_BT_MODEM_SLEEP
  btdm_controller_enable_sleep(true);
#endif
  sdk_config_set_bt_pll_track_enable(true);
  btdm_rf_bb_init_phase2();

  esp_bt_init_stage(EspBtStage_Enable);
  if (btdm_controller_enable(ESP_BT_MODE_BLE) != 0) {
#ifdef CONFIG_ESP32S3_BT_MODEM_SLEEP
    btdm_controller_enable_sleep(false);
#endif
    esp_phy_disable(PHY_MODEM_BT);
    prv_bt_clear_sleep();
    prv_bt_set_enabled(false);
    prv_xtal2m_set_blocked(false);
    return -EIO;
  }

  btdm_controller_status = BTDM_STATUS_ENABLED;
  return 0;
}

int esp32c3_bt_controller_disable(void) {
#ifdef CONFIG_ESP32S3_BT_MODEM_SLEEP
  pbl_mutex_lock(&s_wake_lock, PBL_FOREVER);
  if (btdm_controller_status != BTDM_STATUS_ENABLED) {
    pbl_mutex_unlock(&s_wake_lock);
    return 0;
  }
  if (!prv_request_wake()) {
    pbl_mutex_unlock(&s_wake_lock);
    return -EBUSY;
  }
  if (PBL_POLL_SLEEP_MS(btdm_power_state_active(), 1U, 100U) != 0) {
    btdm_in_wakeup_requesting_set(false);
    pbl_mutex_unlock(&s_wake_lock);
    return -EBUSY;
  }
#else
  if (btdm_controller_status != BTDM_STATUS_ENABLED) {
    return 0;
  }
  if (!btdm_power_state_active()) {
    return -EBUSY;
  }
#endif
  btdm_controller_disable();
#ifdef CONFIG_ESP32S3_BT_MODEM_SLEEP
  btdm_in_wakeup_requesting_set(false);
  btdm_controller_enable_sleep(false);
#endif
  esp_phy_disable(PHY_MODEM_BT);
  btdm_controller_status = BTDM_STATUS_INITED;
  prv_bt_clear_sleep();
  prv_bt_set_enabled(false);
  prv_xtal2m_set_blocked(false);
#ifdef CONFIG_ESP32S3_BT_MODEM_SLEEP
  pbl_mutex_unlock(&s_wake_lock);
#endif
  return 0;
}

bool esp32c3_bt_controller_enabled(void) {
  return btdm_controller_status == BTDM_STATUS_ENABLED;
}

const char *esp32c3_bt_controller_version(void) {
  return btdm_controller_get_compile_version();
}

bool esp32c3_bt_vhci_send_available(void) {
  if (btdm_controller_status != BTDM_STATUS_ENABLED) {
    return false;
  }
  return API_vhci_host_check_send_available();
}

void esp32c3_bt_vhci_send(uint8_t *data, uint16_t len) {
  if (btdm_controller_status != BTDM_STATUS_ENABLED) {
    return;
  }
#ifdef CONFIG_ESP32S3_BT_MODEM_SLEEP
  pbl_mutex_lock(&s_wake_lock, PBL_FOREVER);
  if (btdm_controller_status == BTDM_STATUS_ENABLED) {
    if (prv_request_wake()) {
      API_vhci_host_send_packet(data, len);
      btdm_in_wakeup_requesting_set(false);
    } else {
      PBL_LOG_ERR("BT wake dispatch failed");
    }
  }
  pbl_mutex_unlock(&s_wake_lock);
#else
  API_vhci_host_send_packet(data, len);
#endif
}

int esp32c3_bt_vhci_register(const struct esp32c3_bt_vhci_callbacks *cb) {
  static vhci_host_callback_t s_cb;

  if (btdm_controller_status != BTDM_STATUS_ENABLED) {
    return -EINVAL;
  }
  if (s_cb.notify_host_recv != nullptr && s_cb.notify_host_recv != cb->recv) {
    return -EBUSY;
  }
  s_cb.notify_host_send_available = cb->send_available;
  s_cb.notify_host_recv = cb->recv;
  return API_vhci_host_register_callback(&s_cb) == 0 ? 0 : -EIO;
}
