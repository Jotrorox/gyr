/* Core Wasm binary sections and a round-trippable flat WAT listing.
 * Section and function sizes use canonical LEBs, never padded fixups. */
#include "wasm_impl.h"

#include <inttypes.h>
#include <stdlib.h>

enum form { NONE, BLOCK, INDEX, TABLE, INDIRECT, MEM, ZERO, CONST, COPY, VECTOR, SHUFFLE, LANE };

static const struct {
	const char *name;
	enum form form;
} ops[] = {
#define X(id, code, name, inputs, form) [code] = {name, form},
	WASM_OPS(X)
#undef X
};

static void bytes(struct w_buf *b, const void *p, size_t n)
{
	if (!n)
		return;
	if (b->n + n > b->cap) {
		size_t cap = b->cap ? 2 * b->cap : 64;
		while (cap < b->n + n)
			cap *= 2;
		uint8_t *v = arena_alloc(b->a, cap);
		if (b->n)
			memcpy(v, b->p, b->n);
		b->p = v;
		b->cap = cap;
	}
	memcpy(b->p + b->n, p, n);
	b->n += n;
}

static void byte(struct w_buf *b, uint8_t x)
{
	bytes(b, &x, 1);
}

static void uleb(struct w_buf *b, uint32_t n)
{
	do {
		uint8_t v = n & 127;
		n >>= 7;
		byte(b, n ? v | 128 : v);
	} while (n);
}

static void sleb(struct w_buf *b, int64_t n)
{
	for (;;) {
		uint8_t v = (uint8_t)n & 127;
		if (n >= -64 && n <= 63) {
			byte(b, v);
			break;
		}
		byte(b, v | 128);
		n = n < 0 ? -1 - ((-1 - n) >> 7) : n >> 7;
	}
}

static void name(struct w_buf *b, const char *s)
{
	size_t n = strlen(s);
	uleb(b, (uint32_t)n);
	bytes(b, s, n);
}

static void section(struct w_buf *b, uint8_t id, struct w_buf *s)
{
	byte(b, id);
	uleb(b, (uint32_t)s->n);
	bytes(b, s->p, s->n);
	s->n = 0;
}

static void quoted(FILE *out, const uint8_t *p, size_t n)
{
	fputc('"', out);
	for (size_t i = 0; i < n; i++) {
		if (p[i] < 32 || p[i] >= 127 || p[i] == '"' || p[i] == '\\')
			fprintf(out, "\\%02x", p[i]);
		else
			fputc(p[i], out);
	}
	fputc('"', out);
}

static void string(FILE *out, const char *s)
{
	quoted(out, (const uint8_t *)s, strlen(s));
}

static const char *type_name(uint8_t t)
{
	switch (t) {
	case W_I32: return "i32";
	case W_I64: return "i64";
	case W_F32: return "f32";
	case W_F64: return "f64";
	case W_V128: return "v128";
	default: return "?";
	}
}

void w_emit(struct w_gen *g, unsigned op, uint64_t imm)
{
	struct w_func *f = g->fn;
	if (f->n >= f->cap) {
		uint32_t n = f->cap ? 2 * f->cap : 64;
		struct w_ins *v = arena_alloc(&g->m->tmp, n * sizeof *v);
		if (f->n)
			memcpy(v, f->ins, f->n * sizeof *v);
		f->ins = v;
		f->cap = n;
	}
	/* A module with no addressable frames needs no stack pointer. */
	if ((op == W_GLOBAL_GET || op == W_GLOBAL_SET) && imm >= g->m->nglobals) {
		assert(imm < W_COUNT_GLOBALS);
		g->m->nglobals = (uint32_t)imm + 1;
	}
	f->ins[f->n++] = (struct w_ins){(uint16_t)op, 0, imm};
}

void w_mem(struct w_gen *g, unsigned op, uint32_t offset, uint8_t align)
{
	w_emit(g, op, offset);
	g->fn->ins[g->fn->n - 1].align = align;
}

void w_finish(struct w_gen *g)
{
	struct w_func *f = g->fn;
	w_optimize(g);
	if (f->nlocals > W_MAX_LOCALS)
		error_at(g->sp, "wasm32: function %s needs %u locals (W_MAX_LOCALS = %u)",
			 f->name, f->nlocals, W_MAX_LOCALS);
	/* Only keep the selected code and live locals until imports have
	 * their final indices. The scratch arena is reused by the next fn. */
	struct w_ins *v = arena_alloc(g->m->a, f->n * sizeof *v);
	if (f->n)
		memcpy(v, f->ins, f->n * sizeof *v);
	f->ins = v;
	uint8_t *local = arena_alloc(g->m->a, f->nlocals);
	if (f->nlocals)
		memcpy(local, f->local, f->nlocals);
	f->local = local;
}

