#ifndef GYR_DRIVER_H
#define GYR_DRIVER_H

#include "arena.h"
#include <stdint.h>

/* Exit codes. */
enum {
	EXIT_OK = 0,
	EXIT_ERRORS = 1,  /* the input had errors (diagnostics were printed) */
	EXIT_USAGE = 2,   /* bad command line or unreadable input */
	EXIT_NOTYET = 3,  /* subcommand not implemented yet */
};

enum cmd {
	CMD_NONE,
	/* project and build */
	CMD_NEW,
	CMD_BUILD,
	CMD_PACKAGE,
	CMD_CHECK,
	CMD_RUN,
	CMD_TEST,
	CMD_FMT,
	CMD_DOC,
	CMD_LIB,
	CMD_API,
	CMD_CLEAN,
	/* analysis */
	CMD_SIZE,
	CMD_STACK,
	CMD_TIMING,
	CMD_BENCH,
	CMD_PROF,
	CMD_GPU,
	/* hardware and images */
	CMD_SIM,
	CMD_FLASH,
	CMD_DEBUG,
	CMD_SIGN,
	CMD_FUSE,
	CMD_CRYPTO,
	/* targets and interop */
	CMD_DEVICE,
	CMD_HOST,
	CMD_ANDROID,
	CMD_BINDGEN,
	CMD_LSP,
	/* compiler internals */
	CMD_LEX,
	CMD_PARSE,
	CMD_IR,
	CMD_CPARSE,
	CMD_LINK,
	CMD__COUNT
};

#define OPTS_MAX_INPUTS 64
#define OPTS_MAX_WASI 32     /* --wasi-dir and --wasi-env together */
#define OPTS_MAX_C 128       /* -I and -D of gyr cparse, each */
#define OPTS_MAX_LINK 160    /* gyr link's options that take a value (docs/link.md §8) */

struct program;

/* Checked gyr fmt output for a registered source file. */
int driver_format_text(uint32_t id, arena *a, char **out, size_t *outlen);

enum project_template {
	TEMPLATE_NONE, TEMPLATE_DESKTOP, TEMPLATE_GAME2D, TEMPLATE_MOBILE, TEMPLATE_MOBILE_GUI, TEMPLATE_GUI,
};

