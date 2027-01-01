/* Host manifests and `gyr host list` (Phase 4, docs/host.md). */

#include "host.h"
#include "comptime.h"
#include "deps.h"
#include "diag.h"
#include "driver.h"
#include "types_impl.h"

#include <ctype.h>
#include <dirent.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* ---- name normalization -------------------------------------------------- */

const char *host_wasm_name(const char *name)
{
	if (!name)
		return NULL;
	if (!strcmp(name, "wasm") || !strcmp(name, "wasm32") || !strcmp(name, "wasm32-unknown-unknown"))
		return "wasm32";
	if (!strcmp(name, "wasm32-wasi") || !strcmp(name, "wasm32_wasi") || !strcmp(name, "wasm32-wasip1") ||
	    !strcmp(name, "wasi") || !strcmp(name, "wasi-wasm32"))
		return "wasm32-wasi";
	return NULL;
}

const char *host_ios_name(const char *name)
{
	char mod[32];
	if (host_normalize_name(name, mod, sizeof mod))
		return NULL;
	if (!strcmp(mod, "ios_aarch64"))
		return "ios-aarch64";
	if (!strcmp(mod, "ios_sim_aarch64"))
		return "ios-sim-aarch64";
	return NULL;
}

const char *host_android_name(const char *name)
{
	if (name && (!strcmp(name, "android-x86_64") || !strcmp(name, "android_x86_64")))
		return "android-x86_64";
	return name && (!strcmp(name, "android") || !strcmp(name, "android-aarch64") ||
			!strcmp(name, "android_aarch64")) ? "android-aarch64" : NULL;
}

const char *host_mobile_name(const char *name)
{
	const char *android = host_android_name(name);
	return android ? android : host_ios_name(name);
}

const char *host_darwin_name(const char *name)
{
	if (name && (!strcmp(name, "macos-aarch64") || !strcmp(name, "macos_aarch64")))
		return "macos-aarch64";
	return host_ios_name(name);
}

int host_normalize_name(const char *cli_name, char *mod_buf, size_t cap)
{
	if (!cli_name || !*cli_name || !mod_buf || cap < 2)
		return -1;
	const char *android = host_android_name(cli_name);
	if (android)
		cli_name = android;
	const char *wasm = host_wasm_name(cli_name);
	if (wasm)
		cli_name = wasm;
	size_t n = strlen(cli_name);
	if (n >= cap)
		return -1;
	for (size_t i = 0; i < n; i++) {
		unsigned char ch = (unsigned char)cli_name[i];
		if (ch == '-')
			mod_buf[i] = '_';
		else if (isalnum(ch) || ch == '_')
			mod_buf[i] = (char)ch;
		else
			return -1;
	}
	mod_buf[n] = '\0';
	return 0;
}

const char *host_native_name(void)
{
#if defined(__APPLE__) && defined(__aarch64__)
	return "macos-aarch64";
#elif defined(__linux__) && defined(__aarch64__)
	return "linux-aarch64";
#elif defined(__linux__) && defined(__x86_64__)
	return "linux-x86_64";
#elif defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
	return "windows-x86_64";
#else
	return NULL;
#endif
}

/* ---- reading evaluated comptime constants -------------------------------- */

static int hschema(const struct type *t, const char *name)
{
	return t && t->kind == TY_STRUCT && t->decl && !strcmp(t->decl->name, name) &&
	       t->decl->mod && !strcmp(t->decl->mod->name, "hal.host");
}

static const struct cval *hsfield(const struct cval *v, struct type *t, const char *name,
				  struct type **ft)
{
	struct node *s = t && t->kind == TY_STRUCT ? struct_node(t) : NULL;
	if (!v || v->kind != CV_STRUCT || !s)
		return NULL;
	for (uint32_t i = 0, k = 0; i < s->n; i++) {
		if (s->list[i]->kind != N_FIELD)
			continue;
		if (!strcmp(s->list[i]->name, name) && k < v->u.agg.n) {
			if (ft)
				*ft = field_type(t, s->list[i]);
			return &v->u.agg.e[k];
		}
		k++;
	}
	return NULL;
}

static uint64_t hival(const struct cval *v)
{
	return v && (v->kind == CV_INT || v->kind == CV_QTY || v->kind == CV_BOOL)
		? (uint64_t)v->u.i : 0;
}

static uint64_t hifield(const struct cval *v, struct type *t, const char *name)
{
	return hival(hsfield(v, t, name, NULL));
}

static const char *htext(struct program *p, const struct cval *v)
{
	char buf[256];
	uint32_t n = 0;
	if (!v || v->kind != CV_ARRAY)
		return intern_cstr(&p->names, "");
	for (; n < v->u.agg.n && n < sizeof buf - 1; n++)
		buf[n] = (char)(v->u.agg.e[n].u.i & 0xff);
	return intern(&p->names, buf, n);
}

static const char *henum_name(const struct cval *v, struct type *t)
{
	struct node *en = t ? struct_node(t) : NULL;
	return v && v->kind == CV_ENUM && en && v->tag < en->n ? en->list[v->tag]->name : "?";
}

static struct decl *hitem(struct module *m, struct program *p, const char *name)
{
	struct decl *d = symtab_get(&m->items, intern_cstr(&p->names, name));
	if (d && d->kind == DK_IMPORT)
		d = d->target;   /* e.g. Darwin's shared libSystem import table */
	return d && d->kind == DK_CONST && d->val ? d : NULL;
}

static struct type *elem_type(struct type *t)
{
	if (!t)
		return NULL;
	if (t->kind == TY_ARRAY)
		return t->a;
	if (t->kind == TY_REF && t->a && t->a->kind == TY_ARRAY)
		return t->a->a;
	return NULL;
}