static void float_text(FILE *out, uint64_t n, int wide)
{
	unsigned frac = wide ? 52 : 23;
	uint64_t mantissa = n & ((UINT64_C(1) << frac) - 1);
	uint64_t mask = wide ? 2047 : 255;
	if (((n >> frac) & mask) == mask) {
		if ((n >> (wide ? 63 : 31)) & 1)
			fputc('-', out);
		if (mantissa)
			fprintf(out, "nan:0x%" PRIx64, mantissa);
		else
			fputs("inf", out);
	} else {
		double v;
		if (wide) {
			memcpy(&v, &n, sizeof v);
		} else {
			uint32_t bits = (uint32_t)n;
			float fv;
			memcpy(&fv, &bits, sizeof fv);
			v = (double)fv;
		}
		/* Normalize %a across libc implementations (MSVC pads trailing zeros). */
		char buf[64];
		snprintf(buf, sizeof buf, "%a", v);
		char *dot = strchr(buf, '.');
		char *p = dot ? strchr(dot, 'p') : NULL;
		if (!p && dot)
			p = strchr(dot, 'P');
		if (dot && p) {
			char *end = p;
			while (end > dot + 1 && end[-1] == '0')
				end--;
			if (end == dot + 1 && end[-1] == '.')
				end = dot;
			if (end != p)
				memmove(end, p, strlen(p) + 1);
		}
		fputs(buf, out);
	}
}

static void instruction(struct w_module *m, struct w_buf *b, const struct w_ins *ins)
{
	FILE *out = m->listing;
	unsigned op = ins->op;
	uint32_t n = (uint32_t)ins->imm;
	if (op >= 0x100) {
		byte(b, op >= 0x200 ? 0xfd : 0xfc);
		uleb(b, op & 255);
	} else {
		byte(b, (uint8_t)op);
	}
	assert(op < W_DEAD && ops[op].name);
	if (out)
		fprintf(out, "%s", ops[op].name);
	switch (ops[op].form) {
	case BLOCK:
		byte(b, (uint8_t)n);
		if (out && n != W_VOID)
			fprintf(out, " (result %s)", type_name((uint8_t)n));
		break;
	case INDEX:
		if (op == W_CALL)
			n = m->funcs[n].index;
		uleb(b, n);
		if (out)
			fprintf(out, " %u", n);
		break;
	case INDIRECT:
		uleb(b, n);
		byte(b, 0);
		if (out)
			fprintf(out, " (type %u)", n);
		break;
	case TABLE: {
		const struct w_table *table = (const struct w_table *)(uintptr_t)ins->imm;
		uleb(b, table->n);
		for (uint32_t i = 0; i <= table->n; i++) {
			uleb(b, table->target[i]);
			if (out)
				fprintf(out, " %u", table->target[i]);
		}
		break;
	}
	case MEM:
		uleb(b, ins->align);
		uleb(b, n);
		if (out) {
			if (n)
				fprintf(out, " offset=%u", n);
			fprintf(out, " align=%u", 1u << ins->align);
		}
		break;
	case CONST:
		if (op == W_I32_CONST || op == W_I64_CONST) {
			int64_t v = op == W_I32_CONST ? (int32_t)n : (int64_t)ins->imm;
			sleb(b, v);
			if (out)
				fprintf(out, " %" PRId64, v);
		} else {
			for (unsigned i = 0; i < (op == W_F32_CONST ? 4u : 8u); i++)
				byte(b, (uint8_t)(ins->imm >> (8 * i)));
			if (out) {
				fputc(' ', out);
				float_text(out, ins->imm, op == W_F64_CONST);
			}
		}
		break;
	case VECTOR:
	case SHUFFLE: {
		const uint8_t *p = (const uint8_t *)(uintptr_t)ins->imm;
		bytes(b, p, 16);
		if (out) {
			if (op == W_V128_CONST)
				fputs(" i8x16", out);
			for (unsigned i = 0; i < 16; i++)
				fprintf(out, " %u", p[i]);
		}
		break;
	}
	case LANE:
		byte(b, (uint8_t)n);
		if (out)
			fprintf(out, " %u", n);
		break;
	case COPY:
		byte(b, 0);
		byte(b, 0);
		break;
	case ZERO: byte(b, 0); break;
	case NONE: break;
	}
	if (out)
		fputc('\n', out);
}

