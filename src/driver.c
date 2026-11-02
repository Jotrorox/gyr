#include "driver.h"

#include <stdio.h>
#include <string.h>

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
int cmd_check(const struct opts *o) { return not_yet(o); }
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
int cmd_parse(const struct opts *o) { return not_yet(o); }
int cmd_ir(const struct opts *o) { return not_yet(o); }
