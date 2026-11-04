#define _XOPEN_SOURCE 700  /* realpath */

#include "driver.h"
#include "ast.h"
#include "async.h"
#include "avr.h"
#include "comptime.h"
#include "diag.h"
#include "intern.h"
#include "ir.h"
#include "lex.h"
#include "calls.h"
#include "manifest.h"
#include "opt.h"
#include "resolve.h"
#include "roots.h"
#include "sim_avr.h"
#include "stack.h"
#include "types.h"

#include <inttypes.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

typedef int (*cmd_fn)(const struct opts *);

static const struct {
	const char *name;
	cmd_fn fn;
} cmds[CMD__COUNT] = {
	[CMD_NONE] = {"", NULL},
	[CMD_NEW] = {"new", cmd_new},
	[CMD_BUILD] = {"build", cmd_build},
	[CMD_CHECK] = {"check", cmd_check},
	[CMD_RUN] = {"run", cmd_run},
	[CMD_TEST] = {"test", cmd_test},
	[CMD_FMT] = {"fmt", cmd_fmt},
	[CMD_DOC] = {"doc", cmd_doc},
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
	[CMD_DEVICE] = {"device", cmd_device},
	[CMD_HOST] = {"host", cmd_host},
	[CMD_BINDGEN] = {"bindgen", cmd_bindgen},
	[CMD_LSP] = {"lsp", cmd_lsp},
	[CMD_LEX] = {"lex", cmd_lex},
	[CMD_PARSE] = {"parse", cmd_parse},
	[CMD_IR] = {"ir", cmd_ir},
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

int driver_run(const struct opts *o)
{
	if (o->cmd <= CMD_NONE || o->cmd >= CMD__COUNT)
		return EXIT_USAGE;
	return cmds[o->cmd].fn(o);
}

/* Subcommands that later milestones fill in. */

static int not_yet(const struct opts *o)
{
	fprintf(stderr, "mote: '%s' is not implemented yet\n", cmd_name(o->cmd));
	return EXIT_NOTYET;
}

int cmd_new(const struct opts *o) { return not_yet(o); }
int cmd_run(const struct opts *o) { return not_yet(o); }
int cmd_test(const struct opts *o) { return not_yet(o); }
int cmd_fmt(const struct opts *o) { return not_yet(o); }
int cmd_doc(const struct opts *o) { return not_yet(o); }
int cmd_bench(const struct opts *o) { return not_yet(o); }
int cmd_prof(const struct opts *o) { return not_yet(o); }
int cmd_flash(const struct opts *o) { return not_yet(o); }
int cmd_debug(const struct opts *o) { return not_yet(o); }
int cmd_sign(const struct opts *o) { return not_yet(o); }
int cmd_fuse(const struct opts *o) { return not_yet(o); }
int cmd_device(const struct opts *o) { return not_yet(o); }
int cmd_host(const struct opts *o) { return not_yet(o); }
int cmd_bindgen(const struct opts *o) { return not_yet(o); }
int cmd_lsp(const struct opts *o) { return not_yet(o); }

/* mote lex: one token per line, KIND text @line:col. NEWLINE prints its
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

/* mote parse: parses each file and prints it back as Mote source, or with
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

/* The standard library that ships with the binary: std/ beside it (a
 * build tree such as ./mote) or one level up (build-sh/mote), or
 * ../share/mote/std for an installed one. NULL if none is there. */
static const char *default_std(const char *argv0)
{
	static char found[4096];
	if (!argv0 || !strchr(argv0, '/'))
		return NULL;
	char *exe = realpath(argv0, NULL);
	if (!exe)
		return NULL;
	char *slash = strrchr(exe, '/');
	*slash = '\0';
	static const char *const rel[] = {"/std", "/../std", "/../share/mote/std"};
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
static int has_async_main(const struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++) {
		if (strcmp(p->mods[i]->name, "main") != 0)
			continue;
		for (uint32_t fi = 0; fi < p->mods[i]->nfiles; fi++) {
			const struct node *root = p->mods[i]->files[fi].root;
			for (uint32_t k = 0; root && k < root->n; k++) {
				const struct node *x = root->list[k];
				if (x->kind == N_FN && x->name && !strcmp(x->name, "main") &&
				    (x->flags & NF_ASYNC))
					return 1;
			}
		}
		return 0;
	}
	return 0;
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
				if (!strcmp(name, "exec.micro") && x->kind == N_FN && x->name &&
				    !strcmp(x->name, "main"))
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

/* The front end, as mote check runs it: loads the files named as the root
 * module plus every module they use (and with --target NAME the device
 * manifest hal.devices.NAME), resolves names, type-checks, infers roots,
 * runs the comptime interpreter (which writes mote.lock) and checks the
 * program against the device manifest. Each stage runs only if the one
 * before it reported nothing; dump turns on the --layout, --roots,
 * --comptime and --manifest dumps. Returns program_load()'s result in
 * *loaded, and 1 when every stage ran and reported nothing. */
static int front_end(const struct opts *o, struct program *p, int *loaded, int dump)
{
	const char *std = o->std ? o->std : getenv("MOTE_STD");
	if (!std || !*std)
		std = default_std(o->argv0);
	int rc = program_load(p, o->inputs, o->ninputs, std && *std ? std : NULL);
	int no_device = 0, ok = 0;
	*loaded = rc;
	if (rc == 0 && o->target) {
		char dotted[256];
		snprintf(dotted, sizeof dotted, "hal.devices.%s", o->target);
		no_device = strchr(o->target, '.') || strchr(o->target, '/') ||
			    !program_add_module(p, dotted);
		if (no_device)
			error_plain("no device manifest for target '%s': hal/devices/%s is not a module "
				    "of the standard library%s", o->target, o->target,
				    p->std ? "" : " (none was found: use --std DIR or MOTE_STD)");
	}
	/* async fn main on a part runs on the micro executor, std's
	 * exec.micro (docs/exec.md §1): it is loaded as if imported. */
	if (rc == 0 && !no_device && p->std && has_async_main(p) && has_device(p))
		program_add_module(p, "exec.micro");
	if (rc == 0 && !no_device && part_mismatch(p, o->target))
		no_device = 1;   /* nothing is resolved */
	/* A syntax error leaves the tree incomplete, so resolving would only
	 * add noise; import errors do not stop it. */
	if (rc == 0 && p->parse_errors == 0 && !no_device) {
		int before = diag_error_count();
		program_resolve(p);
		if (diag_error_count() == before && types_check(p, dump && o->layout, stdout) == 0 &&
		    roots_check(p, dump && o->roots, stdout) == 0) {
			struct comptime_opts co = {.dump = dump && o->comptime, .out = stdout};
			if (comptime_run(p, &co) == 0) {
				struct manifest_opts mo = {.target = o->target,
							   .dump = dump && o->manifest, .out = stdout};
				ok = manifest_check(p, &mo) == 0 && calls_check(p) == 0;
			}
		}
	}
	return ok;
}

/* mote check: the front end, without generating code. */
int cmd_check(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("check: no input files");
		return EXIT_USAGE;
	}
	struct program p;
	int rc;
	front_end(o, &p, &rc, 1);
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
					"checkfree", "flatten", "async", "inline"};
static int (*const ir_passes[])(struct ir_program *) = {
	NULL, pass_reach, pass_mono, pass_mconst, pass_checks, pass_checkfree, pass_flatten,
	pass_async, pass_inline,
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
		fprintf(stderr, "mote: internal error after IR stage '%s': %s\n", stage, msg);
		abort();
	}
}

