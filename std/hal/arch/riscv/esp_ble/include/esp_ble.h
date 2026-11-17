/* The ESP32-C3 BLE controller's API as hal.arch.riscv.esp_ble uses it
 * (docs/blob_osi.md §6): `use c.esp_ble` generates its module from this
 * header with the project's [c] headers (docs/bindgen.md §5).
 *
 * esp_bt.h is ESP-IDF's (v5.4.1, Apache-2.0, under
 * test/cparse/vendor/esp-idf): the controller's configuration, its modes
 * and its power levels. Its functions (esp_bt_controller_init, …) are
 * ESP-IDF's bt.c, which is not linked: what follows are the entry points
 * of the controller itself (libbtdm_app.a), as bt.c declares them ("not
 * for user call"), those of the PHY (libphy.a) as esp_phy's private
 * phy.h declares them, and the VHCI glue of the blob OS layer's C half. */
#ifndef MOTE_ESP_BLE_H
#define MOTE_ESP_BLE_H

#include "esp_bt.h"

/* BT_CONTROLLER_INIT_CONFIG_DEFAULT()'s values, one constant a field, as
 * the hand-written sdkconfig.h of the project's [c] headers sets them
 * (bindgen evaluates macros, not initialisers: docs/bindgen.md §3) */
#define MOTE_BT_DFT_MAGIC (ESP_BT_CTRL_CONFIG_MAGIC_VAL)
#define MOTE_BT_DFT_VERSION (ESP_BT_CTRL_CONFIG_VERSION)
#define MOTE_BT_DFT_CONTROLLER_TASK_STACK_SIZE (ESP_TASK_BT_CONTROLLER_STACK)
#define MOTE_BT_DFT_CONTROLLER_TASK_PRIO (ESP_TASK_BT_CONTROLLER_PRIO)
#define MOTE_BT_DFT_CONTROLLER_TASK_RUN_CPU (CONFIG_BT_CTRL_PINNED_TO_CORE)
#define MOTE_BT_DFT_BLUETOOTH_MODE (CONFIG_BT_CTRL_MODE_EFF)
#define MOTE_BT_DFT_BLE_MAX_ACT (CONFIG_BT_CTRL_BLE_MAX_ACT_EFF)
#define MOTE_BT_DFT_SLEEP_MODE (CONFIG_BT_CTRL_SLEEP_MODE_EFF)
#define MOTE_BT_DFT_SLEEP_CLOCK (CONFIG_BT_CTRL_SLEEP_CLOCK_EFF)
#define MOTE_BT_DFT_BLE_ST_ACL_TX_BUF_NB (CONFIG_BT_CTRL_BLE_STATIC_ACL_TX_BUF_NB)
#define MOTE_BT_DFT_BLE_HW_CCA_CHECK (CONFIG_BT_CTRL_HW_CCA_EFF)
#define MOTE_BT_DFT_BLE_ADV_DUP_FILT_MAX (CONFIG_BT_CTRL_ADV_DUP_FILT_MAX)
#define MOTE_BT_DFT_COEX_PARAM_EN (false)
#define MOTE_BT_DFT_CE_LEN_TYPE (CONFIG_BT_CTRL_CE_LENGTH_TYPE_EFF)
#define MOTE_BT_DFT_COEX_USE_HOOKS (false)
#define MOTE_BT_DFT_HCI_TL_TYPE (CONFIG_BT_CTRL_HCI_TL_EFF)
#define MOTE_BT_DFT_TXANT_DFT (CONFIG_BT_CTRL_TX_ANTENNA_INDEX_EFF)
#define MOTE_BT_DFT_RXANT_DFT (CONFIG_BT_CTRL_RX_ANTENNA_INDEX_EFF)
#define MOTE_BT_DFT_TXPWR_DFT (CONFIG_BT_CTRL_DFT_TX_POWER_LEVEL_EFF)
#define MOTE_BT_DFT_CFG_MASK (CFG_MASK)
#define MOTE_BT_DFT_SCAN_DUPLICATE_MODE (SCAN_DUPLICATE_MODE)
#define MOTE_BT_DFT_SCAN_DUPLICATE_TYPE (SCAN_DUPLICATE_TYPE_VALUE)
#define MOTE_BT_DFT_NORMAL_ADV_SIZE (NORMAL_SCAN_DUPLICATE_CACHE_SIZE)
#define MOTE_BT_DFT_MESH_ADV_SIZE (MESH_DUPLICATE_SCAN_CACHE_SIZE)
#define MOTE_BT_DFT_COEX_PHY_CODED_TX_RX_TIME_LIMIT (CONFIG_BT_CTRL_COEX_PHY_CODED_TX_RX_TLIM_EFF)
#define MOTE_BT_DFT_HW_TARGET_CODE (BLE_HW_TARGET_CODE_CHIP_ECO0)
#define MOTE_BT_DFT_SLAVE_CE_LEN_MIN (SLAVE_CE_LEN_MIN_DEFAULT)
#define MOTE_BT_DFT_HW_RECORRECT_EN (AGC_RECORRECT_EN)
#define MOTE_BT_DFT_CCA_THRESH (CONFIG_BT_CTRL_HW_CCA_VAL)
#define MOTE_BT_DFT_SCAN_BACKOFF_UPPERLIMITMAX (BT_CTRL_SCAN_BACKOFF_UPPERLIMITMAX)
#define MOTE_BT_DFT_DUP_LIST_REFRESH_PERIOD (DUPL_SCAN_CACHE_REFRESH_PERIOD)
#define MOTE_BT_DFT_BLE_50_FEAT_SUPP (BT_CTRL_50_FEATURE_SUPPORT)
#define MOTE_BT_DFT_BLE_CCA_MODE (BT_BLE_CCA_MODE)
#define MOTE_BT_DFT_BLE_DATA_LENTH_ZERO_AUX (BT_BLE_ADV_DATA_LENGTH_ZERO_AUX)
#define MOTE_BT_DFT_BLE_CHAN_ASS_EN (BT_CTRL_CHAN_ASS_EN)
#define MOTE_BT_DFT_BLE_PING_EN (BT_CTRL_LE_PING_EN)
#define MOTE_BT_DFT_BLE_LLCP_DISC_FLAG (BT_CTRL_BLE_LLCP_DISC_FLAG)
#define MOTE_BT_DFT_RUN_IN_FLASH (BT_CTRL_RUN_IN_FLASH_ONLY)
#define MOTE_BT_DFT_DTM_EN (BT_CTRL_DTM_ENABLE)
#define MOTE_BT_DFT_ENC_EN (BLE_SECURITY_ENABLE)
#define MOTE_BT_DFT_QA_TEST (BT_CTRL_BLE_TEST)
#define MOTE_BT_DFT_MASTER_EN (BT_CTRL_BLE_MASTER)
#define MOTE_BT_DFT_SCAN_EN (BT_CTRL_BLE_SCAN)
#define MOTE_BT_DFT_BLE_AA_CHECK (BLE_CTRL_CHECK_CONNECT_IND_ACCESS_ADDRESS_ENABLED)