/* ---- enum name tables ---------------------------------------------------- */

static const char *link_mode_str(uint8_t m)
{
	return m == HOST_LINK_STATIC ? "static" : m == HOST_LINK_DYNAMIC ? "dynamic" : "?";
}

static const char *wake_kind_str(uint8_t w)
{
	switch (w) {
	case HOST_WAKE_IO_URING: return "io_uring";
	case HOST_WAKE_EPOLL:    return "epoll";
	case HOST_WAKE_KQUEUE:   return "kqueue";
	case HOST_WAKE_IOCP:     return "iocp";
	case HOST_WAKE_POLL_ONEOFF: return "poll_oneoff";
	default:                 return "?";
	}
}

const char *host_wake_name(uint8_t w)
{
	return wake_kind_str(w);
}

/* ---- reading manifest sections ------------------------------------------- */

static void read_host(struct program *p, struct host_manifest *h, struct decl *d)
{
	const struct cval *v = d->val;
	struct type *t = d->ty, *ft = NULL;
	const struct cval *f;

	h->name = htext(p, hsfield(v, t, "name", NULL));

	f = hsfield(v, t, "arch", &ft);
	h->arch = (uint8_t)(f && f->kind == CV_ENUM ? f->tag : 0);
	h->arch_name = henum_name(f, ft);

	f = hsfield(v, t, "os", &ft);
	h->os = (uint8_t)(f && f->kind == CV_ENUM ? f->tag : 0);
	h->os_name = henum_name(f, ft);

	f = hsfield(v, t, "abi", &ft);
	h->abi = (uint8_t)(f && f->kind == CV_ENUM ? f->tag : 0);
	h->abi_name = henum_name(f, ft);

	f = hsfield(v, t, "image", &ft);
	h->image = (uint8_t)(f && f->kind == CV_ENUM ? f->tag : 0);
	h->image_name = henum_name(f, ft);

	f = hsfield(v, t, "link_modes", &ft);
	if (f && f->kind == CV_ARRAY) {
		for (uint32_t i = 0; i < f->u.agg.n && h->nlink_modes < HOST_MAX_MODES; i++)
			if (f->u.agg.e[i].kind == CV_ENUM)
				h->link_modes[h->nlink_modes++] = (uint8_t)f->u.agg.e[i].tag;
	}

	f = hsfield(v, t, "boundary", &ft);
	h->boundary = (uint8_t)(f && f->kind == CV_ENUM ? f->tag : 0);
	h->boundary_name = henum_name(f, ft);

	h->boundary_lib = htext(p, hsfield(v, t, "boundary_lib", NULL));
	h->loader = htext(p, hsfield(v, t, "loader", NULL));
	h->page_size = (uint32_t)hifield(v, t, "page_size");
	h->va_bits = (uint8_t)hifield(v, t, "va_bits");
	h->data_stack = hifield(v, t, "data_stack");
	h->reserved_reg = htext(p, hsfield(v, t, "reserved_reg", NULL));
	h->tls_reg = htext(p, hsfield(v, t, "tls_reg", NULL));

	f = hsfield(v, t, "wake", &ft);
	if (f && f->kind == CV_ARRAY) {
		for (uint32_t i = 0; i < f->u.agg.n && h->nwake < HOST_MAX_WAKES; i++)
			if (f->u.agg.e[i].kind == CV_ENUM)
				h->wake[h->nwake++] = (uint8_t)f->u.agg.e[i].tag;
	}

	f = hsfield(v, t, "thread_model", &ft);
	h->thread_model = (uint8_t)(f && f->kind == CV_ENUM ? f->tag : 0);
	h->thread_name = henum_name(f, ft);

	f = hsfield(v, t, "cpu", &ft);
	if (f && ft) {
		h->cpu.neon = hifield(f, ft, "neon") != 0;
		h->cpu.crc32 = hifield(f, ft, "crc32") != 0;
		h->cpu.aes = hifield(f, ft, "aes") != 0;
		h->cpu.sha2 = hifield(f, ft, "sha2") != 0;
		h->cpu.atomics = hifield(f, ft, "atomics") != 0;
		h->cpu.sve = hifield(f, ft, "sve") != 0;
		h->cpu.sse42 = hifield(f, ft, "sse42") != 0;
		h->cpu.avx2 = hifield(f, ft, "avx2") != 0;
		h->cpu.avx512 = hifield(f, ft, "avx512") != 0;
	}

	if (h->page_size == 0 || (h->page_size & (h->page_size - 1)) != 0)
		error_at(d->sp, "HOST.page_size must be a power of two, got %u", h->page_size);
	if (h->va_bits < 32 || h->va_bits > 57)
		error_at(d->sp, "HOST.va_bits must be between 32 and 57, got %u", h->va_bits);
	if (h->nlink_modes == 0)
		error_at(d->sp, "HOST.link_modes must list at least one LinkMode");
	if (h->boundary == HOST_BOUNDARY_IMPORT && !h->boundary_lib[0])
		error_at(d->sp, "HOST.boundary is Import but HOST.boundary_lib is empty");
}

static void read_caps(struct host_manifest *h, struct decl *d)
{
	const struct cval *v = d->val;
	struct type *t = d->ty;
	if (!hschema(t, "HostCaps")) {
		error_at(d->sp, "CAPS must have type hal.host.HostCaps");
		return;
	}
	h->caps.present = 1;
	h->caps.fpu32 = hifield(v, t, "fpu32") != 0;
	h->caps.fpu64 = hifield(v, t, "fpu64") != 0;
	h->caps.simd = hifield(v, t, "simd") != 0;
	h->caps.mmu = hifield(v, t, "mmu") != 0;
	h->caps.os = hifield(v, t, "os") != 0;
	h->caps.threads = hifield(v, t, "threads") != 0;
	h->caps.datastacks = hifield(v, t, "datastacks") != 0;
	h->caps.net = hifield(v, t, "net") != 0;
	h->caps.fs = hifield(v, t, "fs") != 0;
	h->caps.gpu = hifield(v, t, "gpu") != 0;
	h->caps.tier = deps_host_tier(h);
}

