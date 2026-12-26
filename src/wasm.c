/* WebAssembly module planning. Functions and statics have stable indices
 * while selecting code. The writer numbers imports before definitions and
 * writes addresses into the binary only after the layout is complete. */
#include "wasm_impl.h"
#include "comptime.h"
#include "opt_speed.h"
#include "thumb.h"

#include <inttypes.h>

uint32_t w_align(uint32_t n, uint32_t a)
{
	return a > 1 ? (n + a - 1) / a * a : n;
}

int w_pair(const struct type *t)
{
	return t && ((t->kind == TY_REF && !t->b && t->a->kind == TY_ARRAY && t->a->sub == ARR_FROZEN) ||
		     (t->kind == TY_OPAQUE && t->name && !strcmp(t->name, "Str")));
}

int w_signed(const struct type *t)
{
	if (t && t->kind == TY_BITS)
		t = t->a;
	return t && t->kind == TY_INT && (t->flags & INT_SIGNED);
}

uint32_t w_size(struct type *t)
{
	return t && type_layout(t) == 0 ? t->size : 0;
}

uint8_t w_type(struct type *t)
{
	if (!t || t->kind == TY_UNIT || t->kind == TY_NEVER)
		return W_VOID;
	if (t->kind == TY_FLOAT)
		return t->bits == 64 ? W_F64 : W_F32;
	if (t->kind == TY_SIMD)
		return W_V128;
	return w_pair(t) || w_size(t) <= 4 ? W_I32 : W_I64;
}

static struct w_sig signature(struct ir_func *f)
{
	struct w_sig sig = {0};
	for (uint32_t k = 0; k < f->nparams; k++) {
		struct type *t = f->regs[k].ty;
		assert(sig.np + 1 <= W_MAX_PARAMS);
		sig.p[sig.np++] = w_type(t);
		if (w_pair(t)) {
			assert(sig.np < W_MAX_PARAMS);
			sig.p[sig.np++] = W_I32;
		}
	}
	if (!f->sret && w_type(f->ret) != W_VOID) {
		sig.r[sig.nr++] = w_type(f->ret);
		if (w_pair(f->ret))
			sig.r[sig.nr++] = W_I32;
	}
	return sig;
}

uint32_t w_function(struct w_module *m, const char *name, const char *module, const struct w_sig *sig)
{
	uint32_t type = 0;
	while (type < m->ntypes && memcmp(&m->types[type], sig, sizeof *sig))
		type++;
	if (module) {
		/* Two modules may bind the same host function. Leave differently
		 * typed imports distinct, as permitted by the core Wasm ABI. */
		for (uint32_t i = 0; i < m->nfuncs; i++) {
			struct w_func *f = &m->funcs[i];
			if (f->type == type && f->module && !strcmp(module, f->module) && !strcmp(name, f->name))
				return i;
		}
	}
	if (m->nfuncs >= m->maxfuncs) {
		error_plain("wasm32: more than W_MAX_RUNTIME = %u runtime functions", W_MAX_RUNTIME);
		return 0;
	}
	if (type == m->ntypes)
		m->types[m->ntypes++] = *sig;
	uint32_t id = m->nfuncs++;
	struct w_func *f = &m->funcs[id];
	f->name = name;
	f->module = module;
	f->type = type;
	if (module)
		m->nimports++;
	return id;
}

uint32_t w_import(struct w_module *m, const char *name, const char *args, uint8_t result)
{
	struct w_sig sig = {0};
	for (; *args; args++) {
		assert(sig.np < W_MAX_PARAMS);
		sig.p[sig.np++] = *args == 'l' ? W_I64 : W_I32;
	}
	if (result != W_VOID)
		sig.r[sig.nr++] = result;
	return w_function(m, name, W_WASI, &sig);
}

