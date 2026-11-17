/* The blob OS layer's C half (docs/blob_osi.md §3, §4): what Mote code
 * cannot write because it is pointers.
 *
 * Espressif's BLE controller (libbtdm_app.a) is handed a table of
 * function pointers, struct osi_funcs_t, by btdm_osi_funcs_register, and
 * calls everything an operating system gives it through that table. The
 * table and each entry's adapter are here; what an entry does is Mote's:
 * every adapter turns the controller's pointers into numbers (a handle is
 * an object's id, a heap pointer an offset into the [c] blob_heap) and
 * calls a #[c_callback] fn of std/hal/arch/riscv/esp_osi, named
 * mote_osi_*, which holds every table, count and wait. So the Mote side
 * names no pointer it cannot check, and this file holds no state but the
 * threads' stack pointers and the interrupt handlers' addresses, which
 * only C can call.
 *
 * Threads: a blob "task" is a C function that never returns and blocks
 * inside the OS calls it makes. It runs on a stack of its own (from the
 * blob heap); esp_osi_resume, called by the Mote task that serves the
 * thread, switches onto that stack until the thread blocks (a Mote
 * callback calls esp_osi_block) or yields, and back. The switch is
 * switch.S.
 *
 * The layout of struct osi_funcs_t, OSI_MAGIC and OSI_VERSION are those of
 * ESP-IDF v5.3.1's components/bt/controller/esp32c3/bt.c (Apache-2.0),
 * which the controller of vendor/esp32c3/libbtdm_app.a checks. Built by
 * build.sh with clang for rv32imc, ilp32, into libesp_osi.a. */

#include <stddef.h>
#include <stdint.h>

#define OSI_VERSION 0x00010009u
#define OSI_MAGIC 0xFADEBEADu
#define THREADS 4               /* ESP_OSI_THREADS of esp_osi.mt */
#define INTRS 4                 /* ESP_OSI_INTRS of esp_osi.mt */
#define FOREVER 0xFFFFFFFFu     /* OSI_FUNCS_TIME_BLOCKING */

typedef void (*intr_handler_t)(void *arg);

/* ---- the Mote side (std/hal/arch/riscv/esp_osi/esp_osi.mt) ---------------- */

extern uint32_t mote_osi_alloc(uint32_t size);
extern void mote_osi_free(uint32_t off);
extern void mote_osi_mask(void);
extern void mote_osi_unmask(void);
extern uint32_t mote_osi_sem_new(uint32_t max, uint32_t init);
extern void mote_osi_sem_free(uint32_t id);
extern int32_t mote_osi_sem_take(uint32_t id, uint32_t ms);
extern int32_t mote_osi_sem_give(uint32_t id);
extern uint32_t mote_osi_queue_new(uint32_t len, uint32_t item);
extern void mote_osi_queue_free(uint32_t id);
extern uint32_t mote_osi_queue_item(uint32_t id);
extern int32_t mote_osi_queue_slot(uint32_t id, uint32_t recv, uint32_t ms);
extern void mote_osi_queue_done(uint32_t id, uint32_t recv);
extern uint32_t mote_osi_task_new(uint32_t prio);
extern void mote_osi_task_end(uint32_t id);
extern int32_t mote_osi_intr_alloc(uint32_t source);
extern void mote_osi_intr_enable(uint32_t slot, uint32_t on);
extern int32_t mote_osi_read_mac(uint8_t *mac, size_t len);
extern void mote_osi_srand(uint32_t seed);
extern int32_t mote_osi_rand(void);
extern uint64_t mote_osi_lp_to_hus(uint32_t cycles, uint32_t corr);
extern uint32_t mote_osi_hus_to_lp(uint32_t hus);

/* ---- the controller and the link ------------------------------------------- */

extern int btdm_osi_funcs_register(void *osi_funcs);
/* the mask ROM's (vendor/esp32c3/rom/esp32c3.rom.ld), as ESP-IDF's table has it */
extern void ets_delay_us(uint32_t us);
/* the [c] blob_heap (docs/link.md §12): its first byte, and its size as
 * the address of an absolute symbol */
extern uint8_t mote_blob_heap[];
extern uint8_t mote_blob_heap_size[];

void esp_osi_switch(uint32_t *save, uint32_t sp);

/* ---- threads ------------------------------------------------------------------ */

enum { TH_FREE, TH_READY, TH_BLOCKED, TH_YIELDED, TH_ENDED };

static struct thread {
	uint32_t sp;            /* saved by esp_osi_switch while the thread is not running */
	void (*entry)(void *);
	void *arg;
	uint32_t stack;         /* its stack in the blob heap: offset + 1 */
	uint32_t state;
} threads[THREADS + 1];
static uint32_t sched_sp;       /* the Mote side's, while a thread runs */
static uint32_t current;        /* the thread running, 0: none */
static uint32_t in_isr;

uint32_t esp_osi_thread(void)
{
	return current;
}

/* From a Mote callback on a blob thread: back to the Mote task that
 * resumed it, which resumes it again when what it waits for happens. */
void esp_osi_block(void)
{
	uint32_t id = current;
	if (!id)
		return;
	threads[id].state = TH_BLOCKED;
	esp_osi_switch(&threads[id].sp, sched_sp);
}

static void yield(void)
{
	uint32_t id = current;
	if (!id || in_isr)
		return;
	threads[id].state = TH_YIELDED;
	esp_osi_switch(&threads[id].sp, sched_sp);
}

/* The Mote task of thread id: runs it until it blocks (1), yields (2) or
 * ends (0). */