/* #[isr(SIG)] on a host (docs/host.md §16): SIG names a signal of the
 * manifest's SIGNALS, its vector table, that may be caught; one handler per
 * signal in a module (two modules' handlers of one signal are pass_reach's
 * clash, docs/passes.md §2). */
static void check_signal_isrs(struct program *p, const struct host_manifest *h)
{
	for (uint32_t i = 0; i < p->nmods; i++) {
		struct node *seen[64] = {0};
		for (uint32_t f = 0; f < p->mods[i]->nfiles; f++) {
			struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				struct node *fn = root->list[k], *a = NULL;
				if (fn->kind != N_FN)
					continue;
				for (uint32_t j = 0; fn->attrs && j < fn->attrs->n && !a; j++)
					if (fn->attrs->list[j]->op == ATTR_ISR + 1)
						a = fn->attrs->list[j];
				if (!a)
					continue;
				struct node *v = a->n ? a->list[0] : NULL;
				while (v && v->kind == N_PAREN)
					v = v->a;
				if (!v || v->kind != N_IDENT) {
					error_at(v ? v->sp : a->sp, "#[isr] names the signal it handles on a "
						 "host, as in #[isr(SIGINT)]");
					continue;
				}
				const struct host_signal *sg = host_signal(h, v->name);
				if (!sg && p->mods[i]->std) {
					/* a library's handler of a part's vector: never bound on a
					 * host, which pass_reach checks if it is */
					continue;
				} else if (!sg) {
					error_at(v->sp, "'%s' is not a signal of %s; SIGNALS in %s lists them",
						 v->name, h->name, h->mod ? h->mod->name : "its manifest");
				} else if (!sg->catchable) {
					error_at(v->sp, "signal '%s' cannot be caught on %s; it cannot have an "
						 "#[isr] handler", v->name, h->name);
				} else if (sg->num < 64 && seen[sg->num]) {
					error_at(v->sp, "signal '%s' already has a handler, '%s'", v->name,
						 seen[sg->num]->name);
					note_at(seen[sg->num]->nsp, "'%s' handles %s", seen[sg->num]->name, v->name);
				} else if (sg->num < 64) {
					seen[sg->num] = fn;
				}
			}
		}
	}
}

static void read_signals(struct program *p, struct host_manifest *h, struct decl *d)
{
	const struct cval *v = d->val;
	struct type *et = elem_type(d->ty);
	if (!v || v->kind != CV_ARRAY || !hschema(et, "SignalVec")) {
		error_at(d->sp, "SIGNALS must be an array of hal.host.SignalVec");
		return;
	}
	uint32_t n = v->u.agg.n;
	h->signals = arena_alloc(&p->a, (n ? n : 1) * sizeof *h->signals);
	for (uint32_t i = 0; i < n; i++) {
		const struct cval *e = &v->u.agg.e[i];
		const char *nm = htext(p, hsfield(e, et, "name", NULL));
		uint8_t num = (uint8_t)hifield(e, et, "num");
		uint8_t catchable = hifield(e, et, "catchable") != 0;
		for (uint32_t j = 0; j < h->nsignals; j++) {
			if (!strcmp(h->signals[j].name, nm))
				error_at(d->sp, "SIGNALS lists '%s' twice", nm);
		}
		h->signals[h->nsignals++] = (struct host_signal){nm, num, catchable};
	}
}

static void read_syscalls(struct program *p, struct host_manifest *h, struct decl *d)
{
	const struct cval *v = d->val;
	struct type *et = elem_type(d->ty);
	if (!v || v->kind != CV_ARRAY || !hschema(et, "Syscall")) {
		error_at(d->sp, "SYSCALLS must be an array of hal.host.Syscall");
		return;
	}
	uint32_t n = v->u.agg.n;
	h->syscalls = arena_alloc(&p->a, (n ? n : 1) * sizeof *h->syscalls);
	for (uint32_t i = 0; i < n; i++) {
		const struct cval *e = &v->u.agg.e[i];
		const char *nm = htext(p, hsfield(e, et, "name", NULL));
		uint32_t nr = (uint32_t)hifield(e, et, "nr");
		uint8_t args = (uint8_t)hifield(e, et, "args");
		if (args > 6)
			error_at(d->sp, "SYSCALLS: '%s' takes %u args (at most 6)", nm, args);
		for (uint32_t j = 0; j < h->nsyscalls; j++) {
			if (!strcmp(h->syscalls[j].name, nm))
				error_at(d->sp, "SYSCALLS lists '%s' twice", nm);
		}
		h->syscalls[h->nsyscalls++] = (struct host_syscall){nm, nr, args};
	}
}