/* the controller */
int btdm_controller_init(esp_bt_controller_config_t *config_opts);
void btdm_controller_deinit(void);
int btdm_controller_enable(esp_bt_mode_t mode);
void btdm_controller_disable(void);
uint8_t btdm_controller_get_mode(void);
const char *btdm_controller_get_compile_version(void);
void btdm_controller_rom_data_init(void);
bool btdm_lpclk_select_src(uint32_t sel);
bool btdm_lpclk_set_div(uint32_t div);
bool API_vhci_host_check_send_available(void);
void API_vhci_host_send_packet(uint8_t *data, uint16_t len);

/* the low-power clock's sources (bt.c's BTDM_LPCLK_SEL_*) */
#define BTDM_LPCLK_SEL_XTAL 0
#define BTDM_LPCLK_SEL_XTAL32K 1
#define BTDM_LPCLK_SEL_RTC_SLOW 2
#define BTDM_LPCLK_SEL_8M 3

/* the PHY (esp_phy's phy.h; esp_phy_init.h's types as bytes) */
int register_chipv7_phy(const uint8_t *init_data, uint8_t *cal_data, int cal_mode);
void phy_wakeup_init(void);
void phy_close_rf(void);
#define PHY_RF_CAL_PARTIAL 0
#define PHY_RF_CAL_NONE 1
#define PHY_RF_CAL_FULL 2
#define PHY_INIT_DATA_SIZE 128
#define PHY_CAL_DATA_SIZE 1904

/* the blob OS layer's C half (std/hal/arch/riscv/esp_osi/c/vhci.c): the
 * VHCI callbacks, and the NULL the configuration's hci_tl_funcs is for
 * VHCI (a raw pointer Mote cannot make, docs/cabi.md §2) */
int32_t esp_osi_vhci_register(void);
esp_bt_hci_tl_t *esp_osi_no_hci_tl(void);

#endif
