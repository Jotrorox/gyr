/* The blob OS layer's C half on the RV32 simulator (docs/blob_osi.md §8):
 * libesp_osi.a linked by mote link behind this harness, which stands in
 * for both of its neighbours: the Mote side (the mote_osi_* callbacks,
 * here in C over tiny tables) and the controller (btdm_osi_funcs_register,
 * which checks the table's magic and version as libbtdm_app.a does, then
 * drives the table as the controller would). It checks a thread's stack
 * switch both ways, a semaphore and a queue between a thread and the
 * scheduler side, malloc and free in the [c] blob_heap, the interrupt
 * slots and is_in_isr, and the PHY's sprintf. Built once by build.sh. */

#include <stddef.h>
#include <stdint.h>

extern uint32_t esp_osi_thread(void);
extern void esp_osi_block(void);
extern uint32_t esp_osi_resume(uint32_t id);
extern void esp_osi_isr(uint32_t slot);
extern int32_t esp_osi_register(void);
extern uint32_t esp_osi_heap_size(void);
extern int sprintf(char *out, const char *fmt, ...);
extern uint8_t mote_blob_heap[];

uint32_t trace;                 /* a hex digit per step, in order */
static void step(uint32_t d)
{
	trace = trace << 4 | d;
}

/* ---- the controller's side ---------------------------------------------------- */

struct osi {   /* the first entries of struct osi_funcs_t (esp_osi.c) */
	uint32_t magic, version;
	int (*interrupt_alloc)(int, int, void (*)(void *), void *, void **);
	int (*interrupt_free)(void *);
	void *rsv;
	void (*intr_disable)(void);
	void (*intr_restore)(void);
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
	void *cause_sw_intr;
	void *(*malloc)(size_t);
	void *(*malloc_internal)(size_t);
	void (*free)(void *);
};

static struct osi *T;

int btdm_osi_funcs_register(void *funcs)
{
	struct osi *t = funcs;
	if (t->magic != 0xFADEBEADu || t->version != 0x00010009u)
		return -1;
	T = t;
	return 0;
}

void ets_delay_us(uint32_t us)
{
	(void)us;
}

/* ---- the Mote side, in C -------------------------------------------------------- */

static uint32_t heap_top = 0;          /* a bump allocator: offsets plus one */
static uint32_t sems[4], sem_max[4], nsems;
static uint32_t q_off, q_item, q_len, q_head, q_count;
static uint32_t mask_depth, srcs[4];

uint32_t mote_osi_alloc(uint32_t size)
{
	uint32_t off = (heap_top + 7) & ~7u;
	if (off + size > esp_osi_heap_size())
		return 0;
	heap_top = off + size;
	return off + 1;
}
void mote_osi_free(uint32_t off)
{
	(void)off;
}
void mote_osi_mask(void)
{
	mask_depth++;
}
void mote_osi_unmask(void)
{
	mask_depth--;
}
uint32_t mote_osi_sem_new(uint32_t max, uint32_t init)
{
	sems[nsems] = init;
	sem_max[nsems] = max;
	return ++nsems;
}
void mote_osi_sem_free(uint32_t id)
{
	(void)id;
}
int32_t mote_osi_sem_take(uint32_t id, uint32_t ms)
{
	while (sems[id - 1] == 0) {
		if (ms == 0 || !esp_osi_thread())
			return 0;
		esp_osi_block();
	}
	sems[id - 1]--;
	return 1;
}
int32_t mote_osi_sem_give(uint32_t id)
{
	if (sems[id - 1] == sem_max[id - 1])
		return 0;
	sems[id - 1]++;
	return 1;
}
uint32_t mote_osi_queue_new(uint32_t len, uint32_t item)
{
	q_off = mote_osi_alloc(len * item) - 1;
	q_item = item;
	q_len = len;
	return 1;
}
void mote_osi_queue_free(uint32_t id)
{
	(void)id;
}
uint32_t mote_osi_queue_item(uint32_t id)
{
	(void)id;
	return q_item;
}
int32_t mote_osi_queue_slot(uint32_t id, uint32_t recv, uint32_t ms)
{
	(void)id;
	(void)ms;
	if (recv ? q_count == 0 : q_count == q_len)
		return -1;
	mote_osi_mask();
	return (int32_t)(q_off + (recv ? q_head : (q_head + q_count) % q_len) * q_item);
}
void mote_osi_queue_done(uint32_t id, uint32_t recv)
{
	(void)id;
	if (recv) {
		q_head = (q_head + 1) % q_len;
		q_count--;
	} else {
		q_count++;
	}
	mote_osi_unmask();
}
static uint32_t threads;
uint32_t mote_osi_task_new(uint32_t prio)
{
	(void)prio;
	return ++threads;
}
static uint32_t ended;
void mote_osi_task_end(uint32_t id)
{
	ended = id;
}
int32_t mote_osi_intr_alloc(uint32_t source)
{
	for (int32_t k = 0; k < 4; k++)
		if (!srcs[k]) {
			srcs[k] = source + 1;
			return k;
		}
	return -1;
}
void mote_osi_intr_enable(uint32_t slot, uint32_t on)
{
	(void)slot;
	(void)on;
}
int32_t mote_osi_read_mac(uint8_t *mac, size_t len)
{
	for (size_t i = 0; i < len; i++)
		mac[i] = (uint8_t)i;
	return 0;
}
void mote_osi_srand(uint32_t seed)
{
	(void)seed;
}
int32_t mote_osi_rand(void)
{
	return 4;
}
uint64_t mote_osi_lp_to_hus(uint32_t cycles, uint32_t corr)
{
	return (uint64_t)corr << 32 | cycles * 2;
}
uint32_t mote_osi_hus_to_lp(uint32_t hus)
{
	return hus / 2;
}

