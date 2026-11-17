/* The Wi-Fi half of the blob OS layer's C half (docs/wifi.md §3): what
 * Mote code cannot write because it is pointers, for Espressif's ESP32-C3
 * Wi-Fi driver (vendor/esp32c3/libnet80211.a, libpp.a, libcore.a,
 * libcoexist.a, beside libphy.a).
 *
 * The driver is handed its operating system as a table of function
 * pointers, wifi_osi_funcs_t, in the configuration esp_wifi_init_internal
 * takes; libcoexist.a takes one of its own, coex_adapter_funcs_t; the
 * driver calls the station's supplicant through a third, struct
 * wpa_funcs, and the crypto it does not do itself through a fourth,
 * wpa_crypto_funcs_t. The tables and each entry's adapter are here; what
 * an entry does is Mote's, as in esp_osi.c: a handle is an object's id,
 * a heap pointer an offset into the [c] blob_heap, and every count, wait
 * and table lives in the #[c_callback] fns of hal.arch.riscv.esp_osi
 * (mote_osi_*) and hal.arch.riscv.esp_wifi (mote_wifi_*, mote_wpa_*).
 * The supplicant (WPA2-PSK: the 4-way handshake, std.net.wpa) is Mote's
 * whole; this file only turns its entries' pointers into slices.
 *
 * What only C can hold: the handlers the driver gives for its interrupts
 * and timers (function pointers with an argument), the configuration
 * structs the driver reads (wifi_init_config_t, wifi_config_t), and the
 * API thread: the driver's API (esp_wifi_init_internal, _start,
 * _set_config, _connect_internal) posts to the driver's own task and
 * waits for its answer, which only a blob thread can do (docs/wifi.md
 * §4), so Mote asks this thread to make each call.
 *
 * The layouts are ESP-IDF v5.4.1's (Apache-2.0): wifi_osi_funcs_t is
 * idf/wifi_os_adapter.h itself, included; struct wpa_funcs is copied from
 * idf/esp_wifi_driver.h; wifi_init_config_t, wpa_crypto_funcs_t and
 * wifi_sta_config_t are declared here with the offsets `mote cparse`
 * gives for test/cparse/vendor's esp_wifi.h, each checked below. The
 * archives carry the MD5 prefixes of the headers they were built against,
 * and the API thread hands them those of ours before anything else.
 * Built by build.sh with clang for rv32imc, ilp32, into libesp_wifi.a. */

#include <stdarg.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "idf/wifi_os_adapter.h"

#define FOREVER OSI_FUNCS_TIME_BLOCKING
#define WIFI_INTRS 4    /* the CPU lines the driver may name (docs/wifi.md §3.2) */
#define WIFI_TIMERS 16  /* ETSTimers the driver arms at a time */

/* the MD5 prefixes of the headers this file follows (test_md5.sh's
 * check, made when the driver starts): idf/wifi_os_adapter.h,
 * test/cparse/vendor's esp_wifi_crypto_types.h, idf/esp_wifi_driver.h */
#define MD5_OSI "66dd6c8"
#define MD5_CRYPTO "80e5949"
#define MD5_SUPPLICANT "b795284"

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

/* ---- the Mote side ---------------------------------------------------------- */

/* hal.arch.riscv.esp_osi (shared with the BLE controller's table) */
extern void mote_osi_mask(void);
extern void mote_osi_unmask(void);
extern uint32_t mote_osi_sem_new(uint32_t max, uint32_t init);
extern void mote_osi_sem_free(uint32_t id);
extern int32_t mote_osi_sem_take(uint32_t id, uint32_t ms);
extern int32_t mote_osi_sem_give(uint32_t id);
extern uint32_t mote_osi_queue_new(uint32_t len, uint32_t item);
extern void mote_osi_queue_free(uint32_t id);
extern int32_t mote_osi_read_mac(uint8_t *mac, size_t len);
extern int32_t mote_osi_rand(void);
/* hal.arch.riscv.esp_osi, the entries only the Wi-Fi table has */
extern int32_t mote_osi_rmutex_take(uint32_t id, uint32_t ms);
extern int32_t mote_osi_rmutex_give(uint32_t id);
extern int32_t mote_osi_queue_front(uint32_t id, uint32_t ms);
extern uint32_t mote_osi_queue_waiting(uint32_t id);
extern uint32_t mote_osi_group_new(void);
extern void mote_osi_group_free(uint32_t id);
extern uint32_t mote_osi_group_set(uint32_t id, uint32_t bits);
extern uint32_t mote_osi_group_clear(uint32_t id, uint32_t bits);
extern uint32_t mote_osi_group_wait(uint32_t id, uint32_t bits, uint32_t clear, uint32_t all, uint32_t ms);
extern uint32_t mote_osi_thread_sem(void);
extern void mote_osi_delay(uint32_t ms);
extern uint32_t mote_osi_block_size(uint32_t off);
extern uint32_t mote_osi_heap_free(void);
extern uint64_t mote_osi_time_us(void);
extern void mote_osi_queue_done(uint32_t id, uint32_t recv);
/* hal.arch.riscv.esp_wifi */
extern int32_t mote_wifi_rx(const uint8_t *frame, size_t len);
extern void mote_wifi_event(int32_t id, const uint8_t *data, size_t len);
extern uint32_t mote_wifi_api_next(void);
extern void mote_wifi_api_done(int32_t r);
extern void mote_wifi_timer_arm(uint32_t slot, uint32_t us, uint32_t repeat);
extern void mote_wifi_timer_disarm(uint32_t slot);
extern void mote_wifi_clock(uint32_t on);
extern void mote_wifi_reset_mac(void);
extern int32_t mote_wifi_phy(uint32_t on);
/* std.net.wpa through hal.arch.riscv.esp_wifi: the supplicant */
extern int32_t mote_wpa_connect(const uint8_t *bssid, size_t len);
extern int32_t mote_wpa_rx_eapol(const uint8_t *src, size_t slen, const uint8_t *frame, size_t len);
extern uint32_t mote_wpa_in_4way(void);
extern void mote_wpa_disconnected(uint32_t reason);
extern void mote_wpa_txdone(const uint8_t *frame, size_t len, uint32_t failed);
extern int32_t mote_wpa_parse_ie(const uint8_t *ie, size_t len, uint32_t *out, size_t n);
extern int32_t mote_wpa_pbkdf2(const uint8_t *pass, size_t plen, const uint8_t *ssid, size_t slen,
			       uint32_t iterations, uint8_t *out, size_t olen);

/* hal.arch.riscv.esp_osi's C half (esp_osi.c) */
extern int esp_osi_task_create(void *fn, const char *name, uint32_t depth, void *param, uint32_t prio,
			       void *handle);
