/* mote: command-line entry point. Parses argv into struct opts, then hands
 * off to driver_run(). Nothing else belongs here. */

#include "driver.h"
#include "rev.h"

#include <stdio.h>
#include <string.h>

static const char usage_text[] =
	"usage: mote <command> [options] [args...]\n"
	"\n"
	"project and build:\n"
	"  new      create a project skeleton (mote.toml, src/main.mt)\n"
	"  build    compile to an Intel HEX image (docs/avr.md)\n"
	"  check    type-check without generating code\n"
	"  run      build and run the host target\n"
	"  test     run #[test] functions (simulator, native, or --on-device)\n"
	"  fmt      format source files\n"
	"  doc      generate documentation\n"
	"\n"
	"analysis:\n"
	"  size     per-function and per-static size table (--why, --checks, --traps, --tasks)\n"
	"  stack    worst-case call-stack depth per entry point and the path to it\n"
	"  timing   cycle estimate of every function, or of one (mote timing FN FILE)\n"
	"  bench    run #[bench] functions with the cycle counter\n"
	"  prof     sample a running host program\n"
	"\n"
	"hardware and images:\n"
	"  sim      run on a model of the part\n"
	"  flash    program a device\n"
	"  debug    GDB/LLDB wrapper that knows ISRs, tasks and registers\n"
	"  sign     sign a host image (macOS, Windows)\n"
	"  fuse     burn one fuse or option byte (asks for confirmation)\n"
	"\n"
	"targets and interop:\n"
	"  device   add or list device manifests\n"
	"  host     add or list host manifests\n"
	"  bindgen  generate extern \"C\" declarations from a C header\n"
	"  lsp      language server\n"
	"\n"
	"compiler internals:\n"
	"  lex      print the token stream\n"
	"  parse    parse and print the source back (--ast: the tree)\n"
	"  ir       print the intermediate representation (docs/ir.md)\n"
	"\n"
	"options:\n"
	"  --target NAME   target device (e.g. attiny85)\n"
	"  --host NAME     target host (e.g. linux-x86_64)\n"
	"  -o FILE         output file\n"
	"  --std DIR       standard library root (default: $MOTE_STD, else\n"
	"                  the std/ beside or above the mote binary)\n"
	"  --ast           parse: print the syntax tree instead of source\n"
	"  --layout        check: print struct and enum layouts\n"
	"  --roots         check: print root summaries and instances\n"
	"  --comptime      check: print every constant and comptime value\n"
	"  --manifest      check, sim: print the target's device table\n"
	"  --after STAGE   ir: print the IR after STAGE: lower, reach, mono,\n"
	"                  mconst, checks, checkfree, flatten, async or inline\n"
	"                  (default: the last)\n"
	"  --verify        ir: run the IR verifier after every stage\n"
	"  -v, --verbose   ir, size: each whole-program pass says what it did\n"
	"  --why FN        size: print the call chain that keeps FN alive\n"
	"  --checks        size: list the bounds and overflow checks that remain\n"
	"  --traps         size: every trap site and .block(), and the totals per reason\n"
	"  --tasks         size: the state size and slots of every task\n"
	"  --script FILE   sim: the script that drives pins and states expectations\n"
	"  --until TIME    sim: run length (ns, us, ms, s or cycles; default 1s)\n"
	"  --vcd FILE      sim: write the pin timeline as a VCD file (- for stdout)\n"
	"  --trace         sim: print every instruction and event\n"
	"  --regions FILE  sim: the write hook's side table (default PROG.regions)\n"
	"  --disasm        sim: print the image's disassembly instead of running it\n"
	"  --profile       sim: time every call (and check mote timing's numbers)\n"
	"  --strict-timing an ISR over its cycle budget is an error, not a warning\n"
	"  --debug         build: also write the write hook's side table (.regions)\n"
	"  --asm           build: print the listing instead of writing the image\n"
	"  --sim           build, size, stack, timing: an image for the simulator,\n"
	"                  whose fn main may return (it stops at a break)\n"
	"  -h, --help      show this help\n"
	"  --version       show version\n";

static void usage(FILE *f)
{
	fputs(usage_text, f);
}

static int bad_usage(const char *what, const char *arg)
{
	fprintf(stderr, "mote: %s '%s'\n\n", what, arg);
	usage(stderr);
	return EXIT_USAGE;
}