static void read_imports(struct program *p, struct host_manifest *h, struct decl *d)
{
	const struct cval *v = d->val;
	struct type *et = elem_type(d->ty);
	if (!v || v->kind != CV_ARRAY || !hschema(et, "Import")) {
		error_at(d->sp, "IMPORTS must be an array of hal.host.Import");
		return;
	}
	uint32_t n = v->u.agg.n;
	h->imports = arena_alloc(&p->a, (n ? n : 1) * sizeof *h->imports);
	for (uint32_t i = 0; i < n; i++) {
		const struct cval *e = &v->u.agg.e[i];
		const char *nm = htext(p, hsfield(e, et, "name", NULL));
		const char *lib = htext(p, hsfield(e, et, "lib", NULL));
		const char *sym = htext(p, hsfield(e, et, "symbol", NULL));
		uint8_t args = (uint8_t)hifield(e, et, "args");
		for (uint32_t j = 0; j < h->nimports; j++) {
			if (!strcmp(h->imports[j].name, nm))
				error_at(d->sp, "IMPORTS lists '%s' twice", nm);
		}
		h->imports[h->nimports++] = (struct host_import){nm, lib, sym, args, args};
	}
}

/* LIBS (docs/host.md §19.1): the short names [c] shared may use. */
static void read_libs(struct program *p, struct host_manifest *h, struct decl *d)
{
	const struct cval *v = d->val;
	struct type *et = elem_type(d->ty);
	if (!v || v->kind != CV_ARRAY || !hschema(et, "SharedLib")) {
		error_at(d->sp, "LIBS must be an array of hal.host.SharedLib");
		return;
	}
	uint32_t n = v->u.agg.n;
	h->libs = arena_alloc(&p->a, (n ? n : 1) * sizeof *h->libs);
	for (uint32_t i = 0; i < n; i++) {
		const struct cval *e = &v->u.agg.e[i];
		const char *nm = htext(p, hsfield(e, et, "name", NULL));
		const char *file = htext(p, hsfield(e, et, "file", NULL));
		if (!nm[0] || !file[0])
			error_at(d->sp, "LIBS: an entry with an empty name or file");
		for (uint32_t j = 0; j < h->nlibs; j++)
			if (!strcmp(h->libs[j].name, nm))
				error_at(d->sp, "LIBS lists '%s' twice", nm);
		h->libs[h->nlibs++] = (struct host_lib){nm, file};
	}
}

static const char *lib_file(const struct host_manifest *h, const char *name)
{
	for (uint32_t i = 0; i < h->nlibs; i++)
		if (!strcmp(h->libs[i].name, name))
			return h->libs[i].file;
	return NULL;
}

static void add_needed(struct host_manifest *h, const char *file)
{
	for (uint32_t i = 0; i < h->nneeded; i++)
		if (!strcmp(h->needed[i], file))
			return;
	if (h->nneeded < HOST_MAX_SHARED)
		h->needed[h->nneeded++] = file;
}

const char *host_shared_file(const struct host_manifest *h, const char *name)
{
	if (strchr(name, '.') || strchr(name, '/'))
		return name;
	return lib_file(h, name);
}

/* [c] shared against LIBS (docs/host.md §19.1): a name with a '.' or a
 * '/' is the file itself, any other a short name LIBS must list. */
static void resolve_shared(struct program *p, struct host_manifest *h)
{
	if (h->boundary == HOST_BOUNDARY_IMPORT && h->boundary_lib[0])
		add_needed(h, h->boundary_lib);
	const struct c_cfg *c = p->c;
	for (uint32_t i = 0; c && i < c->nshared; i++) {
		if (c->shared[i].os_only && c->shared[i].os_only != (uint8_t)(host_c_os(h) + 1))
			continue;
		const char *nm = c->shared[i].name;
		if (strchr(nm, '.') || strchr(nm, '/')) {
			add_needed(h, intern_cstr(&p->names, nm));
			continue;
		}
		const char *file = lib_file(h, nm);
		if (!file) {
			char names[300] = "";
			for (uint32_t j = 0; j < h->nlibs; j++) {
				size_t l = strlen(names);
				snprintf(names + l, sizeof names - l, "%s%s", j ? ", " : "", h->libs[j].name);
			}
			error_at(c->shared[i].sp, "[c] shared names '%s', which LIBS of hal.hosts.%s does not "
				 "list (%s); name the file the loader finds instead, as \"%s%s%s\"", nm,
				 h->mod_name, names[0] ? names : "none",
				 host_is_ios(h) ? "/usr/lib/lib"
				 : h->image == HOST_IMAGE_MACHO64 ? "/usr/local/lib/lib"
				 : h->image == HOST_IMAGE_PE64 ? "" : "lib", nm,
				 h->image == HOST_IMAGE_MACHO64 ? ".dylib"
				 : h->image == HOST_IMAGE_PE64 ? ".dll" : ".so.1");
			continue;
		}
		add_needed(h, file);
	}
	const char *clib = lib_file(h, "c");
	if (h->boundary == HOST_BOUNDARY_SYSCALL && clib)
		add_needed(h, clib);
}

/* GPU (docs/shader.md §11.1): the engines the host offers its shaders. */
static void read_gpu(struct program *p, struct host_manifest *h, struct decl *d)
{
	const struct cval *v = d->val;
	struct type *et = elem_type(d->ty);
	if (!v || v->kind != CV_ARRAY || !hschema(et, "GpuEngine")) {
		error_at(d->sp, "GPU must be an array of hal.host.GpuEngine");
		return;
	}
	for (uint32_t i = 0; i < v->u.agg.n; i++) {
		const struct cval *e = &v->u.agg.e[i];
		const char *nm = htext(p, hsfield(e, et, "name", NULL));
		const char *be = htext(p, hsfield(e, et, "backend", NULL));
		const char *libs = htext(p, hsfield(e, et, "libs", NULL));
		if (h->ngpu >= sizeof h->gpu_engines / sizeof *h->gpu_engines) {
			error_at(d->sp, "GPU lists more than 4 engines");
			return;
		}
		for (uint32_t j = 0; j < h->ngpu; j++)
			if (!strcmp(h->gpu_engines[j].name, nm))
				error_at(d->sp, "GPU lists '%s' twice", nm);
		/* each library a short name LIBS lists */
		for (const char *s = libs; *s;) {
			while (*s == ' ')
				s++;
			const char *w = s;
			while (*s && *s != ' ')
				s++;
			if (s > w) {
				char nm2[64];
				snprintf(nm2, sizeof nm2, "%.*s", (int)(s - w), w);
				if (!lib_file(h, nm2))
					error_at(d->sp, "GPU: engine '%s' needs '%s', which LIBS does not list", nm, nm2);
			}
		}
		h->gpu_engines[h->ngpu++] = (struct host_gpu){nm, be, libs};
	}
	if (h->ngpu && !h->caps.gpu)
		error_at(d->sp, "GPU lists engines, and CAPS.gpu is false");
}