uint32_t w_local(struct w_gen *g, uint8_t type)
{
	struct w_func *fn = g->fn;
	if (fn->nlocals == fn->caplocals) {
		uint32_t n = fn->caplocals ? 2 * fn->caplocals : 16;
		uint8_t *local = arena_alloc(&g->m->tmp, n);
		if (fn->nlocals)
			memcpy(local, fn->local, fn->nlocals);
		fn->local = local;
		fn->caplocals = n;
	}
	fn->local[fn->nlocals] = type;
	return fn->nlocals++;
}

uint32_t w_alloc(struct w_module *m, uint32_t size, uint32_t align, span sp)
{
	assert(!m->fixed);   /* fixed frame addresses already follow m->end */
	uint32_t addr = w_align(m->end, align);
	if (addr > W_MAX_MEMORY || size > W_MAX_MEMORY - addr) {
		error_at(sp, "wasm32: linear memory exceeds W_MAX_MEMORY = %u bytes", W_MAX_MEMORY);
		return 0;
	}
	m->end = addr + size;
	return addr;
}

void w_put32(uint8_t *p, uint32_t n)
{
	for (unsigned i = 0; i < 4; i++)
		p[i] = (uint8_t)(n >> (8 * i));
}

static void data_piece(struct w_module *m, uint32_t addr, const uint8_t *init, uint32_t size)
{
	if (m->ndata >= m->capdata) {
		uint32_t cap = m->capdata ? 2 * m->capdata : 16;
		struct w_data *v = arena_alloc(m->a, cap * sizeof *v);
		if (m->ndata)
			memcpy(v, m->data, m->ndata * sizeof *v);
		m->data = v;
		m->capdata = cap;
	}
	m->data[m->ndata++] = (struct w_data){addr, size, init};
}

/* Instantiation zeroes the memory. An entirely zero-initialized array
 * costs no bytes. Inside an initializer, a run of 16 zeros costs more
 * than another active segment, even with a five-byte address and length.
 * Limit the number of optional splits on very large sparse inputs. */
#define W_SPLIT_LIMIT 4096u
void w_data(struct w_module *m, uint32_t addr, const uint8_t *init, uint32_t size)
{
	while (size && !init[size - 1])
		size--;
	while (size && !*init) {
		init++;
		addr++;
		size--;
	}
	if (!size)
		return;
	uint32_t start = 0;
	if (m->optimize && size >= 18) {
		for (uint32_t i = 1; i < size && m->ndata < W_SPLIT_LIMIT;) {
			if (init[i]) {
				i++;
				continue;
			}
			uint32_t zero = i;
			while (!init[i])   /* the last byte is nonzero */
				i++;
			if (i - zero >= 16) {
				data_piece(m, addr + start, init + start, zero - start);
				start = i;
			}
		}
	}
	data_piece(m, addr + start, init + start, size - start);
}

/* Materialize large repeated initializers at instantiation. Compare
 * the laid-out bytes, including padding and patched references: two
 * values that happen to look alike in the source can refer to distinct
 * addresses. Never pay for a start function to expand a sparse array
 * that would have used just a few bytes of active segments. */
static uint32_t repeated_stride(const struct type *t, const uint8_t *init, uint32_t n)
{
	if (n < 128)
		return 0;
	if (!memcmp(init, init + 1, n - 1))
		return 1;
	if (!t || t->kind != TY_ARRAY || t->sub != ARR_FIXED || t->len <= 1 || n % t->len)
		return 0;
	uint32_t stride = n / t->len;
	if (memcmp(init, init + stride, n - stride))
		return 0;
	uint32_t nonzero = 0;
	for (uint32_t j = 0; j < stride && nonzero < 128; j++)
		nonzero += init[j] != 0;
	return nonzero * (t->len - 1) >= 128 ? stride : 0;
}