extern void esp_osi_task_delete(void *handle);
extern void esp_osi_yield(void);
extern int esp_osi_in_isr(void);
extern void *esp_osi_malloc(size_t size);
extern void esp_osi_free(void *p);
extern int esp_osi_queue_xfer(void *q, void *item, uint32_t ms, uint32_t recv);
extern uint32_t esp_osi_thread(void);
extern uint8_t mote_blob_heap[];

/* ---- the driver (libnet80211.a, libpp.a, libcoexist.a, libphy.a) ------------------ */

typedef int (*wifi_rxcb_t)(void *buffer, uint16_t len, void *eb);
extern int esp_wifi_init_internal(const void *config);
extern int esp_wifi_set_mode(uint32_t mode);
extern int esp_wifi_start(void);
extern int esp_wifi_set_config(uint32_t interface, void *conf);
extern int esp_wifi_connect_internal(void);
extern int esp_wifi_disconnect_internal(void);
extern int esp_wifi_set_ps(uint32_t type);
extern int esp_wifi_internal_reg_rxcb(uint32_t ifx, wifi_rxcb_t fn);
extern void esp_wifi_internal_free_rx_buffer(void *buffer);
extern int esp_wifi_register_wpa_cb_internal(void *cb);
extern int esp_wifi_register_eapol_txdonecb_internal(void (*fn)(uint8_t *, size_t, bool));
extern int esp_wifi_internal_osi_funcs_md5_check(const char *md5);
extern int esp_wifi_internal_crypto_funcs_md5_check(const char *md5);
extern int esp_wifi_internal_supplicant_header_md5_check(const char *md5);
extern int esp_coex_adapter_register(void *funcs);
extern int coex_pre_init(void);
extern int coex_init(void);
extern void coex_deinit(void);
extern int coex_enable(void);
extern void coex_disable(void);
extern uint32_t coex_status_get(uint8_t bitmap);
extern int coex_wifi_request(uint32_t event, uint32_t latency, uint32_t duration);
extern int coex_wifi_release(uint32_t event);
extern int coex_wifi_channel_set(uint8_t primary, uint8_t secondary);
extern int coex_event_duration_get(uint32_t event, uint32_t *duration);
extern int coex_pti_get(uint32_t event, uint8_t *pti);
extern void coex_schm_status_bit_clear(uint32_t type, uint32_t status);
extern void coex_schm_status_bit_set(uint32_t type, uint32_t status);
extern int coex_schm_interval_set(uint32_t interval);
extern uint32_t coex_schm_interval_get(void);
extern uint8_t coex_schm_curr_period_get(void);
extern void *coex_schm_curr_phase_get(void);
extern int coex_register_start_cb(int (*cb)(void));
extern int coex_schm_process_restart(void);
extern int coex_schm_register_callback(int type, int (*cb)(int));
/* the mask ROM's (vendor/esp32c3/rom/esp32c3.rom.ld) */
extern void ets_delay_us(uint32_t us);

/* ---- the configuration structs ------------------------------------------------- */

typedef struct {
	uint32_t size, version;
	void *hmac_sha256_vector, *pbkdf2_sha1, *aes_128_encrypt, *aes_128_decrypt, *omac1_aes_128,
	    *ccmp_decrypt, *ccmp_encrypt, *aes_gmac, *sha256_vector;
} wpa_crypto_funcs_t;
_Static_assert(sizeof(wpa_crypto_funcs_t) == 44, "wpa_crypto_funcs_t");

typedef struct {
	wifi_osi_funcs_t *osi_funcs;
	wpa_crypto_funcs_t wpa_crypto_funcs;
	int static_rx_buf_num, dynamic_rx_buf_num, tx_buf_type, static_tx_buf_num, dynamic_tx_buf_num,
	    rx_mgmt_buf_type, rx_mgmt_buf_num, cache_tx_buf_num, csi_enable, ampdu_rx_enable,
	    ampdu_tx_enable, amsdu_tx_enable, nvs_enable, nano_enable, rx_ba_win, wifi_task_core_id,
	    beacon_max_len, mgmt_sbuf_num;
	uint64_t feature_caps;
	bool sta_disconnected_pm;
	int espnow_max_encrypt_num, tx_hetb_queue_num;
	bool dump_hesigb_enable;
	int magic;
} wifi_init_config_t;
_Static_assert(sizeof(wifi_init_config_t) == 152, "wifi_init_config_t");
_Static_assert(offsetof(wifi_init_config_t, static_rx_buf_num) == 48, "static_rx_buf_num");
_Static_assert(offsetof(wifi_init_config_t, feature_caps) == 120, "feature_caps");
_Static_assert(offsetof(wifi_init_config_t, sta_disconnected_pm) == 128, "sta_disconnected_pm");
_Static_assert(offsetof(wifi_init_config_t, magic) == 144, "magic");

/* wifi_config_t's station member (the union's largest, 184 bytes):
 * the fields written here by name, the rest zero */
typedef struct {
	uint8_t ssid[32];
	uint8_t password[64];
	uint32_t scan_method;
	bool bssid_set;
	uint8_t bssid[6];
	uint8_t channel;
	uint16_t listen_interval;
	uint32_t sort_method;
	struct {
		int8_t rssi;
		uint32_t authmode;
		uint8_t rssi_5g_adjustment;
	} threshold;
	bool pmf_capable, pmf_required;
	uint8_t rest[184 - 130];
} wifi_sta_config_t;
_Static_assert(sizeof(wifi_sta_config_t) == 184, "wifi_sta_config_t");
_Static_assert(offsetof(wifi_sta_config_t, scan_method) == 96, "scan_method");
_Static_assert(offsetof(wifi_sta_config_t, listen_interval) == 108, "listen_interval");
_Static_assert(offsetof(wifi_sta_config_t, threshold.authmode) == 120, "threshold.authmode");
_Static_assert(offsetof(wifi_sta_config_t, pmf_capable) == 128, "pmf_cfg");

/* idf/esp_wifi_driver.h's, the station's entries named; NULL entries are
 * features the driver checks for (ESP-IDF zero-allocates its table) */
typedef struct {
	int proto, pairwise_cipher, group_cipher, key_mgmt, capabilities;
	size_t num_pmkid;
	const u8 *pmkid;
	int mgmt_group_cipher;
	uint8_t rsnxe_capa;
} wifi_wpa_ie_t;