/* Each library of a space-separated list of LIBS short names, added to
 * h->needed. */
static void add_named_libs(struct program *p, struct host_manifest *h, const char *libs)
{
	for (const char *s = libs; *s;) {
		while (*s == ' ')
			s++;
		const char *w = s;
		while (*s && *s != ' ')
			s++;
		char nm[64];
		snprintf(nm, sizeof nm, "%.*s", (int)(s - w), w);
		const char *file = s > w ? lib_file(h, nm) : NULL;
		if (file)
			add_needed(h, intern_cstr(&p->names, file));
	}
}

/* MODULE_LIBS (docs/targets.md): for a std module, the LIBS short names
 * its code needs, as GPU's libs are std.gpu backend's: AppKit for std.win. */
static void read_modlibs(struct program *p, struct host_manifest *h, struct decl *d)
{
	const struct cval *v = d->val;
	struct type *et = elem_type(d->ty);
	if (!v || v->kind != CV_ARRAY || !hschema(et, "ModuleLibs")) {
		error_at(d->sp, "MODULE_LIBS must be an array of hal.host.ModuleLibs");
		return;
	}
	for (uint32_t i = 0; i < v->u.agg.n; i++) {
		const struct cval *e = &v->u.agg.e[i];
		const char *mod = htext(p, hsfield(e, et, "module", NULL));
		const char *libs = htext(p, hsfield(e, et, "libs", NULL));
		if (h->nmodlibs >= HOST_MODLIBS_MAX) {
			error_at(d->sp, "MODULE_LIBS lists more than %d modules", HOST_MODLIBS_MAX);
			return;
		}
		if (!mod[0]) {
			error_at(d->sp, "MODULE_LIBS: an entry with an empty module");
			continue;
		}
		for (uint32_t j = 0; j < h->nmodlibs; j++)
			if (!strcmp(h->modlibs[j].module, mod))
				error_at(d->sp, "MODULE_LIBS lists '%s' twice", mod);
		for (const char *s = libs; *s;) {
			while (*s == ' ')
				s++;
			const char *w = s;
			while (*s && *s != ' ')
				s++;
			if (s > w) {
				char nm[64];
				snprintf(nm, sizeof nm, "%.*s", (int)(s - w), w);
				if (!lib_file(h, nm))
					error_at(d->sp, "MODULE_LIBS: module '%s' needs '%s', which LIBS does not list",
						 mod, nm);
			}
		}
		h->modlibs[h->nmodlibs++] = (struct host_modlibs){mod, libs};
	}
}

int host_add_module_libs(struct program *p, struct host_manifest *h, const char *mod)
{
	int any = 0;
	for (uint32_t i = 0; i < h->nmodlibs; i++) {
		size_t n = strlen(h->modlibs[i].module);
		if (strncmp(mod, h->modlibs[i].module, n) || (mod[n] && mod[n] != '.'))
			continue;
		add_named_libs(p, h, h->modlibs[i].libs);
		any = 1;
	}
	return any;
}

void host_add_gpu_libs(struct program *p, struct host_manifest *h, const char *engine)
{
	for (uint32_t i = 0; i < h->ngpu; i++) {
		if (strcmp(h->gpu_engines[i].name, engine))
			continue;
		for (const char *s = h->gpu_engines[i].libs; *s;) {
			while (*s == ' ')
				s++;
			const char *w = s;
			while (*s && *s != ' ')
				s++;
			char nm[64];
			snprintf(nm, sizeof nm, "%.*s", (int)(s - w), w);
			const char *file = s > w ? lib_file(h, nm) : NULL;
			if (file)
				add_needed(h, intern_cstr(&p->names, file));
		}
	}
}

/* VARIADIC (docs/host.md §9): the imports that are variadic C functions,
 * each with the number of its fixed arguments; Darwin passes the others
 * on the stack. */
static void read_variadic(struct program *p, struct host_manifest *h, struct decl *d)
{
	const struct cval *v = d->val;
	struct type *et = elem_type(d->ty);
	if (!v || v->kind != CV_ARRAY || !hschema(et, "Variadic")) {
		error_at(d->sp, "VARIADIC must be an array of hal.host.Variadic");
		return;
	}
	for (uint32_t i = 0; i < v->u.agg.n; i++) {
		const struct cval *e = &v->u.agg.e[i];
		const char *nm = htext(p, hsfield(e, et, "name", NULL));
		uint64_t fixed = hifield(e, et, "fixed");
		struct host_import *im = NULL;
		for (uint32_t j = 0; j < h->nimports; j++)
			if (!strcmp(h->imports[j].name, nm))
				im = &h->imports[j];
		if (!im)
			error_at(d->sp, "VARIADIC names '%s', which IMPORTS does not list", nm);
		else if (fixed > im->args)
			error_at(d->sp, "VARIADIC gives '%s' %llu fixed arguments, and IMPORTS gives it %u in all",
				 nm, (unsigned long long)fixed, im->args);
		else
			im->fixed = (uint8_t)fixed;
	}
}

