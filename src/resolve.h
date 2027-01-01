#ifndef GYR_RESOLVE_H
#define GYR_RESOLVE_H

#include "ast.h"
#include "desktop.h"

/* Modules and name resolution.
 *
 * A module is a directory; all .gyr files directly in it form one module and
 * share one namespace. `use a.b` names the module in directory a/b, looked
 * up relative to the project root, then the standard library root, then the
 * standard library's drivers/ (so `use aht20` finds drivers/aht20). When
 * a/b is not a module but a is, `use a.b` imports item b of module a. The
 * project root is the nearest directory upwards from the first input that
 * holds a gyr.toml (its src/ if that exists), else the input's directory.
 * The files named on the command line form the root module.
 *
 * Resolution has two passes so declaration order never matters: every
 * module declares all of its items first, then imports are bound, then
 * every signature and body is resolved. Each identifier that names
 * something gets node->decl; a MEMBER that selects an item of a module
 * (frame.Sample) gets it too. Identifiers that are not references (field
 * and argument names, memory spaces, layouts) keep decl == NULL.
 *
 * Rules: items are private to their module unless pub; a name is defined
 * once per module and imported once per file; a local may not shadow an
 * imported name; attributes must be known (they carry semantics). */

#define GENERICS_MAX 16  /* type and value arguments of one declaration */

enum decl_kind {
	DK_BUILTIN,  /* u8, bool, Option, Some, ... (until core/ exists) */
	DK_MODULE,   /* a module; mod is the module it names */
	DK_FN,
	DK_STRUCT,
	DK_ENUM,
	DK_TYPE,     /* type alias */
	DK_TRAIT,
	DK_CONST,
	DK_STATIC,
	DK_REG,      /* a hardware register (reg declaration) */
	DK_PROGRAM,  /* program (docs/program.md) */
	DK_SHADER,   /* shader (docs/shader.md) */
	DK_IMPORT,   /* a `use` binding in a file (and a module's items when `pub`); target is what it names */
	DK_LOCAL,    /* let/var binding or pattern variable */
	DK_PARAM,
	DK_GENERIC,
	DK_ERROR,    /* what a failed import binds, so its uses are quiet */
};

struct module;
struct reg_info;
struct manifest;
struct host_manifest;

struct decl {
	enum decl_kind kind;
	int pub;
	const char *name;    /* interned */
	span sp;             /* where it is declared (a builtin: none) */
	struct node *node;   /* the declaring node, NULL for builtins/modules */
	struct module *mod;  /* owning module; for DK_MODULE the module named */
	struct decl *target; /* DK_IMPORT only */
	struct type *ty;     /* set by the type checker */
	int busy;            /* type checker: computing ty (cycle guard) */
	int mut;             /* type checker: a var binding, var parameter
			      * or static var (assignable) */
	int payload;         /* type checker: a name a pattern binds to a payload
			      * field of a variable-mode value, the field itself:
			      * 1 through a &, 2 through a &mut (docs/enums.md §5) */
	/* Set by the comptime interpreter (comptime.h): a const's value, and
	 * its state: 0 not evaluated, 1 evaluating, 2 done, 3 failed. */
	struct cval *val;
	int cstate;
	uint64_t csteps;     /* steps its evaluation took */
	/* DK_REG: its fields and their access, set by the type checker
	 * (types.h); its address is val, set by the comptime interpreter. */
	struct reg_info *reg;
	/* Set by the resolver: whether an expression names it, and (DK_LOCAL)
	 * the next local of the item being resolved, for the unused-binding
	 * warning. */
	int used;
	struct decl *next_local;
	/* Set by the type checker: a let binding (or local fn) whose value is
	 * a fn literal, that literal (a TRAILING with op TOK_KW_FN): calls of
	 * the name expand its body (docs/concept.md, function values). */
	struct node *lambda;
	struct node *literal;  /* struct literal of a let or a local owner */
	/* Set by the type checker (reflect.h): the loop variable of a loop over
	 * a type's fields or variants, what it stands for; a copy of a
	 * #[reflect] fn, that fn; a #[reflect] fn, its copies. */
	struct reflected *refl;
	struct decl *tmpl;
	struct instance *insts;
};

/* Open-addressing map from interned name to decl. */
struct symtab {
	struct decl **slots;
	uint32_t cap, count;
};

struct src_file {
	struct node *root;
	struct symtab imports;
	int pub_scanned;
	int copies;          /* #[reflect] functions, once per type (src/reflect.h) */
};

