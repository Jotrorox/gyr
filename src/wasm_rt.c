/* WASI Preview 1 command startup and the host driver's diagnostics.
 * The optional memory initializer is independent of command startup.
 * All helper code, data and imports are emitted only on demand. */
#include "wasm_impl.h"

static struct w_gen helper(struct w_module *m, uint32_t id)
{
	struct w_gen g = {.m = m, .fn = &m->funcs[id]};
	struct w_sig *sig = &m->types[g.fn->type];
	for (uint32_t i = 0; i < sig->np; i++)
		w_local(&g, sig->p[i]);
	return g;
}

static void finish(struct w_gen *g)
{
	w_finish(g);
	arena_reset(&g->m->tmp);
}

static uint32_t reserve(struct w_module *m, uint32_t n)
{
	return w_alloc(m, n, 8, (span){0});
}

static uint32_t literal(struct w_module *m, const char *s, uint32_t extra)
{
	uint32_t n = (uint32_t)strlen(s);
	uint32_t addr = reserve(m, n + extra);
	uint8_t *copy = arena_alloc(m->a, n);
	memcpy(copy, s, n);
	w_data(m, addr, copy, n);
	return addr;
}

static uint32_t iovec(struct w_module *m, uint32_t addr, uint32_t len)
{
	uint32_t vec = reserve(m, 8);
	uint8_t *bytes = arena_alloc(m->a, 8);
	w_put32(bytes, addr);
	w_put32(bytes + 4, len);
	w_data(m, vec, bytes, 8);
	return vec;
}

/* The address of a single, private iovec is on the stack. */
static void write_vec(struct w_gen *g)
{
	struct w_module *m = g->m;
	if (m->write_fn == IR_NONE)
		m->write_fn = w_function(m, "__gyr_write", NULL, &(struct w_sig){.np = 1, .p = {W_I32}});
	w_call(g, m->write_fn);
}

static void write_stderr(struct w_gen *g, uint32_t addr, uint32_t len)
{
	w_i32(g, iovec(g->m, addr, len));
	write_vec(g);
}

/* Preview 1 fd_write can write just the first vector or only part of
 * it. Send one vector per call and advance over any short writes. */
static void emit_write(struct w_module *m)
{
	struct w_gen g = helper(m, m->write_fn);
	uint32_t count = reserve(m, 4), n = w_local(&g, W_I32);
	w_emit(&g, W_LOOP, W_VOID);
	w_i32(&g, 2);
	w_get(&g, 0);
	w_i32(&g, 1);
	w_i32(&g, count);
	w_call(&g, w_import(m, "fd_write", "iiii", W_I32));
	w_emit(&g, W_BR_IF, 1);   /* error: leave the helper */
	w_i32(&g, count);
	w_mem(&g, W_I32_LOAD, 0, 2);
	w_tee(&g, n);
	w_op(&g, W_I32_EQZ);
	w_emit(&g, W_BR_IF, 1);
	w_get(&g, n);
	w_get(&g, 0);
	w_mem(&g, W_I32_LOAD, 4, 2);
	w_op(&g, W_I32_GE_U);
	w_emit(&g, W_BR_IF, 1);
	for (unsigned off = 0; off <= 4; off += 4) {
		w_get(&g, 0);
		w_get(&g, 0);
		w_mem(&g, W_I32_LOAD, off, 2);
		w_get(&g, n);
		w_op(&g, off ? W_I32_SUB : W_I32_ADD);
		w_mem(&g, W_I32_STORE, off, 2);
	}
	w_emit(&g, W_BR, 0);
	w_end(&g);
	finish(&g);
}

static void newline(struct w_gen *g, uint32_t addr)
{
	w_i32(g, addr);
	w_i32(g, '\n');
	w_mem(g, W_I32_STORE8, 0, 0);
}

/* A fixed number of lower-case hex digits of the i64 on top, right
 * to left. The driver accepts the same protocol from all host backends. */