struct wpa_funcs {
	bool (*wpa_sta_init)(void);
	bool (*wpa_sta_deinit)(void);
	int (*wpa_sta_connect)(uint8_t *bssid);
	void (*wpa_sta_connected_cb)(uint8_t *bssid);
	void (*wpa_sta_disconnected_cb)(uint8_t reason_code);
	int (*wpa_sta_rx_eapol)(u8 *src_addr, u8 *buf, u32 len);
	bool (*wpa_sta_in_4way_handshake)(void);
	void *(*wpa_ap_init)(void);
	bool (*wpa_ap_deinit)(void *data);
	bool (*wpa_ap_join)(void **sm, u8 *bssid, u8 *wpa_ie, u8 wpa_ie_len, u8 *rsnxe, u16 rsnxe_len,
			    bool *pmf_enable, int subtype, uint8_t *pairwise_cipher);
	bool (*wpa_ap_remove)(u8 *bssid);
	uint8_t *(*wpa_ap_get_wpa_ie)(uint8_t *len);
	bool (*wpa_ap_rx_eapol)(void *hapd_data, void *sm, u8 *data, size_t data_len);
	void (*wpa_ap_get_peer_spp_msg)(void *sm, bool *spp_cap, bool *spp_req);
	char *(*wpa_config_parse_string)(const char *value, size_t *len);
	int (*wpa_parse_wpa_ie)(const u8 *wpa_ie, size_t wpa_ie_len, wifi_wpa_ie_t *data);
	int (*wpa_config_bss)(u8 *bssid);
	int (*wpa_michael_mic_failure)(u16 is_unicast);
	uint8_t *(*wpa3_build_sae_msg)(uint8_t *bssid, uint32_t type, size_t *len);
	int (*wpa3_parse_sae_msg)(uint8_t *buf, size_t len, uint32_t type, uint16_t status);
	int (*wpa3_hostap_handle_auth)(uint8_t *buf, size_t len, uint32_t type, uint16_t status,
				       uint8_t *bssid);
	int (*wpa_sta_rx_mgmt)(u8 type, u8 *frame, size_t len, u8 *sender, int8_t rssi, u8 channel,
			       u64 current_tsf);
	void (*wpa_config_done)(void);
	uint8_t *(*owe_build_dhie)(uint16_t group);
	int (*owe_process_assoc_resp)(const u8 *rsn_ie, size_t rsn_len, const uint8_t *dh_ie, size_t dh_len);
	void (*wpa_sta_clear_curr_pmksa)(void);
};

/* ---- interrupts (docs/wifi.md §3.2) ---------------------------------------------- */

/* The driver routes a source to a CPU line (_set_intr), gives the line's
 * handler (_set_isr) and enables lines by mask (_ints_on). The startup
 * routes the sources Mote has ISRs for (hal.arch.riscv.esp_wifi.isr: the
 * MAC's and the power block's) to lines of its own, so the line number
 * the driver chose is only the key: a source's ISR runs the handler of
 * the line the driver gave it, while that line is enabled. */
static struct {
	uint32_t source;   /* plus one; 0: no source routed here */
	void (*fn)(void *);
	void *arg;
	uint32_t num;
} intrs[WIFI_INTRS];
static volatile uint32_t ints_on_mask;
static uint32_t in_isr;

static int line_slot(uint32_t num, int make)
{
	for (int i = 0; i < WIFI_INTRS; i++)
		if ((intrs[i].source || intrs[i].fn) && intrs[i].num == num)
			return i;
	if (make)
		for (int i = 0; i < WIFI_INTRS; i++)
			if (!intrs[i].source && !intrs[i].fn) {
				intrs[i].num = num;
				return i;
			}
	return -1;
}

static void set_intr(int32_t cpu, uint32_t source, uint32_t num, int32_t prio)
{
	(void)cpu;
	(void)prio;
	int i = line_slot(num, 1);
	if (i >= 0)
		intrs[i].source = source + 1;
}

static void clear_intr(uint32_t source, uint32_t num)
{
	(void)source;
	(void)num;
}

static void set_isr(int32_t n, void *f, void *arg)
{
	int i = line_slot((uint32_t)n, 1);
	if (i >= 0) {
		intrs[i].fn = (void (*)(void *))f;
		intrs[i].arg = arg;
	}
}

static void ints_on(uint32_t mask)
{
	ints_on_mask |= mask;
}

static void ints_off(uint32_t mask)
{
	ints_on_mask &= ~mask;
}

/* From the Mote ISR of interrupt source `source`. */
void esp_wifi_isr(uint32_t source)
{
	for (int i = 0; i < WIFI_INTRS; i++)
		if (intrs[i].source == source + 1 && intrs[i].fn && intrs[i].num < 32 &&
		    (ints_on_mask & (1u << intrs[i].num))) {
			in_isr++;
			intrs[i].fn(intrs[i].arg);
			in_isr--;
		}
}

static bool is_from_isr(void)
{
	return in_isr != 0 || esp_osi_in_isr();
}

/* ---- timers (docs/wifi.md §3.3) --------------------------------------------------- */

/* An ETSTimer is the driver's own struct; its address is the key of a
 * slot here, which holds the function and argument. Mote keeps the
 * deadlines (mote_wifi_timer_arm) and calls esp_wifi_timer_fire when one
 * is due, from its timer task: outside every blob thread, as ESP-IDF's
 * esp_timer task is outside the Wi-Fi task. */
static struct {
	void *timer;
	void (*fn)(void *);
	void *arg;
} timers[WIFI_TIMERS];

static int timer_slot(void *t, int make)
{
	for (int i = 0; i < WIFI_TIMERS; i++)
		if (timers[i].timer == t)
			return i;
	if (make)
		for (int i = 0; i < WIFI_TIMERS; i++)
			if (!timers[i].timer) {
				timers[i].timer = t;
				return i;
			}
	return -1;
}

static void timer_setfn(void *t, void *fn, void *arg)
{
	int i = timer_slot(t, 1);
	if (i < 0)
		return;
	mote_wifi_timer_disarm((uint32_t)i);
	timers[i].fn = (void (*)(void *))fn;
	timers[i].arg = arg;
}

static void timer_arm_us(void *t, uint32_t us, bool repeat)
{
	int i = timer_slot(t, 0);
	if (i >= 0)
		mote_wifi_timer_arm((uint32_t)i, us ? us : 1, repeat);
}

static void timer_arm(void *t, uint32_t ms, bool repeat)
{
	timer_arm_us(t, ms * 1000u, repeat);
}

static void timer_disarm(void *t)
{
	int i = timer_slot(t, 0);
	if (i >= 0)
		mote_wifi_timer_disarm((uint32_t)i);
}

static void timer_done(void *t)
{
	int i = timer_slot(t, 0);
	if (i >= 0) {
		mote_wifi_timer_disarm((uint32_t)i);
		timers[i].timer = NULL;
		timers[i].fn = NULL;
	}
}

void esp_wifi_timer_fire(uint32_t slot)
{
	if (slot < WIFI_TIMERS && timers[slot].fn)
		timers[slot].fn(timers[slot].arg);
}

/* ---- semaphores, mutexes, queues, event groups ----------------------------------------- */

static uint32_t id_of(void *h)
{
	return (uint32_t)(uintptr_t)h;
}

static void *as_handle(uint32_t id)
{
	return (void *)(uintptr_t)id;
}