struct module {
	const char *name;    /* dotted path as first imported; "main" for root */
	char *dir;           /* canonical path (realpath) of the directory */
	struct src_file *files;
	uint32_t nfiles;
	struct symtab items;
	struct decl self;    /* DK_MODULE decl naming this module */
	int std;             /* loaded from the standard library */
};

/* [target] and [flash] of gyr.toml (docs/manifest.md §13, docs/flash.md
 * §2), read with the rest of gyr.toml by comptime_run(). */
#define CFG_MAX_CLOCKS 8
#define CFG_MAX_PINNED 8
#define CFG_CONTAINER_MAX 512   /* [run] container's bytes with its NUL (docs/host.md §10) */
#define THREADS_MAX_PROGS 16     /* #[thread] fns of a program (docs/threads.md §1) */
#define THREADS_MAX_SLOTS 1024   /* [threads] max at most (docs/threads.md §5.1) */
#define THREADS_MAX_QUEUE 65536  /* [threads] queue at most (docs/threads.md §5.1) */
/* [memory] net (docs/net.md §3): its limits, and the connections of a
 * program without the key (net.mem's CONNECTIONS). */
#define NET_MAX_CONNECTIONS 128
#define NET_MAX_SOCKETS 8
#define NET_MIN_BUF 64
#define NET_MAX_BUF 16384
#define NET_MAX_UDP 1472
#define NET_DEFAULT_CONNECTIONS 4
/* [memory] tls (docs/tls.md §7): the connections at most, and tls.mem's
 * CONNECTIONS of a program without the key. */
#define TLS_MAX_CONNECTIONS 64
#define TLS_DEFAULT_CONNECTIONS 2
struct project_cfg {
	struct desktop_app app;     /* [app] for executable resources and desktop bundles */
	struct android_config android;
	struct ios_config ios;      /* [ios] deployment, orientations and usage descriptions */
	char device[32];             /* [target] device; "" when not given */
	uint32_t clock;              /* [target] clock in Hz; 0 when not given */
	uint32_t nclocks;            /* [target.PART] clock overrides */
	struct {
		char part[32];
		uint32_t hz;
	} clocks[CFG_MAX_CLOCKS];
	char boot2[32];              /* [target] boot2: the second-stage loader; "" when not given */
	char programmer[16];         /* [flash] programmer; "" when not given */
	uint32_t bootloader;         /* [flash] bootloader: its start address; 0 when not given */
	uint32_t baud;               /* [flash] baud: the programmer's rate; 0 when not given */
	uint64_t data;               /* [memory] data: the data-stack region in bytes (an AArch64
				      * host's reservation per checked stack); 0 when not given
				      * (docs/stacks.md §5) */
	span data_sp;                /* where it is given, for messages */
	uint32_t npinned;            /* [memory] stacks: the named stacks (docs/stacks.md §11.1) */
	struct {
		char name[32];
		uint32_t bytes;
		span sp;
	} pinned[CFG_MAX_PINNED];
	/* [memory] net: std.net's buffers (docs/net.md §3). A field is 0 when
	 * not given: net.mem's own constant stands. */
	struct {
		uint32_t connections, rx, tx, sockets, udp;
	} net;
	uint32_t tls_connections;    /* [memory] tls's connections (docs/tls.md §7); 0 when not given */
	uint8_t exec;                /* [std] exec: CFG_EXEC_* (docs/exec.md §14.1) */
	uint8_t core_exec[4];        /* [core.N] exec: CFG_EXEC_* (docs/cores.md §2) */
	char shader_engine[16];      /* [shader] engine (docs/shader.md §11.1); "" when not given */
	span shader_engine_sp;
	uint32_t tick_us;            /* [std] tick in microseconds; 0 when not given */
	span exec_sp, tick_sp;
	uint8_t mpu;                 /* [security] mpu: CFG_MPU_* (docs/security.md §1) */
	span mpu_sp;
	/* Phase 4 host project settings (docs/host.md). */
	char host[48];               /* [target] host; "" when not given */
	char link_mode[16];          /* [target] link: "static" or "dynamic"; "" when not given */
	char wake[16];               /* [target] wake: "io_uring", "epoll", …; "" when not given */
	span wake_sp;
	char container[CFG_CONTAINER_MAX];   /* [run] container; "" when not given */
	char container_dyn[CFG_CONTAINER_MAX];   /* [run] container_dynamic (docs/host.md §19.4) */
	uint32_t threads_max;        /* [threads] max; 0 when not given */
	uint32_t threads_workers;    /* [threads] workers; 0 when not given or "cores" */
	uint32_t threads_queue;      /* [threads] queue; 0 when not given */
	char cpu_require[16][24];    /* [cpu] require: baseline ISA features */
	uint32_t ncpu_require;
	uint32_t bench_runs;         /* [bench] runs; 0 when not given */
	uint32_t bench_tolerance_pct; /* [bench] tolerance (integer %); 0 when not given */
	char std_features[16][32];   /* [std] features: "net", or "net.tls" of the table form (docs/tls.md §1) */
	uint32_t nstd_features;
};
enum { CFG_MPU_OFF, CFG_MPU_GUARD };
enum { CFG_EXEC_DEFAULT, CFG_EXEC_MICRO, CFG_EXEC_FULL };

