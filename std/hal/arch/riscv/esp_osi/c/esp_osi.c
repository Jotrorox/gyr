/* The blob OS layer's C half (docs/blob_osi.md §3, §4): what Gyr code
 * cannot write because it is pointers.
 *
 * Espressif's blobs are handed a table of function pointers (the BLE
 * controller struct osi_funcs_t, bt.c; the Wi-Fi driver wifi_osi_funcs_t,
 * hal.arch.riscv.esp_wifi's c/wifi.c) and call everything an operating
 * system gives them through it. Each entry's adapter turns the blob's
 * pointers into numbers (a handle is an object's id, a heap pointer an
 * offset into the [c] blob_heap) and calls a #[c_callback] fn of
 * std/hal/arch/riscv/esp_osi, named gyr_osi_*, which holds every table,
 * count and wait. This member is what both tables share: the threads,
 * the copy into and out of a queue's slot, the heap's pointers, and what
 * libphy.a wants of an OS. It holds no state but the threads' stack
 * pointers.
 *
 * Threads: a blob "task" is a C function that never returns and blocks
 * inside the OS calls it makes. It runs on a stack of its own (from the
 * blob heap); esp_osi_resume, called by the Gyr task that serves the
 * thread, switches onto that stack until the thread blocks (a Gyr
 * callback calls esp_osi_block) or yields, and back. The switch is
 * switch.S.
 *
 * Built by build.sh with clang for rv32imc, ilp32, into libesp_osi.a. */

#include <stddef.h>
#include <stdint.h>

#define THREADS 4               /* ESP_OSI_THREADS of esp_osi.gyr */

/* ---- the Gyr side (std/hal/arch/riscv/esp_osi/esp_osi.gyr) ---------------- */

extern uint32_t gyr_osi_alloc(uint32_t size);
extern void gyr_osi_free(uint32_t off);
extern void gyr_osi_mask(void);
extern void gyr_osi_unmask(void);
extern uint32_t gyr_osi_queue_item(uint32_t id);
extern int32_t gyr_osi_queue_slot(uint32_t id, uint32_t recv, uint32_t ms);
extern void gyr_osi_queue_done(uint32_t id, uint32_t recv);
extern uint32_t gyr_osi_task_new(uint32_t prio);
extern void gyr_osi_task_end(uint32_t id);

/* ---- the link -------------------------------------------------------------- */

/* the [c] blob_heap (docs/link.md §12): its first byte, and its size as
 * the address of an absolute symbol */
extern uint8_t gyr_blob_heap[];
extern uint8_t gyr_blob_heap_size[];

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
static uint32_t sched_sp;       /* the Gyr side's, while a thread runs */
static uint32_t current;        /* the thread running, 0: none */
uint32_t esp_osi_isr_depth;     /* interrupt handlers of the blobs running */

uint32_t esp_osi_thread(void)
{
	return current;
}

/* From a Gyr callback on a blob thread: back to the Gyr task that
 * resumed it, which resumes it again when what it waits for happens. */
void esp_osi_block(void)
{
	uint32_t id = current;
	if (!id)
		return;
	threads[id].state = TH_BLOCKED;
	esp_osi_switch(&threads[id].sp, sched_sp);
}

void esp_osi_yield(void)
{
	uint32_t id = current;
	if (!id || esp_osi_isr_depth)
		return;
	threads[id].state = TH_YIELDED;
	esp_osi_switch(&threads[id].sp, sched_sp);
}

/* The Gyr task of thread id: runs it until it blocks (1), yields (2) or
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
	gyr_osi_task_end(id);
	esp_osi_switch(&threads[id].sp, sched_sp);
	for (;;)
		;
}

int esp_osi_task_create(void *fn, const char *name, uint32_t depth, void *param, uint32_t prio,
			void *handle)
{
	(void)name;
	if (depth < 256)
		depth = 256;
	uint32_t off = gyr_osi_alloc(depth);
	if (!off)
		return 0;
	uint32_t id = gyr_osi_task_new(prio);
	if (id == 0 || id > THREADS) {
		gyr_osi_free(off);
		return 0;
	}
	uint32_t top = ((uint32_t)(uintptr_t)(gyr_blob_heap + off - 1) + depth) & ~15u;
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

void esp_osi_task_delete(void *handle)
{
	uint32_t id = handle ? (uint32_t)(uintptr_t)handle : current;
	if (id == 0 || id > THREADS)
		return;
	threads[id].state = TH_ENDED;
	gyr_osi_task_end(id);
	if (id == current)
		esp_osi_switch(&threads[id].sp, sched_sp);   /* never resumed */
	/* its stack stays in the heap: a deleted thread's frames may still be
	 * on it (deleting the running thread), and the controller deletes its
	 * task only when it is deinitialised */
}

int esp_osi_in_isr(void)
{
	return esp_osi_isr_depth != 0;
}

/* ---- queues: the copy in and out of a slot ---------------------------------------- */

/* gyr_osi_queue_slot gives the slot's offset with interrupts masked (or
 * -1, unmasked); the copy, then gyr_osi_queue_done, which unmasks. */
int esp_osi_queue_xfer(void *q, void *item, uint32_t ms, uint32_t recv)
{
	uint32_t id = (uint32_t)(uintptr_t)q;
	uint32_t n = gyr_osi_queue_item(id);
	int32_t off = gyr_osi_queue_slot(id, recv, ms);
	if (off < 0)
		return 0;
	uint8_t *slot = gyr_blob_heap + off, *p = item;
	for (uint32_t i = 0; i < n; i++) {
		if (recv)
			p[i] = slot[i];
		else
			slot[i] = p[i];
	}
	gyr_osi_queue_done(id, recv);
	return 1;
}

/* ---- memory ----------------------------------------------------------------------- */

void *esp_osi_malloc(size_t size)
{
	uint32_t off = gyr_osi_alloc((uint32_t)size);
	return off ? gyr_blob_heap + off - 1 : NULL;
}

void esp_osi_free(void *p)
{
	if (p)
		gyr_osi_free((uint32_t)((uint8_t *)p - gyr_blob_heap) + 1);
}

uint32_t esp_osi_heap_size(void)
{
	return (uint32_t)(uintptr_t)gyr_blob_heap_size;
}

/* ---- what libphy.a wants of an OS (the unresolved list's last four) --------------- */

void phy_enter_critical(void)
{
	gyr_osi_mask();
}

void phy_exit_critical(void)
{
	gyr_osi_unmask();
}

/* The PHY's debug output: Gyr logs nothing of it (its strings are
 * printf formats of the PHY's, with nothing a Gyr log table could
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