/* The memory type has the same encoding in the import and memory
 * sections. Keep it separate from the function index space. */
static void memory_type(const struct w_module *m, struct w_buf *s)
{
	uint32_t min = m->img->wasm_pages, max = m->img->wasm_max_pages;
	byte(s, max != 0);
	uleb(s, min);
	if (max)
		uleb(s, max);
	if (m->listing) {
		FILE *out = m->listing;
		fputs(m->import_memory ? "  (import \"env\" \"memory\" (memory " : "  (memory ", out);
		fprintf(out, "%u", min);
		if (max)
			fprintf(out, " %u", max);
		fputs(m->import_memory ? "))\n" : ")\n", out);
	}
}

static void types(struct w_module *m, struct w_buf *b, struct w_buf *s)
{
	FILE *out = m->listing;
	uleb(s, m->ntypes);
	for (uint32_t i = 0; i < m->ntypes; i++) {
		const struct w_sig *sig = &m->types[i];
		byte(s, 0x60);
		uleb(s, sig->np);
		bytes(s, sig->p, sig->np);
		uleb(s, sig->nr);
		bytes(s, sig->r, sig->nr);
		if (out) {
			fprintf(out, "  (type (;%u;) (func", i);
			for (uint32_t j = 0; j < sig->np; j++)
				fprintf(out, " (param %s)", type_name(sig->p[j]));
			for (uint32_t j = 0; j < sig->nr; j++)
				fprintf(out, " (result %s)", type_name(sig->r[j]));
			fputs("))\n", out);
		}
	}
	section(b, 1, s);
	uint32_t imports = m->nimports + m->import_memory;
	if (imports) {
		uleb(s, imports);
		m->img->imports = arena_alloc(m->a, imports * sizeof *m->img->imports);
		for (uint32_t i = 0; i < m->nfuncs; i++) {
			struct w_func *f = &m->funcs[i];
			if (!f->module)
				continue;
			f->index = m->img->nimports++;
			size_t len = strlen(f->name) + strlen(f->module) + 2;
			char *nm = arena_alloc(m->a, len);
			snprintf(nm, len, "%s.%s", f->module, f->name);
			m->img->imports[f->index] = nm;
			name(s, f->module);
			name(s, f->name);
			byte(s, 0);
			uleb(s, f->type);
			if (out) {
				fputs("  (import ", out);
				string(out, f->module);
				fputc(' ', out);
				string(out, f->name);
				fprintf(out, " (func (;%u;) (type %u)))\n", f->index, f->type);
			}
		}
		if (m->import_memory) {
			m->img->imports[m->img->nimports++] = "env.memory";
			name(s, "env");
			name(s, "memory");
			byte(s, 2);
			memory_type(m, s);
		}
		section(b, 2, s);
	}
	uint32_t n = m->nimports;
	uleb(s, m->nfuncs - n);
	for (uint32_t i = 0; i < m->nfuncs; i++) {
		struct w_func *f = &m->funcs[i];
		if (!f->module) {
			f->index = n++;
			uleb(s, f->type);
		}
	}
	section(b, 3, s);
}

static void export_name(struct w_buf *s, FILE *out, const char *nm, uint8_t kind, uint32_t index)
{
	static const char *const names[] = {"func", "table", "memory", "global"};
	name(s, nm);
	byte(s, kind);
	uleb(s, index);
	if (out) {
		fputs("  (export ", out);
		string(out, nm);
		fprintf(out, " (%s %u))\n", names[kind], index);
	}
}

static void init(struct w_buf *s, uint32_t value)
{
	byte(s, W_I32_CONST);
	sleb(s, (int32_t)value);
	byte(s, W_END);
}