/* ---- the scenario ------------------------------------------------------------------ */

static void *sem, *queue;
static uint32_t in_thread_id, isr_seen;

/* A blob task: blocks on the semaphore, then sends a word and returns. */
static void task_a(void *arg)
{
	step(1);
	in_thread_id = esp_osi_thread();
	T->semphr_take(sem, 0xFFFFFFFFu);
	step(3);
	uint32_t w = (uint32_t)(uintptr_t)arg;
	T->queue_send(queue, &w, 0);
	T->task_yield();
	step(5);
}

static void handler(void *arg)
{
	isr_seen = (uint32_t)(uintptr_t)arg + (uint32_t)T->is_in_isr();
}

int harness_main(void)
{
	if (esp_osi_register() != 0)
		return 1;
	sem = T->semphr_create(1, 0);
	queue = T->queue_create(2, 4);
	void *h = 0;
	if (!sem || !queue || T->task_create(task_a, "a", 1024, (void *)0x12345678, 5, &h, 0) != 1 ||
	    (uint32_t)(uintptr_t)h != 1)
		return 2;
	if (esp_osi_thread() != 0)
		return 3;
	if (esp_osi_resume(1) != 1)             /* blocked on the semaphore */
		return 4;
	step(2);
	if (in_thread_id != 1 || esp_osi_thread() != 0)
		return 5;
	if (esp_osi_resume(1) != 1)             /* still nothing given: blocks again */
		return 6;
	if (T->semphr_give(sem) != 1 || T->semphr_give(sem) != 0)
		return 7;
	if (esp_osi_resume(1) != 2)             /* took it, sent, yielded */
		return 8;
	step(4);
	uint32_t got = 0;
	if (T->queue_recv(queue, &got, 0) != 1 || got != 0x12345678u || T->queue_recv(queue, &got, 0) != 0)
		return 9;
	if (esp_osi_resume(1) != 0 || ended != 1 || esp_osi_resume(1) != 0)   /* returned */
		return 10;
	uint8_t *p = T->malloc(10), *q = T->malloc(3);
	if (!p || !q || p < mote_blob_heap || q != p + 16 || ((uintptr_t)p & 7))
		return 11;
	T->free(p);
	if (T->malloc(1u << 20) != 0)
		return 12;
	void *ih = 0;
	if (T->interrupt_alloc(0, 8, handler, (void *)40, &ih) != 0 || (uint32_t)(uintptr_t)ih != 1)
		return 13;
	esp_osi_isr(0);
	if (isr_seen != 41 || T->is_in_isr())
		return 14;
	T->intr_disable();
	T->intr_disable();
	T->intr_restore();
	if (mask_depth != 1)
		return 15;
	T->intr_restore();
	char buf[8];
	if (sprintf(buf, "ab%d", 7) != 4 || buf[2] != '%' || buf[4] != 0)
		return 16;
	if (mask_depth != 0)
		return 17;
	step(6);
	return 0;
}