static void static_data(struct w_module *m, const struct ir_static *s, uint32_t addr,
			const uint8_t *init, uint32_t n)
{
	uint32_t stride = m->optimize && m->nrepeat < W_SPLIT_LIMIT ? repeated_stride(s->ty, init, n) : 0;
	if (!stride) {
		w_data(m, addr, init, n);
		return;
	}
	if (stride > 1)
		w_data(m, addr, init, stride);
	else if (!init[0])
		return;
	if (!m->repeat)
		m->repeat = arena_alloc(m->a, m->ir->nstatics * sizeof *m->repeat);
	m->repeat[m->nrepeat++] = (struct w_repeat){addr, stride, n / stride, init[0]};
}

static void statics(struct w_module *m)
{
	struct ir_program *ir = m->ir;
	struct a64_image *img = m->img;
	m->addr = arena_alloc(m->a, (ir->nstatic_ids + 1) * sizeof *m->addr);
	img->statics = arena_alloc(m->a, ir->nstatics * sizeof *img->statics);
	m->end = 1024;   /* leave zero a null reference, including for an empty slice */
	for (int ram = 0; ram <= 1; ram++) {
		uint32_t first = m->end;
		for (uint32_t i = 0; i < ir->nstatics; i++) {
			struct ir_static *s = ir->statics[i];
			if (s == ir->ds_region || (s->space == IRS_RAM) != ram)
				continue;
			uint32_t n = s->blob ? s->blob_len : w_size(s->ty);
			uint32_t a = s->ty && s->ty->align > s->align ? s->ty->align : s->align;
			uint32_t addr = w_alloc(m, n ? n : 1, a, s->sp);
			m->addr[s->id] = addr;
			if (!strcmp(s->name, "hal.host.ARGS"))
				m->args = addr;
			uint8_t sect = !ram ? HOST_SECT_RODATA : s->init ? HOST_SECT_DATA : HOST_SECT_BSS;
			img->statics[img->nstatics++] = (struct host_static_rec){s->name, addr, n, sect};
		}
		if (ram) {
			img->data_vaddr = first;
			img->data_size = m->end - first;
		} else {
			img->rodata_vaddr = first;
			img->rodata_size = m->end - first;
		}
	}
	/* Keep the growable arrays' arena out of --statics. It is
	 * scratch space and can be much larger than the user statics. */
	if (ir->ds_region) {
		struct ir_static *ds = ir->ds_region;
		img->ds_region = w_size(ds->ty);
		m->addr[ds->id] = w_alloc(m, (uint32_t)img->ds_region, 16, ds->sp);
	}
	for (uint32_t i = 0; i < ir->nstatics && !diag_error_count(); i++) {
		struct ir_static *s = ir->statics[i];
		uint32_t addr = m->addr[s->id];
		if (s->blob) {
			static_data(m, s, addr, s->blob, s->blob_len);
			continue;
		}
		if (!s->init || !w_size(s->ty))
			continue;
		uint32_t n = s->ty->size;
		uint8_t *init = arena_alloc(m->a, n);
		struct lay_relocs rs = {m->a, init, NULL, 0, 0};
		if (thumb_lay_relocs(s->init, s->ty, init, &rs)) {
			error_at(s->sp, "wasm32: cannot lay out the initial value of static %s", s->name);
			continue;
		}
		for (uint32_t k = 0; k < rs.n; k++) {
			struct lay_reloc *r = &rs.r[k];
			struct ir_static *st = ir_ref_static(s, r->target);
			if (!st || !m->addr[st->id] || r->ptr != 4 || n < 4 || r->off > n - 4)
				error_at(s->sp, "wasm32: cannot resolve a reference in static %s", s->name);
			else
				w_put32(init + r->off, m->addr[st->id]);
		}
		static_data(m, s, addr, init, n);
	}
}