struct opts {
	enum cmd cmd;
	const char *target;  /* --target NAME (a device), NULL if not given */
	int exec;            /* --exec full|micro: 2, 1; 0 when not given (docs/exec.md §14.1) */
	int core_exec[4];    /* --exec N=full|micro, a core block's (docs/cores.md §2) */
	/* --exec NAME=full|micro: the block of a core the part names (docs/cores.md
	 * §2), at most 3 */
	char exec_named[3][16];
	int exec_named_v[3], nexec_named;
	const char *fallback_target; /* the part when neither --target nor gyr.toml names one
					(internal: gyr sim's attiny85) */
	int need_part;       /* internal: the command builds an image, so a program that
				names no part is one error, not a cascade (docs/flash.md §1) */
	const char *host;    /* --host NAME (an OS/ISA pair), NULL if not given */
	int host_native;     /* --host native (or a bare --host): driver_run set host */
	const char *output;  /* -o FILE, NULL if not given */
	const char *std;     /* --std DIR (standard library root), NULL if not given */
	const char *argv0;   /* how gyr was invoked, to find the std beside it */
	int ast;             /* --ast: gyr parse dumps the tree instead */
	int layout;          /* --layout: gyr check prints struct and enum layouts */
	int roots;           /* --roots: gyr check prints root summaries */
	int comptime;        /* --comptime: gyr check prints comptime values */
	int pins;            /* --pins: list pin assignments in the checked program */
	int manifest;        /* --manifest: gyr check prints the device table */
	int logs;            /* check: log table, run on Android: follow application logs */
	int aab, native_symbols, release_sign; /* Android package only */
	const char *android_device; /* run --device SERIAL or avd:NAME */
	int programs;        /* --programs: gyr check prints program bodies (docs/program.md §6) */
	const char *emit_shaders;
	int shaders;         /* --shaders: gyr check prints shaders' lane ASTs (docs/shader.md §6) */
	int cores;           /* --cores: gyr check prints the programs and their statics (docs/cores.md §7) */
	const char *after;   /* --after STAGE: gyr ir prints the IR after it */
	int verify;          /* --verify: gyr ir verifies after every stage */
	int verbose;         /* -v: the whole-program passes report what they did */
	const char *why;     /* --why FN: gyr size prints the chain keeping FN alive */
	int checks;          /* --checks: gyr size lists the checks that remain */
	int tasks;           /* --tasks: gyr size prints the task table */
	int events;          /* --events: gyr size prints each task's events (docs/exec.md §14.6) */
	int traps;           /* --traps: gyr size lists every trap site */
	int accel;           /* --accel: gyr size says what each accelerated trait resolved to (docs/accel.md §6) */
	int stacks;          /* --stacks: gyr size prints the data stacks (docs/stacks.md §6) */
	int mpu;             /* --mpu: gyr size prints the guards' region table (docs/security.md §7) */
	const char *script;  /* --script FILE: gyr sim's script (docs/sim.md §9.1) */
	const char *test_filter; /* --filter NAME: run one named test */
	int affected;        /* test --affected: skip unchanged passing suites */
	const char *until;   /* --until TIME: how long gyr sim runs */
	const char *vcd;     /* --vcd FILE: gyr sim writes the pin timeline ("-": stdout) */
	const char *regions; /* --regions FILE: gyr sim's write-hook side table */
	const char *rom;     /* --rom FILE: gyr sim's mask ROM, the part's MASK_ROM (docs/sim_esp.md §14) */
	int trace;           /* --trace: gyr sim prints every instruction */
	int disasm;          /* --disasm: gyr sim prints the image's disassembly */
	int debug;           /* --debug: gyr build writes the write hook's side table */
	int asm_;            /* --asm: gyr build prints the listing */
	int strip;           /* --strip: gyr build writes no PROG.elf (docs/debug.md §2) */
	int lib;             /* --lib: gyr build makes an archive and a header (docs/export.md §2) */
	/* gyr debug (docs/debug.md §7, §8) and gyr sim --gdb (§9) */
	int dump;            /* --dump: decode an ELF file (or a program's) */
	const char *line;    /* --line FILE:LINE: with --dump, that line's addresses */
	const char *regs;    /* --regs gdb|lldb: print the register helper */
	int decode;          /* --decode: REG=VALUE arguments, decoded by field */
	const char *debugger; /* --debugger gdb|lldb|PATH */
	const char *connect; /* --connect HOST:PORT: the gdb server to debug through */
	const char *printers; /* internal: gyr debug's pretty-printer file a host build writes (docs/debug.md §14.4) */
	int printers_lldb;   /* internal: in lldb's command language, not gdb's */
	const char *gdb;     /* --gdb PORT: gyr sim serves the GDB protocol on localhost:PORT */
	int gdb_fd;          /* internal: 1 + a socket already listening (gyr debug --sim) */
	const char *net;     /* --net fd:N|tap:NAME: gyr sim's network device's host (docs/sim_net.md §3) */
	int strict_timing;   /* --strict-timing: an ISR over its budget is an error */
	int strict_events;   /* --strict-events: an unchecked wait is an error */
	int profile;         /* --profile: gyr sim times every call */
	int xip;             /* --xip: and prints the XIP bound's line (docs/stack.md §10.2) */
	int sim;             /* --sim (and gyr sim PROG.gyr): an image for the simulator, whose
				fn main may return (docs/avr.md §3) */
	const char *port;    /* --port PATH: gyr flash's serial port (else $GYR_PORT) */
	const char *programmer; /* --programmer NAME: stk500v1 or micronucleus */
	const char *probe;   /* --probe PATH: the CMSIS-DAP probe's device file (docs/flash.md §10.1) */
	const char *drive;   /* --drive PATH: gyr flash's UF2 drive (else $GYR_DRIVE, else found) */
	const char *wake;    /* --wake NAME: a host program's wake source (docs/os.md §3.4) */
	const char *shader_engine; /* --shader-engine NAME: in place of [shader] engine (docs/shader.md §11.1) */
	const char *baud;    /* --baud N: the monitor's rate, when the log table names none */
	int dry_run;         /* --dry-run: gyr flash says what it would write, writes nothing */
	int monitor;         /* --monitor: gyr flash decodes the deferred log from the port */
	const char *bootloader; /* --bootloader none|micronucleus: gyr sim starts the image from
				   reset, or behind the micronucleus model (docs/sim.md §12) */
	const char *log;     /* --log FILE: gyr sim writes the decoded log as the monitor does */
	const char *capture; /* --capture FILE: and the log's bytes as they came, a capture for --monitor */
	int frames;          /* --frames: the log's stream is std.bytes frames (docs/fmt.md §6.1) */
	const char *machine; /* --machine FILE: gyr sim runs the Cortex-M simulator on this machine
				record (docs/sim_cm.md §2) */
	const char *project; /* the project directory an input named (its name names the image) */
	int on_device;       /* --on-device: gyr test on hardware (not in Phase 1) */
	const char *driver;  /* --driver NAME|DIR: gyr size measures a driver (docs/drivers.md §4) */
	const char *format; /* doc or package --format */
	int doc_all, doc_test;
	const char *targets, *compare;
	int doc_private;     /* doc --private: include non-public items */
	int fmt_check;       /* --check: gyr fmt changes nothing, names what it would */
	int no_lock;         /* internal: gyr lsp's checks write no gyr.lock (docs/lsp.md §4) */
	int locked;          /* --locked: refuse a dependency gyr.lock does not record (docs/deps.md §5) */
	int cache;           /* --cache: print what the cache gave each module (docs/cache.md §6) */
	int no_cache;        /* --no-cache: neither read nor write .gyr/cache (docs/cache.md §1) */
	int prune;           /* clean --prune: only what GYR_CACHE_MAX and GYR_CACHE_DAYS do not keep */
	const char *key;     /* --key KEY.pem: gyr crypto's RSA key (docs/crypto.md §8) */
	const char *salt;    /* --salt HEX: its PSS salt, instead of 32 random bytes */
	int secure;          /* --secure: gyr build, flash sign ESP images for Secure Boot V2 (docs/esp.md §13) */
	/* gyr fuse (docs/esp.md §14) */
	int fuse_read;       /* --read: the eFuse read and decoded */
	int fuse_table;      /* --table: the manifest's eFuse table */
	const char *from;    /* --from DUMP: the eFuse from a dump, not a board */
	const char *block;   /* --block BLOCK_KEYk: secure_boot_digestN's key block */
	int deps;            /* --deps: gyr check prints the dependency table (docs/deps.md §6) */
	/* gyr cparse (docs/cparse.md §7) */
	const char *c_dirs[OPTS_MAX_C];  /* -I DIR, in order */
	int nc_dirs;
	const char *c_defs[OPTS_MAX_C];  /* -D NAME or NAME=VALUE */
	int nc_defs;
	const char *abi;     /* --abi NAME: the C ABI when no part's manifest says it */
	int pp_only;         /* -E: print the preprocessed tokens */
	int skipped;         /* --skipped: print the skipped list and the summary only */
	int asserts;         /* --asserts: print the layouts as _Static_assert lines */
	int report;          /* --report: gyr bindgen prints its report only (docs/bindgen.md §2) */
	/* gyr link (docs/link.md §8): --isa, --flash, --data, --bss, --want,
	 * --define, --word, --ram-section, --flash-out, --data-out with their
	 * values, in order */
	const char *link_key[OPTS_MAX_LINK], *link_val[OPTS_MAX_LINK];
	int nlink;
	int map;             /* --map: gyr link, gyr build print the link map (docs/link.md §8) */
	int unsafe;          /* --unsafe: gyr size lists every escape hatch (docs/cabi.md §8) */
	/* Phase 4 host & tooling flags (docs/host.md) */
	int check_roots;     /* --check-roots: enforce root proofs on host targets */
	int statics;         /* --statics: gyr run prints the statics' final bytes (docs/host.md §10) */
	int release, bundle; /* host build: speed profile and asset directory */
	int opt, wasm_scalar; /* optimization profile override, WebAssembly without SIMD */
	struct {
		const char *value;
		int env;
	} wasi[OPTS_MAX_WASI]; /* runtime grants, never part of the compiled image */
	int nwasi;
	int wasm_import_memory, wasm_initial_pages, wasm_max_pages;
	enum project_template project_template; /* new --template */
	int watch;           /* --watch: re-run on file changes */
	const char *check_regression; /* bench: allowed slowdown in percent */
	int diff;            /* --diff: gyr bench against the last run (docs/tools.md §2.9) */
	const char *runs;    /* --runs N: gyr bench's runs per bench, over [bench] runs */
	int json;            /* --json: machine-readable output */
	int flame;           /* --flame: emit folded flamegraph stacks */
	/* gyr prof (docs/prof.md §1) */
	const char *source;  /* --source timer|perf */
	const char *event;   /* --event cycles|cpu-clock */
	const char *rate;    /* --rate HZ */
	const char *samples; /* --samples FILE: no run, the samples from FILE */
	int raw;             /* --raw: the image's sample lines as they came */
	int prof_image;      /* --prof: gyr build makes a profiling image (docs/prof.md §1.1) */
	int gpu_debug;       /* run/build --gpu-debug: validate GPU calls */
	int prof_gpu;        /* gyr prof --gpu: the frame timestamps (docs/gpu.md §7) */
	const char *shader;  /* --shader NAME: shader entry / target */
	int no_root_check;   /* --no-root-check: test-only: root inference reports none of its
			      * rules' errors (docs/host.md §13.3) */
	int dashdash;        /* 1 + the number of inputs before "--"; 0: no "--" (gyr run's
			      * program arguments follow it, docs/host.md §10) */
	const char *identity; /* sign --identity NAME: refused, not in Phase 4 */
	/* internal: gyr test's, run on the loaded program before it is
	 * resolved (it adds the harness, docs/tools.md §2.2) */
	void (*load_hook)(struct program *p, void *ctx);
	void *hook_ctx;
	/* LSP diagnostics only. Stop before resolution on a known clean graph. */
	int (*reuse_check)(void *ctx, const struct program *p);
	/* test and bench take arbitrarily many paths as one suite or tree. */
	int nsuite_paths;
	const char **suite_paths;
	int ninputs;
	const char *inputs[OPTS_MAX_INPUTS];
};