static void hex(struct w_gen *g, uint32_t addr, uint32_t n)
{
	uint32_t val = w_local(g, W_I64), pos = w_local(g, W_I32);
	w_set(g, val);
	w_i32(g, addr + n);
	w_set(g, pos);
	w_emit(g, W_LOOP, W_VOID);
	w_get(g, pos);
	w_i32(g, 1);
	w_op(g, W_I32_SUB);
	w_tee(g, pos);
	w_get(g, val);
	w_op(g, W_I32_WRAP_I64);
	w_i32(g, 15);
	w_op(g, W_I32_AND);
	w_mem(g, W_I32_LOAD8_U, g->m->digits, 0);
	w_mem(g, W_I32_STORE8, 0, 0);
	w_get(g, val);
	w_const(g, W_I64, 4);
	w_op(g, W_I64_SHR_U);
	w_set(g, val);
	w_get(g, pos);
	w_i32(g, addr);
	w_op(g, W_I32_NE);
	w_emit(g, W_BR_IF, 0);
	w_end(g);
}

/* WebAssembly has no cycle counter. A relative monotonic clock
 * subscription implements Duration.spin without a busy loop. */
void w_spin(struct w_gen *g, struct ir_opnd duration)
{
	struct w_module *m = g->m;
	if (!m->clock_sub) {
		/* subscription_clock (48 bytes), event (32), and event count */
		m->clock_sub = reserve(m, 48 + 32 + 4);
		static const uint8_t one = 1;
		w_data(m, m->clock_sub + 16, &one, 1);   /* CLOCKID_MONOTONIC */
		w_data(m, m->clock_sub + 32, &one, 1);   /* precision in ns */
	}
	w_i32(g, m->clock_sub);
	w_value(g, duration, t_uint_bits(64));
	w_mem(g, W_I64_STORE, 24, 3);
	w_i32(g, m->clock_sub);
	w_i32(g, m->clock_sub + 48);
	w_i32(g, 1);
	w_i32(g, m->clock_sub + 80);
	w_call(g, w_import(m, "poll_oneoff", "iiii", W_I32));
	w_check(g, IRT_UNREACHABLE);
}

static void proc_exit(struct w_gen *g)
{
	w_call(g, w_import(g->m, "proc_exit", "i", W_VOID));
	w_op(g, W_UNREACHABLE);
}

void w_exit(struct w_gen *g)
{
	struct w_module *m = g->m;
	if (!m->running) {
		proc_exit(g);
		return;
	}
	if (m->exit_fn == IR_NONE)
		m->exit_fn = w_function(m, "__gyr_exit", NULL, &(struct w_sig){.np = 1, .p = {W_I32}});
	w_call(g, m->exit_fn);
	w_op(g, W_UNREACHABLE);
}

/* A standalone command uses proc_exit directly. For gyr run/test, keep
 * all eight bits even on runners accepting only 0 through 125. */
static void emit_exit(struct w_module *m)
{
	struct w_gen g = helper(m, m->exit_fn);
	/* Async executors and explicit host.exit calls can terminate the
	 * program without ever returning to _start. */
	if (m->statics_fn != IR_NONE)
		w_call(&g, m->statics_fn);
	static const char status[] = WASM_STATUS_TAG "00\n";
	uint32_t addr = literal(m, status, 0);
	if (!m->digits)
		m->digits = literal(m, "0123456789abcdef", 0);
	w_get(&g, 0);
	w_i32(&g, 255);
	w_op(&g, W_I32_AND);
	w_tee(&g, 0);
	w_i32(&g, WASM_STATUS_FALLBACK);
	w_op(&g, W_I32_GT_U);
	w_if(&g);
	w_get(&g, 0);
	w_op(&g, W_I64_EXTEND_I32_U);
	hex(&g, addr + sizeof WASM_STATUS_TAG - 1, 2);
	write_stderr(&g, addr, sizeof status - 1);
	w_i32(&g, WASM_STATUS_FALLBACK);
	w_set(&g, 0);
	w_end(&g);
	w_get(&g, 0);
	proc_exit(&g);
	finish(&g);
}