/* ---- host_check ---------------------------------------------------------- */

int host_check(struct program *p, const struct host_opts *o)
{
	int before = diag_error_count();
	struct module *hmod = NULL;
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strncmp(p->mods[i]->name, "hal.hosts.", 10) != 0)
			continue;
		if (hmod) {
			error_plain("program loads two host manifests: %s and %s",
				    hmod->name, p->mods[i]->name);
			return diag_error_count() - before;
		}
		hmod = p->mods[i];
	}
	if (!hmod) {
		if (o && o->host)
			error_plain("no host manifest loaded for '%s'", o->host);
		return diag_error_count() - before;
	}

	struct decl *hd = hitem(hmod, p, "HOST");
	if (!hd || !hschema(hd->ty, "Host")) {
		error_plain("host manifest %s declares no HOST: hal.host.Host", hmod->name);
		return diag_error_count() - before;
	}

	struct host_manifest *h = arena_alloc(&p->a, sizeof *h);
	h->mod = hmod;
	h->mod_name = intern_cstr(&p->names, hmod->name + 10);
	read_host(p, h, hd);
	if (host_is_ios(h))
		h->macho_minos = p->cfg.ios.minimum;

	struct decl *cd = hitem(hmod, p, "CAPS");
	if (cd)
		read_caps(h, cd);
	else
		error_plain("host manifest %s declares no CAPS: hal.host.HostCaps", hmod->name);

	struct decl *sd = hitem(hmod, p, "SIGNALS");
	if (sd)
		read_signals(p, h, sd);

	struct decl *sy = hitem(hmod, p, "SYSCALLS");
	struct decl *im = hitem(hmod, p, "IMPORTS");
	if (h->boundary == HOST_BOUNDARY_SYSCALL) {
		if (sy)
			read_syscalls(p, h, sy);
		else
			error_plain("host manifest %s uses Syscall boundary but declares no SYSCALLS",
				    hmod->name);
	} else {
		if (im) {
			read_imports(p, h, im);
			struct decl *va = hitem(hmod, p, "VARIADIC");
			if (va)
				read_variadic(p, h, va);
		} else
			error_plain("host manifest %s uses Import boundary but declares no IMPORTS",
				    hmod->name);
	}

	struct decl *ld = hitem(hmod, p, "LIBS");
	if (ld)
		read_libs(p, h, ld);
	struct decl *gd = hitem(hmod, p, "GPU");
	if (gd)
		read_gpu(p, h, gd);
	struct decl *md = hitem(hmod, p, "MODULE_LIBS");
	if (md)
		read_modlibs(p, h, md);
	resolve_shared(p, h);

	/* Check [target] link against supported link modes if configured. */
	if (p->cfg.link_mode[0]) {
		int want = !strcmp(p->cfg.link_mode, "static") ? HOST_LINK_STATIC :
			   !strcmp(p->cfg.link_mode, "dynamic") ? HOST_LINK_DYNAMIC : -1;
		if (want >= 0 && !host_supports_link(h, (uint8_t)want))
			error_plain("host '%s' does not support [target] link = \"%s\"",
				    h->name, p->cfg.link_mode);
	}

	/* Check [cpu] require features against host baseline features. */
	if (p->wasm_scalar)
		h->caps.simd = 0;
	for (uint32_t i = 0; i < p->cfg.ncpu_require; i++) {
		if (!host_has_feature(h, p->cfg.cpu_require[i]))
			error_plain("host '%s' does not provide required CPU feature '%s'",
				    h->name, p->cfg.cpu_require[i]);
	}

	/* The program's wake source (docs/os.md §3.4): --wake, else [target]
	 * wake, else the manifest's first; one the manifest does not list is
	 * an error naming those it does. */
	h->wake_sel = h->nwake ? h->wake[0] : HOST_WAKE_EPOLL;
	const char *want = o && o->wake ? o->wake : p->cfg.wake[0] ? p->cfg.wake : NULL;
	if (want) {
		uint32_t i = 0;
		while (i < h->nwake && strcmp(wake_kind_str(h->wake[i]), want))
			i++;
		if (i < h->nwake) {
			h->wake_sel = h->wake[i];
		} else {
			char have[64] = "";
			for (uint32_t k = 0; k < h->nwake; k++)
				snprintf(have + strlen(have), sizeof have - strlen(have), "%s%s",
					 k ? ", " : "", wake_kind_str(h->wake[k]));
			if (o && o->wake)
				error_plain("--wake %s: host '%s' has no such wake source (its manifest's "
					    "wake: %s)", want, h->name, have);
			else
				error_at(p->cfg.wake_sp, "[target] wake = \"%s\": host '%s' has no such "
					 "wake source (its manifest's wake: %s)", want, h->name, have);
		}
	}

	p->host_mf = h;
	check_signal_isrs(p, h);

	/* Check package tier / requires against host capabilities. */
	if (diag_error_count() == before)
		deps_check_host_caps(p, h);

	if (diag_error_count() == before && o && o->dump)
		host_print(h, o->out ? o->out : stdout);

	return diag_error_count() - before;
}

/* ---- runtime VA width probe ---------------------------------------------- */