/* Name of a subcommand, and the reverse lookup (CMD_NONE if unknown). */
const char *cmd_name(enum cmd c);
enum cmd cmd_lookup(const char *name);

/* Runs the subcommand described by o; returns the process exit code. */
int driver_run(const struct opts *o);

/* The front end as gyr check runs it, without its dumps (docs/lsp.md
 * §4): program_load() into p (its result in *loaded), then every stage
 * while the one before reported nothing; 1 when all ran clean. The
 * caller frees p (program_free, types_reset). */
int driver_front_end(const struct opts *o, struct program *p, int *loaded);

/* After a front end that reported nothing: the errors only the lowering
 * can give, reported against the source (gyr check, gyr lsp). */
void driver_check_lower(const struct opts *o, struct program *p);
/* The standard library's directory: --std, $GYR_STD or beside the binary;
 * NULL when none is found. */
const char *driver_std_dir(const struct opts *o);
/* The Cortex-M simulator's machine for a part's manifest (docs/sim_rp2.md
 * §2): 0, or -1 after reporting. (The fake target of test/unit/test_dap.c.) */
struct manifest;
struct cm_machine;
int driver_cm_machine(const struct manifest *mf, struct cm_machine *m);

/* Visit the .gyr files below dir in path order, skipping hidden entries.
 * Reports directory errors and returns -1 on failure. */