static void declare_functions(struct w_module *m)
{
	struct ir_program *ir = m->ir;
	int exports = 0;
	m->maxfuncs = ir->nfuncs + W_MAX_RUNTIME;
	m->funcs = arena_alloc(m->a, m->maxfuncs * sizeof *m->funcs);
	m->types = arena_alloc(m->a, m->maxfuncs * sizeof *m->types);
	for (uint32_t i = 0; i < ir->nfuncs; i++) {
		struct ir_func *f = ir->funcs[i];
		struct w_sig sig = signature(f);
		const char *module = (f->flags & IRF_EXTERN) ? (f->c_lib ? f->c_lib : "env") : NULL;
		f->mark = w_function(m, module ? ir_csym(f) : f->name, module, &sig);
		struct w_func *fn = &m->funcs[f->mark];
		fn->ir = f;
		if (module) {
			/* Imports shared by multiple declarations can synchronously
			 * re-enter unless all of them promise to be leaves. */
			fn->unknown |= strcmp(module, W_WASI) && !(f->flags & IRF_CLEAF);
			continue;
		}
		if (f->flags & IRF_TRAP)
			m->hook = f->mark;
		if (!ir->p->lib && ((f->flags & IRF_START) || ((f->flags & IRF_MAIN) && m->entry == IR_NONE)))
			m->entry = f->mark;
		if (f->flags & (IRF_EXPORT | IRF_CCALLBACK))
			fn->export_as = ir_csym(f);
		exports |= (f->flags & IRF_EXPORT) != 0;
	}
	if (m->entry == IR_NONE && (m->running || !exports)) {
		error_plain("wasm32: no fn main to run (a library must export a pub extern \"C\" function)");
		return;
	}
	/* A WASI library has no command to exit. Its checks are regular
	 * Wasm traps and should not pull in proc_exit and fd_write. */
	if (m->entry == IR_NONE)
		m->command = 0;
	if (m->entry != IR_NONE) {
		struct w_func *e = &m->funcs[m->entry];
		/* A bare export is called by its embedder and can use the full
		 * ABI. Only the WASI command wrapper has no arguments to pass. */
		if (m->command && (e->ir->nparams || e->ir->sret || w_pair(e->ir->ret) ||
				   w_type(e->ir->ret) == W_V128))
			error_at(e->ir->sp, "wasm32: main takes no arguments and returns a scalar or nothing");
		e->export_as = "main";
	}
	for (uint32_t i = 0; i < m->nfuncs; i++) {
		const char *name = m->funcs[i].export_as;
		if (!name)
			continue;
		for (uint32_t j = 0; j < i; j++)
			if (m->funcs[j].export_as && !strcmp(m->funcs[j].export_as, name))
				error_at(m->funcs[i].ir->sp, "wasm32: duplicate WebAssembly export '%s'", name);
		if (!strcmp(name, "memory") || !strcmp(name, "__heap_base") ||
		    !strcmp(name, "__indirect_function_table") || !strcmp(name, "_start"))
			error_at(m->funcs[i].ir->sp, "wasm32: '%s' is a reserved WebAssembly export", name);
	}
}

static void memory_limits(struct w_module *m, const struct wasm_options *opts)
{
	uint32_t need = (m->globals[W_HEAP] + W_PAGE - 1) / W_PAGE;
	uint32_t initial = opts->initial_pages ? opts->initial_pages : need;
	if (initial < need)
		error_plain("wasm32: --initial-pages %u is too small, the program needs at least %u pages",
			    initial, need);
	if (opts->max_pages && opts->max_pages < initial)
		error_plain("wasm32: --max-pages %u is below the initial memory of %u pages",
			    opts->max_pages, initial);
	m->img->wasm_pages = initial;
	m->img->wasm_max_pages = opts->max_pages;
	if (opts->import_memory)
		for (uint32_t i = 0; i < m->nfuncs; i++) {
			const struct w_func *f = &m->funcs[i];
			if (f->module && !strcmp(f->module, "env") && !strcmp(f->name, "memory"))
				error_at(f->ir->sp, "wasm32: function import env.memory conflicts with --import-memory");
		}
}