static uint32_t trap_site(struct w_gen *g, int reason)
{
	struct w_module *m = g->m;
	struct a64_image *img = m->img;
	if (img->ntraps == m->captraps) {
		uint32_t n = m->captraps ? m->captraps * 2 : 32;
		struct host_trap_rec *v = arena_alloc(m->a, n * sizeof *v);
		if (img->ntraps)
			memcpy(v, img->traps, img->ntraps * sizeof *v);
		img->traps = v;
		m->captraps = n;
	}
	uint32_t id = img->ntraps + 1;
	img->traps[img->ntraps++] = (struct host_trap_rec){id, (uint8_t)reason, g->sp};
	return id;
}

void w_trap(struct w_gen *g, int reason)
{
	struct w_module *m = g->m;
	int hook = m->hook != IR_NONE && reason != IRT_STACK && m->funcs[m->hook].ir != g->f;
	uint32_t site = m->command || hook ? trap_site(g, reason) : 0;
	if (hook) {
		/* hal.power.Trap is a by-value record. Its low twelve bits
		 * identify the failing check. A nonzero word also guards
		 * against a second failure in a function the hook calls. */
		static const uint8_t codes[IRT__COUNT] = {1, 2, 3, 4, 5, 6, 7, 5, 7, 4};
		_Static_assert(IRT__COUNT == 10, "a code for every trap reason");
		if (!m->trap_record)
			m->trap_record = reserve(m, 2);
		w_i32(g, m->trap_record);
		w_mem(g, W_I32_LOAD16_U, 0, 1);
		w_op(g, W_I32_EQZ);
		w_if(g);
		w_i32(g, m->trap_record);
		w_i32(g, ((uint32_t)codes[reason] << 12) | (site & 4095));
		w_mem(g, W_I32_STORE16, 0, 1);
		w_i32(g, m->trap_record);
		w_call(g, m->hook);
		w_i32(g, m->trap_record);
		w_i32(g, 0);
		w_mem(g, W_I32_STORE16, 0, 1);
		w_end(g);
	}
	if (m->command) {
		if (m->trap_fn == IR_NONE) {
			struct w_sig sig = {.np = 3, .p = {W_I32, W_I32, W_I32}};
			m->trap_fn = w_function(m, "__gyr_trap", NULL, &sig);
			m->site = reserve(m, 9);
		}
		assert(reason >= 0 && reason < IRT__COUNT);
		if (!m->reasons[reason]) {
			char msg[96];
			const char *tag = m->running ? WASM_RECORD : "";
			uint32_t n = (uint32_t)snprintf(msg, sizeof msg, "%sgyr: trap: %s at text+0x",
						      tag, ir_trap_name(reason));
			m->reasons[reason] = iovec(m, literal(m, msg, 0), n);
		}
		w_i32(g, m->reasons[reason]);
		w_i32(g, site);
		w_i32(g, m->running ? 128u + (uint32_t)reason : 1);
		w_call(g, m->trap_fn);
	}
	w_op(g, W_UNREACHABLE);
}

void w_check(struct w_gen *g, int reason)
{
	w_if(g);
	w_trap(g, reason);
	w_end(g);
}

static void emit_trap(struct w_module *m)
{
	struct w_gen g = helper(m, m->trap_fn);
	w_get(&g, 1);
	w_op(&g, W_I64_EXTEND_I32_U);
	hex(&g, m->site, 8);
	newline(&g, m->site + 8);
	w_get(&g, 0);
	write_vec(&g);
	write_stderr(&g, m->site, 9);
	if (m->flags & HOST_OPT_TEST) {
		static const char prefix[] = "gyr: test trap ";
		uint32_t n = sizeof prefix - 1;
		uint32_t addr = literal(m, prefix, 3);
		w_emit(&g, W_GLOBAL_GET, W_VERDICT);
		w_op(&g, W_I64_EXTEND_I32_U);
		hex(&g, addr + n, 2);
		w_i32(&g, addr + n + 2);
		w_i32(&g, ' ');
		w_mem(&g, W_I32_STORE8, 0, 0);
		write_stderr(&g, addr, n + 3);
		write_stderr(&g, m->site, 9);
	}
	w_get(&g, 2);
	w_exit(&g);
	finish(&g);
}