static void *semphr_create(uint32_t max, uint32_t init)
{
	return as_handle(mote_osi_sem_new(max, init));
}

static void semphr_delete(void *s)
{
	mote_osi_sem_free(id_of(s));
}

static int32_t semphr_take(void *s, uint32_t ticks)
{
	return mote_osi_sem_take(id_of(s), ticks);
}

static int32_t semphr_give(void *s)
{
	return mote_osi_sem_give(id_of(s));
}

static int32_t semphr_take_isr(void *s, void *hptw)
{
	(void)hptw;
	return mote_osi_sem_take(id_of(s), 0);
}

static int32_t semphr_give_isr(void *s, void *hptw)
{
	(void)hptw;
	return mote_osi_sem_give(id_of(s));
}

static void *thread_semphr_get(void)
{
	return as_handle(mote_osi_thread_sem());
}

/* every mutex of the driver is taken recursively (xSemaphoreTakeRecursive) */
static void *mutex_create(void)
{
	return as_handle(mote_osi_sem_new(1, 1));
}

static int32_t mutex_lock(void *m)
{
	return mote_osi_rmutex_take(id_of(m), FOREVER);
}

static int32_t mutex_unlock(void *m)
{
	return mote_osi_rmutex_give(id_of(m));
}

static void *queue_create(uint32_t len, uint32_t item)
{
	return as_handle(mote_osi_queue_new(len, item));
}

static void queue_delete(void *q)
{
	mote_osi_queue_free(id_of(q));
}

static int32_t queue_send(void *q, void *item, uint32_t ticks)
{
	return esp_osi_queue_xfer(q, item, ticks, 0);
}

static int32_t queue_send_isr(void *q, void *item, void *hptw)
{
	(void)hptw;
	return esp_osi_queue_xfer(q, item, 0, 0);
}

/* to the front: the slot before the oldest item, given masked like a
 * send's (esp_osi.c's queue_xfer), then counted in */
static int32_t queue_send_front(void *q, void *item, uint32_t ticks)
{
	uint32_t id = id_of(q);
	int32_t off = mote_osi_queue_front(id, ticks);
	if (off < 0)
		return 0;
	extern uint32_t mote_osi_queue_item(uint32_t id);
	uint32_t n = mote_osi_queue_item(id);
	uint8_t *slot = mote_blob_heap + off, *p = item;
	for (uint32_t i = 0; i < n; i++)
		slot[i] = p[i];
	mote_osi_queue_done(id, 2);
	return 1;
}

static int32_t queue_recv(void *q, void *item, uint32_t ticks)
{
	return esp_osi_queue_xfer(q, item, ticks, 1);
}

static uint32_t queue_msg_waiting(void *q)
{
	return mote_osi_queue_waiting(id_of(q));
}

/* wifi_static_queue_t: { handle, storage }, in the heap */
static void *wifi_create_queue(int len, int item)
{
	void **sq = esp_osi_malloc(2 * sizeof(void *));
	if (!sq)
		return NULL;
	sq[0] = queue_create((uint32_t)len, (uint32_t)item);
	sq[1] = NULL;
	if (!sq[0]) {
		esp_osi_free(sq);
		return NULL;
	}
	return sq;
}

static void wifi_delete_queue(void *queue)
{
	void **sq = queue;
	if (sq) {
		queue_delete(sq[0]);
		esp_osi_free(sq);
	}
}

static void *event_group_create(void)
{
	return as_handle(mote_osi_group_new());
}

static void event_group_delete(void *e)
{
	mote_osi_group_free(id_of(e));
}

static uint32_t event_group_set_bits(void *e, uint32_t bits)
{
	return mote_osi_group_set(id_of(e), bits);
}

static uint32_t event_group_clear_bits(void *e, uint32_t bits)
{
	return mote_osi_group_clear(id_of(e), bits);
}

static uint32_t event_group_wait_bits(void *e, uint32_t bits, int clear, int all, uint32_t ticks)
{
	return mote_osi_group_wait(id_of(e), bits, clear != 0, all != 0, ticks);
}

/* ---- tasks ------------------------------------------------------------------------------ */

static int32_t task_create_pinned(void *fn, const char *name, uint32_t depth, void *param, uint32_t prio,
				  void *handle, uint32_t core)
{
	(void)core;
	return esp_osi_task_create(fn, name, depth, param, prio, handle);
}

static int32_t task_create(void *fn, const char *name, uint32_t depth, void *param, uint32_t prio,
			   void *handle)
{
	return esp_osi_task_create(fn, name, depth, param, prio, handle);
}

static void task_delay(uint32_t ticks)
{
	mote_osi_delay(ticks);
}

/* a tick is a millisecond (docs/wifi.md §3.1) */
static int32_t task_ms_to_tick(uint32_t ms)
{
	return (int32_t)ms;
}

static void *task_get_current(void)
{
	return as_handle(esp_osi_thread());
}

static int32_t task_get_max_priority(void)
{
	return 25;   /* configMAX_PRIORITIES of ESP-IDF's FreeRTOS */
}

/* ---- memory -------------------------------------------------------------------------------- */

static void *osi_calloc(size_t n, size_t size)
{
	size_t t = n * size;
	if (size && t / size != n)
		return NULL;
	uint8_t *p = esp_osi_malloc(t);
	for (size_t i = 0; p && i < t; i++)
		p[i] = 0;
	return p;
}

static void *osi_zalloc(size_t size)
{
	return osi_calloc(1, size);
}

static void *osi_realloc(void *old, size_t size)
{
	if (!old)
		return esp_osi_malloc(size);
	uint32_t have = mote_osi_block_size((uint32_t)((uint8_t *)old - mote_blob_heap) + 1);
	uint8_t *p = esp_osi_malloc(size);
	if (!p)
		return NULL;
	for (size_t i = 0; i < size && i < have; i++)
		p[i] = ((uint8_t *)old)[i];
	esp_osi_free(old);
	return p;
}

static uint32_t free_heap_size(void)
{
	return mote_osi_heap_free();
}

/* libpp.a's hal_crypto.o calls free by name */
void free(void *p)
{
	esp_osi_free(p);
}

static void *spin_lock_create(void)
{
	return esp_osi_malloc(8);
}

static uint32_t int_disable(void *mux)
{
	(void)mux;
	mote_osi_mask();
	return 0;
}

static void int_restore(void *mux, uint32_t tmp)
{
	(void)mux;
	(void)tmp;
	mote_osi_unmask();
}

static void task_yield_from_isr(void)
{
	/* the executor polls whoever was woken when the ISR returns */
}

/* ---- events, the MAC, the PHY ------------------------------------------------------------------ */

/* ESP_EVENT_DEFINE_BASE(WIFI_EVENT): the driver posts its events under
 * this base; the layer hands them to Mote by number */
const char *WIFI_EVENT = "WIFI_EVENT";