uint8_t host_va_bits(const struct host_manifest *h)
{
	uint8_t def = h && h->va_bits ? h->va_bits : 48;
	if (!h || h->os != HOST_OS_LINUX)
		return def;
	FILE *f = fopen("/proc/cpuinfo", "r");
	if (!f)
		return def;
	char line[256];
	uint8_t found = def;
	while (fgets(line, sizeof line, f)) {
		if (strncmp(line, "address sizes", 13) != 0)
			continue;
		const char *v = strstr(line, "bits virtual");
		if (!v)
			continue;
		const char *p = v;
		while (p > line && (p[-1] == ' ' || p[-1] == '\t'))
			p--;
		while (p > line && isdigit((unsigned char)p[-1]))
			p--;
		unsigned long bits = strtoul(p, NULL, 10);
		if (bits >= 32 && bits <= 57) {
			found = (uint8_t)bits;
			break;
		}
	}
	fclose(f);
	return found;
}

/* ---- queries ------------------------------------------------------------- */

const struct host_syscall *host_syscall(const struct host_manifest *h, const char *name)
{
	if (!h || !name)
		return NULL;
	for (uint32_t i = 0; i < h->nsyscalls; i++)
		if (!strcmp(h->syscalls[i].name, name))
			return &h->syscalls[i];
	return NULL;
}

const struct host_import *host_import(const struct host_manifest *h, const char *name)
{
	if (!h || !name)
		return NULL;
	for (uint32_t i = 0; i < h->nimports; i++)
		if (!strcmp(h->imports[i].name, name))
			return &h->imports[i];
	return NULL;
}

const struct host_signal *host_signal(const struct host_manifest *h, const char *name)
{
	if (!h || !name)
		return NULL;
	for (uint32_t i = 0; i < h->nsignals; i++)
		if (!strcmp(h->signals[i].name, name))
			return &h->signals[i];
	return NULL;
}

int host_has_feature(const struct host_manifest *h, const char *feat)
{
	if (!h || !feat)
		return 0;
	/* the baselines and dotprod, which CpuFeatures does not list (docs/simd.md §5.1) */
	if (!strcmp(feat, "simd128")) return h->arch == HOST_ARCH_WASM32 && h->caps.simd;
	if (!strcmp(feat, "sse2"))    return h->arch == HOST_ARCH_X86_64;
	if (!strcmp(feat, "dotprod")) return h->arch == HOST_ARCH_AARCH64;
	if (!strcmp(feat, "neon"))    return h->cpu.neon;
	if (!strcmp(feat, "crc32"))   return h->cpu.crc32;
	if (!strcmp(feat, "aes"))     return h->cpu.aes;
	if (!strcmp(feat, "sha2"))    return h->cpu.sha2;
	if (!strcmp(feat, "atomics")) return h->cpu.atomics;
	if (!strcmp(feat, "sve"))     return h->cpu.sve;
	if (!strcmp(feat, "sse4.2") || !strcmp(feat, "sse42")) return h->cpu.sse42;
	if (!strcmp(feat, "avx2"))    return h->cpu.avx2;
	if (!strcmp(feat, "avx512"))  return h->cpu.avx512;
	return 0;
}

int host_supports_link(const struct host_manifest *h, uint8_t mode)
{
	if (!h)
		return 0;
	for (uint32_t i = 0; i < h->nlink_modes; i++)
		if (h->link_modes[i] == mode)
			return 1;
	return 0;
}

const char *host_cabi_name(const struct host_manifest *h)
{
	if (!h)
		return "lp64";
	switch (h->abi) {
	case HOST_ABI_AAPCS64:
		return "aarch64";
	case HOST_ABI_AAPCS64_DARWIN:
		return "darwin-aarch64";
	case HOST_ABI_SYSV64:
		return "sysv64";
	case HOST_ABI_WIN64:
		return "win64";
	case HOST_ABI_WASM32:
		return "wasm32";
	default:
		return "lp64";
	}
}

/* ---- printing ------------------------------------------------------------ */

static void print_features(FILE *out, const struct host_cpu_features *c)
{
	static const char *const names[] = {
		"neon", "crc32", "aes", "sha2", "atomics", "sve", "sse4.2", "avx2", "avx512"
	};
	uint8_t vals[9] = {
		c->neon, c->crc32, c->aes, c->sha2, c->atomics, c->sve, c->sse42, c->avx2, c->avx512
	};
	fputc('[', out);
	int first = 1;
	for (size_t i = 0; i < 9; i++) {
		if (!vals[i])
			continue;
		if (!first)
			fputs(", ", out);
		fputs(names[i], out);
		first = 0;
	}
	fputc(']', out);
}

