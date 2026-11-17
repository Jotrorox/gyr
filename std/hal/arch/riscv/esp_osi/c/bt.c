/* The BLE controller's table of the blob OS layer's C half
 * (docs/blob_osi.md §3): struct osi_funcs_t and its adapters, the
 * controller's interrupt slots and esp_osi_register. A member of
 * libesp_osi.a of its own, so that a program of another blob (the Wi-Fi
 * driver, docs/wifi.md §3) links esp_osi.o's threads and heap without
 * it. The layout of struct osi_funcs_t, OSI_MAGIC and OSI_VERSION are
 * those of ESP-IDF v5.3.1's components/bt/controller/esp32c3/bt.c
 * (Apache-2.0), which the controller of vendor/esp32c3/libbtdm_app.a
 * checks. */

#include <stddef.h>
#include <stdint.h>

#define OSI_VERSION 0x00010009u
#define OSI_MAGIC 0xFADEBEADu
#define INTRS 4                 /* ESP_OSI_INTRS of esp_osi.mt */
#define FOREVER 0xFFFFFFFFu     /* OSI_FUNCS_TIME_BLOCKING */

typedef void (*intr_handler_t)(void *arg);

/* ---- the Mote side (std/hal/arch/riscv/esp_osi/esp_osi.mt) ---------------- */

extern void mote_osi_mask(void);
extern void mote_osi_unmask(void);
extern uint32_t mote_osi_sem_new(uint32_t max, uint32_t init);
extern void mote_osi_sem_free(uint32_t id);
extern int32_t mote_osi_sem_take(uint32_t id, uint32_t ms);
extern int32_t mote_osi_sem_give(uint32_t id);
extern uint32_t mote_osi_queue_new(uint32_t len, uint32_t item);
extern void mote_osi_queue_free(uint32_t id);
extern int32_t mote_osi_intr_alloc(uint32_t source);
extern void mote_osi_intr_enable(uint32_t slot, uint32_t on);
extern int32_t mote_osi_read_mac(uint8_t *mac, size_t len);
extern void mote_osi_srand(uint32_t seed);
extern int32_t mote_osi_rand(void);
extern uint64_t mote_osi_lp_to_hus(uint32_t cycles, uint32_t corr);
extern uint32_t mote_osi_hus_to_lp(uint32_t hus);

/* ---- esp_osi.c --------------------------------------------------------------- */

extern uint32_t esp_osi_isr_depth;
extern void esp_osi_yield(void);
extern int esp_osi_task_create(void *fn, const char *name, uint32_t depth, void *param, uint32_t prio,
			       void *handle);
extern void esp_osi_task_delete(void *handle);
extern int esp_osi_in_isr(void);
extern int esp_osi_queue_xfer(void *q, void *item, uint32_t ms, uint32_t recv);
extern void *esp_osi_malloc(size_t size);
extern void esp_osi_free(void *p);

/* ---- the controller ---------------------------------------------------------- */

extern int btdm_osi_funcs_register(void *osi_funcs);
/* the mask ROM's (vendor/esp32c3/rom/esp32c3.rom.ld), as ESP-IDF's table has it */
extern void ets_delay_us(uint32_t us);

/* the controller's task: on the layer's threads (esp_osi.c) */
static int task_create(void *fn, const char *name, uint32_t depth, void *param, uint32_t prio,
		       void *handle, uint32_t core)
{
	(void)core;
	return esp_osi_task_create(fn, name, depth, param, prio, handle);
}

static int is_in_isr(void)
{
	return esp_osi_in_isr();
}

/* ---- interrupts ---------------------------------------------------------------- */

static struct {
	intr_handler_t fn;
	void *arg;
} intrs[INTRS];

/* From the Mote ISR of an interrupt source the controller allocated. */
void esp_osi_isr(uint32_t slot)
{
	if (slot >= INTRS || !intrs[slot].fn)
		return;
	esp_osi_isr_depth++;
	intrs[slot].fn(intrs[slot].arg);
	esp_osi_isr_depth--;
}

static int interrupt_alloc(int cpu, int source, intr_handler_t fn, void *arg, void **ret)
{
	(void)cpu;
	int32_t slot = mote_osi_intr_alloc((uint32_t)source);
	if (slot < 0 || slot >= INTRS)
		return -1;
	intrs[slot].fn = fn;
	intrs[slot].arg = arg;
	if (ret)
		*ret = (void *)(uintptr_t)(slot + 1);
	return 0;
}

static int interrupt_free(void *h)
{
	uint32_t slot = (uint32_t)(uintptr_t)h - 1;
	if (slot >= INTRS)
		return -1;
	mote_osi_intr_enable(slot, 0);
	intrs[slot].fn = NULL;
	return 0;
}