static int32_t event_post(const char *base, int32_t id, void *data, size_t size, uint32_t ticks)
{
	(void)ticks;
	if (base == WIFI_EVENT)
		mote_wifi_event(id, data ? data : (void *)"", data ? size : 0);
	return 0;
}

static int read_mac(uint8_t *mac, unsigned int type)
{
	int32_t r = mote_osi_read_mac(mac, 6);
	/* ESP_MAC_WIFI_STA 0, ESP_MAC_WIFI_SOFTAP 1, ESP_MAC_BT 2: the base
	 * address plus the type, as esp_read_mac derives them from the eFuse */
	mac[5] = (uint8_t)(mac[5] + type);
	return r;
}

static uint32_t osi_random(void)
{
	/* the C3's RNG_DATA_REG (TRM §25): random while the radio runs */
	return *(volatile uint32_t *)0x600260B0u;
}

static unsigned long osi_random_ul(void)
{
	return osi_random();
}

static int get_random(uint8_t *buf, size_t len)
{
	for (size_t i = 0; i < len; i++)
		buf[i] = (uint8_t)osi_random();
	return 0;
}

static int64_t timer_get_time(void)
{
	return (int64_t)mote_osi_time_us();
}

static int get_time(void *t)
{
	/* struct os_time { os_time_t sec; suseconds_t usec; }, 32-bit each */
	uint64_t us = mote_osi_time_us();
	((uint32_t *)t)[0] = (uint32_t)(us / 1000000u);
	((uint32_t *)t)[1] = (uint32_t)(us % 1000000u);
	return 0;
}

static uint32_t log_timestamp(void)
{
	return (uint32_t)(mote_osi_time_us() / 1000u);
}

/* the low-power clock's period in the 12-bit fraction the driver wants:
 * the main crystal divided to 1 MHz (as the BLE layer selects it), so
 * one µs, (1 << 19) >> 7 (esp_coex_adapter.c) */
static uint32_t slowclk_cal_get(void)
{
	return (1u << 19) >> 7;
}

static void phy_enable(void)
{
	(void)mote_wifi_phy(1);
}

static void phy_disable(void)
{
	(void)mote_wifi_phy(0);
}

static int phy_update_country_info(const char *country)
{
	(void)country;
	return 0;
}

static void wifi_reset_mac(void)
{
	mote_wifi_reset_mac();
}

static void wifi_clock_enable(void)
{
	mote_wifi_clock(1);
}

static void wifi_clock_disable(void)
{
	mote_wifi_clock(0);
}

static bool env_is_chip(void)
{
	return true;
}

/* ---- what is off: NVS, logging, power management -------------------------------------------------- */

/* nvs_enable is 0: the driver keeps nothing in flash, and these entries
 * answer ESP_ERR_NVS_NOT_FOUND (0x1102) as an empty NVS does */
#define NVS_NOT_FOUND 0x1102
static int nvs_set_i8(uint32_t h, const char *k, int8_t v) { (void)h; (void)k; (void)v; return NVS_NOT_FOUND; }
static int nvs_get_i8(uint32_t h, const char *k, int8_t *v) { (void)h; (void)k; (void)v; return NVS_NOT_FOUND; }
static int nvs_set_u8(uint32_t h, const char *k, uint8_t v) { (void)h; (void)k; (void)v; return NVS_NOT_FOUND; }
static int nvs_get_u8(uint32_t h, const char *k, uint8_t *v) { (void)h; (void)k; (void)v; return NVS_NOT_FOUND; }
static int nvs_set_u16(uint32_t h, const char *k, uint16_t v) { (void)h; (void)k; (void)v; return NVS_NOT_FOUND; }
static int nvs_get_u16(uint32_t h, const char *k, uint16_t *v) { (void)h; (void)k; (void)v; return NVS_NOT_FOUND; }
static int nvs_open(const char *n, unsigned int m, uint32_t *h) { (void)n; (void)m; (void)h; return NVS_NOT_FOUND; }
static void nvs_close(uint32_t h) { (void)h; }
static int nvs_commit(uint32_t h) { (void)h; return NVS_NOT_FOUND; }
static int nvs_set_blob(uint32_t h, const char *k, const void *v, size_t n) { (void)h; (void)k; (void)v; (void)n; return NVS_NOT_FOUND; }
static int nvs_get_blob(uint32_t h, const char *k, void *v, size_t *n) { (void)h; (void)k; (void)v; (void)n; return NVS_NOT_FOUND; }
static int nvs_erase_key(uint32_t h, const char *k) { (void)h; (void)k; return NVS_NOT_FOUND; }

/* the driver's log: Mote's log table cannot decode printf formats */
static void log_write(unsigned int level, const char *tag, const char *format, ...)
{
	(void)level;
	(void)tag;
	(void)format;
}

static void log_writev(unsigned int level, const char *tag, const char *format, va_list args)
{
	(void)level;
	(void)tag;
	(void)format;
	(void)args;
}

static void nothing(void)
{
}

/* ---- coexistence: libcoexist.a's own entries, as ESP-IDF's adapter calls them ------------------- */

static int coex_init_w(void) { return coex_init(); }
static void coex_deinit_w(void) { coex_deinit(); }
static int coex_enable_w(void) { return coex_enable(); }
static void coex_disable_w(void) { coex_disable(); }
static uint32_t coex_status_get_w(void) { return coex_status_get(0x01); /* COEX_STATUS_GET_WIFI_BITMAP */ }
static void coex_condition_set(uint32_t type, bool dissatisfy) { (void)type; (void)dissatisfy; }
static int coex_schm_flexible_period_set(uint8_t p) { (void)p; return 0; }
static uint8_t coex_schm_flexible_period_get(void) { return 1; }

/* coex_adapter_funcs_t (esp_coex's private esp_coexist_adapter.h, v2):
 * on the C3 it has no spin locks */
static struct {
	int32_t version;
	void (*task_yield_from_isr)(void);
	void *(*semphr_create)(uint32_t, uint32_t);
	void (*semphr_delete)(void *);
	int32_t (*semphr_take_from_isr)(void *, void *);
	int32_t (*semphr_give_from_isr)(void *, void *);
	int32_t (*semphr_take)(void *, uint32_t);
	int32_t (*semphr_give)(void *);
	int (*is_in_isr)(void);
	void *(*malloc_internal)(size_t);
	void (*free)(void *);
	int64_t (*esp_timer_get_time)(void);
	bool (*env_is_chip)(void);
	void (*timer_disarm)(void *);
	void (*timer_done)(void *);
	void (*timer_setfn)(void *, void *, void *);
	void (*timer_arm_us)(void *, uint32_t, bool);
	int (*debug_matrix_init)(int, int, bool);
	int (*xtal_freq_get)(void);
	int32_t magic;
} coex_funcs;

static int is_in_isr_int(void)
{
	return is_from_isr();
}