/* [c] of gyr.toml (docs/cabi.md §7, docs/link.md §8): the archives and
 * objects to link, in the order written, and the stack a C call may use. */
#define CFG_MAX_C_FILES 32
#define CFG_MAX_C_RAM 8
#define CFG_MAX_C_SHARED 16   /* [c] shared: a host's shared libraries (docs/host.md §19.1) */
struct c_cfg {
	uint32_t nfiles;
	struct {
		char path[256];      /* as written: relative to the project */
		span sp;
		uint8_t symbols;     /* [c] symbols: a symbol file (docs/link.md §11) */
	} files[CFG_MAX_C_FILES];
	uint32_t blob_heap;          /* [c] blob_heap: bytes; 0 when not given (docs/link.md §12) */
	uint32_t stack_bound;        /* bytes; 0 when not given */
	uint32_t nram;
	char ram[CFG_MAX_C_RAM][64]; /* ram_sections: section name patterns */
	uint32_t nshared;            /* [c] shared, in the order written */
	struct {
		char name[256];      /* a short name of the host's LIBS, or a file name */
		span sp;
		uint8_t os_only;     /* 0 = all hosts, else 1 + HOST_OS_* ([c.macos] etc.) */
	} shared[CFG_MAX_C_SHARED];
};

/* An accelerated trait the program uses and what it resolved to
 * (docs/accel.md §2, accel.h). */
#define ACCEL_MAX 8      /* accelerated traits in one program */
#define ACCEL_NAME 48    /* a trait's or an engine's name */
enum { ACCEL_AUTO, ACCEL_SOFT, ACCEL_HARD };
struct module;
struct accel_choice {
	const char *name;       /* interned: "sha256" */
	struct module *soft;    /* the module of the trait and its software implementation */
	struct module *hard;    /* the engine's module, when the trait resolved to it */
	const char *engine;     /* interned: the manifest's engine for it, "" for none */
	uint8_t cfg;            /* [accel] NAME of gyr.toml: ACCEL_* */
};

struct fmt_table;
struct ds_info;

struct ir_cache;