void host_print(const struct host_manifest *h, FILE *out)
{
	if (!h || !out)
		return;
	fprintf(out, "host %s (%s, %s, abi %s, image %s)\n",
		h->name, h->arch_name, h->os_name, h->abi_name, h->image_name);
	fprintf(out, "  link: ");
	for (uint32_t i = 0; i < h->nlink_modes; i++)
		fprintf(out, "%s%s", i ? ", " : "", link_mode_str(h->link_modes[i]));
	fprintf(out, "\n");
	fprintf(out, "  boundary: %s", h->boundary_name);
	if (h->boundary_lib && h->boundary_lib[0])
		fprintf(out, " (%s)", h->boundary_lib);
	fprintf(out, "\n");
	if (h->loader && h->loader[0])   /* docs/host.md §19 */
		fprintf(out, "  loader: %s\n", h->loader);
	if (h->nlibs) {
		fprintf(out, "  libs (%u):", h->nlibs);
		for (uint32_t i = 0; i < h->nlibs; i++)
			fprintf(out, "%s %s=%s", i ? "," : "", h->libs[i].name, h->libs[i].file);
		fprintf(out, "\n");
	}
	if (h->ngpu) {   /* docs/shader.md §11.1: the first the default */
		fprintf(out, "  gpu (%u):", h->ngpu);
		for (uint32_t i = 0; i < h->ngpu; i++)
			fprintf(out, "%s %s (%s: %s)", i ? "," : "", h->gpu_engines[i].name,
				h->gpu_engines[i].backend, h->gpu_engines[i].libs);
		fprintf(out, "\n");
	}
	if (h->nmodlibs) {   /* docs/host.md §19.1 */
		fprintf(out, "  module libs (%u):", h->nmodlibs);
		for (uint32_t i = 0; i < h->nmodlibs; i++)
			fprintf(out, "%s %s (%s)", i ? "," : "", h->modlibs[i].module, h->modlibs[i].libs);
		fprintf(out, "\n");
	}
	fprintf(out, "  memory: page %u B, va_bits %u, data_stack %" PRIu64 " MiB\n",
		h->page_size, h->va_bits, h->data_stack / (1024u * 1024u));
	fprintf(out, "  regs: tls %s", h->tls_reg && h->tls_reg[0] ? h->tls_reg : "none");
	if (h->reserved_reg && h->reserved_reg[0])
		fprintf(out, ", reserved %s", h->reserved_reg);
	fprintf(out, "\n");
	fprintf(out, "  wake: ");
	for (uint32_t i = 0; i < h->nwake; i++)
		fprintf(out, "%s%s", i ? ", " : "", wake_kind_str(h->wake[i]));
	fprintf(out, "\n");
	fprintf(out, "  threads: %s\n", h->thread_name);
	fprintf(out, "  cpu: ");
	print_features(out, &h->cpu);
	fprintf(out, "\n");
	if (h->caps.present) {
		char caps[256];
		deps_host_caps_text(h, caps, sizeof caps);
		fprintf(out, "  caps: tier %u (%s)\n", h->caps.tier, caps);
	}
	if (h->nsignals) {
		fprintf(out, "  signals (%u):", h->nsignals);
		for (uint32_t i = 0; i < h->nsignals; i++)
			fprintf(out, "%s %s=%u", i ? "," : "", h->signals[i].name, h->signals[i].num);
		fprintf(out, "\n");
	}
	if (h->nsyscalls)
		fprintf(out, "  syscalls: %u\n", h->nsyscalls);
	if (h->nimports)
		fprintf(out, "  imports: %u\n", h->nimports);
}

/* ---- gyr host list [FILE.gyr] -------------------------------------------- */

#define HOST_MAX 32

static int cmp_host_name(const void *a, const void *b)
{
	return strcmp((const char *)a, (const char *)b);
}

struct host_first_err {
	int n;
	char text[256];
};

static void host_first_err_sink(void *ctx, const char *level, span sp, const char *msg)
{
	struct host_first_err *fe = ctx;
	(void)sp;
	if (!level || strcmp(level, "error") != 0)
		return;
	fe->n++;
	if (fe->n == 1)
		snprintf(fe->text, sizeof fe->text, "%s", msg ? msg : "");
}

int cmd_host(const struct opts *o)
{
	if (o->ninputs < 1 || o->ninputs > 2 || strcmp(o->inputs[0], "list")) {
		error_plain("host: the subcommand is list (gyr host list [FILE.gyr])");
		diag_summary();
		return EXIT_USAGE;
	}
	const char *std = driver_std_dir(o);
	char dir[4200];
	snprintf(dir, sizeof dir, "%s/hal/hosts", std ? std : ".");
	DIR *dp = std ? opendir(dir) : NULL;
	if (!dp) {
		error_plain("host: no standard library's hal/hosts at %s (use --std DIR or GYR_STD)",
			    dir);
		diag_summary();
		return EXIT_USAGE;
	}
	char names[HOST_MAX][48];
	uint32_t n = 0;
	struct dirent *e;
	while ((e = readdir(dp)) != NULL) {
		if (e->d_name[0] == '.' || strlen(e->d_name) >= sizeof names[0])
			continue;
		if (n == HOST_MAX) {
			error_plain("host: %s holds more than HOST_MAX = %d manifests", dir, HOST_MAX);
			break;
		}
		snprintf(names[n++], sizeof names[0], "%.*s", (int)sizeof names[0] - 1, e->d_name);
	}
	closedir(dp);
	qsort(names, n, sizeof names[0], cmp_host_name);

	for (uint32_t i = 0; i < n; i++) {
		struct opts d = *o;
		d.ninputs = 0;
		d.target = NULL;
		d.host = names[i];
		d.need_part = 0;
		struct program p;
		int rc;
		if (driver_front_end(&d, &p, &rc) && p.host_mf) {
			const struct host_manifest *h = p.host_mf;
			char caps[256] = "no CAPS";
			if (h->caps.present)
				deps_host_caps_text(h, caps, sizeof caps);
			printf("%-15s %-8s %-14s %-8s", h->name, h->arch_name, h->abi_name, h->image_name);
			if (h->caps.present)
				printf(" tier %u", h->caps.tier);
			printf("  %s\n", caps);
		} else if (!diag_error_count()) {
			error_plain("host: hal/hosts/%s declares no HOST", names[i]);
		}
		types_reset();
		program_free(&p);
		if (o->ninputs == 2 && !diag_error_count()) {
			d.inputs[0] = o->inputs[1];
			d.ninputs = 1;
			d.no_lock = 1;
			struct host_first_err fe = {0, ""};
			diag_set_sink(host_first_err_sink, &fe);
			driver_front_end(&d, &p, &rc);
			diag_set_sink(NULL, NULL);
			types_reset();
			program_free(&p);
			if (fe.n)
				printf("                %d error%s: %s\n",
				       fe.n, fe.n == 1 ? "" : "s", fe.text);
			else
				printf("                %s checks\n", o->inputs[1]);
			diag_reset();
		}
	}
	fflush(stdout);
	diag_summary();
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}