struct a64_image *wasm_build(struct ir_program *ir, const struct wasm_options *opts)
{
	ir_select_variants(ir);
	if (ir->p->opt == 2)
		opt_speed_run(ir);
	else if (!(opts->flags & HOST_OPT_DEBUG) && ir->p->opt != 3)
		opt_size_run(ir);
	struct w_module mod = {0}, *m = &mod;
	m->ir = ir;
	m->a = &ir->a;
	m->img = arena_alloc(m->a, sizeof *m->img);
	m->img->host = ir->p->host_mf;
	m->img->is_lib = ir->p->lib;
	m->listing = opts->listing;
	m->flags = opts->flags;
	m->running = opts->running;
	m->command = opts->running || m->img->host->os == HOST_OS_WASI;
	m->debug = (opts->flags & HOST_OPT_DEBUG) != 0;
	m->import_memory = opts->import_memory;
	m->optimize = ir->p->opt != 3;
	m->entry = m->hook = IR_NONE;
	m->statics_fn = m->trap_fn = IR_NONE;
	m->write_fn = m->exit_fn = IR_NONE;
	m->nglobals = W_HEAP + 1;   /* exported even if unused by the program */
	declare_functions(m);
	if (diag_error_count())
		return NULL;
	statics(m);
	if (!diag_error_count())
		w_plan_stack(m);
	uint32_t defined = m->nfuncs;
	for (uint32_t i = 0; i < defined && !diag_error_count(); i++) {
		struct w_func *fn = &m->funcs[i];
		if (fn->module)
			continue;
		struct w_gen g = {.m = m, .fn = fn, .f = fn->ir, .sp = fn->ir->sp};
		w_compile(&g);
		if (!diag_error_count())
			w_finish(&g);
		arena_reset(&m->tmp);
	}
	if (!diag_error_count() && m->nrepeat)
		w_init_statics(m);
	if (!diag_error_count())
		w_runtime(m);
	if (!diag_error_count()) {
		/* Runtime scratch storage precedes the frame stack. A closed
		 * module with fixed frames needs none of that storage. */
		m->globals[W_SP] = w_align(m->end, 16);
		uint64_t end = m->globals[W_SP] + m->img->stack_size;
		if (end > W_MAX_MEMORY)
			error_plain("wasm32: statics and stack exceed W_MAX_MEMORY = %u bytes", W_MAX_MEMORY);
		else {
			m->globals[W_HEAP] = (uint32_t)end;
			memory_limits(m, opts);
			if (!diag_error_count())
				w_output(m);
			if (opts->stack && !diag_error_count())
				w_print_stack(m, opts->stack);
		}
	}
	arena_free(&m->tmp);
	return diag_error_count() ? NULL : m->img;
}

void wasm_print_size(const struct a64_image *img, FILE *out)
{
	fprintf(out, "WebAssembly functions (bytes, frame):\n");
	for (uint32_t i = 0; i < img->nfuncs; i++) {
		const struct host_func_rec *f = &img->funcs[i];
		fprintf(out, "  %7u %7u  %s%s\n", f->size, f->stack_frame, f->name,
			f->is_export ? " (export)" : "");
	}
	for (uint32_t i = 0; i < img->nimports; i++)
		fprintf(out, "  import %s\n", img->imports[i]);
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct host_static_rec *s = &img->statics[i];
		fprintf(out, "  %7u  @%s at 0x%08" PRIx64 "\n", s->size, s->name, s->vaddr);
	}
	if (img->ds_region)
		fprintf(out, "data stacks %" PRIu64 " bytes\n", img->ds_region);
	fprintf(out, "code %zu bytes, initial data %u bytes, stack %" PRIu64 " bytes, memory %u page%s\n",
		img->text_size, img->wasm_data, img->stack_size, img->wasm_pages, img->wasm_pages == 1 ? "" : "s");
	if (img->wasm_max_pages)
		fprintf(out, "maximum memory %u pages\n", img->wasm_max_pages);
}
