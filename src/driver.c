#define _XOPEN_SOURCE 700  /* realpath */
#define _DARWIN_C_SOURCE   /* macOS: mkdtemp, which POSIX puts in stdlib.h */

#include "driver.h"
#include "library.h"
#include "cache.h"
#include "accel.h"
#include "guard.h"
#include "ast.h"
#include "flash.h"
#include "fmt.h"
#include "async.h"
#include "events.h"
#include "avr.h"
#include "comptime.h"
#include "deps.h"
#include "blobs.h"
#include "cabi.h"
#include "export.h"
#include "flash_esp.h"
#include "modreq.h"
#include "diag.h"
#include "elf.h"
#include "gdbstub.h"
#include "intern.h"
#include "ir.h"
#include "lex.h"
#include "calls.h"
#include "values.h"
#include "cores.h"
#include "simd.h"
#include "vectorize.h"
#include "stacks.h"
#include "host.h"
#include "host_dbg.h"
#include "ios.h"
#include "android.h"
#include "mobile.h"
#include "a64.h"
#include "x64.h"
#include "wasm.h"
#include "elf64.h"
#include "macho.h"
#include "pe.h"
#include "sign.h"
#include "manifest.h"
#include "opt.h"
#include "opt_speed.h"
#include "path.h"
#include "loaded.h"
#include "power.h"
#include "prof.h"
#include "program.h"
#include "shader.h"
#include "x64_enc.h"
#include "contract.h"
#include "resolve.h"
#include "roots.h"
#include "sim_avr.h"
#include "sim_cm.h"
#include "sim_rv32.h"
#include "stack.h"
#include "threads.h"
#include "thumb.h"
#include "uf2.h"
#include "dap.h"
#include "types.h"

#include <inttypes.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <dirent.h>
#include <errno.h>
#include <poll.h>
#include <signal.h>
#include <time.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* The shell a container command runs under: on Windows the sh on PATH (Git
 * for Windows', MSYS2's). */
#ifdef _WIN32
#define GYR_SH "sh"
#else
#define GYR_SH "/bin/sh"
#endif

/* Run the bundled tools like user projects, including native backend
 * selection and argument passing. Their installation may be read-only. */
static int cmd_gpu(const struct opts *o)
{
	int info = o->ninputs == 1 && !strcmp(o->inputs[0], "info");
	int inspect = (o->ninputs == 2 || (o->ninputs == 4 && !strcmp(o->inputs[2], "--headless"))) &&
		      !strcmp(o->inputs[0], "inspect");
	if ((!info && !inspect) || o->dashdash || o->target) {
		error_plain("gpu: expected 'gyr gpu info [--shader-engine ENGINE]' or "
			    "'gyr gpu inspect TRACE [--headless PNG]'");
		return EXIT_USAGE;
	}
	const char *std = driver_std_dir(o);
	char path[4096], lib[4096];
	if (inspect) {
		if (deps_lib_dir(std, lib, sizeof lib) ||
		    snprintf(path, sizeof path, "%s/gpu_inspector", lib) >= (int)sizeof path) {
			error_plain("gpu inspect: cannot locate bundled libraries, set GYR_LIB");
			return EXIT_USAGE;
		}
	} else if (!std || !*std || snprintf(path, sizeof path, "%s/gpu/info/main.gyr", std) >= (int)sizeof path) {
		error_plain("gpu info: cannot locate the standard library, give --std DIR");
		return EXIT_USAGE;
	}
	struct opts d = *o;
	d.cmd = CMD_RUN;
	d.inputs[0] = path;
	d.no_cache = 1;
	return driver_run(&d);
}

typedef int (*cmd_fn)(const struct opts *);

static const struct {
	const char *name;
	cmd_fn fn;
} cmds[CMD__COUNT] = {
	[CMD_NONE] = {"", NULL},
	[CMD_NEW] = {"new", cmd_new},
	[CMD_BUILD] = {"build", cmd_build},
	[CMD_PACKAGE] = {"package", cmd_build},
	[CMD_CHECK] = {"check", cmd_check},
	[CMD_RUN] = {"run", cmd_run},
	[CMD_GPU] = {"gpu", cmd_gpu},
	[CMD_TEST] = {"test", cmd_test},
	[CMD_FMT] = {"fmt", cmd_fmt},
	[CMD_LIB] = {"lib", cmd_lib},
	[CMD_API] = {"api", cmd_api},
	[CMD_DOC] = {"doc", cmd_doc},
	[CMD_CLEAN] = {"clean", cmd_clean},
	[CMD_SIZE] = {"size", cmd_size},
	[CMD_STACK] = {"stack", cmd_stack},
	[CMD_TIMING] = {"timing", cmd_timing},
	[CMD_BENCH] = {"bench", cmd_bench},
	[CMD_PROF] = {"prof", cmd_prof},
	[CMD_SIM] = {"sim", cmd_sim},
	[CMD_FLASH] = {"flash", cmd_flash},
	[CMD_DEBUG] = {"debug", cmd_debug},
	[CMD_SIGN] = {"sign", cmd_sign},
	[CMD_FUSE] = {"fuse", cmd_fuse},
	[CMD_CRYPTO] = {"crypto", cmd_crypto},
	[CMD_DEVICE] = {"device", cmd_device},
	[CMD_HOST] = {"host", cmd_host},
	[CMD_ANDROID] = {"android", cmd_android},
	[CMD_BINDGEN] = {"bindgen", cmd_bindgen},
	[CMD_LSP] = {"lsp", cmd_lsp},
	[CMD_LEX] = {"lex", cmd_lex},
	[CMD_PARSE] = {"parse", cmd_parse},
	[CMD_IR] = {"ir", cmd_ir},
	[CMD_CPARSE] = {"cparse", cmd_cparse},
	[CMD_LINK] = {"link", cmd_link},
};

const char *cmd_name(enum cmd c)
{
	return (c > CMD_NONE && c < CMD__COUNT) ? cmds[c].name : "?";
}

enum cmd cmd_lookup(const char *name)
{
	for (int c = CMD_NONE + 1; c < CMD__COUNT; c++)
		if (strcmp(cmds[c].name, name) == 0)
			return (enum cmd)c;
	return CMD_NONE;
}

/* A project directory as an input (gyr flash test/hw/attiny85/blink):
 * its src/main.gyr, which makes src/ the root module (docs/flash.md §1);
 * the directory's name names the image. */
static char project_main[OPTS_MAX_INPUTS][4200];

int driver_run(const struct opts *o)
{
	if (o->cmd <= CMD_NONE || o->cmd >= CMD__COUNT)
		return EXIT_USAGE;
	struct opts d = *o;
	if (d.cmd == CMD_BUILD || d.cmd == CMD_RUN || d.cmd == CMD_PACKAGE) {
		if (d.dry_run) {
			error_plain("%s: --dry-run is for flash and fuse; use gyr check to check a project", cmd_name(d.cmd));
			return EXIT_USAGE;
		}
		if (d.identity) {
			error_plain("%s: --identity is not supported. Use GYR_ANDROID_KEYSTORE for Android "
				    "(docs/android.md) or GYR_IOS_TEAM for iOS (docs/ios.md)", cmd_name(d.cmd));
			return EXIT_USAGE;
		}
	}
	/* Mobile and WebAssembly are host targets with a --target spelling. */
	if (!d.host && (host_wasm_name(d.target) || host_mobile_name(d.target))) {
		d.host = d.target;
		d.target = NULL;
	}
	if (host_wasm_name(d.host))
		d.host = host_wasm_name(d.host);
	if (host_mobile_name(d.host))
		d.host = host_mobile_name(d.host);
	if (d.cmd == CMD_NEW) {
		if (!d.host && !d.target && (d.project_template == TEMPLATE_MOBILE ||
		    d.project_template == TEMPLATE_MOBILE_GUI || d.project_template == TEMPLATE_GUI))
			d.host = "ios-sim-aarch64";
		if (host_mobile_name(d.host) && !d.project_template)
			d.project_template = TEMPLATE_MOBILE;
	}
	if (d.cmd == CMD_PACKAGE) {
		if (d.target || (d.host && strcmp(d.host, "ios-aarch64") && !host_android_name(d.host)) ||
		    d.lib || d.asm_ || d.prof_image) {
			error_plain("package: expected an iOS device app or Android app "
				    "(--target ios-aarch64, android-aarch64 or android-x86_64)");
			return EXIT_USAGE;
		}
		d.bundle = 1;
		if (!d.opt)
			d.opt = 2;
	}
	/* --host native, or a bare --host: the machine gyr runs on */
	if (d.host && !strcmp(d.host, "native")) {
		d.host = host_native_name();
		d.host_native = 1;
		if (!d.host) {
			error_plain("--host native: no host manifest describes this machine (gyr host "
				    "list names the hosts)");
			diag_summary();
			return EXIT_USAGE;
		}
	}
	/* gyr run, build or check without a path in a project's directory: the
	 * project (gyr test already looks under .) */
	struct stat pst;
	if (((d.ninputs == 0 && !d.dashdash) || (d.cmd == CMD_RUN && d.dashdash == 1)) &&
	    (o->cmd == CMD_RUN || o->cmd == CMD_BUILD || o->cmd == CMD_PACKAGE || o->cmd == CMD_CHECK) &&
	    stat("gyr.toml", &pst) == 0 && stat("src/main.gyr", &pst) == 0) {
		if (d.ninputs == OPTS_MAX_INPUTS) {
			error_plain("run: project and arguments exceed OPTS_MAX_INPUTS = %d", OPTS_MAX_INPUTS);
			return EXIT_USAGE;
		}
		if (d.dashdash) {
			memmove(d.inputs + 1, d.inputs, (size_t)d.ninputs * sizeof d.inputs[0]);
			d.dashdash++;
		}
		d.inputs[0] = ".";
		d.ninputs++;
	}
	for (int k = 0; k < d.ninputs; k++) {
		struct stat st;
		const char *in = d.inputs[k];
		if (o->cmd == CMD_GPU || o->cmd == CMD_ANDROID || (o->cmd == CMD_RUN && k > 0) || o->cmd == CMD_SIGN || o->cmd == CMD_NEW)
			/* the program's arguments, a file, a new project's name */
			continue;
		if (o->cmd == CMD_LEX || o->cmd == CMD_PARSE || o->cmd == CMD_TEST || o->cmd == CMD_BENCH ||
		    o->cmd == CMD_FMT || o->cmd == CMD_DOC || o->cmd == CMD_LIB ||
		    o->cmd == CMD_API || (o->cmd == CMD_SIZE && o->lib) ||
		    o->cmd == CMD_CPARSE || o->cmd == CMD_LINK ||
		    o->cmd == CMD_CLEAN || stat(in, &st) != 0 || !S_ISDIR(st.st_mode))
			continue;
		if (o->cmd == CMD_FLASH && esp_cmd_is_project(in) && !esp_cmd_project_builds(in))
			continue;   /* an ESP part's project: esp_cmd.c reads it (docs/esp.md §9) */
		size_t n = strlen(in);
		while (n > 1 && in[n - 1] == '/')
			n--;
		snprintf(project_main[k], sizeof project_main[k], "%.*s/src/main.gyr", (int)n, in);
		if (stat(project_main[k], &st) != 0) {
			error_plain("%.*s is a directory without src/main.gyr, not a project", (int)n, in);
			diag_summary();
			return EXIT_USAGE;
		}
		d.inputs[k] = project_main[k];
		if (!d.project)
			d.project = in;
	}
	/* Keep the device IPA default for Simulator projects. An Android
	 * project packages for the same ABI it runs on. */
	if (d.cmd == CMD_PACKAGE && !d.host) {
		char proj[1024], host[64] = "";
		struct program pre = {0};
		if (d.ninputs && program_find_proj(d.inputs[0], proj, sizeof proj)) {
			pre.toml = 1;
			pre.proj = proj;
			ct_toml_host(&pre, host, sizeof host);
		}
		d.host = host_android_name(host);
		if (!d.host)
			d.host = "ios-aarch64";
	}
	/* The commands that make an image need a part (docs/flash.md §1). */
	if (d.cmd == CMD_PACKAGE) {
		if ((d.format || d.native_symbols) && !host_android_name(d.host)) {
			error_plain("package: --format and --native-symbols require an Android target");
			return EXIT_USAGE;
		}
		if (d.format && strcmp(d.format, "apk") && strcmp(d.format, "aab")) {
			error_plain("package: --format expects apk or aab");
			return EXIT_USAGE;
		}
		d.aab = d.format && !strcmp(d.format, "aab");
		if (d.release_sign && host_android_name(d.host))
			d.native_symbols = 1;
	} else if (d.format && d.cmd != CMD_DOC) {
		error_plain("--format is for package or doc");
		return EXIT_USAGE;
	}
	d.need_part = o->cmd == CMD_BUILD || o->cmd == CMD_PACKAGE || o->cmd == CMD_FLASH || o->cmd == CMD_STACK ||
		      o->cmd == CMD_TIMING || (o->cmd == CMD_SIZE && !o->why && !o->checks &&
					       !o->tasks && !o->traps && !o->stacks && !o->events);
	return cmds[o->cmd].fn(&d);
}

/* Subcommands that later milestones fill in. */

static int not_yet(const struct opts *o)
{
	fprintf(stderr, "gyr: '%s' is not implemented yet\n", cmd_name(o->cmd));
	return EXIT_NOTYET;
}

/* gyr lex: one token per line, KIND text @line:col. NEWLINE prints its
 * text as \\n and EOF prints none. */
int cmd_lex(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("lex: no input files");
		return EXIT_USAGE;
	}
	for (int k = 0; k < o->ninputs; k++) {
		int file = diag_load_file(o->inputs[k]);
		if (file < 0)
			return EXIT_USAGE;
		const struct source_file *f = diag_file((uint32_t)file);
		uint32_t n;
		arena a = {0};
		struct token *toks = lex(&a, (uint32_t)file, &n);
		for (uint32_t t = 0; t < n; t++) {
			uint32_t line, col;
			span sp = toks[t].sp;
			diag_line_col(sp.file, sp.start, &line, &col);
			fputs(tok_name(toks[t].kind), stdout);
			if (toks[t].kind == TOK_NEWLINE)
				fputs(" \\n", stdout);
			else if (sp.end > sp.start)
				printf(" %.*s", (int)(sp.end - sp.start), f->text + sp.start);
			printf(" @%u:%u\n", line, col);
		}
		arena_free(&a);
	}
	fflush(stdout);
	diag_summary();
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* gyr parse: parses each file and prints it back as Gyr source, or with
 * --ast as the syntax tree. Nothing is printed for a file with errors. A
 * file with lexical errors is still parsed, so its syntax errors are
 * reported too; the parser stays quiet at the lexer's ERROR tokens. */
int cmd_parse(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("parse: no input files");
		return EXIT_USAGE;
	}
	for (int k = 0; k < o->ninputs; k++) {
		int file = diag_load_file(o->inputs[k]);
		if (file < 0)
			return EXIT_USAGE;
		int before = diag_error_count();
		uint32_t n;
		arena a = {0};
		struct token *toks = lex(&a, (uint32_t)file, &n);
		{
			intern_table names;
			intern_init(&names);
			struct node *root = parse_file(&a, &names, (uint32_t)file, toks, n);
			if (diag_error_count() == before) {
				size_t len;
				char *s = o->ast ? ast_dump(&a, root, &len) : ast_print(&a, root, &len);
				fwrite(s, 1, len, stdout);
			}
			intern_free(&names);
		}
		arena_free(&a);
	}
	fflush(stdout);
	diag_summary();
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* The standard library that ships with the binary: std/ beside it, or
 * one level up (a meson build directory such as build/gyr), or
 * ../share/gyr/std for an installed one (meson install). NULL if none
 * is there. */
static const char *default_std(const char *argv0)
{
	static char found[4096];
#ifdef _WIN32
	/* the module's own path: argv[0] is as typed (cmd.exe's "gyr", a
	 * path without its .exe) */
	char self[4096];
	(void)argv0;
	if (gyr_exe_path(self, sizeof self) != 0)
		return NULL;
	char *exe = realpath(self, NULL);
#else
	char self[4096];
	if (!argv0 || !*argv0)
		return NULL;
	if (!strchr(argv0, '/')) {
		if (!path_executable(argv0, self, sizeof self))
			return NULL;
		argv0 = self;
	}
	char *exe = realpath(argv0, NULL);
#endif
	if (!exe)
		return NULL;
	char *slash = strrchr(exe, '/');
	*slash = '\0';
	static const char *const rel[] = {"/std", "/../std", "/../share/gyr/std"};
	const char *r = NULL;
	for (size_t i = 0; i < sizeof rel / sizeof rel[0] && !r; i++) {
		char probe[4200];
		struct stat st;
		snprintf(probe, sizeof probe, "%s%s/hal", exe, rel[i]);
		if (stat(probe, &st) == 0 && S_ISDIR(st.st_mode)) {
			snprintf(found, sizeof found, "%s%s", exe, rel[i]);
			r = found;
		}
	}
	free(exe);
	return r;
}

/* Does the root module declare `async fn main`? */
/* Bit 0: async fn main of the root module; bit N: a core block of the
 * item form for core N (docs/cores.md §1), whose program runs an
 * executor; 0. */
static int has_async_main(const struct program *p)
{
	int core = 0;
	/* an async #[thread] fn runs an executor of its own (docs/threads.md
	 * §2): bit 5, whatever its module */
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k];
				/* before resolution: the attribute by its name */
				for (uint32_t j = 0; x->kind == N_FN && (x->flags & NF_ASYNC) && x->attrs &&
				     j < x->attrs->n; j++)
					if (x->attrs->list[j]->name && !strcmp(x->attrs->list[j]->name, "thread"))
						core |= 32;
			}
		}
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strcmp(p->mods[i]->name, "main") != 0)
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k];
				if (x->kind == N_FN && x->name && !strcmp(x->name, "main") &&
				    (x->flags & NF_ASYNC))
					core |= 1;
				if (x->kind == N_FN && x->op == TOK_KW_CORE && (x->flags & NF_ASYNC)) {
					/* its name is core.NAME; a name the part refuses
					 * later counts as some core's */
					const char *s = x->name && !strncmp(x->name, "core.", 5) ? x->name + 5 : "";
					int n = cores_number(s, strlen(s));
					core |= n >= 1 && n <= 3 ? 1 << n : 16;
				}
			}
		}
		return core;
	}
	return 0;
}

/* The priority executors the program's tasks name (docs/exec.md §15): bit
 * 1 for #[executor(priority = high)], bit 2 for mid, on an async fn of a
 * module that is not the standard library's. What is malformed sets no
 * bit; calls_check reports it. */
static int exec_levels_of(const struct program *p)
{
	int bits = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (p->mods[i]->std)
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k];
				if (x->kind != N_FN || !(x->flags & NF_ASYNC) || !x->attrs)
					continue;
				for (uint32_t j = 0; j < x->attrs->n; j++) {
					const struct node *a = x->attrs->list[j];
					const struct node *v = a->name && !strcmp(a->name, "executor") &&
						a->n == 1 && a->list[0]->kind == N_NAMED_ARG &&
						a->list[0]->name && !strcmp(a->list[0]->name, "priority")
						? a->list[0]->a : NULL;
					if (v && v->kind == N_IDENT && v->name)
						bits |= !strcmp(v->name, "high") ? 2 : !strcmp(v->name, "mid") ? 4 : 0;
				}
			}
		}
	}
	return bits;
}

/* Is a device manifest loaded (--target, or a hal.devices module some
 * file imports)? */
static int has_device(const struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		if (!strncmp(p->mods[i]->name, "hal.devices.", 12))
			return 1;
	return 0;
}

/* The part a `use hal.devices.NAME…` names (NAME, interned), or NULL. */
static const char *use_part(const struct node *u)
{
	const struct node *t = u->kind == N_USE ? u->a : NULL;
	if (!t || t->kind != N_USE_TREE || t->n < 3)
		return NULL;
	if (!t->list[0]->name || !t->list[1]->name || strcmp(t->list[0]->name, "hal") ||
	    strcmp(t->list[1]->name, "devices"))
		return NULL;
	return t->list[2]->name;
}

/* Does the use tree t, under the dotted prefix pre, name module want? */
static int tree_names(const struct node *t, const char *pre, const char *want, int depth)
{
	char path[512];
	snprintf(path, sizeof path, "%s", pre);
	for (uint32_t i = 0; t && i < t->n; i++)
		if (t->list[i]->name)
			snprintf(path + strlen(path), sizeof path - strlen(path), "%s%s",
				 path[0] ? "." : "", t->list[i]->name);
	if (!strcmp(path, want))
		return 1;
	const struct node *g = t ? t->a : NULL;
	for (uint32_t i = 0; g && depth < 32 && i < g->n; i++)
		if (tree_names(g->list[i], path, want, depth + 1))
			return 1;
	return 0;
}

/* Where the program brings module name in: its root module's `use`, or
 * `async fn main` for the executor; NULL when it comes in through
 * another library. */
static const struct node *root_cause(const struct program *p, const char *name)
{
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strcmp(p->mods[i]->name, "main") != 0)
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k];
				if (x->kind == N_USE && tree_names(x->a, "", name, 0))
					return x;
				if ((!strcmp(name, "exec.micro") || !strcmp(name, "exec.full")) &&
				    x->kind == N_FN && x->name && !strcmp(x->name, "main"))
					return x;
			}
		}
	}
	return NULL;
}

/* A library written for one part names it (`use hal.devices.attiny85…`,
 * docs/exec.md §7). Loaded into a program for another part, it is one
 * error that names both, and nothing is resolved (its registers would only
 * be a cascade of undefined names). The program's part is --target's, else
 * the one the root module uses. Returns the errors. */
static int part_mismatch(struct program *p, const char *target)
{
	const char *dev = target;
	for (uint32_t i = 0; i < p->nmods && !dev; i++) {
		if (strcmp(p->mods[i]->name, "main") != 0)
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles && !dev; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n && !dev; k++)
				dev = use_part(root->list[k]);
		}
	}
	if (!dev)
		return 0;
	int errors = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		const struct module *m = p->mods[i];
		if (!strcmp(m->name, "main") || !strncmp(m->name, "hal.devices.", 12))
			continue;
		for (uint32_t fi = 0; fi < m->nfiles; fi++) {
			const struct node *root = m->files[fi].root;
			const struct node *bad = NULL;
			const char *part = NULL;
			for (uint32_t k = 0; root && k < root->n && !bad; k++)
				if ((part = use_part(root->list[k])) && strcmp(part, dev) != 0)
					bad = root->list[k];
			if (bad) {
				const struct node *at = root_cause(p, m->name);
				error_at(at ? (at->kind == N_FN ? at->nsp : at->sp) : bad->sp, "module %s is written for the %s (it uses "
					 "hal.devices.%s), and the program's device is the %s", m->name, part,
					 part, dev);
				if (at)
					note_at(bad->sp, "%s names its part here", m->name);
				errors++;
				break;
			}
		}
	}
	return errors;
}

/* The address width of the program's part (docs/thumb.md §2): 4 bytes when
 * its device module's DEVICE names an Arm architecture (`arch: Arch.ArmV6m`),
 * else 2. Read from the syntax, before the type checker needs it. */
static unsigned device_ptr_size(const struct program *p, const char *target)
{
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strncmp(p->mods[i]->name, "hal.devices.", 12) != 0 ||
		    (target && strcmp(p->mods[i]->name + 12, target) != 0))
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k], *lit = x->c;
				if (x->kind != N_BINDING || !x->a || !x->a->name ||
				    strcmp(x->a->name, "DEVICE") || !lit || lit->kind != N_STRUCT_LIT)
					continue;
				for (uint32_t f = 0; f < lit->n; f++) {
					const struct node *fi2 = lit->list[f];
					if (fi2->kind == N_FIELD_INIT && fi2->name && !strcmp(fi2->name, "arch") &&
					    fi2->a && fi2->a->kind == N_MEMBER && fi2->a->name)
						return strncmp(fi2->a->name, "Arm", 3) && strncmp(fi2->a->name, "Rv32", 4)
							? 2 : 4;
				}
			}
		}
	}
	return 2;
}

/* The cores a manifest names (CORES, docs/manifest.md §25) and the
 * executor each section states, read from its tree before anything is
 * resolved: `Core { name: "lp", ..., exec: Exec.Micro, ... }`. Leaves
 * program.core_names NULL for a part that numbers its cores. */
static void device_core_names(struct program *p)
{
	memset(p->core_names, 0, sizeof p->core_names);
	memset(p->core_exec_default, 0, sizeof p->core_exec_default);
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strncmp(p->mods[i]->name, "hal.devices.", 12) != 0)
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k], *arr = x->c;
				if (x->kind != N_BINDING || !x->a || !x->a->name || strcmp(x->a->name, "CORES") ||
				    !arr || arr->kind != N_ARRAY)
					continue;
				for (uint32_t e = 0; e < arr->n && e < 4; e++) {
					const struct node *lit = arr->list[e];
					for (uint32_t f = 0; lit->kind == N_STRUCT_LIT && f < lit->n; f++) {
						const struct node *fi2 = lit->list[f];
						if (fi2->kind != N_FIELD_INIT || !fi2->name || !fi2->a)
							continue;
						if (!strcmp(fi2->name, "name") && fi2->a->kind == N_STRING) {
							const struct source_file *sf = diag_file(fi2->a->sp.file);
							uint32_t a = fi2->a->sp.start + 1, b = fi2->a->sp.end;
							if (b > a + 1 && b <= sf->len)
								p->core_names[e] = intern(&p->names, sf->text + a, b - 1 - a);
						}
						if (!strcmp(fi2->name, "exec") && fi2->a->kind == N_MEMBER && fi2->a->name)
							p->core_exec_default[e] = !strcmp(fi2->a->name, "Full") ? CFG_EXEC_FULL
								: CFG_EXEC_MICRO;
					}
				}
			}
		}
	}
	cores_set_names(p->core_names);
}

/* Does async fn main run on the full executor when nothing says which
 * (docs/exec.md §14.1)? The manifest's `EXEC: Exec = Exec.Micro` or
 * `Exec.Full` when it states one, else whether its CAPS claims datastacks
 * (`CAPS: Caps = Caps { …, datastacks: true, … }`). Read from its tree
 * before anything is resolved. */
static int device_default_full(const struct program *p)
{
	int stated = -1, ds = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strncmp(p->mods[i]->name, "hal.devices.", 12) != 0)
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k], *lit = x->c;
				if (x->kind == N_BINDING && x->a && x->a->name && !strcmp(x->a->name, "EXEC") &&
				    lit && lit->kind == N_MEMBER && lit->name)
					stated = !strcmp(lit->name, "Full") ? 1 : 0;
				if (x->kind != N_BINDING || !x->a || !x->a->name ||
				    strcmp(x->a->name, "CAPS") || !lit || lit->kind != N_STRUCT_LIT)
					continue;
				for (uint32_t f = 0; f < lit->n; f++) {
					const struct node *fi2 = lit->list[f];
					if (fi2->kind == N_FIELD_INIT && fi2->name &&
					    !strcmp(fi2->name, "datastacks") && fi2->a && fi2->a->kind == N_BOOL)
						ds = fi2->a->op == TOK_KW_TRUE;
				}
			}
		}
	}
	return stated >= 0 ? stated : ds;
}

/* The family of the part --target names (docs/manifest.md §19): "arm"
 * when its manifest's DEVICE names an Arm architecture, else "avr". Read
 * from the manifest's text, before anything is loaded; a guess the front
 * end corrects (it loads the program again) when it is wrong. */
static int ends_with(const char *s, const char *suffix);

/* --target PART-riscv (docs/manifest.md §24.10): the part PART with its
 * RISC-V core section, as [target] device = "PART" with arch = "riscv";
 * dev gets PART and *arch "riscv". Any other name is the part's itself
 * (*arch NULL). */
static const char *split_target(const char *target, char *dev, size_t cap, const char **arch)
{
	size_t n = target ? strlen(target) : 0;
	*arch = NULL;
	if (n > 6 && n - 6 < cap && !strcmp(target + n - 6, "-riscv")) {
		snprintf(dev, cap, "%.*s", (int)(n - 6), target);
		*arch = "riscv";
		return dev;
	}
	return target;
}

/* Does std's hal/devices/NAME hold a RISC-V core section, a NAME.riscv.gyr
 * file (docs/manifest.md §24.10)? */
int driver_has_riscv(const char *std, const char *name)
{
	char dir[2048];
	snprintf(dir, sizeof dir, "%s/hal/devices/%s", std, name);
	DIR *d = opendir(dir);
	struct dirent *e;
	int found = 0;
	while (d && !found && (e = readdir(d)) != NULL)
		found = ends_with(e->d_name, ".riscv.gyr");
	if (d)
		closedir(d);
	return found;
}

/* The family a FAMILY constant's text names (up to its closing quote), or
 * NULL: the families module.c has files for. */
static const char *family_named(const char *text)
{
	static const char *const known[] = {"avr", "arm", "esp", "nrf"};
	for (size_t k = 0; k < sizeof known / sizeof *known; k++)
		if (!strncmp(text, known[k], strlen(known[k])) && text[strlen(known[k])] == '"')
			return known[k];
	return NULL;
}

static const char *target_family(const char *target, const char *std)
{
	if (!target || !std || !*std || strchr(target, '/') || strchr(target, '.'))
		return "avr";
	char dir[1024];
	snprintf(dir, sizeof dir, "%s/hal/devices/%s", std, target);
	DIR *d = opendir(dir);
	struct dirent *e;
	int arm = 0;
	const char *stated = NULL;
	while (d && !stated && (e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.' || !ends_with(e->d_name, ".gyr"))
			continue;
		char path[2048];
		snprintf(path, sizeof path, "%s/%s", dir, e->d_name);
		FILE *f = fopen(path, "r");
		char line[512];
		while (f && !stated && fgets(line, sizeof line, f)) {
			/* an Rv32 part's family is arm unless it states another */
			arm |= strstr(line, "arch: Arch.Arm") != NULL || strstr(line, "arch: Arch.Rv32") != NULL;
			/* a manifest that states its family (docs/manifest.md §19) */
			if (!strncmp(line, "pub const FAMILY: Str = \"", 25))
				stated = family_named(line + 25);
		}
		if (f)
			fclose(f);
	}
	if (d)
		closedir(d);
	return stated ? stated : arm ? "arm" : "avr";
}

/* The family of the program's part once it is loaded: its manifest's
 * FAMILY when it states one, else by its architecture. */
static const char *device_family(const struct program *p, const char *target)
{
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strncmp(p->mods[i]->name, "hal.devices.", 12) != 0 ||
		    (target && strcmp(p->mods[i]->name + 12, target) != 0))
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k], *lit = x->c;
				if (x->kind != N_BINDING || !x->a || !x->a->name || strcmp(x->a->name, "FAMILY") ||
				    !lit || lit->kind != N_STRING)
					continue;
				const struct source_file *sf = diag_file(lit->sp.file);
				const char *f = lit->sp.start + 1 < sf->len ? family_named(sf->text + lit->sp.start + 1)
					: NULL;
				if (f)
					return f;
			}
		}
	}
	return device_ptr_size(p, target) == 4 ? "arm" : "avr";
}

/* The family of a host's files (docs/manifest.md §19, docs/host.md §14):
 * its operating system, the part of its name before the first '-' or '_'
 * ("macos-aarch64": "macos"), when module.c has files for it, else
 * "host". */
static const char *host_family(const char *host)
{
	if (host_wasm_name(host))
		return "wasm";
	static const char *const oses[] = {"macos", "ios", "android", "linux", "windows"};
	for (size_t k = 0; host && k < sizeof oses / sizeof *oses; k++) {
		size_t n = strlen(oses[k]);
		if (!strncmp(host, oses[k], n) && (host[n] == '-' || host[n] == '_' || !host[n]))
			return oses[k];
	}
	return "host";
}

/* The host manifest a program loaded (hal.hosts.NAME): NAME, or NULL. */
static const char *loaded_host(const struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		if (!strncmp(p->mods[i]->name, "hal.hosts.", 10))
			return p->mods[i]->name + 10;
	return NULL;
}

/* std.gpu's backend module for the program's shader engine, when the
 * program loads std.gpu (docs/gpu.md §10.1): `gpu.backend` names it, so a
 * program whose engine's backend is not the one it was loaded with is
 * loaded again. NULL: no std.gpu, or no backend. */
static const char *gpu_backend_of(struct program *p, const char *cli)
{
	static char back[64];
	int uses = 0;
	for (uint32_t i = 0; i < p->nmods && !uses; i++)
		uses = !strcmp(p->mods[i]->name, "gpu") || !strcmp(p->mods[i]->name, "std.gpu");
	if (!uses)
		return NULL;
	const char *b;
	/* Shader-free users of std.gpu have no later shader_engines_load to
	 * diagnose a bad selection. Reject it before choosing linker libraries. */
	(void)shader_pick_engine(p, cli, &b, !shader_any(p));
	if (!b || !*b)
		return NULL;
	snprintf(back, sizeof back, "%s", b);
	return back;
}

static int has_host(const struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		if (!strncmp(p->mods[i]->name, "hal.hosts.", 10))
			return 1;
	return 0;
}

/* The program's own modules (not the standard library's) use a hal module
 * other than hal.host or hal.hosts: written for a part, so gyr build FILE
 * without one is the one "no target part or host" error, not the native
 * host and a cascade of undefined registers. */
static int uses_part_hal(const struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++) {
		const struct module *m = p->mods[i];
		if (m->std)
			continue;
		for (uint32_t fi = 0; fi < m->nfiles; fi++) {
			const struct node *root = m->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *u = root->list[k];
				const struct node *t = u && u->kind == N_USE ? u->a : NULL;
				if (!t || t->kind != N_USE_TREE || t->n < 1 || !t->list[0]->name ||
				    strcmp(t->list[0]->name, "hal"))
					continue;
				const char *sub = t->n >= 2 ? t->list[1]->name : NULL;
				if (!sub || (strcmp(sub, "host") && strcmp(sub, "hosts")))
					return 1;
			}
		}
	}
	return 0;
}

/* An item only a part has: a register, a program block, an #[isr] of a vector
 * rather than a host's signal. */
static int names_part(const struct node *x)
{
	if (x->kind == N_REG || x->kind == N_PROGRAM)
		return 1;
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++) {
		const struct node *a = x->attrs->list[i];
		if (a->name && !strcmp(a->name, "isr") &&
		    !(a->n && a->list[0]->name && !strncmp(a->list[0]->name, "SIG", 3)))
			return 1;
	}
	return 0;
}

/* Is this gyr check (or gyr lsp) of a program that gyr build FILE builds for
 * the native host? Not when it prints a dump, whose layouts and manifests are
 * those of no target, nor of a module without fn main or one that names a
 * part's items, which wants a --target. */
static int checks_program(const struct opts *o, const struct program *p)
{
	int entry = 0;
	if (o->cmd != CMD_CHECK || o->layout || o->roots || o->comptime || o->pins || o->manifest ||
	    o->logs || o->programs || o->shaders || o->cores || o->deps || !p->nmods)
		return 0;
	for (uint32_t f = 0; f < p->mods[0]->nfiles; f++) {
		const struct node *root = p->mods[0]->files[f].root;
		for (uint32_t k = 0; root && k < root->n; k++) {
			const struct node *x = root->list[k];
			if (names_part(x))
				return 0;
			entry |= x->kind == N_FN && x->name && x->c && !strcmp(x->name, "main");
		}
	}
	return entry;
}

/* The front end, as gyr check runs it: loads the files named as the root
 * module plus every module they use (and with --target NAME the device
 * manifest hal.devices.NAME, or with --host NAME the host manifest
 * hal.hosts.NAME), resolves names, type-checks, infers roots,
 * runs the comptime interpreter (which writes gyr.lock) and checks the
 * program against the device or host manifest. Each stage runs only if the one
 * before it reported nothing; dump turns on the --layout, --roots,
 * --comptime and --manifest dumps. Returns program_load()'s result in
 * *loaded, and 1 when every stage ran and reported nothing. */
static int bench_on_part(const struct program *p);

/* The cache of a compilation (docs/cache.md §1): on for a project (a
 * directory with a gyr.toml) in its .gyr/cache, and for any program in
 * the directory $GYR_CACHE names; off with --no-cache, GYR_CACHE=off,
 * and for gyr lsp's checks. *why says why it is off. */
static struct ir_cache drv_cache;
static int drv_cache_open;

static struct ir_cache *open_cache(const struct opts *o, struct program *p, const char **why)
{
	if (drv_cache_open) {
		cache_close(&drv_cache);
		drv_cache_open = 0;
	}
	const char *env = getenv("GYR_CACHE");
	char dir[CACHE_PATH_MAX];
	*why = NULL;
	if (o->no_cache)
		*why = "--no-cache";
	else if (o->no_lock)
		*why = "gyr lsp";
	else if (env && (!strcmp(env, "off") || !strcmp(env, "0")))
		*why = "GYR_CACHE=off";
	else if (env && *env)
		snprintf(dir, sizeof dir, "%s", env);
	else if (p->toml)
		snprintf(dir, sizeof dir, "%s.gyr/cache", p->proj ? p->proj : "");
	else if (o->affected && !o->test_filter)
		snprintf(dir, sizeof dir, ".gyr/cache");
	else
		*why = "no gyr.toml, and GYR_CACHE names no directory";
	if (*why)
		return NULL;
	if (cache_open(&drv_cache, dir, o->argv0) != 0) {
		static char err[CACHE_ERR_MAX];
		snprintf(err, sizeof err, "%s", drv_cache.last_error);
		cache_close(&drv_cache);
		*why = err;
		return NULL;
	}
	drv_cache_open = 1;
	return &drv_cache;
}

/* --cache: a line per module the root pass saw, then the counts. */
static void print_cache(const struct ir_cache *c, const char *why)
{
	if (!c) {
		printf("cache: off (%s)\n", why ? why : "?");
		return;
	}
	static const char *const verdict[] = {"hit", "computed", "poisoned", "not cached"};
	for (uint32_t i = 0; i < c->nlines; i++) {
		const struct cache_line *l = &c->lines[i];
		printf("module %s: %s", l->module, verdict[l->v]);
		if (l->why)
			printf(" (%s)", l->why);
		putchar('\n');
	}
	if (c->dropped)
		printf("(%u more modules, past CACHE_REPORT_MAX)\n", c->dropped);
	if (!c->nlines)
		printf("cache: the root pass did not use it\n");
	else
		printf("cache: %u hit, %u computed, %u poisoned, %u not cached\n", c->stats.hits,
		       c->stats.misses, c->stats.poisoned, c->stats.uncached);
}

/* A byte count as people read it: 512 bytes, 3.4 KB, 12.0 MB. */
static const char *human_bytes(uint64_t n, char *buf, size_t cap)
{
	if (n < 1024)
		snprintf(buf, cap, "%" PRIu64 " byte%s", n, n == 1 ? "" : "s");
	else if (n < (1u << 20))
		snprintf(buf, cap, "%.1f KB", (double)n / 1024);
	else if (n < (1u << 30))
		snprintf(buf, cap, "%.1f MB", (double)n / (1u << 20));
	else
		snprintf(buf, cap, "%.1f GB", (double)n / (1u << 30));
	return buf;
}

/* After a compilation that wrote entries: the directory pruned to
 * GYR_CACHE_MAX and GYR_CACHE_DAYS, at most once a minute (docs/toolchain.md). */
static void prune_after(const struct ir_cache *c, int report)
{
	char err[CACHE_ERR_MAX] = "";
	struct cache_policy pol;
	struct cache_sweep s;
	if (cache_policy_env(&pol, err, sizeof err) != 0) {
		warning_plain("%s; the cache is not pruned", err);
		return;
	}
	int r = cache_prune_auto(c->dir, &pol, &s, err, sizeof err);
	if (r < 0)
		warning_plain("pruning the cache: %s", err);
	if (report && s.removed) {
		char b[32];
		printf("cache: pruned %u entr%s (%s)\n", s.removed, s.removed == 1 ? "y" : "ies",
		       human_bytes(s.removed_bytes, b, sizeof b));
	}
}

/* gyr clean [DIR]: the cache of the project at or above DIR (default .),
 * or the directory $GYR_CACHE names, emptied; with --prune, only what the
 * limits do not keep. Only the cache's own files go: .gyr/bench and
 * .gyr/stacks stay. */
int cmd_clean(const struct opts *o)
{
	if (o->ninputs > 1) {
		error_plain("clean takes at most one project directory");
		diag_summary();
		return EXIT_USAGE;
	}
	const char *in = o->ninputs ? o->inputs[0] : ".";
	const char *env = getenv("GYR_CACHE");
	char proj[CACHE_PATH_MAX], dir[CACHE_PATH_MAX + 16];
	if (env && (!strcmp(env, "off") || !strcmp(env, "0"))) {
		printf("the cache is off (GYR_CACHE=%s): nothing to clean\n", env);
		return EXIT_OK;
	}
	if (env && *env) {
		snprintf(dir, sizeof dir, "%s", env);
	} else {
		char probe[CACHE_PATH_MAX];
		struct stat st;
		if (stat(in, &st) != 0 || !S_ISDIR(st.st_mode)) {
			error_plain("clean: '%s' is not a directory", in);
			diag_summary();
			return EXIT_USAGE;
		}
		snprintf(probe, sizeof probe, "%s%sgyr.toml", strcmp(in, ".") ? in : "",
			 strcmp(in, ".") && in[strlen(in) - 1] != '/' ? "/" : "");
		if (!program_find_proj(probe, proj, sizeof proj)) {
			/* Projectless suites of test --affected share the working
			 * directory's cache. Only accept that fallback if it exists. */
			int n = snprintf(proj, sizeof proj, "%s%s", in, in[strlen(in) - 1] == '/' ? "" : "/");
			snprintf(dir, sizeof dir, "%s.gyr/cache", proj);
			if (n < 0 || (size_t)n >= sizeof proj || stat(dir, &st) != 0 || !S_ISDIR(st.st_mode)) {
				error_plain("clean: no gyr.toml at or above '%s', and GYR_CACHE names no directory",
					    in);
				diag_summary();
				return EXIT_USAGE;
			}
		}
		snprintf(dir, sizeof dir, "%s.gyr/cache", proj);
	}
	char err[CACHE_ERR_MAX] = "";
	struct cache_sweep s;
	int rc;
	if (o->prune) {
		struct cache_policy pol;
		if (cache_policy_env(&pol, err, sizeof err) != 0) {
			error_plain("%s", err);
			diag_summary();
			return EXIT_USAGE;
		}
		rc = cache_prune(dir, &pol, &s, err, sizeof err);
	} else {
		rc = cache_clear(dir, &s, err, sizeof err);
	}
	char b1[32], b2[32];
	printf("%s: removed %u entr%s (%s)", dir, s.removed, s.removed == 1 ? "y" : "ies",
	       human_bytes(s.removed_bytes, b1, sizeof b1));
	if (o->prune)
		printf(", kept %u (%s)", s.kept, human_bytes(s.kept_bytes, b2, sizeof b2));
	putchar('\n');
	if (rc == 0 && !o->prune && !(env && *env)) {
		snprintf(dir, sizeof dir, "%s.gyr", proj);
		rmdir(dir);   /* when bench's and stacks' records are not in it */
	}
	if (rc != 0) {
		error_plain("clean: %s", err);
		diag_summary();
		return EXIT_ERRORS;
	}
	return EXIT_OK;
}

/* The sources the shader engines made in the first pass of a program,
 * kept across the program's second load (docs/shader.md §13). */
#define GEN_MAX 64
static struct {
	char *module, *name, *text;
	size_t len;
} gen_src[GEN_MAX];
static uint32_t ngen_src;

static void gen_clear(void)
{
	for (uint32_t i = 0; i < ngen_src; i++) {
		free(gen_src[i].module);
		free(gen_src[i].name);
		free(gen_src[i].text);
	}
	ngen_src = 0;
}

static char *dup_n(const char *s, size_t n)
{
	char *d = malloc(n + 1);
	if (!d)
		abort();
	memcpy(d, s, n);
	d[n] = 0;
	return d;
}

static void gen_keep(const struct program *p)
{
	uint32_t n;
	const struct shader_source *s = shader_sources(p, &n);
	gen_clear();
	for (uint32_t i = 0; i < n && i < GEN_MAX; i++) {
		gen_src[i].module = dup_n(s[i].module, strlen(s[i].module));
		gen_src[i].name = dup_n(s[i].name, strlen(s[i].name));
		gen_src[i].text = dup_n(s[i].text, s[i].len);
		gen_src[i].len = s[i].len;
		ngen_src++;
	}
}

/* The kept sources, each a file of its shader's module. */
static void gen_add(struct program *p)
{
	for (uint32_t i = 0; i < ngen_src; i++)
		for (uint32_t j = 0; j < p->nmods; j++)
			if (!strcmp(p->mods[j]->name, gen_src[i].module)) {
				program_add_text(p, p->mods[j], gen_src[i].name, gen_src[i].text,
						 gen_src[i].len);
				break;
			}
}

/* Only [c] and the selected host's [c.OS] libraries participate in a
 * link. A part sees only [c]. Keep the declaration order for diagnostics
 * and for Windows' implicit DLL when there is just one library. */
static uint32_t active_shared(const struct c_cfg *c, const struct host_manifest *h,
			      uint32_t indices[CFG_MAX_C_SHARED])
{
	uint32_t count = 0;
	for (uint32_t i = 0; c && i < c->nshared; i++)
		if (!c->shared[i].os_only || (h && c->shared[i].os_only == host_c_os(h) + 1))
			indices[count++] = i;
	return count;
}

/* Discovered suites can have more files than fit in the command-line
 * argument array. Pass the file set through every front-end reload. */
static int front_end_files(const struct opts *o, struct program *p, int *loaded, int dump,
			   const char *const *files, int nfiles)
{
	const char *std = o->std ? o->std : getenv("GYR_STD");
	if (!std || !*std)
		std = default_std(o->argv0);
	/* gyr lsp (no_lock) never fetches (docs/deps.md §4). */
	struct deps_opts dop = {.locked = o->locked, .no_fetch = o->no_lock, .target = o->target,
				.dump = dump && o->deps, .out = stdout};
	/* The part's family selects the NAME.avr.gyr or NAME.arm.gyr files of
	 * the modules loaded (docs/manifest.md §19): --target's manifest says
	 * it, else AVR's; when the part turns out to be another family (from
	 * gyr.toml, or a use of its manifest), the program is loaded again. */
	static char cli_dev[64];
	const char *cli_arch = NULL;
	const char *cli_target = split_target(o->target, cli_dev, sizeof cli_dev, &cli_arch);
	dop.family = o->host ? host_family(o->host) : target_family(cli_target, std);
	dop.arch = cli_arch;
	dop.host = o->host;
	dop.wasm_scalar = o->wasm_scalar;
	int rc, no_device = 0, ok = 0, again = 0;
	/* docs/shader.md §13: the second pass holds the engines' sources; the
	 * first pass's dumps wait in dbuf until it is known that none follows */
	int shader_pass = 0, external_inputs = 0;
	FILE *dout = stdout;
	char *dbuf = NULL;
	size_t dlen = 0;
	gen_clear();
	const char *cache_why = "the front end stopped before the root pass";
	static char toml_dev[32], toml_arch[16], toml_host[48];
	const char *target, *host;
	/* gyr.toml's [target] host or device before the first load, so that
	 * the program is loaded once with its family's files rather than
	 * loaded and then loaded again (docs/cache.md §8); the reload below
	 * stays for a part named only by a use of its manifest. */
	static char pre_host[64], pre_dev[64], pre_arch[16];
	if (!o->target && !o->host && nfiles && std && *std) {
		char proj[1024];
		struct program pre;
		memset(&pre, 0, sizeof pre);
		if (program_find_proj(files[0], proj, sizeof proj)) {
			pre.toml = 1;
			pre.proj = proj;
			ct_toml_host(&pre, pre_host, sizeof pre_host);
			ct_toml_device(&pre, pre_dev, sizeof pre_dev);
			ct_toml_arch(&pre, pre_arch, sizeof pre_arch);
			if (pre_host[0] && !pre_dev[0]) {
				dop.family = host_family(pre_host);
				dop.host = pre_host;
			} else if (pre_dev[0] && !pre_host[0] && !strchr(pre_dev, '.') && !strchr(pre_dev, '/')) {
				dop.family = target_family(pre_dev, std);
				dop.arch = pre_arch[0] ? pre_arch : NULL;
			}
		}
	}
reload:;
	/* a load with errors (a syntax error) is not loaded again for another
	 * family: its errors would be reported twice */
	int before_load = diag_error_count();
	rc = program_load_deps(p, files, nfiles, std && *std ? std : NULL, &dop);
	p->gpu_debug = o->gpu_debug;
	/* [c] blobs against gyr.lock (docs/esp.md §6) */
	if (rc == 0 && shader_pass)
		gen_add(p);
	int blob_errors = rc == 0 && p->toml ? blobs_resolve(p, o->locked) : 0;
	/* [c] archives, objects, stack_bound (docs/cabi.md §7) */
	if (rc == 0 && !blob_errors && cabi_config(p) != 0)
		blob_errors = 1;
	no_device = 0;
	*loaded = rc;
	int load_errors = diag_error_count();
	if (load_errors != before_load)
		load_errors = -1;   /* never equal: no second load */
	if (rc == 0 && o->load_hook)
		o->load_hook(p, o->hook_ctx);
	if (rc == 0 && o->target && o->host) {
		error_plain("cannot specify both --target '%s' and --host '%s'", o->target, o->host);
		no_device = 1;
	}
	/* The part or host: --target / --host, else gyr.toml's [target] device or
	 * host (docs/manifest.md §13, docs/host.md), else the caller's fallback. */
	target = cli_target;
	host = o->host;
	if (rc == 0 && !target && !host) {
		ct_toml_device(p, toml_dev, sizeof toml_dev);
		ct_toml_host(p, toml_host, sizeof toml_host);
		if (toml_dev[0] && toml_host[0]) {
			error_plain("gyr.toml sets both [target] device = \"%s\" and host = \"%s\"",
				    toml_dev, toml_host);
			no_device = 1;
		} else if (toml_dev[0]) {
			target = toml_dev;
		} else if (toml_host[0]) {
			host = toml_host;
		} else if (!o->fallback_target && ((o->cmd == CMD_BUILD && o->need_part) || o->emit_shaders ||
						   checks_program(o, p)) &&
			   !has_device(p) && !has_host(p) && !uses_part_hal(p) &&
			   host_native_name()) {
			/* gyr build FILE that names no part or host and uses no part's
			 * HAL: the machine gyr runs on, as gyr run FILE
			 * (docs/toolchain.md); gyr check FILE checks what that builds */
			host = host_native_name();
		} else {
			target = o->fallback_target;
		}
	}
	/* The core section: --target PART-riscv, else [target] arch
	 * (docs/manifest.md §24.10); another than the files were loaded for
	 * loads the program again. */
	const char *want_arch = cli_arch;
	if (rc == 0 && !o->target && !host) {
		ct_toml_arch(p, toml_arch, sizeof toml_arch);
		want_arch = toml_arch[0] ? toml_arch : NULL;
	}
	if (rc == 0 && !no_device && target) {
		char dotted[256];
		snprintf(dotted, sizeof dotted, "hal.devices.%s", target);
		no_device = strchr(target, '.') || strchr(target, '/') ||
			    !program_add_module(p, dotted);
		if (no_device)
			error_plain("no device manifest for target '%s': hal/devices/%s is not a module "
				    "of the standard library%s", target, target,
				    p->std ? "" : " (none was found: use --std DIR or GYR_STD)");
	}
	if (rc == 0 && !no_device && host) {
		char mod_name[64], dotted[256];
		if (host_normalize_name(host, mod_name, sizeof mod_name) != 0) {
			no_device = 1;
			error_plain("invalid host name '%s'", host);
		} else {
			snprintf(dotted, sizeof dotted, "hal.hosts.%s", mod_name);
			no_device = !program_add_module(p, dotted);
			if (no_device)
				error_plain("no host manifest for '%s': hal/hosts/%s is not a module "
					    "of the standard library%s", host, mod_name,
					    p->std ? "" : " (none was found: use --std DIR or GYR_STD)");
		}
	}
	int is_host = rc == 0 && !no_device && (host != NULL || has_host(p));
	if (rc == 0 && !no_device && o->nwasi && (!is_host || !host_wasm_name(loaded_host(p)))) {
		error_plain("--wasi-dir and --wasi-env require a WebAssembly target (--host wasm32 or wasm32-wasi)");
		no_device = 1;
	}
	if (rc == 0 && !no_device && (o->wasm_import_memory || o->wasm_initial_pages || o->wasm_max_pages) &&
	    (!is_host || !host_wasm_name(loaded_host(p)))) {
		error_plain("--import-memory, --initial-pages and --max-pages require a WebAssembly target");
		no_device = 1;
	}
	if (rc == 0 && !no_device && o->wasm_scalar && (!is_host || !host_wasm_name(loaded_host(p)))) {
		error_plain("--no-simd requires a WebAssembly target (--host wasm32 or wasm32-wasi)");
		no_device = 1;
	}
	uint32_t libs[CFG_MAX_C_SHARED];
	if (rc == 0 && !no_device && !is_host && (target || has_device(p)) && active_shared(p->c, NULL, libs)) {
		error_at(p->c->shared[libs[0]].sp, "[c] shared names a shared library, which only a host's "
			 "dynamic loader binds; a part links C as archives and objects ([c] archives, "
			 "docs/toolchain.md)");
		no_device = 1;
	}
	/* An image needs a part or host: with none named, the HAL's registers would
	 * only be a cascade of undefined names (docs/flash.md §1). */
	if (rc == 0 && !target && !host && o->need_part && !has_device(p) && !has_host(p)) {
		error_plain("no target part or host: give --target NAME, --host NAME, or [target] device/host in gyr.toml "
			    "(host = \"native\": the machine gyr runs on)");
		no_device = 1;
	}
	if (rc == 0 && !again && !blob_errors && !is_host && load_errors == diag_error_count() &&
	    (strcmp(device_family(p, target), dop.family) ||
	     (want_arch && !no_device ? !dop.arch || strcmp(want_arch, dop.arch) : dop.arch != NULL))) {
		dop.family = device_family(p, target);
		dop.arch = want_arch;
		program_free(p);
		again = 1;
		goto reload;
	}
	/* a host from gyr.toml, or a hal.hosts module a file uses: its OS's
	 * files (docs/host.md §14), loaded again when they were another's */
	const char *gpu_back = rc == 0 && is_host ? gpu_backend_of(p, o->shader_engine) : NULL;
	if (rc == 0 && !again && !blob_errors && is_host && load_errors == diag_error_count() &&
	    (strcmp(host_family(host ? host : loaded_host(p)), dop.family) ||
	     (gpu_back && strcmp(gpu_back, dop.gpu_backend ? dop.gpu_backend : "gpu.vulkan")))) {
		dop.family = host_family(host ? host : loaded_host(p));
		dop.gpu_backend = gpu_back;
		/* use c.NAME then reads with the host's C ABI (docs/host.md §19.2) */
		static char reload_host[64];
		snprintf(reload_host, sizeof reload_host, "%s", host ? host : loaded_host(p));
		dop.host = reload_host;
		program_free(p);
		again = 1;
		goto reload;
	}
	/* async fn main on a part runs on the micro executor, std's
	 * exec.micro (docs/exec.md §1): it is loaded as if imported. */
	if (rc == 0 && !is_host)
		device_core_names(p);   /* a part that names its cores (docs/manifest.md §25) */
	int am = rc == 0 && !no_device && !is_host && p->std ? has_async_main(p) : 0;
	if (am && has_device(p)) {
		/* --exec, else [std] exec, else full where the part has data
		 * stacks (docs/exec.md §14.1). */
		int ex = o->exec ? o->exec : ct_toml_exec(p, 0);
		p->exec_full = ex == CFG_EXEC_FULL || (ex == CFG_EXEC_DEFAULT && device_default_full(p));
		/* Each core block's: --exec N=…, else [core.N] exec, else the
		 * image's (docs/cores.md §2). The module of every executor some
		 * program runs is loaded. */
		int need = (am & 17) ? 1 << p->exec_full : 0;
		int named[4] = {0};
		for (int j = 0; j < o->nexec_named; j++) {
			int n = cores_number(o->exec_named[j], strlen(o->exec_named[j]));
			if (n >= 1 && n <= 3)
				named[n] = o->exec_named_v[j];
			else
				error_plain("--exec %s=…: %s", o->exec_named[j], n == 0
					    ? "that is core 0, whose executor --exec full|micro picks"
					    : "the part names no such core (its manifest's CORES; a part "
					      "that numbers its cores takes --exec N=…)");
		}
		for (uint32_t k = 1; k < 4; k++) {
			int cx = o->core_exec[k] ? o->core_exec[k] : named[k] ? named[k] : ct_toml_exec(p, k);
			/* the core's manifest section before the image's (docs/cores.md §2) */
			if (cx == CFG_EXEC_DEFAULT && p->core_exec_default[k])
				cx = p->core_exec_default[k];
			p->core_full[k] = cx == CFG_EXEC_DEFAULT ? p->exec_full != 0 : cx == CFG_EXEC_FULL;
			if (am >> k & 1)
				need |= 1 << p->core_full[k];
		}
		if (need & 1 << p->exec_full || !need)
			program_add_module(p, p->exec_full ? "exec.full" : "exec.micro");
		if (need & 1 << !p->exec_full)
			program_add_module(p, p->exec_full ? "exec.micro" : "exec.full");
		p->has_exec = am & 1;
		p->exec_loaded = 1;
		p->exec_levels = exec_levels_of(p);   /* docs/exec.md §15 */
	}
	/* async fn main on a host runs on the full executor, its sleep a wait
	 * in the host's wake source (docs/host.md §14): exec.full is loaded
	 * as if imported. The micro executor counts the ticks of a part's
	 * timer interrupt, which a host has none of. */
	if (rc == 0 && !no_device && is_host && p->std && (has_async_main(p) & (1 | 32))) {
		int ex = o->exec ? o->exec : ct_toml_exec(p, 0);
		const char *hn = host ? host : loaded_host(p);
		(void)hn;
		if (ex == CFG_EXEC_MICRO) {
			error_plain("host %s: async fn main runs on the full executor: the micro executor "
				    "counts the ticks of a part's timer interrupt, which a host does not have "
				    "(its deadlines are waits in the host's wake source, docs/targets.md); "
				    "leave out --exec micro and [std] exec = \"micro\"",
				    host ? host : loaded_host(p));
			no_device = 1;
		} else {
			p->exec_full = 1;
			program_add_module(p, "exec.full");
			p->has_exec = has_async_main(p) & 1;   /* main's; a thread's its own (docs/threads.md §2) */
			p->exec_loaded = 1;
			p->exec_levels = exec_levels_of(p);   /* refused on a host by calls_check */
		}
	}
	/* program blocks are parsed by std.program (docs/program.md §5): loaded
	 * only when there is one, so other programs check as fast as before. */
	if (rc == 0 && !no_device && p->std && program_any(p)) {
		program_add_module(p, "std.program");
		program_engines_load(p);   /* hal.engines.E (docs/program.md §10.2) */
	}
	/* shader blocks are parsed by std.shader (docs/shader.md §5), and
	 * lowered by the engine of the host or part (§11.1) */
	if (rc == 0 && !no_device && p->std && shader_any(p)) {
		program_add_module(p, "std.shader");
		shader_engines_load(p, o->shader_engine);
		if (!shader_pass && dump && shader_engine(p)[0] && dout == stdout) {
			FILE *m = open_memstream(&dbuf, &dlen);
			if (m)
				dout = m;
		}
	}
	/* The accelerated traits the program uses, and the engine of each the
	 * part has one for (docs/accel.md §2): its module is loaded here. */
	if (rc == 0 && !no_device && !is_host && p->std && accel_load(p))
		no_device = 1;
	if (rc == 0 && !no_device && !is_host && part_mismatch(p, target))
		no_device = 1;   /* nothing is resolved */
	if (rc == 0 && !no_device)
		modules_configure(p);   /* [memory] net into net.mem (docs/net.md §3) */
	if (rc == 0 && !no_device && modules_require(p))
		no_device = 1;   /* a module the part has not the capability for (docs/dma.md §7) */
	/* Each package's requires against the grammar, whatever the part; the
	 * manifest pass checks them and tier against the part's CAPS
	 * (docs/deps.md §7). */
	if (rc == 0 && !no_device && p->parse_errors == 0 && p->dep_errors == 0 &&
	    deps_check_requires(p))
		no_device = 1;
	/* A syntax error leaves the tree incomplete, so resolving would only
	 * add noise; import errors do not stop it. */
	if (rc == 0 && p->parse_errors == 0 && p->dep_errors == 0 && !no_device) {
		int before = diag_error_count();
		if (!shader_pass && o->reuse_check && o->reuse_check(o->hook_ctx, p))
			return 0;  /* diagnostics complete, no checked tree for lowering */
		unsigned ptr = is_host ? (host_wasm_name(loaded_host(p)) ? 4 : 8) : device_ptr_size(p, target);
		types_set_layout(ptr, is_host);
		p->check_roots = o->check_roots;
		cache_why = NULL;
		p->cache = open_cache(o, p, &cache_why);   /* docs/cache.md §1 */
		program_resolve(p);
		/* --no-root-check: the pass runs and keeps its sites, its rules'
		 * errors unreported, so a program it refuses can be built to show
		 * --check-roots trapping (docs/host.md §13.3) */
		if (diag_error_count() == before && types_check(p, dump && o->layout, dout) == 0 &&
		    accel_check(p) == 0 &&
		    (o->no_root_check ? roots_check_quiet(p) == 0
		     : roots_check(p, dump && o->roots, dout) == 0)) {
			/* Failed native input checks leave the lock text incomplete. */
			struct comptime_opts co = {.dump = dump && o->comptime, .out = dout,
						   .no_lock = o->no_lock || blob_errors,
						   .programs = dump && o->programs,
						   .shaders = dump && o->shaders,
						   .opt = is_host ? o->opt : 0, .debug = o->debug};
			int ct_errors = comptime_run(p, &co);
			external_inputs |= p->external_inputs;
			p->external_inputs = external_inputs;
			/* the passes after the comptime pass ran in no first pass:
			 * their warnings are printed (§13) */
			diag_keep_warnings(NULL);
			if (ct_errors == 0 && !shader_pass && shader_reload(p)) {
				/* the engines' sources: the program loaded again with
				 * them, its first pass's output dropped (§13) */
				gen_keep(p);
				program_free(p);
				shader_pass = 1;
				dop.dump = 0;
				diag_keep_warnings("<shader ");
				if (dout != stdout) {
					fclose(dout);
					free(dbuf);
					dbuf = NULL;
					dout = stdout;
				}
				goto reload;
			}
			if (diag_error_count() == before) {
				if (is_host) {
					/* A library's exports are its entry points, the data
					 * stacks' among them (docs/export.md §11.3). */
					if (o->lib)
						p->lib = 1;
					struct host_opts ho = {.host = host,
							       .wake = o->wake,
							       .dump = dump && o->manifest,
							       .out = dout};
					ok = host_check(p, &ho) == 0 &&
					     threads_check(p) == 0 &&   /* docs/threads.md §1 */
					     simd_check(p) == 0 &&   /* docs/simd.md §8, §9 */
					     values_check(p) == 0 &&
					     calls_check(p) == 0 &&
					     cabi_names(p) == 0 &&
					     stacks_check(p) == 0;
				} else {
					struct manifest_opts mo = {.target = target,
								   .dump = dump && o->manifest, .out = dout};
					ok = manifest_check(p, &mo) == 0 && bench_on_part(p) == 0 &&
					     simd_check(p) == 0 &&
					     cores_check(p) == 0 &&
					     values_check(p) == 0 &&
					     calls_check(p) == 0 &&
					     cabi_names(p) == 0 &&   /* docs/export.md §1 */
					     cores_after(p, dump && o->cores, dout) == 0 &&
					     power_check(p) == 0 &&   /* docs/power.md §4, §5 */
					     stacks_check(p) == 0;
				}
			}
		}
	}
	if (dout != stdout) {
		fclose(dout);
		fwrite(dbuf, 1, dlen, stdout);
		free(dbuf);
	}
	diag_keep_warnings(NULL);
	if (o->cache)
		print_cache(p->cache, cache_why);
	if (p->cache && p->cache->stats.writes && !(dump && o->cmd == CMD_CHECK))
		prune_after(p->cache, o->cache);
	return ok;
}

static int front_end(const struct opts *o, struct program *p, int *loaded, int dump)
{
	return front_end_files(o, p, loaded, dump, o->inputs, o->ninputs);
}

/* gyr lsp's check (docs/lsp.md §4): the front end as gyr check runs
 * it, without the dumps. */
int driver_front_end(const struct opts *o, struct program *p, int *loaded)
{
	return front_end(o, p, loaded, 0);
}

/* The standard library's directory: --std, else $GYR_STD, else the one
 * beside the binary (NULL when none; docs/flash.md §10.7 lists its parts). */
const char *driver_std_dir(const struct opts *o)
{
	const char *std = o->std ? o->std : getenv("GYR_STD");
	return std && *std ? std : default_std(o->argv0);
}

static struct fmt_table *image_record(struct program *p);
/* Report the compiler's claims (including binding names) in pin order. */
static void print_pins(const struct manifest *m)
{
	if (!m) {
		error_plain("check --pins: select a device with --target or in gyr.toml");
		return;
	}
	printf("pin assignments (%s)\n", m->name);
	for (uint32_t i = 0; i < m->npins; i++) {
		const struct mf_pin *pin = &m->pins[i];
		printf("  %-10s port %c bit %-2u  ", pin->name, pin->port, pin->bit);
		uint32_t k = 0;
		while (k < m->nclaims && (m->claims[k].port != pin->port || m->claims[k].bit != pin->bit))
			k++;
		if (k == m->nclaims) {
			puts("unclaimed");
			continue;
		}
		const struct mf_claim *c = &m->claims[k];
		uint32_t line, col;
		diag_line_col(c->sp.file, c->sp.start, &line, &col);
		printf("%s%s%s%s%s  %s:%u:%u\n", c->owner ? c->owner : "", c->owner ? " = " : "",
		       c->fn->mod ? c->fn->mod->name : "", c->fn->mod ? "." : "", c->fn->name,
		       diag_file(c->sp.file)->name, line, col);
	}
}

static void check_cached(const struct opts *o, struct program *p);

/* gyr check: the front end and the lowering, without generating code
 * (--logs: and the log table, docs/fmt.md §5). */
int cmd_check(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("check: no input files");
		return EXIT_USAGE;
	}
	struct program p;
	int rc;
	if (front_end(o, &p, &rc, 1)) {
		check_cached(o, &p);
		if (o->logs)
			fmt_write(image_record(&p), stdout);
		if (o->pins)
			print_pins(p.manifest);
		if (o->emit_shaders && !diag_error_count())
			shader_emit(&p, o->emit_shaders);
	}
	if (p.cache && p.cache->stats.writes)
		prune_after(p.cache, o->cache);
	types_reset();
	program_free(&p);
	fflush(stdout);
	diag_summary();
	if (rc != 0)
		return EXIT_USAGE;
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* The IR stages, in order; --after names one (docs/passes.md, and
 * docs/async.md for async). */
static const char *const ir_stages[] = {"lower", "reach", "mono", "mconst", "checks",
					"checkfree", "events", "flatten", "async", "inline", "vectorize",
					"simd"};
static int (*const ir_passes[])(struct ir_program *) = {
	NULL, pass_reach, pass_mono, pass_mconst, pass_checks, pass_checkfree, pass_events,
	pass_flatten, pass_async, pass_inline, pass_vectorize, pass_simd,
};
#define NSTAGES (sizeof ir_stages / sizeof *ir_stages)
_Static_assert(sizeof ir_passes / sizeof *ir_passes == NSTAGES, "one pass per IR stage");

/* Runs the verifier over the whole program after a stage. A failure is a
 * compiler bug: it aborts with the verifier's message. */
static void verify_stage(const struct ir_program *ir, const char *stage)
{
	char msg[2048];
	if (ir_verify(ir, NULL, msg, sizeof msg) != 0) {
		fflush(stdout);
		fprintf(stderr, "gyr: internal error after IR stage '%s': %s\n", stage, msg);
		abort();
	}
}

/* Lowers the program and runs the stages up to and including stop, each
 * only if nothing before it reported an error, verifying after each with
 * verify. Stage 0 alone is task 11's eager lowering of everything; the
 * passes start from lowering on demand (docs/passes.md §1). */
static struct ir_program *pipeline_one(const struct opts *o, struct program *p, size_t stop,
				       int verify, uint32_t core, uint32_t thread)
{
	struct ir_program *ir = ir_lower_start(p);
	ir->log = o->verbose && o->cmd != CMD_CHECK ? stderr : NULL;
	ir->core = (uint8_t)core;
	ir->thread = (uint8_t)thread;
	/* Each program's executor (docs/cores.md §2): what the passes read of
	 * the program's executor while they run on it is its own; a thread
	 * program runs one when its thread fn is async (docs/threads.md §2). */
	int full = p->exec_full, levels = p->exec_levels, has = p->has_exec;
	int pf, pl;
	p->has_exec = cores_exec(p, core, &pf, &pl);
	if (thread) {
		p->has_exec = p->exec_loaded && (p->threads[thread - 1]->flags & NF_ASYNC);
		pf = p->has_exec;
		pl = 0;
	}
	p->exec_full = pf;
	p->exec_levels = pl;
	if (core) {
		if (ir->log)
			fprintf(ir->log, "the program of core %u:\n", core);
	}
	if (thread && ir->log)
		fprintf(ir->log, "the program of thread %s:\n", p->threads[thread - 1]->name);
	for (size_t i = 1; i <= stop && diag_error_count() == 0; i++) {
		ir_passes[i](ir);
		ir->stage = ir_stages[i];
		if (diag_error_count() == 0 && verify)
			verify_stage(ir, ir_stages[i]);
	}
	p->exec_full = full;
	p->exec_levels = levels;
	p->has_exec = has;
	return ir;
}

/* Every program's stages (docs/cores.md §2): core 0's, then each core
 * block's, linked into core 0's when every stage ran. */
static struct ir_program *pipeline(const struct opts *o, struct program *p, size_t stop,
				   int verify)
{
	p->strict_events = o->strict_events;
	if (stop == 0) {
		struct ir_program *ir = ir_lower(p);
		if (diag_error_count() == 0 && verify)
			verify_stage(ir, "lower");
		return ir;
	}
	struct ir_program *ir = pipeline_one(o, p, stop, verify, 0, 0);
	for (uint32_t k = 1; k < sizeof p->cores / sizeof *p->cores && diag_error_count() == 0; k++) {
		if (!p->cores[k])
			continue;
		struct ir_program *c = pipeline_one(o, p, stop, verify, k, 0);
		if (p->manifest && k < p->manifest->ncores && p->manifest->cores[k].loaded_by >= 0 && stop == NSTAGES - 1) {
			ir->loaded[k] = c;   /* a loaded core's program: an image of its own (docs/cores.md §11) */
			continue;
		}
		ir_link(ir, c);
		if (diag_error_count() == 0 && verify)
			verify_stage(ir, "link");
	}
	/* each thread program, linked in turn (docs/threads.md §2) */
	for (uint32_t k = 1; k <= p->nthreads && diag_error_count() == 0; k++) {
		struct ir_program *c = pipeline_one(o, p, stop, verify, 0, k);
		ir_link(ir, c);
		if (diag_error_count() == 0 && verify)
			verify_stage(ir, "link");
	}
	/* the functions both programs compile alike, once (docs/cores.md §2) */
	if (p->ncores && stop == NSTAGES - 1 && diag_error_count() == 0) {
		uint32_t n = ir_merge_copies(ir);
		if (ir->log && n)
			fprintf(ir->log, "link: %u %s of core programs the same as core 0's, shared\n", n,
				n == 1 ? "function" : "functions");
		if (diag_error_count() == 0 && verify)
			verify_stage(ir, "merge");
	}
	return ir;
}

static int want_verify(const struct opts *o);

/* Does the program have an entry point the lowering starts from: fn main,
 * or a library's exports? A module of tests or of functions alone has
 * none: what reaches it is known only where it is used. */
static int has_entry(const struct program *p)
{
	if (p->lib)
		return 1;
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strcmp(p->mods[i]->name, "main") != 0)
			continue;
		const struct decl *d = NULL;
		for (uint32_t f = 0; !d && f < p->mods[i]->nfiles; f++) {
			const struct node *root = p->mods[i]->files[f].root;
			for (uint32_t k = 0; root && !d && k < root->n; k++)
				if (root->list[k]->kind == N_FN && root->list[k]->name &&
				    !strcmp(root->list[k]->name, "main"))
					d = root->list[k]->decl;
		}
		return d != NULL;
	}
	return 0;
}

/* What only the lowering can refuse, for gyr check and gyr lsp: a generic
 * function's instance, a reference's memory space on this part, two
 * waiters of one event, the async states. The stages run on demand from
 * the entry points, as in a build, and their IR is dropped. A program
 * without a target or an entry point has the front end's rules only.
 */
void driver_check_lower(const struct opts *o, struct program *p)
{
	if (diag_error_count() || (!p->manifest && !p->host_mf) || !has_entry(p))
		return;
	/* Flatten changes the state machines and their limits. Use exactly
	 * the build's pass order up to and including async. */
	for (size_t i = 1; i < NSTAGES; i++)
		if (ir_passes[i] == pass_async) {
			ir_free(pipeline(o, p, i, want_verify(o)));
			break;
		}
}

static int want_verify(const struct opts *o)
{
#ifdef GYR_DEBUG
	(void)o;
	return 1;
#else
	return o->verify;
#endif
}

/* gyr ir: the front end, then lowering and the whole-program passes,
 * printing the IR after the stage --after names (default: the last). The
 * verifier runs after every stage with --verify, and always in GYR_DEBUG
 * builds. */
int cmd_ir(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("ir: no input files");
		return EXIT_USAGE;
	}
	const char *after = o->after ? o->after : ir_stages[NSTAGES - 1];
	size_t stop = NSTAGES;
	for (size_t i = 0; i < NSTAGES; i++)
		if (!strcmp(ir_stages[i], after))
			stop = i;
	/* "speed": after the last stage, a host's opt = "speed" passes, which
	 * its backend runs first (docs/host.md §17) */
	int speed = !strcmp(after, "speed");
	if (speed)
		stop = NSTAGES - 1;
	if (stop == NSTAGES) {
		char list[256] = "";
		for (size_t i = 0; i < NSTAGES; i++)
			snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s", i ? ", " : "",
				 ir_stages[i]);
		error_plain("ir: unknown stage '%s' for --after; the stages are: %s, speed", after, list);
		return EXIT_USAGE;
	}
	struct program p;
	int rc;
	if (front_end(o, &p, &rc, 0)) {
		struct ir_program *ir = pipeline(o, &p, stop, want_verify(o));
		if (speed && diag_error_count() == 0) {
			if (!p.host_mf || p.opt != 2) {
				error_plain("ir: --after speed needs a host and --release or [target] opt = \"speed\"");
			} else {
				ir_select_variants(ir);
				opt_speed_run(ir);
				ir->stage = "speed";
				if (want_verify(o))
					verify_stage(ir, "speed");
			}
		}
		fflush(stderr);
		if (diag_error_count() == 0)
			ir_print(stdout, ir);
		for (uint32_t k = 1; k < 4 && diag_error_count() == 0; k++)
			if (ir->loaded[k]) {   /* a loaded core's program, an image of its own (docs/cores.md §11) */
				printf("\nthe program of core %s, an image of its own:\n\n", p.manifest->cores[k].name);
				ir_print(stdout, ir->loaded[k]);
			}
		ir_free(ir);
	}
	types_reset();
	program_free(&p);
	fflush(stdout);
	diag_summary();
	if (rc != 0)
		return EXIT_USAGE;
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* The whole pipeline and the AVR backend (docs/avr.md): the image, or
 * NULL after errors. *irp gets the IR program (for ir_free). */
/* doc.pdf, "Examples" (Tier 3): "main() -> u8 is the host form of main()
 * -> never; a part that cannot exit treats a returning main as a compile
 * error". An image for the part refuses a fn main whose type is not
 * never, and an async fn main that gives a value (async fn main() is
 * "set up, spawn, hand over": the executor runs on). An image for the
 * simulator (--sim, gyr sim PROG.gyr) may let main return: the simulator
 * stops at the break the startup puts after it (docs/avr.md §3). */
static void returning_main(const struct opts *o, const struct program *p)
{
	if (o->sim || !p->manifest)
		return;
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strcmp(p->mods[i]->name, "main") != 0)
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k];
				if (x->kind != N_FN || !x->name || strcmp(x->name, "main") != 0 || !x->decl ||
				    !x->decl->ty || x->decl->ty->kind != TY_FN || !x->decl->ty->a)
					continue;
				const struct type *r = x->decl->ty->a;
				int async = (x->flags & NF_ASYNC) != 0;
				if (r->kind == TY_NEVER || r->kind == TY_ERROR || (async && r->kind == TY_UNIT))
					continue;
				char buf[96];
				type_str(r, buf, sizeof buf);
				error_at(x->nsp, "%sfn main returns%s%s, but the %s cannot exit: a returning main "
					 "is a compile error on a part; %s (an image for the simulator, gyr sim "
					 "or --sim, may return)", async ? "async " : "",
					 r->kind == TY_UNIT ? "" : " ", r->kind == TY_UNIT ? "" : buf,
					 p->manifest->name, async ? "declare it 'async fn main()', which hands "
					 "over to the executor" : "declare it 'fn main() -> never' and end it "
					 "with a loop");
			}
		}
	}
}

/* The programmer (docs/flash.md §2): --programmer, else [flash]
 * programmer of gyr.toml, else uf2 for a part flashed by copy (its
 * manifest's UF2, docs/flash.md §9), else STK500v1 (an Arduino running
 * ArduinoISP). */
static const char *programmer_of(const struct opts *o, const struct program *p)
{
	return o->programmer ? o->programmer : p->cfg.programmer[0] ? p->cfg.programmer
		: p->manifest && p->manifest->uf2.present ? "uf2" : "stk500v1";
}

static struct avr_image *backend(const struct opts *o, struct program *p, struct ir_program **irp)
{
	returning_main(o, p);
	if (diag_error_count()) {
		*irp = NULL;
		return NULL;
	}
	struct ir_program *ir = pipeline(o, p, NSTAGES - 1, want_verify(o));
	*irp = ir;
	fflush(stderr);
	if (diag_error_count())
		return NULL;
	p->strict_timing = o->strict_timing;
	p->micronucleus = !strcmp(programmer_of(o, p), "micronucleus");
	p->bootloader = p->micronucleus || !strcmp(programmer_of(o, p), "arduino");
	ir_select_variants(ir);
	return avr_build(ir, p->opt ? p->opt - 1 : -1);
}

static int ends_with(const char *s, const char *suffix)
{
	size_t n = strlen(s), m = strlen(suffix);
	return n >= m && strcmp(s + n - m, suffix) == 0;
}

/* The pipeline and the Thumb backend (docs/thumb.md) for a Cortex-M part:
 * the image, or NULL after errors. */
static struct thumb_image *backend_thumb(const struct opts *o, struct program *p,
					 struct ir_program **irp)
{
	returning_main(o, p);
	*irp = NULL;
	if (diag_error_count())
		return NULL;
	struct ir_program *ir = pipeline(o, p, NSTAGES - 1, want_verify(o));
	*irp = ir;
	fflush(stderr);
	if (diag_error_count())
		return NULL;
	p->strict_timing = o->strict_timing;
	p->boot2 = !o->sim;   /* an image for the part starts with its second stage (docs/thumb.md §2) */
	ir_select_variants(ir);
	/* the kept statics' addresses (docs/power.md §4), and each loaded
	 * core's image, embedded in this one (docs/cores.md §11) */
	struct thumb_image *li[4] = {NULL};
	int bad = loaded_build(p, ir, p->opt ? p->opt - 1 : -1, li);
	struct thumb_image *img = bad || diag_error_count() ? NULL : thumb_build(ir, p->opt ? p->opt - 1 : -1);
	for (int k = 0; k < 4; k++) {
		if (img && li[k])
			loaded_attach(img, li[k], k);
		else
			thumb_free(li[k]);
	}
	return img;
}

/* The log table's uart line (docs/fmt.md §4): the UART the logger sends
 * on, when the program makes exactly one at the logger's baud, or exactly
 * one of them of the logger's sink's type (UART0 and UART1 at one baud). */
static void log_uart(struct program *p)
{
	struct fmt_table *t = p->logs;
	t->nuarts = p->nsoft_tx;
	/* A program sending std.bytes frames directly has no log sites.
	 * Keep its UART in the image record only when it is unambiguous. */
	if (!t->n && !t->baud && !t->console[0] && p->nsoft_tx == 1)
		t->baud = p->soft_tx[0].baud;
	int found = -1, n = 0, typed = -1, nt = 0;
	for (uint32_t i = 0; i < p->nsoft_tx; i++)
		if (p->soft_tx[i].baud == t->baud) {
			found = (int)i;
			n++;
			if (t->sink && p->soft_tx[i].decl == t->sink) {
				typed = (int)i;
				nt++;
			}
		}
	if (n == 1)
		snprintf(t->pin, sizeof t->pin, "%s", p->soft_tx[found].pin);
	else if (nt == 1)
		snprintf(t->pin, sizeof t->pin, "%s", p->soft_tx[typed].pin);
}

/* The image's record (docs/fmt.md §5): the program's log table, or an
 * empty one, with the part and the clock the image is built for. */
static struct fmt_table *image_record(struct program *p)
{
	if (!p->logs) {
		p->logs = arena_alloc(&p->a, sizeof *p->logs);
		memset(p->logs, 0, sizeof *p->logs);
		p->logs->a = &p->a;
	}
	log_uart(p);
	if (p->manifest) {
		snprintf(p->logs->part, sizeof p->logs->part, "%s", p->manifest->name);
		p->logs->clock = p->manifest->clock_hz;
	}
	p->logs->micronucleus = p->micronucleus ? p->cfg.bootloader : 0;
	return p->logs;
}

/* PATH with its .hex, .fmt, .bin or .uf2 (if any) replaced by ext.
 * buf and path may alias. */
static void beside(char *buf, size_t n, const char *path, const char *ext)
{
	if (!n)
		return;
	size_t pl = strlen(path);
	if (ends_with(path, ".hex") || ends_with(path, ".fmt") || ends_with(path, ".bin") ||
	    ends_with(path, ".uf2"))
		pl -= 4;
	size_t el = strlen(ext);
	size_t cp = pl < n - 1 ? pl : n - 1;
	if (cp && buf != path)
		memmove(buf, path, cp);
	size_t ce = el < n - 1 - cp ? el : n - 1 - cp;
	if (ce)
		memcpy(buf + cp, ext, ce);
	buf[cp + ce] = '\0';
}

/* Writes the image's record beside the image at path, PROG.fmt
 * (docs/fmt.md §5); 0, or -1 after reporting. */
static int write_record(struct program *p, const char *path)
{
	if (!ends_with(path, ".hex") && !ends_with(path, ".bin") && !ends_with(path, ".uf2"))
		return 0;   /* beside PROG.hex (or .bin, .uf2) only: -o /dev/null writes none */
	struct fmt_table *t = image_record(p);
	char tp[4300];
	beside(tp, sizeof tp, path, ".fmt");
	FILE *f = fopen(tp, "w");
	if (!f) {
		error_plain("cannot write '%s'", tp);
		return -1;
	}
	fmt_write(t, f);
	if (fclose(f) != 0) {
		error_plain("cannot write '%s'", tp);
		return -1;
	}
	return 0;
}

/* Where gyr build (and gyr flash) writes the image: -o, else NAME.hex
 * in the current directory, NAME the first input's without .gyr, or the
 * project directory's name. */
static void image_path(const struct opts *o, char *path, size_t cap)
{
	const char *in = o->project ? o->project : o->inputs[0];
	size_t n = strlen(in);
	while (n > 1 && in[n - 1] == '/')
		n--;
	const char *base = in;
	for (size_t i = 0; i + 1 < n; i++)
		if (in[i] == '/')
			base = in + i + 1;
	n -= (size_t)(base - in);
	if (!o->project && n > 4 && !strncmp(base + n - 4, ".gyr", 4))
		n -= 4;
	if (o->output) {
		snprintf(path, cap, "%s", o->output);
		return;
	}
	/* "." or "..": the directory's own name, not ".hex" (gyr run .) */
	char *real = NULL;
	if ((n == 1 && base[0] == '.') || (n == 2 && base[0] == '.' && base[1] == '.')) {
		char dir[4096];
		snprintf(dir, sizeof dir, "%.*s", (int)(base - in + n), in);
		real = realpath(dir, NULL);
		const char *slash = real ? strrchr(real, '/') : NULL;
		if (slash && slash[1]) {
			base = slash + 1;
			n = strlen(base);
		}
	}
	snprintf(path, cap, "%.*s.hex", (int)n, base);
	free(real);
}

struct esp_app {
	uint8_t *bytes;
	uint32_t len;
};

/* The ESP application image of img to f (docs/esp.md §12); *out, when
 * given, takes the bytes (in p's arena).
 * 0, or -1 after reporting. */
static int esp_write_app(struct program *p, const struct thumb_image *img, FILE *f, struct esp_app *out)
{
	char err[400];
	uint32_t len = 0;
	uint8_t *b = esp_cmd_app_image(&p->a, img, p->manifest->name, p->manifest->riscv.boot, &len, err,
				       sizeof err);
	if (!b) {
		error_plain("the application image: %s", err);
		return -1;
	}
	if (f && fwrite(b, 1, len, f) != len)
		return -1;
	if (out) {
		out->bytes = b;
		out->len = len;
	}
	return 0;
}

/* ---- host images (docs/host.md §10) ---------------------------------------- */

/* The common host image and the IR program it was made from. */
struct host_build {
	struct ir_program *ir;
	struct a64_image *a64;
	const uint8_t *bytes;
	size_t size;
};

static void host_build_free(struct host_build *hb)
{
	if (hb->a64 && hb->a64->host->arch != HOST_ARCH_WASM32)
		a64_image_free(hb->a64);
	ir_free(hb->ir);
	memset(hb, 0, sizeof *hb);
}

/* The whole pipeline and the host's backend: 0 with hb filled, or -1
 * after errors (hb freed by the caller either way). test: a test image
 * (docs/tools.md §2.8). */
static int wasm_runner_opts(const struct opts *o, const struct program *p);

static int host_backend_flags(const struct opts *o, struct program *p, struct host_build *hb,
			      unsigned extra, const char *path)
{
	const struct host_manifest *hm = p->host_mf;
	memset(hb, 0, sizeof *hb);
	/* a PE32+ image (docs/windows.md §7): what it does not have yet */
	hb->ir = pipeline(o, p, NSTAGES - 1, want_verify(o));
	fflush(stderr);
	if (diag_error_count())
		return -1;
	uint32_t libs[CFG_MAX_C_SHARED];
	uint32_t ns = active_shared(p->c, hm, libs);
	if (hm->arch == HOST_ARCH_WASM32) {
		if (wasm_runner_opts(o, p))
			return -1;
		if (o->bundle || o->printers || (extra & HOST_OPT_PROF)) {
			error_plain("wasm32: desktop bundles, native debug printers and sampling profiles require a native host");
			return -1;
		}
		if (ns || (p->c && p->c->nfiles)) {
			error_plain("wasm32: native [c] libraries cannot be linked into WebAssembly; "
				    "use #[link(\"module\")] on an extern \"C\" block to import functions");
			return -1;
		}
		for (uint32_t i = 0; i < hb->ir->nvectors; i++)
			if (hb->ir->vectors[i].fn) {
				error_plain("wasm32: process signals and #[isr] handlers are unavailable");
				return -1;
			}
		unsigned flags = extra | (o->check_roots ? HOST_OPT_CHECK_ROOTS : 0) |
			((o->debug || p->opt == 3) && !o->strip ? HOST_OPT_DEBUG : 0) |
			(p->lib ? HOST_OPT_LIB : 0);
		const struct wasm_options opts = {
			.flags = flags,
			.running = o->cmd == CMD_RUN || (extra & (HOST_OPT_TEST | HOST_OPT_BENCH)),
			.listing = o->asm_ ? stdout : NULL,
			.stack = o->cmd == CMD_STACK ? stdout : NULL,
			.import_memory = o->wasm_import_memory,
			.initial_pages = (uint32_t)o->wasm_initial_pages,
			.max_pages = (uint32_t)o->wasm_max_pages,
		};
		hb->a64 = wasm_build(hb->ir, &opts);
		if (!hb->a64)
			return -1;
		hb->bytes = hb->a64->bytes;
		hb->size = hb->a64->size;
		return 0;
	}
	/* what the program imports decides its link (docs/host.md §19.1): an
	 * extern "C" function is the system loader's to bind */
	const struct ir_func *imp = NULL;
	for (uint32_t i = 0; i < hb->ir->nfuncs && !imp; i++)
		if (hb->ir->funcs[i]->flags & IRF_EXTERN)
			imp = hb->ir->funcs[i];
	/* each extern "C" function's library: #[link("NAME")], else on
	 * Windows the one DLL of [c] shared (docs/cabi.md §1.1, docs/windows.md
	 * §2.1); an image's import names its DLL there */
	for (uint32_t i = 0; i < hb->ir->nfuncs; i++) {
		struct ir_func *f = hb->ir->funcs[i];
		if (!(f->flags & IRF_EXTERN))
			continue;
		const char *nm = f->decl && f->decl->name ? f->decl->name : f->name;
		uint32_t k = 0;
		/* a std module's own imports on Windows (docs/targets.md, the host table):
		 * a #[link("NAME")] block names one of the host manifest's LIBS,
		 * with no [c] shared of the program's (std.win's user32, gdi32,
		 * ...), and std.gpu's unnamed ones are the DLL of the engine's
		 * libs (vulkan-1.dll for spirv) */
		const struct module *fm = f->decl ? f->decl->mod : NULL;
		if (hm->os == HOST_OS_WINDOWS && fm && fm->std && fm->name) {
			const char *lib = f->c_lib;
			if (!lib && (!strcmp(fm->name, "gpu") || !strncmp(fm->name, "gpu.", 4))) {
				const char *back;
				const char *eng = shader_pick_engine(p, o->shader_engine, &back, 0);
				for (uint32_t g = 0; g < hm->ngpu && !lib; g++)
					if (!strcmp(hm->gpu_engines[g].name, eng)) {
						static char first[64];
						const char *s = hm->gpu_engines[g].libs;
						size_t n = strcspn(s, " ");
						if (n >= sizeof first)
							n = sizeof first - 1;
						memcpy(first, s, n);
						first[n] = 0;
						lib = first[0] ? first : NULL;
					}
			}
			const char *dll = lib ? host_shared_file(hm, lib) : NULL;
			if (!dll) {
				error_at(f->sp, "%s, an extern \"C\" function of std.%s, names %s%s%s: a Windows "
					 "image imports each function from a DLL of the host manifest's LIBS "
					 "(docs/targets.md)", nm, fm->name, lib ? "'" : "no library",
					 lib ? lib : "", lib ? "', which LIBS does not list" : "");
				continue;
			}
			f->c_dll = dll;
			continue;
		}
		/* elsewhere the loader finds a std module's imports by name: its
		 * #[link] is for Windows's import table alone */
		if (fm && fm->std && f->c_lib)
			continue;
		if (f->c_lib) {
			while (k < ns && strcmp(p->c->shared[libs[k]].name, f->c_lib))
				k++;
			if (k == ns) {
				error_at(f->sp, "#[link(\"%s\")] on %s names no library of [c] shared: name it "
					 "there too, as shared = [\"%s\"] (docs/toolchain.md)", f->c_lib, nm,
					 f->c_lib);
				continue;
			}
		} else if (hm->os == HOST_OS_WINDOWS) {
			if (ns != 1) {
				error_at(f->sp, "the program calls %s, an extern \"C\" function, and a Windows "
					 "image imports each function from a DLL it names: %s (docs/targets.md)",
					 nm, ns ? "[c] shared names more than one, so say which with #[link(\"NAME\")] "
					 "on its declaration or its block" : "name it in [c] shared");
				continue;
			}
		} else {
			continue;
		}
		f->c_dll = host_shared_file(hm, p->c->shared[libs[k]].name);
	}
	if (diag_error_count())
		return -1;
	if (imp && !strcmp(p->cfg.link_mode, "static")) {
		const char *nm = imp->decl && imp->decl->name ? imp->decl->name : imp->name;
		error_plain("[target] link = \"static\": the program imports %s (an extern \"C\" function), "
			    "which only the system's dynamic loader binds, and a static image has no "
			    "loader; a program that imports is linked dynamically (docs/targets.md)", nm);
		return -1;
	}
	/* std.gpu's backend names its own libraries (docs/gpu.md §10.1): an
	 * image that keeps one of std.gpu's imports loads those the host
	 * manifest's GPU gives the program's engine (libvulkan for spirv;
	 * libobjc, Metal, QuartzCore and Foundation for msl), and no other's */
	for (uint32_t i = 0; i < hb->ir->nfuncs; i++) {
		const struct ir_func *f = hb->ir->funcs[i];
		const char *mn = f->decl && f->decl->mod ? f->decl->mod->name : NULL;
		if (!(f->flags & IRF_EXTERN) || !mn || (strcmp(mn, "gpu") && strncmp(mn, "gpu.", 4)))
			continue;
		const char *back;
		const char *eng = shader_pick_engine(p, o->shader_engine, &back, 0);
		host_add_gpu_libs(p, p->host_mf, eng);
		break;
	}
	/* a std module's own libraries (MODULE_LIBS, docs/targets.md): an
	 * image that keeps a function of std.win loads AppKit, and one that
	 * keeps none does not */
	for (uint32_t i = 0; i < hb->ir->nfuncs && p->host_mf->nmodlibs; i++) {
		const struct ir_func *f = hb->ir->funcs[i];
		const struct module *m = f->decl ? f->decl->mod : NULL;
		if (m && m->std && m->name)
			host_add_module_libs(p, p->host_mf, m->name);
	}
	if ((extra & HOST_OPT_LIB) && (extra & HOST_OPT_SHARED) && hm->arch != HOST_ARCH_AARCH64 &&
	    hm->image != HOST_IMAGE_PE64) {
		error_plain("build --lib: host %s: the x86-64 backend makes no shared libraries yet "
			    "(Phase 4 task 69); --lib takes the AArch64 hosts (docs/toolchain.md)", hm->name);
		return -1;
	}
	/* what only _start sets up has no place in a library (docs/export.md §11.3) */
	if ((extra & HOST_OPT_LIB) && p->nthreads) {
		error_at(p->threads[0]->nsp, "build --lib: a #[thread] fn's runtime is set up by an "
			 "image's _start, and a library has none (docs/toolchain.md)");
		return -1;
	}
	for (uint32_t i = 0; i < hb->ir->nvectors && (extra & HOST_OPT_LIB); i++)
		if (hb->ir->vectors[i].fn) {
			error_plain("build --lib: the program handles %s (an #[isr] fn), which an image's "
				    "_start installs, and a library has none: the C program owns the "
				    "process's signals (docs/toolchain.md)", hb->ir->vectors[i].name);
			return -1;
		}
	int dyn = !strcmp(p->cfg.link_mode, "dynamic") || imp != NULL;
	if (hm->arch == HOST_ARCH_AARCH64) {
		unsigned f = (p->opt == 2 ? HOST_OPT_SPEED : 0) | (o->debug ? HOST_OPT_DEBUG : 0) |
			     (o->native_symbols ? HOST_OPT_LINES : 0) |
			     (o->check_roots ? HOST_OPT_CHECK_ROOTS : 0) | (dyn ? HOST_OPT_DYNAMIC : 0) |
			     (extra & (HOST_OPT_MEASURE | HOST_OPT_TEST | HOST_OPT_BENCH | HOST_OPT_STATICS | HOST_OPT_LIB |
				       HOST_OPT_SHARED | HOST_OPT_PROF));
		/* a Mach-O is signed with its file's name, as codesign and gyr
		 * sign name it (docs/host.md §11) */
		const char *ident = path;
		for (const char *q = path; q && *q; q++)
			if (*q == '/')
				ident = q + 1;
		hb->a64 = a64_build(hb->ir, hm, f, ident && *ident ? ident : NULL);
		if (hb->a64) {
			hb->bytes = hb->a64->bytes;
			hb->size = hb->a64->size;
		}
	} else {
		/* the x86-64 backend (docs/x64.md): the same image record */
		unsigned f = (p->opt == 2 ? HOST_OPT_SPEED : 0) | (o->debug ? HOST_OPT_DEBUG : 0) |
			     (o->native_symbols ? HOST_OPT_LINES : 0) |
			     (o->check_roots ? HOST_OPT_CHECK_ROOTS : 0) |
			     (extra & (HOST_OPT_MEASURE | HOST_OPT_TEST | HOST_OPT_BENCH | HOST_OPT_STATICS | HOST_OPT_PROF |
				       HOST_OPT_LIB | HOST_OPT_SHARED));
		const char *ident = path;
		for (const char *q = path; q && *q; q++)
			if (*q == '/')
				ident = q + 1;
		hb->a64 = x64_build(hb->ir, hm, f, (extra & HOST_OPT_LIB) && ident && *ident ? ident : NULL);
		if (hb->a64) {
			hb->bytes = hb->a64->bytes;
			hb->size = hb->a64->size;
		}
	}
	return hb->bytes && !diag_error_count() ? 0 : -1;
}

static int host_backend(const struct opts *o, struct program *p, struct host_build *hb, const char *path)
{
	return host_backend_flags(o, p, hb, host_is_mobile(p->host_mf) ? HOST_OPT_LIB : 0, path);
}

/* The default output has the executable suffix of the target. Leave
 * one extra byte when forming NAME.hex for the longer .wasm suffix. */
static void host_exe_suffix(const struct host_manifest *hm, char *path)
{
	size_t n = strlen(path);
	if (n < 4)
		return;
	if (hm && hm->image == HOST_IMAGE_WASM)
		memcpy(path + n - 4, ".wasm", 6);
	else if (hm && hm->image == HOST_IMAGE_PE64)
		memcpy(path + n - 4, ".exe", 5);
	else
		path[n - 4] = '\0';
}

/* The executable at path, mode 0755: Mach-O through its writer (a fresh
 * inode, so the kernel never sees a stale signature, docs/host.md §10),
 * signed with its file's name when it was built (host_backend's path),
 * ELF directly. 0, or -1 after reporting. */
static int host_write(struct host_build *hb, const struct host_manifest *hm, const char *path)
{
	char err[300];
	if (hm->image == HOST_IMAGE_MACHO64) {
		if (macho_write_file(path, hb->bytes, hb->size, 1, err, sizeof err) != 0) {
			error_plain("cannot write '%s': %s", path, err);
			return -1;
		}
		return 0;
	}
	FILE *f = fopen(path, "wb");
	if (!f || fwrite(hb->bytes, 1, hb->size, f) != hb->size || fclose(f) != 0) {
		error_plain("cannot write '%s'", path);
		return -1;
	}
	if (hm->image == HOST_IMAGE_WASM)
		return 0;
	/* only a regular file is made executable: not -o /dev/null */
	struct stat st;
	if (stat(path, &st) == 0 && S_ISREG(st.st_mode) && chmod(path, 0755) != 0) {
		error_plain("cannot make '%s' executable", path);
		return -1;
	}
	return 0;
}

/* An image's link on two lines (docs/host.md §19.5): the libraries the
 * loader loads first, and the imports it binds into the GOT; nothing for a
 * static image. */
static void host_print_link(const struct host_manifest *hm, const struct host_build *hb, FILE *out)
{
	const char *const *needed = NULL, *const *imports = NULL;
	uint32_t nneeded = 0, nimports = 0;
	const char *loader = NULL;
	if (hb->a64) {
		needed = hb->a64->needed;
		nneeded = hb->a64->nneeded;
		imports = hb->a64->imports;
		nimports = hb->a64->nimports;
		loader = hb->a64->loader;
	}
	if (!nneeded && !nimports)
		return;
	fprintf(out, "needed:");
	for (uint32_t i = 0; i < nneeded; i++)
		fprintf(out, "%s %s", i ? "," : "", needed[i]);
	if (!nneeded)
		fprintf(out, " none");
	if (loader && *loader)
		fprintf(out, " (loaded by %s)", loader);
	fprintf(out, "\nimports:");
	for (uint32_t i = 0; i < nimports; i++)
		fprintf(out, "%s %s", i ? "," : "", imports[i]);
	if (!nimports)
		fprintf(out, " none\n");
	else if (host_is_mobile(hm))
		fprintf(out, " (%u, resolved by the %s linker)\n", nimports, host_is_ios(hm) ? "Apple" : "NDK");
	else   /* a PE's loader binds the IAT (docs/windows.md §3) */
		fprintf(out, " (%u, bound into the %s)\n", nimports, hm->image == HOST_IMAGE_PE64 ? "IAT" : "GOT");
}

static const char *host_image_kind(const struct host_manifest *hm, const struct host_build *hb)
{
	if (host_is_mobile(hm))
		return host_is_ios(hm) ? "Mach-O 64 object" : "ELF64 object";
	if (hm->image == HOST_IMAGE_WASM)
		return "WebAssembly";
	if (hb->a64 && hb->a64->is_shared)
		return hm->image == HOST_IMAGE_MACHO64 ? "Mach-O 64 dylib, signed ad hoc" : "ELF64 shared object";
	if (hm->image == HOST_IMAGE_MACHO64)
		return "Mach-O 64, signed ad hoc";
	if (hm->image == HOST_IMAGE_PE64)
		return hb->a64 && hb->a64->is_shared ? "PE32+ DLL" : "PE32+ executable";
	int dyn = hb->a64 && hb->a64->is_dynamic;
	return dyn ? "ELF64, dynamic" : "ELF64, static";
}

/* gyr build for a host: the image (NAME beside nothing: in the current
 * directory, or -o), the listing with --asm, a line for the file. */
static int prof_config(const struct opts *o, struct program *p);

/* ---- the image cache (docs/toolchain.md, "Incremental compilation cache") ---- */

/* The key of the executable build_host() writes at path. The front end has
 * run, so all it read is known, and what the passes and the backend make is
 * a function of that and of the options: every file the source map holds
 * (sources, headers, generated sources, each gyr.toml) by name and text,
 * each module's name, the files read at compile time, the options that
 * reach the image, and the name a Mach-O is signed with. The compiler's
 * own identity is cache_key()'s. An option that comes to change an image
 * belongs here (a GYR_DEBUG gyr checks each hit against a build). */
static struct cache_buf image_inputs(const struct opts *o, struct program *p, const char *path,
				     uint32_t first_file, size_t *options_start)
{
	struct cache_buf w = {.a = &p->a};
	struct sha256 s;
	uint8_t text[SHA256_LEN];
	sha256_init(&s);
	uint32_t nfiles = diag_file_count();
	cache_put_u(&w, nfiles - first_file);
	for (uint32_t i = first_file; i < nfiles; i++) {
		const struct source_file *f = diag_file(i);
		cache_put_str(&w, f->name);
		cache_put_u(&w, f->len);
		if (o->cmd == CMD_CHECK)
			cache_check_source(&s, f);
		else
			sha256_update(&s, f->text, f->len);
	}
	sha256_final(&s, text);
	cache_put_bytes(&w, text, sizeof text);
	if (options_start)
		*options_start = w.n;
	cache_put_u(&w, p->nmods);
	for (uint32_t i = 0; i < p->nmods; i++)
		cache_put_str(&w, p->mods[i]->name);
	cache_put_str(&w, p->lock_deps);
	cache_put_bytes(&w, p->core_full, sizeof p->core_full);
	cache_put_bytes(&w, p->reads_sha, sizeof p->reads_sha);

	const char *const names[] = {p->host_mf ? p->host_mf->name : p->manifest ? p->manifest->name : NULL,
				     p->family, p->arch, p->gpu_backend, p->std, p->proj, p->root,
				     o->target, o->host, o->wake, o->shader_engine,
				     strrchr(path, '/') ? strrchr(path, '/') + 1 : path};
	for (size_t i = 0; i < sizeof names / sizeof *names; i++)
		cache_put_str(&w, names[i]);
	const int nums[] = {p->opt, p->exec_full, p->exec_levels, p->has_exec, p->check_roots, p->gpu_debug,
			    o->exec, o->release, o->bundle, o->lib, o->strip, o->wasm_scalar,
			    o->wasm_import_memory, o->wasm_initial_pages, o->wasm_max_pages,
			    o->check_roots, o->no_root_check, o->gpu_debug,
			    o->prof_gpu, o->statics, o->sim, o->strict_timing, o->strict_events, o->locked};
	for (size_t i = 0; i < sizeof nums / sizeof *nums; i++)
		cache_put_i(&w, nums[i]);
	return w;
}

/* A check always runs the front end (including compile-time reads and
 * lockfile updates). Only the discarded, diagnostic-free IR can be skipped.
 * A request for verifier work or additional output still runs the passes. */
static void check_cached(const struct opts *o, struct program *p)
{
	if (!p->cache || (!p->manifest && !p->host_mf) || diag_error_count() ||
	    diag_warning_count() || !has_entry(p) || o->verify || o->logs || o->pins ||
	    o->emit_shaders || o->verbose) {
		driver_check_lower(o, p);
		return;
	}
	struct cache_buf w = image_inputs(o, p, "check", 0, NULL);
	uint8_t key[SHA256_LEN];
	cache_key(p->cache, CACHE_KIND_CHECK, w.b, w.n, key);
	const uint8_t *b;
	size_t n;
	int hit = cache_lookup(p->cache, &p->a, CACHE_KIND_CHECK, key, &b, &n) == CACHE_HIT &&
		  n == 1 && b[0] == 1;
	if (o->cache)
		printf("lowering: %s\n", hit ? "hit" : "miss");
	if (hit && !want_verify(o))
		return;
	driver_check_lower(o, p);
	if (!hit && !diag_error_count() && !diag_warning_count()) {
		const uint8_t ok = 1;
		cache_store(p->cache, CACHE_KIND_CHECK, key, &ok, 1);
	}
}

static void image_key(const struct opts *o, struct program *p, const char *path, uint8_t key[SHA256_LEN])
{
	struct cache_buf w = image_inputs(o, p, path, 0, NULL);
	cache_key(p->cache, CACHE_KIND_IMAGE, w.b, w.n, key);
}

/* Why this build neither takes its image from the cache nor stores it, or
 * NULL: it wants more of the backend than the image. */
static const char *image_uncached(const struct opts *o, const struct program *p)
{
	if (o->asm_ || o->debug || o->printers || o->prof_image)
		return "--asm, --debug or --prof";
	if (o->verbose || o->verify)
		return "the passes report what they do";
	if (p->c && p->c->nfiles)
		return "[c] links files";
	return NULL;
}

/* An image under key: hb's bytes (in p's arena) and *kind, its line's
 * words for it. CACHE_HIT, or what cache_lookup() said. */
static enum cache_status image_load(struct program *p, const uint8_t key[SHA256_LEN],
				    struct host_build *hb, const char **kind)
{
	const uint8_t *b;
	size_t n;
	enum cache_status st = cache_lookup(p->cache, &p->a, CACHE_KIND_IMAGE, key, &b, &n);
	if (st != CACHE_HIT)
		return st;
	struct cache_rd r = {.b = b, .n = n};
	*kind = cache_get_str(&r, &p->a);
	if (r.bad || !*kind || r.i >= r.n) {
		snprintf(p->cache->last_error, sizeof p->cache->last_error, "its payload holds no image");
		return CACHE_POISONED;
	}
	hb->bytes = b + r.i;
	hb->size = n - r.i;
	return CACHE_HIT;
}

static int image_store(struct program *p, const uint8_t key[SHA256_LEN], const struct host_build *hb,
		       const char *kind)
{
	struct cache_buf w = {.a = &p->a};
	cache_put_str(&w, kind);
	cache_put_bytes(&w, hb->bytes, hb->size);
	return cache_store(p->cache, CACHE_KIND_IMAGE, key, w.b, w.n);
}

/* host_backend_flags() for the executable at path, or its image out of the
 * cache: hb (its a64 and ir NULL on a hit) and *kind. */
static int host_image(const struct opts *o, struct program *p, struct host_build *hb, const char *path,
		      const char **kind)
{
	unsigned extra = o->prof_image ? HOST_OPT_PROF : 0;
	const char *why = p->cache ? image_uncached(o, p) : "the cache is off";
	uint8_t key[SHA256_LEN];
	const char *verdict = "computed";
	struct host_build old = {0};
	if (!why) {
		image_key(o, p, path, key);
		enum cache_status st = image_load(p, key, &old, kind);
		if (st == CACHE_HIT) {
			verdict = "hit";
#ifndef GYR_DEBUG
			*hb = old;
			if (o->cache)
				printf("image: hit\n");
			return 0;
#endif
		} else if (st == CACHE_POISONED) {
			verdict = "poisoned";
			fprintf(stderr, "gyr: warning: the cache's entry for the image failed its check (%s): "
				"computed and written again\n", p->cache->last_error);
		}
	}
	int warnings = diag_warning_count();
	int rc = host_backend_flags(o, p, hb, extra, path);
	if (rc == 0)
		*kind = host_image_kind(p->host_mf, hb);
	if (old.bytes) {   /* GYR_DEBUG: a hit is what the build makes, or image_key() leaves something out */
		if (rc != 0 || diag_warning_count() != warnings || old.size != hb->size ||
		    memcmp(old.bytes, hb->bytes, old.size) != 0) {
			fflush(stdout);
			fprintf(stderr, "gyr: internal error: the cached image of '%s' is not the one built\n", path);
			abort();
		}
	} else if (rc == 0 && !why) {
		if (diag_warning_count() != warnings)   /* a hit would not say it */
			why = "the build warns";
		else if (hb->size > CACHE_MAX_ENTRY - CACHE_HEADER_LEN)
			why = "image exceeds CACHE_MAX_ENTRY";
		else if (image_store(p, key, hb, *kind) != 0)
			why = p->cache->last_error;
		else
			prune_after(p->cache, o->cache);
	}
	if (o->cache && rc == 0 && p->cache) {
		if (why)
			printf("image: not cached (%s)\n", why);
		else
			printf("image: %s\n", verdict);
	}
	return rc;
}

static int build_host(const struct opts *o, struct program *p)
{
	struct host_build hb;
	memset(&hb, 0, sizeof hb);
	int bad = 0;
	const char *kind = NULL;
	char path[4200];
	image_path(o, path, sizeof path - 1);
	if (!o->output)
		host_exe_suffix(p->host_mf, path);
	char bundle[BUNDLE_PATH_MAX];
	const struct desktop_app *app = &p->cfg.app;
	if (o->bundle && desktop_bundle_paths(app, p->host_mf, o->output, bundle, path, sizeof path) != 0)
		return 1;
	if (o->prof_image && prof_config(o, p) != 0)   /* docs/prof.md §1.1 */
		return 1;
	if (host_image(o, p, &hb, path, &kind) == 0) {
		const struct host_manifest *hm = p->host_mf;
		if (o->asm_ && hm->arch != HOST_ARCH_WASM32) {
			if (hm->arch == HOST_ARCH_AARCH64)
				a64_print_asm(hb.a64, stdout);
			else
				x64_print_asm(hb.a64, stdout);
		}
		if (!o->asm_ || o->output) {
			if (o->bundle)
				bad = desktop_bundle(app, hm, o->project, bundle) != 0;
			if (!bad)
				bad = host_write(&hb, hm, path) != 0;
			if (!bad && o->bundle && app->name[0] && hm->image == HOST_IMAGE_MACHO64)
				bad = desktop_sign(bundle) != 0;
			if (!bad && !(o->asm_ && hm->arch == HOST_ARCH_WASM32))
				printf("%s: %s %s, %zu bytes\n", o->printers && strrchr(path, '/') ? strrchr(path, '/') + 1 : path,
				       hm->name, kind, hb.size);   /* gyr debug's: its name */
			/* --debug: a Mach-O's DWARF in PATH.dSYM beside it; gyr debug's
			 * printers (docs/debug.md §14.3, §14.4) */
			if (!bad && o->debug && hm->image == HOST_IMAGE_MACHO64)
				bad = host_dbg_dsym(hb.a64, hb.ir, path, o->bundle && app->name[0] ? bundle : NULL) != 0;
			FILE *pf = !bad && o->printers ? fopen(o->printers, "w") : NULL;
			if (pf) {
				host_dbg_printers(pf, hb.a64, hb.ir, o->printers_lldb);
				bad = fclose(pf) != 0;
			} else if (!bad && o->printers) {
				error_plain("cannot write '%s'", o->printers);
				bad = 1;
			}
		}
	}
	host_build_free(&hb);
	return bad;
}

static int mobile_object(const struct opts *o, struct program *p, struct host_build *hb)
{
	if (host_backend(o, p, hb, "Gyr.o"))
		return -1;
	for (uint32_t i = 0; i < hb->ir->nfuncs; i++) {
		const struct ir_func *f = hb->ir->funcs[i];
		if ((f->flags & IRF_EXPORT) && !strcmp(ir_csym(f), "gyr_frame") &&
		    !f->nparams && f->ret && f->ret->kind == TY_UNIT)
			return 0;
	}
	error_plain("%s requires async fn main() or pub extern \"C\" fn gyr_frame() "
		    "without parameters or a return value",
		    p->host_mf->os == HOST_OS_ANDROID ? "Android: NativeActivity" : "iOS: UIKit");
	return -1;
}

#ifndef _WIN32
/* A second ABI needs its own host manifest, syscall numbers, comptime
 * values and instruction selection. Keep the primary program's source
 * file IDs intact while the other program is live. */
int android_variant(const struct opts *o, const char *host, const char *path)
{
	struct opts variant = *o;
	variant.host = host;
	struct program p;
	struct diag_scope scope;
	diag_scope_begin(&scope);
	types_reset();
	int rc, bad = 1;
	if (front_end(&variant, &p, &rc, 0)) {
		struct host_build hb;
		bad = mobile_object(&variant, &p, &hb) || mobile_stage(path, hb.bytes, hb.size);
		host_build_free(&hb);
	}
	types_reset();
	program_free(&p);
	diag_scope_end(&scope);
	return bad ? -1 : 0;
}
#endif

/* The platform calls a C entry point once per frame, even for async main. */
static int build_mobile_app(const struct opts *o, struct program *p)
{
	int run = o->cmd == CMD_RUN;
	int android = p->host_mf->os == HOST_OS_ANDROID;
	const char *platform = android ? "Android" : "iOS";
	if (run && android && o->ninputs > 1) {
		error_plain("run: Android does not yet support app arguments");
		return 1;
	}
	if (run && o->asm_) {
		error_plain("run: use gyr build --asm for a mobile assembly listing");
		return 1;
	}
	if (o->prof_image || o->printers || o->statics || o->until || (run && o->lib)) {
		error_plain("%s apps do not support --prof, --statics, --until, --lib or desktop debugging", platform);
		return 1;
	}
	if ((!o->asm_ || o->output) && (!p->cfg.app.table.end || (!run && o->ninputs != 1))) {
		error_plain("%s: expected a project with an [app] name and identifier (gyr new NAME "
			    "--target %s), or use build --lib for a library", platform, p->host_mf->name);
		return 1;
	}
	struct host_build hb;
	int bad = mobile_object(o, p, &hb) != 0;
	if (!bad && o->asm_)
		(p->host_mf->arch == HOST_ARCH_AARCH64 ? a64_print_asm : x64_print_asm)(hb.a64, stdout);
	if (!bad && (!o->asm_ || o->output))
		bad = (android ? android_build : ios_build)(o, p, hb.a64) != 0;
	host_build_free(&hb);
	return bad;
}

/* gyr build --lib for a host (docs/export.md §10): the exports as a
 * relocatable object for the host's C toolchain, and NAME.h. */
static int build_host_lib(const struct opts *o, struct program *p)
{
	const struct host_manifest *hm = p->host_mf;
	int pe = hm->image == HOST_IMAGE_PE64;
	if (hm->arch != HOST_ARCH_AARCH64 && !pe && hm->os != HOST_OS_ANDROID) {
		error_plain("build --lib: host %s: the x86-64 backend makes no relocatable objects or "
			    "shared libraries for Linux yet; --lib takes the AArch64 hosts and Windows "
			    "(docs/toolchain.md, docs/targets.md)", hm->name);
		return 0;
	}
	if (p->c && p->c->nfiles) {
		error_plain("build --lib: [c] names %u file%s; a library leaves C to the project it is "
			    "linked into: declare what it calls extern \"C\" and link the C there",
			    p->c->nfiles, p->c->nfiles == 1 ? "" : "s");
		return 0;
	}
	char path[4200];
	if (o->output) {
		snprintf(path, sizeof path, "%s", o->output);
	} else {
		image_path(o, path, sizeof path);   /* NAME.hex: NAME.o, a DLL's NAME.dll */
		size_t n = strlen(path);
		if (n > 4)
			snprintf(path + n - 4, sizeof path - (n - 4), pe ? ".dll" : ".o");
	}
	/* -o libNAME.so or libNAME.dylib: a shared library (docs/export.md §11);
	 * on Windows only a DLL, NAME.dll (docs/windows.md §3.4) */
	size_t pl = strlen(path);
	int so = pl > 3 && !strcmp(path + pl - 3, ".so"), dylib = pl > 6 && !strcmp(path + pl - 6, ".dylib");
	int dll = pl > 4 && !strcmp(path + pl - 4, ".dll");
	if (host_is_mobile(hm) && (so || dylib || dll)) {
		error_plain("build --lib: for %s, -o names an object (NAME.o) or a static archive (libNAME.a)", hm->name);
		return 0;
	}
	if (pe != dll) {
		error_plain("build --lib: '%s' is %s, and host %s's library is %s (docs/toolchain.md, "
			    "docs/targets.md)", path, dll ? "a .dll" : "not a .dll", hm->name,
			    pe ? "a DLL, NAME.dll" : "an object or a .so or .dylib");
		return 0;
	}
	if ((so && hm->image != HOST_IMAGE_ELF64) || (dylib && hm->image != HOST_IMAGE_MACHO64)) {
		error_plain("build --lib: '%s' is a %s, and host %s's shared library is a %s (docs/toolchain.md"
			    ")", path, so ? ".so" : ".dylib", hm->name,
			    hm->image == HOST_IMAGE_MACHO64 ? ".dylib" : ".so");
		return 0;
	}
	p->lib = 1;
	struct host_build hb;
	int bad = 0;
	const char *bn = path;
	for (const char *q = path; *q; q++)
		if (*q == '/')
			bn = q + 1;
	unsigned lf = HOST_OPT_LIB | (so || dylib || dll ? HOST_OPT_SHARED : 0);
	if (host_backend_flags(o, p, &hb, lf, bn) == 0) {
		if (o->asm_)
			(hm->arch == HOST_ARCH_AARCH64 ? a64_print_asm : x64_print_asm)(hb.a64, stdout);
		bad = export_write_host(hb.a64, path, stdout) != 0;
		if (!bad && hb.a64->is_shared) {   /* the image read back (docs/export.md §11.4) */
			host_print_link(hm, &hb, stdout);
			if (pe) {   /* as dumpbin reads it (docs/windows.md §3.3) */
				char err[256];
				if (pe_dump(hb.bytes, hb.size, stdout, err, sizeof err) != 0)
					error_plain("the DLL does not read back: %s", err);
			} else if (hm->image == HOST_IMAGE_MACHO64) {
				macho_print_segments(hb.bytes, hb.size, stdout);
				macho_print_dynamic(hb.bytes, hb.size, stdout);
			} else {
				elf64_print_segments(hb.bytes, hb.size, stdout);
				elf64_print_dynamic(hb.bytes, hb.size, stdout);
			}
		}
	}
	host_build_free(&hb);
	return bad;
}

/* gyr size for a host: the backend's table, then the segments read back
 * from the image (docs/host.md §10). */
static int size_host(const struct opts *o, struct program *p)
{
	struct host_build hb;
	char path[4200];   /* the image as gyr build names and signs it */
	image_path(o, path, sizeof path - 1);
	if (!o->output)
		host_exe_suffix(p->host_mf, path);
	if (host_backend(o, p, &hb, path) == 0) {
		const struct host_manifest *hm = p->host_mf;
		if (hm->arch == HOST_ARCH_WASM32)
			wasm_print_size(hb.a64, stdout);
		else if (hm->arch == HOST_ARCH_AARCH64)
			a64_print_size(hb.a64, stdout);
		else
			x64_print_size(hb.a64, stdout);
		printf("\n%s image: %s, %zu bytes\n", hm->name, host_image_kind(hm, &hb), hb.size);
		if (hm->image != HOST_IMAGE_WASM)
			host_print_link(hm, &hb, stdout);
		if (p->has_exec)   /* the executor's wake source (docs/os.md §3.4) */
			printf("wake source: %s%s\n", host_wake_name(hm->wake_sel),
			       hm->nwake && hm->wake_sel != hm->wake[0] ? " (the fallback)" : "");
		if (hm->image == HOST_IMAGE_PE64) {   /* read back as dumpbin would (docs/windows.md §3.4) */
			char err[256];
			if (pe_dump(hb.bytes, hb.size, stdout, err, sizeof err) != 0)
				error_plain("the PE32+ image does not read back: %s", err);
		} else if (hm->image == HOST_IMAGE_MACHO64 && !hb.a64->is_lib) {
			macho_print_segments(hb.bytes, hb.size, stdout);
			macho_print_dynamic(hb.bytes, hb.size, stdout);
		} else if (hm->image == HOST_IMAGE_ELF64 && !hb.a64->is_lib) {
			elf64_print_segments(hb.bytes, hb.size, stdout);
			elf64_print_dynamic(hb.bytes, hb.size, stdout);
		}
	}
	host_build_free(&hb);
	return 0;
}

/* Is hm the machine gyr runs on? Then its images run natively. */
static int host_is_native(const struct host_manifest *hm)
{
#if defined(__APPLE__) && defined(__aarch64__)
	return hm->os == HOST_OS_MACOS && hm->arch == HOST_ARCH_AARCH64;
#elif defined(__linux__) && defined(__aarch64__)
	return hm->os == HOST_OS_LINUX && hm->arch == HOST_ARCH_AARCH64;
#elif defined(__linux__) && defined(__x86_64__)
	return hm->os == HOST_OS_LINUX && hm->arch == HOST_ARCH_X86_64;
#elif defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
	return hm->os == HOST_OS_WINDOWS && hm->arch == HOST_ARCH_X86_64;
#else
	(void)hm;
	return 0;
#endif
}

#define RUN_CMD_MAX 8192   /* bytes of a [run] container command, arguments included */

/* The command an image of a host that is not this machine runs in
 * (docs/host.md §10): gyr.toml's [run] container, else the environment's
 * GYR_CONTAINER_AMD64 for an x86-64 host and GYR_CONTAINER for the
 * others; NULL for none ("none" is none). */
static const char *host_container_var(const struct host_manifest *hm)
{
	if (hm && hm->arch == HOST_ARCH_WASM32)
		return "GYR_WASM_RUNNER";
	if (hm && hm->os == HOST_OS_WINDOWS)   /* a Windows machine's runner (docs/windows.md §6) */
		return "GYR_WINDOWS";
	return hm && hm->arch == HOST_ARCH_X86_64 ? "GYR_CONTAINER_AMD64" : "GYR_CONTAINER";
}

static void no_host_runner(const char *cmd, const struct host_manifest *hm)
{
	if (hm->arch == HOST_ARCH_WASM32) {
		error_plain("%s: no WASI runner for %s. Install Wasmtime or Node.js, or set "
			    "GYR_WASM_RUNNER or [run] container (docs/wasm.md)", cmd, hm->name);
		return;
	}
	error_plain("%s: host %s is not this machine, and neither gyr.toml's [run] container "
		    "nor %s names a command to run its image in (docs/targets.md)", cmd, hm->name, host_container_var(hm));
}

/* Keep runner syntax separate from the user-supplied values. The node
 * launcher consumes a counted list of (kind, value) pairs before argv. */
static const char wasm_wasmtime[] = "wasmtime run";
static const char wasm_node[] =
	"node --no-warnings -e 'const fs=require(\"node:fs\"),{WASI}=require(\"node:wasi\");"
	"const args=process.argv.slice(1),env=Object.create(null),preopens=Object.create(null);"
	"for(let n=Number(args.shift());n>0;n--){const e=args.shift()===\"e\",s=args.shift(),"
	"j=s.indexOf(e?\"=\":\"::\");if(e)env[s.slice(0,j)]=s.slice(j+1);"
	"else if(j<0)preopens[s]=s;else preopens[s.slice(j+2)]=s.slice(0,j)}"
	"const w=new WASI({version:\"preview1\",args,env,preopens,returnOnExit:true});"
	"const m=new WebAssembly.Module(fs.readFileSync(args[0]));"
	"const i=new WebAssembly.Instance(m,{wasi_snapshot_preview1:w.wasiImport});"
	"process.exitCode=w.start(i)' --";

static const char *host_container(const struct program *p)
{
	const char *c = p->cfg.container[0] ? p->cfg.container : getenv(host_container_var(p->host_mf));
	if (p->host_mf && p->host_mf->arch == HOST_ARCH_WASM32) {
		if (!c || !*c) {
#ifndef _WIN32
			char path[4096];
			if (path_executable("wasmtime", path, sizeof path))
				return wasm_wasmtime;
			if (!path_executable("node", path, sizeof path))
				return NULL;
#endif
			return wasm_node;
		}
		if (!strcmp(c, "wasmtime") || !strcmp(c, "wasmtime run"))
			return wasm_wasmtime;
		if (!strcmp(c, "node"))
			return wasm_node;
	}
	return c && *c && strcmp(c, "none") != 0 ? c : NULL;
}

static int wasm_runner_opts(const struct opts *o, const struct program *p)
{
	if (o->nwasi) {
		const char *runner = host_container(p);
		if (runner && runner != wasm_node && runner != wasm_wasmtime) {
			error_plain("--wasi-dir and --wasi-env require the built-in Wasmtime or Node.js runner. "
				    "Pass grants directly to a custom runner");
			return -1;
		}
	}
	return 0;
}

/* The command a dynamic image runs in (docs/host.md §19.4): one whose
 * system has the loader and the libraries, gyr.toml's [run]
 * container_dynamic, else GYR_CONTAINER_DYNAMIC, else host_container's. */
static const char *host_container_dyn(const struct program *p)
{
	if (p->host_mf && (p->host_mf->os == HOST_OS_WINDOWS || p->host_mf->arch == HOST_ARCH_WASM32))
		return host_container(p);
	const char *c = p->cfg.container_dyn[0] ? p->cfg.container_dyn : getenv("GYR_CONTAINER_DYNAMIC");
	return c && *c && strcmp(c, "none") != 0 ? c : host_container(p);
}

/* s single-quoted for sh at the end of buf; -1 when it does not fit. */
static int sh_quote(char *buf, size_t cap, const char *s)
{
	size_t n = strlen(buf);
	if (n + 3 >= cap)
		return -1;
	buf[n++] = '\'';
	for (; *s; s++) {
		if (*s == '\'') {
			if (n + 5 >= cap)
				return -1;
			memcpy(buf + n, "'\\''", 4);
			n += 4;
		} else {
			if (n + 2 >= cap)
				return -1;
			buf[n++] = *s;
		}
	}
	buf[n++] = '\'';
	buf[n] = '\0';
	return 0;
}

/* [run] container's command for the image at dir/name and the program's
 * arguments (docs/host.md §10): {dir}, {name} and {image} replaced, the
 * image's path appended when the command names neither {name} nor
 * {image}, then each argument, quoted. -1 when RUN_CMD_MAX is too small. */
static int container_cmd(const struct opts *o, char *buf, size_t cap, const char *tmpl,
			 const char *dir, const char *name, const char *const *args, int nargs)
{
	char image[4300];
	snprintf(image, sizeof image, "%s/%s", dir, name);
	int named = strstr(tmpl, "{name}") || strstr(tmpl, "{image}");
	size_t n = 0;
	buf[0] = '\0';
	for (const char *t = tmpl; *t;) {
		const char *v = !strncmp(t, "{dir}", 5) ? dir : !strncmp(t, "{name}", 6) ? name
			: !strncmp(t, "{image}", 7) ? image : NULL;
		if (v) {
			size_t vl = strlen(v);
			if (n + vl + 1 >= cap)
				return -1;
			memcpy(buf + n, v, vl + 1);
			n += vl;
			t += v == dir ? 5 : v == name ? 6 : 7;
			continue;
		}
		if (n + 2 >= cap)
			return -1;
		buf[n++] = *t++;
		buf[n] = '\0';
	}
	/* The grants follow template expansion, so even literal "{image}"
	 * and "{dir}" in a path or value stay intact. */
	if (tmpl == wasm_node) {
		char count[16];
		snprintf(count, sizeof count, " %d", o->nwasi);
		if (n + strlen(count) >= cap)
			return -1;
		strcat(buf, count);
	}
	for (int k = 0; k < o->nwasi; k++) {
		int env = o->wasi[k].env;
		const char *opt = tmpl == wasm_node ? (env ? " e " : " d ") : (env ? " --env=" : " --dir=");
		if (strlen(buf) + strlen(opt) >= cap)
			return -1;
		strcat(buf, opt);
		if (sh_quote(buf, cap, o->wasi[k].value))
			return -1;
	}
	if (!named && (strlen(buf) + 2 >= cap || (strcat(buf, " "), sh_quote(buf, cap, image)) != 0))
		return -1;
	for (int i = 0; i < nargs; i++) {
		if (strlen(buf) + 2 >= cap)
			return -1;
		strcat(buf, " ");
		if (sh_quote(buf, cap, args[i]) != 0)
			return -1;
	}
	return 0;
}

#define RUN_STATICS_MAX (1u << 20)   /* bytes of a --statics run's stderr kept */
#define RUN_TERM_MS 5000u            /* from a stopped run's SIGTERM to its SIGKILL */
#define RUN_WATCH_MS 100u            /* gyr run --watch: how often the files are looked at */
#define RUN_WATCH_MAX 256            /* gyr run --watch: the most files watched */

/* --until on a host: a wall-clock time (ns, us, ms, s or min) in ms,
 * rounded up. -1 when it is not one. */
static int host_until_ms(const char *s, uint64_t *ms)
{
	char *end;
	double v = strtod(s, &end);
	double scale = !strcmp(end, "ns") ? 1e-6 : !strcmp(end, "us") ? 1e-3 : !strcmp(end, "ms") ? 1
		: !strcmp(end, "s") ? 1e3 : !strcmp(end, "min") ? 6e4 : -1;
	if (end == s || scale < 0 || !(v > 0) || v * scale > 864e5)
		return -1;
	*ms = (uint64_t)(v * scale);
	if ((double)*ms < v * scale)
		(*ms)++;
	return 0;
}

static uint64_t now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (uint64_t)t.tv_sec * 1000u + (uint64_t)t.tv_nsec / 1000000u;
}

/* Stops the process group of pid (docs/host.md §10): SIGTERM, which a
 * container's client passes on to the image (run under an init), then
 * after RUN_TERM_MS SIGKILL. Reaps pid. */
static void stop_group(pid_t pid)
{
	kill(-pid, SIGTERM);
	uint64_t until = now_ms() + RUN_TERM_MS;
	int st;
	while (now_ms() < until) {
		if (waitpid(pid, &st, WNOHANG) == pid) {
			kill(-pid, SIGKILL);   /* anything else the group started */
			return;
		}
		poll(NULL, 0, 20);
	}
	kill(-pid, SIGKILL);
	kill(pid, SIGKILL);
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;
}

/* The trap whose call is off bytes into .text (the "at text+0xOFF" of a
 * host image's trap line, src/a64_rt.c): its record, or NULL. */
static const struct host_trap_rec *host_trap_at(const struct a64_image *img, uint64_t off)
{
	for (uint32_t i = 0; img && i < img->ntraps; i++)
		if (img->traps[i].vaddr - img->text_vaddr == off)
			return &img->traps[i];
	return NULL;
}

/* The place of the instruction off bytes into .text that is no trap's
 * call (a guard page's fault, src/a64_rt.c __gyr_sigsegv): the line
 * record at or before it in its function, its span into *sp; before the
 * function's first (its prologue's stores, a call that overflows its
 * stack), the function's own; 0 when none maps (a runtime helper's
 * instruction, an image without lines). */
static int host_line_at(const struct a64_image *img, uint64_t off, span *sp)
{
	const struct host_func_rec *f = NULL;
	const struct host_line_rec *best = NULL;
	if (!img)
		return 0;
	uint64_t v = img->text_vaddr + off;
	for (uint32_t i = 0; i < img->nfuncs && !f; i++)
		if (v >= img->funcs[i].vaddr && v < img->funcs[i].vaddr + img->funcs[i].size)
			f = &img->funcs[i];
	for (uint32_t i = 0; f && i < img->nlines; i++) {
		const struct host_line_rec *l = &img->lines[i];
		if (l->vaddr >= f->vaddr && l->vaddr <= v && (!best || l->vaddr >= best->vaddr))
			best = l;
	}
	if (best && diag_file(best->sp.file)) {
		*sp = best->sp;
		return 1;
	}
	if (f && f->ir_fn && diag_file(f->ir_fn->sp.file)) {
		*sp = f->ir_fn->sp;
		return 1;
	}
	return 0;
}

/* The place "at text+0xOFF" names: its trap's (*reason that trap's), else
 * the line table's; 0 when neither maps. */
static int host_site_at(const struct a64_image *img, uint64_t off, span *sp, int *reason)
{
	const struct host_trap_rec *t = host_trap_at(img, off);
	if (t && diag_file(t->sp.file)) {
		*sp = t->sp;
		if (reason)
			*reason = t->reason;
		return 1;
	}
	if (reason)
		*reason = -1;
	return host_line_at(img, off, sp);
}

/* gyr run's relay of a host image's stderr (docs/toolchain.md, Trap
 * locations): the bytes pass on as they come, but a line that begins
 * "gyr: trap: " is held to its end, and its "at text+0xOFF" becomes the
 * trap's FILE:LINE:COL when OFF is one of the image's trap sites, or an
 * instruction the line table maps (a guard page's fault). Into err (at
 * most cap - 1 bytes kept) when err is not NULL, else to stderr. */
#define RELAY_LINE_MAX 512u   /* bytes of a trap line held; a longer one passes as it is */

struct trap_relay {
	const struct a64_image *img;
	char *err;
	size_t cap, n;              /* err's size, the bytes in it */
	char line[RELAY_LINE_MAX];  /* the line held */
	size_t len;
	int passing;                /* the line is not a trap line: its bytes pass */
	int wasm, wasm_status;
};

static const char relay_tag[] = "gyr: trap: ";

/* Private status record from a driver-launched Wasm instance. The
 * record separator also works after stderr without a final newline. */
static int wasm_status(const char *s, size_t n)
{
	static const char tag[] = WASM_STATUS_TAG;
	if (n != sizeof tag - 1 + 2 || memcmp(s, tag, sizeof tag - 1))
		return 0;
	static const char digits[] = "0123456789abcdef";
	const char *hi = memchr(digits, s[n - 2], 16), *lo = memchr(digits, s[n - 1], 16);
	int code = hi && lo ? (int)((hi - digits) * 16 + (lo - digits)) : 0;
	return code > WASM_STATUS_FALLBACK ? code : 0;
}

static void relay_out(struct trap_relay *r, const char *s, size_t n)
{
	if (!r->err) {
		fwrite(s, 1, n, stderr);
		return;
	}
	size_t take = n < r->cap - 1 - r->n ? n : r->cap - 1 - r->n;
	memcpy(r->err + r->n, s, take);
	r->n += take;
}

/* The held line (with its '\n', if it has one) out, its site named. */
static void relay_line(struct trap_relay *r)
{
	if (r->wasm && r->len && r->line[r->len - 1] == '\n') {
		int status = wasm_status(r->line, r->len - 1);
		if (status) {
			r->wasm_status = status;
			r->len = 0;
			return;
		}
		/* The guest may have left stderr in the middle of a line.
		 * Keep its bytes intact and translate the following trap. */
		if (r->len >= sizeof relay_tag && r->line[0] == WASM_RECORD[0] &&
		    !memcmp(r->line + 1, relay_tag, sizeof relay_tag - 1)) {
			r->len--;
			memmove(r->line, r->line + 1, r->len);
		}
	}
	static const char at[] = " at text+0x";
	char buf[RELAY_LINE_MAX + 1], out[RELAY_LINE_MAX + 300];
	memcpy(buf, r->line, r->len);
	buf[r->len] = '\0';
	char *a = strstr(buf, at), *end = NULL;
	span sp = {0};
	int site = 0;
	if (a) {
		errno = 0;
		unsigned long long off = strtoull(a + sizeof at - 1, &end, 16);
		if (!errno && end != a + sizeof at - 1 && strspn(end, "\r\n") == strlen(end))
			site = host_site_at(r->img, off, &sp, NULL);
	}
	if (site) {
		uint32_t line, col;
		diag_line_col(sp.file, sp.start, &line, &col);
		int k = snprintf(out, sizeof out, "%.*s at %s:%u:%u%s", (int)(a - buf), buf,
				 diag_file(sp.file)->name, line, col, end);
		if (k > 0 && (size_t)k < sizeof out) {
			relay_out(r, out, (size_t)k);
			r->len = 0;
			return;
		}
	}
	relay_out(r, r->line, r->len);
	r->len = 0;
}

static void relay_feed(struct trap_relay *r, const char *s, size_t n)
{
	size_t from = 0;   /* the bytes passing, s[from, i) */
	for (size_t i = 0; i < n; i++) {
		char c = s[i];
		if (r->wasm && c == WASM_RECORD[0]) {
			if (r->passing)
				relay_out(r, s + from, i - from);
			else if (r->len)
				relay_line(r);
			r->passing = 0;
		}
		if (r->passing) {
			if (c == '\n') {
				r->passing = 0;
				relay_out(r, s + from, i + 1 - from);
				from = i + 1;
			}
			continue;
		}
		r->line[r->len++] = c;
		from = i + 1;
		if (c == '\n') {
			relay_line(r);
		} else if ((r->len <= sizeof relay_tag - 1 && memcmp(r->line, relay_tag, r->len) != 0 &&
			    !(r->wasm && r->line[0] == WASM_RECORD[0])) ||
			   r->len == sizeof r->line) {
			relay_out(r, r->line, r->len);   /* not a trap line, or too long for one */
			r->len = 0;
			r->passing = 1;
		}
	}
	if (from < n)
		relay_out(r, s + from, n - from);
	if (!r->err)
		fflush(stderr);
}

static void relay_end(struct trap_relay *r)
{
	if (r->len)
		relay_line(r);   /* a last line with no end */
	if (r->err)
		r->err[r->n] = '\0';
}

void android_relay_log(const struct a64_image *image, const char *line)
{
	struct trap_relay relay = {.img = image};
	relay_feed(&relay, line, strlen(line));
	relay_end(&relay);
}

struct run_watch;
static int watch_changed(struct run_watch *w);
static int run_child_watch(char *const argv[], char *err, size_t cap, uint64_t limit_ms, int *stopped,
			   struct run_watch *watch, const struct a64_image *img);

/* Runs argv (argv[0] a path) and gives its exit status, 128 + the signal
 * that ended it, or -1 when it could not be started. err: its stderr read
 * into err (NUL-ended, at most cap - 1 bytes kept, the rest dropped), else
 * passed through. limit_ms: stopped after that long (a process group of its
 * own), *stopped set and -1 given. watch (gyr run --watch, docs/host.md
 * §10.2): the watched files looked at every RUN_WATCH_MS while it runs;
 * when one changed, the run is stopped as at the limit and -3 given. img:
 * the image run; when it has trap sites or guard pages, its stderr goes
 * through the relay that names a trap's place (struct trap_relay). */
static int run_child_watch(char *const argv[], char *err, size_t cap, uint64_t limit_ms, int *stopped,
			   struct run_watch *watch, const struct a64_image *img)
{
	int fd[2] = {-1, -1};
	int wasm = img && img->host && img->host->arch == HOST_ARCH_WASM32;
	int piped = err || wasm || (img && (img->ntraps || img->ds_guards || img->nthreads || img->check_roots));
	struct trap_relay relay = {.img = img, .err = err, .cap = cap, .wasm = wasm};
	if (stopped)
		*stopped = 0;
	if (piped && pipe(fd) != 0)
		return -1;
	fflush(stdout);
	fflush(stderr);
#ifdef _WIN32
	pid_t pid = gyr_spawn((const char *const *)argv, 0, -1, -1, piped ? fd[1] : -1);
	if (pid < 0) {
		fprintf(stderr, "gyr: run: cannot execute '%s'\n", argv[0]);
		if (piped) {
			close(fd[0]);
			close(fd[1]);
		}
		return 127;
	}
#else
	pid_t pid = fork();
	if (pid < 0) {
		if (piped) {
			close(fd[0]);
			close(fd[1]);
		}
		return -1;
	}
	if (pid == 0) {
		if (limit_ms || watch)
			setpgid(0, 0);
		if (piped) {
			dup2(fd[1], 2);
			close(fd[0]);
			close(fd[1]);
		}
		execv(argv[0], argv);
		fprintf(stderr, "gyr: run: cannot execute '%s'\n", argv[0]);
		_exit(127);
	}
#endif
	uint64_t deadline = limit_ms ? now_ms() + limit_ms : 0;
	int st = 0, done = 0, late = 0, changed = 0;
	if (piped)
		close(fd[1]);
	while (piped) {
		uint64_t t = now_ms();
		if (deadline && t >= deadline) {
			late = 1;
			break;
		}
		if (watch && watch_changed(watch)) {
			late = changed = 1;
			break;
		}
		struct pollfd pf = {fd[0], POLLIN, 0};
		int wait = watch ? (int)RUN_WATCH_MS : 1000;
		if (poll(&pf, 1, deadline && deadline - t < (uint64_t)wait ? (int)(deadline - t) : wait) <= 0)
			continue;
		char buf[4096];
		ssize_t got = read(fd[0], buf, sizeof buf);
		if (got == 0)
			break;
		if (got < 0)
			continue;
		relay_feed(&relay, buf, (size_t)got);
	}
	if (piped) {
		relay_end(&relay);
		close(fd[0]);
	}
	uint64_t look = now_ms() + RUN_WATCH_MS;
	while (!late && !done) {
		pid_t w = waitpid(pid, &st, deadline || watch ? WNOHANG : 0);
		if (w == pid || (w < 0 && errno != EINTR))
			done = 1;
		else if (deadline && now_ms() >= deadline)
			late = 1;
		else if (watch && now_ms() >= look && (look = now_ms() + RUN_WATCH_MS, watch_changed(watch)))
			late = changed = 1;
		else if (deadline || watch)
			poll(NULL, 0, 10);
	}
	if (changed) {
		stop_group(pid);
		return -3;
	}
	if (late) {
		stop_group(pid);
		if (stopped)
			*stopped = 1;
		return -1;
	}
	if (WIFSIGNALED(st)) {
		/* said, so that 128 + N is not taken for main's status */
		fprintf(stderr, "gyr: run: the program was ended by signal %d (%s)\n", WTERMSIG(st),
			strsignal(WTERMSIG(st)));
		return 128 + WTERMSIG(st);
	}
	if (WIFEXITED(st) && WEXITSTATUS(st) == WASM_STATUS_FALLBACK && relay.wasm_status)
		return relay.wasm_status;
	return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

/* --statics (docs/host.md §10): the run's stderr passed on without the
 * image's "gyr: statics HEX" line, then that line read back static by
 * static, a line each on stdout: "static    @NAME  BYTES". */
static void run_statics(const struct a64_image *img, const char *err)
{
	static const char tag[] = "gyr: statics ";
	/* A guest may have ended its own stderr in the middle of a line. */
	if (img->host && img->host->arch == HOST_ARCH_WASM32) {
		const char *record = strstr(err, WASM_STATICS_TAG);
		if (record) {
			fwrite(err, 1, (size_t)(record - err), stderr);
			err = record + 1;
		}
	}
	const char *hex = NULL;
	size_t nhex = 0;
	for (const char *l = err; *l;) {
		const char *e = strchr(l, '\n');
		size_t n = e ? (size_t)(e - l) : strlen(l);
		if (n >= sizeof tag - 1 && !memcmp(l, tag, sizeof tag - 1)) {
			hex = l + sizeof tag - 1;
			nhex = n - (sizeof tag - 1);
		} else {
			fprintf(stderr, "%.*s\n", (int)n, l);
		}
		l += n + (e != NULL);
	}
	fflush(stderr);
	if (!hex) {
		error_plain("run: --statics: the program wrote no statics (it ended before main returned "
			    "or a trap stopped it)");
		return;
	}
	uint64_t base = img->data_size ? img->data_vaddr : img->bss_vaddr;
	int width = 0;
	for (uint32_t i = 0; i < img->nstatics; i++)
		if (img->statics[i].section != HOST_SECT_RODATA && (int)strlen(img->statics[i].name) > width)
			width = (int)strlen(img->statics[i].name);
	for (uint32_t i = 0; i < img->nstatics; i++) {
		const struct host_static_rec *st = &img->statics[i];
		if (st->section == HOST_SECT_RODATA)
			continue;
		uint64_t off = st->vaddr - base;
		printf("static    @%-*s ", width, st->name);
		for (uint32_t k = 0; k < st->size; k++) {
			uint64_t at = (off + k) * 2u;
			if (at + 2 <= nhex)
				printf(" %.2s", hex + at);
			else
				printf(" ??");
		}
		printf("\n");
	}
	fflush(stdout);
}

/* gyr run --watch (docs/host.md §10.2): the program's own source files
 * (its modules' that are not the standard library's) and its gyr.toml,
 * with their modification times when they were read. */
struct run_watch {
	char *path[RUN_WATCH_MAX];
	struct timespec mtime[RUN_WATCH_MAX];
	int n;
};

/* SIGINT or SIGTERM to gyr run --watch: the run stops, then gyr. */
static volatile sig_atomic_t watch_signal;

static void watch_on_signal(int sig)
{
	watch_signal = sig;
}

static void watch_signals(void)
{
	struct sigaction sa;
	memset(&sa, 0, sizeof sa);
	sa.sa_handler = watch_on_signal;
	sigemptyset(&sa.sa_mask);
	sigaction(SIGINT, &sa, NULL);
	sigaction(SIGTERM, &sa, NULL);
}

static struct timespec stat_mtime(const char *path, const struct stat *st)
{
	(void)path;
#ifdef __APPLE__
	return st->st_mtimespec;
#elif defined(_WIN32)
	struct timespec t = {st->st_mtime, gyr_mtime_nsec(path)};
	return t;
#else
	return st->st_mtim;
#endif
}

static struct timespec file_mtime(const char *path)
{
	struct stat st;
	struct timespec z = {0, 0};
	return stat(path, &st) ? z : stat_mtime(path, &st);
}

static void watch_free(struct run_watch *w)
{
	for (int i = 0; i < w->n; i++)
		free(w->path[i]);
	w->n = 0;
}

static void watch_add(struct run_watch *w, const char *path)
{
	for (int i = 0; i < w->n; i++)
		if (!strcmp(w->path[i], path))
			return;
	if (w->n == RUN_WATCH_MAX) {
		static int said;
		if (!said++)
			fprintf(stderr, "gyr: run: --watch looks at RUN_WATCH_MAX = %d files; '%s' and any "
				"after it are not watched\n", RUN_WATCH_MAX, path);
		return;
	}
	size_t len = strlen(path) + 1;
	w->path[w->n] = malloc(len);
	if (!w->path[w->n])
		abort();
	memcpy(w->path[w->n], path, len);
	w->mtime[w->n] = file_mtime(path);
	w->n++;
}

/* The files of p to watch: replaces what w held. */
static void watch_collect(struct run_watch *w, const struct program *p)
{
	watch_free(w);
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (p->mods[i]->std)
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			const struct source_file *sf = root ? diag_file(root->sp.file) : NULL;
			if (sf && sf->name && sf->name[0] != '(')
				watch_add(w, sf->name);
		}
	}
	if (p->toml && p->proj) {
		char t[4200];
		snprintf(t, sizeof t, "%sgyr.toml", p->proj);
		watch_add(w, t);
	}
}

/* Whether a watched file changed (or went) since it was read; names it.
 * A signal to stop counts as a change (its run is stopped). */
static int watch_changed(struct run_watch *w)
{
	if (watch_signal)
		return 1;
	for (int i = 0; i < w->n; i++) {
		struct timespec t = file_mtime(w->path[i]);
		if (t.tv_sec != w->mtime[i].tv_sec || t.tv_nsec != w->mtime[i].tv_nsec) {
			fprintf(stderr, "gyr: run: %s changed: building again\n", w->path[i]);
			return 1;
		}
	}
	return 0;
}

static int run_once(const struct opts *o, struct run_watch *watch, int *rebuild);

/* gyr run FILE [-- ARGS] (docs/host.md §10): the image built into a
 * temporary directory, then run natively when the host is this machine,
 * else through [run] container; the program's status is gyr's. With
 * --watch (§10.2) it builds and runs again whenever one of the program's
 * files changes, until it is stopped (SIGINT, SIGTERM). */
int cmd_run(const struct opts *o)
{
	/* A managed run (the editor's Stop button) also owns the child's
	 * process group. Its empty watch list can only fire on a signal. */
	const char *managed = getenv("GYR_RUN_MANAGED");
	if (!o->watch && (!managed || strcmp(managed, "1"))) {
		int again = 0;
		return run_once(o, NULL, &again);
	}
	struct run_watch w;
	memset(&w, 0, sizeof w);
	watch_signals();
	for (;;) {
		int again = 0;
		int status = run_once(o, &w, &again);
		if (watch_signal) {
			watch_free(&w);
			return 128 + watch_signal;
		}
		if (!o->watch)
			return status;
		if (!again) {
			/* it ended (or did not build): wait for a save */
			fprintf(stderr, "gyr: run: exit %d; watching %d file%s for a change\n", status, w.n,
				w.n == 1 ? "" : "s");
			while (!watch_changed(&w)) {
				if (w.n == 0)
					break;
				poll(NULL, 0, RUN_WATCH_MS);
			}
			if (w.n == 0 || watch_signal) {
				watch_free(&w);
				return watch_signal ? 128 + watch_signal : status;
			}
		}
		diag_reset();   /* a fresh count, and the files read again */
	}
}

static int run_once(const struct opts *o, struct run_watch *watch, int *rebuild)
{
	if (o->ninputs == 0) {
		error_plain("run: no input file (give a .gyr file or a project directory)");
		return EXIT_USAGE;
	}
	struct opts d = *o;
	int first_arg = o->dashdash ? o->dashdash - 1 : 1;
	if (first_arg < 1)
		first_arg = 1;
	d.ninputs = 1;
	/* Default `gyr run FILE` to the native host unless --host/--target or
	 * gyr.toml already picks a target (keeps embedded projects failing with
	 * the "use gyr sim" hint). */
	if (!d.host && !d.target) {
		char proj[1024], toml_dev[64] = "", toml_host[64] = "";
		struct program pre;
		memset(&pre, 0, sizeof pre);
		if (program_find_proj(d.inputs[0], proj, sizeof proj)) {
			pre.toml = 1;
			pre.proj = proj;
			ct_toml_host(&pre, toml_host, sizeof toml_host);
			ct_toml_device(&pre, toml_dev, sizeof toml_dev);
		}
		if (!toml_dev[0] && !toml_host[0])
			d.host = host_native_name();
	}
	struct program p;
	int rc, status = -2;
	char dir[4096] = "", path[4400] = "";   /* path: dir, '/' and a name */
	char *err = o->statics ? malloc(RUN_STATICS_MAX) : NULL;
	if (o->statics && !err)
		abort();
	uint64_t limit = 0;
	int stopped = 0;
	if (o->until && host_until_ms(o->until, &limit) != 0) {
		error_plain("run: --until '%s' is not a time; it is the program's wall-clock limit (a "
			    "number and ns, us, ms, s or min)", o->until);
		free(err);
		return EXIT_USAGE;
	}
	int built = front_end(&d, &p, &rc, 0);
	if (o->watch && watch && rc == 0)
		watch_collect(watch, &p);
	if (built) {
		struct host_build hb = {0};
		const struct host_manifest *hm = p.host_mf;
		if (!hm) {
			error_plain("run: builds and runs a host program; give --host NAME or [target] host "
				    "in gyr.toml (a part's program runs in the simulator: gyr sim)");
			rc = 1;
		} else if (o->android_device && hm->os != HOST_OS_ANDROID) {
			error_plain("run: --device requires an Android target");
			rc = 1;
		} else if (host_is_mobile(hm)) {
			status = build_mobile_app(o, &p) ? EXIT_ERRORS : EXIT_OK;
		} else if (!host_is_native(hm) && !host_container_dyn(&p)) {
			no_host_runner("run", hm);
			rc = 1;
		} else {
			char name[256];
			image_path(&d, path, sizeof path);
			snprintf(name, sizeof name, "%.*s", (int)(strlen(path) - 4), path);
			path[0] = '\0';
			if (host_backend_flags(&d, &p, &hb, o->statics ? HOST_OPT_STATICS : 0, name) != 0)
				goto built;
			const char *tmp = getenv("TMPDIR");
			snprintf(dir, sizeof dir, "%s/gyr-run.XXXXXX", tmp && *tmp ? tmp : "/tmp");
			if (!mkdtemp(dir)) {
				error_plain("run: cannot make a temporary directory '%s'", dir);
				dir[0] = '\0';
			} else {
				snprintf(path, sizeof path, "%s/%s", dir, name);
				if (host_write(&hb, hm, path) == 0) {
					const char *const *args = o->inputs + first_arg;
					int nargs = o->ninputs - first_arg;
					if (host_is_native(hm)) {
						char *argv[OPTS_MAX_INPUTS + 2];
						argv[0] = path;
						for (int i = 0; i < nargs; i++)
							argv[1 + i] = (char *)args[i];
						argv[1 + nargs] = NULL;
						status = run_child_watch(argv, err, RUN_STATICS_MAX, limit, &stopped, watch,
									 hb.a64);
					} else {
						char cmd[RUN_CMD_MAX];
						int dyn = hb.a64 && hb.a64->loader != NULL;
						const char *ctr = dyn ? host_container_dyn(&p) : host_container(&p);
						if (!ctr) {
							error_plain("run: the image is static, and neither [run] container "
								    "nor GYR_CONTAINER names a command to run it in "
								    "(container_dynamic is a dynamic image's, docs/targets.md"
								    ")");
						} else if (container_cmd(o, cmd, sizeof cmd, ctr, dir, name, args, nargs)) {
							error_plain("run: the [run] container command with its arguments is "
								    "over RUN_CMD_MAX = %d bytes", RUN_CMD_MAX);
						} else {
							char *argv[] = {GYR_SH, "-c", cmd, NULL};
							status = run_child_watch(argv, err, RUN_STATICS_MAX, limit, &stopped,
										 watch, hb.a64);
						}
					}
					if (status == -3) {   /* --watch: a file changed */
						*rebuild = 1;
						status = -2;
					} else if (stopped) {
						if (err)
							fputs(err, stderr);
						error_plain("run: the program did not end in %s and was stopped", o->until);
						status = 124;
					} else if (status == -1) {
						error_plain("run: cannot start '%s'", path);
					} else if (o->statics) {
						run_statics(hb.a64, err);
					}
				}
			}
		}
	built:
		host_build_free(&hb);
	}
	if (path[0] && dir[0])
		remove(path);
	if (dir[0])
		rmdir(dir);
	free(err);
	types_reset();
	program_free(&p);
	fflush(stdout);
	diag_summary();
	if (status >= 0)
		return status;
	if (rc != 0)
		return EXIT_USAGE;
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* gyr sign FILE (docs/host.md §11): an ad hoc signature for a Mach-O
 * image, made again, then the signature read back and verified. */
int cmd_sign(const struct opts *o)
{
	if (o->ninputs != 1) {
		error_plain("sign: give one Mach-O file");
		return EXIT_USAGE;
	}
	if (o->identity) {
		error_plain("sign: --identity (a developer certificate) is not in Phase 4; gyr signs ad hoc");
		return EXIT_USAGE;
	}
	char err[400];
	const char *path = o->inputs[0];
	if (macho_sign_file(path, NULL, err, sizeof err) != 0) {
		error_plain("sign: %s", err);
		diag_summary();
		return EXIT_ERRORS;
	}
	FILE *f = fopen(path, "rb");
	uint8_t *buf = NULL;
	long n = -1;
	if (f && fseek(f, 0, SEEK_END) == 0 && (n = ftell(f)) > 0 && fseek(f, 0, SEEK_SET) == 0 &&
	    (buf = malloc((size_t)n)) && fread(buf, 1, (size_t)n, f) == (size_t)n) {
		printf("%s: signed ad hoc\n", path);
		if (macho_verify_signature(buf, (size_t)n, stdout, err, sizeof err) != 0)
			error_plain("sign: the signature read back does not verify: %s", err);
	} else {
		error_plain("sign: cannot read '%s' back", path);
	}
	free(buf);
	if (f)
		fclose(f);
	diag_summary();
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}


/* gyr build for a Cortex-M part (docs/thumb.md §11): the image as Intel
 * HEX with extended linear addresses, or a raw binary for -o NAME.bin (its
 * load address the part's CORTEX.vectors), the record beside it, the bar;
 * with --asm the listing; with --debug the side table. Returns 1 when an
 * output could not be written. */
static int build_thumb(const struct opts *o, struct program *p)
{
	struct ir_program *ir = NULL;
	struct thumb_image *img = backend_thumb(o, p, &ir);
	int bad_out = 0;
	if (img && o->map) {   /* the C objects' link map (docs/link.md §8) */
		if (img->clink)
			link_print_map(img->clink, stdout);
		else
			printf("C objects: none linked\n");
	}
	if (img && o->asm_) {
		thumb_print_asm(img, stdout);
		if (o->debug) {
			fputc('\n', stdout);
			thumb_write_regions(img, stdout);
		}
		for (int k = 1; k < 4; k++)
			if (img->loaded_img[k]) {   /* docs/cores.md §11 */
				printf("\nthe image of core %s, in core 0's as @core.%s.image:\n\n",
				       p->manifest->cores[k].name, p->manifest->cores[k].name);
				thumb_print_asm(img->loaded_img[k], stdout);
			}
	}
	if (img && (!o->asm_ || o->output)) {
		char path[4200];
		image_path(o, path, sizeof path);
		if (!o->output && p->manifest->uf2.present)
			beside(path, sizeof path, path, ".uf2");   /* a part flashed by copy (docs/flash.md §9) */
		int uf2 = ends_with(path, ".uf2");
		FILE *f = NULL;
		if (uf2 && !p->manifest->uf2.present)
			error_plain("%s: the %s is not flashed by copying a UF2 file (its manifest has no UF2 "
				    "family); write -o NAME.hex or NAME.bin", path, p->manifest->name);
		else
			f = strcmp(path, "-") ? fopen(path, "wb") : stdout;
		if (!f) {
			if (!uf2 || p->manifest->uf2.present)
				error_plain("cannot write '%s'", path);
			bad_out = 1;
		} else {
			int to_stdout = f == stdout;
			const struct esp_chip *esp = p->manifest->riscv.present ? esp_chip_by_name(p->manifest->name)
				: NULL;
			if (esp && ends_with(path, ".bin")) {
				if (esp_write_app(p, img, f, NULL) != 0)
					bad_out = 1;
			} else if (ends_with(path, ".bin"))
				thumb_write_bin(img, f);
			else if (uf2)
				thumb_write_uf2(img, f);
			else
				thumb_write_hex(img, f);
			if (!to_stdout && fclose(f) != 0) {
				error_plain("cannot write '%s'", path);
				bad_out = 1;
			}
			if (!to_stdout && write_record(p, path) != 0)
				bad_out = 1;
			/* an ESP part: the application image beside the HEX file
			 * (docs/esp.md §12) */
			if (esp && !to_stdout && ends_with(path, ".hex")) {
				char bp[4300];
				beside(bp, sizeof bp, path, ".bin");
				FILE *bf = fopen(bp, "wb");
				if (!bf || esp_write_app(p, img, bf, NULL) != 0 || fclose(bf) != 0) {
					error_plain("cannot write '%s'", bp);
					bad_out = 1;
				}
			}
			/* PROG.elf beside it unless --strip (docs/debug.md §2) */
			if (!to_stdout && !o->strip && elf_beside_thumb(img, path) != 0)
				bad_out = 1;
			if (!bad_out)
				thumb_print_bar(img, to_stdout ? stderr : stdout);
			if (!bad_out && esp && !to_stdout) {
				/* the application image read back: its dump (docs/esp.md §2) */
				struct esp_app app;
				static struct esp_image im;
				char bp[4300], err[400];
				if (ends_with(path, ".bin"))
					snprintf(bp, sizeof bp, "%s", path);
				else
					beside(bp, sizeof bp, path, ".bin");
				if (esp_write_app(p, img, NULL, &app) == 0 &&
				    esp_image_read(app.bytes, app.len, &im, err, sizeof err) == 0) {
					const char *slash = strrchr(bp, '/');
					esp_image_print(&im, slash ? slash + 1 : bp, stdout);
				}
			}
		}
		if (f && o->debug && strcmp(path, "-")) {
			char rp[4300];
			beside(rp, sizeof rp, path, ".regions");
			FILE *r = fopen(rp, "w");
			if (!r) {
				error_plain("cannot write '%s'", rp);
				bad_out = 1;
			} else {
				thumb_write_regions(img, r);
				if (fclose(r) != 0) {
					error_plain("cannot write '%s'", rp);
					bad_out = 1;
				}
			}
		}
	}
	thumb_free(img);
	ir_free(ir);
	return bad_out;
}

/* gyr build --lib (docs/export.md §2): the program's exports as an
 * archive (or object) and a header, for a Thumb or RV32 part. Returns 1 when an
 * output could not be written or the program is not a library. */
static int build_lib(const struct opts *o, struct program *p)
{
	const struct manifest *m = p->manifest;
	if (!m || !thumb_target(m)) {
		error_plain("build --lib: the %s is %s, and --lib makes ELF objects for a C toolchain of a "
			    "Thumb or RV32 part (rp2040, rp2350, rv32full, …); docs/toolchain.md",
			    m ? m->name : "target",
			    m && m->arch && !strncmp(m->arch, "Avr", 3) ? "an AVR part" : "not a part");
		return 0;
	}
	if (p->c && p->c->nfiles) {
		error_plain("build --lib: [c] names %u file%s; a library leaves C to the project it is "
			    "linked into: declare what it calls extern \"C\" and link the C there",
			    p->c->nfiles, p->c->nfiles == 1 ? "" : "s");
		return 0;
	}
	if (p->ncores) {
		error_plain("build --lib: the program has core blocks, which the image's startup starts, "
			    "and a library has none (docs/toolchain.md)");
		return 0;
	}
	p->lib = 1;
	struct ir_program *ir = NULL;
	struct thumb_image *img = backend_thumb(o, p, &ir);
	int bad = 0;
	if (img && o->asm_)
		thumb_print_asm(img, stdout);
	if (img) {
		char path[4200];
		int long_name = 0;
		if (o->output) {
			snprintf(path, sizeof path, "%s", o->output);
		} else {
			image_path(o, path, sizeof path);   /* NAME.hex: libNAME.a */
			size_t n = strlen(path);
			if (n > 4)
				path[n - 4] = 0;
			char tmp[4200];
			if (snprintf(tmp, sizeof tmp, "lib%s.a", path) >= (int)sizeof tmp) {
				error_plain("build: the library's file name lib%s.a is longer than %d "
					    "bytes", path, (int)sizeof tmp - 1);
				long_name = 1;
			}
			snprintf(path, sizeof path, "%s", tmp);
		}
		bad = long_name || export_write(img, path, stdout) != 0;
	}
	thumb_free(img);
	ir_free(ir);
	return bad;
}

/* gyr build: the Intel HEX image (and with --debug the write hook's side
 * table beside it), or with --asm the listing (docs/avr.md §11). */
int cmd_build(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("build: no input files");
		return EXIT_USAGE;
	}
	if (o->bundle && (!o->project || o->ninputs != 1 || o->asm_ || o->lib)) {
		error_plain("build: --bundle needs one project directory and an executable");
		return EXIT_USAGE;
	}
	int esp_rc;
	if (esp_cmd_build(o, &esp_rc))   /* an image description (docs/esp.md §3) */
		return esp_rc;
	if (o->secure || o->key || o->salt) {   /* signing is the ESP images' (docs/esp.md §13.5) */
		error_plain("build: --secure, --key and --salt sign ESP images (an .espimg description, "
			    "or with --secure an image .bin); '%s' is not one, and is not signed",
			    o->inputs[0]);
		return EXIT_USAGE;
	}
	struct program p;
	int rc, bad_out = 0;
	int fe = front_end(o, &p, &rc, 0);
	if (fe && (o->bundle || o->release) && !p.host_mf) {
		error_plain("build: --release and --bundle require a desktop host");
		bad_out = 1;
	} else if (fe && o->prof_image && (!p.host_mf || o->lib)) {
		error_plain("build: --prof makes a host program's profiling image (docs/toolchain.md); %s",
			    o->lib ? "a library has no _start to start the sampler" : "a part's program is "
			    "timed call by call by gyr sim --profile");
		bad_out = 1;
	} else if (fe && p.host_mf && o->lib && p.host_mf->arch != HOST_ARCH_WASM32) {
		bad_out = build_host_lib(o, &p);
	} else if (fe && host_is_mobile(p.host_mf)) {
		bad_out = build_mobile_app(o, &p);
	} else if (fe && p.host_mf) {
		bad_out = build_host(o, &p);
	} else if (fe && o->lib) {
		bad_out = build_lib(o, &p);
	} else if (fe && thumb_target(p.manifest)) {
		bad_out = build_thumb(o, &p);
	} else if (fe) {
		struct ir_program *ir = NULL;
		struct avr_image *img = backend(o, &p, &ir);
		if (img && o->asm_) {
			avr_print_asm(img, stdout);
			if (o->debug) {
				fputc('\n', stdout);
				avr_write_regions(img, stdout);
			}
		}
		if (img && (!o->asm_ || o->output)) {
			char path[4200];
			image_path(o, path, sizeof path);
			FILE *f = strcmp(path, "-") ? fopen(path, "w") : stdout;
			if (!f) {
				error_plain("cannot write '%s'", path);
				bad_out = 1;
			} else {
				int to_stdout = f == stdout;
				avr_write_hex(img, f);
				if (!to_stdout && fclose(f) != 0) {
					error_plain("cannot write '%s'", path);
					bad_out = 1;
				}
				if (!to_stdout && write_record(&p, path) != 0)
					bad_out = 1;
				/* PROG.elf beside it unless --strip (docs/debug.md §2) */
				if (!to_stdout && !o->strip && elf_beside_avr(img, path) != 0)
					bad_out = 1;
				/* doc.pdf: gyr build "prints flash, static RAM,
				 * data-stack regions and worst-case stack as a
				 * one-line bar" (docs/avr.md §11); on stderr when the
				 * image itself goes to stdout. */
				if (!bad_out)
					avr_print_bar(img, to_stdout ? stderr : stdout);
			}
			if (f && o->debug && strcmp(path, "-")) {
				char rp[4300];
				size_t pl = strlen(path);
				if (ends_with(path, ".hex"))
					pl -= 4;
				snprintf(rp, sizeof rp, "%.*s.regions", (int)pl, path);
				FILE *r = fopen(rp, "w");
				if (!r) {
					error_plain("cannot write '%s'", rp);
					bad_out = 1;
				} else {
					avr_write_regions(img, r);
					if (fclose(r) != 0) {
						error_plain("cannot write '%s'", rp);
						bad_out = 1;
					}
				}
			}
		}
		avr_free(img);
		ir_free(ir);
	}
	types_reset();
	program_free(&p);
	fflush(stdout);
	diag_summary();
	if (rc != 0 || bad_out)
		return EXIT_USAGE;
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* --why after the chain: the stages after checks run (checkfree, which
 * only refuses, is left out, as for the chain), and what pass inline
 * removed is said (docs/passes.md §7). */
static void why_after_inline(const struct opts *o, struct ir_program *ir)
{
	int verify = want_verify(o);
	for (size_t i = 0; i < NSTAGES && diag_error_count() == 0; i++) {
		if (strcmp(ir_stages[i], "flatten") && strcmp(ir_stages[i], "async") &&
		    strcmp(ir_stages[i], "inline") && strcmp(ir_stages[i], "vectorize") &&
		    strcmp(ir_stages[i], "simd"))
			continue;
		ir_passes[i](ir);
		ir->stage = ir_stages[i];
		if (diag_error_count() == 0 && verify)
			verify_stage(ir, ir_stages[i]);
	}
	fflush(stderr);
	if (diag_error_count() == 0)
		opt_why_inlined(ir, o->why, stdout);
	if (diag_error_count() == 0)   /* what the stage simd did to it (docs/simd.md §5.5) */
		simd_print_why(ir, o->why, stdout);
}

/* ---- gyr size --driver (docs/drivers.md §4) ------------------------------- */

#define DRIVER_MAX_EXAMPLES 16   /* .gyr files in a driver's examples/ */

/* A use tree of the driver's that reaches into the HAL past hal.traits
 * (doc.pdf: "A driver is written against hal.traits, never against a
 * part or a host"): reported at it. hal.device, the types every manifest
 * is written in (a Pin a driver claims), names no part. Returns the
 * number reported. */
static int driver_use(struct node *t, const char *first, int depth)
{
	if (!t || depth > 8 || t->n == 0)
		return 0;
	const char *a = first ? first : t->list[0]->name;
	const char *b = first ? t->list[0]->name : t->n > 1 ? t->list[1]->name : NULL;
	if (strcmp(a, "hal") != 0)
		return 0;
	if (b) {
		if (strcmp(b, "traits") == 0 || strcmp(b, "device") == 0)
			return 0;
		error_at(t->sp, "a driver is written against hal.traits, never against a part or a "
			 "host (doc.pdf): it uses hal.%s", b);
		return 1;
	}
	int n = 0;
	for (uint32_t i = 0; t->a && i < t->a->n; i++)
		n += driver_use(t->a->list[i], a, depth + 1);
	return n;
}

/* Is examples/FILE built for part ([examples] in the driver's gyr.toml:
 * an example listed there for its parts only, any other for every part)? */
static int example_for(const struct ct_package *pk, const char *file, const char *part)
{
	size_t n = strlen(file);
	if (n > 4 && !strcmp(file + n - 4, ".gyr"))
		n -= 4;   /* the name without ".gyr"; a directory's is its name */
	for (int i = 0; i < pk->nexamples; i++) {
		const struct ct_example *e = &pk->examples[i];
		if (strlen(e->name) != n || strncmp(e->name, file, n))
			continue;
		for (int j = 0; j < e->nparts; j++)
			if (!strcmp(e->parts[j], part))
				return 1;
		return 0;
	}
	return 1;
}

static int cmp_names(const void *a, const void *b)
{
	return strcmp((const char *)a, (const char *)b);
}

/* gyr size --driver NAME|DIR [FILE.gyr...]: builds each example of the
 * driver (or each program given) for each part of its [size] table and
 * measures the driver's own bytes in it against the budget. */
static int size_driver(const struct opts *o)
{
	char dir[2048], toml[2100], src[2100], exdir[2100];
	struct stat st;
	int named = 0;
	if (strchr(o->driver, '/') || (stat(o->driver, &st) == 0 && S_ISDIR(st.st_mode))) {
		snprintf(dir, sizeof dir, "%s", o->driver);
	} else {
		named = 1;
		const char *std = o->std ? o->std : getenv("GYR_STD");
		if (!std || !*std)
			std = default_std(o->argv0);
		snprintf(dir, sizeof dir, "%s/drivers/%s", std && *std ? std : ".", o->driver);
	}
	size_t dl = strlen(dir);
	while (dl > 1 && dir[dl - 1] == '/')
		dir[--dl] = 0;
	snprintf(toml, sizeof toml, "%s/gyr.toml", dir);
	snprintf(src, sizeof src, "%s/src", dir);
	snprintf(exdir, sizeof exdir, "%s/examples", dir);
	if (stat(toml, &st) != 0 || stat(src, &st) != 0 || !S_ISDIR(st.st_mode)) {
		if (named)
			error_plain("size: no driver named '%s' in the standard library's drivers/ (a driver "
				    "is a gyr.toml and a src/ directory, docs/stdlib.md)", o->driver);
		else
			error_plain("size: no driver at %s (a driver is a gyr.toml and a src/ directory, "
				    "docs/stdlib.md)", dir);
		diag_summary();
		return EXIT_USAGE;
	}
	struct ct_package pk;
	if (ct_package_load(toml, &pk) != 0) {
		diag_summary();
		return EXIT_ERRORS;
	}
	static char ex[DRIVER_MAX_EXAMPLES][256];
	int nex = 0;
	/* Programs given: the driver is measured in them instead. */
	for (int k = 0; k < o->ninputs && nex < DRIVER_MAX_EXAMPLES; k++)
		snprintf(ex[nex++], sizeof ex[0], "%s", o->inputs[k]);
	DIR *d = o->ninputs ? NULL : opendir(exdir);
	struct dirent *e;
	while (d && (e = readdir(d)) != NULL) {
		size_t n = strlen(e->d_name);
		char sub[2400];
		struct stat ss;
		/* an example is a .gyr file, or a project directory (its own
		 * gyr.toml: a board of its own, docs/drivers.md §4) */
		int proj = e->d_name[0] != '.' && n < sizeof ex[0] &&
			   snprintf(sub, sizeof sub, "%s/%s/gyr.toml", exdir, e->d_name) <
			   (int)sizeof sub && stat(sub, &ss) == 0;
		if (!proj && (e->d_name[0] == '.' || n < 5 || strcmp(e->d_name + n - 4, ".gyr") ||
			      n >= sizeof ex[0]))
			continue;
		if (nex == DRIVER_MAX_EXAMPLES) {
			error_plain("size: %s has more than DRIVER_MAX_EXAMPLES = %d examples", exdir,
				    DRIVER_MAX_EXAMPLES);
			break;
		}
		snprintf(ex[nex++], sizeof ex[0], "%.*s", (int)sizeof ex[0] - 1, e->d_name);
	}
	if (d)
		closedir(d);
	if (!o->ninputs)
		qsort(ex, (size_t)nex, sizeof ex[0], cmp_names);
	if (!nex)
		error_plain("size: %s has no examples/*.gyr to measure the driver in", dir);
	if (!pk.nsize)
		error_plain("%s: [size] gives no budget, so there is nothing to check (doc.pdf: \"CI "
			    "fails if a build exceeds these\")", toml);
	if (diag_error_count()) {
		diag_summary();
		return EXIT_ERRORS;
	}
	char tier[12] = "-";
	if (pk.tier >= 0)
		snprintf(tier, sizeof tier, "%d", pk.tier);
	printf("driver    %s %s, tier %s, requires", pk.name[0] ? pk.name : o->driver,
	       pk.version[0] ? pk.version : "-", tier);
	for (int r = 0; r < pk.nrequires; r++)
		printf("%s %s", r ? "," : "", pk.requires[r]);
	printf("%s\n", pk.nrequires ? "" : " nothing");
	if (pk.ntested) {
		printf("hardware  tested on");
		for (int r = 0; r < pk.ntested; r++)
			printf("%s %s", r ? "," : "", pk.tested_on[r]);
		printf("\n");
	} else {
		printf("hardware  untested: [hardware] tested_on is empty (doc.pdf: a driver with no "
		       "hardware test belongs in drivers/contrib/ until a board run is listed)\n");
	}
	char *rsrc = realpath(src, NULL);
	int checked = 0, over = 0;
	for (int b = 0; b < pk.nsize; b++) {
		const struct ct_budget *bu = &pk.size[b];
		if (o->target && strcmp(o->target, bu->part))
			continue;
		uint32_t most = 0, ram = 0;
		int built = 0;
		for (int k = 0; k < nex; k++) {
			char path[2400];
			snprintf(path, sizeof path, "%s%s%.*s", o->ninputs ? "" : exdir,
				 o->ninputs ? "" : "/", (int)sizeof ex[0] - 1, ex[k]);   /* it fits */
			if (!o->ninputs && !example_for(&pk, ex[k], bu->part))
				continue;
			struct opts eo = *o;
			char pmain[2400];
			struct stat ps;
			eo.inputs[0] = path;
			if (!o->ninputs && stat(path, &ps) == 0 && S_ISDIR(ps.st_mode)) {
				snprintf(pmain, sizeof pmain, "%s/%s/src/main.gyr", exdir, ex[k]);
				eo.project = path;
				eo.inputs[0] = pmain;
			}
			eo.driver = NULL;
			eo.target = bu->part;
			eo.need_part = 1;
			eo.ninputs = 1;
			struct program p;
			int rc;
			if (!front_end(&eo, &p, &rc, 0) || rc != 0) {
				types_reset();
				program_free(&p);
				continue;
			}
			struct module *m = NULL;
			for (uint32_t i = 0; rsrc && i < p.nmods; i++)
				if (p.mods[i]->dir && !strcmp(p.mods[i]->dir, rsrc))
					m = p.mods[i];
			if (!m) {
				error_plain("size: %s does not use the driver (no `use %s`)", path,
					    pk.name[0] ? pk.name : o->driver);
				types_reset();
				program_free(&p);
				continue;
			}
			if (!checked) {
				for (uint32_t j = 0; j < m->nfiles; j++)
					for (uint32_t i = 0; i < m->files[j].root->n; i++)
						if (m->files[j].root->list[i]->kind == N_USE)
							driver_use(m->files[j].root->list[i]->a, NULL, 0);
				checked = 1;
			}
			uint32_t nf = 0;
			for (uint32_t j = 0; j < m->nfiles; j++)
				if (m->files[j].root->sp.file + 1 > nf)
					nf = m->files[j].root->sp.file + 1;
			uint8_t *files = calloc(nf ? nf : 1, 1);
			if (!files)
				abort();
			for (uint32_t j = 0; j < m->nfiles; j++)
				files[m->files[j].root->sp.file] = 1;
			struct ir_program *ir = NULL;
			struct avr_image *img = NULL;
			struct thumb_image *timg = NULL;
			uint32_t n = 0, r = 0, whole = 0;
			if (thumb_target(p.manifest)) {   /* the Thumb backend's image */
				timg = backend_thumb(&eo, &p, &ir);
				for (uint32_t i = 0; timg && i < timg->nstatics; i++) {
					const struct thumb_static *sv = &timg->statics[i];
					if (sv->space == IRS_RAM && sv->ir && sv->ir->sp.file < nf &&
					    files[sv->ir->sp.file])
						r += sv->size;
				}
				if (timg) {
					n = thumb_bytes_of_files(timg, files, nf);
					whole = thumb_flash_size(timg);
				}
			} else {
				img = backend(&eo, &p, &ir);
				for (uint32_t i = 0; img && i < img->nstatics; i++) {
					const struct avr_static *sv = &img->statics[i];
					if (sv->space == IRS_RAM && sv->ir && sv->ir->sp.file < nf &&
					    files[sv->ir->sp.file])
						r += sv->size;
				}
				if (img) {
					n = avr_bytes_of_files(img, files, nf);
					whole = img->flash_size;
				}
			}
			if (img || timg) {
				printf("%-9s %s: the driver's code %" PRIu32 " bytes, %" PRIu32 " bytes of RAM "
				       "(the image %" PRIu32 " bytes)\n", bu->part, ex[k], n, r, whole);
				if (n > most)
					most = n;
				if (r > ram)
					ram = r;
				built = 1;
			}
			free(files);
			thumb_free(timg);
			avr_free(img);
			ir_free(ir);
			types_reset();
			program_free(&p);
		}
		if (!built)
			continue;
		if (most > bu->bytes) {
			error_at(bu->sp, "the %s driver has %" PRIu32 " bytes on the %s, more than its "
				 "budget of %" PRIu64, pk.name, most, bu->part, bu->bytes);
			over = 1;
		} else if (pk.ram && ram > pk.ram) {
			error_plain("%s: the %s driver has %" PRIu32 " bytes of RAM, more than [size] ram = "
				    "%" PRIu64, toml, pk.name, ram, pk.ram);
			over = 1;
		} else {
			printf("%-9s under budget: %" PRIu32 " of %" PRIu64 " bytes\n", bu->part, most,
			       bu->bytes);
		}
	}
	free(rsrc);
	if (o->target && !over && !diag_error_count()) {
		int any = 0;
		for (int b = 0; b < pk.nsize; b++)
			any |= !strcmp(pk.size[b].part, o->target);
		if (!any)
			error_plain("%s: [size] gives no budget for %s", toml, o->target);
	}
	fflush(stdout);
	diag_summary();
	return diag_error_count() || over ? EXIT_ERRORS : EXIT_OK;
}

/* gyr size --accel (docs/accel.md §6): a line per accelerated trait the
 * program uses: the implementation it resolved to, its module, the bytes
 * of that module in the image and why. */
static void size_accel(const struct opts *o, struct program *p)
{
	struct ir_program *ir = NULL;
	struct avr_image *img = NULL;
	struct thumb_image *timg = NULL;
	if (thumb_target(p->manifest))
		timg = backend_thumb(o, p, &ir);
	else
		img = backend(o, p, &ir);
	if (img || timg) {
		printf("%-9s %s\n", "accel", p->manifest->name);
		for (uint32_t i = 0; i < p->naccel; i++) {
			const struct accel_choice *a = &p->accel[i];
			uint32_t flash[2] = {0, 0}, ram[2] = {0, 0};
			for (int k = 0; k < 2; k++) {
				const struct module *m = k ? a->hard : a->soft;
				uint32_t nf = 0;
				for (uint32_t j = 0; m && j < m->nfiles; j++)
					if (m->files[j].root->sp.file + 1 > nf)
						nf = m->files[j].root->sp.file + 1;
				uint8_t *files = calloc(nf ? nf : 1, 1);
				if (!files)
					abort();
				for (uint32_t j = 0; m && j < m->nfiles; j++)
					files[m->files[j].root->sp.file] = 1;
				flash[k] = timg ? thumb_bytes_of_files(timg, files, nf)
						: avr_bytes_of_files(img, files, nf);
				for (uint32_t j = 0; timg && j < timg->nstatics; j++) {
					const struct thumb_static *sv = &timg->statics[j];
					if (sv->space == IRS_RAM && sv->ir && sv->ir->sp.file < nf &&
					    files[sv->ir->sp.file])
						ram[k] += sv->size;
				}
				for (uint32_t j = 0; img && j < img->nstatics; j++) {
					const struct avr_static *sv = &img->statics[j];
					if (sv->space == IRS_RAM && sv->ir && sv->ir->sp.file < nf &&
					    files[sv->ir->sp.file])
						ram[k] += sv->size;
				}
				free(files);
			}
			char why[200];
			int h = a->hard != NULL;
			accel_why(p, a, why, sizeof why);
			if (flash[h] || ram[h])
				printf("%-9s %s  %s  %" PRIu32 " bytes of flash, %" PRIu32 " of RAM  (%s)\n",
				       a->name, h ? "hardware" : "software", (h ? a->hard : a->soft)->name,
				       flash[h], ram[h], why);
			else   /* the module is used, and nothing of the trait is called */
				printf("%-9s %s  %s  not called  (%s)\n", a->name, h ? "hardware" : "software",
				       (h ? a->hard : a->soft)->name, why);
			if (h && (flash[0] || ram[0]))
				printf("%-9s software  %s  %" PRIu32 " bytes of flash, %" PRIu32 " of RAM  (what "
				       "the program still calls of it)\n", "", a->soft->name, flash[0], ram[0]);
		}
		if (!p->naccel)
			printf("%-9s the program uses no accelerated trait\n", "");
	}
	thumb_free(timg);
	avr_free(img);
	ir_free(ir);
}

static void size_stacks(const struct opts *o, struct program *p);

/* gyr size: the per-function and per-static byte table (docs/avr.md
 * §11), or the reports that need only the IR (docs/passes.md §7,
 * docs/async.md §11), after the passes up to checks (--why, --checks) or
 * up to async (--tasks); each report flag adds one. */
/* gyr size --shader NAME (docs/shader.md §15): each stage's kernel in the
 * image, by its function's name. */
struct shsize {
	const struct ir_program *ir;
	const struct a64_image *a64;
	const struct thumb_image *th;
	int rv;
};

static int fn_named(const char *have, const char *want)
{
	size_t h = strlen(have), w = strlen(want);
	return !strcmp(have, want) || (h > w && have[h - w - 1] == '.' && !strcmp(have + h - w, want));
}

static uint32_t shader_fn_bytes(void *ctx, const char *fn, uint32_t *instrs, uint32_t *checks)
{
	struct shsize *s = ctx;
	uint32_t bytes = 0;
	*instrs = *checks = 0;
	for (uint32_t i = 0; s->a64 && i < s->a64->nfuncs; i++) {
		const struct host_func_rec *f = &s->a64->funcs[i];
		if (!fn_named(f->name, fn))
			continue;
		bytes = f->size;
		if (s->a64->host->arch != HOST_ARCH_X86_64) {
			*instrs = f->instrs;
			continue;
		}
		const uint8_t *code = s->a64->text + (f->vaddr - s->a64->text_vaddr);
		char buf[128];
		for (size_t at = 0; at < f->size;) {
			size_t n = x64_disasm(code + at, f->size - at, f->vaddr + at, buf, sizeof buf);
			at += n ? n : 1;
			(*instrs)++;
		}
	}
	for (uint32_t i = 0; s->th && i < s->th->nfns; i++) {
		const struct thumb_fn *f = &s->th->fns[i];
		if (!fn_named(f->name, fn) || f->addr < s->th->base)
			continue;
		bytes = f->size;
		const uint8_t *code = s->th->bytes + (f->addr - s->th->base);
		for (uint32_t at = 0; at + 1 < f->size;) {
			uint16_t hw = (uint16_t)(code[at] | code[at + 1] << 8);
			int wide = s->rv ? (hw & 3) == 3 : (hw >> 11) >= 0x1d;
			at += wide ? 4 : 2;
			(*instrs)++;
		}
	}
	for (uint32_t i = 0; s->ir && i < s->ir->nchecks; i++)
		if (s->ir->checks[i].f && fn_named(s->ir->checks[i].f->name, fn))
			(*checks)++;
	return bytes;
}

static void size_shader(const struct opts *o, struct program *p)
{
	struct shsize s = {0};
	if (p->host_mf) {
		struct host_build hb;
		char path[4200];
		image_path(o, path, sizeof path);
		if (!o->output)
			path[strlen(path) - 4] = '\0';
		if (host_backend(o, p, &hb, path) == 0) {
			s.ir = hb.ir;
			s.a64 = hb.a64;
			shader_print_size(p, o->shader, shader_fn_bytes, &s, stdout);
		}
		host_build_free(&hb);
	} else if (thumb_target(p->manifest)) {
		struct ir_program *ir = NULL;
		struct thumb_image *img = backend_thumb(o, p, &ir);
		if (img) {
			s.ir = ir;
			s.th = img;
			s.rv = p->manifest->riscv.present;
			shader_print_size(p, o->shader, shader_fn_bytes, &s, stdout);
		}
		thumb_free(img);
		ir_free(ir);
	} else {
		error_plain("size --shader: the %s's backend has no table for it yet (a host, an Arm or "
			    "a RISC-V part)", p->manifest ? p->manifest->name : "target");
	}
}

int cmd_size(const struct opts *o)
{
	if (o->lib)
		return cmd_lib(o);
	if (o->compare) {
		error_plain("size: --compare requires --lib NAME");
		return EXIT_USAGE;
	}
	if (o->driver)
		return size_driver(o);
	if (o->ninputs == 0) {
		error_plain("size: no input files");
		return EXIT_USAGE;
	}
	struct program p;
	int rc;
	int table = !o->why && !o->checks && !o->tasks && !o->traps && !o->stacks && !o->events && !o->mpu;
	if (front_end(o, &p, &rc, 0)) {
		if (o->shader) {   /* docs/shader.md §15 */
			size_shader(o, &p);
		} else if (o->accel) {   /* docs/accel.md §6 */
			size_accel(o, &p);
		} else if (o->stacks) {  /* the front end's (docs/stacks.md §6) */
			size_stacks(o, &p);
		} else if (o->mpu) {   /* the guards' region table (docs/security.md §7) */
			if (!guard_granule(&p)) {
				error_plain("size --mpu: the program has no guards (they need [security] mpu = "
					    "\"guard\" in gyr.toml and a part whose PROTECT the backend programs)");
			} else if (thumb_target(p.manifest)) {
				struct ir_program *ir = NULL;
				struct thumb_image *img = backend_thumb(o, &p, &ir);
				if (img && img->guard && img->guard_pmp)   /* docs/security.md §10 */
					guard_print_pmp(img->guard, img->guard_pmp, p.manifest->protect.regions, stdout);
				else if (img && img->guard)
					guard_print(img->guard, img->guard_mpu, p.manifest->protect.regions, stdout);
				thumb_free(img);
				ir_free(ir);
			} else {
				error_plain("size --mpu: the %s's backend makes no guards", p.manifest->name);
			}
		} else if (table && p.host_mf && o->unsafe) {   /* docs/cabi.md §8, docs/simd.md §8 */
			struct ir_program *ir = pipeline(o, &p, NSTAGES - 1, want_verify(o));
			fflush(stderr);
			if (diag_error_count() == 0)
				cabi_print_unsafe(&p, ir, NULL, stdout);
			ir_free(ir);
		} else if (table && p.host_mf) {   /* docs/host.md §10 */
			size_host(o, &p);
		} else if (table && thumb_target(p.manifest)) {
			struct ir_program *ir = NULL;
			struct thumb_image *img = backend_thumb(o, &p, &ir);
			if (img && o->unsafe) {   /* docs/cabi.md §8 */
				cabi_print_unsafe(&p, ir, img->clink, stdout);
			} else if (img) {
				thumb_print_size(img, stdout);
				cabi_print_size(img->clink, stdout);   /* docs/link.md §8 */
				cabi_print_gyr(&p, img->clink, img, thumb_flash_size(img), stdout, ir->log);
				program_print_size(&p, stdout);
			}
			thumb_free(img);
			ir_free(ir);
		} else if (table) {
			struct ir_program *ir = NULL;
			struct avr_image *img = backend(o, &p, &ir);
			if (img && o->unsafe)
				cabi_print_unsafe(&p, ir, NULL, stdout);
			else if (img)
				avr_print_size(img, stdout);
			avr_free(img);
			ir_free(ir);
		} else {
			/* --traps: the blocks before async lowering replaces them,
			 * then the traps after it (docs/passes.md §7). */
			size_t stop = 0;
			while (strcmp(ir_stages[stop], o->tasks ? "async" : o->traps ? "flatten"
				      : o->events ? "events" : "checks"))
				stop++;
			struct ir_program *ir = pipeline(o, &p, stop, want_verify(o));
			arena ta = {0};
			struct opt_sites blocks = {0};
			if (o->traps && diag_error_count() == 0) {
				opt_block_sites(ir, &ta, &blocks);
				if (!o->tasks) {
					pass_async(ir);
					ir->stage = "async";
					if (diag_error_count() == 0 && want_verify(o))
						verify_stage(ir, "async");
				}
			}
			fflush(stderr);
			if (diag_error_count() == 0) {
				if (o->why && opt_why(ir, o->why, stdout) != 0)
					error_plain("size: no function named '%s' in the program", o->why);
				if (o->why && diag_error_count() == 0 && !o->tasks)
					why_after_inline(o, ir);
				if (o->checks && diag_error_count() == 0)
					opt_print_checks(ir, stdout);
				if (o->traps && diag_error_count() == 0)
					opt_print_traps(ir, &blocks, stdout);
				if (o->tasks && diag_error_count() == 0)
					async_print_tasks(ir, stdout);
				if (o->events && diag_error_count() == 0)
					events_print(ir, stdout);
			}
			arena_free(&ta);
			ir_free(ir);
		}
	}
	types_reset();
	program_free(&p);
	fflush(stdout);
	diag_summary();
	if (rc != 0)
		return EXIT_USAGE;
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* gyr stack and gyr timing (docs/stack.md): build, then print the
 * analysis the build made. gyr timing takes an optional function name
 * (an input that is not a .gyr file). */
static int analysis(const struct opts *o, int timing)
{
	const char *name = timing ? "timing" : "stack", *fn = NULL;
	struct opts d = *o;
	d.ninputs = 0;
	for (int k = 0; k < o->ninputs; k++) {
		if (timing && !fn && !ends_with(o->inputs[k], ".gyr"))
			fn = o->inputs[k];
		else
			d.inputs[d.ninputs++] = o->inputs[k];
	}
	if (d.ninputs == 0) {
		error_plain("%s: no input files", name);
		return EXIT_USAGE;
	}
	struct program p;
	int rc;
	if (front_end(&d, &p, &rc, 0)) {
		struct ir_program *ir = NULL;
		struct avr_image *img = NULL;
		struct thumb_image *timg = NULL;
		const struct stack_info *si = NULL;
		if (p.host_mf && p.host_mf->arch == HOST_ARCH_WASM32) {
			if (timing) {
				error_plain("timing: WebAssembly instruction times depend on the engine; use gyr bench");
			} else {
				struct host_build hb;
				host_backend(&d, &p, &hb, name);
				host_build_free(&hb);
			}
		} else if (thumb_target(p.manifest)) {
			timg = backend_thumb(&d, &p, &ir);
			si = timg ? timg->stack : NULL;
		} else {
			img = backend(&d, &p, &ir);
			si = img ? img->stack : NULL;
		}
		fflush(stderr);
		if (si && !timing)
			stack_print(si, stdout);
		if (si && timing && timing_print(si, fn, stdout) != 0)
			error_plain("timing: no function named '%s' in the image (a function the middle end "
				    "inlined everywhere has no code of its own: gyr size --why %s)", fn, fn);
		if (si && timing && !fn)
			contract_print(&p, si, stdout);
		avr_free(img);
		thumb_free(timg);
		ir_free(ir);
	}
	types_reset();
	program_free(&p);
	fflush(stdout);
	diag_summary();
	if (rc != 0)
		return EXIT_USAGE;
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

int cmd_stack(const struct opts *o)
{
	return analysis(o, 0);
}

int cmd_timing(const struct opts *o)
{
	return analysis(o, 1);
}

/* ---- gyr sim (docs/sim.md) ------------------------------------------------ */

/* The simulator's device table from the manifest (docs/sim.md §2): the
 * memory map, the ports (PINx, DDRx, PORTx of each port that has pins),
 * and the models by kind with the registers the manifest's SYSTEM,
 * TIMER0, TIMER1, PIN_CHANGES, USARTS, ENABLES and FLAGS name (docs/manifest.md
 * §14). Nothing here names a part. */
static uint8_t field_mask(const struct mf_reg *r, const char *name)
{
	return (uint8_t)manifest_field(r, name, NULL);
}

static void dev_reg(struct sim_device *dev, int role, const struct mf_reg *r)
{
	if (!r)
		return;
	dev->reg[role] = r->addr;
	snprintf(dev->reg_name[role], sizeof dev->reg_name[role], "%s", r->name);
}

/* An interrupt source of vector v, from its ENABLES and FLAGS entries. */
static struct sim_irq *dev_irq(const struct manifest *m, struct sim_device *dev, int src, int v)
{
	const struct mf_enable *en = v > 0 ? manifest_enable(m, (uint32_t)v) : NULL;
	const struct mf_enable *fl = v > 0 ? manifest_flag(m, (uint32_t)v) : NULL;
	if (!en || !fl) {
		if (v > 0)
			error_plain("the %s manifest gives vector %s no %s, which the simulator needs", m->name,
				    m->vectors[v], !en ? "enable (ENABLES)" : "flag (FLAGS)");
		return NULL;
	}
	if (dev->nirqs == SIM_MAX_IRQS) {
		error_plain("the %s manifest has more than SIM_MAX_IRQS = %d interrupts the simulator "
			    "models", m->name, SIM_MAX_IRQS);
		return NULL;
	}
	struct sim_irq *q = &dev->irqs[dev->nirqs++];
	memset(q, 0, sizeof *q);
	q->src = (uint8_t)src;
	q->vec = (uint8_t)v;
	q->en = en->addr, q->en_mask = (uint8_t)en->mask;
	q->fl = fl->addr, q->fl_mask = (uint8_t)fl->mask;
	memset(q->pins, 0xFF, sizeof q->pins);
	snprintf(q->name, sizeof q->name, "%s", m->vectors[v]);
	return q;
}

static int device_from_manifest(const struct manifest *m, struct sim_device *dev)
{
	int before = diag_error_count();
	memset(dev, 0, sizeof *dev);
	snprintf(dev->name, sizeof dev->name, "%s", m->name);
	dev->clock_hz = m->clock_hz;
	dev->flash_size = m->flash.size;
	dev->avr5 = m->arch && !strcmp(m->arch, "Avr5");
	dev->vector_words = m->vector_words;
	dev->sram_start = (uint16_t)m->sram.start;
	dev->sram_size = (uint16_t)m->sram.size;
	dev->reserved = m->reserved;
	dev->io_base = m->io_base;
	dev->io_bit_end = m->io_bit_end;
	dev->io_end = m->io_end;
	dev->wake_cycles = 6;
	dev->reset_delay = 14 + m->clock_hz * 64 / 1000;
	dev->int0_pin = 0xFF;
	if (!m->clock_hz || m->flash.size < 2 || (m->flash.size & (m->flash.size - 1)) ||
	    m->flash.size > 65536 || m->io_base != 0x20 || m->sram.start < m->io_end ||
	    m->sram.start > 0x20 + SIM_IO_SPAN || m->sram.size == 0 ||
	    m->sram.start + m->sram.size > 0x10000 || m->reserved > 8 || m->reserved >= m->sram.size)
		error_plain("the %s manifest's memory map is not one the simulator models (a power-of-two "
			    "flash of at most 64 KiB, I/O from 0x20, SRAM from at most 0x%x, at most 8 "
			    "reserved bytes)", m->name, 0x20 + SIM_IO_SPAN);
	/* The ports, in the order their pins come; pin p is port p / 8. */
	for (uint32_t k = 0; k < m->npins; k++) {
		const struct mf_pin *pn = &m->pins[k];
		unsigned port = 0;
		while (port < dev->nports && dev->ports[port].letter != (char)pn->port)
			port++;
		if (port == dev->nports) {
			if (dev->nports == SIM_MAX_PORTS) {
				error_plain("the %s manifest has more than SIM_MAX_PORTS = %d ports", m->name,
					    SIM_MAX_PORTS);
				break;
			}
			struct sim_port *pt = &dev->ports[dev->nports++];
			pt->letter = (char)pn->port;
			char n[3][8];
			snprintf(n[0], sizeof n[0], "PIN%c", pn->port);
			snprintf(n[1], sizeof n[1], "DDR%c", pn->port);
			snprintf(n[2], sizeof n[2], "PORT%c", pn->port);
			const struct mf_reg *r[3] = {manifest_reg(m, n[0]), manifest_reg(m, n[1]),
						     manifest_reg(m, n[2])};
			for (int j = 0; j < 3; j++)
				if (!r[j] || r[j]->size != 1)
					error_plain("the %s manifest has pins on port %c and no one-byte register %s",
						    m->name, pn->port, n[j]);
			pt->pin = r[0] ? r[0]->addr : 0;
			pt->ddr = r[1] ? r[1]->addr : 0;
			pt->port = r[2] ? r[2]->addr : 0;
		}
		if (pn->bit > 7)
			continue;
		unsigned p = 8 * port + pn->bit;
		dev->ports[port].mask |= (uint8_t)(1u << pn->bit);
		snprintf(dev->pin_names[p], sizeof dev->pin_names[p], "%s", pn->name);
		if (p + 1 > dev->npins)
			dev->npins = (uint8_t)(p + 1);
	}
	/* SYSTEM's registers and fields. */
	const struct mf_system *sy = &m->sys;
	dev_reg(dev, SIM_SLEEP, sy->sleep);
	dev_reg(dev, SIM_PUD, sy->pull_ups);
	dev_reg(dev, SIM_ISC, sy->int_sense);
	dev_reg(dev, SIM_RSTF, sy->reset_flags);
	dev_reg(dev, SIM_WDT, sy->watchdog);
	if (sy->sleep) {
		int lsb = 0;
		dev->se = field_mask(sy->sleep, "se");
		dev->sm_mask = (uint8_t)manifest_field(sy->sleep, "sm", &lsb);
		dev->sm_lsb = (uint8_t)lsb;
	}
	dev->pud = field_mask(sy->pull_ups, "pud");
	dev->porf = field_mask(sy->reset_flags, "porf");
	dev->wdrf = field_mask(sy->reset_flags, "wdrf");
	dev->wdif = field_mask(sy->watchdog, "wdif");
	dev->wdie = field_mask(sy->watchdog, "wdie");
	dev->wdp3 = field_mask(sy->watchdog, "wdp3");
	dev->wdce = field_mask(sy->watchdog, "wdce");
	dev->wde = field_mask(sy->watchdog, "wde");
	dev->wdp = field_mask(sy->watchdog, "wdp");
	if (!sy->sleep || !sy->reset_flags || !sy->watchdog || !sy->int_sense || !sy->pull_ups)
		error_plain("the %s manifest's SYSTEM does not name the sleep, pull-up, INT0 sense, reset "
			    "flag and watchdog registers the simulator models", m->name);
	/* The interrupt sources: INT0, the pin change banks, Timer0, WDT. */
	const struct mf_irq *int0 = manifest_irq(m, "INT0");
	if (int0 && int0->npins == 1 && dev_irq(m, dev, SIM_INT0, manifest_vector(m, "INT0"))) {
		const struct mf_pin *pn = &m->pins[int0->pins[0]];
		for (unsigned k = 0; k < dev->nports; k++)
			if (dev->ports[k].letter == (char)pn->port)
				dev->int0_pin = (uint8_t)(8 * k + pn->bit);
	}
	for (uint32_t k = 0; k < m->npcints; k++) {
		struct sim_irq *q = dev_irq(m, dev, SIM_PCINT, (int)m->pcints[k].vector);
		const struct mf_irq *pi = manifest_irq(m, m->vectors[m->pcints[k].vector]);
		if (!q || !pi)
			continue;
		q->pcmsk = m->pcints[k].mask->addr;
		for (uint32_t b = 0; b < pi->npins && b < 8; b++) {
			const struct mf_pin *pn = &m->pins[pi->pins[b]];
			for (unsigned j = 0; j < dev->nports; j++)
				if (dev->ports[j].letter == (char)pn->port)
					q->pins[b] = (uint8_t)(8 * j + pn->bit);
		}
	}
	const struct mf_timer8 *t0 = &m->timer0;
	if (t0->control_b) {
		dev_reg(dev, SIM_T0A, t0->control_a);
		dev_reg(dev, SIM_T0B, t0->control_b);
		dev_reg(dev, SIM_T0CNT, t0->count);
		dev_reg(dev, SIM_T0OCA, t0->compare_a);
		dev_reg(dev, SIM_T0OCB, t0->compare_b);
		dev_reg(dev, SIM_T0PS, t0->prescaler);
		dev_irq(m, dev, SIM_T0OVF, t0->overflow);
		dev_irq(m, dev, SIM_T0CMPA, t0->match_a);
		dev_irq(m, dev, SIM_T0CMPB, t0->match_b);
	}
	const struct mf_timer16 *t1 = &m->timer1;
	if (t1->control_b) {
		dev_reg(dev, SIM_T1A, t1->control_a);
		dev_reg(dev, SIM_T1B, t1->control_b);
		dev_reg(dev, SIM_T1CNT, t1->count);
		dev_reg(dev, SIM_T1OCA, t1->compare_a);
		dev_reg(dev, SIM_T1OCB, t1->compare_b);
		if (t1->small) {
			dev_reg(dev, SIM_T1TOP, t1->top);
			dev->t1_small = 1;
		}
		dev_irq(m, dev, SIM_T1OVF, t1->overflow);
		dev_irq(m, dev, SIM_T1CMPA, t1->match_a);
		dev_irq(m, dev, SIM_T1CMPB, t1->match_b);
	}
	for (uint32_t k = 0; sy->watchdog && k < m->nenables; k++)
		if (m->enables[k].addr == sy->watchdog->addr)
			dev_irq(m, dev, SIM_WDTI, (int)m->enables[k].vector);
	for (uint32_t k = 0; k < m->nusarts && dev->nusarts < SIM_MAX_USARTS; k++) {
		const struct mf_usart *u = &m->usarts[k];
		const struct mf_pin *pn = &m->pins[u->tx];
		struct sim_usart *d = &dev->usarts[dev->nusarts++];
		*d = (struct sim_usart){u->control_a->addr, u->control_b->addr, u->control_c->addr,
					u->baud->addr, u->data->addr, 0};
		for (unsigned j = 0; j < dev->nports; j++)
			if (dev->ports[j].letter == (char)pn->port)
				d->tx = (uint8_t)(8 * j + pn->bit);
	}
	if (m->usi.control) {
		const struct mf_usi *u = &m->usi;
		const struct mf_pin *ps = &m->pins[u->sda], *pc = &m->pins[u->scl];
		dev->usi = (struct sim_usi){u->data->addr, u->buffer->addr, u->status->addr,
					    u->control->addr, 0, 0};
		for (unsigned j = 0; j < dev->nports; j++) {
			if (dev->ports[j].letter == (char)ps->port)
				dev->usi.sda = (uint8_t)(8 * j + ps->bit);
			if (dev->ports[j].letter == (char)pc->port)
				dev->usi.scl = (uint8_t)(8 * j + pc->bit);
		}
	}
	/* Every register, by name: the trace's names, and the ones no model
	 * owns (stores to them are kept and warned about). */
	dev->nunmodelled = 0;
	for (uint32_t k = 0; k < m->nregs; k++) {
		const struct mf_reg *mr = &m->regs[k];
		if (mr->addr < 0x20 || mr->addr >= m->sram.start)
			continue;
		if (dev->nunmodelled == SIM_MAX_UNMODELLED) {
			error_plain("the %s manifest names more than SIM_MAX_UNMODELLED = %d registers", m->name,
				    SIM_MAX_UNMODELLED);
			break;
		}
		snprintf(dev->unmodelled_name[dev->nunmodelled], sizeof dev->unmodelled_name[0], "%s",
			 mr->name);
		dev->unmodelled_addr[dev->nunmodelled++] = mr->addr;
	}
	return diag_error_count() == before ? 0 : -1;
}

/* The Cortex-M simulator's machine from a Cortex-M part's manifest
 * (docs/sim_rp2.md §2): its memory map, its peripheral blocks by model,
 * its pins and the names of its interrupts. A block whose model the
 * simulator lacks is a stand-in that refuses every access. */
static int cm_machine_from_manifest(const struct manifest *mf, struct cm_machine *m)
{
	memset(m, 0, sizeof *m);
	snprintf(m->name, sizeof m->name, "%s", mf->name);
	int v8 = manifest_arm_mainline(mf->arch);   /* ARMv7E-M or ARMv8-M Main */
	const struct mf_riscv *rv = &mf->riscv;
	if (rv->present) {
		/* a RISC-V part (docs/manifest.md §24, docs/sim_rv32.md §2): every
		 * core an RV32 core with the flags of its ISA */
		unsigned fl = RV_ON | (rv->isa.e ? RV_E : 0) | (rv->isa.a ? 0 : RV_NO_A) |
			      (rv->isa.m ? 0 : RV_NO_M) | (rv->isa.zb ? RV_ZB : 0);
		for (int k = 0; k < CM_MAX_CORES; k++)
			m->rv[k] = (uint8_t)fl;
		m->rv_irqc = !strcmp(rv->irqc, "c3") ? RV_IRQC_C3 : !strcmp(rv->irqc, "xh3irq") ? RV_IRQC_XH3IRQ
			: RV_IRQC_NONE;
		m->rv_timing = !strcmp(rv->timing, "c3") ? RV_TIMING_C3 : RV_TIMING_HAZARD3;
		/* the PMP of PROTECT (docs/manifest.md §28, docs/sim_rv32.md §5.1);
		 * the ESP32-C3's core writes an access fault's address to mtval */
		if (mf->protect.kind == MF_PROT_PMP || mf->protect.kind == MF_PROT_PMP_NAPOT) {
			m->rv_pmp = mf->protect.regions;
			for (m->rv_pmp_grain = 0; (4u << m->rv_pmp_grain) < mf->protect.granule; m->rv_pmp_grain++)
				;
			m->rv_pmp_napot = mf->protect.kind == MF_PROT_PMP_NAPOT;
		}
		m->rv_mtval = m->rv_timing == RV_TIMING_C3;
	} else if (!mf->cortex.present || (strcmp(mf->arch, "ArmV6m") && !v8)) {
		error_plain("the Cortex-M simulator runs ARMv6-M, ARMv7E-M and ARMv8-M Main parts with CORTEX "
			    "in their manifest; the %s is %s", mf->name, mf->arch);
		return -1;
	}
	m->arch = !v8 ? CM_V6M : !strcmp(mf->arch, "ArmV7em") ? CM_V7EM : CM_V8M_MAIN;
	m->fpu = (uint8_t)(v8 && mf->caps.present && mf->caps.fpu32);
	m->mpu = v8 && mf->protect.kind == MF_PROT_PMSAV8 ? mf->protect.regions : 0;
	if (mf->imagedef.present) {
		m->imagedef_at = mf->flash.start;
		m->imagedef_scan = mf->imagedef.within;
	}
	/* a part that names its cores (CORES, docs/manifest.md §25: the
	 * ESP32-C6) gets the core its image starts on; a loaded core (its LP
	 * core) joins with task 59 */
	m->ncores = (uint8_t)(mf->ncores ? 1 : mf->caps.present ? mf->caps.cores : 1);
	/* a loaded core (LOADED_CORES, docs/sim_esp.md §15): the next core,
	 * held until its loader starts it, at its own clock, its interrupts
	 * one line its sources share */
	for (uint32_t k = 1; k < mf->ncores && m->ncores < CM_MAX_CORES; k++) {
		const struct mf_core *lc = &mf->cores[k];
		if (!lc->load.present || m->lp_core)
			continue;
		m->rv[m->ncores] = (uint8_t)(RV_ON | (lc->isa.e ? RV_E : 0) | (lc->isa.a ? 0 : RV_NO_A) |
					     (lc->isa.m ? 0 : RV_NO_M) | (lc->isa.zb ? RV_ZB : 0));
		m->core_clock[m->ncores] = lc->clock_hz;
		m->lp_core = (uint8_t)(m->ncores + 1);
		m->lp_line = lc->load.line;
		for (uint32_t b = 0; b < lc->load.nsources && b < 32; b++)
			m->lp_src[b] = (uint8_t)(lc->load.source[b] >= 1 ? lc->load.source[b] : 0);
		m->ncores++;
	}
	m->prio_bits = mf->cortex.prio_bits;
	/* a RISC-V part's VECTORS[1 + n] is source n (docs/manifest.md §24);
	 * the simulator models its first CM_MAX_IRQS sources */
	if (rv->present) {
		uint32_t sources = mf->nvectors > 1 ? mf->nvectors - 1 : 1;
		m->nirqs = (uint8_t)(sources > CM_MAX_IRQS ? CM_MAX_IRQS : sources);
	} else
		m->nirqs = mf->cortex.irqs;
	m->clock_hz = mf->clock_hz;
	m->boot = rv->present ? rv->boot : mf->cortex.vectors;
	if (mf->boot2.present && mf->boot2.size >= 4 && mf->boot2.size <= 1024) {
		m->stage2_at = mf->boot2.at, m->stage2_size = mf->boot2.size;
		m->stage2_load = mf->boot2.load, m->stage2_crc = mf->boot2.crc;
	}
	m->uf2_family = mf->uf2.present ? mf->uf2.family : 0;
	m->cpuid = mf->cortex.cpuid;
	m->systick_ref = mf->cortex.systick_ref_hz ? (uint32_t)(mf->clock_hz / mf->cortex.systick_ref_hz) : 0;
	if (m->ncores < 1 || m->ncores > CM_MAX_CORES || m->nirqs > CM_MAX_IRQS) {
		error_plain("the %s has %u cores and %u interrupts; the simulator models up to "
			    "CM_MAX_CORES = %d and CM_MAX_IRQS = %d", mf->name, m->ncores, m->nirqs,
			    CM_MAX_CORES, CM_MAX_IRQS);
		return -1;
	}
	if (mf->nregions + mf->nblocks > CM_MAX_REGIONS || mf->nblocks > CM_MAX_PERIPHS) {
		error_plain("the %s has %u memory regions and %u blocks; the simulator takes "
			    "CM_MAX_REGIONS = %d in all and CM_MAX_PERIPHS = %d blocks", mf->name,
			    mf->nregions, mf->nblocks, CM_MAX_REGIONS, CM_MAX_PERIPHS);
		return -1;
	}
	for (uint32_t i = 0; i < mf->nregions; i++) {
		const struct mf_region *g = &mf->regions[i];
		struct cm_region *r = &m->regions[m->nregions++];
		snprintf(r->name, sizeof r->name, "%s", g->name);
		r->base = g->start, r->size = g->size;
		r->kind = g->write ? CM_MEM_RAM : CM_MEM_ROM;
		r->exec = g->exec, r->cost = g->cost, r->wait = g->wait;
		r->miss = g->miss, r->line = g->line;
		r->mirror = g->mirror;   /* MIRRORS (§24.2): the same indices, the regions come first */
		if (g->kept && i < 64)   /* POWER (§26): through a sleep that resets */
			m->kept |= (uint64_t)1 << i;
	}
	/* the mask ROM a run that calls into it loads (docs/sim_esp.md §14) */
	if (mf->maskrom.present) {
		snprintf(m->maskrom_file, sizeof m->maskrom_file, "%s", mf->maskrom.file);
		memcpy(m->maskrom_sha, mf->maskrom.sha256, sizeof m->maskrom_sha);
		m->maskrom_regions = mf->maskrom.regions;
	}
	/* the boot ROM's stand-in where SWD describes its table (docs/sim_rp2.md
	 * §2.3) */
	if (mf->swd.present && mf->swd.nmagic == 3 && m->nregions < CM_MAX_REGIONS - mf->nblocks) {
		struct cm_region *r = &m->regions[m->nregions++];
		snprintf(r->name, sizeof r->name, "bootrom");
		r->base = 0, r->size = CM_ROM_SIZE;
		r->kind = CM_MEM_ROM, r->exec = 1, r->cost = 2;
		m->rom = (uint8_t)m->nregions;
		m->rom_at = mf->swd.rom_at, m->rom_table = mf->swd.table, m->rom_flags = mf->swd.flags;
		m->rom_cpacr = mf->swd.rom_cpacr;
		memcpy(m->rom_magic, mf->swd.magic, 3);
	}
	int clocks = 0, matrix = 0;
	for (uint32_t i = 0; i < mf->nblocks; i++) {
		const struct mf_block *b = &mf->blocks[i];
		struct cm_periph_cfg *c = &m->periphs[m->nperiphs];
		int known = 0;
		for (int j = 0; cms_periph_kinds[j]; j++)
			known |= !strcmp(cms_periph_kinds[j]->kind, b->model) &&
				 strcmp(b->model, "absent") && strcmp(b->model, "testio");
		snprintf(c->kind, sizeof c->kind, "%s", known ? b->model : "absent");
		snprintf(c->name, sizeof c->name, "%s", b->name);
		c->base = b->base, c->size = b->size;
		for (uint32_t k = 0; k < b->nparams; k++) {
			snprintf(c->params[k].key, sizeof c->params[k].key, "%s", b->params[k].key);
			c->params[k].value = b->params[k].value;
		}
		c->nparams = (uint8_t)b->nparams;
		if (!strcmp(b->model, "clocks")) {
			clocks = 1;
			if (c->nparams < CM_MAX_PARAMS) {   /* the ring oscillator: DEVICE.osc */
				snprintf(c->params[c->nparams].key, sizeof c->params[0].key, "rosc");
				c->params[c->nparams++].value = (uint32_t)mf->osc_hz;
			}
		}
		matrix |= !strcmp(c->kind, "intmatrix");
		struct cm_region *r = &m->regions[m->nregions++];
		snprintf(r->name, sizeof r->name, "%s", b->name);
		r->base = b->base, r->size = b->size;
		r->kind = CM_MEM_PERIPH;
		r->cost = b->cost, r->wait = b->wait;
		r->periph = m->nperiphs++;
	}
	if (m->rv_irqc == RV_IRQC_C3 && !matrix) {
		error_plain("the %s's RISCV.irqc is \"c3\", and its BLOCKS have no intmatrix", mf->name);
		return -1;
	}
	/* a part with a clock tree starts on its oscillator (§7.1) */
	m->core_hz = clocks && mf->osc_hz ? mf->osc_hz : 0;
	for (uint32_t i = 0; i < mf->npins && i < CM_MAX_PINS; i++)
		snprintf(m->pin_names[m->npins++], sizeof m->pin_names[0], "%s", mf->pins[i].name);
	uint32_t ext = rv->present ? 1 : 15;
	for (uint32_t n = 0; n < m->nirqs && ext + n < mf->nvectors; n++)
		snprintf(m->irq_names[n], sizeof m->irq_names[0], "%s", mf->vectors[ext + n]);
	return 0;
}

int driver_cm_machine(const struct manifest *mf, struct cm_machine *m)
{
	return cm_machine_from_manifest(mf, m);
}

/* The target's machine for the Cortex-M simulator, when its manifest is a
 * Cortex-M part's: 1 (m filled), 0 (an AVR part: dev filled), -1 after
 * errors. */
static int sim_target_load(const struct opts *o, struct sim_device *dev, struct cm_machine *m)
{
	struct opts d = *o;
	d.ninputs = 0;
	d.fallback_target = "attiny85";
	struct program p;
	int rc, res = -1;
	if (front_end(&d, &p, &rc, 0)) {
		if (!p.manifest)
			error_plain("no device manifest for target '%s'", d.target);
		else if (!strncmp(p.manifest->arch, "Arm", 3) || p.manifest->riscv.present)
			res = cm_machine_from_manifest(p.manifest, m) == 0 ? 1 : -1;
		else
			res = device_from_manifest(p.manifest, dev);
	}
	types_reset();
	program_free(&p);
	return res;
}

static int sim_load(struct sim *s, const char *path, int (*load)(struct sim *, uint32_t))
{
	int file = diag_load_file(path);
	if (file < 0)
		return -1;
	return load(s, (uint32_t)file) ? 1 : 0;
}

/* Builds the program in the .gyr files of o (target attiny85 unless given)
 * and loads its image and its write-hook side table into a new simulator
 * (docs/avr.md §11). Returns the simulator, or NULL after errors. */
/* What gyr sim checks a run of a program it built against (docs/stack.md
 * §6): the stack bound and every part's cycles. */
struct sim_checks {
	uint64_t bound;
	uint32_t stack_top;
	/* core blocks (docs/cores.md §8): each other core's bound and initial MSP (0: none) */
	uint64_t core_bound[4];
	uint32_t core_top[4];
	uint32_t n;
	struct sim_sym *syms;     /* per part: address and name; then the linked C functions' */
	uint32_t nsyms;           /* n and the C functions (Thumb; 0: n) */
	uint64_t *best, *worst;
	uint8_t *status;
	/* Thumb with an XIP cache (docs/stack.md §10.2): each part's XIP miss
	 * cost, and whether it runs wholly from SRAM; NULL without */
	uint64_t *xip;
	uint8_t *resident;
	/* [security] mpu = "guard" (docs/security.md §6): the region table and
	 * the trap word, to name a guard trap; NULL without guards */
	struct guard_table *guard;
	uint32_t trap_word;
	/* the program's link names symbol files ([c] symbols): it calls into
	 * the part's mask ROM (docs/sim_esp.md §14) */
	int calls_rom;
};

static struct sim *sim_build(const struct opts *o, const char *const *mts, int nmt, arena *a,
			     struct sim_checks *ck, struct fmt_table *logs, struct cm_machine *cm,
			     int *cortex)
{
	struct opts d = *o;
	d.ninputs = 0;
	for (int k = 0; k < nmt; k++)
		d.inputs[d.ninputs++] = mts[k];
	d.fallback_target = "attiny85";
	d.sim = 1;   /* main may return: the simulator stops at its break */
	struct program p;
	int rc;
	struct sim *s = NULL;
	int fe = front_end(&d, &p, &rc, 0);
	*cortex = 0;
	if (fe && thumb_target(p.manifest)) {
		/* a Cortex-M part: its machine; cmd_sim_cm builds and runs it */
		*cortex = cm_machine_from_manifest(p.manifest, cm) == 0 ? 1 : -1;
	} else if (fe) {
		struct ir_program *ir = NULL;
		struct avr_image *img = backend(&d, &p, &ir);
		struct sim_device dev;
		if (img && device_from_manifest(p.manifest, &dev) == 0) {
			s = sim_new(a, &dev);
			uint32_t nw = (img->flash_size + 1) / 2;
			uint16_t *w = arena_alloc(a, (nw + 1) * sizeof *w);
			for (uint32_t i = 0; i < nw; i++)
				w[i] = (uint16_t)(img->flash[2 * i] | img->flash[2 * i + 1] << 8);
			sim_load_words(s, 0, w, nw);
			int mn = o->bootloader ? !strcmp(o->bootloader, "micronucleus") : p.micronucleus;
			if (mn && !p.cfg.bootloader) {
				error_plain("sim: micronucleus needs to know where the bootloader starts: "
					    "[flash] bootloader in gyr.toml, as in bootloader = 0x1780");
				s = NULL;
			} else if (mn && sim_set_micronucleus(s, p.cfg.bootloader) != 0) {
				s = NULL;
			}
		}
		if (s) {
			const struct stack_info *si = img->stack;
			ck->bound = si->bound;
			ck->stack_top = img->stack_top;
			sim_set_stack_top(s, img->stack_top);
			ck->n = img->nfns;
			ck->syms = arena_alloc(a, (img->nfns + 1) * sizeof *ck->syms);
			ck->best = arena_alloc(a, (img->nfns + 1) * sizeof *ck->best);
			ck->worst = arena_alloc(a, (img->nfns + 1) * sizeof *ck->worst);
			ck->status = arena_alloc(a, img->nfns + 1);
			for (uint32_t i = 0; i < img->nfns; i++) {
				const char *nm = img->fns[i].name;
				ck->syms[i].addr = img->fns[i].addr;
				ck->syms[i].name = arena_strndup(a, nm, strlen(nm));
				ck->best[i] = si->p[i].best;
				ck->worst[i] = si->p[i].worst;
				ck->status[i] = img->fns[i].kind == AVRF_VECTORS || !img->fns[i].size
					? STS_NORETURN : si->p[i].status;
			}
			fmt_copy(logs, image_record(&p));
			if (!o->regions) {
				char *text = NULL;
				size_t len = 0;
				FILE *f = open_memstream(&text, &len);
				if (f) {
					avr_write_regions(img, f);
					fclose(f);
					char name[4200];
					snprintf(name, sizeof name, "%.*s.regions",
						 (int)(strlen(mts[0]) - 4), mts[0]);
					uint32_t file = diag_add_file(name, text, len);
					free(text);
					if (sim_load_regions(s, file))
						s = NULL;
				}
			}
		}
		avr_free(img);
		ir_free(ir);
	}
	types_reset();
	program_free(&p);
	return s;
}

/* The run against the build's analysis (docs/stack.md §6): the
 * watermark within the bound, and with the profile every part's measured
 * cycles within its best..worst (equal when exact). */
/* A simulator's profile lookup: sim_profile or cms_profile. */
typedef int (*profile_fn)(const void *s, uint32_t addr, uint64_t *calls, uint64_t *min, uint64_t *max);

static int avr_profile(const void *s, uint32_t addr, uint64_t *calls, uint64_t *min, uint64_t *max)
{
	return sim_profile(s, addr, calls, min, max);
}

static int cm_profile(const void *s, uint32_t addr, uint64_t *calls, uint64_t *min, uint64_t *max)
{
	return cms_profile(s, addr, calls, min, max);
}

/* used: the stack the run reached below ck->stack_top. */
static void sim_check_analysis(const void *s, profile_fn prof, uint64_t used,
			       const struct sim_checks *ck, int profile)
{
	if (used > ck->bound)
		error_plain("the stack reached %" PRIu64 " bytes, more than the bound of %" PRIu64 " bytes "
			    "that gyr stack computed", used, ck->bound);
	if (!profile)
		return;
	uint32_t exact = 0, differ = 0, range = 0, outside = 0;
	for (uint32_t i = 0; i < ck->n; i++) {
		uint64_t calls, lo, hi;
		if (ck->status[i] == STS_NORETURN || !prof(s, ck->syms[i].addr, &calls, &lo, &hi))
			continue;
		int ok = lo >= ck->best[i] && (ck->worst[i] == STACK_INF || hi <= ck->worst[i]);
		if (ck->status[i] == STS_EXACT) {
			ok = ok && lo == hi;
			exact += ok;
			differ += !ok;
		} else {
			range += ok;
			outside += !ok;
		}
		if (ok)
			continue;
		char w[32];
		if (ck->worst[i] == STACK_INF)
			snprintf(w, sizeof w, "unbounded");
		else
			snprintf(w, sizeof w, "%" PRIu64, ck->worst[i]);
		error_plain("%s took %" PRIu64 "..%" PRIu64 " cycles in the simulator, outside gyr timing's "
			    "%" PRIu64 "..%s", ck->syms[i].name, lo, hi, ck->best[i], w);
	}
	printf("bound     stack %" PRIu64 " bytes (gyr stack)\n", ck->bound);
	printf("timing    %" PRIu32 " exact as computed, %" PRIu32 " differ; %" PRIu32 " data-dependent "
	       "within their range, %" PRIu32 " outside\n", exact, differ, range, outside);
}

/* With the cache's misses (docs/stack.md §10.2): a part in XIP flash took
 * at most its worst case and its XIP miss cost, and a part wholly in SRAM
 * took no miss. */
static void sim_check_xip(const struct cms *s, const struct sim_checks *ck, int print)
{
	uint32_t within = 0, over = 0, clean = 0, missed = 0;
	for (uint32_t i = 0; i < ck->n; i++) {
		uint64_t real, miss;
		if (ck->status[i] == STS_NORETURN || ck->worst[i] == STACK_INF ||
		    !cms_profile_misses(s, ck->syms[i].addr, &real, &miss))
			continue;
		if (ck->resident[i]) {
			clean += !miss;
			missed += miss != 0;
			if (miss)
				error_plain("%s took %" PRIu64 " cycles of XIP misses in the simulator, but gyr "
					    "timing has it wholly in SRAM", ck->syms[i].name, miss);
			continue;
		}
		uint64_t bound = ck->worst[i] + ck->xip[i];
		within += real <= bound;
		over += real > bound;
		if (real > bound)
			error_plain("%s took up to %" PRIu64 " cycles with the XIP misses in the simulator, more "
				    "than gyr timing's bound of %" PRIu64, ck->syms[i].name, real, bound);
	}
	if (print)
		printf("xip       %" PRIu32 " bounded within worst + XIP miss cost, %" PRIu32 " over; %"
		       PRIu32 " in SRAM without a miss, %" PRIu32 " with one\n", within, over, clean, missed);
}

/* t cycles at hz in ns, without overflowing for any run the simulator makes. */
static uint64_t cycles_ns(uint64_t t, uint64_t hz)
{
	return t / hz * 1000000000u + t % hz * 1000000000u / hz;
}

/* UART and console streams share the monitor decoder. A record or frame
 * gets the simulator time of its first byte. */
static void print_log_bytes(const uint8_t *b, const uint64_t *t, uint32_t n, uint64_t hz,
			    uint64_t now, const struct fmt_table *logs, FILE *out, int frames)
{
	struct fmt_decoder d;
	fmt_decoder_init(&d, logs, out, out == stdout ? "log       " : "");
	if (frames)
		fmt_decoder_frames(&d);
	for (uint32_t i = 0; i < n; i++)
		fmt_decoder_feed(&d, b[i], cycles_ns(t[i], hz));
	fmt_decoder_finish(&d, cycles_ns(now, hz));
	if (out != stdout)
		fprintf(out, "# %" PRIu64 " %s%s, %" PRIu64 " byte%s dropped; end of the run\n",
			d.records, frames ? "frame" : "record", d.records == 1 ? "" : "s",
			d.dropped, d.dropped == 1 ? "" : "s");
}

/* --capture FILE (docs/sim.md §9.7): the log's bytes as the simulator's
 * UART or console received them, nothing else: a capture that gyr flash
 * --dry-run --monitor decodes (docs/fmt.md §10.4). */
static void write_capture(const char *path, const uint8_t *b, uint32_t n)
{
	FILE *f = fopen(path, "wb");
	if (!f || fwrite(b, 1, n, f) != n || fclose(f) != 0)
		error_plain("cannot write '%s'", path);
}

/* --log FILE is the decoded stream. --capture FILE keeps the same bytes
 * for replay through flash --dry-run --monitor. */
static void sim_output_log(const struct opts *o, const char *image, const struct fmt_table *logs,
			   int console, const uint8_t *b, const uint64_t *t, uint32_t n,
			   uint64_t hz, uint64_t now)
{
	print_log_bytes(b, t, n, hz, now, logs, stdout, o->frames);
	if (o->capture)
		write_capture(o->capture, b, n);
	if (!o->log)
		return;
	FILE *f = fopen(o->log, "w");
	if (!f) {
		error_plain("cannot write '%s'", o->log);
		return;
	}
	char src[64];
	if (console)
		snprintf(src, sizeof src, "the USB-Serial-JTAG console");
	else
		snprintf(src, sizeof src, "the log UART %s at %" PRIu32 " baud", logs->pin, logs->baud);
	fprintf(f, "# simulator output, not a board log: gyr sim %s, %" PRIu64 ".%06" PRIu64 " s "
		"simulated; %s decoded as gyr flash --monitor%s does, "
		"times are the simulator's (docs/targets.md)\n", image, now / hz,
		now % hz * 1000000u / hz, src, o->frames ? " --frames" : "");
	print_log_bytes(b, t, n, hz, now, logs, f, o->frames);
	if (fclose(f) != 0)
		error_plain("cannot write '%s'", o->log);
}

/* gyr sim --machine FILE: the Cortex-M simulator (docs/sim_cm.md §9) on
 * the machine a .machine record describes, running an Intel HEX image or
 * a raw binary (at the machine's boot address). Until the Thumb backend
 * (Phase 2 task 25) a program's .gyr files cannot be given. */
/* The image's runs into the simulator's memory (docs/rv32.md §2.1: the
 * flash data at its data window's addresses). */
static int cms_load_image(struct cms *s, const struct thumb_image *img)
{
	struct thumb_run run[2];
	for (uint32_t k = 0, n = thumb_image_runs(img, run); k < n; k++)
		if (cms_load_bytes(s, run[k].addr, run[k].bytes, run[k].len) != 0)
			return -1;
	return 0;
}

/* Builds the program in mts for the simulator (docs/thumb.md §11) and
 * loads its image and side table into s. 0, or -1 after errors. */
static int sim_build_thumb(const struct opts *o, const char *const *mts, int nmt, struct cms *s,
			   arena *a, struct sim_checks *ck, struct fmt_table *logs)
{
	struct opts d = *o;
	d.ninputs = 0;
	for (int k = 0; k < nmt; k++)
		d.inputs[d.ninputs++] = mts[k];
	d.fallback_target = "attiny85";
	d.sim = 1;
	struct program p;
	int rc, res = -1;
	if (front_end(&d, &p, &rc, 0)) {
		struct ir_program *ir = NULL;
		struct thumb_image *img = backend_thumb(&d, &p, &ir);
		if (img && cms_load_image(s, img) == 0 &&
		    (!img->boot2_size || cms_load_bytes(s, img->boot2_at, img->boot2, img->boot2_size) == 0)) {
			res = 0;
			const struct stack_info *si = img->stack;
			ck->bound = si->bound;
			if (img->guard) {
				ck->guard = arena_alloc(a, sizeof *ck->guard);
				*ck->guard = *img->guard;
				ck->trap_word = img->trap_word;
			}
			ck->stack_top = img->stack_top;
			for (int k = 1; k < 4; k++) {
				ck->core_bound[k] = img->core_bound[k];
				ck->core_top[k] = img->core_part[k] ? img->core_top[k] : 0;
				if (img->loaded_img[k]) {   /* a loaded core's own image (docs/cores.md §11) */
					ck->core_bound[k] = img->loaded_img[k]->stack_bound;
					ck->core_top[k] = img->loaded_img[k]->stack_top;
				}
			}
			ck->n = img->nfns;
			/* the linked C functions after the parts: named in the profile,
			 * checked against nothing (docs/cabi.md §7) */
			uint32_t nc = img->clink ? link_nglobals(img->clink) : 0;
			ck->syms = arena_alloc(a, (img->nfns + nc + 1) * sizeof *ck->syms);
			ck->best = arena_alloc(a, (img->nfns + 1) * sizeof *ck->best);
			ck->worst = arena_alloc(a, (img->nfns + 1) * sizeof *ck->worst);
			ck->status = arena_alloc(a, img->nfns + 1);
			for (uint32_t i = 0; i < img->nfns; i++) {
				const char *nm = img->fns[i].name;
				ck->syms[i].addr = img->fns[i].addr;
				ck->syms[i].name = arena_strndup(a, nm, strlen(nm));
				ck->best[i] = si->p[i].best;
				ck->worst[i] = si->p[i].worst;
				ck->status[i] = img->fns[i].kind == THF_VECTORS || !img->fns[i].size
					? STS_NORETURN : si->p[i].status;
			}
			ck->nsyms = img->nfns;
			for (uint32_t k = 0; k < nc; k++) {
				const char *cn, *co;
				uint32_t ca;
				if (link_function(img->clink, k, &cn, &co, &ca) != 0)
					continue;
				size_t len = strlen(cn) + strlen(co) + 8;
				char *nm = arena_alloc(a, len);
				snprintf(nm, len, "%s (C, %s)", cn, co);
				ck->syms[ck->nsyms].addr = ca;
				ck->syms[ck->nsyms++].name = nm;
			}
			for (uint32_t k = 0; p.c && k < p.c->nfiles; k++)
				ck->calls_rom |= p.c->files[k].symbols;
			/* the blob OS layer's threads run on stacks in the [c]
			 * blob_heap: their sp is not the main stack's (docs/sim_cm.md
			 * §9.5); one below the heap still is */
			uint32_t heap_at = 0, heap_n = img->clink ? link_heap_size(img->clink, &heap_at) : 0;
			if (heap_n && heap_at)
				cms_thread_stacks(s, heap_at, heap_at + heap_n);
			if (si->img->xip_miss) {
				ck->xip = arena_alloc(a, (img->nfns + 1) * sizeof *ck->xip);
				ck->resident = arena_alloc(a, img->nfns + 1);
				for (uint32_t i = 0; i < img->nfns; i++) {
					ck->xip[i] = si->p[i].xip;
					ck->resident[i] = si->p[i].resident;
				}
			}
			fmt_copy(logs, image_record(&p));
			if (!o->regions) {
				char *text = NULL;
				size_t len = 0;
				FILE *f = open_memstream(&text, &len);
				if (f) {
					thumb_write_regions(img, f);
					fclose(f);
					char name[4200];
					snprintf(name, sizeof name, "%.*s.regions", (int)(strlen(mts[0]) - 4), mts[0]);
					uint32_t file = diag_add_file(name, text, len);
					free(text);
					if (cms_load_regions(s, file))
						res = -1;
				}
			}
		} else if (img) {
			error_plain("sim: the image does not fit the simulator's memory at 0x%08x", img->base);
		}
		thumb_free(img);
		ir_free(ir);
	}
	types_reset();
	program_free(&p);
	return res;
}

/* A file's bytes, read whole into a; NULL after reporting. */
static uint8_t *read_whole(arena *a, const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		error_plain("cannot read '%s'", path);
		return NULL;
	}
	size_t cap = 1 << 16, n = 0, r;
	uint8_t *b = arena_alloc(a, cap);
	while ((r = fread(b + n, 1, cap - n, f)) > 0) {
		n += r;
		if (n == cap) {
			if (cap >= (size_t)UF2_MAX_BLOCKS * UF2_BLOCK + 1) {
				fclose(f);
				error_plain("'%s' is larger than UF2_MAX_BLOCKS = %d blocks", path,
					    UF2_MAX_BLOCKS);
				return NULL;
			}
			uint8_t *nb = arena_alloc(a, cap * 2);
			memcpy(nb, b, n);
			b = nb;
			cap *= 2;
		}
	}
	fclose(f);
	*len = n;
	return b;
}

/* gyr sim APP.bin on an ESP part (docs/sim_esp.md §12): the
 * application image read as the second-stage bootloader reads it, its
 * mapped segments at their window addresses (the cache's MMU maps the
 * flash pages that hold them), its loaded segments copied to RAM, the core
 * at the image's entry, the clock as the second stage leaves it. 0, or 1
 * after reporting. */
static int sim_load_esp(struct cms *s, const struct cm_machine *m, const struct esp_chip *chip,
			const char *path, const uint8_t *b, size_t n)
{
	static struct esp_image im;
	char err[400];
	if (esp_image_read(b, n, &im, err, sizeof err) != 0) {
		error_plain("%s: not an ESP application image: %s", path, err);
		return 1;
	}
	if (!esp_image_ok(&im)) {
		error_plain("%s: the bootloader would refuse the image: its %s does not hold", path,
			    im.checksum != im.checksum_calc ? "checksum" : "appended SHA-256");
		return 1;
	}
	if (im.chip != chip) {
		error_plain("%s: an image for chip ID %u, and the %s is %s (chip ID %u)", path, im.chip_id,
			    m->name, chip->title, chip->chip_id);
		return 1;
	}
	if (im.entry != m->boot) {
		error_plain("%s: the image's entry 0x%08" PRIx32 " is not where the %s's core starts in the "
			    "simulator, RISCV.boot 0x%08" PRIx32, path, im.entry, m->name, m->boot);
		return 1;
	}
	for (uint32_t k = 0; k < im.nseg; k++) {
		const struct esp_segment *g = &im.seg[k];
		if (g->kind == ESP_SEG_PAD || g->addr < ESP_PAD_LIMIT)
			continue;
		if (cms_load_bytes(s, g->addr, g->data, g->len) != 0) {
			error_plain("%s: segment %u (%" PRIu32 " bytes at 0x%08" PRIx32 ") is outside the memory "
				    "of the %s", path, k, g->len, g->addr, m->name);
			return 1;
		}
	}
	return 0;
}

/* gyr sim PROG.uf2 (docs/sim_rp2.md §2.1): the blocks read back and
 * checked (docs/flash.md §9.1), the family the machine's, each block's
 * 256 bytes loaded at its address. 0, or 1 after reporting. */
static int sim_load_uf2(struct cms *s, const struct cm_machine *m, const char *path)
{
	arena a = {0};
	size_t len = 0;
	uint8_t *b = read_whole(&a, path, &len);
	struct uf2_file f;
	char err[300];
	int rc = 0;
	if (!b) {
		rc = 1;
	} else if (uf2_read(&a, b, len, &f, err, sizeof err) != 0) {
		error_plain("%s: %s", path, err);
		rc = 1;
	} else if (f.family != m->uf2_family) {
		error_plain("%s is for UF2 family 0x%08" PRIx32 ", and the %s's is 0x%08" PRIx32, path,
			    f.family, m->name, m->uf2_family);
		rc = 1;
	}
	for (uint32_t k = 0; rc == 0 && k < f.n; k++)
		if (cms_load_bytes(s, f.blocks[k].addr, f.blocks[k].data, UF2_PAYLOAD) != 0) {
			error_plain("%s: block %u at 0x%08" PRIx32 " is in no memory of the %s", path, k,
				    f.blocks[k].addr, m->name);
			rc = 1;
		}
	arena_free(&a);
	return rc;
}

/* The part's mask ROM (docs/sim_esp.md §14): --rom FILE, else the
 * manifest's MASK_ROM.file in this tree's vendor/PART/rom/ beside the
 * standard library: a program that calls into it is refused when neither
 * has it. 0, or -1 after errors. */
static int sim_maskrom(const struct opts *o, struct cms *s, const struct cm_machine *m)
{
	char path[4200];
	struct stat st;
	if (o->rom) {
		snprintf(path, sizeof path, "%s", o->rom);
	} else {
		const char *std = driver_std_dir(o);
		snprintf(path, sizeof path, "%s/../vendor/%s/rom/%s", std ? std : ".", m->name, m->maskrom_file);
		if (stat(path, &st) != 0) {
			error_plain("sim: the program calls the %s's mask ROM (its link names [c] symbols), and "
				    "the simulator has not got it: no %s at %s; name it with --rom FILE "
				    "(vendor/%s/README.md says where it comes from)", m->name, m->maskrom_file, path,
				    m->name);
			return -1;
		}
	}
	arena ra = {0};
	size_t n = 0;
	uint8_t *b = read_whole(&ra, path, &n);
	int rc = b ? cms_load_maskrom(s, path, b, n) : -1;
	arena_free(&ra);
	return rc;
}

static int cmd_sim_cm(const struct opts *o, const char *image, int nmt, const char *script,
		      const struct cm_machine *mm, const char *const *mts)
{
	if (nmt && !mm) {
		error_plain("sim: a program's .gyr files run on the machine of their part's manifest "
			    "(--target), not on a .machine record");
		diag_summary();
		return EXIT_USAGE;
	}
	if (o->bootloader || (o->profile && !nmt)) {
		error_plain("sim: --bootloader is the AVR simulator's, and on a Cortex-M part --profile "
			    "needs the program's .gyr files (the names and the analysis)");
		diag_summary();
		return EXIT_USAGE;
	}
	struct sim_checks ck;
	memset(&ck, 0, sizeof ck);
	struct cm_machine m;
	arena la = {0};
	struct fmt_table logs = {.a = &la};
	if (mm) {
		m = *mm;
	} else {
		int mf = diag_load_file(o->machine);
		if (mf < 0) {
			diag_summary();
			return EXIT_USAGE;
		}
		if (cm_machine_load((uint32_t)mf, &m) != 0) {
			diag_summary();
			return EXIT_ERRORS;
		}
	}
	if (o->manifest) {
		cm_machine_print(stdout, &m);
		return EXIT_OK;
	}
	arena a = {0};
	struct cms *s = cms_new(&a, &m);
	int rc = s ? 0 : 1;
	if (rc == 0 && nmt) {
		rc = sim_build_thumb(o, mts, nmt, s, &a, &ck, &logs) ? 1 : 0;
		if (rc == 0 && o->profile)
			cms_set_profile(s, ck.syms, ck.nsyms ? ck.nsyms : ck.n);
	} else if (rc == 0 && ends_with(image, ".bin")) {
		/* A raw binary loads at the boot address, or at the start of
		 * flash when it begins with a second stage whose CRC holds: an
		 * image for the part (docs/thumb.md §2, docs/sim_rp2.md §2.1). */
		arena ba = {0};
		size_t n = 0;
		uint8_t *b = read_whole(&ba, image, &n);
		uint32_t at = m.boot, k2 = m.stage2_size;
		if (b && k2 >= 4 && n >= k2 && m.stage2_crc &&
		    crc32_mpeg2(b, k2 - 4) == ((uint32_t)b[k2 - 4] | (uint32_t)b[k2 - 3] << 8 |
					      (uint32_t)b[k2 - 2] << 16 | (uint32_t)b[k2 - 1] << 24))
			at = m.stage2_at;
		const struct esp_chip *chip = esp_chip_by_name(m.name);
		if (!b) {
			rc = -1;
		} else if (chip && n >= ESP_IMAGE_HEADER && b[0] == ESP_IMAGE_MAGIC) {
			rc = sim_load_esp(s, &m, chip, image, b, n);
		} else if (cms_load_bytes(s, at, b, (uint32_t)n) != 0) {
			error_plain("%s: the binary does not fit the memory at 0x%08" PRIx32 " of the %s",
				    image, at, m.name);
			rc = 1;
		}
		arena_free(&ba);
	} else if (rc == 0 && ends_with(image, ".uf2")) {
		rc = sim_load_uf2(s, &m, image);
	} else if (rc == 0) {
		int file = diag_load_file(image);
		rc = file < 0 ? -1 : cms_load_hex(s, (uint32_t)file) ? 1 : 0;
	}
	/* the mask ROM: --rom, or for a program that calls into it on a part
	 * whose manifest has one (docs/sim_esp.md §14) */
	if (rc == 0 && !o->disasm && (o->rom || (ck.calls_rom && m.maskrom_file[0])))
		rc = sim_maskrom(o, s, &m);
	/* An image's record beside it (docs/fmt.md §6): its log table, so the
	 * log of PROG.uf2 (.hex, .bin) is decoded as a program's is. The
	 * models keep their own clock: the record's is not the time base. */
	if (rc == 0 && image && !o->disasm && !logs.n) {
		char tp[4200];
		struct stat fst;
		beside(tp, sizeof tp, image, ".fmt");
		if (stat(tp, &fst) == 0) {
			int file = diag_load_file(tp);
			if (file < 0 || fmt_read(&logs, (uint32_t)file) != 0)
				rc = -1;
		}
	}
	if (rc == 0 && o->disasm) {
		cms_disasm(s, stdout);
	} else if (rc == 0) {
		char auto_regions[4200];
		const char *regions = o->regions;
		struct stat st;
		if (!regions && image && ends_with(image, ".hex")) {
			snprintf(auto_regions, sizeof auto_regions, "%.*s.regions", (int)(strlen(image) - 4), image);
			if (stat(auto_regions, &st) == 0)
				regions = auto_regions;
		}
		int file;
		if (regions)
			rc = (file = diag_load_file(regions)) < 0 ? -1 : cms_load_regions(s, (uint32_t)file) ? 1 : 0;
		if (rc == 0 && script)
			rc = (file = diag_load_file(script)) < 0 ? -1 : cms_load_script(s, (uint32_t)file) ? 1 : 0;
		int log_u = -1;
		if (rc == 0 && o->frames) {
			/* frames on the console, else on the log UART (docs/fmt.md §6.1) */
			if (cms_find_periph(s, "usbjtag", 0))
				log_u = -2;
			else
				log_u = cms_frame_uart(s, logs.pin, sizeof logs.pin, &logs.baud);
			if (log_u == -1) {
				error_plain("sim --frames: no console or unambiguous UART; "
					    "declare one 'uart PIN BAUD' in the simulation script");
				rc = 1;
			}
		} else if (rc == 0 && logs.n) {
			if (logs.pin[0])
				log_u = cms_log_uart(s, logs.pin, logs.baud);
			if (log_u < 0 && logs.console[0] && cms_find_periph(s, "usbjtag", 0))
				log_u = -2;   /* the console's bytes (docs/sim_esp.md §8) */
			if (log_u == -1)
				warning_plain("the log table names %s, so the log is not decoded",
					      !logs.baud ? "no log UART" : !logs.pin[0]
					      ? "no pin for its log UART" : "a pin or baud the simulator cannot decode");
		}
		uint64_t until;
		if (rc == 0 && o->until) {
			if (cms_parse_time(s, o->until, &until) != 0) {
				error_plain("sim: --until '%s' is not a time (a number and ns, us, ms, s or "
					    "cycles)", o->until);
				rc = -1;
			} else {
				cms_set_until(s, until);
			}
		}
		FILE *vcd = NULL;
		if (rc == 0 && o->vcd && strcmp(o->vcd, "-") != 0 && !(vcd = fopen(o->vcd, "w"))) {
			error_plain("cannot write '%s'", o->vcd);
			rc = -1;
		}
		if (rc == 0 && cms_reset(s) != 0)
			rc = 1;
		if (rc == 0 && o->net && cms_net_attach(s, o->net) != 0)
			rc = 1;   /* the network device's host (docs/sim_net.md §3, §4) */
		if (rc == 0) {
			cms_set_trace(s, o->trace ? stdout : NULL);
			if (o->vcd)
				cms_set_vcd(s);
			if (o->gdb || o->gdb_fd) {
				/* the GDB protocol on localhost (docs/debug.md §9) */
				int port = o->gdb ? atoi(o->gdb) : 0;
				int lfd = o->gdb_fd ? o->gdb_fd - 1 : gdb_listen(port, &port);
				if (lfd >= 0 && !o->gdb_fd)
					fprintf(stderr, "gdb: listening on localhost:%d\n", port);
				fflush(stderr);
				if (lfd < 0 || gdb_serve(s, lfd, o->trace ? stderr : NULL) != 0)
					rc = 1;
			} else {
				cms_run(s);
			}
			fflush(stdout);
			cms_check(s);
			cms_report(s, stdout);
			if (nmt && ck.guard) {
				/* the trap word a guard hit wrote (docs/security.md §6) */
				uint32_t tw = ck.trap_word, w = 0, b = 0;
				for (int k = 3; k >= 0; k--) {
					w = w << 8 | cms_peek(s, tw + (uint32_t)k);
					b = b << 8 | cms_peek(s, tw - 4 + (uint32_t)k);
				}
				char text[200];
				if ((w >> 16) == (~w & 0xFFFF) && guard_trap_of(ck.guard, (uint16_t)w, b, text, sizeof text))
					printf("guard     trap word 0x%04x: %s\n", w & 0xFFFF, text);
			}
			if (log_u >= 0 || log_u == -2) {
				const uint8_t *lb;
				const uint64_t *lt;
				uint32_t ln = log_u >= 0 ? cms_uart_bytes(s, log_u, &lb, &lt) : cms_console_bytes(s, &lb, &lt);
				sim_output_log(o, image ? image : mts[0], &logs, log_u == -2, lb, lt, ln,
					       m.clock_hz, cms_time(s));
			} else if (o->log || o->capture) {
				error_plain("sim: --log %s: the program has no log the simulator can decode",
					    o->log ? o->log : o->capture);
			}
			if (nmt && ck.syms) {
				uint32_t low = cms_lowest_msp(s, 0);
				sim_check_analysis(s, cm_profile, low == 0xFFFFFFFFu || low >= ck.stack_top ? 0
						   : ck.stack_top - low, &ck, o->profile);
				for (int k = 1; k < 4 && k < m.ncores; k++) {
					/* each other core against its own bound (docs/cores.md §8) */
					uint32_t lk = cms_lowest_msp(s, k);
					if (!ck.core_top[k] || lk == 0xFFFFFFFFu || lk >= ck.core_top[k])
						continue;
					if (ck.core_top[k] - lk > ck.core_bound[k])
						error_plain("the stack of core %d reached %u bytes, more than the bound of %"
							    PRIu64 " bytes that gyr stack computed", k,
							    ck.core_top[k] - lk, ck.core_bound[k]);
					else if (o->profile)
						printf("bound     core %d: stack %" PRIu64 " bytes (gyr stack)\n", k,
						       ck.core_bound[k]);
				}
				if (o->profile && ck.xip)
					sim_check_xip(s, &ck, o->xip);
			}
			if (o->vcd)
				cms_write_vcd(s, vcd ? vcd : stdout);
		}
		if (vcd && fclose(vcd) != 0)
			error_plain("cannot write '%s'", o->vcd);
	}
	arena_free(&a);
	arena_free(&la);
	fflush(stdout);
	diag_summary();
	if (rc < 0)
		return EXIT_USAGE;
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* gyr sim: runs an Intel HEX image, or a program it builds from .gyr
 * files, on the simulator (docs/sim.md §9, docs/avr.md §11). */
int cmd_sim(const struct opts *o)
{
	struct opts ot;           /* o with the target a UF2 image's record names */
	char part[64] = "";
	const char *hex = NULL, *script = o->script;
	const char *mts[OPTS_MAX_INPUTS];
	int nmt = 0;
	for (int k = 0; k < o->ninputs; k++) {
		const char *in = o->inputs[k];
		if (ends_with(in, ".sim") && (!script || !strcmp(script, in))) {
			script = in;  /* positional, or the same file as --script */
		} else if (ends_with(in, ".gyr") && !hex) {
			mts[nmt++] = in;
		} else if (ends_with(in, ".sim") || hex || nmt) {
			error_plain("sim: one image and at most one script, not '%s' too", in);
			diag_summary();
			return EXIT_USAGE;
		} else {
			hex = in;
		}
	}
	if (o->machine) {
		if (!hex && !nmt && !o->manifest) {
			error_plain("sim: no image given (an Intel HEX file or a raw binary)");
			diag_summary();
			return EXIT_USAGE;
		}
		return cmd_sim_cm(o, hex, nmt, script, NULL, mts);
	}
	if (o->bootloader && strcmp(o->bootloader, "none") && strcmp(o->bootloader, "micronucleus")) {
		error_plain("sim: --bootloader is none or micronucleus, not '%s'", o->bootloader);
		diag_summary();
		return EXIT_USAGE;
	}
	if (!hex && !nmt && !o->manifest) {
		error_plain("sim: no image given (an Intel HEX file, or a program's .gyr files)");
		diag_summary();
		return EXIT_USAGE;
	}
	arena a = {0};
	struct sim *s = NULL;
	int rc = 0;
	struct sim_checks ck;
	memset(&ck, 0, sizeof ck);
	struct fmt_table logs = {.a = &a};
	if (nmt && !o->manifest) {
		/* a Cortex-M part's program runs on its machine (docs/thumb.md §11) */
		struct cm_machine tcm;
		int cortex;
		s = sim_build(o, mts, nmt, &a, &ck, &logs, &tcm, &cortex);
		if (cortex == 1) {
			arena_free(&a);
			return cmd_sim_cm(o, NULL, nmt, script, &tcm, mts);
		}
		if (s && o->net) {
			error_plain("sim: --net is the network device of a Cortex-M or RISC-V part's machine "
				    "(docs/targets.md), not the AVR simulator's");
			arena_free(&a);
			diag_summary();
			return EXIT_USAGE;
		}
		if (!s) {
			arena_free(&a);
			fflush(stdout);
			diag_summary();
			return EXIT_ERRORS;
		}
	} else {
		struct sim_device dev;
		struct cm_machine cmm;
		/* a UF2 image runs on the part its record names, when --target
		 * does not name one (docs/sim_rp2.md §2.1) */
		char rec[4200];
		struct stat rst;
		if (hex && ends_with(hex, ".uf2") && !o->target) {
			beside(rec, sizeof rec, hex, ".fmt");
			FILE *rf = stat(rec, &rst) == 0 ? fopen(rec, "r") : NULL;
			char line[256];
			while (rf && fgets(line, sizeof line, rf))
				if (sscanf(line, "part %63s", part) == 1)
					break;
			if (rf)
				fclose(rf);
			if (part[0]) {
				ot = *o;
				ot.target = part;
				o = &ot;
			}
		}
		int kind = sim_target_load(o, &dev, &cmm);
		if (kind < 0) {
			diag_summary();
			return EXIT_ERRORS;
		}
		if (kind == 1) {   /* a Cortex-M part (docs/sim_rp2.md §2) */
			arena_free(&a);
			return cmd_sim_cm(o, hex, 0, script, &cmm, mts);
		}
		if (o->manifest) {
			sim_device_print(stdout, &dev);
			return EXIT_OK;
		}
		if (o->net) {
			error_plain("sim: --net is the network device of a Cortex-M or RISC-V part's machine "
				    "(docs/targets.md), not the AVR simulator's");
			arena_free(&a);
			diag_summary();
			return EXIT_USAGE;
		}
		if (hex && ends_with(hex, ".uf2")) {
			error_plain("sim: %s is a UF2 image, which runs on a Cortex-M part's machine: give "
				    "--target (the %s is an AVR part)", hex, dev.name);
			arena_free(&a);
			diag_summary();
			return EXIT_USAGE;
		}
		/* The image's record beside it (docs/fmt.md §5, §6): its log
		 * table, and the clock it was built for, which is the
		 * simulator's time base. */
		char tp[4200];
		struct stat st;
		beside(tp, sizeof tp, hex, ".fmt");
		if (!o->disasm && ends_with(hex, ".hex") && stat(tp, &st) == 0) {
			int file = diag_load_file(tp);
			if (file < 0 || fmt_read(&logs, (uint32_t)file) != 0) {
				arena_free(&a);
				diag_summary();
				return EXIT_ERRORS;
			}
			if (logs.part[0] && strcmp(logs.part, dev.name))
				warning_plain("%s is an image for the %s, and the simulator runs the %s", hex,
					      logs.part, dev.name);
			if (logs.clock) {
				dev.clock_hz = logs.clock;
				dev.reset_delay = 14 + logs.clock * 64 / 1000;
			}
		}
		s = sim_new(&a, &dev);
		rc = sim_load(s, hex, sim_load_hex);
		int mn = o->bootloader ? !strcmp(o->bootloader, "micronucleus") : logs.micronucleus != 0;
		if (rc == 0 && mn && !o->disasm) {
			if (!logs.micronucleus) {
				error_plain("sim: the image's record names no micronucleus bootloader, so its "
					    "address is not known");
				rc = -1;
			} else if (sim_set_micronucleus(s, logs.micronucleus) != 0) {
				rc = -1;
			}
		}
	}
	if (rc == 0 && (o->gdb || o->gdb_fd)) {
		error_plain("sim: --gdb is the Cortex-M simulator's; the AVR simulator has no gdb server "
			    "(docs/targets.md)");
		rc = -1;
	}
	if (rc == 0 && o->disasm) {
		sim_disasm(s, stdout);
	} else if (rc == 0) {
		char auto_regions[4200];
		const char *regions = o->regions;
		if (!regions && hex && ends_with(hex, ".hex")) {
			struct stat st;
			snprintf(auto_regions, sizeof auto_regions, "%.*s.regions",
				 (int)(strlen(hex) - 4), hex);
			if (stat(auto_regions, &st) == 0)
				regions = auto_regions;
		}
		if (regions)
			rc = sim_load(s, regions, sim_load_regions);
		if (rc == 0 && script)
			rc = sim_load(s, script, sim_load_script);
		int log_u = -1;
		if (rc == 0 && o->frames) {
			log_u = sim_frame_uart(s, logs.pin, sizeof logs.pin, &logs.baud);
			if (log_u < 0) {
				error_plain("sim --frames: no unambiguous UART; "
					    "declare one 'uart PIN BAUD' in the simulation script");
				rc = 1;
			}
		} else if (rc == 0 && logs.n) {
			if (logs.pin[0])
				log_u = sim_log_uart(s, logs.pin, logs.baud);
			if (log_u < 0) {
				warning_plain("the log table names %s, so the log is not decoded",
					      !logs.baud ? "no log UART" : !logs.pin[0]
					      ? "no pin for its log UART" : "a pin or baud the simulator cannot decode");
			}
		}
		uint64_t until;
		if (rc == 0 && o->until) {
			if (sim_parse_time(s, o->until, &until) != 0) {
				error_plain("sim: --until '%s' is not a time (a number and ns, us, ms, s or "
					    "cycles)", o->until);
				rc = -1;
			} else {
				sim_set_until(s, until);
			}
		}
		FILE *vcd = NULL;
		if (rc == 0 && o->vcd && strcmp(o->vcd, "-") != 0 && !(vcd = fopen(o->vcd, "w"))) {
			error_plain("cannot write '%s'", o->vcd);
			rc = -1;
		}
		if (rc == 0) {
			sim_set_trace(s, o->trace ? stdout : NULL);
			if (o->vcd)
				sim_set_vcd(s);
			if (o->profile)
				sim_set_profile(s, ck.syms, ck.n);
			sim_run(s);
			fflush(stdout);
			sim_check(s);
			sim_report(s, stdout);
			if (log_u >= 0) {
				const uint8_t *lb;
				const uint64_t *lt;
				uint32_t ln = sim_uart_bytes(s, log_u, &lb, &lt);
				sim_output_log(o, hex ? hex : mts[0], &logs, 0, lb, lt, ln,
					       sim_clock(s), sim_time(s));
			} else if (o->log || o->capture) {
				error_plain("sim: --log '%s': the program sends no log the simulator can decode",
					    o->log ? o->log : o->capture);
			}
			if (ck.syms) {
				uint16_t low = sim_lowest_sp(s);
				sim_check_analysis(s, avr_profile, low == 0xFFFF || low >= ck.stack_top ? 0
						   : ck.stack_top - low, &ck, o->profile);
			}
			if (o->vcd)
				sim_write_vcd(s, vcd ? vcd : stdout);
		}
		if (vcd && fclose(vcd) != 0)
			error_plain("cannot write '%s'", o->vcd);
	}
	arena_free(&a);
	fflush(stdout);
	diag_summary();
	if (rc < 0)
		return EXIT_USAGE;
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* ---- gyr flash (docs/flash.md) -------------------------------------------- */

/* The parts the standard library has manifests for, by signature, to
 * name what an STK500v1 programmer finds when it is not the image's part
 * (docs/flash.md §3). */
#define FLASH_MAX_PARTS 16
static uint32_t known_parts(const struct opts *o, struct flash_part *parts, char (*names)[32])
{
	const char *std = o->std ? o->std : getenv("GYR_STD");
	if (!std || !*std)
		std = default_std(o->argv0);
	char dir[4200];
	snprintf(dir, sizeof dir, "%s/hal/devices", std ? std : ".");
	DIR *dp = std ? opendir(dir) : NULL;
	uint32_t n = 0;
	struct dirent *e;
	while (dp && n < FLASH_MAX_PARTS && (e = readdir(dp)) != NULL) {
		if (e->d_name[0] == '.' || strlen(e->d_name) >= 32)
			continue;
		struct opts d = *o;
		d.ninputs = 0;
		d.target = e->d_name;
		d.need_part = 0;
		struct program p;
		int rc;
		int before = diag_error_count();
		if (front_end(&d, &p, &rc, 0) && p.manifest &&
		    (p.manifest->signature[0] || p.manifest->signature[1] || p.manifest->signature[2])) {
			snprintf(names[n], 32, "%s", p.manifest->name);
			parts[n].name = names[n];
			memcpy(parts[n].sig, p.manifest->signature, 3);
			n++;
		}
		types_reset();
		program_free(&p);
		if (diag_error_count() != before)
			break;
	}
	if (dp)
		closedir(dp);
	return n;
}

/* ---- gyr device list (docs/manifest.md §18) ------------------------------- */

static int cmp_name32(const void *a, const void *b)
{
	return strcmp((const char *)a, (const char *)b);
}

/* A frequency as "16.5 MHz", "125 MHz", "128 kHz". */
static void hz_text(uint64_t hz, char *buf, size_t n)
{
	if (hz >= 1000000 && hz % 1000 == 0) {
		char frac[8];
		snprintf(frac, sizeof frac, "%06" PRIu64, hz % 1000000);
		for (int k = 5; k >= 0 && frac[k] == '0'; k--)
			frac[k] = 0;
		snprintf(buf, n, "%" PRIu64 "%s%s MHz", hz / 1000000, frac[0] ? "." : "", frac);
	} else if (hz >= 1000 && hz % 1000 == 0)
		snprintf(buf, n, "%" PRIu64 " kHz", hz / 1000);
	else
		snprintf(buf, n, "%" PRIu64 " Hz", hz);
}

#define DEVICE_MAX 64

/* ---- gyr new NAME [--host HOST | --target PART] ---------------------------- */
/* NAME/gyr.toml and NAME/src/main.gyr. NAME may be `.` or an existing
 * directory (the project is made in place); nothing is ever overwritten. */

/* Is std's hal/SUB/NAME a manifest (a directory, as gyr device list reads)? */
static int new_has_manifest(const char *std, const char *sub, const char *name)
{
	char path[4200];
	struct stat st;
	snprintf(path, sizeof path, "%s/hal/%s/%s", std, sub, name);
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

/* The manifests of std/hal/SUB, sorted, as one comma-separated line (a host's
 * first underscore shown as the command line spells it). */
static void new_list_manifests(const char *std, const char *sub, int dashes, char *out, size_t cap)
{
	static char names[DEVICE_MAX][32];
	uint32_t n = 0;
	char dir[4200];
	snprintf(dir, sizeof dir, "%s/hal/%s", std, sub);
	DIR *dp = opendir(dir);
	struct dirent *e;
	while (dp && (e = readdir(dp)) != NULL) {
		if (e->d_name[0] == '.' || strlen(e->d_name) >= 32 || n == DEVICE_MAX)
			continue;
		const char *mobile = dashes ? host_mobile_name(e->d_name) : NULL;
		snprintf(names[n], 32, "%.31s", mobile ? mobile : e->d_name);
		char *us = dashes && !mobile ? strchr(names[n], '_') : NULL;
		if (us)
			*us = '-';   /* linux_x86_64 is --host linux-x86_64 */
		n++;
	}
	if (dp)
		closedir(dp);
	qsort(names, n, sizeof names[0], cmp_name32);
	size_t len = 0;
	out[0] = '\0';
	for (uint32_t i = 0; i < n && len + 34 < cap; i++)
		len += (size_t)snprintf(out + len, cap - len, "%s%s", i ? ", " : "", names[i]);
}

static int new_write(const char *path, const char *text)
{
	FILE *f = fopen(path, "wx");
	if (!f || fputs(text, f) == EOF || fclose(f) != 0) {
		error_plain("new: cannot write %s: %s", path, strerror(errno));
		return -1;
	}
	return 0;
}

static int new_fail(void)
{
	diag_summary();
	return EXIT_USAGE;
}

int cmd_new(const struct opts *o)
{
	int mobile = host_mobile_name(o->host) != NULL;
	int game = o->project_template == TEMPLATE_GAME2D;
	int desktop = o->project_template == TEMPLATE_DESKTOP;
	int gui = o->project_template == TEMPLATE_MOBILE_GUI || o->project_template == TEMPLATE_GUI;
	if ((game && o->target) || (desktop && (o->target || mobile))) {
		error_plain("new: %s", game ? "game2d needs a desktop or mobile host" : "desktop needs a desktop host");
		return new_fail();
	}
	if ((gui || o->project_template == TEMPLATE_MOBILE) && !mobile) {
		const char *kind = o->project_template == TEMPLATE_GUI ? "gui" : gui ? "mobile-gui" : "mobile";
		error_plain("new: %s needs --target android, android-x86_64, ios-sim-aarch64 or ios-aarch64", kind);
		return new_fail();
	}
	if (o->ninputs != 1) {
		error_plain("new: give the project's name or directory "
			    "(gyr new NAME [--host HOST | --target PART])");
		return new_fail();
	}
	if (o->host && o->target) {
		error_plain("new: --host and --target are exclusive");
		return new_fail();
	}
	const char *dir = o->inputs[0];
	size_t dn = strlen(dir);
	while (dn > 1 && dir[dn - 1] == '/')
		dn--;
	if (dn == 0 || dn >= 3000) {
		error_plain("new: invalid project directory '%s'", dir);
		return new_fail();
	}
	char dpath[3100];
	snprintf(dpath, sizeof dpath, "%.*s", (int)dn, dir);
	/* the target, checked against the standard library's manifests as
	 * gyr build loads them */
	const char *std = o->std ? o->std : getenv("GYR_STD");
	if (!std || !*std)
		std = default_std(o->argv0);
	char target_line[160] = "";
	int is_device = 0;
	if (o->host || o->target) {
		char list[2048], dev[64], mod[64];
		const char *arch = NULL;
		if (!std) {
			error_plain("new: no standard library found to check the target against "
				    "(use --std DIR or GYR_STD)");
			return new_fail();
		}
		if (o->host) {
			if (host_normalize_name(o->host, mod, sizeof mod) != 0 ||
			    !new_has_manifest(std, "hosts", mod)) {
				new_list_manifests(std, "hosts", 1, list, sizeof list);
				error_plain("new: no host manifest for '%s'; hosts: %s", o->host, list);
				return new_fail();
			}
			snprintf(target_line, sizeof target_line, "[target]\nhost = \"%.64s\"\n",
				 o->host_native ? "native" : o->host);
		} else {
			const char *part = split_target(o->target, dev, sizeof dev, &arch);
			if (strchr(part, '.') || strchr(part, '/') || !new_has_manifest(std, "devices", part) ||
			    (arch && !driver_has_riscv(std, part))) {
				new_list_manifests(std, "devices", 0, list, sizeof list);
				error_plain("new: no device manifest for target '%s'; devices: %s", o->target,
					    list);
				return new_fail();
			}
			is_device = 1;
			snprintf(target_line, sizeof target_line, "[target]\ndevice = \"%.64s\"\n%s%s%s", part,
				 arch ? "arch = \"" : "", arch ? arch : "", arch ? "\"\n" : "");
		}
	} else if (host_native_name()) {
		/* neither: a program for the machine gyr runs on, whichever that is
		 * (build, run and test agree on it) */
		snprintf(target_line, sizeof target_line, "[target]\nhost = \"native\"\n");
	}
	/* the project's name: the directory's last component (`.`: the working
	 * directory's) */
	char name[256] = "";
	const char *last = strrchr(dpath, '/');
	last = last && dn > 1 ? last + 1 : dpath;
	if (!strcmp(last, ".") || !strcmp(last, "..")) {
		char *rp = realpath(dpath, NULL);
		const char *rl = rp ? strrchr(rp, '/') : NULL;
		snprintf(name, sizeof name, "%.255s", rl ? rl + 1 : "");
		free(rp);
	} else {
		snprintf(name, sizeof name, "%.255s", last);
	}
	size_t nl = strlen(name);
	int ok = nl > 0 && nl <= 64 &&
		 ((name[0] >= 'a' && name[0] <= 'z') || (name[0] >= 'A' && name[0] <= 'Z'));
	for (size_t i = 0; ok && i < nl; i++) {
		char c = name[i];
		ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
		     c == '-' || c == '_';
	}
	if (!ok) {
		error_plain("new: invalid project name '%s': use 1 to 64 letters, digits, '-' and '_', "
			    "starting with a letter", name);
		return new_fail();
	}
	/* never overwrite */
	char toml[3200], src[3200], main_path[3300];
	snprintf(toml, sizeof toml, "%s/gyr.toml", dpath);
	snprintf(src, sizeof src, "%s/src", dpath);
	snprintf(main_path, sizeof main_path, "%s/src/main.gyr", dpath);
	struct stat st;
	if (stat(dpath, &st) == 0 && !S_ISDIR(st.st_mode)) {
		error_plain("new: %s exists and is not a directory", dpath);
		return new_fail();
	}
	int has_toml = lstat(toml, &st) == 0;
	if (has_toml || lstat(main_path, &st) == 0) {
		error_plain("new: %s already holds a project (%s exists); nothing was changed", dpath,
			    has_toml ? "gyr.toml" : "src/main.gyr");
		return new_fail();
	}
	char text[768];
	snprintf(text, sizeof text, "[project]\nname = \"%s\"\ngyr = \"0.1\"\n%s%s", name,
		 target_line[0] ? "\n" : "", target_line);
	const char *main_text = is_device ? "fn main() -> never {\n    loop {}\n}\n"
					  : "use fmt\n\nfn main() {\n    fmt.println(\"hello, world\")\n}\n";
	char desktop_main[1024];
	if (desktop || mobile) {
		/* An Android package segment can't contain '-' and an iOS
		 * bundle identifier can't contain '_'. Keep one id for both. */
		char slug[sizeof name];
		size_t used = 0;
		for (size_t i = 0; i < nl; i++) {
			if (name[i] == '_' || name[i] == '-') {
				if (!mobile)
					slug[used++] = '-';
			} else {
				slug[used++] = name[i];
			}
		}
		slug[used] = 0;
		size_t len = strlen(text);
		snprintf(text + len, sizeof text - len,
			 "\n[app]\nname = \"%s\"\nidentifier = \"com.example.%s\"\nversion = \"1.0.0\"\n%s", name, slug,
			 mobile ? "\n[ios]\nminimum_version = \"17.0\"\norientations = [\"portrait\"]\n"
				  "\n[android]\nmin_sdk = 28\nversion_code = 1\n" : "");
	}
	if (desktop || gui || game) {
		const char *lib = game ? "game" : "gui";
		size_t len = strlen(text);
		snprintf(text + len, sizeof text - len, "\n[deps]\n%s = { lib = \"%s\" }\n%s", lib, lib,
			 mobile && game ? "audio = { lib = \"audio\" }\n" : "");
	}
	if (mobile) {
		char path[BUNDLE_PATH_MAX];
		const char *starter = game ? "game2d" : o->project_template == TEMPLATE_GUI ? "dayhike" :
				      gui ? "gui" : "main";
		if (!std || snprintf(path, sizeof path, "%s/hal/mobile/%s.gyr.in", std, starter) >= (int)sizeof path) {
			error_plain("new: cannot locate the mobile template under std/hal/mobile");
			return new_fail();
		}
		int file = diag_load_file(path);
		if (file < 0)
			return new_fail();
		main_text = diag_file((uint32_t)file)->text;
	}
	if (desktop) {
		snprintf(desktop_main, sizeof desktop_main,
			 "use gui\n"
			 "use gui.app\n"
			 "\n"
			 "struct Counter {\n"
			 "    button: u32,\n"
			 "    count: u32,\n"
			 "}\n"
			 "\n"
			 "pub fn declare(m: &mut Counter, ui: &mut gui.Ui) {\n"
			 "    gui.labelf(ui, \"Count {}\", m.count)\n"
			 "    m.button = gui.button(ui, \"Add one\")\n"
			 "}\n"
			 "\n"
			 "pub fn update(m: &mut Counter, ui: &gui.Ui) -> bool {\n"
			 "    if !gui.clicked(ui, m.button) { return false }\n"
			 "    m.count += 1\n"
			 "    true\n"
			 "}\n"
			 "\n"
			 "async fn main() -> u8 {\n"
			 "    var m = Counter { button: 0, count: 0 }\n"
			 "    await app.run(\"%s\", 360, 220, &mut m)\n"
			 "}\n", name);
		main_text = desktop_main;
	}
	if (game && !mobile) {
		main_text =
			"use game\n"
			"use game.Key\n"
			"use gfx\n"
			"\n"
			"async fn main() {\n"
			"    var (w, dev) = (await gfx.open_window(\"Game\", 960, 540)).unwrap()\n"
			"    let r = gfx.new(&mut dev).unwrap()\n"
			"    var g = game.new(r, &mut w)\n"
			"    game.set_fixed_timestep(&mut g, 1.0 / 60.0)\n"
			"    var x: f32 = 120.0\n"
			"    while game.begin(&mut g) {\n"
			"        if game.is_key_pressed(&g, Key.Escape) { break }\n"
			"        let (width, height) = game.size(&g)\n"
			"        for _ in 0..game.fixed_steps(&mut g) {\n"
			"            if game.is_key_down(&g, Key.Left) { x -= 5.0 }\n"
			"            if game.is_key_down(&g, Key.Right) { x += 5.0 }\n"
			"            x = x.min((width as f32) - 16.0).max(16.0)\n"
			"        }\n"
			"        game.clear_background(&mut g, game.rgb(0x122135))\n"
			"        game.draw_circle(&mut g, x, (height as f32) * 0.5, 16.0, game.rgb(0x69E2B6))\n"
			"        await game.end(&mut g)\n"
			"    }\n"
			"    game.close(g)\n"
			"    gfx.close_window(dev, w)\n"
			"}\n";
	}
	if ((mkdir(dpath, 0777) != 0 && errno != EEXIST) || (mkdir(src, 0777) != 0 && errno != EEXIST)) {
		error_plain("new: cannot create %s: %s", src, strerror(errno));
		return new_fail();
	}
	if (new_write(toml, text) != 0 || new_write(main_path, main_text) != 0)
		return new_fail();
	printf("created %s\ncreated %s\n", toml, main_path);
	int ios_device = mobile && !strcmp(o->host, "ios-aarch64");
	printf("next: gyr %s %s%s\n", is_device || ios_device ? "build" : "run", dpath, ios_device ? " --bundle" : "");
	return 0;
}

/* The first error a check of a program reports, for gyr device list. */
struct first_error {
	int n;
	char text[512];
};

static void first_error_sink(void *ctx, const char *level, span sp, const char *msg)
{
	struct first_error *fe = ctx;
	if (strcmp(level, "error") || fe->n++)
		return;
	const struct source_file *f = sp.file != UINT32_MAX ? diag_file(sp.file) : NULL;
	if (f) {
		uint32_t line = 1;
		for (uint32_t i = 0; i < sp.start && i < f->len; i++)
			line += f->text[i] == '\n';
		const char *slash = strrchr(f->name, '/');
		snprintf(fe->text, sizeof fe->text, "%s:%u: %s", slash ? slash + 1 : f->name, line, msg);
	} else {
		snprintf(fe->text, sizeof fe->text, "%s", msg);
	}
}

/* gyr device list [FILE.gyr]: every manifest of the standard library's
 * hal/devices, loaded as --target loads it, with its arch, clock, tier and
 * capabilities; with a program, whether `gyr check --target NAME FILE`
 * passes on each, or its first error (a package's tier or requires the
 * part does not meet, docs/deps.md §7). `add` comes later. */
int cmd_device(const struct opts *o)
{
	if (o->ninputs < 1 || o->ninputs > 2 || strcmp(o->inputs[0], "list")) {
		if (o->ninputs == 1 && !strcmp(o->inputs[0], "add"))
			return not_yet(o);
		error_plain("device: the subcommand is list (gyr device list)");
		diag_summary();
		return EXIT_USAGE;
	}
	const char *std = o->std ? o->std : getenv("GYR_STD");
	if (!std || !*std)
		std = default_std(o->argv0);
	char dir[4200];
	snprintf(dir, sizeof dir, "%s/hal/devices", std ? std : ".");
	DIR *dp = std ? opendir(dir) : NULL;
	if (!dp) {
		error_plain("device: no standard library's hal/devices at %s (use --std DIR or GYR_STD)",
			    dir);
		diag_summary();
		return EXIT_USAGE;
	}
	static char names[DEVICE_MAX][32];
	uint32_t n = 0;
	struct dirent *e;
	while ((e = readdir(dp)) != NULL) {
		if (e->d_name[0] == '.' || strlen(e->d_name) >= 32)
			continue;
		if (n == DEVICE_MAX) {
			error_plain("device: %s holds more than DEVICE_MAX = %d manifests", dir, DEVICE_MAX);
			break;
		}
		snprintf(names[n++], 32, "%.31s", e->d_name);
		/* a second core section is listed as a part of its own (§24.10) */
		if (n < DEVICE_MAX && strlen(e->d_name) + 6 < 32 && driver_has_riscv(std, e->d_name))
			snprintf(names[n++], 32, "%.25s-riscv", e->d_name);
	}
	closedir(dp);
	qsort(names, n, sizeof names[0], cmp_name32);
	for (uint32_t i = 0; i < n; i++) {
		struct opts d = *o;
		d.ninputs = 0;
		d.target = names[i];
		d.need_part = 0;
		struct program p;
		int rc;
		if (front_end(&d, &p, &rc, 0) && p.manifest) {
			const struct manifest *m = p.manifest;
			char caps[256] = "no CAPS", clock[32];
			if (m->caps.present)
				deps_caps_text(m, caps, sizeof caps);
			hz_text(m->clock_hz, clock, sizeof clock);
			printf("%-11s %-10s %-9s", m->name, m->arch, clock);
			if (m->caps.present)
				printf(" tier %u", m->caps.tier);
			printf("  %s\n", caps);
			/* a part that names its cores (docs/manifest.md §25): a line each */
			for (uint32_t k = 0; k < m->ncores; k++) {
				const struct mf_core *c = &m->cores[k];
				hz_text(c->clock_hz, clock, sizeof clock);
				printf("  core %-4s %-10s %-9s tier %u  %u bytes in %s, exec = %s", c->name,
				       c->isa.text, clock, c->tier, m->regions[c->ram].size,
				       m->regions[c->ram].name, c->exec_full ? "full" : "micro");
				if (c->loaded_by >= 0)
					printf(", loaded by %s via %s", m->cores[c->loaded_by].name, c->via);
				printf("\n");
			}
		} else if (!diag_error_count()) {
			error_plain("device: hal/devices/%s declares no DEVICE", names[i]);
		}
		types_reset();
		program_free(&p);
		if (o->ninputs == 2 && !diag_error_count()) {
			d.inputs[0] = o->inputs[1];
			d.ninputs = 1;
			d.no_lock = 1;
			struct first_error fe = {0, ""};
			diag_set_sink(first_error_sink, &fe);
			front_end(&d, &p, &rc, 0);
			diag_set_sink(NULL, NULL);
			types_reset();
			program_free(&p);
			if (fe.n)
				printf("            %d error%s: %s\n", fe.n, fe.n == 1 ? "" : "s", fe.text);
			else
				printf("            %s checks\n", o->inputs[1]);
			diag_reset();
		}
	}
	fflush(stdout);
	diag_summary();
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

static int write_hex(const struct avr_image *img, const char *path)
{
	FILE *f = fopen(path, "w");
	if (!f) {
		error_plain("cannot write '%s'", path);
		return -1;
	}
	avr_write_hex(img, f);
	if (fclose(f) != 0) {
		error_plain("cannot write '%s'", path);
		return -1;
	}
	return 0;
}

/* The timeouts of STK500v1 (docs/flash.md §3): GYR_STK500_SETTLE_MS
 * overrides the 2 s an Arduino takes to start its sketch after the port
 * opens it (the suite's fake programmer starts at once). */
static int settle_ms(int arduino)
{
	const char *s = getenv("GYR_STK500_SETTLE_MS");
	char *end;
	long v = s && *s ? strtol(s, &end, 10) : -1;
	/* optiboot listens about 1 s after the reset the open makes, so the
	 * "arduino" programmer waits only for the reset (docs/flash.md §3). */
	return s && *s && !*end && v >= 0 && v <= 60000 ? (int)v : arduino ? 50 : 2000;
}

/* ---- flashing by copy (docs/flash.md §9) ------------------------------------ */

#define FLASH_MAX_UF2 16       /* manifests read to name a family or a Board-ID */

struct uf2_part {
	char name[32], board[32], volume[32];
	uint32_t family;
};

/* The parts std's manifests flash by copy: their family, Board-ID and
 * drive (docs/flash.md §9.2), as known_parts finds signatures. */
static uint32_t known_uf2(const struct opts *o, struct uf2_part *parts)
{
	const char *std = o->std ? o->std : getenv("GYR_STD");
	if (!std || !*std)
		std = default_std(o->argv0);
	char dir[4200];
	snprintf(dir, sizeof dir, "%s/hal/devices", std ? std : ".");
	DIR *dp = std ? opendir(dir) : NULL;
	uint32_t n = 0;
	struct dirent *e;
	int stop = 0;
	while (dp && !stop && n < FLASH_MAX_UF2 && (e = readdir(dp)) != NULL) {
		if (e->d_name[0] == '.' || strlen(e->d_name) >= 26)
			continue;
		/* each core section: the RISC-V one has a family of its own (§24.10) */
		char rv[32];
		snprintf(rv, sizeof rv, "%.25s-riscv", e->d_name);
		for (int k = 0; k < 1 + driver_has_riscv(std, e->d_name) && n < FLASH_MAX_UF2; k++) {
			struct opts d = *o;
			d.ninputs = 0;
			d.target = k ? rv : e->d_name;
			d.need_part = 0;
			struct program p;
			int rc, before = diag_error_count();
			if (front_end(&d, &p, &rc, 0) && p.manifest && p.manifest->uf2.present) {
				const struct mf_uf2 *u = &p.manifest->uf2;
				snprintf(parts[n].name, sizeof parts[n].name, "%s", p.manifest->name);
				snprintf(parts[n].board, sizeof parts[n].board, "%s", u->board);
				snprintf(parts[n].volume, sizeof parts[n].volume, "%s", u->volume);
				parts[n++].family = u->family;
			}
			types_reset();
			program_free(&p);
			if (diag_error_count() != before) {
				stop = 1;
				break;
			}
		}
	}
	if (dp)
		closedir(dp);
	return n;
}

/* The milliseconds gyr flash waits for the drive to go (docs/flash.md
 * §9.2): GYR_UF2_TIMEOUT_MS (0 to 600000; the suite shortens it), else
 * UF2_TIMEOUT_MS. */
static int uf2_timeout_ms(void)
{
	const char *s = getenv("GYR_UF2_TIMEOUT_MS");
	char *end;
	long v = s && *s ? strtol(s, &end, 10) : -1;
	return s && *s && !*end && v >= 0 && v <= 600000 ? (int)v : UF2_TIMEOUT_MS;
}

/* The UF2 file's n bytes (already checked) for part p copied to its
 * drive, as name, and the wait for the drive to go; with --dry-run only
 * what it would do. 0, or 1 after reporting. */
static int flash_copy_uf2(const struct opts *o, const struct uf2_part *p, const uint8_t *b, size_t n,
			  const char *name)
{
	struct uf2_part known[FLASH_MAX_UF2];
	const char *boards[FLASH_MAX_UF2], *parts[FLASH_MAX_UF2];
	uint32_t nk = known_uf2(o, known);
	for (uint32_t k = 0; k < nk; k++)
		boards[k] = known[k].board, parts[k] = known[k].name;
	const char *drive = o->drive ? o->drive : getenv("GYR_DRIVE");
	struct uf2_flash_opts fo = {
		.drive = drive && *drive ? drive : NULL, .volume = p->volume, .board = p->board,
		.part = p->name, .root = getenv("GYR_UF2_ROOT"), .boards = boards, .parts = parts,
		.nparts = nk,
	};
	char path[1200], err[1600];
	const char *will = o->dry_run ? "would " : "";
	int found = uf2_find_drive(&fo, path, sizeof path, err, sizeof err), note = 0;
	if (found < 0) {
		error_plain("flash: %s", err);
		return 1;
	}
	if (!found) {
		printf("uf2: %scopy %s (%zu bytes) to the %s drive, which is not mounted\n", will, name, n,
		       p->volume);
		fflush(stdout);
		if (o->dry_run)
			return 0;
		error_plain("flash: no %s drive: hold BOOTSEL while plugging the board in (it shows the "
			    "drive), or give --drive PATH or GYR_DRIVE", p->volume);
		return 1;
	}
	if (uf2_check_drive(&fo, path, &note, err, sizeof err) != 0) {
		error_plain("flash: %s", err);
		return 1;
	}
	if (note)
		printf("uf2: %s has no INFO_UF2.TXT; --drive names it, so the image goes there unchecked\n",
		       path);
	else
		printf("uf2: the drive at %s is the %s (Board-ID %s)\n", path, p->name, p->board);
	printf("uf2: %scopy %s (%zu bytes) to %s/%s, then wait for the drive to go\n", will, name, n,
	       path, name);
	fflush(stdout);
	if (o->dry_run)
		return 0;
	if (uf2_copy(path, name, b, n, err, sizeof err) != 0 ||
	    uf2_wait_gone(path, uf2_timeout_ms(), err, sizeof err) != 0) {
		error_plain("flash: %s", err);
		return 1;
	}
	printf("uf2: copied; the drive went: the %s runs the image\n", p->name);
	fflush(stdout);
	return 0;
}

/* The last component of a path. */
static const char *base_name(const char *path)
{
	const char *b = strrchr(path, '/');
	return b ? b + 1 : path;
}

/* Is a CMSIS-DAP probe there, and the boot ROM's drive not (the choice
 * when nothing names a programmer, docs/flash.md §10.7)? */
static int probe_there(const struct opts *o, const struct manifest *m)
{
	char path[512], usb[700], why[700], dpath[1200], err[1600];
	if (dap_choose(o->probe, path, sizeof path, usb, sizeof usb, why, sizeof why) != 1)
		return 0;
	const char *drive = o->drive ? o->drive : getenv("GYR_DRIVE");
	struct uf2_flash_opts fo = {
		.drive = drive && *drive ? drive : NULL, .volume = m->uf2.volume, .board = m->uf2.board,
		.part = m->name, .root = getenv("GYR_UF2_ROOT"),
	};
	return uf2_find_drive(&fo, dpath, sizeof dpath, err, sizeof err) == 0;
}

/* gyr flash for a part flashed by copy (docs/flash.md §9): the image
 * built for the part (its second stage first), written as PROG.uf2 with
 * PROG.fmt beside it, read back and its block table printed, then copied
 * to the boot ROM's drive. 0, or 1 after reporting. */
/* gyr flash for an ESP part (docs/esp.md §9, §12): the program built,
 * NAME.bin (the application image), NAME.fmt and NAME.elf written beside
 * each other (not with --dry-run), and the project's three images flashed
 * through the ROM loader. 1 when something failed. */
static int flash_esp_program(const struct opts *o, struct program *p, struct fmt_table *logs)
{
	struct ir_program *ir = NULL;
	struct thumb_image *img = backend_thumb(o, p, &ir);
	int bad = !img;
	char path[4200], fmt[4300];
	struct esp_app app = {0};
	if (!bad && !(o->project && esp_cmd_is_project(o->project))) {
		error_plain("flash: the %s is flashed with its second-stage bootloader and partition table "
			    "from a project ([flash] programmer = \"esp\", [c] blobs with bootloader.bin: "
			    "docs/targets.md); build the application with gyr build -o NAME.bin and flash it "
			    "with gyr flash --programmer esp NAME.bin", p->manifest->name);
		bad = 1;
	}
	if (!bad) {
		image_path(o, path, sizeof path);
		beside(path, sizeof path, path, ".bin");
		bad = esp_write_app(p, img, NULL, &app) != 0;
	}
	if (!bad && !o->dry_run) {
		FILE *f = fopen(path, "wb");
		if (!f || fwrite(app.bytes, 1, app.len, f) != app.len || fclose(f) != 0) {
			error_plain("cannot write '%s'", path);
			bad = 1;
		}
		if (!bad && (write_record(p, path) != 0 || (!o->strip && elf_beside_thumb(img, path) != 0)))
			bad = 1;
	}
	if (!bad) {
		fmt_copy(logs, image_record(p));
		thumb_print_bar(img, stdout);
		fflush(stdout);
		bad = esp_cmd_flash_project(o, o->project, path, app.bytes, app.len, fmt, sizeof fmt) != EXIT_OK;
	}
	if (img)
		thumb_free(img);
	ir_free(ir);
	return bad;
}

static int flash_thumb(const struct opts *o, struct program *p, struct fmt_table *logs)
{
	if (p->manifest && p->manifest->riscv.present && esp_chip_by_name(p->manifest->name))
		return flash_esp_program(o, p, logs);
	struct ir_program *ir = NULL;
	struct thumb_image *img = backend_thumb(o, p, &ir);
	const struct manifest *m = p->manifest;
	const char *prog = programmer_of(o, p);
	int bad = !img;
	char path[4200], err[400];
	/* nothing said: the boot ROM's drive when it is there, else a probe
	 * that is (docs/flash.md §10.7) */
	if (img && !o->programmer && !p->cfg.programmer[0] && m->uf2.present && m->swd.present &&
	    probe_there(o, m))
		prog = "cmsis-dap";
	/* the first test keeps gcc from a -Wstring-compare of programmer_of's "stk500v1" */
	int dap = prog[0] == 'c' && !strcmp(prog, "cmsis-dap");
	if (img && strcmp(prog, "uf2") && !dap) {
		error_plain("flash: the %s is flashed by copying a UF2 file (programmer uf2) or through "
			    "a debug probe (cmsis-dap), not by '%s'", m->name, prog);
		bad = 1;
	} else if (img && !m->uf2.present) {
		error_plain("flash: the %s's manifest has no UF2 (family and drive), so gyr cannot flash "
			    "it by copy", m->name);
		bad = 1;
	}
	if (!bad) {
		image_path(o, path, sizeof path);
		if (!o->output)
			beside(path, sizeof path, path, ".uf2");
		else if (!ends_with(path, ".uf2")) {
			error_plain("flash: -o %s: the %s is flashed with a .uf2 file", path, m->name);
			bad = 1;
		}
	}
	arena a = {0};
	uint8_t *uf2 = NULL;
	size_t n = 0;
	if (!bad) {
		char *text = NULL;
		FILE *f = open_memstream(&text, &n);
		if (f) {
			thumb_write_uf2(img, f);
			fclose(f);
			uf2 = arena_alloc(&a, n + 1);
			memcpy(uf2, text, n);
		}
		free(text);
		bad = !uf2;
	}
	if (!bad && !o->dry_run) {
		FILE *f = fopen(path, "wb");
		if (!f || fwrite(uf2, 1, n, f) != n || fclose(f) != 0) {
			error_plain("cannot write '%s'", path);
			bad = 1;
		} else if (write_record(p, path) != 0 || (!o->strip && elf_beside_thumb(img, path) != 0)) {
			bad = 1;
		}
	}
	if (!bad) {
		fmt_copy(logs, image_record(p));
		thumb_print_bar(img, stdout);
		struct uf2_file uf;
		if (uf2_read(&a, uf2, n, &uf, err, sizeof err) != 0) {
			error_plain("flash: the UF2 file gyr wrote does not read back: %s", err);
			bad = 1;
		} else {
			uf2_print(&uf, base_name(path), m->name, stdout);
		}
	}
	struct dap_part dpart;
	if (!bad && dap)
		dap_part_of(m, &dpart);
	struct uf2_part part;
	if (!bad) {
		snprintf(part.name, sizeof part.name, "%s", m->name);
		snprintf(part.board, sizeof part.board, "%s", m->uf2.board);
		snprintf(part.volume, sizeof part.volume, "%s", m->uf2.volume);
		part.family = m->uf2.family;
	}
	thumb_free(img);
	ir_free(ir);
	if (!bad)
		bad = dap ? flash_dap_run(o, &dpart, uf2, n) : flash_copy_uf2(o, &part, uf2, n, base_name(path));
	arena_free(&a);
	return bad;
}

/* gyr flash PROG.uf2 (docs/flash.md §9.3): a UF2 file read and checked,
 * its block table printed, its part found by its family (--target must
 * agree), and copied as flash_copy_uf2 does. */
static int flash_uf2_file(const struct opts *o, const char *file)
{
	arena a = {0};
	size_t n = 0;
	uint8_t *b = read_whole(&a, file, &n);
	struct uf2_file uf;
	char err[400];
	int rc = EXIT_OK;
	if (!b) {
		rc = EXIT_USAGE;
	} else if (uf2_read(&a, b, n, &uf, err, sizeof err) != 0) {
		error_plain("flash: %s: %s", file, err);
		rc = EXIT_ERRORS;
	}
	struct uf2_part known[FLASH_MAX_UF2];
	const struct uf2_part *part = NULL;
	uint32_t nk = rc == EXIT_OK ? known_uf2(o, known) : 0;
	for (uint32_t k = 0; k < nk; k++)
		if (known[k].family == uf.family && !part)
			part = &known[k];
	if (rc == EXIT_OK && !part) {
		error_plain("flash: %s is for UF2 family 0x%08" PRIx32 ", which no manifest of the "
			    "standard library names", file, uf.family);
		rc = EXIT_ERRORS;
	} else if (rc == EXIT_OK && o->target && strcmp(o->target, part->name)) {
		error_plain("flash: %s is for the %s (UF2 family 0x%08" PRIx32 "), not the %s", file,
			    part->name, uf.family, o->target);
		rc = EXIT_ERRORS;
	}
	if (rc == EXIT_OK && o->programmer && !strcmp(o->programmer, "cmsis-dap")) {
		/* through a probe (docs/flash.md §10.7): the part by its family */
		struct dap_part dk[DAP_MAX_PARTS];
		uint32_t nd = dap_known_parts(o, dk), k = 0;
		while (k < nd && dk[k].family != uf.family)
			k++;
		uf2_print(&uf, base_name(file), part->name, stdout);
		if (k == nd) {
			error_plain("flash: the %s's manifest has no SWD, so a CMSIS-DAP probe cannot flash it",
				    part->name);
			rc = EXIT_ERRORS;
		} else if (flash_dap_run(o, &dk[k], b, n) != 0) {
			rc = EXIT_ERRORS;
		}
	} else if (rc == EXIT_OK) {
		uf2_print(&uf, base_name(file), part->name, stdout);
		if (flash_copy_uf2(o, part, b, n, base_name(file)) != 0)
			rc = EXIT_ERRORS;
	}
	arena_free(&a);
	return rc;
}

/* Builds the program, checks the image for the programmer, writes it
 * (and its record) and hands it over: STK500v1 natively, micronucleus
 * through avrdude, a copy for a part flashed by UF2. With --dry-run it
 * says what it would do and writes nothing. Fills logs with the image's
 * record for the monitor. */
static int flash_program(const struct opts *o, struct fmt_table *logs)
{
	struct program p;
	int lrc, bad = 0;
	char err[600];
	int fe = front_end(o, &p, &lrc, 0);
	if (fe && thumb_target(p.manifest)) {
		bad = flash_thumb(o, &p, logs);
	} else if (fe) {
		struct ir_program *ir = NULL;
		struct avr_image *img = backend(o, &p, &ir);
		const char *prog = programmer_of(o, &p);
		int micro = !strcmp(prog, "micronucleus");
		int arduino = !strcmp(prog, "arduino");
		if (img && !strcmp(prog, "uf2")) {
			error_plain("flash: the %s is not flashed by copying a UF2 file (its manifest has no "
				    "UF2); use stk500v1, arduino or micronucleus", p.manifest->name);
			bad = 1;
		} else if (img && !strcmp(prog, "cmsis-dap")) {
			error_plain("flash: the %s has no SWD in its manifest: a CMSIS-DAP probe flashes the "
				    "Cortex-M parts (docs/targets.md); use stk500v1, arduino or micronucleus",
				    p.manifest->name);
			bad = 1;
		} else if (img && !micro && !arduino && strcmp(prog, "stk500v1")) {
			error_plain("flash: no programmer '%s' (stk500v1: an Arduino running ArduinoISP; "
				    "arduino: a bootloader speaking STK500v1, as the Uno's optiboot; "
				    "micronucleus: a USB bootloader, through avrdude)", prog);
			bad = 1;
		}
		uint32_t boot = p.cfg.bootloader;
		if (img && !bad && micro && !boot) {
			error_plain("flash: micronucleus needs to know where the bootloader starts: "
				    "[flash] bootloader in gyr.toml, as in bootloader = 0x1780");
			bad = 1;
		}
		if (img && !bad && micro &&
		    micronucleus_check(img->flash, img->flash_size, boot, err, sizeof err) != 0) {
			error_plain("flash: %s", err);
			bad = 1;
		}
		char path[4200];
		if (img && !bad) {
			image_path(o, path, sizeof path);
			if (!o->dry_run && (write_hex(img, path) != 0 || write_record(&p, path) != 0 ||
					    (!o->strip && elf_beside_avr(img, path) != 0)))
				bad = 1;
			fmt_copy(logs, image_record(&p));
		}
		if (img && !bad) {
			const struct manifest *m = p.manifest;
			const char *will = o->dry_run ? "would " : "";
			avr_print_bar(img, stdout);
			if (micro) {
				const char *argv[16];
				char ubuf[4300];
				const char *avrdude = getenv("AVRDUDE");
				micronucleus_argv(avrdude && *avrdude ? avrdude : "avrdude", m->name, path,
						  ubuf, sizeof ubuf, argv);
				printf("micronucleus: %u bytes below the bootloader at 0x%04x (room for %u), "
				       "words 0 and 2 rjmps\n", img->flash_size, boot, boot - 6);
				printf("%srun:", will);
				for (int k = 0; argv[k]; k++)
					printf(" %s", argv[k]);
				printf("\nmicronucleus cannot read flash back: the image is not verified\n");
				fflush(stdout);
				if (!o->dry_run && flash_spawn(argv, err, sizeof err) != 0) {
					error_plain("flash: %s", err);
					bad = 1;
				}
			} else {
				const char *port = o->port ? o->port : getenv("GYR_PORT");
				uint32_t page = m->flash.page, pages = (img->flash_size + page - 1) / page;
				uint32_t baud = p.cfg.baud ? p.cfg.baud : arduino ? STK500_ARDUINO_BAUD : STK500_BAUD;
				printf("%s: %swrite the %s (signature %02X %02X %02X) on %s at %u baud: "
				       "%u bytes in %u page%s of %u, then read them back to verify\n", prog, will,
				       m->name, m->signature[0], m->signature[1], m->signature[2],
				       port && *port ? port : "(no port: --port or GYR_PORT)", baud,
				       img->flash_size, pages, pages == 1 ? "" : "s", page);
				fflush(stdout);
				if (!o->dry_run && (!port || !*port)) {
					error_plain("flash: no serial port: give --port PATH or set GYR_PORT");
					bad = 1;
				} else if (!o->dry_run) {
					struct flash_part parts[FLASH_MAX_PARTS];
					char names[FLASH_MAX_PARTS][32];
					struct stk500_opts so = {
						.port = port, .part = m->name, .page = page,
						.flash_size = m->flash.size, .eeprom_size = m->eeprom.size,
						.settle_ms = settle_ms(arduino), .timeout_ms = 500, .parts = parts,
						.baud = baud, .chip_erase = !arduino,
						.log = stdout,
					};
					memcpy(so.sig, m->signature, 3);
					so.nparts = known_parts(o, parts, names);
					if (stk500_flash(&so, img->flash, img->flash_size, err, sizeof err) != 0) {
						error_plain("flash: %s", err);
						bad = 1;
					}
				}
			}
		}
		avr_free(img);
		ir_free(ir);
	}
	types_reset();
	program_free(&p);
	fflush(stdout);
	if (lrc != 0)
		return EXIT_USAGE;
	return diag_error_count() || bad ? EXIT_ERRORS : EXIT_OK;
}

/* The monitor (docs/flash.md §6): the port at the log table's baud (or
 * --baud), decoded until the input ends, --until passes or a signal. */
static int flash_monitor(const struct opts *o, const struct fmt_table *logs, const char *tname)
{
	const char *port = o->port ? o->port : getenv("GYR_PORT");
	char err[600], found[700];
	int chosen = 0;
	if (!port || !*port) {
		/* USB CDC (docs/flash.md §11): the probe's UART bridge, else the
		 * only CDC port there is */
		char probe[512], usb[700], why[700];
		int hp = dap_choose(o->probe, probe, sizeof probe, usb, sizeof usb, why, sizeof why) == 1;
		if (cdc_choose(hp ? usb : NULL, found, sizeof found, why, sizeof why) != 1) {
			error_plain("flash --monitor: %s", why);
			return EXIT_USAGE;
		}
		port = found;
		chosen = 1;
	}
	uint32_t baud = logs->baud;
	if (o->baud) {
		char *end;
		unsigned long v = strtoul(o->baud, &end, 10);
		if (*end || !v || v > 4000000) {
			error_plain("flash: --baud '%s' is not a baud rate", o->baud);
			return EXIT_USAGE;
		}
		baud = (uint32_t)v;
	}
	if (!baud && (logs->console[0] || o->frames))
		baud = 115200;   /* the part's USB console: a CDC port takes any (docs/flash.md §11) */
	if (!baud) {
		error_plain("flash --monitor: the log table names no log UART, so its baud is not "
			    "known: give --baud N");
		return EXIT_USAGE;
	}
	uint64_t until = 0;
	if (o->until) {
		static const struct {
			const char *u;
			uint64_t ns;
		} units[] = {{"ns", 1}, {"us", 1000}, {"ms", 1000000}, {"s", 1000000000ull},
			     {"min", 60000000000ull}};
		char *end;
		unsigned long long v = strtoull(o->until, &end, 10);
		for (size_t k = 0; k < sizeof units / sizeof *units && !until; k++)
			if (!strcmp(end, units[k].u) && v)
				until = v * units[k].ns;
		if (!until) {
			error_plain("flash: --until '%s' is not a time (a number and ns, us, ms, s or min)",
				    o->until);
			return EXIT_USAGE;
		}
	}
	/* a port that goes is waited for, and one not there yet when it is a
	 * device (docs/flash.md §11) */
	const char *ws = getenv("GYR_MONITOR_WAIT_MS"), *dev = getenv("GYR_DEV");
	char *wend;
	long wv = ws && *ws ? strtol(ws, &wend, 10) : -1;
	int wait = ws && *ws && !*wend && wv >= 0 && wv <= 600000 ? (int)wv : CDC_WAIT_MS;
	int first = chosen || (ws && *ws) || !strncmp(port, "/dev/", 5) ||
		    (dev && *dev && !strncmp(port, dev, strlen(dev)));
	struct monitor_opts mo = {port, baud, until, tname, stdout, wait, first, o->frames};
	if (monitor_run(&mo, logs, err, sizeof err) != 0) {
		error_plain("flash --monitor: %s", err);
		return EXIT_ERRORS;
	}
	return EXIT_OK;
}

/* gyr flash: build, check and write a program to the part, then with
 * --monitor decode its deferred log; or with --monitor and a .fmt (or a
 * .hex, whose .fmt is beside it) only the monitor (docs/flash.md). */
int cmd_flash(const struct opts *o)
{
	const char *table = NULL;
	int nmt = 0;
	/* an ESP part (docs/esp.md §9): flashed through its ROM loader, then
	 * the monitor with the record beside the application image */
	char esp_fmt[4200];
	int esp_rc;
	if (esp_cmd_flash(o, &esp_rc, esp_fmt, sizeof esp_fmt)) {
		if (esp_rc == EXIT_OK && o->monitor && !o->dry_run) {
			arena ea = {0};
			struct fmt_table elogs = {.a = &ea};
			int file = diag_load_file(esp_fmt);
			esp_rc = file < 0 ? EXIT_USAGE : fmt_read(&elogs, (uint32_t)file) != 0
				? EXIT_ERRORS : flash_monitor(o, &elogs, esp_fmt);
			arena_free(&ea);
		}
		fflush(stdout);
		diag_summary();
		return esp_rc;
	}
	if (o->secure || o->key || o->salt) {   /* signing is the ESP images' (docs/esp.md §13.6) */
		error_plain("flash: --secure, --key and --salt sign ESP images (a project for an ESP "
			    "part, an image .bin, OFFSET=FILE); %s%s%s is not one, and is not signed",
			    o->ninputs ? "'" : "", o->ninputs ? o->inputs[0] : "the program",
			    o->ninputs ? "'" : "");
		return EXIT_USAGE;
	}
	for (int k = 0; k < o->ninputs; k++) {
		const char *in = o->inputs[k];
		if (ends_with(in, ".gyr")) {
			nmt++;
		} else if (ends_with(in, ".uf2") && o->ninputs == 1) {
			/* a UF2 file as it is (docs/flash.md §9.3), then the monitor
			 * with the record beside it */
			int rc = flash_uf2_file(o, in);
			if (rc == EXIT_OK && o->monitor && !o->dry_run) {
				arena a = {0};
				struct fmt_table logs = {.a = &a};
				char tname[4200];
				beside(tname, sizeof tname, in, ".fmt");
				int file = diag_load_file(tname);
				rc = file < 0 ? EXIT_USAGE : fmt_read(&logs, (uint32_t)file) != 0
					? EXIT_ERRORS : flash_monitor(o, &logs, tname);
				arena_free(&a);
			}
			fflush(stdout);
			diag_summary();
			return rc;
		} else if ((ends_with(in, ".fmt") || ends_with(in, ".hex")) && !table) {
			table = in;
		} else {
			error_plain("flash: '%s' is neither a program (.gyr files or a project directory) nor "
				    "a log table (.fmt, or the .hex beside one)", in);
			diag_summary();
			return EXIT_USAGE;
		}
	}
	if ((table && nmt) || (!table && !nmt)) {
		error_plain(table ? "flash: a program or a log table, not both"
			    : "flash: no program given (its .gyr files or its project directory)");
		diag_summary();
		return EXIT_USAGE;
	}
	if (table && !o->monitor) {
		error_plain("flash: '%s' is read only by --monitor, for its log table; gyr flash writes "
			    "a program it builds from its .gyr files or project directory", table);
		diag_summary();
		return EXIT_USAGE;
	}
	arena a = {0};
	struct fmt_table logs = {.a = &a};
	char tname[4200];
	int rc = EXIT_OK;
	if (nmt) {
		rc = flash_program(o, &logs);
		image_path(o, tname, sizeof tname);
		beside(tname, sizeof tname, tname, ".fmt");
		if (o->dry_run && o->monitor)
			snprintf(tname, sizeof tname, "of the program (built, not written)");
	} else {
		beside(tname, sizeof tname, table, ".fmt");
		int file = diag_load_file(tname);
		if (file < 0)
			rc = EXIT_USAGE;
		else if (fmt_read(&logs, (uint32_t)file) != 0)
			rc = EXIT_ERRORS;
	}
	if (rc == EXIT_OK && o->monitor)
		rc = flash_monitor(o, &logs, tname);
	arena_free(&a);
	fflush(stdout);
	diag_summary();
	return rc;
}

/* ---- gyr test (docs/tools.md §2) ------------------------------------------ */

#define TEST_HARNESS "(gyr test harness)"

struct test_fn {
	const struct node *fn;
	const struct node *script;   /* #[test(i2c = SCRIPT)]: SCRIPT, or NULL */
	uint32_t selector;           /* case in the image before --affected selection */
};

struct test_set {
	const char *filter;
	struct test_fn *t;
	uint32_t n;
	int whole;                   /* a main function benched whole */
};

static const struct node *test_attr(const struct node *x)
{
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++)
		if (x->attrs->list[i]->name && !strcmp(x->attrs->list[i]->name, "test"))
			return x->attrs->list[i];
	return NULL;
}

/* The last name of a type expression (I2cBus in hal.traits.I2cBus). */
static const char *last_name(const struct node *t)
{
	return t && (t->kind == N_IDENT || t->kind == N_MEMBER) ? t->name : NULL;
}

/* A test's signature (docs/tools.md §2.1): nothing, or the bus it talks
 * to as `bus: &mut B` with B: I2cBus and the script of its MockI2c in
 * the attribute. Returns 0 and sets *script, or reports and returns -1. */
static int test_signature(const struct node *x, const struct node *attr, const struct node **script)
{
	*script = NULL;
	if (x->flags & NF_ASYNC) {
		error_at(x->nsp, "#[test] fn %s is async: a test is a plain fn, which calls async code "
			 "with .block()", x->name);
		return -1;
	}
	if (x->b) {
		error_at(x->b->sp, "#[test] fn %s returns a value: a test returns nothing and fails by "
			 "assert(c) or a trap", x->name);
		return -1;
	}
	if (!x->c) {
		error_at(x->nsp, "#[test] fn %s has no body", x->name);
		return -1;
	}
	if (x->n == 0) {
		if (x->a) {
			error_at(x->a->sp, "#[test] fn %s is generic, and takes no bus to bind it to",
				 x->name);
			return -1;
		}
		if (attr->n) {
			error_at(attr->list[0]->sp, "#[test] takes an argument only for a test that takes a "
				 "bus: #[test(i2c = SCRIPT)] with a parameter `bus: &mut B`, B: I2cBus");
			return -1;
		}
		return 0;
	}
	const struct node *pm = x->list[0], *t = pm->a;
	const struct node *g = x->a && x->a->n == 1 ? x->a->list[0] : NULL;
	int ok = x->n == 1 && !(pm->flags & (NF_SELF | NF_VAR)) && t && t->kind == N_TY_REF &&
		 (t->flags & NF_MUT) && !t->b && !t->c && t->a && t->a->kind == N_IDENT && g &&
		 t->a->name == g->name && last_name(g->a) && !strcmp(last_name(g->a), "I2cBus");
	if (!ok) {
		error_at(x->n == 1 ? pm->sp : x->list[1]->sp, "a #[test] fn takes nothing, or the bus it "
			 "talks to as `bus: &mut B` with <B: I2cBus>; the harness passes a MockI2c");
		return -1;
	}
	const struct node *a = attr->n == 1 ? attr->list[0] : NULL;
	if (!a || a->kind != N_NAMED_ARG || strcmp(a->name, "i2c") != 0) {
		error_at(attr->n ? attr->list[0]->sp : attr->sp, "#[test] fn %s takes a bus, so its "
			 "attribute names the MockI2c's script: #[test(i2c = SCRIPT)]", x->name);
		return -1;
	}
	*script = a->a;
	return 0;
}

static void put_span_to(FILE *f, span sp)
{
	fprintf(f, "%.*s", (int)(sp.end - sp.start), diag_file(sp.file)->text + sp.start);
}

/* At most one case per root item. Rebuild the table in the current
 * program arena each time the front end reloads for a different target. */
static void suite_init(struct program *p, struct test_set *set)
{
	const struct module *m = p->mods[0];
	size_t n = 0;
	for (uint32_t i = 0; i < m->nfiles; i++)
		if (m->files[i].root)
			n += m->files[i].root->n;
	set->t = arena_alloc(&p->a, n * sizeof *set->t);
	set->n = 0;
	set->whole = 0;
}

/* Split large dispatches into a balanced tree of small matches. This
 * bounds the work of exhaustiveness checking and the generated depth
 * (at most 25 splits for a 32-bit selector). */
static void suite_dispatch(FILE *f, const struct test_set *set, const char *selector,
			   uint32_t first, uint32_t end)
{
	if (set->n > 256 && end - first > 128) {
		uint32_t mid = first + (end - first) / 2;
		fprintf(f, "    if %s < %u {\n", selector, mid);
		suite_dispatch(f, set, selector, first, mid);
		fputs("    } else {\n", f);
		suite_dispatch(f, set, selector, mid, end);
		fputs("    }\n", f);
		return;
	}
	fprintf(f, "    match %s {\n", selector);
	for (uint32_t i = first; i < end; i++) {
		const struct node *x = set->t[i].fn;
		if (!set->t[i].script) {
			fprintf(f, "        %u => %s(),\n", i, x->name);
			continue;
		}
		fprintf(f, "        %u => {\n            var bus__ = gyr_test__.mock_i2c(", i);
		put_span_to(f, set->t[i].script->sp);
		fprintf(f, ")\n            %s(&mut bus__)\n            gyr_test__.finish(&bus__)\n"
			"        },\n", x->name);
	}
	fputs("        _ => {},\n    }\n", f);
}

static void suite_harness(struct program *p, const struct test_set *set, const char *name)
{
	p->test_image = set->n > 256 ? 4 : 1;
	char *text = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&text, &len);
	if (!f) {
		error_plain("cannot generate %s", name);
		return;
	}
	fputs("// Generated harness\nuse std.test as gyr_test__\n\nfn main() {\n", f);
	const char *selector = "gyr_test__.begin()";
	if (set->n > 256) {
		/* The local must not shadow a function called by the harness. */
		char buf[48];
		unsigned suffix = 0;
		do {
			snprintf(buf, sizeof buf, "selected__%u", suffix++);
			selector = intern_cstr(&p->names, buf);
		} while (symtab_get(&p->mods[0]->items, selector));
		fprintf(f, "    let %s = gyr_test__.begin_wide()\n", selector);
	}
	suite_dispatch(f, set, selector, 0, set->n);
	fputs("    gyr_test__.pass()\n}\n", f);
	fclose(f);
	program_add_root_text(p, name, text, len);
	free(text);
}

/* front_end's hook: finds the #[test] functions of the root module and
 * adds the harness, a fn main that runs the one the simulator selects
 * (docs/tools.md §2.2). */
static void test_hook(struct program *p, void *ctx)
{
	struct test_set *ts = ctx;
	suite_init(p, ts);
	p->test_image = 1;   /* even a filtered-out suite is checked as a test */
	const struct module *m = p->mods[0];
	for (uint32_t fi = 0; fi < m->nfiles; fi++) {
		const struct node *root = m->files[fi].root;
		for (uint32_t k = 0; root && k < root->n; k++) {
			const struct node *x = root->list[k], *attr = test_attr(x), *script;
			if (!attr)
				continue;
			if (x->kind != N_FN) {
				error_at(attr->sp, "#[test] marks a fn");
				continue;
			}
			if (test_signature(x, attr, &script) != 0)
				continue;
			if (ts->filter && strcmp(ts->filter, x->name))
				continue;
			ts->t[ts->n].selector = ts->n;
			ts->t[ts->n].fn = x;
			ts->t[ts->n++].script = script;
		}
	}
	if (ts->n)
		suite_harness(p, ts, TEST_HARNESS);
}

/* One run of the image for test k (docs/tools.md §2.3). */
struct test_run {
	enum sim_stop stop;
	int reset;                   /* a watchdog reset: the test trapped */
	uint8_t verdict;
	uint16_t word;               /* the reserved word after a trap */
	uint64_t cycles;
	/* Thumb with guards (docs/security.md §6): the word below the trap
	 * word, and the region table that names a guard trap */
	uint32_t beside;
	const struct guard_table *guard;
};

static void test_run(const struct avr_image *img, const struct sim_device *dev,
		     const uint16_t *w, uint32_t nw, uint32_t k, uint64_t limit, struct test_run *r)
{
	arena a = {0};
	struct sim *s = sim_new(&a, dev);
	sim_load_words(s, 0, w, nw);
	sim_set_stack_top(s, img->stack_top);
	uint8_t *data = sim_data(s);
	for (uint32_t i = 0; i < img->test_verdict - img->test_case; i++)
		data[img->test_case + i] = (uint8_t)(k >> (8 * i));
	enum sim_stop st = SIM_RUNNING;
	while (st == SIM_RUNNING && !sim_resets(s)) {
		if (sim_time(s) >= limit) {
			st = SIM_STOP_UNTIL;
			break;
		}
		st = sim_step(s);
	}
	uint32_t top = img->sram_end - 1;
	/* AVR traps have no Thumb guard table or companion word. */
	*r = (struct test_run){
		.stop = st,
		.reset = sim_resets(s) != 0,
		.verdict = data[img->test_verdict],
		.word = (uint16_t)(data[top - 1] | data[top] << 8),
		.cycles = sim_cycles(s),
	};
	arena_free(&a);
}

/* The image's trap calls, by the key the trap word holds: the call's
 * word (AVR) or halfword (Thumb) address from the image's start, modulo
 * 4096 (docs/avr.md §7, docs/thumb.md §7). */
struct test_site {
	uint32_t key;
	uint8_t reason;
	span sp;
};

struct test_sites {
	struct test_site *s;
	uint32_t n;
};

/* The trap site of the trap word w, or NULL. */
static const struct test_site *trap_site(const struct test_sites *ts, uint16_t w)
{
	for (uint32_t i = 0; i < ts->n; i++)
		if (ts->s[i].key == (w & 0xFFFu))
			return &ts->s[i];
	return NULL;
}

/* One run of a Thumb image for test k (docs/tools.md §2.3, §2.6): until
 * the break, the reset a trap makes, or the limit. */
static void test_run_cm(const struct thumb_image *img, const struct cm_machine *m, uint32_t k,
			uint64_t limit, struct test_run *r)
{
	arena a = {0};
	struct cms *s = cms_new(&a, m);
	memset(r, 0, sizeof *r);
	r->stop = SIM_STOP_ERROR;
	if (s && cms_load_image(s, img) == 0 && cms_reset(s) == 0) {
		for (uint32_t i = 0; i < 4; i++)
			cms_poke(s, img->test_case + i, (uint8_t)(k >> (8 * i)));
		enum cms_stop st = CMS_RUNNING;
		while (st == CMS_RUNNING && !cms_resets(s)) {
			if (cms_time(s) >= limit) {
				st = CMS_STOP_UNTIL;
				break;
			}
			st = cms_step(s);
		}
		r->stop = st == CMS_STOP_BREAK ? SIM_STOP_BREAK : st == CMS_STOP_UNTIL ? SIM_STOP_UNTIL
			: st == CMS_RUNNING ? SIM_RUNNING : SIM_STOP_ERROR;
		r->reset = cms_resets(s) != 0;
		r->verdict = cms_peek(s, img->test_verdict);
		r->word = (uint16_t)(cms_peek(s, img->trap_word) | cms_peek(s, img->trap_word + 1) << 8);
		r->cycles = cms_cycles(s, 0);
		r->guard = img->guard;
		for (int b = 3; b >= 0 && img->guard; b--)
			r->beside = r->beside << 8 | cms_peek(s, img->trap_word - 4 + (uint32_t)b);
	}
	arena_free(&a);
}

static void site_text(char *buf, size_t n, span sp)
{
	uint32_t line, col;
	diag_line_col(sp.file, sp.start, &line, &col);
	snprintf(buf, n, "%s:%u:%u", diag_file(sp.file)->name, line, col);
}

/* The verdict of one run, on stdout and, for a failure, as an error at the
 * most precise place (docs/tools.md §2.4). Returns 1 when it passed. */
static int test_verdict(const struct test_sites *sites, const struct node *fn,
			const struct test_run *r, uint64_t limit, uint64_t hz, int width)
{
	char why[300], at[256];
	span sp = fn->nsp;
	if (r->stop == SIM_STOP_BREAK && r->verdict == 2 && !r->reset) {
		if (width >= 0)
			printf("ok        %-*s  %" PRIu64 " cycles\n", width, fn->name, r->cycles);
		return 1;
	}
	if (r->verdict >= 0x80) {
		snprintf(why, sizeof why, "MockI2c: transaction %u is not the script's next step",
			 (r->verdict & 0x7F) + 1);
	} else if (r->verdict >= 0x40) {
		snprintf(why, sizeof why, "MockI2c: the test returned after %u transaction%s, with "
			 "steps of the script left", r->verdict & 0x3F, (r->verdict & 0x3F) == 1 ? "" : "s");
	} else if (r->reset) {
		const struct test_site *ts = trap_site(sites, r->word);
		int code = (r->word >> 12) & 7;
		char g[200];
		if (r->guard && guard_trap_of(r->guard, r->word, r->beside, g, sizeof g)) {
			snprintf(why, sizeof why, "guard trap: %s", g);   /* docs/security.md §6 */
		} else if (ts) {
			sp = ts->sp;
			site_text(at, sizeof at, sp);
			if (ts->reason == IRT_ASSERT)
				snprintf(why, sizeof why, "assertion failed at %s", at);
			else
				snprintf(why, sizeof why, "trap %s at %s", ir_trap_name(ts->reason), at);
		} else {
			snprintf(why, sizeof why, "trap %s at 0x%04x", code ? ir_trap_name(code - 1) : "?",
				 (unsigned)(r->word & 0xFFF) * 2);
		}
	} else if (r->stop == SIM_STOP_UNTIL) {
		snprintf(why, sizeof why, "no verdict in %" PRIu64 " cycles (%" PRIu64 " ms): a hang, or "
			 "give it more with --until", limit, limit * 1000 / hz);
	} else if (r->stop == SIM_STOP_ERROR) {
		snprintf(why, sizeof why, "the simulator stopped with an error");
	} else {
		snprintf(why, sizeof why, "it stopped without a verdict (verdict byte 0x%02x)", r->verdict);
	}
	if (width >= 0)
		printf("FAIL      %-*s  %s\n", width, fn->name, why);
	if (r->reset && !(r->verdict & 0xC0)) {
		char *cut = strstr(why, " at ");
		*cut = '\0';   /* the diagnostic says where */
		error_at(sp, "%s in test %s", why, fn->name);
	} else {
		error_at(sp, "test %s: %s", fn->name, why);
	}
	return 0;
}

/* ---- gyr test on a host (docs/tools.md §2.8) ---- */

#define TEST_HOST_LIMIT_MS 10000u   /* a test's wall-clock limit without --until */
#define TEST_HOST_LINE_MAX 512u     /* bytes of an output line kept: its "gyr: " lines are read */

/* One run of a host test image for test k: argv[1] is k, the exit status
 * the verdict; a trap prints its test line (src/a64_rt.c). */
struct host_test_run {
	int started;
	int status;                  /* exit status, or -1 */
	int wasm_status;             /* full exit byte for WASI runners */
	int signal;                  /* the signal that ended it natively, or 0 */
	int timed_out;
	int trapped;                 /* the image printed "gyr: test trap" */
	unsigned verdict;            /* the verdict byte: the status, or the trap line's */
	uint64_t off;                /* the trap's bl, from .text */
	char why[160];               /* "gyr: trap: WHY" */
	int benched;                 /* a bench image wrote "gyr: bench" (docs/tools.md §2.9) */
	uint64_t ticks, hz;          /* its ticks and the counter's frequency */
	uint32_t nstacks;            /* a test image's stacks line (docs/host.md §13.1): */
	uint64_t stacks[DS_MAX_STACKS];   /* each stack's resident bytes */
};

static void host_test_line(struct host_test_run *r, const char *line, size_t n, int wasm)
{
	static const char trap[] = "gyr: trap: ", test[] = "gyr: test trap ", bench[] = "gyr: bench ";
	static const char stacks[] = "gyr: stacks";
	if (wasm && n && line[0] == WASM_RECORD[0]) {
		int status = wasm_status(line, n);
		if (status)
			r->wasm_status = status;
		line++;
		n--;
	}
	if (n >= sizeof stacks - 1 && !memcmp(line, stacks, sizeof stacks - 1)) {
		char buf[TEST_HOST_LINE_MAX + 1];
		snprintf(buf, sizeof buf, "%.*s", (int)(n - (sizeof stacks - 1)), line + sizeof stacks - 1);
		char *q = buf, *end;
		r->nstacks = 0;
		for (unsigned long long v; r->nstacks < DS_MAX_STACKS; q = end) {
			v = strtoull(q, &end, 16);
			if (end == q)
				break;
			r->stacks[r->nstacks++] = v;
		}
	} else if (n >= sizeof bench - 1 && !memcmp(line, bench, sizeof bench - 1)) {
		char buf[64];
		snprintf(buf, sizeof buf, "%.*s", (int)(n - (sizeof bench - 1)), line + sizeof bench - 1);
		unsigned long long t, f;
		if (sscanf(buf, "%16llx %16llx", &t, &f) == 2) {
			r->benched = 1;
			r->ticks = t;
			r->hz = f;
		}
	} else if (n >= sizeof test - 1 && !memcmp(line, test, sizeof test - 1)) {
		char buf[64];
		snprintf(buf, sizeof buf, "%.*s", (int)(n - (sizeof test - 1)), line + sizeof test - 1);
		unsigned v;
		unsigned long long off;
		if (sscanf(buf, "%2x %16llx", &v, &off) == 2) {
			r->trapped = 1;
			r->verdict = v;
			r->off = off;
		}
	} else if (n >= sizeof trap - 1 && !memcmp(line, trap, sizeof trap - 1) && !r->why[0]) {
		snprintf(r->why, sizeof r->why, "%.*s", (int)(n - (sizeof trap - 1)), line + sizeof trap - 1);
	}
}

static void host_test_run(const struct opts *o, const char *path, const char *dir, const char *name,
			  const char *container, uint32_t k, uint64_t limit_ms, int wasm, struct host_test_run *r)
{
	memset(r, 0, sizeof *r);
	r->status = -1;
	char karg[16], cmd[RUN_CMD_MAX];
	snprintf(karg, sizeof karg, "%u", k);
	/* Only generated harnesses consume a selector. A whole-program
	 * benchmark must see the same arguments as a normal invocation. */
	char *selector = k == UINT32_MAX ? NULL : karg;
	const char *args[1] = {selector};
	if (container && container_cmd(o, cmd, sizeof cmd, container, dir, name, args, selector ? 1 : 0) != 0) {
		error_plain("test: the container command with its arguments is over RUN_CMD_MAX = %d bytes",
			    RUN_CMD_MAX);
		return;
	}
	int fd[2];
	if (pipe(fd) != 0)
		return;
	fflush(stdout);
	fflush(stderr);
#ifdef _WIN32
	char *sh_argv[] = {GYR_SH, "-c", cmd, NULL};
	char *img_argv[] = {(char *)path, selector, NULL};
	pid_t pid = gyr_spawn((const char *const *)(container ? sh_argv : img_argv), 0, -1, fd[1], fd[1]);
	if (pid < 0) {
		close(fd[0]);
		close(fd[1]);
		return;
	}
#else
	pid_t pid = fork();
	if (pid < 0) {
		close(fd[0]);
		close(fd[1]);
		return;
	}
	if (pid == 0) {
		setpgid(0, 0);   /* a hang is killed with whatever it started */
		dup2(fd[1], 1);
		dup2(fd[1], 2);
		close(fd[0]);
		close(fd[1]);
		if (container) {
			char *argv[] = {GYR_SH, "-c", cmd, NULL};
			execv(argv[0], argv);
		} else {
			char *argv[] = {(char *)path, selector, NULL};
			execv(argv[0], argv);
		}
		_exit(127);
	}
#endif
	close(fd[1]);
	r->started = 1;
	char line[TEST_HOST_LINE_MAX];   /* the line being read: its first bytes */
	size_t n = 0;
	uint64_t deadline = now_ms() + limit_ms;
	while (!watch_signal) {
		uint64_t t = now_ms();
		if (t >= deadline) {
			r->timed_out = 1;
			break;
		}
		struct pollfd pf = {fd[0], POLLIN, 0};
		int pr = poll(&pf, 1, (int)(deadline - t > 1000 ? 1000 : deadline - t));
		if (pr < 0)
			continue;
		if (pr == 0)
			continue;
		char buf[4096];
		ssize_t got = read(fd[0], buf, sizeof buf);
		if (got <= 0)
			break;
		for (ssize_t i = 0; i < got; i++) {   /* line by line, however much it prints */
			/* A guest can leave an unterminated line on either stream
			 * immediately before the runtime reports a timing or trap. */
			if (wasm && buf[i] == WASM_RECORD[0])
				n = 0;
			if (buf[i] == '\n') {
				host_test_line(r, line, n, wasm);
				n = 0;
			} else if (n < sizeof line) {
				line[n++] = buf[i];
			}
		}
	}
	if (n)
		host_test_line(r, line, n, wasm);   /* a last line with no end */
	int st = 0;
	close(fd[0]);
	for (;;) {   /* its output closed: it may still run on */
		if (watch_signal || r->timed_out) {
			stop_group(pid);
			return;
		}
		pid_t w = waitpid(pid, &st, WNOHANG);
		if (w == pid || (w < 0 && errno != EINTR))
			break;
		if (now_ms() >= deadline)
			r->timed_out = 1;
		else
			poll(NULL, 0, 10);
	}
	if (WIFEXITED(st))
		r->status = WEXITSTATUS(st);
	else if (WIFSIGNALED(st))
		r->signal = WTERMSIG(st);
	if (r->status == WASM_STATUS_FALLBACK && r->wasm_status)
		r->status = r->wasm_status;
	if (!r->trapped && r->status >= 0)
		r->verdict = (unsigned)r->status;
}

/* Why a host run failed, as test_verdict says it for the simulator's
 * (docs/tools.md §2.4, §2.8), into why; *sp is its trap's place when it
 * has one (returns 1), else left. bench: a bench's run (§2.9), which
 * fails for want of its bench line rather than of a verdict. */
static int host_run_why(const struct a64_image *img, const struct host_test_run *r, uint64_t limit_ms,
			int bench, char *why, size_t n, span *sp)
{
	char at[256];
	int site = 0;
	if (r->trapped && r->verdict >= 0x80) {
		snprintf(why, n, "MockI2c: transaction %u is not the script's next step",
			 (r->verdict & 0x7F) + 1);
	} else if (r->trapped && r->verdict >= 0x40) {
		snprintf(why, n, "MockI2c: the test returned after %u transaction%s, with "
			 "steps of the script left", r->verdict & 0x3F, (r->verdict & 0x3F) == 1 ? "" : "s");
	} else if (r->trapped) {
		const struct host_trap_rec *t = host_trap_at(img, r->off);
		if (t && diag_file(t->sp.file)) {
			*sp = t->sp;
			site = 1;
			site_text(at, sizeof at, *sp);
			if (t->reason == IRT_ASSERT)
				snprintf(why, n, "assertion failed at %s", at);
			else
				snprintf(why, n, "trap %s at %s", ir_trap_name(t->reason), at);
		} else {
			snprintf(why, n, "trap %s", r->why[0] ? r->why : "?");
		}
	} else if (r->why[0]) {   /* a root check's, or a guard page's */
		static const char tag[] = " at text+0x";
		const char *a = strstr(r->why, tag);
		char *end = NULL;
		unsigned long long off = a ? strtoull(a + sizeof tag - 1, &end, 16) : 0;
		if (a && end != a + sizeof tag - 1 && strspn(end, "\r") == strlen(end) &&
		    host_site_at(img, off, sp, NULL)) {
			site = 1;
			site_text(at, sizeof at, *sp);
			snprintf(why, n, "trap %.*s at %s", (int)(a - r->why), r->why, at);
		} else {
			snprintf(why, n, "trap %s", r->why);
		}
	} else if (r->timed_out) {
		snprintf(why, n, "no %s in %" PRIu64 " ms: a hang, or give it more with --until",
			 bench ? "bench line" : "verdict", limit_ms);
	} else if (!r->started) {
		snprintf(why, n, "its image could not be started");
	} else if (r->signal) {
		snprintf(why, n, "it ended with signal %d (%s)", r->signal, strsignal(r->signal));
	} else {
		snprintf(why, n, "it stopped without a %s (exit status %d)", bench ? "bench line" : "verdict",
			 r->status);
	}
	return site;
}

/* A failed host run's FAIL row and its error, at the trap's place when it
 * has one, else at fn (what: "test" or "bench"). */
static void host_run_fail(const char *what, const struct node *fn, const char *why, span sp,
			  int site, int width)
{
	char text[400];
	snprintf(text, sizeof text, "%s", why);
	if (width >= 0)
		printf("FAIL      %-*s  %s\n", width, fn->name, text);
	if (site) {
		char *cut = strstr(text, " at ");
		*cut = '\0';
		error_at(sp, "%s in %s %s", text, what, fn->name);
	} else {
		error_at(sp, "%s %s: %s", what, fn->name, text);
	}
}

/* The verdict of one host run (docs/tools.md §2.4, §2.8). Returns 1 when
 * it passed. */
static int host_test_verdict(const struct a64_image *img, const struct node *fn,
			     const struct host_test_run *r, uint64_t limit_ms, int width)
{
	char why[400];
	span sp = fn->nsp;
	if (r->status == 2 && !r->trapped && !r->timed_out) {
		if (width >= 0)
			printf("ok        %s\n", fn->name);
		return 1;
	}
	int site = host_run_why(img, r, limit_ms, 0, why, sizeof why, &sp);
	host_run_fail("test", fn, why, sp, site, width);
	return 0;
}

/* ---- the high-water marks of gyr test on a host (docs/host.md §13.1) ---- */

#define STACKS_LAST_MAX 1024u    /* lines of .gyr/stacks/last.txt */

struct stacks_row {
	char root[1024], host[64];
	uint32_t k;
	uint64_t reserved, resident;
};

/* A root as gyr test names it, a leading ./ aside. */
static const char *stacks_root(const char *root)
{
	while (root[0] == '.' && root[1] == '/')
		root += 2;
	return root;
}

/* .gyr/stacks/last.txt's lines: ROOT HOST K RESERVED RESIDENT. */
static uint32_t stacks_last_load(const char *projdir, struct stacks_row *rows)
{
	char path[1100], line[1400];
	snprintf(path, sizeof path, "%s.gyr/stacks/last.txt", projdir);
	FILE *f = fopen(path, "r");
	uint32_t n = 0;
	while (f && n < STACKS_LAST_MAX && fgets(line, sizeof line, f)) {
		char *t[4] = {strchr(line, '\t'), NULL, NULL, NULL};
		for (int i = 1; i < 4 && t[i - 1]; i++)
			t[i] = strchr(t[i - 1] + 1, '\t');
		if (!t[3])
			continue;
		for (int i = 0; i < 4; i++)
			*t[i] = '\0';
		if (snprintf(rows[n].root, sizeof rows[n].root, "%s", line) >= (int)sizeof rows[n].root)
			continue;   /* a root longer than the row's: the line does not parse */
		snprintf(rows[n].host, sizeof rows[n].host, "%s", t[0] + 1);
		rows[n].k = (uint32_t)strtoul(t[1] + 1, NULL, 10);
		rows[n].reserved = strtoull(t[2] + 1, NULL, 10);
		rows[n].resident = strtoull(t[3] + 1, NULL, 10);
		n++;
	}
	if (f)
		fclose(f);
	return n;
}

/* The lines of root on host replaced by this run's high-water marks, the
 * file written again. */
static void stacks_last_save(const char *projdir, const char *root, const char *host,
			     const struct ds_info *ds, const uint64_t *resident, uint32_t ns)
{
	struct stacks_row *rows = calloc(STACKS_LAST_MAX, sizeof *rows);
	if (!rows)
		abort();
	uint32_t n = stacks_last_load(projdir, rows), keep = 0;
	root = stacks_root(root);
	for (uint32_t i = 0; i < n; i++)
		if (strcmp(rows[i].root, root) || strcmp(rows[i].host, host))
			rows[keep++] = rows[i];
	n = keep;
	for (uint32_t k = 0; k < ns && k < ds->ns && n < STACKS_LAST_MAX; k++, n++) {
		snprintf(rows[n].root, sizeof rows[n].root, "%s", root);
		snprintf(rows[n].host, sizeof rows[n].host, "%s", host);
		rows[n].k = k;
		rows[n].reserved = ds->s[k].share;
		rows[n].resident = resident[k];
	}
	char dir[1100], path[1200];
	snprintf(dir, sizeof dir, "%s.gyr", projdir);
	mkdir(dir, 0777);
	snprintf(dir, sizeof dir, "%s.gyr/stacks", projdir);
	mkdir(dir, 0777);
	snprintf(path, sizeof path, "%s/last.txt", dir);
	FILE *f = fopen(path, "w");
	if (!f) {
		error_plain("test: cannot write the stacks' high-water marks to '%s'", path);
	} else {
		for (uint32_t i = 0; i < n; i++)
			fprintf(f, "%s\t%s\t%u\t%" PRIu64 "\t%" PRIu64 "\n", rows[i].root, rows[i].host,
				rows[i].k, rows[i].reserved, rows[i].resident);
		fclose(f);
	}
	free(rows);
}

/* gyr size --stacks on a host: the measured lines of file's root. */
static void stacks_measured_print(const char *projdir, const char *file, const char *host)
{
	struct stacks_row *rows = calloc(STACKS_LAST_MAX, sizeof *rows);
	if (!rows)
		abort();
	uint32_t n = stacks_last_load(projdir, rows), shown = 0;
	const char *root = stacks_root(file);
	for (uint32_t i = 0; i < n; i++)
		if (!strcmp(rows[i].root, root) && !strcmp(rows[i].host, host)) {
			printf("measured stack %u  %" PRIu64 " of its %" PRIu64 " bytes resident at most, the "
			       "last gyr test --host %s of %s (.gyr/stacks/last.txt)\n", rows[i].k,
			       rows[i].resident, rows[i].reserved, host, root);
			shown++;
		}
	if (!shown)
		printf("measured no gyr test --host %s run of %s is recorded (.gyr/stacks/last.txt)\n",
		       host, root);
	free(rows);
}

/* Whether the root module is a root of tests: #[test] functions and no
 * fn main (docs/tools.md §2.2). */
static int tests_root(const struct program *p)
{
	const struct module *m = p->nmods ? p->mods[0] : NULL;
	int tests = 0;
	for (uint32_t fi = 0; m && fi < m->nfiles; fi++) {
		const struct node *root = m->files[fi].root;
		for (uint32_t k = 0; root && k < root->n; k++) {
			const struct node *x = root->list[k];
			if (x->kind == N_FN && x->name && !strcmp(x->name, "main"))
				return 0;
			tests |= test_attr(x) != NULL;
		}
	}
	return tests;
}

/* gyr size --stacks (docs/stacks.md §6). On an AArch64 host (docs/host.md
 * §13.1) a root of tests is sized as gyr test builds it, with its
 * harness, and the high-water marks of its last gyr test run follow. */
static void size_stacks(const struct opts *o, struct program *p)
{
	const struct host_manifest *hm = p->host_mf;
	if (hm && tests_root(p)) {
		struct test_set ts = {0};
		struct opts d = *o;
		d.load_hook = test_hook;
		d.hook_ctx = &ts;
		int rc;
		types_reset();
		program_free(p);
		int fe = front_end(&d, p, &rc, 0);
		if (!fe)
			return;
	}
	stacks_print(p, stdout);
	if (p->host_mf && p->stacks && p->stacks->reserved)
		stacks_measured_print(p->toml && p->proj ? p->proj : "", o->inputs[0], p->host_mf->name);
}

/* The tests of a host program (docs/tools.md §2.8): one image, written
 * into a fresh directory, each test a process of its own: natively when
 * the host is this machine, else through its container. 0, or -1 when
 * nothing could run. */
static int test_host(const struct opts *o, struct program *p, const struct test_set *ts,
		     const char *label, uint32_t *passed, uint32_t *failed, struct measurement *m, int run)
{
	const struct host_manifest *hm = p->host_mf;
	const char *container = host_is_native(hm) ? NULL : host_container(p);
	uint64_t limit = TEST_HOST_LIMIT_MS;
	if (o->until && host_until_ms(o->until, &limit) != 0) {
		error_plain("test: --until '%s' is not a time; on a host it is each test's wall-clock "
			    "limit (a number and ns, us, ms, s or min)", o->until);
		return -1;
	}
	if (!m && !host_is_native(hm) && !container) {
		no_host_runner("test", hm);
		return -1;
	}
	struct host_build hb;
	int res = -1;
	if (host_backend_flags(o, p, &hb, HOST_OPT_TEST | (m ? HOST_OPT_MEASURE : 0), "test") == 0) {
		if (m) {
			m->compiled = 1;
			m->image = (int64_t)hb.size;
			m->ram = (int64_t)(hb.a64->data_size + hb.a64->bss_size);
			if (hb.a64->stack_bound && hb.a64->stack_bound != STACK_INF)
				m->stack = (int64_t)hb.a64->stack_bound;
			if (!run || (!host_is_native(hm) && !container)) {
				if (run)
					snprintf(m->reason, sizeof m->reason, "no runner for %s", hm->name);
				host_build_free(&hb);
				return 0;
			}
		}
		const char *tmp = getenv("TMPDIR");
		char dir[4096], path[4200];
		snprintf(dir, sizeof dir, "%s/gyr-test.XXXXXX", tmp && *tmp ? tmp : "/tmp");
		if (!mkdtemp(dir)) {
			error_plain("test: cannot make a temporary directory '%s'", dir);
		} else {
			snprintf(path, sizeof path, "%s/test", dir);
			if (host_write(&hb, hm, path) == 0) {
				if (!m)
					printf("test      %s (%s, %u test%s, %zu bytes of image)\n", label, hm->name,
				       ts->n, ts->n == 1 ? "" : "s", hb.size);
				int width = 0;
				for (uint32_t k = 0; k < ts->n; k++)
					if ((int)strlen(ts->t[k].fn->name) > width)
						width = (int)strlen(ts->t[k].fn->name);
				uint64_t hw[DS_MAX_STACKS] = {0};
				uint32_t nhw = 0;
				for (uint32_t k = 0; k < ts->n && !watch_signal; k++) {
					struct host_test_run r;
					host_test_run(o, path, dir, "test", container, ts->t[k].selector, limit,
						      hm->arch == HOST_ARCH_WASM32, &r);
					if (watch_signal)
						break;
					for (uint32_t s = 0; s < r.nstacks; s++)   /* docs/host.md §13.1 */
						if (r.stacks[s] > hw[s])
							hw[s] = r.stacks[s];
					if (r.nstacks > nhw)
						nhw = r.nstacks;
					if (host_test_verdict(hb.a64, ts->t[k].fn, &r, limit, m ? -1 : width))
						(*passed)++;
					else
						(*failed)++;
				}
				if (m && nhw) {
					m->nresident = nhw;
					m->resident = arena_alloc(m->a, nhw * sizeof *hw);
					memcpy(m->resident, hw, nhw * sizeof *hw);
				} else if (nhw && p->stacks)
					stacks_last_save(p->toml && p->proj ? p->proj : "", label, hm->name,
							 p->stacks, hw, nhw);
				res = 0;
				remove(path);
			}
			rmdir(dir);
		}
	}
	host_build_free(&hb);
	return res;
}

static int cmp_str(const void *a, const void *b)
{
	return strcmp(*(const char *const *)a, *(const char *const *)b);
}

struct path_list {
	const char **paths;
	size_t n, cap;
};

static void path_add(arena *a, struct path_list *list, const char *path)
{
	if (list->n == list->cap) {
		if (list->cap > SIZE_MAX / 2 / sizeof *list->paths)
			abort();
		list->cap = list->cap ? list->cap * 2 : 16;
		const char **paths = arena_alloc(a, list->cap * sizeof *paths);
		if (list->n)
			memcpy(paths, list->paths, list->n * sizeof *paths);
		list->paths = paths;
	}
	list->paths[list->n++] = path;
}

/* Explicit depth-first traversal. A frame owns its sorted child paths
 * until all descendants have been visited. No open DIR crosses a descent. */
struct suite_walk {
	struct suite_walk *parent;
	arena a;
	struct path_list children;
	size_t next;
	struct stat st;
};

static int scan_suite(struct suite_walk *w, const char *dir, const char *sub,
		      arena *a, struct path_list *roots)
{
	diag_input(dir);
	if (stat(dir, &w->st))
		return -1;
#ifndef _WIN32
	/* Follow directory links, except those back to an ancestor. */
	for (struct suite_walk *p = w->parent; p; p = p->parent)
		if (p->st.st_dev == w->st.st_dev && p->st.st_ino == w->st.st_ino)
			return 0;
#endif
	DIR *d = opendir(dir);
	if (!d)
		return -1;
	const char *base = strrchr(dir, '/');
	int suite = !strcmp(base ? base + 1 : dir, sub);
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.')
			continue;
		if (suite && ends_with(e->d_name, ".gyr")) {
			path_add(a, roots, arena_strndup(a, dir, strlen(dir)));
			suite = 0;
		}
#ifdef _WIN32
		/* The UCRT has no inode numbers. Skip directory reparse points. */
		if (e->d_type == DT_LNK)
			continue;
#endif
		const char *path = lib_join(&w->a, dir, e->d_name);
		struct stat st;
		if (!stat(path, &st) && S_ISDIR(st.st_mode))
			path_add(&w->a, &w->children, path);
	}
	closedir(d);
	if (w->children.n)
		qsort(w->children.paths, w->children.n, sizeof *w->children.paths, cmp_str);
	return 0;
}

static int test_dirs(const char *dir, arena *a, struct path_list *roots, const char *sub)
{
	struct suite_walk top = {0}, *w = &top;
	int rc = 0;
	while (w) {
		w->a.chunk_size = 4096;
		if (scan_suite(w, dir, sub, a, roots)) {
			error_plain("cannot read directory '%s'", dir);
			rc = -1;
		}
		while (w && (rc || w->next == w->children.n)) {
			arena_free(&w->a);
			w = w->parent;
		}
		if (w) {
			dir = w->children.paths[w->next++];
			struct suite_walk *child = arena_alloc(&w->a, sizeof *child);
			child->parent = w;
			w = child;
		}
	}
	return rc;
}

/* All files of a suite belong to one module, including helpers shared
 * between files. Never silently truncate it to the CLI argument limit. */
static int test_files(arena *a, const char *dir, const char ***out)
{
	struct path_list files = {0};
	DIR *d = opendir(dir);
	if (!d) {
		error_plain("cannot read directory '%s'", dir);
		return 0;
	}
	struct dirent *e;
	while ((e = readdir(d)) != NULL)
		if (e->d_name[0] != '.' && ends_with(e->d_name, ".gyr"))
			path_add(a, &files, lib_join(a, dir, e->d_name));
	closedir(d);
	if (files.n > INT_MAX) {
		error_plain("more than INT_MAX = %d files in %s", INT_MAX, dir);
		return 0;
	}
	if (files.n)
		qsort(files.paths, files.n, sizeof *files.paths, cmp_str);
	*out = files.paths;
	return (int)files.n;
}

/* Builds the tests of one root (a test directory, or the files given) into
 * one image and runs each in the simulator. Adds to *passed and *failed;
 * returns -1 when nothing could run. */
static void measure_device(struct measurement *m, uint32_t flash, const struct stack_info *stack)
{
	m->compiled = 1;
	m->flash = m->image = flash;
	if (stack) {
		m->ram = stack->img->statics;
		if (stack->bound != STACK_INF)
			m->stack = (int64_t)stack->bound;
	}
}

/* A suite builds a single harness. Resolve it as usual to catch added,
 * removed and shadowed modules and reevaluate compile-time reads. The
 * source map also holds every earlier suite, hence first_file. Keep one
 * result per suite and target, replacing it even on a failed run. */
struct test_stamp {
	uint8_t key[SHA256_LEN];
	struct cache_buf record;
};

static int test_unchanged(const struct opts *o, struct program *p, const char *label,
			  uint32_t first_file, struct test_stamp *stamp, struct test_set *ts)
{
	char cwd[CACHE_PATH_MAX];
	if (!o->affected || o->test_filter || !p->cache || image_uncached(o, p) ||
	    (p->c && p->c->nshared) || o->nwasi || !getcwd(cwd, sizeof cwd))
		return 0;
	struct cache_buf id = {.a = &p->a};
	cache_put_str(&id, cwd);
	cache_put_str(&id, label);
	cache_put_str(&id, p->host_mf ? p->host_mf->name : p->manifest->name);
	cache_key(p->cache, CACHE_KIND_TEST, id.b, id.n, stamp->key);
	size_t options;
	struct cache_buf w = image_inputs(o, p, "test", first_file, &options);
	cache_put_str(&w, o->until);
	if (p->host_mf && !host_is_native(p->host_mf))
		cache_put_str(&w, host_container(p));
	uint8_t inputs[SHA256_LEN], settings[SHA256_LEN];
	sha256(w.b, w.n, inputs);
	const uint8_t *old = NULL;
	size_t n = 0;
	if (cache_lookup(p->cache, &p->a, CACHE_KIND_TEST, stamp->key, &old, &n) != CACHE_HIT)
		n = 0;
	if (n >= 2 * SHA256_LEN && n % SHA256_LEN == 0 && !memcmp(old, inputs, SHA256_LEN))
		return 1;
	/* Only an exact match may skip compilation. A changed image must
	 * still fit the target and pass all the backend checks. */
	sha256(w.b + options, w.n - options, settings);
	stamp->record.a = &p->a;
	cache_put_bytes(&stamp->record, inputs, sizeof inputs);
	cache_put_bytes(&stamp->record, settings, sizeof settings);
	if (ts->n > 1) {
		const struct node **tests = arena_alloc(&p->a, ts->n * sizeof *tests);
		uint8_t *skip = arena_alloc(&p->a, ts->n);
		for (uint32_t i = 0; i < ts->n; i++)
			tests[i] = ts->t[i].fn;
		size_t prefix = stamp->record.n;
		if (n < prefix || memcmp(old + SHA256_LEN, settings, SHA256_LEN))
			n = 0;
		calls_affected(p, first_file, &stamp->record, n ? old + prefix : NULL,
			       n ? n - prefix : 0, tests, ts->n, skip);
		uint32_t keep = 0;
		for (uint32_t i = 0; i < ts->n; i++)
			if (!skip[i])
				ts->t[keep++] = ts->t[i];
		if (keep < ts->n)
			printf("skip      %s (%u of %u tests): unchanged\n", label, ts->n - keep, ts->n);
		ts->n = keep;
	}
	return 0;
}

static int test_root(const struct opts *o, const char *label, const char *const *files, int nfiles,
		     uint32_t *passed, uint32_t *failed, struct measurement *report, int run)
{
	struct opts d = *o;
	d.fallback_target = "attiny85";
	d.need_part = 1;
	d.sim = 1;
	d.programmer = "stk500v1";   /* an image for the simulator: no bootloader */
	d.project = NULL;
	struct test_set ts = {0};
	ts.filter = o->test_filter;
	d.load_hook = test_hook;
	d.hook_ctx = &ts;
	struct program p;
	int rc, res = -1;
	struct test_stamp stamp = {0};
	uint32_t first_file = diag_file_count(), before = *passed;
	int errors = diag_error_count();
	int fe = front_end_files(&d, &p, &rc, 0, files, nfiles);
	int warnings = diag_warning_count();
	char toml[1100], why[384];
	if (fe && report)
		report->data = p.stacks ? (int64_t)p.stacks->region : 0;
	if (fe && p.toml)
		snprintf(toml, sizeof toml, "%sgyr.toml", p.proj ? p.proj : "");
	if (fe && !ts.n && !diag_error_count()) {
		if (!o->test_filter && !report)
			printf("test      %s: no #[test] functions\n", label);
		res = 0;
	} else if (fe && p.toml && deps_suite_unmet(&p, toml, why, sizeof why)) {
		/* [project] requires what this part has not: the suite is not
		 * run here, and fails nothing (docs/toolchain.md) */
		if (report)
			snprintf(report->reason, sizeof report->reason, "%s", why);
		else
			printf("skip      %s (%s, %u test%s): %s\n", label, p.host_mf ? p.host_mf->name :
		       p.manifest ? p.manifest->name : "?", ts.n, ts.n == 1 ? "" : "s", why);
		res = 0;
	} else if (fe && run && !report && test_unchanged(&d, &p, label, first_file, &stamp, &ts)) {
		printf("skip      %s (%s, %u test%s): unchanged\n", label,
		       p.host_mf ? p.host_mf->name : p.manifest->name, ts.n, ts.n == 1 ? "" : "s");
		res = 0;
	} else if (fe && p.host_mf) {
		res = test_host(o, &p, &ts, label, passed, failed, report, run);
	} else if (fe && thumb_target(p.manifest)) {
		struct ir_program *ir = NULL;
		struct thumb_image *img = backend_thumb(&d, &p, &ir);
		struct cm_machine m;
		if (img && report)
			measure_device(report, thumb_flash_size(img), img->stack);
		if (img && run && cm_machine_from_manifest(p.manifest, &m) == 0) {
			uint64_t limit = m.clock_hz;   /* 1 s of the part's time */
			if (o->until) {
				arena a = {0};
				struct cms *s = cms_new(&a, &m);
				if (!s || cms_parse_time(s, o->until, &limit) != 0)
					error_plain("test: --until '%s' is not a time (a number and ns, us, ms, s or "
						    "cycles)", o->until);
				arena_free(&a);
			}
			struct test_sites sites = {calloc(img->ntraps + 1, sizeof *sites.s), img->ntraps};
			if (!sites.s)
				abort();
			for (uint32_t i = 0; i < img->ntraps; i++)
				sites.s[i] = (struct test_site){((img->traps[i].at - img->base) / 2) & 0xFFF,
								img->traps[i].reason, img->traps[i].sp};
			if (!report)
				printf("test      %s (%s, %u test%s, %u bytes of flash)\n", label, m.name, ts.n,
			       ts.n == 1 ? "" : "s", img->size);
			int width = 0;
			for (uint32_t k = 0; k < ts.n; k++)
				if ((int)strlen(ts.t[k].fn->name) > width)
					width = (int)strlen(ts.t[k].fn->name);
			for (uint32_t k = 0; k < ts.n && !watch_signal; k++) {
				struct test_run r;
				test_run_cm(img, &m, ts.t[k].selector, limit, &r);
				if (test_verdict(&sites, ts.t[k].fn, &r, limit, m.clock_hz, report ? -1 : width))
					(*passed)++;
				else
					(*failed)++;
			}
			free(sites.s);
			res = 0;
		}
		thumb_free(img);
		ir_free(ir);
	} else if (fe) {
		struct ir_program *ir = NULL;
		struct avr_image *img = backend(&d, &p, &ir);
		struct sim_device dev;
		if (img && report)
			measure_device(report, img->flash_size, img->stack);
		if (img && run && device_from_manifest(p.manifest, &dev) == 0) {
			uint64_t limit = dev.clock_hz;   /* 1 s of the part's time */
			if (o->until) {
				arena a = {0};
				struct sim *s = sim_new(&a, &dev);
				if (sim_parse_time(s, o->until, &limit) != 0)
					error_plain("test: --until '%s' is not a time (a number and ns, us, ms, s or "
						    "cycles)", o->until);
				arena_free(&a);
			}
			uint32_t nw = (img->flash_size + 1) / 2;
			uint16_t *w = malloc((nw + 1) * sizeof *w);
			if (!w)
				abort();
			for (uint32_t i = 0; i < nw; i++)
				w[i] = (uint16_t)(img->flash[2 * i] | img->flash[2 * i + 1] << 8);
			if (!report)
				printf("test      %s (%s, %u test%s, %u bytes of flash)\n", label, dev.name, ts.n,
			       ts.n == 1 ? "" : "s", img->flash_size);
			int width = 0;
			for (uint32_t k = 0; k < ts.n; k++)
				if ((int)strlen(ts.t[k].fn->name) > width)
					width = (int)strlen(ts.t[k].fn->name);
			struct test_sites sites = {calloc(img->ntraps + 1, sizeof *sites.s), img->ntraps};
			if (!sites.s)
				abort();
			for (uint32_t i = 0; i < img->ntraps; i++)
				sites.s[i] = (struct test_site){(img->traps[i].at / 2) & 0xFFF, img->traps[i].reason,
								img->traps[i].sp};
			for (uint32_t k = 0; k < ts.n && !watch_signal; k++) {
				struct test_run r;
				test_run(img, &dev, w, nw, ts.t[k].selector, limit, &r);
				if (test_verdict(&sites, ts.t[k].fn, &r, limit, dev.clock_hz, report ? -1 : width))
					(*passed)++;
				else
					(*failed)++;
			}
			free(w);
			free(sites.s);
			res = 0;
		}
		avr_free(img);
		ir_free(ir);
	}
	if (stamp.record.n && !watch_signal) {
		int pass = !rc && !res && diag_error_count() == errors && diag_warning_count() == warnings &&
			   *passed - before == ts.n;
		if (cache_store(p.cache, CACHE_KIND_TEST, stamp.key, stamp.record.b, pass ? stamp.record.n : 0))
			warning_plain("test: cannot record --affected result for %s: %s", label, p.cache->last_error);
		else
			prune_after(p.cache, o->cache);
	}
	types_reset();
	program_free(&p);
	fflush(stdout);
	return rc != 0 ? -2 : res;
}

void driver_measure(arena *a, const struct opts *o, const char *tests, int run, struct measurement *m)
{
	struct opts d = *o;
	d.cmd = CMD_TEST;
	d.no_lock = 1;
	d.lib = d.json = 0;
	*m = (struct measurement){.a = a, .flash = -1, .ram = -1, .stack = -1, .image = -1, .data = -1};
	struct first_error fe = {0};
	diag_set_sink(first_error_sink, &fe);
	arena inputs = {0};
	const char **fl = &tests;
	int n = ends_with(tests, ".gyr") ? lib_exists(tests) : test_files(&inputs, tests, &fl);
	if (n) {
		test_root(&d, tests, fl, n, &m->passed, &m->failed, m, run);
		m->ran = m->passed || m->failed;
	}
	arena_free(&inputs);
	if (fe.n || (!m->compiled && !m->reason[0]))
		snprintf(m->reason, sizeof m->reason, "%s", fe.n ? fe.text : "no test image");
	diag_set_sink(NULL, NULL);
	diag_reset();
}

/* Explicit files form one image, followed by one image per directory.
 * Preserve argument order across trees and sort within each tree. */
static int suite_inputs(const struct opts *o, arena *a, struct path_list *given, struct path_list *roots)
{
	int bench = o->cmd == CMD_BENCH;
	const char *cmd = bench ? "bench" : "test";
	const char *sub = bench ? "benches" : "tests";
	const char *const *paths = o->suite_paths ? o->suite_paths : o->inputs;
	int count = o->suite_paths ? o->nsuite_paths : o->ninputs;
	int rc = 0;
	for (int k = 0; k < (count ? count : 1); k++) {
		const char *in = count ? paths[k] : ".";
		diag_input(in);
		struct stat st;
		if (stat(in, &st) != 0) {
			error_plain("%s: cannot read '%s'", cmd, in);
			rc = -1;
			continue;
		}
		if (!S_ISDIR(st.st_mode)) {
			path_add(a, given, in);
			continue;
		}
		size_t n = strlen(in);
		while (n > 1 && in[n - 1] == '/')
			n--;
		const char *dir = arena_strndup(a, in, n);
		/* An explicit benchmark project with main is a whole program. */
		if (bench && count) {
			const char *main = lib_join(a, dir, "src/main.gyr");
			if (lib_exists(main)) {
				path_add(a, given, main);
				continue;
			}
		}
		size_t before = roots->n;
		if (test_dirs(dir, a, roots, sub) != 0)
			rc = -1;
		else if (roots->n == before)
			error_plain("%s: no %s directory (a %s/ with .gyr files) at or under %s",
				    cmd, cmd, sub, dir);
	}
	return rc;
}

/* gyr test (docs/tools.md §2): every test directory under each directory
 * given (or the files given, as one), one image each, every test of it run
 * in the simulator. */
static int test_once(const struct opts *o)
{
	if (o->on_device) {
		error_plain("test: --on-device runs tests on hardware, which is not in Phase 1; gyr test "
			    "runs them in the simulator");
		diag_summary();
		return EXIT_USAGE;
	}
	arena paths = {0};
	struct path_list roots = {0}, given = {0};
	uint32_t passed = 0, failed = 0;
	int rc = suite_inputs(o, &paths, &given, &roots);
	if (rc != 0) {
		arena_free(&paths);
		diag_summary();
		return EXIT_USAGE;
	}
	if (given.n) {
		char label[1024];
		snprintf(label, sizeof label, "%s%s", given.paths[0], given.n > 1 ? " …" : "");
		if (test_root(o, label, given.paths, (int)given.n, &passed, &failed, NULL, 1) == -2)
			rc = -1;
	}
	for (size_t r = 0; r < roots.n && rc == 0 && !watch_signal; r++) {
		arena inputs = {0};
		const char **fl;
		int n = test_files(&inputs, roots.paths[r], &fl);
		if (!n || test_root(o, roots.paths[r], fl, n, &passed, &failed, NULL, 1) == -2)
			rc = -1;
		arena_free(&inputs);
	}
	arena_free(&paths);
	if (!passed && !failed && o->test_filter && !rc && !diag_error_count())
		error_plain("test: no runnable #[test] named '%s'", o->test_filter);
	if (passed + failed)
		printf("result    %u passed, %u failed\n", passed, failed);
	fflush(stdout);
	diag_summary();
	if (rc != 0)
		return EXIT_USAGE;
	return diag_error_count() || failed ? EXIT_ERRORS : EXIT_OK;
}

/* A test tree may have thousands of inputs shared by many suites.
 * Snapshot each path at first use so a save during a run is not lost.
 * The next run rediscovers the set, even after a failed compile. */
struct test_input {
	const char *path;
	struct timespec time;
	uint64_t size, inode;
	int kind;
	uint8_t entries[SHA256_LEN];
	struct test_input *next;
};

struct test_watch {
	intern_table paths;
	struct test_input *head;
};

/* Directory timestamps alone also change when gyr creates .gyr, updates
 * gyr.lock, or a tool writes logs. Only subdirectories, source names and
 * the project manifest affect discovery. */
static void directory_stamp(const char *dir, uint8_t digest[SHA256_LEN])
{
	arena a = {0};
	struct path_list names = {0};
	DIR *d = opendir(dir);
	struct dirent *e;
	while (d && (e = readdir(d))) {
		if (e->d_name[0] == '.')
			continue;
		const char *path = lib_join(&a, dir, e->d_name);
		struct stat st;
		if (ends_with(path, ".gyr") || !strcmp(e->d_name, "gyr.toml") ||
		    (!stat(path, &st) && S_ISDIR(st.st_mode)))
			path_add(&a, &names, path);
	}
	if (d)
		closedir(d);
	if (names.n)
		qsort(names.paths, names.n, sizeof *names.paths, cmp_str);
	struct sha256 hash;
	sha256_init(&hash);
	for (size_t i = 0; i < names.n; i++)
		sha256_update(&hash, names.paths[i], strlen(names.paths[i]) + 1);
	sha256_final(&hash, digest);
	arena_free(&a);
}

static void input_stamp(struct test_input *in)
{
	struct stat st;
	if (stat(in->path, &st))
		return;
	in->kind = S_ISDIR(st.st_mode) ? 2 : 1;
	in->size = st.st_size;
	in->inode = st.st_ino;
	in->time = stat_mtime(in->path, &st);
}

static void test_watch_add(void *ctx, const char *path)
{
	struct test_watch *w = ctx;
	size_t n = w->paths.count;
	const char *name = intern_cstr(&w->paths, path);
	if (w->paths.count == n)
		return;
	struct test_input *in = arena_alloc(&w->paths.strings, sizeof *in);
	in->path = name;
	input_stamp(in);
	if (in->kind == 2)
		directory_stamp(name, in->entries);
	in->next = w->head;
	w->head = in;
}

static int test_changed(struct test_watch *w)
{
	for (struct test_input *in = w->head; in; in = in->next) {
		struct test_input now = {.path = in->path};
		input_stamp(&now);
		if (in->kind == now.kind && in->inode == now.inode && in->size == now.size &&
		    in->time.tv_sec == now.time.tv_sec && in->time.tv_nsec == now.time.tv_nsec)
			continue;
		if (in->kind == 2 && now.kind == 2 && in->inode == now.inode) {
			directory_stamp(in->path, now.entries);
			if (!memcmp(in->entries, now.entries, SHA256_LEN)) {
				in->time = now.time;
				in->size = now.size;
				continue;
			}
		}
		fprintf(stderr, "gyr: test: %s changed, running affected tests\n", in->path);
		return 1;
	}
	return 0;
}

int cmd_test(const struct opts *o)
{
	if (!o->watch || o->on_device)
		return test_once(o);
	struct opts d = *o;
	d.affected = 1;
	watch_signals();
	while (!watch_signal) {
		struct test_watch w = {0};
		diag_set_input_observer(test_watch_add, &w);
		int status = test_once(&d);
		diag_set_input_observer(NULL, NULL);
		diag_reset();
		if (!watch_signal)
			fprintf(stderr, "gyr: test: exit %d, watching for changes\n", status);
		while (!watch_signal && !test_changed(&w))
			poll(NULL, 0, RUN_WATCH_MS);
		intern_free(&w.paths);
		if (!watch_signal)
			poll(NULL, 0, RUN_WATCH_MS);  /* coalesce a burst of saves */
	}
	return 128 + watch_signal;
}

/* ---- gyr bench (docs/tools.md §2.9) ----------------------------------------- */

#define BENCH_RUNS_MAX 100       /* --runs and [bench] runs */
#define BENCH_RUNS_DEFAULT 5
#define BENCH_TOLERANCE_DEFAULT 5u   /* percent */
#define BENCH_HOST_LIMIT_MS 60000u   /* a run's wall-clock limit without --until */
#define BENCH_FAKE_MAX 1024      /* values of GYR_BENCH_FAKE */
#define BENCH_FAKE_HZ 24000000u  /* the fake counter's frequency */
#define BENCH_LAST_MAX 4096      /* lines of .gyr/bench/last.txt */
#define BENCH_HARNESS "(gyr bench harness)"

static const struct node *bench_attr(const struct node *x)
{
	for (uint32_t i = 0; x->attrs && i < x->attrs->n; i++)
		if (x->attrs->list[i]->name && !strcmp(x->attrs->list[i]->name, "bench"))
			return x->attrs->list[i];
	return NULL;
}

/* A bench's signature (§2.9): fn NAME(), nothing more. 0, or -1 after
 * an error. */
static int bench_signature(const struct node *x, const struct node *attr)
{
	const char *why = x->flags & NF_ASYNC ? "is async: a bench is a plain fn, which calls async "
		"code with .block()" : x->b ? "returns a value: a bench returns nothing" : !x->c ?
		"has no body" : x->n ? "takes parameters: a bench takes none" : x->a ? "is generic" :
		attr->n ? "has an argument on its attribute: #[bench] takes none" : NULL;
	if (!why)
		return 0;
	error_at(x->nsp, "#[bench] fn %s %s (docs/toolchain.md)", x->name, why);
	return -1;
}

/* front_end's hook: the #[bench] functions of the root module, and the
 * harness that runs the one argv[1] selects; with none, a fn main is
 * benched whole (docs/tools.md §2.9). */
static void bench_hook(struct program *p, void *ctx)
{
	struct test_set *bs = ctx;
	const struct node *mainfn = NULL;
	suite_init(p, bs);
	const struct module *m = p->mods[0];
	for (uint32_t fi = 0; fi < m->nfiles; fi++) {
		const struct node *root = m->files[fi].root;
		for (uint32_t k = 0; root && k < root->n; k++) {
			const struct node *x = root->list[k], *attr = bench_attr(x);
			if (x->kind == N_FN && x->name && !strcmp(x->name, "main"))
				mainfn = x;
			if (!attr)
				continue;
			if (x->kind != N_FN) {
				error_at(attr->sp, "#[bench] marks a fn");
				continue;
			}
			if (bench_signature(x, attr) != 0)
				continue;
			bs->t[bs->n++].fn = x;
		}
	}
	if (!bs->n) {
		if (mainfn) {
			bs->t[bs->n++].fn = mainfn;
			bs->whole = 1;
		}
		return;
	}
	if (mainfn) {
		error_at(mainfn->nsp, "a root with #[bench] functions declares no fn main: gyr bench "
			 "adds its own (docs/toolchain.md)");
		return;
	}
	suite_harness(p, bs, BENCH_HARNESS);
}

/* #[bench] on a fn of a program built for a part (docs/tools.md §2.9):
 * an error at the attribute, in every command. */
static int bench_on_part(const struct program *p)
{
	int errors = 0;
	for (uint32_t mi = 0; mi < p->nmods; mi++) {
		const struct module *m = p->mods[mi];
		for (uint32_t fi = 0; fi < m->nfiles; fi++) {
			const struct node *root = m->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *a = bench_attr(root->list[k]);
				if (!a)
					continue;
				error_at(a->sp, "#[bench] needs a host's cycle counter (docs/toolchain.md); on a "
					 "part, gyr timing and gyr sim --profile count cycles");
				errors++;
			}
		}
	}
	return errors;
}

/* The fake counter (GYR_BENCH_FAKE, §2.9): its values, read once. */
static struct {
	int read, n;
	uint32_t next;
	uint64_t v[BENCH_FAKE_MAX];
} bench_fake;

static int bench_fake_on(void)
{
	if (!bench_fake.read) {
		bench_fake.read = 1;
		const char *e = getenv("GYR_BENCH_FAKE");
		while (e && *e && bench_fake.n < BENCH_FAKE_MAX) {
			char *end;
			unsigned long long v = strtoull(e, &end, 10);
			if (end == e)
				break;
			bench_fake.v[bench_fake.n++] = v;
			e = *end == ',' ? end + 1 : end;
		}
	}
	return bench_fake.n > 0;
}

/* One bench's numbers over its runs. */
struct bench_res {
	const struct node *fn;
	int failed;                  /* a run failed: why says so */
	char why[400];
	span sp;
	int site;
	uint32_t nruns;
	uint64_t ticks[BENCH_RUNS_MAX];
	uint64_t hz, median, min, max, ns;
	uint64_t mad, p95, lower_ns;
	const char *gate_error;
	uint32_t spread;             /* permille */
	int noisy;
	int has_last;
	uint64_t last_ns;
};

static int cmp_u64(const void *a, const void *b)
{
	uint64_t x = *(const uint64_t *)a, y = *(const uint64_t *)b;
	return x < y ? -1 : x > y;
}

static uint64_t ticks_ns(uint64_t t, uint64_t hz)
{
	return hz ? t / hz * 1000000000u + t % hz * 1000000000u / hz : 0;
}

static uint64_t bench_median(const uint64_t *sorted, uint32_t n)
{
	uint64_t lo = sorted[(n - 1) / 2], hi = sorted[n / 2];
	return lo + (hi - lo) / 2;
}

static void bench_stats(struct bench_res *b, uint32_t tol)
{
	uint64_t t[BENCH_RUNS_MAX];
	uint32_t n = b->nruns;
	memcpy(t, b->ticks, n * sizeof *t);
	qsort(t, n, sizeof *t, cmp_u64);
	b->min = t[0];
	b->max = t[n - 1];
	b->median = bench_median(t, n);
	b->p95 = t[(95 * n - 1) / 100];
	b->ns = ticks_ns(b->median, b->hz);
	b->spread = b->median ? (uint32_t)((b->max - b->min) * 1000u / b->median) : 0;
	b->noisy = b->spread > tol * 10u;

	/* Distribution-free one-sided lower bound on the population median.
	 * Select the largest rank r with Pr[Binomial(n, 1/2) < r] <= .05.
	 * Below five samples even the minimum misses that coverage. */
	if (n >= 5) {
		double mass = 1;
		for (uint32_t i = 0; i < n; i++)
			mass *= 0.5;
		double tail = mass;
		uint32_t k = 0;
		while (k + 1 < n) {
			mass *= (double)(n - k) / (k + 1);
			if (tail + mass > 0.05)
				break;
			tail += mass;
			k++;
		}
		b->lower_ns = ticks_ns(t[k], b->hz);
	}
	for (uint32_t i = 0; i < n; i++)
		t[i] = t[i] < b->median ? b->median - t[i] : t[i] - b->median;
	qsort(t, n, sizeof *t, cmp_u64);
	b->mad = bench_median(t, n);
}

/* A time in the unit that gives it a digit before the point. */
static void bench_time(char *b, size_t n, uint64_t ns)
{
	if (ns < 1000u)
		snprintf(b, n, "%" PRIu64 " ns", ns);
	else if (ns < 1000000u)
		snprintf(b, n, "%" PRIu64 ".%03" PRIu64 " us", ns / 1000u, ns % 1000u);
	else if (ns < 1000000000u)
		snprintf(b, n, "%" PRIu64 ".%03" PRIu64 " ms", ns / 1000000u, ns % 1000000u / 1000u);
	else
		snprintf(b, n, "%" PRIu64 ".%03" PRIu64 " s", ns / 1000000000u,
			 ns % 1000000000u / 1000000u);
}

/* The last run (§2.9): .gyr/bench/last.txt's lines, ROOT NAME NS TICKS. */
struct bench_last {
	char dir[1024];
	uint32_t n;
	char (*root)[1024];
	char (*name)[128];
	uint64_t *ns, *ticks;
};

static void bench_last_load(struct bench_last *L, const char *projdir)
{
	memset(L, 0, sizeof *L);
	snprintf(L->dir, sizeof L->dir, "%s.gyr/bench", projdir);
	L->root = calloc(BENCH_LAST_MAX, sizeof *L->root);
	L->name = calloc(BENCH_LAST_MAX, sizeof *L->name);
	L->ns = calloc(BENCH_LAST_MAX, sizeof *L->ns);
	L->ticks = calloc(BENCH_LAST_MAX, sizeof *L->ticks);
	if (!L->root || !L->name || !L->ns || !L->ticks)
		abort();
	char path[1100], line[1400];
	snprintf(path, sizeof path, "%s/last.txt", L->dir);
	FILE *f = fopen(path, "r");
	while (f && L->n < BENCH_LAST_MAX && fgets(line, sizeof line, f)) {
		char *t1 = strchr(line, '\t'), *t2 = t1 ? strchr(t1 + 1, '\t') : NULL;
		char *t3 = t2 ? strchr(t2 + 1, '\t') : NULL;
		if (!t3)
			continue;
		*t1 = *t2 = *t3 = '\0';
		if (snprintf(L->root[L->n], sizeof L->root[0], "%s", line) >= (int)sizeof L->root[0])
			continue;   /* a root longer than the row's: the line does not parse */
		snprintf(L->name[L->n], sizeof L->name[0], "%s", t1 + 1);
		L->ns[L->n] = strtoull(t2 + 1, NULL, 10);
		L->ticks[L->n] = strtoull(t3 + 1, NULL, 10);
		L->n++;
	}
	if (f)
		fclose(f);
}

static int bench_last_find(const struct bench_last *L, const char *root, const char *name)
{
	for (uint32_t i = 0; i < L->n; i++)
		if (!strcmp(L->root[i], root) && !strcmp(L->name[i], name))
			return (int)i;
	return -1;
}

/* The root's lines replaced by this run's, the file written again. */
static void bench_last_save(struct bench_last *L, const char *root, const struct bench_res *res,
			    uint32_t n)
{
	uint32_t keep = 0;
	for (uint32_t i = 0; i < L->n; i++) {
		if (!strcmp(L->root[i], root))
			continue;
		if (keep != i) {
			memcpy(L->root[keep], L->root[i], sizeof L->root[0]);
			memcpy(L->name[keep], L->name[i], sizeof L->name[0]);
			L->ns[keep] = L->ns[i];
			L->ticks[keep] = L->ticks[i];
		}
		keep++;
	}
	L->n = keep;
	for (uint32_t k = 0; k < n && L->n < BENCH_LAST_MAX; k++, L->n++) {
		snprintf(L->root[L->n], sizeof L->root[0], "%s", root);
		snprintf(L->name[L->n], sizeof L->name[0], "%s", res[k].fn->name);
		L->ns[L->n] = res[k].ns;
		L->ticks[L->n] = res[k].median;
	}
	char gyr_dir[1100], path[1100];
	snprintf(gyr_dir, sizeof gyr_dir, "%.*s", (int)(strlen(L->dir) - strlen("/bench")), L->dir);
	mkdir(gyr_dir, 0777);
	mkdir(L->dir, 0777);
	snprintf(path, sizeof path, "%s/last.txt", L->dir);
	FILE *f = fopen(path, "w");
	if (!f) {
		error_plain("bench: cannot write the last run to '%s'", path);
		return;
	}
	for (uint32_t i = 0; i < L->n; i++)
		fprintf(f, "%s\t%s\t%" PRIu64 "\t%" PRIu64 "\n", L->root[i], L->name[i], L->ns[i],
			L->ticks[i]);
	fclose(f);
}

static void bench_last_free(struct bench_last *L)
{
	free(L->root);
	free(L->name);
	free(L->ns);
	free(L->ticks);
}

static void json_str(FILE *f, const char *s)
{
	fputc('"', f);
	for (; *s; s++) {
		if (*s == '"' || *s == '\\')
			fprintf(f, "\\%c", *s);
		else if ((unsigned char)*s < 0x20)
			fprintf(f, "\\u%04x", (unsigned)(unsigned char)*s);
		else
			fputc(*s, f);
	}
	fputc('"', f);
}

/* What one gyr bench command has seen, across its roots. */
struct bench_baseline {
	arena a;
	struct revision rev;
	const char *host;
	size_t image;
	uint32_t n;
	struct {
		const char *name;
		uint64_t ns;
	} *rows;
};

struct bench_run {
	struct bench_baseline *base;
	int recording;
	uint32_t ok, noisy, failed, regression_pct;
	FILE *json;                  /* --json: the roots' objects, joined */
	int json_roots;
	uint32_t runs, tol;          /* of the first root, for the JSON's head */
	char host[128];              /* a copy: the root's program is freed before the head prints */
};

/* The benches of a host program (§2.9): one image, written into a fresh
 * directory, each bench a warm-up and runs processes of their own. 0, or
 * -1 when nothing could run. */
static int bench_host(const struct opts *o, struct program *p, const struct test_set *bs,
		      const char *label, struct bench_run *br)
{
	const struct host_manifest *hm = p->host_mf;
	const char *container = host_is_native(hm) ? NULL : host_container(p);
	uint64_t limit = BENCH_HOST_LIMIT_MS;
	uint32_t runs = p->cfg.bench_runs ? p->cfg.bench_runs : BENCH_RUNS_DEFAULT;
	uint32_t tol = p->cfg.bench_tolerance_pct ? p->cfg.bench_tolerance_pct : BENCH_TOLERANCE_DEFAULT;
	if (o->until && host_until_ms(o->until, &limit) != 0) {
		error_plain("bench: --until '%s' is not a time; it is each run's wall-clock limit (a "
			    "number and ns, us, ms, s or min)", o->until);
		return -1;
	}
	if (o->runs) {
		char *end;
		unsigned long v = strtoul(o->runs, &end, 10);
		if (end == o->runs || *end || v == 0 || v > BENCH_RUNS_MAX) {
			error_plain("bench: --runs '%s' is not a number from 1 to BENCH_RUNS_MAX = %d", o->runs,
				    BENCH_RUNS_MAX);
			return -1;
		}
		runs = (uint32_t)v;
	} else if (runs > BENCH_RUNS_MAX) {
		error_plain("bench: [bench] runs = %u is over BENCH_RUNS_MAX = %d", runs, BENCH_RUNS_MAX);
		return -1;
	}
	if (o->check_regression && runs < 5) {
		error_plain("bench: --check-regression requires at least 5 runs");
		return -1;
	}
	if (!host_is_native(hm) && !container) {
		no_host_runner("bench", hm);
		return -1;
	}
	struct host_build hb;
	int res = -1;
	unsigned flags = HOST_OPT_BENCH | (bs->whole ? 0u : HOST_OPT_TEST);
	if (host_backend_flags(o, p, &hb, flags, "bench") != 0) {
		host_build_free(&hb);
		return -1;
	}
	const char *tmp = getenv("TMPDIR");
	char dir[4096], path[4200];
	snprintf(dir, sizeof dir, "%s/gyr-bench.XXXXXX", tmp && *tmp ? tmp : "/tmp");
	if (!mkdtemp(dir)) {
		error_plain("bench: cannot make a temporary directory '%s'", dir);
		host_build_free(&hb);
		return -1;
	}
	snprintf(path, sizeof path, "%s/bench", dir);
	struct bench_res *rs = calloc(bs->n, sizeof *rs);
	if (!rs)
		abort();
	struct bench_last last = {0};
	struct bench_baseline *base = br->base;
	if (!base)
		bench_last_load(&last, p->toml && p->proj ? p->proj : "");
	else if (br->recording) {
		base->rows = arena_alloc(&base->a, bs->n * sizeof *base->rows);
		base->image = hb.size;
		base->host = arena_strndup(&base->a, hm->name, strlen(hm->name));
	} else if (strcmp(base->host, hm->name)) {
		error_plain("bench: baseline host %s differs from %s", base->host, hm->name);
		goto cleanup_bench;
	}
	if (host_write(&hb, hm, path) == 0) {
		int fake = bench_fake_on();
		uint64_t hz = 0;
		for (uint32_t k = 0; k < bs->n; k++) {
			struct bench_res *b = &rs[k];
			b->fn = bs->t[k].fn;
			b->sp = b->fn->nsp;
			for (uint32_t i = 0; i <= runs && !b->failed; i++) {   /* run 0: the warm-up */
				struct host_test_run r;
				host_test_run(o, path, dir, "bench", container, bs->whole ? UINT32_MAX : k, limit,
					      hm->arch == HOST_ARCH_WASM32, &r);
				int good = r.benched && !r.trapped && !r.timed_out && r.started &&
					   (bs->whole || r.status == 2);
				if (!good) {
					b->failed = 1;
					b->site = host_run_why(hb.a64, &r, limit, 1, b->why, sizeof b->why, &b->sp);
					break;
				}
				if (fake) {
					r.hz = BENCH_FAKE_HZ;
					if (i)
						r.ticks = bench_fake.v[bench_fake.next++ % (uint32_t)bench_fake.n];
				}
				if (!hz)
					hz = r.hz;
				b->hz = r.hz;
				if (i)
					b->ticks[b->nruns++] = r.ticks;
			}
			if (b->failed)
				continue;
			bench_stats(b, tol);
			const char *name = b->fn->name;
			if (br->recording) {
				base->rows[base->n].name = arena_strndup(&base->a, name, strlen(name));
				base->rows[base->n++].ns = b->ns;
			} else if (base) {
				for (uint32_t i = 0; i < base->n; i++)
					if (!strcmp(base->rows[i].name, name)) {
						b->has_last = 1;
						b->last_ns = base->rows[i].ns;
					}
			} else {
				int li = bench_last_find(&last, label, name);
				if (li >= 0) {
					b->has_last = 1;
					b->last_ns = last.ns[li];
				}
			}
			if (o->check_regression && !b->noisy) {
				if (!b->last_ns)
					b->gate_error = "missing or zero baseline";
				else if (b->lower_ns > b->last_ns &&
					 b->lower_ns - b->last_ns > b->last_ns / 100 * br->regression_pct +
					 b->last_ns % 100 * br->regression_pct / 100)
					b->gate_error = "regression";
			}
		}
		int width = 0;
		for (uint32_t k = 0; k < bs->n; k++)
			if ((int)strlen(rs[k].fn->name) > width)
				width = (int)strlen(rs[k].fn->name);
		uint32_t ok = 0, noisy = 0, failed = 0;
		if (!o->json) {
			printf("bench     %s (%s, %u bench%s, %u run%s, %zu bytes of image", label, hm->name,
			       bs->n, bs->n == 1 ? "" : "es", runs, runs == 1 ? "" : "s", hb.size);
			if (base)
				printf(", %+" PRId64 " bytes vs %s", (int64_t)hb.size - (int64_t)base->image,
				       o->compare);
			if (hz)
				printf(", counter %" PRIu64 " Hz", hz);
			printf(")\n");
		}
		for (uint32_t k = 0; k < bs->n; k++) {
			struct bench_res *b = &rs[k];
			if (b->failed) {
				failed++;
				if (o->json) {   /* the error alone, on stderr */
					char text[400];
					snprintf(text, sizeof text, "%s", b->why);
					if (b->site) {
						*strstr(text, " at ") = '\0';
						error_at(b->sp, "%s in bench %s", text, b->fn->name);
					} else {
						error_at(b->sp, "bench %s: %s", b->fn->name, text);
					}
				} else {
					host_run_fail("bench", b->fn, b->why, b->sp, b->site, width);
				}
				continue;
			}
			char tm[64];
			bench_time(tm, sizeof tm, b->ns);
			if (b->noisy)
				noisy++;
			else if (b->gate_error)
				failed++;
			else
				ok++;
			if (!o->json) {
				printf("%-9s %-*s  %s  %" PRIu64 " ticks  spread %u.%u %%", b->noisy ? "NOISY" : b->gate_error ? "FAIL" : "ok",
				       width, b->fn->name, tm, b->median, b->spread / 10u, b->spread % 10u);
				if (b->noisy) {
					printf(", over the tolerance of %u %%", tol);
				} else if (o->check_regression) {
					printf("  MAD %" PRIu64 " ticks  p95 %" PRIu64 " ticks  lower95 %" PRIu64
					       " ns  baseline %" PRIu64 " ns", b->mad, b->p95, b->lower_ns, b->last_ns);
				} else if (o->diff && !b->has_last) {
					printf("  new");
				} else if (o->diff) {
					int64_t ch = b->last_ns ? ((int64_t)b->ns - (int64_t)b->last_ns) * 1000 /
						(int64_t)b->last_ns : 0;
					int64_t a = ch < 0 ? -ch : ch;
					if (a <= (int64_t)tol * 10)
						printf("  same (%c%" PRId64 ".%" PRId64 " %%)", ch < 0 ? '-' : '+', a / 10, a % 10);
					else
						printf("  %c%" PRId64 ".%" PRId64 " %% %s", ch < 0 ? '-' : '+', a / 10, a % 10,
						       ch < 0 ? "faster" : "slower");
				}
				printf("\n");
			}
			if (b->gate_error)
				error_at(b->fn->nsp, "bench %s: %s (95%% lower bound %" PRIu64 " ns, baseline "
					 "%" PRIu64 " ns, allowed slowdown %u%%)", b->fn->name, b->gate_error,
					 b->lower_ns, b->last_ns, br->regression_pct);
			if (b->noisy)
				error_at(b->fn->nsp, "bench %s: the spread of its %u runs is %u.%u %%, over [bench] "
					 "tolerance %u %%: its median is no result (quiet the machine, or raise runs "
					 "or tolerance)", b->fn->name, b->nruns, b->spread / 10u, b->spread % 10u, tol);
		}
		if (o->json && !br->recording) {
			FILE *j = br->json;
			if (!br->json_roots++) {
				br->runs = runs;
				br->tol = tol;
				snprintf(br->host, sizeof br->host, "%s", hm->name);
			} else {
				fputc(',', j);
			}
			fputs("{\"root\":", j);
			json_str(j, label);
			if (base) {
				fputs(",\"compare\":", j);
				json_str(j, o->compare);
				fprintf(j, ",\"image_bytes_delta\":%" PRId64, (int64_t)hb.size - (int64_t)base->image);
			}
			fprintf(j, ",\"image_bytes\":%zu,\"counter_hz\":%" PRIu64 ",\"benches\":[", hb.size, hz);
			for (uint32_t k = 0; k < bs->n; k++) {
				struct bench_res *b = &rs[k];
				fprintf(j, "%s{\"name\":", k ? "," : "");
				json_str(j, b->fn->name);
				if (b->failed) {
					fputs(",\"status\":\"failed\",\"why\":", j);
					json_str(j, b->why);
					fputc('}', j);
					continue;
				}
				fprintf(j, ",\"status\":\"%s\",\"median_ns\":%" PRIu64 ",\"median_ticks\":%" PRIu64
					",\"min_ticks\":%" PRIu64 ",\"max_ticks\":%" PRIu64 ",\"spread_permille\":%u,"
					"\"ticks\":[", b->noisy ? "noisy" : b->gate_error ? "failed" : "ok", b->ns, b->median, b->min, b->max,
					b->spread);
				for (uint32_t i = 0; i < b->nruns; i++)
					fprintf(j, "%s%" PRIu64, i ? "," : "", b->ticks[i]);
				fputs("],\"last_ns\":", j);
				if (o->diff && b->has_last)
					fprintf(j, "%" PRIu64, b->last_ns);
				else
					fputs("null", j);
				if (base && b->has_last)
					fprintf(j, ",\"delta_ns\":%" PRId64, (int64_t)b->ns - (int64_t)b->last_ns);
				fprintf(j, ",\"mad_ticks\":%" PRIu64 ",\"p95_ticks\":%" PRIu64
					",\"median_lower95_ns\":", b->mad, b->p95);
				if (b->nruns >= 5)
					fprintf(j, "%" PRIu64, b->lower_ns);
				else
					fputs("null", j);
				if (o->check_regression)
					fprintf(j, ",\"allowed_slowdown_pct\":%u", br->regression_pct);
				if (b->gate_error) {
					fputs(",\"why\":", j);
					json_str(j, b->gate_error);
				}
				fputc('}', j);
			}
			fputs("]}", j);
		}
		br->ok += ok;
		br->noisy += noisy;
		br->failed += failed;
		if (!base && !noisy && !failed && !o->check_regression)
			bench_last_save(&last, label, rs, bs->n);
		res = 0;
		remove(path);
	}
cleanup_bench:
	rmdir(dir);
	bench_last_free(&last);
	free(rs);
	host_build_free(&hb);
	return res;
}

/* Builds the benches of one root into one image and runs them. -2 when
 * nothing could be loaded, -1 when nothing ran, else 0. */
static int bench_root(const struct opts *o, const char *label, const char *const *files, int nfiles,
		      struct bench_run *br)
{
	struct opts d = *o;
	d.project = NULL;
	struct test_set bs = {0};
	d.load_hook = bench_hook;
	d.hook_ctx = &bs;
	struct program p;
	int rc, res = -1;
	int fe = front_end_files(&d, &p, &rc, 0, files, nfiles);
	if (!fe || diag_error_count()) {
		/* the front end or bench_hook reported why: stop at those errors */
	} else if (!bs.n) {
		error_plain("bench: %s has no #[bench] functions and no fn main", label);
	} else if (p.host_mf) {
		res = bench_host(o, &p, &bs, label, br);
	} else if (p.manifest) {
		error_plain("bench: #[bench] runs on a host's cycle counter; %s is a part: gyr timing and "
			    "gyr sim --profile count a part's cycles (docs/toolchain.md)", p.manifest->name);
	} else {
		error_plain("bench: no host: --host NAME or gyr.toml's [target] host names the machine "
			    "whose cycle counter times the benches (docs/toolchain.md)");
	}
	types_reset();
	program_free(&p);
	fflush(stdout);
	return rc != 0 ? -2 : res;
}

/* Compare the same root in an isolated export. Discover its own source
 * files there, so adding a file does not invalidate the baseline. */
static int bench_pair(const struct opts *o, const char *label, const char **files, int n,
		      int directory, struct bench_run *br)
{
	struct bench_baseline *base = br->base;
	if (base) {
		arena_reset(&base->a);
		base->n = 0;
		const char **old = directory ? NULL : arena_alloc(&base->a, (size_t)n * sizeof *old);
		int count = n;
		for (int i = 0; i < (directory ? 1 : n); i++) {
			const char *path = directory ? label : files[i];
			if (*path == '/' || !strcmp(path, "..") || !strncmp(path, "../", 3) ||
			    strstr(path, "/../") || ends_with(path, "/..")) {
				error_plain("bench --compare: use paths relative to this directory");
				return -1;
			}
			const char *input = lib_join(&base->a, base->rev.dir, path);
			if (!lib_exists(input)) {
				error_plain("bench: missing '%s' at %s", path, o->compare);
				return -1;
			}
			if (directory)
				count = test_files(&base->a, input, &old);
			else
				old[i] = input;
		}
		struct opts d = *o;
		d.json = d.no_lock = 1;
		d.check_regression = NULL;
		const char *std = lib_join(&base->a, base->rev.root, "std");
		if (!o->std && lib_exists(std))
			d.std = std;
		struct bench_run record = {.base = base, .recording = 1};
		if (!count || bench_root(&d, label, old, count, &record) || diag_error_count()) {
			error_plain("bench: no usable baseline for %s at %s", label, o->compare);
			return -1;
		}
	}
	return bench_root(o, label, files, n, br);
}

/* gyr bench (docs/tools.md §2.9): every bench directory under each
 * directory given (or the files given, as one), one image each, every
 * bench of it run under the host's cycle counter. */
int cmd_bench(const struct opts *o)
{
	arena paths = {0};
	struct path_list roots = {0}, given = {0};
	struct bench_run br = {0};
	if (o->check_regression) {
		const char *arg = o->check_regression;
		unsigned long pct = strtoul(arg, NULL, 10);
		if (!*arg || arg[strspn(arg, "0123456789")] || pct > 100) {
			error_plain("bench: --check-regression expects an integer percentage from 0 to 100");
			return EXIT_USAGE;
		}
		br.regression_pct = (uint32_t)pct;
	}
	char *jtext = NULL;
	size_t jlen = 0;
	int rc = suite_inputs(o, &paths, &given, &roots);
	if (rc != 0 || diag_error_count()) {
		arena_free(&paths);
		diag_summary();
		return EXIT_USAGE;
	}
	struct bench_baseline base = {0};
	struct opts current = *o;
	if (o->compare) {
		if (revision_open(&base.rev, o->compare)) {
			arena_free(&paths);
			return EXIT_ERRORS;
		}
		br.base = &base;
		current.diff = 1;
		o = &current;
	}
	if (o->json) {
		br.json = open_memstream(&jtext, &jlen);
		if (!br.json)
			abort();
	}
	if (given.n) {
		char label[1024];
		snprintf(label, sizeof label, "%s%s", given.paths[0], given.n > 1 ? " …" : "");
		if (bench_pair(o, label, given.paths, (int)given.n, 0, &br) == -2)
			rc = -1;
	}
	for (size_t r = 0; r < roots.n && rc == 0; r++) {
		arena inputs = {0};
		const char **fl;
		int n = test_files(&inputs, roots.paths[r], &fl);
		if (!n || bench_pair(o, roots.paths[r], fl, n, 1, &br) == -2)
			rc = -1;
		arena_free(&inputs);
	}
	arena_free(&paths);
	if (o->json) {
		fclose(br.json);
		if (o->compare && !br.json_roots) {
			printf("{\"compare\":");
			json_str(stdout, o->compare);
			puts(",\"roots\":[],\"error\":\"no usable comparison\"}");
		} else if (br.json_roots) {
			printf("{\"host\":");
			json_str(stdout, br.host);
			printf(",\"runs\":%u,\"tolerance_pct\":%u,\"roots\":[%s]}\n", br.runs, br.tol, jtext);
		}
		free(jtext);
	} else if (br.ok + br.noisy + br.failed) {
		printf("result    %u ok, %u noisy, %u failed\n", br.ok, br.noisy, br.failed);
	}
	revision_close(&base.rev);
	arena_free(&base.a);
	fflush(stdout);
	diag_summary();
	if (rc != 0)
		return EXIT_USAGE;
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* ---- gyr prof (docs/prof.md) ------------------------------------------------ */

/* A profiled run's stderr: the profiler's lines kept (malloc'd, at most
 * PROF_STDERR_MAX bytes), every other line passed on to gyr's stderr. */
struct prof_run {
	char *text;
	size_t len, cap;
	int over;                    /* PROF_STDERR_MAX reached: the rest dropped */
	char line[PROF_LINE_MAX];
	size_t n;
	int long_line;               /* the line is longer than the buffer: passed on as it comes */
	int blank;                   /* an empty line held back: the dump's leading newline */
	char trap[160];              /* the image's "gyr: trap: WHY", when it trapped */
};

static void prof_keep(struct prof_run *r, const char *s, size_t n)
{
	if (r->over || r->len + n + 1 > PROF_STDERR_MAX) {
		r->over = 1;
		return;
	}
	if (r->len + n + 1 > r->cap) {
		size_t c = r->cap ? r->cap * 2 : 65536;
		while (c < r->len + n + 1)
			c *= 2;
		r->text = realloc(r->text, c);
		if (!r->text)
			abort();
		r->cap = c;
	}
	memcpy(r->text + r->len, s, n);
	r->len += n;
	r->text[r->len++] = '\n';
}

static void prof_line(struct prof_run *r)
{
	if (prof_is_line(r->line, r->n)) {
		r->blank = 0;   /* the dump's leading newline: not the program's */
		prof_keep(r, r->line, r->n);
	} else if (r->n == 0 && !r->blank) {
		r->blank = 1;
	} else {
		if (r->n > 11 && !memcmp(r->line, "gyr: trap: ", 11) && !r->trap[0])
			snprintf(r->trap, sizeof r->trap, "%.*s", (int)(r->n - 11), r->line + 11);
		if (r->blank)
			fputc('\n', stderr);
		r->blank = r->n == 0;
		if (r->n)
			fprintf(stderr, "%.*s\n", (int)r->n, r->line);
	}
	r->n = 0;
}

static void prof_bytes(struct prof_run *r, const char *buf, size_t got)
{
	for (size_t i = 0; i < got; i++) {
		if (buf[i] == '\n') {
			if (r->long_line) {
				fputc('\n', stderr);
				r->long_line = 0;
				r->n = 0;
			} else {
				prof_line(r);
			}
		} else if (r->long_line) {
			fputc(buf[i], stderr);
		} else if (r->n < sizeof r->line) {
			r->line[r->n++] = buf[i];
		} else {   /* no line of the profiler is this long */
			if (r->blank)
				fputc('\n', stderr);
			r->blank = 0;
			fwrite(r->line, 1, r->n, stderr);
			fputc(buf[i], stderr);
			r->n = 0;
			r->long_line = 1;
		}
	}
}

/* Runs argv with its stdout on gyr's stderr and its stderr read through
 * prof_bytes; limit_ms (0: none): then SIGTERM to its group, its output read
 * on until it closes or RUN_TERM_MS pass, then SIGKILL. The exit status, 128
 * + the signal that ended it, or -1 when it did not start. */
static int prof_child(char *const argv[], uint64_t limit_ms, struct prof_run *r, int *stopped)
{
	int fd[2];
	*stopped = 0;
	if (pipe(fd) != 0)
		return -1;
	fflush(stdout);
	fflush(stderr);
#ifdef _WIN32
	pid_t pid = gyr_spawn((const char *const *)argv, 0, -1, 2, fd[1]);
	if (pid < 0) {
		fprintf(stderr, "gyr: prof: cannot execute '%s'\n", argv[0]);
		close(fd[0]);
		close(fd[1]);
		return -1;
	}
#else
	pid_t pid = fork();
	if (pid < 0) {
		close(fd[0]);
		close(fd[1]);
		return -1;
	}
	if (pid == 0) {
		setpgid(0, 0);
		dup2(2, 1);
		dup2(fd[1], 2);
		close(fd[0]);
		close(fd[1]);
		execv(argv[0], argv);
		fprintf(stderr, "gyr: prof: cannot execute '%s'\n", argv[0]);
		_exit(127);
	}
#endif
	close(fd[1]);
	uint64_t deadline = limit_ms ? now_ms() + limit_ms : 0, kill_at = 0;
	for (;;) {
		uint64_t t = now_ms();
		if (deadline && !*stopped && t >= deadline) {
			*stopped = 1;
			kill(-pid, SIGTERM);
			kill_at = t + RUN_TERM_MS;
		}
		if (kill_at && t >= kill_at) {
			kill(-pid, SIGKILL);
			break;
		}
		uint64_t until = kill_at ? kill_at : deadline;
		int wait = until ? (int)(until - t > 1000 ? 1000 : until - t) : 1000;
		struct pollfd pf = {fd[0], POLLIN, 0};
		if (poll(&pf, 1, wait) <= 0)
			continue;
		char buf[65536];
		ssize_t got = read(fd[0], buf, sizeof buf);
		if (got == 0)
			break;
		if (got < 0) {
			if (errno == EINTR || errno == EAGAIN)
				continue;
			break;
		}
		prof_bytes(r, buf, (size_t)got);
	}
	if (r->n)
		prof_line(r);
	if (r->blank)
		fputc('\n', stderr);
	close(fd[0]);
	int st = 0;
	for (;;) {
		pid_t w = waitpid(pid, &st, kill_at ? WNOHANG : 0);
		if (w == pid || (w < 0 && errno != EINTR))
			break;
		if (kill_at && now_ms() >= kill_at + RUN_TERM_MS) {
			kill(-pid, SIGKILL);
			kill_at = 0;
		} else if (kill_at) {
			poll(NULL, 0, 10);
		}
	}
	kill(-pid, SIGKILL);   /* anything else the group started */
	if (WIFSIGNALED(st))
		return 128 + WTERMSIG(st);
	return WIFEXITED(st) ? WEXITSTATUS(st) : 1;
}

/* The whole file at path, malloc'd and NUL-ended; NULL after reporting. */
static char *prof_read_file(const char *path, size_t *len)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		error_plain("prof: cannot read '%s'", path);
		return NULL;
	}
	size_t cap = 65536, n = 0;
	char *t = malloc(cap);
	if (!t)
		abort();
	for (;;) {
		if (n + 4096 + 1 > cap) {
			if (cap >= PROF_STDERR_MAX) {
				fclose(f);
				free(t);
				error_plain("prof: '%s' is over PROF_STDERR_MAX = %u bytes", path, PROF_STDERR_MAX);
				return NULL;
			}
			cap *= 2;
			t = realloc(t, cap);
			if (!t)
				abort();
		}
		size_t got = fread(t + n, 1, 4096, f);
		n += got;
		if (got < 4096)
			break;
	}
	fclose(f);
	t[n] = '\0';
	*len = n;
	return t;
}

/* --source, --event and --rate (docs/prof.md §1) checked against the
 * program's host and set in p for the backend and the async lowering: 0,
 * or -1 after reporting. */
static int prof_check_opts(const struct opts *o, unsigned long *hz)
{
	int bad = 0;
	*hz = PROF_RATE_DEFAULT;
	if (o->rate) {
		char *end;
		*hz = strtoul(o->rate, &end, 10);
		if (*end || end == o->rate || *hz < PROF_RATE_MIN || *hz > PROF_RATE_MAX) {
			error_plain("prof: --rate '%s': samples a second, %u to %u (docs/toolchain.md)", o->rate,
				    PROF_RATE_MIN, PROF_RATE_MAX);
			bad = 1;
		}
	}
	if (o->source && strcmp(o->source, "timer") && strcmp(o->source, "perf")) {
		error_plain("prof: --source '%s': timer or perf (docs/toolchain.md)", o->source);
		bad = 1;
	}
	if (o->event && strcmp(o->event, "cycles") && strcmp(o->event, "cpu-clock")) {
		error_plain("prof: --event '%s': cycles or cpu-clock (docs/toolchain.md)", o->event);
		bad = 1;
	}
	if (o->event && o->source && strcmp(o->source, "perf")) {
		error_plain("prof: --event chooses the perf source's event; the timer has none");
		bad = 1;
	}
	return bad ? -1 : 0;
}

static int prof_config(const struct opts *o, struct program *p)
{
	const struct host_manifest *hm = p->host_mf;
	unsigned long hz;
	int bad = prof_check_opts(o, &hz) != 0;
	int source = o->source ? !strcmp(o->source, "perf")
		: hm && hm->os == HOST_OS_LINUX ? PROF_SRC_PERF : PROF_SRC_TIMER;
	if (!bad && hm && source == PROF_SRC_PERF && hm->os != HOST_OS_LINUX) {
		error_plain("prof: the perf source is Linux's perf_event_open; %s has the timer source "
			    "(docs/toolchain.md)", hm->name);
		bad = 1;
	}
	if (bad)
		return -1;
	if (!o->rate && hm && hm->os == HOST_OS_WINDOWS)   /* docs/windows.md §4.7 */
		hz = PROF_RATE_DEFAULT_WIN;
	p->prof = 1;
	p->prof_rate = (uint32_t)hz;
	p->prof_source = (uint8_t)source;
	p->prof_event = !o->event ? PROF_EV_ANY : !strcmp(o->event, "cycles") ? PROF_EV_CYCLES
		: PROF_EV_CLOCK;
	return 0;
}

/* gyr prof (docs/prof.md §1): the program built as a profiling image, run
 * once, its samples attributed and printed. */
int cmd_prof(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("prof: no input file (give the program to profile)");
		diag_summary();
		return EXIT_USAGE;
	}
	uint64_t limit = 0;
	unsigned long hz;
	if (o->until && host_until_ms(o->until, &limit) != 0) {
		error_plain("prof: --until '%s' is not a time; it is the run's wall-clock limit (a number "
			    "and ns, us, ms, s or min)", o->until);
	}
	prof_check_opts(o, &hz);
	if (o->prof_gpu && (o->flame || o->raw || o->source || o->event || o->rate))
		error_plain("prof: --gpu reads the frames' timestamp queries (docs/stdlib.md): not with "
			    "--flame, --raw, --source, --event or --rate, which are the sampler's");
	if (o->output && !o->flame && !o->prof_gpu)
		error_plain("prof: -o FILE is where --flame writes the folded stacks, or --gpu the frame log");
	if (o->raw && (o->flame || o->samples))
		error_plain("prof: --raw prints the samples of a run as they came, unattributed: not with "
			    "--flame or --samples");
	if (diag_error_count()) {
		diag_summary();
		return EXIT_USAGE;
	}
	struct opts d = *o;
	int first_arg = o->dashdash ? o->dashdash - 1 : 1;
	if (first_arg < 1)
		first_arg = 1;
	d.ninputs = 1;
	d.output = NULL;
	struct program p;
	int rc, status = -2, failed = 0;
	char dir[4096] = "", path[4400] = "";
	struct prof_run run;
	memset(&run, 0, sizeof run);
	int built = front_end(&d, &p, &rc, 0);
	if (built) {
		struct host_build hb = {0};
		const struct host_manifest *hm = p.host_mf;
		char name[256];
		image_path(&d, path, sizeof path);
		snprintf(name, sizeof name, "%.*s", (int)(strlen(path) - 4), path);
		path[0] = '\0';
		if (!hm) {
			if (p.manifest)
				error_plain("prof: %s is a part: gyr sim --profile times every call of a part's "
					    "program (docs/concept.md)", p.manifest->name);
			else
				error_plain("prof: no host: --host NAME or gyr.toml's [target] host names the "
					    "machine the program runs on (docs/toolchain.md)");
			failed = 1;
		} else if (o->prof_gpu) {
			p.prof_gpu = 1;   /* hal.host.prof_gpu(): std.gpu's frame lines (docs/gpu.md §7) */
			if (host_backend_flags(&d, &p, &hb, 0, name) != 0)
				failed = 1;
		} else if (prof_config(o, &p) != 0) {
			failed = 1;
		} else if (!o->samples && !host_is_native(hm) && !host_container_dyn(&p)) {
			no_host_runner("prof", hm);
			failed = 1;
		} else if (host_backend_flags(&d, &p, &hb, HOST_OPT_PROF, name) != 0) {
			failed = 1;
		}
		if (!failed && o->prof_gpu && hm && !host_is_native(hm) && !o->samples) {
			error_plain("prof: --gpu runs the program on this machine's GPU: host %s is not this "
				    "machine (docs/stdlib.md)", hm->name);
			failed = 1;
		}
		if (!failed && o->samples) {
			size_t len = 0;
			char *text = prof_read_file(o->samples, &len);
			if (!text)
				failed = 1;
			run.text = text;
			run.len = len;
			status = 0;
		} else if (!failed) {
			const char *tmp = getenv("TMPDIR");
			snprintf(dir, sizeof dir, "%s/gyr-prof.XXXXXX", tmp && *tmp ? tmp : "/tmp");
			if (!mkdtemp(dir)) {
				error_plain("prof: cannot make a temporary directory '%s'", dir);
				dir[0] = '\0';
				failed = 1;
			} else {
				snprintf(path, sizeof path, "%s/%s", dir, name);
				int stopped = 0;
				const char *const *args = o->inputs + first_arg;
				int nargs = o->ninputs - first_arg;
				if (host_write(&hb, hm, path) != 0) {
					failed = 1;
				} else if (host_is_native(hm)) {
					char *argv[OPTS_MAX_INPUTS + 2];
					argv[0] = path;
					for (int i = 0; i < nargs; i++)
						argv[1 + i] = (char *)args[i];
					argv[1 + nargs] = NULL;
					status = prof_child(argv, limit, &run, &stopped);
				} else {
					char cmd[RUN_CMD_MAX];
					int dyn = hb.a64 && hb.a64->loader != NULL;
					const char *ctr = dyn ? host_container_dyn(&p) : host_container(&p);
					if (!ctr) {
						error_plain("prof: the image is static, and neither [run] container nor "
							    "GYR_CONTAINER names a command to run it in (docs/targets.md)");
						failed = 1;
					} else if (container_cmd(o, cmd, sizeof cmd, ctr, dir, name, args, nargs)) {
						error_plain("prof: the [run] container command with its arguments is over "
							    "RUN_CMD_MAX = %d bytes", RUN_CMD_MAX);
						failed = 1;
					} else {
						char *argv[] = {GYR_SH, "-c", cmd, NULL};
						status = prof_child(argv, limit, &run, &stopped);
					}
				}
				if (!failed && status == -1) {
					error_plain("prof: cannot start '%s'", path);
					failed = 1;
				}
				if (run.over)
					error_plain("prof: the run wrote more than PROF_STDERR_MAX = %u bytes of samples; "
						    "the rest were dropped", PROF_STDERR_MAX);
				if (stopped && status == 128 + SIGTERM)
					status = 0;   /* ended at --until, as asked */
			}
		}
		if (!failed && status >= 0) {
			/* a refusal of the source (docs/prof.md §2.3) */
			const char *ref = run.text ? strstr(run.text, "gyr: prof refused ") : NULL;
			if (ref) {
				unsigned long e = strtoul(ref + sizeof "gyr: prof refused " - 1, NULL, 16);
				if (e == 12)   /* ENOMEM: the buffer's mapping */
					error_plain("prof: the image could not map its sample buffer of %u records "
						    "(ENOMEM, docs/toolchain.md)", PROF_SAMPLES);
				else
					error_plain("prof: perf_event_open was refused (errno %lu, %s): a container's "
						    "seccomp profile, an emulator, or kernel.perf_event_paranoid; "
						    "--source timer samples with SIGPROF instead (docs/toolchain.md)",
						    e, prof_errno_name(e));
				failed = 1;
			} else if (o->raw) {
				fwrite(run.text ? run.text : "", 1, run.len, stdout);
			} else if (o->prof_gpu) {
				FILE *fo = NULL;
				int fo_stdout = 0;
				if (o->output) {
					if (!strcmp(o->output, "-") || !strcmp(o->output, "/dev/stdout")) {
						fo = stdout;
						fo_stdout = 1;
					} else {
						fo = fopen(o->output, "w");
						if (!fo) {
							error_plain("prof: cannot write '%s'", o->output);
							failed = 1;
						}
					}
				}
				char label[1100];
				snprintf(label, sizeof label, "%s", o->project ? o->project : o->inputs[0]);
				if (!failed && prof_gpu_report(label, run.text ? run.text : "", run.len, fo, NULL) < 0)
					failed = 1;
				if (fo && !fo_stdout && fclose(fo) != 0) {
					error_plain("prof: cannot write '%s'", o->output);
					failed = 1;
				}
			} else {
				FILE *fo = NULL;
				int fo_stdout = 0;
				if (o->flame && o->output) {
					if (!strcmp(o->output, "-") || !strcmp(o->output, "/dev/stdout")) {
						fo = stdout;
						fo_stdout = 1;
					} else {
						fo = fopen(o->output, "w");
						if (!fo) {
							error_plain("prof: cannot write '%s'", o->output);
							failed = 1;
						}
					}
				}
				char label[1100];
				snprintf(label, sizeof label, "%s", o->project ? o->project : o->inputs[0]);
				struct prof_opts po = {label, o->flame, fo, o->verbose};
				if (!failed && prof_report(&po, &p, hb.ir, hb.a64, run.text ? run.text : "",
							   run.len) < 0)
					failed = 1;
				if (fo && !fo_stdout && fclose(fo) != 0) {
					error_plain("prof: cannot write '%s'", o->output);
					failed = 1;
				}
			}
			if (!failed && status != 0) {
				if (run.trap[0])
					error_plain("prof: the program trapped: %s", run.trap);
				else if (status > 128)
					error_plain("prof: the program was ended by signal %d (%s)", status - 128,
						    strsignal(status - 128));
				else
					error_plain("prof: the program ended with status %d", status);
			}
		}
		host_build_free(&hb);
	}
	if (path[0] && dir[0])
		remove(path);
	if (dir[0])
		rmdir(dir);
	free(run.text);
	types_reset();
	program_free(&p);
	fflush(stdout);
	diag_summary();
	if (rc != 0)
		return EXIT_USAGE;
	return diag_error_count() || failed ? EXIT_ERRORS : EXIT_OK;
}

/* ---- gyr fmt (docs/tools.md §4) ------------------------------------------- */

#define SOURCE_MAX_DEPTH 16      /* directories below the one given */

/* "prev-token\tcomment" per comment of text, in order: what each comment
 * follows, commas, semicolons and line ends not counted (gyr fmt may add
 * a trailing comma, and drops a `;` that ends a line), into a malloc'd
 * string. */
static char *comment_trail(const char *text, const struct token *t, uint32_t nt, uint32_t len)
{
	char *out = NULL;
	size_t n = 0;
	FILE *f = open_memstream(&out, &n);
	if (!f)
		abort();
	int prev = -1;
	for (uint32_t i = 0, from = 0; i <= nt; i++) {
		uint32_t to = i < nt ? t[i].sp.start : len;
		for (uint32_t j = from; j + 1 < to; j++) {
			if (text[j] != '/' || text[j + 1] != '/')
				continue;
			uint32_t e = j;
			while (e < len && text[e] != '\n')
				e++;
			while (e > j && (text[e - 1] == ' ' || text[e - 1] == '\r' || text[e - 1] == '\t'))
				e--;
			if (prev >= 0)
				fprintf(f, "%.*s", (int)(t[prev].sp.end - t[prev].sp.start), text + t[prev].sp.start);
			fprintf(f, "\t%.*s\n", (int)(e - j), text + j);
			j = e;
		}
		if (i < nt) {
			if (t[i].sp.end > from)
				from = t[i].sp.end;
			if (t[i].kind != TOK_NEWLINE && t[i].kind != TOK_COMMA && t[i].kind != TOK_SEMI &&
			    t[i].kind != TOK_EOF)
				prev = (int)i;
		}
	}
	fclose(f);
	return out;
}

/* Formats the source file id: 0 with the text in *out (arena a), -1 after
 * an error (a syntax error, or a layout it cannot keep: the file is left
 * alone). */
int driver_format_text(uint32_t id, arena *a, char **out, size_t *outlen)
{
	int before = diag_error_count();
	const struct source_file *sf = diag_file(id);
	uint32_t n;
	struct token *toks = lex(a, id, &n);
	intern_table names;
	intern_init(&names);
	struct node *root = parse_file(a, &names, id, toks, n);
	if (diag_error_count() != before) {
		intern_free(&names);
		return -1;
	}
	size_t len;
	span lost;
	uint32_t nlost;
	char *text = ast_format(a, root, toks, n, &len, &lost, &nlost);
	if (nlost) {
		error_at(lost, "gyr fmt has no place for this comment (%u in all); the file is left "
			 "as it is: put the comment on a line of its own", nlost);
		intern_free(&names);
		return -1;
	}
	/* The checks: the same tree, every comment after the same token, and
	 * a second run changes nothing. */
	char name[4200];
	snprintf(name, sizeof name, "%s (formatted)", sf->name);
	uint32_t id2 = diag_add_file(name, text, len);
	sf = diag_file(id);   /* the table may have moved as it grew */
	uint32_t n2;
	struct token *t2 = lex(a, id2, &n2);
	struct node *r2 = parse_file(a, &names, id2, t2, n2);
	size_t l1, l2, l3;
	span lost2;
	uint32_t nlost2;
	const char *why = NULL;
	if (diag_error_count() != before) {
		why = "the formatted text does not parse";
	} else {
		char *d1 = ast_dump(a, root, &l1), *d2 = ast_dump(a, r2, &l2);
		char *c1 = comment_trail(sf->text, toks, n, sf->len);
		char *c2 = comment_trail(text, t2, n2, (uint32_t)len);
		char *again = ast_format(a, r2, t2, n2, &l3, &lost2, &nlost2);
		if (l1 != l2 || memcmp(d1, d2, l1) != 0)
			why = "the formatted text parses to another tree";
		else if (strcmp(c1, c2) != 0)
			why = "a comment would follow other code";
		else if (nlost2 || l3 != len || memcmp(again, text, len) != 0)
			why = "a second run would change it again";
		free(c1);
		free(c2);
	}
	intern_free(&names);
	/* A failed check is a bug of gyr fmt, like a failed IR verifier: it
	 * stops before writing anything. */
	if (why) {
		fflush(stdout);
		fprintf(stderr, "gyr: internal error: fmt: %s: %s; nothing was written\n", sf->name, why);
		abort();
	}
	*out = text;
	*outlen = len;
	return 0;
}

/* Formats path: in place, or with check only says whether it would change
 * (on stdout), or with to_stdout prints it. Returns 1 when it is (or was)
 * not formatted, 0 when it is, -1 after an error. */
static int fmt_file(const char *path, int check, int to_stdout)
{
	int id = diag_load_file(path);
	if (id < 0)
		return -1;
	arena a = {0};
	char *text;
	size_t len;
	int res = driver_format_text((uint32_t)id, &a, &text, &len);
	const struct source_file *sf = diag_file((uint32_t)id);
	if (res == 0 && to_stdout) {
		fwrite(text, 1, len, stdout);
		res = len != sf->len || memcmp(text, sf->text, len) != 0;
	} else if (res == 0 && (len != sf->len || memcmp(text, sf->text, len) != 0)) {
		res = 1;
		if (check) {
			printf("%s\n", path);
		} else {
			FILE *f = fopen(path, "w");
			if (!f || fwrite(text, 1, len, f) != len || fclose(f) != 0) {
				error_plain("fmt: cannot write '%s'", path);
				res = -1;
			}
		}
	}
	arena_free(&a);
	return res;
}

/* Every .gyr file at or below dir, in path order. */
static int source_dir(const char *dir, int depth, const char *cmd,
		      void (*visit)(const char *, void *), void *ctx)
{
	if (depth > SOURCE_MAX_DEPTH) {
		error_plain("%s: %s is more than SOURCE_MAX_DEPTH = %d directories deep",
			    cmd, dir, SOURCE_MAX_DEPTH);
		return -1;
	}
	DIR *d = opendir(dir);
	if (!d) {
		error_plain("%s: cannot read '%s'", cmd, dir);
		return -1;
	}
	size_t len = strlen(dir);
	while (len > 1 && dir[len - 1] == '/')
		len--;
	char **names = NULL;
	size_t n = 0, cap = 0;
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.')
			continue;
		if (n == cap) {
			cap = cap ? 2 * cap : 32;
			names = realloc(names, cap * sizeof *names);
			if (!names)
				abort();
		}
		size_t size = len + strlen(e->d_name) + 2;
		names[n] = malloc(size);
		if (!names[n])
			abort();
		snprintf(names[n++], size, "%.*s/%s", (int)len, dir, e->d_name);
	}
	closedir(d);
	if (n)
		qsort(names, n, sizeof *names, cmp_str);
	int rc = 0;
	for (size_t i = 0; i < n; i++) {
		struct stat st;
		if (rc == 0 && stat(names[i], &st) == 0) {
			if (S_ISDIR(st.st_mode))
				rc = source_dir(names[i], depth + 1, cmd, visit, ctx);
			else if (S_ISREG(st.st_mode) && ends_with(names[i], ".gyr"))
				visit(names[i], ctx);
		}
		free(names[i]);
	}
	free(names);
	return rc;
}

int driver_each_source(const char *dir, const char *cmd, void (*visit)(const char *, void *), void *ctx)
{
	return source_dir(dir, 0, cmd, visit, ctx);
}

struct fmt_run {
	int check, to_stdout, bad;
	uint32_t changed;
};

static void fmt_visit(const char *path, void *ctx)
{
	struct fmt_run *run = ctx;
	int r = fmt_file(path, run->check, run->to_stdout);
	run->changed += r == 1 && !run->to_stdout;
	run->bad += r < 0;
}

/* gyr fmt (docs/tools.md §4): formats the files given, and the .gyr files
 * under the directories given, in place; --check changes nothing and names
 * each file that is not formatted; -o - prints the one file given. */
int cmd_fmt(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("fmt: no input files (give the files or directories to format)");
		diag_summary();
		return EXIT_USAGE;
	}
	int to_stdout = o->output && !strcmp(o->output, "-");
	if (o->output && (!to_stdout || o->ninputs != 1)) {
		error_plain("fmt: -o takes '-' and one file: gyr fmt FILE -o - prints it formatted");
		diag_summary();
		return EXIT_USAGE;
	}
	struct fmt_run run = {.check = o->fmt_check, .to_stdout = to_stdout};
	int rc = 0;
	for (int k = 0; k < o->ninputs && rc == 0; k++) {
		struct stat st;
		const char *in = o->inputs[k];
		if (stat(in, &st) == 0 && S_ISDIR(st.st_mode) && !to_stdout)
			rc = driver_each_source(in, "fmt", fmt_visit, &run);
		else
			fmt_visit(in, &run);
	}
	fflush(stdout);
	if (o->fmt_check && run.changed)
		fprintf(stderr, "gyr fmt --check: %u file%s not formatted (gyr fmt FILE formats it)\n",
			run.changed, run.changed == 1 ? "" : "s");
	diag_summary();
	if (rc != 0)
		return EXIT_USAGE;
	return run.bad || diag_error_count() || (o->fmt_check && run.changed) ? EXIT_ERRORS : EXIT_OK;
}
