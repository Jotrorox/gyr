#define _XOPEN_SOURCE 700  /* realpath */

#include "driver.h"
#include "ast.h"
#include "comptime.h"
#include "diag.h"
#include "intern.h"
#include "lex.h"
#include "manifest.h"
#include "resolve.h"
#include "roots.h"
#include "types.h"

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
int cmd_build(const struct opts *o) { return not_yet(o); }
int cmd_run(const struct opts *o) { return not_yet(o); }
int cmd_test(const struct opts *o) { return not_yet(o); }
int cmd_fmt(const struct opts *o) { return not_yet(o); }
int cmd_doc(const struct opts *o) { return not_yet(o); }
int cmd_size(const struct opts *o) { return not_yet(o); }
int cmd_stack(const struct opts *o) { return not_yet(o); }
int cmd_timing(const struct opts *o) { return not_yet(o); }
int cmd_bench(const struct opts *o) { return not_yet(o); }
int cmd_prof(const struct opts *o) { return not_yet(o); }
int cmd_sim(const struct opts *o) { return not_yet(o); }
int cmd_flash(const struct opts *o) { return not_yet(o); }
int cmd_debug(const struct opts *o) { return not_yet(o); }
int cmd_sign(const struct opts *o) { return not_yet(o); }
int cmd_fuse(const struct opts *o) { return not_yet(o); }
int cmd_device(const struct opts *o) { return not_yet(o); }
int cmd_host(const struct opts *o) { return not_yet(o); }
int cmd_bindgen(const struct opts *o) { return not_yet(o); }
int cmd_lsp(const struct opts *o) { return not_yet(o); }
int cmd_ir(const struct opts *o) { return not_yet(o); }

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

/* mote check: loads the files named as the root module plus every module
 * they use (and with --target NAME the device manifest hal.devices.NAME),
 * resolves names, type-checks, infers roots, runs the comptime
 * interpreter (which writes mote.lock) and checks the program against
 * the device manifest. Each stage runs only if the one before it
 * reported nothing. */
int cmd_check(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("check: no input files");
		return EXIT_USAGE;
	}
	const char *std = o->std ? o->std : getenv("MOTE_STD");
	if (!std || !*std)
		std = default_std(o->argv0);
	struct program p;
	int rc = program_load(&p, o->inputs, o->ninputs, std && *std ? std : NULL);
	int no_device = 0;
	if (rc == 0 && o->target) {
		char dotted[256];
		snprintf(dotted, sizeof dotted, "hal.devices.%s", o->target);
		no_device = strchr(o->target, '.') || strchr(o->target, '/') ||
			    !program_add_module(&p, dotted);
		if (no_device)
			error_plain("no device manifest for target '%s': hal/devices/%s is not a module "
				    "of the standard library%s", o->target, o->target,
				    p.std ? "" : " (none was found: use --std DIR or MOTE_STD)");
	}
	/* A syntax error leaves the tree incomplete, so resolving would only
	 * add noise; import errors do not stop it. */
	if (rc == 0 && p.parse_errors == 0 && !no_device) {
		int before = diag_error_count();
		program_resolve(&p);
		if (diag_error_count() == before && types_check(&p, o->layout, stdout) == 0 &&
		    roots_check(&p, o->roots, stdout) == 0) {
			struct comptime_opts co = {.dump = o->comptime, .out = stdout};
			if (comptime_run(&p, &co) == 0) {
				struct manifest_opts mo = {.target = o->target, .dump = o->manifest,
							   .out = stdout};
				manifest_check(&p, &mo);
			}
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