static int debug_matrix_init(int e, int s, bool r)
{
	(void)e;
	(void)s;
	(void)r;
	return 0x106;   /* ESP_ERR_NOT_SUPPORTED */
}

static int xtal_freq_get(void)
{
	return 40;
}

/* ---- the crypto table (docs/wifi.md §5.3) -------------------------------------------------- */

static int pbkdf2_sha1(const char *pass, const uint8_t *ssid, size_t slen, int iterations, uint8_t *buf,
		       size_t blen)
{
	size_t plen = 0;
	while (pass[plen])
		plen++;
	return mote_wpa_pbkdf2((const uint8_t *)pass, plen, ssid, slen, (uint32_t)iterations, buf, blen);
}

/* what WPA2-PSK with CCMP in hardware never asks for: SHA-256 (the
 * SHA-256 AKMs, WPA3), AES-CBC and OMAC1 (WPS, management-frame
 * protection), software CCMP and GMAC (PMF, GCMP): refused */
static int refuse(void)
{
	return -1;
}

/* ---- the supplicant's entries (std.net.wpa, through hal.arch.riscv.esp_wifi) ------------------------ */

static bool wpa_sta_init(void)
{
	return true;
}

static bool wpa_sta_deinit(void)
{
	return true;
}

static int wpa_sta_connect(uint8_t *bssid)
{
	return mote_wpa_connect(bssid, 6);
}

static void wpa_sta_connected_cb(uint8_t *bssid)
{
	(void)bssid;
}

static void wpa_sta_disconnected_cb(uint8_t reason)
{
	mote_wpa_disconnected(reason);
}

static int wpa_sta_rx_eapol(u8 *src, u8 *buf, u32 len)
{
	return mote_wpa_rx_eapol(src, 6, buf, len);
}

static bool wpa_sta_in_4way(void)
{
	return mote_wpa_in_4way() != 0;
}

/* hostap's wpa_config_parse_string: "text" as it is, else hex digits,
 * into a heap copy ending in NUL */
static int hexval(char c)
{
	if (c >= '0' && c <= '9')
		return c - '0';
	if (c >= 'a' && c <= 'f')
		return c - 'a' + 10;
	if (c >= 'A' && c <= 'F')
		return c - 'A' + 10;
	return -1;
}

int hexstr2bin(const char *hex, uint8_t *buf, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		int a = hexval(hex[2 * i]), b = a < 0 ? -1 : hexval(hex[2 * i + 1]);
		if (a < 0 || b < 0)
			return -1;
		buf[i] = (uint8_t)(a << 4 | b);
	}
	return 0;
}

static char *wpa_config_parse_string(const char *value, size_t *len)
{
	size_t n = 0;
	if (*value == '"') {
		value++;
		while (value[n] && value[n] != '"')
			n++;
		if (value[n] != '"')
			return NULL;
		char *s = esp_osi_malloc(n + 1);
		if (!s)
			return NULL;
		for (size_t i = 0; i < n; i++)
			s[i] = value[i];
		s[n] = 0;
		*len = n;
		return s;
	}
	while (value[n])
		n++;
	if (n == 0 || n % 2)
		return NULL;
	char *s = esp_osi_malloc(n / 2 + 1);
	if (!s)
		return NULL;
	if (hexstr2bin(value, (uint8_t *)s, n / 2)) {
		esp_osi_free(s);
		return NULL;
	}
	s[n / 2] = 0;
	*len = n / 2;
	return s;
}

/* an EAPOL frame the driver sent (or gave up on): message 4's keys are
 * installed only once it is out, in the clear */
static void eapol_txdone(uint8_t *frame, size_t len, bool failed)
{
	mote_wpa_txdone(frame ? frame : (uint8_t *)"", frame ? len : 0, failed);
}

/* the WPA or RSN element of a beacon: Mote parses it into eight words */
static int wpa_parse_wpa_ie(const u8 *ie, size_t len, wifi_wpa_ie_t *data)
{
	uint32_t w[8] = {0};
	int r = mote_wpa_parse_ie(ie, len, w, 8);
	data->proto = (int)w[0];
	data->pairwise_cipher = (int)w[1];
	data->group_cipher = (int)w[2];
	data->key_mgmt = (int)w[3];
	data->capabilities = (int)w[4];
	data->num_pmkid = w[5];
	data->pmkid = w[5] ? ie + w[6] : NULL;
	data->mgmt_group_cipher = (int)w[7];
	data->rsnxe_capa = 0;
	return r;
}

static int wpa_michael_mic_failure(u16 unicast)
{
	(void)unicast;
	return 0;   /* TKIP is not offered: CCMP only */
}

static struct wpa_funcs wpa_cb = {
	.wpa_sta_init = wpa_sta_init,
	.wpa_sta_deinit = wpa_sta_deinit,
	.wpa_sta_connect = wpa_sta_connect,
	.wpa_sta_connected_cb = wpa_sta_connected_cb,
	.wpa_sta_disconnected_cb = wpa_sta_disconnected_cb,
	.wpa_sta_rx_eapol = wpa_sta_rx_eapol,
	.wpa_sta_in_4way_handshake = wpa_sta_in_4way,
	.wpa_config_parse_string = wpa_config_parse_string,
	.wpa_parse_wpa_ie = wpa_parse_wpa_ie,
	.wpa_michael_mic_failure = wpa_michael_mic_failure,
	.wpa_config_done = nothing,
	.wpa_sta_clear_curr_pmksa = nothing,
};

/* ---- the OS table ---------------------------------------------------------------------- */