static void emit_statics(struct w_module *m)
{
	static const char prefix[] = WASM_STATICS_TAG;
	uint32_t n = (uint32_t)m->img->data_size;
	if (n > (1u << 19) - 1024) {
		error_plain("wasm32: --statics exceeds the driver's RUN_STATICS_MAX = 1048576 bytes");
		return;
	}
	m->statics_fn = w_function(m, "__gyr_statics", NULL, &(struct w_sig){0});
	struct w_gen g = helper(m, m->statics_fn);
	uint32_t addr = literal(m, prefix, n * 2 + 1), base = addr + sizeof prefix - 1;
	if (n) {
		uint32_t i = w_local(&g, W_I32);
		w_emit(&g, W_LOOP, W_VOID);
		for (unsigned j = 0; j < 2; j++) {
			w_get(&g, i);
			w_i32(&g, 1);
			w_op(&g, W_I32_SHL);
			w_get(&g, i);
			w_mem(&g, W_I32_LOAD8_U, (uint32_t)m->img->data_vaddr, 0);
			w_i32(&g, j ? 15 : 4);
			w_op(&g, j ? W_I32_AND : W_I32_SHR_U);
			w_mem(&g, W_I32_LOAD8_U, m->digits, 0);
			w_mem(&g, W_I32_STORE8, base + j, 0);
		}
		w_get(&g, i);
		w_i32(&g, 1);
		w_op(&g, W_I32_ADD);
		w_tee(&g, i);
		w_i32(&g, n);
		w_op(&g, W_I32_LT_U);
		w_emit(&g, W_BR_IF, 0);
		w_end(&g);
	}
	newline(&g, base + n * 2);
	write_stderr(&g, addr, (uint32_t)sizeof prefix + n * 2);
	finish(&g);
}

/* Arguments and environment use the ordinary host.ARGS layout. Reserve
 * the pointer vector, its trailing null and the byte strings in one
 * zero-initialized range. Validate the complete size before args_get. */
#define W_ARGS_MAX (1024u * 1024u)

static void startup_failure(struct w_gen *g)
{
	w_if(g);
	w_i32(g, 1);
	proc_exit(g);
	w_end(g);
}

static uint32_t arguments(struct w_gen *g, int env, uint32_t count, uint32_t cap)
{
	struct w_module *m = g->m;
	uint32_t nbytes = reserve(m, 4), addr = reserve(m, cap);
	w_i32(g, count);
	w_i32(g, nbytes);
	w_call(g, w_import(m, env ? "environ_sizes_get" : "args_sizes_get", "ii", W_I32));
	startup_failure(g);

	w_i32(g, count);
	w_mem(g, W_I32_LOAD, 0, 2);
	w_op(g, W_I64_EXTEND_I32_U);
	w_const(g, W_I64, 2);
	w_op(g, W_I64_SHL);
	w_i32(g, nbytes);
	w_mem(g, W_I32_LOAD, 0, 2);
	w_op(g, W_I64_EXTEND_I32_U);
	w_op(g, W_I64_ADD);
	w_const(g, W_I64, cap - 4);
	w_op(g, W_I64_GT_U);
	startup_failure(g);

	/* Some hosts reject an empty vector in environ_get. Its only
	 * entry is already the null terminator. */
	w_i32(g, count);
	w_mem(g, W_I32_LOAD, 0, 2);
	w_if(g);
	w_i32(g, addr);
	w_i32(g, count);
	w_mem(g, W_I32_LOAD, 0, 2);
	w_i32(g, 2);
	w_op(g, W_I32_SHL);
	w_i32(g, addr + 4);
	w_op(g, W_I32_ADD);
	w_call(g, w_import(m, env ? "environ_get" : "args_get", "ii", W_I32));
	startup_failure(g);
	w_end(g);
	if (m->args) {
		w_i32(g, m->args);
		w_i32(g, addr);
		w_mem(g, W_I32_STORE, env ? 8 : 4, 2);
	}
	return addr;
}