/* Lowers the program and runs the stages up to and including stop, each
 * only if nothing before it reported an error, verifying after each with
 * verify. Stage 0 alone is task 11's eager lowering of everything; the
 * passes start from lowering on demand (docs/passes.md §1). */
static struct ir_program *pipeline(const struct opts *o, struct program *p, size_t stop,
				   int verify)
{
	if (stop == 0) {
		struct ir_program *ir = ir_lower(p);
		if (diag_error_count() == 0 && verify)
			verify_stage(ir, "lower");
		return ir;
	}
	struct ir_program *ir = ir_lower_start(p);
	ir->log = o->verbose ? stderr : NULL;
	for (size_t i = 1; i <= stop && diag_error_count() == 0; i++) {
		ir_passes[i](ir);
		ir->stage = ir_stages[i];
		if (diag_error_count() == 0 && verify)
			verify_stage(ir, ir_stages[i]);
	}
	return ir;
}

static int want_verify(const struct opts *o)
{
#ifdef MOTE_DEBUG
	(void)o;
	return 1;
#else
	return o->verify;
#endif
}

/* mote ir: the front end, then lowering and the whole-program passes,
 * printing the IR after the stage --after names (default: the last). The
 * verifier runs after every stage with --verify, and always in MOTE_DEBUG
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
	if (stop == NSTAGES) {
		char list[256] = "";
		for (size_t i = 0; i < NSTAGES; i++)
			snprintf(list + strlen(list), sizeof list - strlen(list), "%s%s", i ? ", " : "",
				 ir_stages[i]);
		error_plain("ir: unknown stage '%s' for --after; the stages are: %s", after, list);
		return EXIT_USAGE;
	}
	struct program p;
	int rc;
	if (front_end(o, &p, &rc, 0)) {
		struct ir_program *ir = pipeline(o, &p, stop, want_verify(o));
		fflush(stderr);
		if (diag_error_count() == 0)
			ir_print(stdout, ir);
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
 * simulator (--sim, mote sim PROG.mt) may let main return: the simulator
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
					 "is a compile error on a part; %s (an image for the simulator, mote sim "
					 "or --sim, may return)", async ? "async " : "",
					 r->kind == TY_UNIT ? "" : " ", r->kind == TY_UNIT ? "" : buf,
					 p->manifest->name, async ? "declare it 'async fn main()', which hands "
					 "over to the executor" : "declare it 'fn main() -> never' and end it "
					 "with a loop");
			}
		}
	}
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
	return avr_build(ir, p->opt ? p->opt - 1 : -1);
}

static int ends_with(const char *s, const char *suffix)
{
	size_t n = strlen(s), m = strlen(suffix);
	return n >= m && strcmp(s + n - m, suffix) == 0;
}

/* mote build: the Intel HEX image (and with --debug the write hook's side
 * table beside it), or with --asm the listing (docs/avr.md §11). */