uint32_t esp_osi_resume(uint32_t id)
{
	if (id == 0 || id > THREADS || threads[id].state == TH_FREE || threads[id].state == TH_ENDED)
		return 0;
	threads[id].state = TH_READY;
	current = id;
	esp_osi_switch(&sched_sp, threads[id].sp);
	current = 0;
	switch (threads[id].state) {
	case TH_BLOCKED:
		return 1;
	case TH_YIELDED:
		return 2;
	default:
		return 0;
	}
}

/* A thread's first frame returns here (switch.S loads ra from it). */
static void trampoline(void)
{
	uint32_t id = current;
	threads[id].entry(threads[id].arg);
	threads[id].state = TH_ENDED;
	mote_osi_task_end(id);
	esp_osi_switch(&threads[id].sp, sched_sp);
	for (;;)
		;
}

static int task_create(void *fn, const char *name, uint32_t depth, void *param, uint32_t prio,
		       void *handle, uint32_t core)
{
	(void)name;
	(void)core;
	if (depth < 256)
		depth = 256;
	uint32_t off = mote_osi_alloc(depth);
	if (!off)
		return 0;
	uint32_t id = mote_osi_task_new(prio);
	if (id == 0 || id > THREADS) {
		mote_osi_free(off);
		return 0;
	}
	uint32_t top = ((uint32_t)(uintptr_t)(mote_blob_heap + off - 1) + depth) & ~15u;
	uint32_t *frame = (uint32_t *)(uintptr_t)(top - 64);
	for (int i = 0; i < 16; i++)
		frame[i] = 0;
	frame[0] = (uint32_t)(uintptr_t)trampoline;
	threads[id].sp = top - 64;
	threads[id].entry = (void (*)(void *))fn;
	threads[id].arg = param;
	threads[id].stack = off;
	threads[id].state = TH_READY;
	if (handle)
		*(void **)handle = (void *)(uintptr_t)id;
	return 1;   /* pdPASS */
}

static void task_delete(void *handle)
{
	uint32_t id = handle ? (uint32_t)(uintptr_t)handle : current;
	if (id == 0 || id > THREADS)
		return;
	threads[id].state = TH_ENDED;
	mote_osi_task_end(id);
	if (id == current)
		esp_osi_switch(&threads[id].sp, sched_sp);   /* never resumed */
	/* its stack stays in the heap: a deleted thread's frames may still be
	 * on it (deleting the running thread), and the controller deletes its
	 * task only when it is deinitialised */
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
	in_isr++;
	intrs[slot].fn(intrs[slot].arg);
	in_isr--;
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

static int is_in_isr(void)
{
	return in_isr != 0;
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

/* mote_osi_queue_slot gives the slot's offset with interrupts masked (or
 * -1, unmasked); the copy, then mote_osi_queue_done, which unmasks. */
static int queue_xfer(void *q, void *item, uint32_t ms, uint32_t recv)
{
	uint32_t id = id_of(q);
	uint32_t n = mote_osi_queue_item(id);
	int32_t off = mote_osi_queue_slot(id, recv, ms);
	if (off < 0)
		return 0;
	uint8_t *slot = mote_blob_heap + off, *p = item;
	for (uint32_t i = 0; i < n; i++) {
		if (recv)
			p[i] = slot[i];
		else
			slot[i] = p[i];
	}
	mote_osi_queue_done(id, recv);
	return 1;
}

static int queue_send(void *q, void *item, uint32_t ms)
{
	return queue_xfer(q, item, ms, 0);
}

static int queue_recv(void *q, void *item, uint32_t ms)
{
	return queue_xfer(q, item, ms, 1);
}

static int queue_send_isr(void *q, void *item, void *hptw)
{
	(void)hptw;
	return queue_xfer(q, item, 0, 0);
}

static int queue_recv_isr(void *q, void *item, void *hptw)
{
	(void)hptw;
	return queue_xfer(q, item, 0, 1);
}

/* ---- memory ----------------------------------------------------------------------- */

static void *osi_malloc(size_t size)
{
	uint32_t off = mote_osi_alloc((uint32_t)size);
	return off ? mote_blob_heap + off - 1 : NULL;
}

static void osi_free(void *p)
{
	if (p)
		mote_osi_free((uint32_t)((uint8_t *)p - mote_blob_heap) + 1);
}

uint32_t esp_osi_heap_size(void)
{
	return (uint32_t)(uintptr_t)mote_blob_heap_size;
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
	yield,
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
	task_delete,
	is_in_isr,
	NULL,                   /* cause_sw_intr_to_core: NULL in ESP-IDF's table too */
	osi_malloc,
	osi_malloc,
	osi_free,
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

/* ---- what libphy.a wants of an OS (the unresolved list's last four) --------------- */

void phy_enter_critical(void)
{
	mote_osi_mask();
}

void phy_exit_critical(void)
{
	mote_osi_unmask();
}

/* The PHY's debug output: Mote logs nothing of it (its strings are
 * printf formats of the PHY's, with nothing a Mote log table could
 * decode). */
int phy_printf(const char *fmt, ...)
{
	(void)fmt;
	return 0;
}

/* phy_debug.o formats its dumps with sprintf: the format, its
 * conversions left as they are (only the PHY's debug dumps call it). */
int sprintf(char *out, const char *fmt, ...)
{
	int n = 0;
	while (fmt[n]) {
		out[n] = fmt[n];
		n++;
	}
	out[n] = 0;
	return n;
}