int driver_each_source(const char *dir, const char *cmd, void (*visit)(const char *, void *), void *ctx);

/* Subcommands. Each returns a process exit code. */
int cmd_new(const struct opts *o);
int cmd_build(const struct opts *o);
int cmd_check(const struct opts *o);
int cmd_clean(const struct opts *o);
int cmd_run(const struct opts *o);
int cmd_test(const struct opts *o);
int cmd_fmt(const struct opts *o);
int cmd_doc(const struct opts *o);
int cmd_size(const struct opts *o);
int cmd_stack(const struct opts *o);
int cmd_timing(const struct opts *o);
int cmd_bench(const struct opts *o);
int cmd_prof(const struct opts *o);
int cmd_sim(const struct opts *o);
int cmd_flash(const struct opts *o);
int cmd_debug(const struct opts *o);
int cmd_sign(const struct opts *o);
int cmd_fuse(const struct opts *o);
int cmd_crypto(const struct opts *o);   /* crypto.c */
int cmd_device(const struct opts *o);
int cmd_host(const struct opts *o);
int cmd_bindgen(const struct opts *o);
int cmd_lsp(const struct opts *o);
int cmd_lex(const struct opts *o);
int cmd_parse(const struct opts *o);
int cmd_ir(const struct opts *o);
int cmd_cparse(const struct opts *o);
int cmd_link(const struct opts *o);     /* link_cmd.c */

#endif