int cmd_build(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("build: no input files");
		return EXIT_USAGE;
	}
	struct program p;
	int rc, bad_out = 0;
	if (front_end(o, &p, &rc, 0)) {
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
			const char *in = o->inputs[0], *slash = strrchr(in, '/');
			const char *base = slash ? slash + 1 : in;
			size_t n = strlen(base);
			if (ends_with(base, ".mt"))
				n -= 3;
			if (o->output)
				snprintf(path, sizeof path, "%s", o->output);
			else
				snprintf(path, sizeof path, "%.*s.hex", (int)n, base);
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
				/* doc.pdf: mote build "prints flash, static RAM,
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
		    strcmp(ir_stages[i], "inline"))
			continue;
		ir_passes[i](ir);
		ir->stage = ir_stages[i];
		if (diag_error_count() == 0 && verify)
			verify_stage(ir, ir_stages[i]);
	}
	fflush(stderr);
	if (diag_error_count() == 0)
		opt_why_inlined(ir, o->why, stdout);
}

/* mote size: the per-function and per-static byte table (docs/avr.md
 * §11), or the reports that need only the IR (docs/passes.md §7,
 * docs/async.md §11), after the passes up to checks (--why, --checks) or
 * up to async (--tasks); each report flag adds one. */
int cmd_size(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("size: no input files");
		return EXIT_USAGE;
	}
	struct program p;
	int rc;
	int table = !o->why && !o->checks && !o->tasks && !o->traps;
	if (front_end(o, &p, &rc, 0)) {
		if (table) {
			struct ir_program *ir = NULL;
			struct avr_image *img = backend(o, &p, &ir);
			if (img)
				avr_print_size(img, stdout);
			avr_free(img);
			ir_free(ir);
		} else {
			/* --traps: the blocks before async lowering replaces them,
			 * then the traps after it (docs/passes.md §7). */
			size_t stop = 0;
			while (strcmp(ir_stages[stop], o->tasks ? "async" : o->traps ? "flatten" : "checks"))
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

/* mote stack and mote timing (docs/stack.md): build, then print the
 * analysis the build made. mote timing takes an optional function name
 * (an input that is not a .mt file). */
static int analysis(const struct opts *o, int timing)
{
	const char *name = timing ? "timing" : "stack", *fn = NULL;
	struct opts d = *o;
	d.ninputs = 0;
	for (int k = 0; k < o->ninputs; k++) {
		if (timing && !fn && !ends_with(o->inputs[k], ".mt"))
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
		struct avr_image *img = backend(&d, &p, &ir);
		fflush(stderr);
		if (img && !timing)
			stack_print(img, stdout);
		if (img && timing && timing_print(img, fn, stdout) != 0)
			error_plain("timing: no function named '%s' in the image (a function the middle end "
				    "inlined everywhere has no code of its own: mote size --why %s)", fn, fn);
		avr_free(img);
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

/* ---- mote sim (docs/sim.md) ------------------------------------------------ */

/* The simulator's device table from the manifest (docs/sim.md §2). */
static int device_from_manifest(const struct manifest *m, struct sim_device *dev)
{
	int before = diag_error_count();
	if (strcmp(m->name, "attiny85") != 0) {
		error_plain("the simulator has no model of %s (it models the attiny85)", m->name);
		return -1;
	}
	sim_device_attiny85(dev);
	dev->clock_hz = m->clock_hz;
	dev->flash_size = m->flash.size;
	dev->sram_start = (uint16_t)m->sram.start;
	dev->sram_size = (uint16_t)m->sram.size;
	dev->reserved = m->reserved;
	dev->io_base = m->io_base;
	dev->io_bit_end = m->io_bit_end;
	dev->io_end = m->io_end;
	dev->reset_delay = 14 + m->clock_hz * 64 / 1000;
	if (!m->clock_hz || m->flash.size < 2 || (m->flash.size & (m->flash.size - 1)) ||
	    m->io_base != 0x20 || m->io_end != 0x60 || m->sram.start != m->io_end ||
	    m->sram.size == 0 || m->sram.start + m->sram.size > 0x10000 || m->reserved > 8 ||
	    m->reserved >= m->sram.size)
		error_plain("the %s manifest's memory map is not one the simulator models (a power-of-two "
			    "flash, I/O at 0x20..0x5f, SRAM right after it, at most 8 reserved bytes)",
			    m->name);
	for (int r = 0; r < SIM_REG__COUNT; r++) {
		const struct mf_reg *mr = manifest_reg(m, sim_reg_names[r]);
		if (!mr || mr->size != 1 || mr->addr < 0x20 || mr->addr >= 0x60)
			error_plain("the %s manifest has no one-byte I/O register %s, which the simulator "
				    "models", m->name, sim_reg_names[r]);
		else
			dev->reg[r] = mr->addr;
	}
	for (int v = 0; v < SIM_VEC__COUNT; v++) {
		int n = manifest_vector(m, sim_vec_names[v]);
		if (n < 0)
			error_plain("the %s manifest has no vector %s, which the simulator models", m->name,
				    sim_vec_names[v]);
		else
			dev->vec[v] = (uint8_t)n;
	}
	dev->npins = 0;
	for (uint32_t k = 0; k < m->npins; k++) {
		const struct mf_pin *p = &m->pins[k];
		if (p->port != 'B' || p->bit >= SIM_MAX_PINS) {
			error_plain("pin %s of the %s manifest is not on port B, the port the simulator "
				    "models", p->name, m->name);
			continue;
		}
		snprintf(dev->pin_names[p->bit], sizeof dev->pin_names[p->bit], "%s", p->name);
		if (p->bit + 1 > dev->npins)
			dev->npins = (uint8_t)(p->bit + 1);
	}
	const struct mf_irq *int0 = manifest_irq(m, "INT0");
	if (!int0 || int0->npins != 1 || m->pins[int0->pins[0]].port != 'B')
		error_plain("the %s manifest's INT0 senses no pin of port B", m->name);
	else
		dev->int0_pin = m->pins[int0->pins[0]].bit;
	dev->nunmodelled = 0;
	for (uint32_t k = 0; k < m->nregs; k++) {
		const struct mf_reg *mr = &m->regs[k];
		int known = 0;
		for (int r = 0; r < SIM_REG__COUNT; r++)
			known |= dev->reg[r] == mr->addr;
		if (known || mr->addr < 0x20 || mr->addr >= 0x60)
			continue;
		if (dev->nunmodelled == SIM_MAX_UNMODELLED) {
			error_plain("the %s manifest names more than SIM_MAX_UNMODELLED = %d registers the "
				    "simulator does not model", m->name, SIM_MAX_UNMODELLED);
			break;
		}
		snprintf(dev->unmodelled_name[dev->nunmodelled], sizeof dev->unmodelled_name[0], "%s",
			 mr->name);
		dev->unmodelled_addr[dev->nunmodelled++] = mr->addr;
	}
	return diag_error_count() == before ? 0 : -1;
}

/* Loads the target's manifest through the front end, with no program of
 * its own, as mote check --target does (docs/sim.md §2). */
static int sim_device_load(const struct opts *o, struct sim_device *dev)
{
	struct opts d = *o;
	d.ninputs = 0;
	d.target = o->target ? o->target : "attiny85";
	struct program p;
	int rc, res = -1;
	if (front_end(&d, &p, &rc, 0)) {
		if (p.manifest)
			res = device_from_manifest(p.manifest, dev);
		else
			error_plain("no device manifest for target '%s'", d.target);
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

/* Builds the program in the .mt files of o (target attiny85 unless given)
 * and loads its image and its write-hook side table into a new simulator
 * (docs/avr.md §11). Returns the simulator, or NULL after errors. */
/* What mote sim checks a run of a program it built against (docs/stack.md
 * §6): the stack bound and every part's cycles. */
struct sim_checks {
	uint64_t bound;
	uint32_t stack_top;
	uint32_t n;
	struct sim_sym *syms;     /* per part: address and name */
	uint64_t *best, *worst;
	uint8_t *status;
};

static struct sim *sim_build(const struct opts *o, const char *const *mts, int nmt, arena *a,
			     struct sim_checks *ck)
{
	struct opts d = *o;
	d.ninputs = 0;
	for (int k = 0; k < nmt; k++)
		d.inputs[d.ninputs++] = mts[k];
	if (!d.target)
		d.target = "attiny85";
	d.sim = 1;   /* main may return: the simulator stops at its break */
	struct program p;
	int rc;
	struct sim *s = NULL;
	if (front_end(&d, &p, &rc, 0)) {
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
			if (!o->regions) {
				char *text = NULL;
				size_t len = 0;
				FILE *f = open_memstream(&text, &len);
				if (f) {
					avr_write_regions(img, f);
					fclose(f);
					char name[4200];
					snprintf(name, sizeof name, "%.*s.regions",
						 (int)(strlen(mts[0]) - 3), mts[0]);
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
static void sim_check_analysis(struct sim *s, const struct sim_checks *ck, int profile)
{
	uint16_t low = sim_lowest_sp(s);
	uint64_t used = low == 0xFFFF || low >= ck->stack_top ? 0 : ck->stack_top - low;
	if (used > ck->bound)
		error_plain("the stack reached %" PRIu64 " bytes, more than the bound of %" PRIu64 " bytes "
			    "that mote stack computed", used, ck->bound);
	if (!profile)
		return;
	uint32_t exact = 0, differ = 0, range = 0, outside = 0;
	for (uint32_t i = 0; i < ck->n; i++) {
		uint64_t calls, lo, hi;
		if (ck->status[i] == STS_NORETURN || !sim_profile(s, ck->syms[i].addr, &calls, &lo, &hi))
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
		error_plain("%s took %" PRIu64 "..%" PRIu64 " cycles in the simulator, outside mote timing's "
			    "%" PRIu64 "..%s", ck->syms[i].name, lo, hi, ck->best[i], w);
	}
	printf("bound     stack %" PRIu64 " bytes (mote stack)\n", ck->bound);
	printf("timing    %" PRIu32 " exact as computed, %" PRIu32 " differ; %" PRIu32 " data-dependent "
	       "within their range, %" PRIu32 " outside\n", exact, differ, range, outside);
}

/* mote sim: runs an Intel HEX image, or a program it builds from .mt
 * files, on the simulator (docs/sim.md §9, docs/avr.md §11). */
int cmd_sim(const struct opts *o)
{
	const char *hex = NULL, *script = o->script;
	const char *mts[OPTS_MAX_INPUTS];
	int nmt = 0;
	for (int k = 0; k < o->ninputs; k++) {
		const char *in = o->inputs[k];
		if (ends_with(in, ".sim") && (!script || !strcmp(script, in))) {
			script = in;  /* positional, or the same file as --script */
		} else if (ends_with(in, ".mt") && !hex) {
			mts[nmt++] = in;
		} else if (ends_with(in, ".sim") || hex || nmt) {
			error_plain("sim: one image and at most one script, not '%s' too", in);
			diag_summary();
			return EXIT_USAGE;
		} else {
			hex = in;
		}
	}
	if (!hex && !nmt && !o->manifest) {
		error_plain("sim: no image given (an Intel HEX file, or a program's .mt files)");
		diag_summary();
		return EXIT_USAGE;
	}
	arena a = {0};
	struct sim *s = NULL;
	int rc = 0;
	struct sim_checks ck;
	memset(&ck, 0, sizeof ck);
	if (nmt && !o->manifest) {
		s = sim_build(o, mts, nmt, &a, &ck);
		if (!s) {
			arena_free(&a);
			fflush(stdout);
			diag_summary();
			return EXIT_ERRORS;
		}
	} else {
		struct sim_device dev;
		if (sim_device_load(o, &dev) != 0) {
			diag_summary();
			return EXIT_ERRORS;
		}
		if (o->manifest) {
			sim_device_print(stdout, &dev);
			return EXIT_OK;
		}
		s = sim_new(&a, &dev);
		rc = sim_load(s, hex, sim_load_hex);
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
			if (o->profile)
				sim_set_profile(s, ck.syms, ck.n);
			sim_run(s);
			fflush(stdout);
			sim_check(s);
			sim_report(s, stdout);
			if (ck.syms)
				sim_check_analysis(s, &ck, o->profile);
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
