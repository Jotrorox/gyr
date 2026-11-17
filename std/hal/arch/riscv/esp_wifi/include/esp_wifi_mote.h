/* The ESP32-C3 Wi-Fi driver's API as hal.arch.riscv.esp_wifi uses it
 * (docs/wifi.md §6): `use c.esp_wifi_mote` generates its module from this
 * header with the project's [c] headers (docs/bindgen.md §5).
 *
 * esp_wifi.h is ESP-IDF's (v5.4.1, Apache-2.0, under
 * test/cparse/vendor/esp-idf): the interfaces, modes, events, reasons and
 * cipher types. Its functions are ESP-IDF's wifi_init.c and the blob's;
 * the ones Mote calls are the driver's internal entry points, as ESP-IDF's
 * private esp_private/wifi.h and wpa_supplicant's esp_wifi_driver.h
 * declare them, the PHY's as esp_phy's private phy.h does, and the C
 * half's (c/wifi.c). */
#ifndef MOTE_ESP_WIFI_H
#define MOTE_ESP_WIFI_H

#include "esp_wifi.h"

/* the driver (libnet80211.a). The entry points a callback calls (the
 * supplicant's esp_wifi_internal_tx, _set_sta_key_internal,
 * _set_appie_internal, _sta_connect_internal, _auth_done_internal, and
 * the PHY's two below) are declared in esp_wifi.mt's own extern block,
 * with the cycle's bound a generated module cannot carry: their
 * prototypes, as esp_wifi_driver.h has them, are
 *   esp_err_t esp_wifi_internal_tx(wifi_interface_t ifx, void *buffer, uint16_t len);
 *   int esp_wifi_set_sta_key_internal(int alg, u8 *addr, int key_idx, int set_tx, u8 *seq,
 *                                     size_t seq_len, u8 *key, size_t key_len, enum key_flag key_flag);
 *   int esp_wifi_set_appie_internal(uint8_t type, uint8_t *ie, uint16_t len, uint8_t flag);
 *   esp_err_t esp_wifi_sta_connect_internal(const uint8_t *bssid);
 *   bool esp_wifi_auth_done_internal(void);
 * (a buffer the driver only reads is a *u8 there, the enum its int) */
int esp_wifi_get_macaddr_internal(uint8_t if_index, uint8_t *macaddr);
/* Never defined nor called: it names esp_wifi.h's types, so that the
 * generated module holds them (bindgen takes what the header's own
 * declarations name): wifi_interface_t's WIFI_IF_STA, and the events and
 * reasons hal.arch.riscv.esp_wifi.link's constants are checked against. */
void mote_wifi_types(wifi_interface_t ifx, wifi_event_t id, wifi_err_reason_t reason);

/* esp_wifi_driver.h's constants the binding uses */
#define MOTE_WIFI_APPIE_RSN 4          /* WIFI_APPIE_RSN */
#define MOTE_WPA_ALG_CCMP 3            /* WIFI_WPA_ALG_CCMP */
#define MOTE_KEY_FLAG_PAIRWISE_RX_TX 0x2C   /* KEY_FLAG_PAIRWISE | KEY_FLAG_RX | KEY_FLAG_TX */
#define MOTE_KEY_FLAG_GROUP_RX 0x14         /* KEY_FLAG_GROUP | KEY_FLAG_RX */

/* the PHY (libphy.a): register_chipv7_phy(const uint8_t *init_data,
 * uint8_t *cal_data, int cal_mode) and phy_wifi_enable_set(uint8_t), in
 * esp_wifi.mt's block for the same reason */
#define MOTE_PHY_RF_CAL_FULL 2         /* PHY_RF_CAL_FULL */

/* the C half (c/wifi.c, libesp_wifi.a) */
int32_t esp_wifi_api_spawn(void);
int32_t esp_wifi_set_sta(const uint8_t *ssid, size_t slen, const uint8_t *psk, size_t plen);
void esp_wifi_isr(uint32_t source);
void esp_wifi_timer_fire(uint32_t slot);
#define MOTE_WIFI_TIMERS 16            /* WIFI_TIMERS of c/wifi.c */
#define MOTE_WIFI_OP_INIT 1
#define MOTE_WIFI_OP_START 2
#define MOTE_WIFI_OP_CONFIG 3
#define MOTE_WIFI_OP_CONNECT 4
#define MOTE_WIFI_OP_DISCONNECT 5

#endif