static int interrupt_enable(void *h)
{
	uint32_t slot = (uint32_t)(uintptr_t)h - 1;
	if (slot >= INTRS)
		return -1;
	mote_osi_intr_enable(slot, 1);
	return 0;
}

static int interrupt_disable(void *h)
{
	uint32_t slot = (uint32_t)(uintptr_t)h - 1;
	if (slot >= INTRS)
		return -1;
	mote_osi_intr_enable(slot, 0);
	return 0;
}

/* ---- semaphores, mutexes, queues ---------------------------------------------------- */

static uint32_t id_of(void *h)
{
	return (uint32_t)(uintptr_t)h;
}

static void *semphr_create(uint32_t max, uint32_t init)
{
	return (void *)(uintptr_t)mote_osi_sem_new(max, init);
}

static void semphr_delete(void *s)
{
	mote_osi_sem_free(id_of(s));
}

static int semphr_take(void *s, uint32_t ms)
{
	return mote_osi_sem_take(id_of(s), ms);
}

static int semphr_give(void *s)
{
	return mote_osi_sem_give(id_of(s));
}

/* hptw: "a higher-priority task was woken"; the executor polls whoever
 * was woken when the ISR returns, so it is never set */
static int semphr_take_isr(void *s, void *hptw)
{
	(void)hptw;
	return mote_osi_sem_take(id_of(s), 0);
}

static int semphr_give_isr(void *s, void *hptw)
{
	(void)hptw;
	return mote_osi_sem_give(id_of(s));
}

static void *mutex_create(void)
{
	return (void *)(uintptr_t)mote_osi_sem_new(1, 1);
}

static int mutex_lock(void *m)
{
	return mote_osi_sem_take(id_of(m), FOREVER);
}

static void *queue_create(uint32_t len, uint32_t item)
{
	return (void *)(uintptr_t)mote_osi_queue_new(len, item);
}

static void queue_delete(void *q)
{
	mote_osi_queue_free(id_of(q));
}

static int queue_send(void *q, void *item, uint32_t ms)
{
	return esp_osi_queue_xfer(q, item, ms, 0);
}

static int queue_recv(void *q, void *item, uint32_t ms)
{
	return esp_osi_queue_xfer(q, item, ms, 1);
}

static int queue_send_isr(void *q, void *item, void *hptw)
{
	(void)hptw;
	return esp_osi_queue_xfer(q, item, 0, 0);
}

static int queue_recv_isr(void *q, void *item, void *hptw)
{
	(void)hptw;
	return esp_osi_queue_xfer(q, item, 0, 1);
}

/* ---- the rest -------------------------------------------------------------------- */

static void intr_disable(void)
{
	mote_osi_mask();
}

static void intr_restore(void)
{
	mote_osi_unmask();
}

static int read_mac(uint8_t mac[6])
{
	return mote_osi_read_mac(mac, 6);
}

static void osi_srand(unsigned seed)
{
	mote_osi_srand(seed);
}

static int osi_rand(void)
{
	return mote_osi_rand();
}

static uint32_t lpcycles_2_hus(uint32_t cycles, uint32_t *corr)
{
	uint64_t r = mote_osi_lp_to_hus(cycles, corr ? *corr : 0);
	if (corr)
		*corr = (uint32_t)(r >> 32);
	return (uint32_t)r;
}

static uint32_t hus_2_lpcycles(uint32_t hus)
{
	return mote_osi_hus_to_lp(hus);
}

/* Modem sleep is off (btdm_controller_enable_sleep is never called with
 * true), and the controller runs alone (no Wi-Fi, so no coexistence
 * scheduler): these entries are the answers ESP-IDF's own give in that
 * configuration. */
static int sleep_check_duration(int32_t *slots)
{
	(void)slots;
	return 0;
}
static void nothing_u32(uint32_t x)
{
	(void)x;
}
static void nothing(void)
{
}
static void nothing_bool(int b)
{
	(void)b;
}
static int coex_register(void *cb)
{
	(void)cb;
	return 0;
}
static void coex_bits(uint32_t type, uint32_t status)
{
	(void)type;
	(void)status;
}
static uint32_t coex_interval(void)
{
	return 0;
}
static uint8_t coex_period(void)
{
	return 1;
}
static void *coex_phase(void)
{
	return NULL;
}
static int coex_wakeup(void)
{
	return 1;
}
static void backup_dma_copy(uint32_t reg, uint32_t mem, uint32_t num, int to_mem)
{
	(void)reg;
	(void)mem;
	(void)num;
	(void)to_mem;
}