static void resources(struct w_module *m, struct w_buf *b, struct w_buf *s)
{
	FILE *out = m->listing;
	if (m->ntable) {
		uleb(s, 1);
		byte(s, 0x70);   /* funcref */
		byte(s, 0);
		uleb(s, m->ntable + 1);
		section(b, 4, s);
		if (out)
			fprintf(out, "  (table %u funcref)\n", m->ntable + 1);
	}
	if (!m->import_memory) {
		uleb(s, 1);
		memory_type(m, s);
		section(b, 5, s);
	}
	uleb(s, m->nglobals);
	for (uint32_t i = 0; i < m->nglobals; i++) {
		byte(s, W_I32);
		byte(s, i != W_HEAP);
		init(s, m->globals[i]);
		if (out)
			fprintf(out, "  (global %s (i32.const %u))\n", i == W_HEAP ? "i32" : "(mut i32)", m->globals[i]);
	}
	section(b, 6, s);
	uint32_t exports = 2 + (m->ntable != 0);
	for (uint32_t i = 0; i < m->nfuncs; i++)
		exports += m->funcs[i].export_as != NULL;
	uleb(s, exports);
	export_name(s, out, "memory", 2, 0);
	export_name(s, out, "__heap_base", 3, W_HEAP);
	if (m->ntable)
		export_name(s, out, "__indirect_function_table", 1, 0);
	for (uint32_t i = 0; i < m->nfuncs; i++)
		if (m->funcs[i].export_as)
			export_name(s, out, m->funcs[i].export_as, 0, m->funcs[i].index);
	section(b, 7, s);
	if (m->nrepeat) {
		uint32_t index = m->funcs[m->init_fn].index;
		uleb(s, index);
		section(b, 8, s);
		if (out)
			fprintf(out, "  (start %u)\n", index);
	}
	if (m->ntable) {
		uint32_t *ids = arena_alloc(&m->tmp, (m->ntable + 1) * sizeof *ids);
		for (uint32_t i = 0; i < m->nfuncs; i++)
			ids[m->funcs[i].table] = m->funcs[i].index;
		uleb(s, 1);
		byte(s, 0);
		init(s, 1);   /* zero is a null function pointer */
		uleb(s, m->ntable);
		if (out)
			fputs("  (elem (i32.const 1) func", out);
		for (uint32_t i = 1; i <= m->ntable; i++) {
			uleb(s, ids[i]);
			if (out)
				fprintf(out, " %u", ids[i]);
		}
		if (out)
			fputs(")\n", out);
		section(b, 9, s);
	}
}

static void code(struct w_module *m, struct w_buf *b, struct w_buf *s)
{
	FILE *out = m->listing;
	struct a64_image *img = m->img;
	img->funcs = arena_alloc(m->a, m->nfuncs * sizeof *img->funcs);
	uleb(s, m->nfuncs - m->nimports);
	struct w_buf body = {.a = &m->tmp};
	for (uint32_t i = 0; i < m->nfuncs; i++) {
		const struct w_func *f = &m->funcs[i];
		if (f->module)
			continue;
		body.n = 0;
		uint32_t np = m->types[f->type].np, runs = 0;
		for (uint32_t j = np; j < f->nlocals; j++)
			runs += j == np || f->local[j] != f->local[j - 1];
		uleb(&body, runs);
		if (out)
			fprintf(out, "  (func (;%u;) (type %u) ;; %s\n", f->index, f->type, f->name);
		for (uint32_t j = np; j < f->nlocals;) {
			uint32_t start = j++;
			while (j < f->nlocals && f->local[j] == f->local[start])
				j++;
			uleb(&body, j - start);
			byte(&body, f->local[start]);
			if (out) {
				fputs("    (local", out);
				for (uint32_t k = start; k < j; k++)
					fprintf(out, " %s", type_name(f->local[k]));
				fputs(")\n", out);
			}
		}
		int depth = 2;
		for (uint32_t j = 0; j < f->n; j++) {
			const struct w_ins *v = &f->ins[j];
			if (v->op == W_END || v->op == W_ELSE)
				depth--;
			if (out)
				fprintf(out, "%*s", depth > 32 ? 64 : depth * 2, "");
			instruction(m, &body, v);
			if (v->op == W_IF || v->op == W_ELSE || v->op == W_BLOCK || v->op == W_LOOP)
				depth++;
		}
		assert(depth == 2);
		byte(&body, W_END);
		if (out)
			fputs("  )\n", out);
		if (body.n > W_MAX_BODY) {
			error_plain("wasm32: function %s exceeds W_MAX_BODY = %u bytes", f->name, W_MAX_BODY);
			return;
		}
		uleb(s, (uint32_t)body.n);
		struct host_func_rec *rec = &img->funcs[img->nfuncs++];
		rec->name = f->name;
		rec->size = (uint32_t)body.n;
		rec->instrs = f->n + 1;   /* include the function's end opcode */
		rec->stack_frame = f->frame;
		rec->depth = f->unknown ? UINT64_MAX : f->depth;
		rec->is_export = f->export_as != NULL;
		rec->ir_fn = f->ir;
		bytes(s, body.p, body.n);
	}
	img->text_size = s->n;
	section(b, 10, s);
}