struct program {
	arena a;
	/* gyr.toml's [target] and [flash] (comptime_run() fills it). */
	struct project_cfg cfg;
	/* The features `comptime cpu.require(F)` adds for the whole program,
	 * bits of the target's arch (docs/simd.md §9); the checker sets them. */
	uint32_t cpu_feats;
	uint8_t wasm_scalar;   /* --no-simd: lower every vector to portable scalar code */
	/* the cpu.require calls the checker saw: the features' names and
	 * places, which simd_check() validates against the target */
	const char *cpu_req[8];
	span cpu_req_sp[8];
	uint32_t ncpu_req;
	intern_table names;
	const char *root;    /* project root as a path prefix: "" or "../" */
	const char *proj;    /* directory of gyr.toml as a path prefix, else
			      * the first input's directory */
	int toml;            /* proj holds a gyr.toml */
	const char *std;     /* standard library root, NULL if none */
	/* The part's family, which selects a module's NAME.FAMILY.gyr files in
	 * place of NAME.gyr (docs/manifest.md §19): "avr" or "arm", from the
	 * load options (deps_opts.family); NULL is "avr". */
	const char *family;
	/* The module `gpu.backend` names: std.gpu's backend of the program's
	 * shader engine (docs/gpu.md §10.1), from the load options
	 * (deps_opts.gpu_backend); NULL is "gpu.vulkan". */
	const char *gpu_backend;
	/* The arch [target] arch selects (docs/manifest.md §24.10): "riscv"
	 * loads a module's NAME.riscv.gyr files in place of NAME.gyr; NULL is
	 * the part's first core section. */
	const char *arch;
	/* async fn main runs on the full executor, exec.full (docs/exec.md
	 * §14.1): set by the front end when it loads that module. */
	int exec_full;
	/* The priority executors the program's tasks name (docs/exec.md §15):
	 * bit e for executor e (1 high, 2 mid), from #[executor(priority = …)]
	 * on the async fns of its own modules; 0 without. Set by the front
	 * end with exec_full, checked by calls_check. */
	int exec_levels;
	/* async fn main runs on an executor (either one): set by the driver
	 * when it loads it (docs/cores.md §5 asks which program has one). */
	int has_exec;
	/* The executor's module is loaded (async fn main, or a core block's:
	 * docs/cores.md §2); exec_full says which. */
	int exec_loaded;
	/* Each core block's executor (docs/cores.md §2): core_full[N] when
	 * core N's program runs the full one ([core.N] exec, --exec N=…, else
	 * the image's, exec_full). Set by the driver with exec_full. */
	uint8_t core_full[4];
	/* The accelerated traits of the loaded modules (accel_load). */
	struct accel_choice accel[ACCEL_MAX];
	uint32_t naccel;
	/* A part whose manifest names its cores (CORES, docs/manifest.md §25):
	 * core N's name (NULL: the cores are numbered) and the executor its
	 * section gives it (0 none, else CFG_EXEC_*). Read by the driver from
	 * the manifest's syntax, before anything is resolved. */
	const char *core_names[4];
	uint8_t core_exec_default[4];
	/* The cache (docs/cache.md), opened by the driver; NULL: none. */
	struct ir_cache *cache;
	struct module **mods;
	uint32_t nmods, capmods;
	/* The modules found by dotted name (module.c's find_module_named),
	 * an open-addressed table in the arena (docs/cache.md §8). */
	struct module_memo { const char *key; struct module *m; } *memo;
	uint32_t nmemo, capmemo;
	struct symtab builtins;
	struct decl error;   /* the one DK_ERROR decl */
	int parse_errors;    /* lex/parse errors while loading */
	/* The project's dependencies (docs/deps.md), resolved by
	 * program_load_deps(): NULL when there are none; dep_errors counts
	 * what resolving them reported (nothing is bound then); lock_deps is
	 * their [[dep]] entries for gyr.lock. */
	struct deps *deps;
	int dep_errors;
	const char *lock_deps;
	/* Digest of compile-time reads in evaluation order, set by
	 * comptime_run() for the host image cache (driver.c). */
	uint8_t reads_sha[32];
	int external_inputs;  /* comptime reads or directory checks beyond the source map */
	/* use c.NAME (docs/bindgen.md §5): --target (deps_opts.target) and
	 * --locked, set by program_load_deps(). */
	const char *c_target;
	const char *c_host;   /* a host program's host: use c.NAME reads with its C ABI */
	int c_locked;
	/* [c] of gyr.toml, read by cabi_config() (cabi.h); NULL when there is
	 * no gyr.toml or it was not read yet. */
	struct c_cfg *c;
	/* The target's device facts, set by the manifest pass (manifest.h);
	 * NULL when the program loads no device manifest. */
	struct manifest *manifest;
	/* The target's host facts, set by the host manifest pass (host.h);
	 * NULL when the program targets a device or loads no host manifest. */
	struct host_manifest *host_mf;
	/* [build] mono_budget of gyr.toml (docs/passes.md §3), set by
	 * comptime_run() when it reads gyr.toml; 0 when not given. */
	uint64_t mono_budget;
	/* [target] opt of gyr.toml (docs/avr.md §1): 0 when not given, else
	 * 1 + enum avr_opt (1 size, 2 speed, 3 debug); set with mono_budget. */
	int opt;
	/* --strict-timing (docs/stack.md §5): an ISR over its budget is an
	 * error, not a warning; set by the driver. */
	int strict_timing;
	/* --strict-events (docs/exec.md §14.6): a wait the two-waiters check
	 * cannot follow is an error, not a warning. */
	int strict_events;
	/* The image is for a micronucleus 1.x bootloader ([flash] programmer
	 * = "micronucleus"; set by the driver): its words 0 and 2 are rjmps
	 * the bootloader moves into its own table, the startup sets SP and
	 * keeps the top two bytes of SRAM, and a reset jumps into the
	 * bootloader instead of using the watchdog (docs/hw.md §4). */
	int micronucleus;
	/* The image runs behind a bootloader that starts it with SP below
	 * RAMEND (micronucleus, or the "arduino" programmer's optiboot): the
	 * startup sets SP whenever the stack is used (docs/hw.md §4, §9). */
	int bootloader;
	/* The program is gyr test's harness (docs/tools.md §2.2), set by the
	 * driver: the image keeps the test block below the reserved bytes, and
	 * test_image gives the selector width in bytes (1 or 4), otherwise 0. */
	int test_image;
	/* The image starts with the manifest's second-stage loader (BOOT2, docs/
	 * thumb.md §2): set by the driver for an image for the part, not for
	 * the simulator. */
	int boot2;
	/* gyr build --lib (docs/export.md §2), set by the driver: the
	 * program's entry points are its exported functions (pass_reach), and
	 * the Thumb backend builds no startup and records relocations. */
	int lib;
	/* The log table (docs/fmt.md §3): a site per log call the type
	 * checker turned into a record; NULL until the first. */
	struct fmt_table *logs;
	/* The first format call of the buffer formatter (docs/fmt.md §9), for
	 * the manifest pass: a part without datastacks refuses it. */
	int format_used;
	span format_sp;
	const char *format_fn;
	/* The soft UART transmitters the program makes (docs/fmt.md §4): the
	 * pin each hal.uart.soft_tx call claims and its baud, as the manifest
	 * pass finds them. */
	struct {
		char pin[8];
		uint32_t baud;
		const void *decl;   /* the UART's struct declaration */
	} soft_tx[4];
	uint32_t nsoft_tx;
	/* The `return … from` chains (docs/calls.md §5), set by calls_check()
	 * in p->a: each member's and each target's role (calls.h). */
	struct rfrom *rfrom;
	uint32_t nrfrom;
	/* The program blocks' engines, Images and places (docs/program.md
	 * §10), set by program_bodies() in p->a; NULL when there are none. */
	struct prog_table *progs;
	/* The shader blocks' lane ASTs, engine and generated sources
	 * (docs/shader.md §5, §13), set by shader_bodies() in p->a. */
	struct sh_state *shaders;
	/* The data stacks (docs/stacks.md), set by stacks_check() in p->a. */
	struct ds_info *stacks;
	/* The stores through a reference and their roots (docs/host.md §13.3),
	 * set by roots_check() in p->a; --check-roots lowers each to a range
	 * check. check_roots: the driver's --check-roots, for the lowering. */
	struct root_sites *root_sites;
	int check_roots;
	/* Reachability found an async or checkfree body. A change to a value
	 * propagated across calls may then affect whole-program diagnostics. */
	int ir_value_dependent;
	/* gyr prof's profiling image (docs/prof.md §2, §5), set by the
	 * driver: the async lowering stores main's task pointer, and the host
	 * backend adds the sampler: its rate (Hz), its source (PROF_SRC_*) and
	 * the perf source's event (PROF_EV_*, prof.h). */
	int prof;
	uint32_t prof_rate;
	uint8_t prof_source, prof_event;
	/* gyr prof --gpu (docs/gpu.md §7): hal.host.prof_gpu() is true, and
	 * std.gpu writes each frame's timestamps on stderr */
	uint8_t prof_gpu;
	uint8_t gpu_debug;  /* host.gpu_debug(): --gpu-debug */
	/* The core blocks of the root module (docs/cores.md §1), by core
	 * number, set by cores_check(): each one's function (N_FN, op
	 * TOK_KW_CORE) is the entry of a program of its own. */
	struct node *cores[4];
	uint32_t ncores;
	/* The #[thread] fns on a host with CAPS.threads (docs/threads.md §1),
	 * set by threads_check(): thread program K is threads[K - 1]'s. */
	struct node *threads[THREADS_MAX_PROGS];
	uint32_t nthreads;
	struct queue_name *queue_names; /* type identities shared by all thread lowerings */
	/* The priority levels each core block's program spawns tasks on (bit e
	 * for executor e), set by calls_check (cores_exec). */
	uint8_t core_levels[4];
	/* The statics rule's findings (docs/cores.md §3), set by calls_check()
	 * in p->a when there are core blocks: every static some program
	 * reaches, with the programs (bit k: core k) and its kind. */
	struct core_static *cstatics;
	uint32_t ncstatics;
};