static wifi_osi_funcs_t osi_funcs = {
	._version = ESP_WIFI_OS_ADAPTER_VERSION,
	._env_is_chip = env_is_chip,
	._set_intr = set_intr,
	._clear_intr = clear_intr,
	._set_isr = set_isr,
	._ints_on = ints_on,
	._ints_off = ints_off,
	._is_from_isr = is_from_isr,
	._spin_lock_create = spin_lock_create,
	._spin_lock_delete = esp_osi_free,
	._wifi_int_disable = int_disable,
	._wifi_int_restore = int_restore,
	._task_yield_from_isr = task_yield_from_isr,
	._semphr_create = semphr_create,
	._semphr_delete = semphr_delete,
	._semphr_take = semphr_take,
	._semphr_give = semphr_give,
	._wifi_thread_semphr_get = thread_semphr_get,
	._mutex_create = mutex_create,
	._recursive_mutex_create = mutex_create,
	._mutex_delete = semphr_delete,
	._mutex_lock = mutex_lock,
	._mutex_unlock = mutex_unlock,
	._queue_create = queue_create,
	._queue_delete = queue_delete,
	._queue_send = queue_send,
	._queue_send_from_isr = queue_send_isr,
	._queue_send_to_back = queue_send,
	._queue_send_to_front = queue_send_front,
	._queue_recv = queue_recv,
	._queue_msg_waiting = queue_msg_waiting,
	._event_group_create = event_group_create,
	._event_group_delete = event_group_delete,
	._event_group_set_bits = event_group_set_bits,
	._event_group_clear_bits = event_group_clear_bits,
	._event_group_wait_bits = event_group_wait_bits,
	._task_create_pinned_to_core = task_create_pinned,
	._task_create = task_create,
	._task_delete = esp_osi_task_delete,
	._task_delay = task_delay,
	._task_ms_to_tick = task_ms_to_tick,
	._task_get_current_task = task_get_current,
	._task_get_max_priority = task_get_max_priority,
	._malloc = esp_osi_malloc,
	._free = esp_osi_free,
	._event_post = event_post,
	._get_free_heap_size = free_heap_size,
	._rand = osi_random,
	._dport_access_stall_other_cpu_start_wrap = nothing,
	._dport_access_stall_other_cpu_end_wrap = nothing,
	._wifi_apb80m_request = nothing,
	._wifi_apb80m_release = nothing,
	._phy_disable = phy_disable,
	._phy_enable = phy_enable,
	._phy_update_country_info = phy_update_country_info,
	._read_mac = read_mac,
	._timer_arm = timer_arm,
	._timer_disarm = timer_disarm,
	._timer_done = timer_done,
	._timer_setfn = timer_setfn,
	._timer_arm_us = timer_arm_us,
	._wifi_reset_mac = wifi_reset_mac,
	._wifi_clock_enable = wifi_clock_enable,
	._wifi_clock_disable = wifi_clock_disable,
	._wifi_rtc_enable_iso = nothing,
	._wifi_rtc_disable_iso = nothing,
	._esp_timer_get_time = timer_get_time,
	._nvs_set_i8 = nvs_set_i8,
	._nvs_get_i8 = nvs_get_i8,
	._nvs_set_u8 = nvs_set_u8,
	._nvs_get_u8 = nvs_get_u8,
	._nvs_set_u16 = nvs_set_u16,
	._nvs_get_u16 = nvs_get_u16,
	._nvs_open = nvs_open,
	._nvs_close = nvs_close,
	._nvs_commit = nvs_commit,
	._nvs_set_blob = nvs_set_blob,
	._nvs_get_blob = nvs_get_blob,
	._nvs_erase_key = nvs_erase_key,
	._get_random = get_random,
	._get_time = get_time,
	._random = osi_random_ul,
	._slowclk_cal_get = slowclk_cal_get,
	._log_write = log_write,
	._log_writev = log_writev,
	._log_timestamp = log_timestamp,
	._malloc_internal = esp_osi_malloc,
	._realloc_internal = osi_realloc,
	._calloc_internal = osi_calloc,
	._zalloc_internal = osi_zalloc,
	._wifi_malloc = esp_osi_malloc,
	._wifi_realloc = osi_realloc,
	._wifi_calloc = osi_calloc,
	._wifi_zalloc = osi_zalloc,
	._wifi_create_queue = wifi_create_queue,
	._wifi_delete_queue = wifi_delete_queue,
	._coex_init = coex_init_w,
	._coex_deinit = coex_deinit_w,
	._coex_enable = coex_enable_w,
	._coex_disable = coex_disable_w,
	._coex_status_get = coex_status_get_w,
	._coex_condition_set = coex_condition_set,
	._coex_wifi_request = coex_wifi_request,
	._coex_wifi_release = coex_wifi_release,
	._coex_wifi_channel_set = coex_wifi_channel_set,
	._coex_event_duration_get = coex_event_duration_get,
	._coex_pti_get = coex_pti_get,
	._coex_schm_status_bit_clear = coex_schm_status_bit_clear,
	._coex_schm_status_bit_set = coex_schm_status_bit_set,
	._coex_schm_interval_set = coex_schm_interval_set,
	._coex_schm_interval_get = coex_schm_interval_get,
	._coex_schm_curr_period_get = coex_schm_curr_period_get,
	._coex_schm_curr_phase_get = coex_schm_curr_phase_get,
	._coex_register_start_cb = coex_register_start_cb,
	._coex_schm_process_restart = coex_schm_process_restart,
	._coex_schm_register_cb = coex_schm_register_callback,
	._coex_schm_flexible_period_set = coex_schm_flexible_period_set,
	._coex_schm_flexible_period_get = coex_schm_flexible_period_get,
	._magic = ESP_WIFI_OS_ADAPTER_MAGIC,
};

/* ---- the configuration (WIFI_INIT_CONFIG_DEFAULT, docs/wifi.md §3.4) --------------------------------- */

static wifi_init_config_t init_config = {
	.osi_funcs = &osi_funcs,
	.wpa_crypto_funcs = {
		.size = sizeof(wpa_crypto_funcs_t),
		.version = 0x00000001,   /* ESP_WIFI_CRYPTO_VERSION */
		.hmac_sha256_vector = (void *)refuse,
		.pbkdf2_sha1 = (void *)pbkdf2_sha1,
		.aes_128_encrypt = (void *)refuse,
		.aes_128_decrypt = (void *)refuse,
		.omac1_aes_128 = (void *)refuse,
		.ccmp_decrypt = (void *)refuse,
		.ccmp_encrypt = (void *)refuse,
		.aes_gmac = (void *)refuse,
		.sha256_vector = (void *)refuse,
	},
	/* ESP-IDF v5.4.1's Kconfig defaults (components/esp_wifi/Kconfig) */
	.static_rx_buf_num = 10,
	.dynamic_rx_buf_num = 32,
	.tx_buf_type = 1,          /* dynamic */
	.static_tx_buf_num = 0,
	.dynamic_tx_buf_num = 32,
	.rx_mgmt_buf_type = 0,     /* static */
	.rx_mgmt_buf_num = 5,
	.cache_tx_buf_num = 0,
	.csi_enable = 0,
	.ampdu_rx_enable = 1,
	.ampdu_tx_enable = 1,
	.amsdu_tx_enable = 0,
	.nvs_enable = 0,           /* not ESP-IDF's default: no NVS here */
	.nano_enable = 0,
	.rx_ba_win = 6,
	.wifi_task_core_id = 0,
	.beacon_max_len = 752,
	.mgmt_sbuf_num = 32,
	.feature_caps = 0,         /* no WPA3-SAE, FTM, GCMP, GMAC, 11r, enterprise */
	.sta_disconnected_pm = false,
	.espnow_max_encrypt_num = 7,
	.tx_hetb_queue_num = 1,
	.dump_hesigb_enable = false,
	.magic = 0x1F2F3F4F,       /* WIFI_INIT_CONFIG_MAGIC */
};

static wifi_sta_config_t sta_config;

/* The station's network: its SSID (1 to 32 bytes) and passphrase (8 to 63
 * characters; empty: an open network), for the next connect. */