static void selector(struct w_gen *g, uint32_t count, uint32_t argv)
{
	uint32_t p = w_local(g, W_I32), c = w_local(g, W_I32);
	w_i32(g, count);
	w_mem(g, W_I32_LOAD, 0, 2);
	w_i32(g, 1);
	w_op(g, W_I32_GT_U);
	w_if(g);
	w_i32(g, argv);
	w_mem(g, W_I32_LOAD, 4, 2);
	w_set(g, p);
	w_emit(g, W_BLOCK, W_VOID);
	w_emit(g, W_LOOP, W_VOID);
	w_get(g, p);
	w_mem(g, W_I32_LOAD8_U, 0, 0);
	w_i32(g, '0');
	w_op(g, W_I32_SUB);
	w_tee(g, c);
	w_i32(g, 9);
	w_op(g, W_I32_GT_U);
	w_emit(g, W_BR_IF, 1);
	w_emit(g, W_GLOBAL_GET, W_TEST);
	w_i32(g, 10);
	w_op(g, W_I32_MUL);
	w_get(g, c);
	w_op(g, W_I32_ADD);
	w_emit(g, W_GLOBAL_SET, W_TEST);
	w_get(g, p);
	w_i32(g, 1);
	w_op(g, W_I32_ADD);
	w_set(g, p);
	w_emit(g, W_BR, 0);
	w_end(g);
	w_end(g);
	w_end(g);
}

static void timestamp(struct w_gen *g)
{
	uint32_t addr = reserve(g->m, 8);
	w_i32(g, 1);   /* CLOCKID_MONOTONIC */
	w_const(g, W_I64, 1);
	w_i32(g, addr);
	w_call(g, w_import(g->m, "clock_time_get", "ili", W_I32));
	startup_failure(g);
	w_i32(g, addr);
	w_mem(g, W_I64_LOAD, 0, 3);
}

static void benchmark(struct w_gen *g, uint32_t before)
{
	static const char prefix[] = WASM_RECORD "gyr: bench ";
	static const char msg[] = WASM_RECORD "gyr: bench 0000000000000000 000000003b9aca00\n";
	uint32_t addr = literal(g->m, msg, 0);
	timestamp(g);
	w_get(g, before);
	w_op(g, W_I64_SUB);
	hex(g, addr + sizeof prefix - 1, 16);
	write_stderr(g, addr, sizeof msg - 1);
}

static void emit_start(struct w_module *m, int test, int bench)
{
	uint32_t start = w_function(m, "_start", NULL, &(struct w_sig){0});
	struct w_gen g = helper(m, start);
	g.fn->export_as = "_start";
	if (m->args || test) {
		uint32_t count = m->args ? m->args : reserve(m, 4);
		uint32_t argv = arguments(&g, 0, count, m->args ? W_ARGS_MAX : 4096);
		if (test)
			selector(&g, count, argv);
		if (m->args)
			arguments(&g, 1, reserve(m, 4), W_ARGS_MAX);
	}
	uint32_t before = 0;
	if (bench) {
		before = w_local(&g, W_I64);
		timestamp(&g);
		w_set(&g, before);
	}
	w_call(&g, m->entry);
	uint8_t ty = w_type(m->funcs[m->entry].ir->ret);
	int status = !test && (ty == W_I32 || ty == W_I64);
	if (status && ty == W_I64)
		w_op(&g, W_I32_WRAP_I64);
	if (!status && ty != W_VOID)
		w_op(&g, W_DROP);
	if (bench)
		benchmark(&g, before);
	if (m->statics_fn != IR_NONE && !status && !test)
		w_call(&g, m->statics_fn);
	if (test)
		w_emit(&g, W_GLOBAL_GET, W_VERDICT);
	if (status || test)
		w_exit(&g);
	finish(&g);
}

void w_runtime(struct w_module *m)
{
	int test = (m->flags & HOST_OPT_TEST) != 0;
	int bench = (m->flags & HOST_OPT_BENCH) != 0;
	if (m->trap_fn != IR_NONE || bench || (m->flags & HOST_OPT_STATICS))
		m->digits = literal(m, "0123456789abcdef", 0);
	if (m->flags & HOST_OPT_STATICS)
		emit_statics(m);
	if (m->trap_fn != IR_NONE)
		emit_trap(m);
	if (m->command && m->entry != IR_NONE && !m->ir->p->lib)
		emit_start(m, test, bench);
	if (m->exit_fn != IR_NONE)
		emit_exit(m);
	if (m->write_fn != IR_NONE)
		emit_write(m);
}