/* A static as the statics rule sees it (docs/cores.md §3). */
struct core_static {
	struct decl *d;
	uint8_t progs;         /* bit k: the program of core k reaches it */
	uint8_t kind;          /* 0 static var or Pool, 1 a cell, sync or shared static, 2 immutable */
	uint8_t producers, consumers;  /* shared Spsc: the programs that push, that pop */
	uint8_t waiters;       /* shared Spsc: the programs that await pop (bit k) or push (bit k + 4) */
};

/* Session-local syntax cache for gyr lsp. Disabling releases all entries.
 * Hits count files reused since the cache was enabled. */
void module_cache_enable(int on);
uint32_t module_cache_hits(void);
/* Only for a throwaway load that stops before resolution. Cached
 * declarations suffice for import binding and target selection. */
void module_cache_discovery(int on);

/* Loads the root module from files (and, when imports are bound, every
 * module it uses), declares all items and binds imports. Errors go through
 * diag. std may be NULL. Returns 0, or -1 if an input cannot be read.
 * With no files the root module is empty, rooted in the current
 * directory, for program_add_module() to add to. */
int program_load(struct program *p, const char *const *files, int nfiles, const char *std);

/* The directory of the gyr.toml program_load() would find for input
 * (find_root's: the nearest at or above the input's directory), as a path
 * prefix into buf; 0 when there is none. The driver reads [target] from it
 * before loading, so that a project for a host or another family is
 * loaded once (docs/cache.md §8). */