struct osi_funcs_t {
	uint32_t magic, version;
	int (*interrupt_alloc)(int, int, intr_handler_t, void *, void **);
	int (*interrupt_free)(void *);
	void (*interrupt_handler_set_rsv)(int, intr_handler_t, void *);
	void (*global_intr_disable)(void);
	void (*global_intr_restore)(void);
	void (*task_yield)(void);
	void (*task_yield_from_isr)(void);
	void *(*semphr_create)(uint32_t, uint32_t);
	void (*semphr_delete)(void *);
	int (*semphr_take_from_isr)(void *, void *);
	int (*semphr_give_from_isr)(void *, void *);
	int (*semphr_take)(void *, uint32_t);
	int (*semphr_give)(void *);
	void *(*mutex_create)(void);
	void (*mutex_delete)(void *);
	int (*mutex_lock)(void *);
	int (*mutex_unlock)(void *);
	void *(*queue_create)(uint32_t, uint32_t);
	void (*queue_delete)(void *);
	int (*queue_send)(void *, void *, uint32_t);
	int (*queue_send_from_isr)(void *, void *, void *);
	int (*queue_recv)(void *, void *, uint32_t);
	int (*queue_recv_from_isr)(void *, void *, void *);
	int (*task_create)(void *, const char *, uint32_t, void *, uint32_t, void *, uint32_t);
	void (*task_delete)(void *);
	int (*is_in_isr)(void);
	int (*cause_sw_intr_to_core)(int, int);
	void *(*malloc)(size_t);
	void *(*malloc_internal)(size_t);
	void (*free)(void *);
	int (*read_efuse_mac)(uint8_t[6]);
	void (*srand)(unsigned);
	int (*rand)(void);
	uint32_t (*lpcycles_2_hus)(uint32_t, uint32_t *);
	uint32_t (*hus_2_lpcycles)(uint32_t);
	int (*sleep_check_duration)(int32_t *);
	void (*sleep_enter_phase1)(uint32_t);
	void (*sleep_enter_phase2)(void);
	void (*sleep_exit_phase1)(void);
	void (*sleep_exit_phase2)(void);
	void (*sleep_exit_phase3)(void);
	void (*coex_wifi_sleep_set)(int);
	int (*coex_core_ble_conn_dyn_prio_get)(int *, int *);
	int (*coex_schm_register_btdm_callback)(void *);
	void (*coex_schm_status_bit_set)(uint32_t, uint32_t);
	void (*coex_schm_status_bit_clear)(uint32_t, uint32_t);
	uint32_t (*coex_schm_interval_get)(void);
	uint8_t (*coex_schm_curr_period_get)(void);
	void *(*coex_schm_curr_phase_get)(void);
	int (*interrupt_enable)(void *);
	int (*interrupt_disable)(void *);
	void (*esp_hw_power_down)(void);
	void (*esp_hw_power_up)(void);
	void (*ets_backup_dma_copy)(uint32_t, uint32_t, uint32_t, int);
	void (*ets_delay_us)(uint32_t);
	void (*btdm_rom_table_ready)(void);
	int (*coex_bt_wakeup_request)(void);
	void (*coex_bt_wakeup_request_end)(void);
};

/* In RAM, not const: the controller keeps the pointer (osi_funcs_p) and
 * ESP-IDF hands it a copy in internal memory. */
struct osi_funcs_t mote_osi_funcs = {
	OSI_MAGIC,
	OSI_VERSION,
	interrupt_alloc,
	interrupt_free,
	NULL,
	intr_disable,
	intr_restore,
	esp_osi_yield,
	nothing,                /* task_yield_from_isr: the executor runs the woken task after the ISR */
	semphr_create,
	semphr_delete,
	semphr_take_isr,
	semphr_give_isr,
	semphr_take,
	semphr_give,
	mutex_create,
	semphr_delete,
	mutex_lock,
	semphr_give,
	queue_create,
	queue_delete,
	queue_send,
	queue_send_isr,
	queue_recv,
	queue_recv_isr,
	task_create,
	esp_osi_task_delete,
	is_in_isr,
	NULL,                   /* cause_sw_intr_to_core: NULL in ESP-IDF's table too */
	esp_osi_malloc,
	esp_osi_malloc,
	esp_osi_free,
	read_mac,
	osi_srand,
	osi_rand,
	lpcycles_2_hus,
	hus_2_lpcycles,
	sleep_check_duration,
	nothing_u32,
	nothing,
	NULL,
	NULL,
	nothing,
	nothing_bool,
	NULL,
	coex_register,
	coex_bits,
	coex_bits,
	coex_interval,
	coex_period,
	coex_phase,
	interrupt_enable,
	interrupt_disable,
	nothing,
	nothing,
	backup_dma_copy,
	ets_delay_us,
	nothing,
	coex_wakeup,
	nothing,
};

/* The table to the controller: 0, or the controller's refusal (a magic or
 * version it does not take). */
int32_t esp_osi_register(void)
{
	return btdm_osi_funcs_register(&mote_osi_funcs);
}