int32_t esp_wifi_set_sta(const uint8_t *ssid, size_t slen, const uint8_t *psk, size_t plen)
{
	if (slen < 1 || slen > 32 || plen > 63 || (plen && plen < 8))
		return -1;
	uint8_t *z = (uint8_t *)&sta_config;
	for (size_t i = 0; i < sizeof sta_config; i++)
		z[i] = 0;
	for (size_t i = 0; i < slen; i++)
		sta_config.ssid[i] = ssid[i];
	for (size_t i = 0; i < plen; i++)
		sta_config.password[i] = psk[i];
	sta_config.threshold.authmode = plen ? 3 : 0;   /* WIFI_AUTH_WPA2_PSK, WIFI_AUTH_OPEN */
	sta_config.listen_interval = 3;
	sta_config.pmf_capable = false;     /* no management-frame protection: OMAC1 is refused */
	return 0;
}

/* ---- the receive path ------------------------------------------------------------------------ */

/* The driver hands up each Ethernet frame it received for the station
 * (wifi_rxcb_t), on its own thread; Mote copies it into its ring and the
 * driver's buffer goes back at once. */
static int rx(void *buffer, uint16_t len, void *eb)
{
	mote_wifi_rx(buffer, len);
	esp_wifi_internal_free_rx_buffer(eb);
	return 0;
}

/* ---- the API thread (docs/wifi.md §4) --------------------------------------------------------------- */

enum { OP_INIT = 1, OP_START, OP_CONFIG, OP_CONNECT, OP_DISCONNECT };

static int init(void)
{
	coex_funcs.version = 2;   /* COEX_ADAPTER_VERSION */
	coex_funcs.task_yield_from_isr = task_yield_from_isr;
	coex_funcs.semphr_create = semphr_create;
	coex_funcs.semphr_delete = semphr_delete;
	coex_funcs.semphr_take_from_isr = semphr_take_isr;
	coex_funcs.semphr_give_from_isr = semphr_give_isr;
	coex_funcs.semphr_take = semphr_take;
	coex_funcs.semphr_give = semphr_give;
	coex_funcs.is_in_isr = is_in_isr_int;
	coex_funcs.malloc_internal = esp_osi_malloc;
	coex_funcs.free = esp_osi_free;
	coex_funcs.esp_timer_get_time = timer_get_time;
	coex_funcs.env_is_chip = env_is_chip;
	coex_funcs.timer_disarm = timer_disarm;
	coex_funcs.timer_done = timer_done;
	coex_funcs.timer_setfn = timer_setfn;
	coex_funcs.timer_arm_us = timer_arm_us;
	coex_funcs.debug_matrix_init = debug_matrix_init;
	coex_funcs.xtal_freq_get = xtal_freq_get;
	coex_funcs.magic = (int32_t)0xDEADBEAF;   /* COEX_ADAPTER_MAGIC */
	if (esp_wifi_internal_osi_funcs_md5_check(MD5_OSI) || esp_wifi_internal_crypto_funcs_md5_check(MD5_CRYPTO) ||
	    esp_wifi_internal_supplicant_header_md5_check(MD5_SUPPLICANT))
		return 0x3001;   /* ESP_ERR_WIFI_NOT_INIT's base: the headers are not the driver's */
	int r = esp_coex_adapter_register(&coex_funcs);
	if (!r)
		r = coex_pre_init();
	if (!r)
		r = esp_wifi_init_internal(&init_config);
	if (!r)
		r = esp_wifi_register_wpa_cb_internal(&wpa_cb);
	if (!r)
		r = esp_wifi_register_eapol_txdonecb_internal(eapol_txdone);
	if (!r)
		r = esp_wifi_internal_reg_rxcb(0, rx);   /* WIFI_IF_STA */
	return r;
}

static void api_thread(void *arg)
{
	(void)arg;
	for (;;) {
		uint32_t op = mote_wifi_api_next();
		int r;
		switch (op) {
		case OP_INIT:
			r = init();
			break;
		case OP_START:
			r = esp_wifi_set_mode(1);   /* WIFI_MODE_STA */
			if (!r)
				r = esp_wifi_set_ps(0);   /* WIFI_PS_NONE: a server answers at once */
			if (!r)
				r = esp_wifi_start();
			break;
		case OP_CONFIG:
			r = esp_wifi_set_config(0, &sta_config);   /* WIFI_IF_STA */
			break;
		case OP_CONNECT:
			r = esp_wifi_connect_internal();
			break;
		case OP_DISCONNECT:
			r = esp_wifi_disconnect_internal();
			break;
		default:
			r = -1;
			break;
		}
		mote_wifi_api_done(r);
	}
}

/* The API thread, once: 1 when made, 0 when the heap or the thread table
 * is full. */
int32_t esp_wifi_api_spawn(void)
{
	return esp_osi_task_create(api_thread, "mote_api", 3072, NULL, 5, NULL);
}

/* ---- what the archives want of the rest of ESP-IDF (the unresolved list's last names) ------------------ */

/* The driver's, the PHY's and the coexistence scheduler's debug output,
 * printf formats a Mote log table cannot decode: nothing. */
int net80211_printf(const char *fmt, ...)
{
	(void)fmt;
	return 0;
}

int pp_printf(const char *fmt, ...)
{
	(void)fmt;
	return 0;
}

int coexist_printf(const char *fmt, ...)
{
	(void)fmt;
	return 0;
}

int puts(const char *s)
{
	(void)s;
	return 0;
}

void coex_pti_print(void)
{
}

/* ESP-MESH (libmesh.a, not linked): ieee80211_ioctl.o names these for
 * the mesh's ioctls, which a station never makes. Each refuses
 * (ESP_ERR_NOT_SUPPORTED) or does nothing. */
#define MESH_REFUSE(name) \
	int name(void) { return 0x106; }
MESH_REFUSE(ieee80211_vnd_mesh_quick_get)
MESH_REFUSE(ieee80211_vnd_mesh_quick_set)
MESH_REFUSE(ieee80211_vnd_mesh_roots_get)
MESH_REFUSE(ieee80211_vnd_mesh_roots_set)
MESH_REFUSE(mesh_clear_parent_candidate)
MESH_REFUSE(mesh_get_parent_candidate)
MESH_REFUSE(mesh_get_parent_monitor_config)
MESH_REFUSE(mesh_get_rssi_threshold)
MESH_REFUSE(mesh_set_ie_crypto_config)
MESH_REFUSE(mesh_set_parent_candidate)
MESH_REFUSE(mesh_set_parent_monitor_config)
MESH_REFUSE(mesh_set_rssi_threshold)
MESH_REFUSE(ieee80211_init_mesh_assoc_ie)
/* the mesh's time a station's authentication lasts: none */
uint32_t mesh_sta_auth_expire_time(void)
{
	return 0;
}
