#ifndef MOTE_DRIVER_H
#define MOTE_DRIVER_H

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
	CMD_CHECK,
	CMD_RUN,
	CMD_TEST,
	CMD_FMT,
	CMD_DOC,
	/* analysis */
	CMD_SIZE,
	CMD_STACK,
	CMD_TIMING,
	CMD_BENCH,
	CMD_PROF,
	/* hardware and images */
	CMD_SIM,
	CMD_FLASH,
	CMD_DEBUG,
	CMD_SIGN,
	CMD_FUSE,
	/* targets and interop */
	CMD_DEVICE,
	CMD_HOST,
	CMD_BINDGEN,
	CMD_LSP,
	/* compiler internals */
	CMD_LEX,
	CMD_PARSE,
	CMD_IR,
	CMD__COUNT
};

#define OPTS_MAX_INPUTS 64

struct opts {
	enum cmd cmd;
	const char *target;  /* --target NAME (a device), NULL if not given */
	const char *host;    /* --host NAME (an OS/ISA pair), NULL if not given */
	const char *output;  /* -o FILE, NULL if not given */
	const char *std;     /* --std DIR (standard library root), NULL if not given */
	const char *argv0;   /* how mote was invoked, to find the std beside it */
	int ast;             /* --ast: mote parse dumps the tree instead */
	int layout;          /* --layout: mote check prints struct and enum layouts */
	int roots;           /* --roots: mote check prints root summaries */
	int comptime;        /* --comptime: mote check prints comptime values */
	int manifest;        /* --manifest: mote check prints the device table */
	const char *after;   /* --after STAGE: mote ir prints the IR after it */
	int verify;          /* --verify: mote ir verifies after every stage */
	int verbose;         /* -v: the whole-program passes report what they did */
	const char *why;     /* --why FN: mote size prints the chain keeping FN alive */
	int checks;          /* --checks: mote size lists the checks that remain */
	int tasks;           /* --tasks: mote size prints the task table */
	int traps;           /* --traps: mote size lists every trap site */
	const char *script;  /* --script FILE: mote sim's script (docs/sim.md §9.1) */
	const char *until;   /* --until TIME: how long mote sim runs */
	const char *vcd;     /* --vcd FILE: mote sim writes the pin timeline ("-": stdout) */
	const char *regions; /* --regions FILE: mote sim's write-hook side table */
	int trace;           /* --trace: mote sim prints every instruction */
	int disasm;          /* --disasm: mote sim prints the image's disassembly */
	int debug;           /* --debug: mote build writes the write hook's side table */
	int asm_;            /* --asm: mote build prints the listing */
	int strict_timing;   /* --strict-timing: an ISR over its budget is an error */
	int profile;         /* --profile: mote sim times every call */
	int sim;             /* --sim (and mote sim PROG.mt): an image for the simulator, whose
				fn main may return (docs/avr.md §3) */
	int ninputs;
	const char *inputs[OPTS_MAX_INPUTS];
};

/* Name of a subcommand, and the reverse lookup (CMD_NONE if unknown). */
const char *cmd_name(enum cmd c);
enum cmd cmd_lookup(const char *name);

/* Runs the subcommand described by o; returns the process exit code. */
int driver_run(const struct opts *o);

/* Subcommands. Each returns a process exit code. */
int cmd_new(const struct opts *o);
int cmd_build(const struct opts *o);
int cmd_check(const struct opts *o);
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
int cmd_device(const struct opts *o);
int cmd_host(const struct opts *o);
int cmd_bindgen(const struct opts *o);
int cmd_lsp(const struct opts *o);
int cmd_lex(const struct opts *o);
int cmd_parse(const struct opts *o);
int cmd_ir(const struct opts *o);

#endif