/* Returns -1 on success, otherwise the exit code to stop with. */
static int parse_args(int argc, char **argv, struct opts *o)
{
	int only_files = 0;

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];

		if (!only_files && a[0] == '-' && a[1] != '\0') {
			if (strcmp(a, "--") == 0) {
				only_files = 1;
			} else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
				usage(stdout);
				return EXIT_OK;
			} else if (strcmp(a, "--version") == 0) {
				printf("mote %s (%s)\n", MOTE_VERSION, MOTE_REV);
				return EXIT_OK;
			} else if (strcmp(a, "--script") == 0 || strcmp(a, "--until") == 0 ||
				   strcmp(a, "--vcd") == 0 || strcmp(a, "--regions") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				const char **dst = a[2] == 's' ? &o->script
					: a[2] == 'u' ? &o->until
					: a[2] == 'v' ? &o->vcd : &o->regions;
				*dst = argv[++i];
			} else if (strcmp(a, "--trace") == 0) {
				o->trace = 1;
			} else if (strcmp(a, "--disasm") == 0) {
				o->disasm = 1;
			} else if (strcmp(a, "--debug") == 0) {
				o->debug = 1;
			} else if (strcmp(a, "--asm") == 0) {
				o->asm_ = 1;
			} else if (strcmp(a, "--strict-timing") == 0) {
				o->strict_timing = 1;
			} else if (strcmp(a, "--profile") == 0) {
				o->profile = 1;
			} else if (strcmp(a, "--sim") == 0) {
				o->sim = 1;
			} else if (strcmp(a, "--target") == 0 || strcmp(a, "--host") == 0 ||
				   strcmp(a, "--std") == 0 || strcmp(a, "-o") == 0 ||
				   strcmp(a, "--after") == 0 || strcmp(a, "--why") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				const char **dst = a[1] == 'o' ? &o->output
					: a[2] == 't' ? &o->target
					: a[2] == 'a' ? &o->after
					: a[2] == 'w' ? &o->why
					: a[2] == 's' ? &o->std : &o->host;
				*dst = argv[++i];
			} else if (strcmp(a, "--ast") == 0) {
				o->ast = 1;
			} else if (strcmp(a, "--layout") == 0) {
				o->layout = 1;
			} else if (strcmp(a, "--roots") == 0) {
				o->roots = 1;
			} else if (strcmp(a, "--comptime") == 0) {
				o->comptime = 1;
			} else if (strcmp(a, "--manifest") == 0) {
				o->manifest = 1;
			} else if (strcmp(a, "--verify") == 0) {
				o->verify = 1;
			} else if (strcmp(a, "-v") == 0 || strcmp(a, "--verbose") == 0) {
				o->verbose = 1;
			} else if (strcmp(a, "--checks") == 0) {
				o->checks = 1;
			} else if (strcmp(a, "--traps") == 0) {
				o->traps = 1;
			} else if (strcmp(a, "--tasks") == 0) {
				o->tasks = 1;
			} else if (strncmp(a, "--why=", 6) == 0) {
				o->why = a + 6;
			} else if (strncmp(a, "--after=", 8) == 0) {
				o->after = a + 8;
			} else if (strncmp(a, "--target=", 9) == 0) {
				o->target = a + 9;
			} else if (strncmp(a, "--host=", 7) == 0) {
				o->host = a + 7;
			} else if (strncmp(a, "--std=", 6) == 0) {
				o->std = a + 6;
			} else {
				return bad_usage("unknown option", a);
			}
		} else if (o->cmd == CMD_NONE) {
			o->cmd = cmd_lookup(a);
			if (o->cmd == CMD_NONE)
				return bad_usage("unknown command", a);
		} else {
			if (o->ninputs == OPTS_MAX_INPUTS)
				return bad_usage("too many input files at", a);
			o->inputs[o->ninputs++] = a;
		}
	}

	if (o->cmd == CMD_NONE) {
		usage(stderr);
		return EXIT_USAGE;
	}
	return -1;
}

int main(int argc, char **argv)
{
	struct opts o = {0};
	o.argv0 = argv[0];
	int rc = parse_args(argc, argv, &o);
	if (rc >= 0)
		return rc;
	return driver_run(&o);
}