static int data_order(const void *pa, const void *pb)
{
	const struct w_data *a = pa, *b = pb;
	return (a->addr > b->addr) - (a->addr < b->addr);
}

/* An active segment at any of our addresses has at least six bytes
 * of framing. Cover a small gap with zeros, leaving room for growth
 * in the length LEB. Keep the individual statics in the size report. */
static uint32_t segment_end(const struct w_module *m, uint32_t i)
{
	i++;
	while (m->optimize && i < m->ndata) {
		const struct w_data *prev = &m->data[i - 1];
		assert(m->data[i].addr >= prev->addr + prev->size);
		if (m->data[i].addr - (prev->addr + prev->size) > 4)
			break;
		i++;
	}
	return i;
}

static void data_segments(struct w_module *m, struct w_buf *b, struct w_buf *s)
{
	if (!m->ndata)
		return;
	if (m->optimize)
		qsort(m->data, m->ndata, sizeof *m->data, data_order);
	uint32_t count = 0;
	for (uint32_t i = 0; i < m->ndata; i = segment_end(m, i))
		count++;
	FILE *out = m->listing;
	uleb(s, count);
	for (uint32_t i = 0; i < m->ndata;) {
		uint32_t end = segment_end(m, i);
		const struct w_data *d = &m->data[i];
		const struct w_data *last = &m->data[end - 1];
		uint32_t size = last->addr + last->size - d->addr;
		m->img->wasm_data += size;
		byte(s, 0);
		init(s, d->addr);
		uleb(s, size);
		uint32_t pos = d->addr;
		for (; i < end; i++) {
			const struct w_data *part = &m->data[i];
			static const uint8_t zeros[4] = {0};
			bytes(s, zeros, part->addr - pos);
			bytes(s, part->bytes, part->size);
			pos = part->addr + part->size;
		}
		if (out) {
			fprintf(out, "  (data (i32.const %u) ", d->addr);
			quoted(out, s->p + s->n - size, size);
			fputs(")\n", out);
		}
	}
	section(b, 11, s);
}

static void debug_names(struct w_module *m, struct w_buf *b, struct w_buf *s)
{
	struct w_buf names = {.a = &m->tmp};
	name(s, "name");
	uleb(&names, m->nfuncs);
	for (int imports = 1; imports >= 0; imports--)
		for (uint32_t i = 0; i < m->nfuncs; i++) {
			const struct w_func *f = &m->funcs[i];
			if ((f->module != NULL) == imports) {
				uleb(&names, f->index);
				name(&names, f->name);
			}
		}
	section(s, 1, &names);
	/* Local names are keyed by both the function and local index.
	 * Grouping and deleting locals has already fixed their numbering. */
	uint32_t nf = 0;
	for (uint32_t i = 0; i < m->nfuncs; i++)
		nf += m->funcs[i].local_name != NULL;
	if (nf) {
		uleb(&names, nf);
		for (uint32_t i = 0; i < m->nfuncs; i++) {
			const struct w_func *f = &m->funcs[i];
			if (!f->local_name)
				continue;
			uleb(&names, f->index);
			uint32_t count = 0;
			for (uint32_t k = 0; k < f->nlocals; k++)
				count += f->local_name[k] != NULL;
			uleb(&names, count);
			for (uint32_t k = 0; k < f->nlocals; k++)
				if (f->local_name[k]) {
					uleb(&names, k);
					name(&names, f->local_name[k]);
				}
		}
		section(s, 2, &names);
	}
	static const char *const globals[W_COUNT_GLOBALS] = {
		[W_HEAP] = "__heap_base", [W_SP] = "__stack_pointer",
		[W_TEST] = "__test_case", [W_VERDICT] = "__test_verdict"
	};
	uleb(&names, m->nglobals);
	for (uint32_t k = 0; k < m->nglobals; k++) {
		uleb(&names, k);
		name(&names, globals[k]);
	}
	section(s, 7, &names);
	section(b, 0, s);
}

void w_output(struct w_module *m)
{
	struct w_buf b = {.a = m->a}, s = {.a = &m->tmp};
	bytes(&b, "\0asm\1\0\0\0", 8);
	if (m->listing)
		fputs("(module\n", m->listing);
	types(m, &b, &s);
	resources(m, &b, &s);
	code(m, &b, &s);
	data_segments(m, &b, &s);
	if (m->debug)
		debug_names(m, &b, &s);
	if (m->listing)
		fputs(")\n", m->listing);
	m->img->bytes = b.p;
	m->img->size = b.n;
}