int program_find_proj(const char *input, char *buf, size_t cap);

/* program_load(), with the [deps] of the project's gyr.toml resolved
 * first (docs/deps.md §1; deps.h). d NULL: [deps] is not read. */
struct deps_opts;
int program_load_deps(struct program *p, const char *const *files, int nfiles, const char *std,
		      const struct deps_opts *d);

/* Resolves all signatures and bodies. Call only if program_load() reported
 * no lex or parse errors (p->parse_errors == 0). */
void program_resolve(struct program *p);

/* Resolve a replacement function against the original file's imports and
 * the checked module's items. Returns 0 if its file cannot be found. */
int program_resolve_fn(struct program *p, struct node *old, struct node *fn);

/* A bare name in a pattern, including one whose first declaration in an
 * earlier alternative was a shorthand field or a slice rest. */
int is_binding_ident(const struct node *x);

/* Loads the module named by a dotted path (hal.devices.attiny85) as if a
 * file had imported it, and binds its imports. Call after program_load()
 * and before program_resolve(). Returns the module, or NULL if no
 * candidate directory holds one (nothing is reported). */
struct module *program_add_module(struct program *p, const char *dotted);

/* After program_load(): one more file of the root module, from text
 * registered under name (gyr test's harness, docs/tools.md §2.2); its
 * imports are bound, loading what they name. Returns its tree. */
struct node *program_add_root_text(struct program *p, const char *name, const char *text,
				   size_t len);
/* The same for module m (a shader engine's generated source, docs/shader.md §13). */
struct node *program_add_text(struct program *p, struct module *m, const char *name,
			      const char *text, size_t len);

/* Append a parsed or generated file to the module. */
struct src_file *module_add_file(struct module *m, struct node *root);

void program_free(struct program *p);

/* Known attributes; ATTR nodes get op = ATTR_x + 1 after resolution. */
#define ATTR_NAMES(X) \
	X(ACCEL, "accel") X(BENCH, "bench") X(C_CALLBACK, "c_callback") X(C_LEAF, "c_leaf") X(CHECKFREE, "checkfree") X(CLAIM, "claim") \
	X(COMPTIME, "comptime") X(DISPATCH, "dispatch") X(EMPTY, "empty") \
	X(EXECUTOR, "executor") X(FORMAT, "format") X(INTRINSIC, "intrinsic") X(ISR, "isr") \
	X(ISR_SAFE, "isr_safe") X(LINK, "link") X(LINK_NAME, "link_name") X(NAME, "name") X(NOINLINE, "noinline") X(POOL, "pool") X(RAM, "ram") X(RECURSIVE, "recursive") X(REFLECT, "reflect") \
	X(RESET, "reset") X(SECURE, "secure") X(SENSE, "sense") X(STACK_BOUND, "stack_bound") X(SYNC, "sync") X(TEST, "test") X(THREAD, "thread") \
	X(TRAP, "trap") X(WAKE, "wake")

enum attr_kind {
#define X(name, s) ATTR_##name,
	ATTR_NAMES(X)
#undef X
	ATTR__COUNT
};

struct decl *symtab_get(const struct symtab *t, const char *name);

/* Shared by module.c and resolve.c: reports name declared at sp, already
 * declared at first. */
void resolve_dup(const char *name, span sp, span first);

#endif
