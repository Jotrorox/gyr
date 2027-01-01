/* gyr: command-line entry point. Parses argv into struct opts, then hands
 * off to driver_run(). Nothing else belongs here. */

#include "driver.h"
#include "fmt.h"
#include "rev.h"

#include <stdio.h>
#include <string.h>
#ifdef _WIN32
#include <fcntl.h>
#include <io.h>
#endif

static const char usage_text[] =
	"usage: gyr <command> [options] [args...]\n"
	"\n"
	"project and build:\n"
	"  new      create a project NAME with gyr.toml and src/main.gyr (--host or --target\n"
	"           writes its [target]; never overwrites)\n"
	"  build    compile: a device's image (Intel HEX, UF2 or ESP, with an ELF beside it),\n"
	"           or a host image (Mach-O, ELF, PE or WebAssembly, --lib for a library) (docs/targets.md)\n"
	"  package  build an Android APK, AAB or iOS IPA (docs/android.md, docs/ios.md)\n"
	"  check    type-check without generating code\n"
	"  run      build and run the host target\n"
	"  test     run #[test] functions in the simulator or on a host (including WASI)\n"
	"           (docs/toolchain.md)\n"
	"  fmt      format source files in place (--check: only say which)\n"
	"  lib      list, search TERM, info NAME, add/remove NAME..., tree, doctor,\n"
	"           matrix [NAME] [--targets all|LIST] [--compare REV] [--json]\n"
	"  api      snapshot [PATH...] or diff OLD NEW [--json] (Git revisions)\n"
	"  doc      document public declarations in files or directories (default: .)\n"
	"           in doc.html, or doc.md for Markdown (-o FILE, -o - for stdout)\n"
	"  clean    empty the project's build cache, .gyr/cache (or $GYR_CACHE); --prune: only\n"
	"           the entries past GYR_CACHE_MAX bytes or unused for GYR_CACHE_DAYS days\n"
	"  help     this text, or one command's (gyr help COMMAND, gyr COMMAND --help)\n"
	"\n"
	"analysis:\n"
	"  size     per-function and per-static size table (--why, --checks, --traps, --tasks, --events,\n"
	"           --stacks, --mpu, --driver NAME: a driver's bytes against its [size] budget)\n"
	"  stack    worst-case call-stack depth per entry point and the path to it\n"
	"  timing   cycle estimate of every function, or of one (gyr timing FN FILE)\n"
	"  bench    run #[bench] functions on a host's cycle counter: the median and\n"
	"           spread of each over [bench] runs (--runs N, --diff, --json;\n"
	"           docs/toolchain.md)\n"
	"  prof     sample a running host program\n"
	"  gpu      info | inspect TRACE [--headless PNG]   query the GPU or view a capture\n"
	"\n"
	"hardware and images:\n"
	"  sim      run on a model of the part\n"
	"  flash    program a device\n"
	"  debug    GDB/LLDB wrapper that knows ISRs, tasks and registers\n"
	"  sign     sign a host image (macOS, Windows)\n"
	"  fuse     an ESP part's eFuse read and decoded (--read, --table), and what a burn\n"
	"           would change (NAME[=VALUE]... --dry-run); nothing is burned (docs/targets.md)\n"
	"  crypto   SHA-256 of files, RSA-PSS signatures and Secure Boot V2 signature\n"
	"           blocks: sha256, key, sign, verify, block, dump-block (docs/stdlib.md)\n"
	"\n"
	"targets and interop:\n"
	"  device   add or list device manifests\n"
	"  android  doctor | devices   check Android tools or list phones and emulators\n"
	"  host     add or list host manifests\n"
	"  bindgen  generate extern \"C\" declarations from a C header\n"
	"  lsp      language server\n"
	"\n"
	"compiler internals:\n"
	"  lex      print the token stream\n"
	"  parse    parse and print the source back (--ast: the tree)\n"
	"  ir       print the intermediate representation (docs/toolchain.md)\n"
	"  cparse   print the declarations, constants and layouts of C headers\n"
	"           (docs/toolchain.md; -I DIR, -D NAME[=V], --abi NAME, -E, --skipped,\n"
	"           --asserts, --deps: the files read, -v: the bundled headers' too)\n"
	"  link     print an archive's or object's members, sections, symbols and\n"
	"           relocations (--dump), or link C objects at given addresses (--isa\n"
	"           thumb|rv32|rv32e, --flash, --data, --bss ADDR, --want SYM, --define\n"
	"           SYM=ADDR, --map, -o OUT.hex; docs/toolchain.md)\n"
	"\n";

/* The options, apart: one literal of it all is longer than C11 promises. */
static const char usage_opts[] =
	"options:\n"
	"  --target NAME   device, android, android-x86_64, ios-aarch64, ios-sim-aarch64, wasm32[-wasi]\n"
	"  --host NAME     target host (linux-aarch64, wasm32, wasm32-wasi, native, ...)\n"
	"                  (test: --until is each test's wall-clock limit, default 10s;\n"
	"                  bench: each run's, default 60s)\n"
	"  --filter NAME   test: run only tests whose name exactly matches NAME\n"
	"  --affected      test: skip unchanged tests that passed with --affected\n"
	"  --runs N        bench: runs (default: [bench] runs or 5)\n"
	"  --diff          bench: compare medians\n"
	"  --check-regression PCT  bench: gate against last run (5+ runs)\n"
	"  --json          bench, doc, api, lib, size --lib: machine-readable output\n"
	"  --source S      prof: timer (SIGPROF) or perf (Linux's perf_event_open)\n"
	"  --event E       prof --source perf: cycles or cpu-clock (default: cycles,\n"
	"                  else cpu-clock)\n"
	"  --rate HZ       prof: samples a second of CPU, 100 to 4000 (default 1000)\n"
	"  --flame         prof: the folded stacks (with -o FILE: into FILE)\n"
	"  --raw           prof: the image's sample lines, unattributed\n"
	"  --samples FILE  prof: attribute FILE's sample lines instead of running\n"
	"  --prof          build: a profiling image (host), its samples on stderr\n"
	"  --statics      run: print the statics' bytes when main returns or a trap\n"
	"                  ends the program (docs/targets.md)\n"
	"  --watch         run, test: rerun on input changes (test uses --affected)\n"
	"  --exec E        the executor of async fn main: full or micro (default: [std]\n"
	"                  exec of gyr.toml, else the part's); N=full or N=micro:\n"
	"                  the executor of core N's block (default: [core.N] exec,\n"
	"                  else the image's)\n"
	"  --wake W        a host's wake source: io_uring, epoll or kqueue, one its\n"
	"                  manifest lists (default: [target] wake, else its first)\n"
	"  --shader-engine E  a host's shader engine: msl, spirv or cpu_lanes, one its\n"
	"                  manifest lists (default: [shader] engine, else its first)\n"
	"  -o FILE         output file (fmt: - prints the one file given)\n"
	"  --std DIR       standard library root (default: $GYR_STD, else\n"
	"                  the std/ beside or above the gyr binary)\n"
	"  --ast           parse: print the syntax tree instead of source\n"
	"  --layout        check: print struct and enum layouts\n"
	"  --roots         check: print root summaries and instances\n"
	"  --comptime      check: print every constant and comptime value\n"
	"  --pins          check: print pin assignments and unclaimed pins\n"
	"  --manifest      check, sim: print the target's device table\n"
	"  --logs          check: log table. Android run: live app logs\n"
	"  --device NAME   Android run: adb serial or avd:NAME\n"
	"  --programs      check: print each program block's header and sequence AST\n"
	"  --shaders       check: print each shader's bindings, types and lane AST\n"
	"  --cores         check: print each core's program and the statics it reaches\n"
	"  --deps          check: print the resolved dependency table ([deps])\n"
	"  --locked        refuse a dependency that gyr.lock does not record\n"
	"  --cache         print what the cache under .gyr/cache gave each module\n"
	"  --no-cache      neither read nor write the cache (docs/toolchain.md)\n"
	"  --after STAGE   ir: print the IR after STAGE: lower, reach, mono,\n"
	"                  mconst, checks, checkfree, flatten, async, inline (default)\n"
	"                  or speed (with --release)\n"
	"  --verify        ir: run the IR verifier after every stage\n"
	"  -v, --verbose   ir, size: each whole-program pass says what it did\n"
	"  --why FN        size: print the call chain that keeps FN alive\n"
	"  --checks        size: list the bounds and overflow checks that remain\n"
	"  --traps         size: every trap site and .block(), and the totals per reason\n"
	"  --tasks         size: the state size and slots of every task\n"
	"  --events        size: each task's events, as the two-waiters check sees them\n"
	"  --stacks        size: each data stack, proven or checked, and its arrays\n"
	"  --unsafe        size: every extern \"C\" declaration, callback, pointer that\n"
	"                  crosses and linked C object (docs/toolchain.md)\n"
	;

// And the simulator's, the builder's and the flasher's.
static const char usage_opts2[] =
	"  --script FILE   sim: the script that drives pins and states expectations\n"
	"  --until TIME    sim: run length (ns, us, ms, s or cycles; default 1s);\n"
	"                  test: each test's limit (default 1s); flash --monitor:\n"
	"                  stop after TIME (ns, us, ms, s or min)\n"
	"  --vcd FILE      sim: write the pin timeline as a VCD file (- for stdout)\n"
	"  --trace         sim: print every instruction and event\n"
	"  --regions FILE  sim: the write hook's side table (default PROG.regions)\n"
	"  --net HOST      sim: the network device's host, fd:N or tap:NAME (Linux)\n"
	"  --disasm        sim: print the image's disassembly instead of running it\n"
	"  --profile       sim: time every call (and check gyr timing's numbers);\n"
	"                  lsp: each check's time and peak RSS on stderr\n"
	"  --xip           sim --profile: also count the calls checked against the XIP\n"
	"                  bound (worst + XIP miss cost) with the cache's misses\n"
	"  --bootloader B  sim: none (start the image from reset) or micronucleus\n"
	"                  (behind the bootloader's model; default: the image's)\n"
	"  --log FILE      sim: save decoded monitor output\n"
	"  --capture FILE  sim: save raw UART or console bytes\n"
	"  --frames        sim, flash --monitor: decode std.bytes frames (COBS, CRC-8)\n"
	"                  from the console or UART\n"
	"  --machine FILE  sim: run the Cortex-M simulator on this machine record\n"
	"  --strict-timing an ISR over its cycle budget is an error, not a warning\n"
	"  --strict-events a wait the two-waiters check cannot follow is an error\n"
	"  --debug         build: include Wasm names or the write hook table (.regions)\n"
	"  --asm           build: print the listing (WAT on WebAssembly)\n"
	"  --strip         build, flash: omit Wasm names or the sidecar PROG.elf\n"
	"  --map           build, link: print the link map of the C objects\n"
	"  --dump          debug: decode an ELF file (or a program's) and check its\n"
	"                  line table; --line FILE:LINE: only that line's addresses\n"
	"  --decode        debug: decode REGISTER=VALUE arguments by field\n"
	"  --regs D        debug: print the register helper for gdb or lldb\n"
	"  --debugger D    debug: gdb, lldb or a path (default: $GYR_GDB, $GYR_LLDB,\n"
	"                  else the first gdb or lldb found)\n"
	"  --connect H:P   debug: the gdb server to debug through (default: [debug]\n"
	"                  target of gyr.toml); --sim: the simulator's\n"
	"  --gdb PORT      sim: serve the GDB protocol on localhost:PORT (0: any)\n"
	"  --sim           build, size, stack, timing: an image for the simulator,\n"
	"                  whose fn main may return (it stops at a break)\n"
	"  --port PATH     flash: the serial port (default: $GYR_PORT)\n"
	"  --programmer P  flash: stk500v1 (ArduinoISP), micronucleus (through\n"
	"                  avrdude), uf2 (a copy to the boot ROM's USB drive) or\n"
	"                  cmsis-dap (a debug probe over SWD), esp (an ESP part's ROM\n"
	"                  loader over its serial port, docs/targets.md);\n"
	"                  default: [flash] programmer of gyr.toml, else the part's\n"
	"  --drive PATH    flash: the boot ROM's USB drive (default: $GYR_DRIVE,\n"
	"                  else the volume found where the system mounts it)\n"
	"  --probe PATH    flash, debug: the CMSIS-DAP probe (default: $GYR_PROBE, else\n"
	"                  the one found in /sys/class/hidraw, Linux)\n"
	"  --dry-run       flash, fuse: say what would be written, write nothing\n"
	"  --monitor       flash: decode the deferred log from the port (after\n"
	"                  writing; alone with a .fmt or .hex, or after --dry-run)\n"
	"  --baud N        flash --monitor: the rate when the log table names none\n"
	"  --key FILE      crypto: the RSA key, PEM (sign, block: private; verify: either)\n"
	"  --salt HEX      crypto sign, block: the PSS salt, 32 bytes (default: random)\n"
	"  --secure        build, flash: sign ESP images for Secure Boot V2 with --key\n"
	"                  (or [secure] key of gyr.toml); nothing is fused (docs/targets.md)\n"
	"  --on-device     test: run on hardware (not in Phase 1: the simulator runs them)\n"
	"  --check         fmt: change nothing; name each file that is not formatted\n"
	"  -h, --help      show this help\n"
	"  --version       show version\n";

/* More size options, then shaders, doc, clean and fuse. */
static const char usage_opts3[] =
	"  --release       optimize for speed and require a release key for Android package\n"
	"  -O0, -O1, -Os   host debug, default or size profile (-O is -O1, -Oz is -Os)\n"
	"  --no-simd       wasm32, wasm32-wasi: scalar code for engines without simd128\n"
	"  --import-memory build, size: import env.memory from a Wasm embedder\n"
	"  --initial-pages N  build, size, run, test, bench: initial Wasm memory (64 KiB pages)\n"
	"  --max-pages N   build, size, run, test, bench: limit Wasm memory growth to N pages\n"
	"  --wasi-dir MAP  run, test, bench, lib matrix: preopen PATH or PATH::GUEST (repeatable)\n"
	"  --wasi-env VAR  run, test, bench, lib matrix: pass NAME=VALUE to WASI (repeatable)\n"
	"  --bundle        build: package a desktop, Android or iOS app and its assets (-o PATH)\n"
	"  --template NAME new: desktop, game2d, mobile, mobile-gui or gui (Android and iOS)\n"
	"  --accel         size: what each accelerated trait resolved to, and its bytes\n"
	"  --mpu           size: the guards' region table and the MPU's registers\n"
	"  --driver NAME   size: build a driver's examples for each part of its [size]\n"
	"                  table and check its bytes against the budget\n"
	"  --emit-shaders DIR  check: export reloadable shaders into an existing directory\n"
	"  --gpu-debug     run, build: diagnose invalid GPU operations\n"
	"  --native-symbols  package: save Android symbols (automatic with --release)\n"
	"  --format F      package: apk (default) or aab on Android. doc: html, md or json\n"
	"  --all           doc: index installed std and lib together\n"
	"  --test          doc: run complete Gyr examples in comments and README.md\n"
	"  --check         doc: report missing public documentation\n"
	"  --lib NAME      size: measure the bundled package test image\n"
	"  --targets LIST  lib matrix: comma-separated targets or all\n"
	"  --compare REV   bench, size --lib, lib matrix: compare with a Git revision\n"
	"  --private       doc: include private declarations and fields\n"
	"  --prune         clean: remove only what the cache's size and age limits\n"
	"                  do not keep\n"
	"  --read          fuse: read the eFuse through the ROM loader and decode it\n"
	"  --table         fuse: print the manifest's eFuse table\n"
	"  --from DUMP     fuse: the eFuse from a dump (-o DUMP of --read), not a board\n"
	"  --block NAME    fuse secure_boot_digestN: the key block (default: the first free)\n";

static void usage(FILE *f)
{
	fputs(usage_text, f);
	fputs(usage_opts, f);
	fputs(usage_opts3, f);
	fputs(usage_opts2, f);
}

/* ---- one command's help: gyr help NAME, gyr NAME --help ---- */

/* The line of text at *p (up to its newline), its length in *n; *p moves
 * past it. 0 at the end. */
static int next_line(const char **p, const char **line, size_t *n)
{
	if (!**p)
		return 0;
	const char *e = strchr(*p, '\n');
	if (!e)
		e = *p + strlen(*p);
	*line = *p;
	*n = (size_t)(e - *p);
	*p = *e ? e + 1 : e;
	return 1;
}

static int is_word(char c)
{
	return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
}

/* Does the text [s, s + n) name the command NAME as one an option is for:
 * NAME as a word, then words, commas, spaces and options up to a ':'
 * ("build, flash: ...", "flash --monitor: ...", "(test: ...")? With
 * at_start, only at the text's beginning. */
static int names_cmd(const char *s, size_t n, const char *name, int at_start)
{
	size_t k = strlen(name);
	for (size_t i = 0; i + k <= n; i++) {
		if (at_start && i > 0)
			return 0;
		if ((i > 0 && is_word(s[i - 1])) || memcmp(s + i, name, k) != 0)
			continue;
		size_t j = i + k;
		if (j < n && is_word(s[j]))
			continue;
		while (j < n && (is_word(s[j]) || (s[j] >= 'A' && s[j] <= 'Z') || s[j] == ' ' ||
				  s[j] == ',' || s[j] == '-'))
			j++;
		if (j < n && s[j] == ':')
			return 1;
	}
	return 0;
}

/* Does the text start with the name of a command an option is for? */
static int names_any_cmd(const char *s, size_t n)
{
	const char *p = usage_text, *line;
	size_t ln;
	while (next_line(&p, &line, &ln)) {
		if (ln < 3 || line[0] != ' ' || line[1] != ' ' || !is_word(line[2]))
			continue;
		char name[16];
		size_t k = 0;
		while (k + 2 < ln && k < sizeof name - 1 && is_word(line[2 + k]))
			k++;
		memcpy(name, line + 2, k);
		name[k] = '\0';
		if (names_cmd(s, n, name, 1))
			return 1;
	}
	return 0;
}

/* The description of an option's first line: past the option, its long
 * form (-h, --help) and its argument (an upper-case word: FILE, H:P). */
static size_t desc_start(const char *line, size_t n)
{
	size_t i = 2;
	while (i < n && line[i] != ' ')
		i++;
	if (i + 2 < n && line[i - 1] == ',' && line[i + 1] == '-')
		for (i++; i < n && line[i] != ' '; i++)
			;
	while (i < n && line[i] == ' ')
		i++;
	if (i < n && line[i] >= 'A' && line[i] <= 'Z') {
		size_t j = i;
		while (j < n && line[j] != ' ')
			j++;
		if (j + 1 < n && line[j + 1] == ' ') /* "E  a host's" */
			i = j;
		else if (j < n) {
			size_t w = i;
			int upper = 1;
			for (; w < j; w++)
				if (line[w] >= 'a' && line[w] <= 'z')
					upper = 0;
			if (upper)
				i = j;
		}
		while (i < n && line[i] == ' ')
			i++;
	}
	return i;
}

/* The options of one block that apply to NAME: those for no command in
 * particular, and those whose text names it. An option is its first line
 * and the deeper-indented lines after it. */
static void usage_opts_for(FILE *f, const char *opts, const char *name)
{
	const char *p = opts, *line, *entry = NULL;
	size_t ln, elen = 0;
	for (;;) {
		int more = next_line(&p, &line, &ln);
		if (!more || (ln > 2 && line[2] == '-')) {
			if (entry) {
				size_t d = desc_start(entry, elen);
				if (!names_any_cmd(entry + d, elen - d) ||
				    names_cmd(entry, elen, name, 0)) {
					fwrite(entry, 1, elen, f);
				}
			}
			if (!more)
				break;
			entry = line;
			elen = ln + 1;
		} else if (entry) {
			elen = (size_t)(line + ln + 1 - entry);
		}
	}
}

static void usage_cmd(FILE *f, const char *name)
{
	fprintf(f, "usage: gyr %s [options] [args...]\n\n", name);
	const char *p = usage_text, *line;
	size_t ln;
	int in = 0;
	size_t k = strlen(name);
	while (next_line(&p, &line, &ln)) {
		if (ln > k + 2 && line[0] == ' ' && line[1] == ' ' && is_word(line[2]))
			in = memcmp(line + 2, name, k) == 0 && line[2 + k] == ' ';
		else if (ln < 3 || line[2] != ' ')
			in = 0;
		if (in)
			fprintf(f, "%.*s\n", (int)ln, line);
	}
	fputs("\noptions:\n", f);
	usage_opts_for(f, usage_opts + strlen("options:\n"), name);
	usage_opts_for(f, usage_opts3, name);
	usage_opts_for(f, usage_opts2, name);
	fputs("\ngyr help: every command and option\n", f);
}

static int bad_usage(const char *what, const char *arg)
{
	fprintf(stderr, "gyr: %s '%s'\n\n", what, arg);
	usage(stderr);
	return EXIT_USAGE;
}

/* Is the --host at argv[i] bare, the machine gyr runs on: the last
 * argument, or followed by an option or by what a host's name never holds,
 * a '.' or '/' (gyr test --host ., gyr run --host x.gyr)? Anything else is
 * the host's name, even where a directory has it (gyr test --host tests
 * names a host). */
static int bare_host(int argc, char **argv, int i)
{
	if (i + 1 >= argc)
		return 1;
	const char *v = argv[i + 1];
	return v[0] == '-' || strchr(v, '.') || strchr(v, '/');
}

/* wasm32 has 2^16 addressable 64 KiB pages. Zero means unspecified. */
static int wasm_pages(const char *s)
{
	int n = 0;
	for (; *s; s++) {
		if (*s < '0' || *s > '9')
			return 0;
		n = n * 10 + (*s - '0');
		if (n > 65536)
			return 0;
	}
	return n;
}

/* Returns -1 on success, otherwise the exit code to stop with. */
static int parse_args(int argc, char **argv, struct opts *o, arena *paths)
{
	int only_files = 0;

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];

		/* Once the inspector has its trace, pass its output option through. */
		if (o->cmd == CMD_GPU && o->ninputs == 2 && !strcmp(o->inputs[0], "inspect") &&
		    !strcmp(a, "--headless"))
			only_files = 1;
		if (!only_files && a[0] == '-' && a[1] != '\0') {
			if (strcmp(a, "--") == 0) {
				only_files = 1;
				o->dashdash = o->ninputs + 1;
			} else if (strcmp(a, "-h") == 0 || strcmp(a, "--help") == 0) {
				if (o->cmd != CMD_NONE)
					usage_cmd(stdout, cmd_name(o->cmd));
				else
					usage(stdout);
				return EXIT_OK;
			} else if (strcmp(a, "--version") == 0) {
				printf("gyr %s (%s)\nlog decoder: %s\n", GYR_VERSION, GYR_REV,
				       fmt_decoder_impl());
				return EXIT_OK;
			} else if (strcmp(a, "--script") == 0 || strcmp(a, "--until") == 0 ||
				   strcmp(a, "--vcd") == 0 || strcmp(a, "--regions") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				const char **dst = a[2] == 's' ? &o->script
					: a[2] == 'u' ? &o->until
					: a[2] == 'v' ? &o->vcd : &o->regions;
				*dst = argv[++i];
			} else if (strcmp(a, "--rom") == 0) {   /* docs/sim_esp.md §14 */
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->rom = argv[++i];
			} else if (a[1] == 'I' || a[1] == 'D') {   /* docs/cparse.md §7 */
				const char *v = a[2] ? a + 2 : i + 1 < argc ? argv[++i] : NULL;
				int *n = a[1] == 'I' ? &o->nc_dirs : &o->nc_defs;
				if (!v || !*v)
					return bad_usage("missing argument for option", a);
				if (*n == OPTS_MAX_C)
					return bad_usage("more than OPTS_MAX_C = 128 of option", a);
				(a[1] == 'I' ? o->c_dirs : o->c_defs)[(*n)++] = v;
			} else if (strcmp(a, "-E") == 0) {
				o->pp_only = 1;
			} else if (strcmp(a, "--skipped") == 0) {
				o->skipped = 1;
			} else if (strcmp(a, "--asserts") == 0) {
				o->asserts = 1;
			} else if (strcmp(a, "--report") == 0) {   /* docs/bindgen.md §2 */
				o->report = 1;
			} else if (strcmp(a, "--abi") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->abi = argv[++i];
			} else if (strcmp(a, "--trace") == 0) {
				o->trace = 1;
			} else if (strcmp(a, "--disasm") == 0) {
				o->disasm = 1;
			} else if (strcmp(a, "--debug") == 0) {
				o->debug = 1;
			} else if (strcmp(a, "--asm") == 0) {
				o->asm_ = 1;
			} else if (strcmp(a, "--strip") == 0) {
				o->strip = 1;
			} else if (strcmp(a, "--dump") == 0) {
				o->dump = 1;
			} else if (strcmp(a, "--decode") == 0) {
				o->decode = 1;
			} else if (strcmp(a, "--line") == 0 || strcmp(a, "--regs") == 0 ||
				   strcmp(a, "--debugger") == 0 || strcmp(a, "--connect") == 0 ||
				   strcmp(a, "--gdb") == 0) {   /* docs/debug.md §7, §9 */
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				const char **dst = a[2] == 'l' ? &o->line : a[2] == 'r' ? &o->regs
					: a[2] == 'c' ? &o->connect : a[3] == 'e' ? &o->debugger : &o->gdb;
				*dst = argv[++i];
			} else if (strcmp(a, "--net") == 0) {   /* docs/sim_net.md §3, §4 */
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->net = argv[++i];
			} else if (strcmp(a, "--strict-timing") == 0) {
				o->strict_timing = 1;
			} else if (strcmp(a, "--strict-events") == 0) {
				o->strict_events = 1;
			} else if (strcmp(a, "--profile") == 0) {
				o->profile = 1;
			} else if (strcmp(a, "--xip") == 0) {
				o->xip = 1;
			} else if (strcmp(a, "--frames") == 0) {
				o->frames = 1;
			} else if (strcmp(a, "--sim") == 0) {
				o->sim = 1;
			} else if (strcmp(a, "--dry-run") == 0) {
				o->dry_run = 1;
			} else if (strcmp(a, "--monitor") == 0) {
				o->monitor = 1;
			} else if (strcmp(a, "--on-device") == 0) {
				o->on_device = 1;
			} else if (strcmp(a, "--deps") == 0) {
				o->deps = 1;
			} else if (strcmp(a, "--locked") == 0) {
				o->locked = 1;
			} else if (strcmp(a, "--cache") == 0) {   /* docs/cache.md §6 */
				o->cache = 1;
			} else if (strcmp(a, "--no-cache") == 0) {
				o->no_cache = 1;
			} else if (strcmp(a, "--prune") == 0) {
				o->prune = 1;
			} else if (strcmp(a, "--secure") == 0) {   /* docs/esp.md §13 */
				o->secure = 1;
			} else if (strcmp(a, "--read") == 0) {   /* docs/esp.md §14 */
				o->fuse_read = 1;
			} else if (strcmp(a, "--table") == 0) {
				o->fuse_table = 1;
			} else if (strcmp(a, "--from") == 0 || strcmp(a, "--block") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				*(a[2] == 'f' ? &o->from : &o->block) = argv[++i];
			} else if (!strcmp(a, "--native-symbols") && o->cmd == CMD_PACKAGE) {
				o->native_symbols = 1;
			} else if (strcmp(a, "--format") == 0) {
				if (o->format)
					return bad_usage("duplicate option", "--format");
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->format = argv[++i];
			} else if (strncmp(a, "--format=", 9) == 0) {
				if (o->format)
					return bad_usage("duplicate option", "--format");
				o->format = a + 9;
			} else if (!strcmp(a, "--all") && o->cmd == CMD_DOC) {
				o->doc_all = 1;
			} else if (!strcmp(a, "--test") && o->cmd == CMD_DOC) {
				o->doc_test = 1;
			} else if ((!strcmp(a, "--targets") && o->cmd == CMD_LIB) ||
				   (!strcmp(a, "--compare") && (o->cmd == CMD_BENCH || o->cmd == CMD_SIZE ||
							       o->cmd == CMD_LIB))) {
				if (++i == argc || !*argv[i])
					return bad_usage("missing argument for option", a);
				*(a[2] == 't' ? &o->targets : &o->compare) = argv[i];
			} else if (strcmp(a, "--private") == 0) {
				o->doc_private = 1;
			} else if (strcmp(a, "--check") == 0) {
				o->fmt_check = 1;
			} else if (strcmp(a, "--driver") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->driver = argv[++i];
			} else if (strcmp(a, "--key") == 0 || strcmp(a, "--salt") == 0) {
				if (i + 1 >= argc)   /* docs/crypto.md §8 */
					return bad_usage("missing argument for option", a);
				*(a[2] == 'k' ? &o->key : &o->salt) = argv[++i];
			} else if (strcmp(a, "--machine") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->machine = argv[++i];
			} else if (strcmp(a, "--probe") == 0) {   /* docs/flash.md §10.1 */
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->probe = argv[++i];
			} else if (strcmp(a, "--wake") == 0) {   /* docs/os.md §3.4 */
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->wake = argv[++i];
			} else if (strcmp(a, "--shader-engine") == 0) {   /* docs/shader.md §11.1 */
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->shader_engine = argv[++i];
			} else if (strcmp(a, "--drive") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->drive = argv[++i];
			} else if (strcmp(a, "--exec") == 0) {   /* docs/exec.md §14.1 */
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				a = argv[++i];
				/* --exec N=full|micro: core N's block (docs/cores.md §2) */
				int *dst = &o->exec;
				const char *v = a;
				const char *eq = strchr(a, '=');
				if (a[0] >= '1' && a[0] <= '3' && a[1] == '=') {
					dst = &o->core_exec[a[0] - '0'];
					v = a + 2;
				} else if (eq && eq > a && eq - a < 16 && o->nexec_named < 3) {
					/* --exec NAME=…: a core of a part that names its cores
					 * (docs/cores.md §2), resolved once the manifest is read */
					int k = o->nexec_named++;
					snprintf(o->exec_named[k], sizeof o->exec_named[k], "%.*s", (int)(eq - a), a);
					dst = &o->exec_named_v[k];
					v = eq + 1;
				}
				if (strcmp(v, "full") && strcmp(v, "micro"))
					return bad_usage("--exec takes full or micro, or N=full or N=micro "
							 "for the block of core N (1 to 3) or of the core a part "
							 "names N, not", a);
				*dst = v[0] == 'f' ? 2 : 1;
			} else if (strcmp(a, "--bootloader") == 0 || strcmp(a, "--log") == 0 ||
				   strcmp(a, "--capture") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				*(a[2] == 'b' ? &o->bootloader : a[2] == 'c' ? &o->capture : &o->log) = argv[++i];
			} else if (strcmp(a, "--port") == 0 || strcmp(a, "--programmer") == 0 ||
				   strcmp(a, "--baud") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				const char **dst = a[2] == 'b' ? &o->baud : a[5] == 't' ? &o->port
					: &o->programmer;
				*dst = argv[++i];
			} else if (strcmp(a, "--host") == 0 && bare_host(argc, argv, i)) {
				o->host = "native";   /* the machine gyr runs on */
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
			} else if (strcmp(a, "--pins") == 0) {
				o->pins = 1;
			} else if (strcmp(a, "--affected") == 0) {
				o->affected = 1;
			} else if (strcmp(a, "--filter") == 0) {
				if (i + 1 >= argc || !argv[i + 1][0])
					return bad_usage("missing argument for option", a);
				o->test_filter = argv[++i];
			} else if (strcmp(a, "--manifest") == 0) {
				o->manifest = 1;
			} else if (strcmp(a, "--device") == 0) {
				if (i + 1 >= argc || !argv[i + 1][0] || o->cmd != CMD_RUN || o->android_device)
					return bad_usage("expected run --device SERIAL or avd:NAME", a);
				o->android_device = argv[++i];
			} else if (strcmp(a, "--logs") == 0) {
				o->logs = 1;
			} else if (strcmp(a, "--programs") == 0) {
				o->programs = 1;
			} else if (strcmp(a, "--emit-shaders") == 0) {
				if (i + 1 >= argc || !argv[i + 1][0])
					return bad_usage("missing argument for option", a);
				o->emit_shaders = argv[++i];
			} else if (strcmp(a, "--shaders") == 0) {
				o->shaders = 1;
			} else if (strcmp(a, "--cores") == 0) {
				o->cores = 1;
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
			} else if (strcmp(a, "--events") == 0) {   /* docs/exec.md §14.6 */
				o->events = 1;
			} else if (strcmp(a, "--stacks") == 0) {
				o->stacks = 1;
			} else if (strcmp(a, "--map") == 0) {   /* docs/link.md §8 */
				o->map = 1;
			} else if (strcmp(a, "--lib") == 0) {   /* docs/export.md §2 */
				o->lib = 1;
			} else if (strcmp(a, "--unsafe") == 0) {   /* docs/cabi.md §8 */
				o->unsafe = 1;
			} else if (strcmp(a, "--isa") == 0 || strcmp(a, "--flash") == 0 ||
				   strcmp(a, "--data") == 0 || strcmp(a, "--bss") == 0 ||
				   strcmp(a, "--want") == 0 || strcmp(a, "--define") == 0 ||
				   strcmp(a, "--word") == 0 || strcmp(a, "--ram-section") == 0 ||
				   strcmp(a, "--symbols") == 0 || strcmp(a, "--heap") == 0 ||
				   strcmp(a, "--flash-out") == 0 || strcmp(a, "--data-out") == 0) {
				if (i + 1 >= argc)   /* gyr link (docs/link.md §8) */
					return bad_usage("missing argument for option", a);
				if (o->nlink == OPTS_MAX_LINK)
					return bad_usage("more than OPTS_MAX_LINK = 160 options before", a);
				o->link_key[o->nlink] = a;
				o->link_val[o->nlink++] = argv[++i];
			} else if (strcmp(a, "--accel") == 0) {   /* docs/accel.md §6 */
				o->accel = 1;
			} else if (strcmp(a, "--mpu") == 0) {   /* docs/security.md §7 */
				o->mpu = 1;
			} else if (strcmp(a, "--check-roots") == 0) {
				o->check_roots = 1;
			} else if (strcmp(a, "--statics") == 0) {
				o->statics = 1;
			} else if (strcmp(a, "--no-simd") == 0 || strcmp(a, "-mno-simd128") == 0) {
				o->wasm_scalar = 1;
			} else if (!strcmp(a, "--import-memory") && (o->cmd == CMD_BUILD || o->cmd == CMD_SIZE)) {
				o->wasm_import_memory = 1;
			} else if ((!strcmp(a, "--initial-pages") || !strcmp(a, "--max-pages")) &&
				   (o->cmd == CMD_BUILD || o->cmd == CMD_SIZE || o->cmd == CMD_RUN ||
				    o->cmd == CMD_TEST || o->cmd == CMD_BENCH)) {
				if (++i == argc)
					return bad_usage("missing argument for option", a);
				int n = wasm_pages(argv[i]);
				if (!n)
					return bad_usage("expected a page count from 1 to 65536 for option", a);
				if (!strcmp(a, "--initial-pages"))
					o->wasm_initial_pages = n;
				else
					o->wasm_max_pages = n;
			} else if ((!strcmp(a, "--wasi-dir") || !strcmp(a, "--wasi-env")) &&
				   (o->cmd == CMD_RUN || o->cmd == CMD_TEST || o->cmd == CMD_BENCH || o->cmd == CMD_LIB)) {
				if (++i == argc)
					return bad_usage("missing argument for option", a);
				if (o->nwasi == OPTS_MAX_WASI)
					return bad_usage("more than OPTS_MAX_WASI = 32 grants before", a);
				int env = !strcmp(a, "--wasi-env");
				const char *v = argv[i], *sep = env ? strchr(v, '=') : strstr(v, "::");
				if (env && (!sep || sep == v))
					return bad_usage("expected NAME=VALUE for option", a);
				if (!env && (!*v || sep == v || (sep && !sep[2])))
					return bad_usage("expected PATH or PATH::GUEST for option", a);
				o->wasi[o->nwasi].env = env;
				o->wasi[o->nwasi++].value = v;
			} else if (!strcmp(a, "-O") || !strcmp(a, "-O1")) {
				o->release = 0;
				o->opt = -1;   /* restore the default even over a project profile */
			} else if (!strcmp(a, "-O0") || !strcmp(a, "-Os") || !strcmp(a, "-Oz") ||
				   !strcmp(a, "-O2") || !strcmp(a, "-O3") || !strcmp(a, "--release")) {
				o->release = !strcmp(a, "--release");
				if (o->cmd == CMD_PACKAGE && o->release)
					o->release_sign = 1;
				o->opt = a[2] == '0' ? 3 : a[2] == 's' || a[2] == 'z' ? 1 : 2;
			} else if (o->cmd == CMD_BUILD && strcmp(a, "--bundle") == 0) {
				o->bundle = 1;
			} else if (o->cmd == CMD_NEW && strcmp(a, "--template") == 0) {
				if (++i == argc)
					return bad_usage("missing argument for option", a);
				if (o->project_template)
					return bad_usage("multiple project templates", argv[i]);
				if (!strcmp(argv[i], "desktop"))
					o->project_template = TEMPLATE_DESKTOP;
				else if (!strcmp(argv[i], "game2d"))
					o->project_template = TEMPLATE_GAME2D;
				else if (!strcmp(argv[i], "mobile"))
					o->project_template = TEMPLATE_MOBILE;
				else if (!strcmp(argv[i], "mobile-gui"))
					o->project_template = TEMPLATE_MOBILE_GUI;
				else if (!strcmp(argv[i], "gui"))
					o->project_template = TEMPLATE_GUI;
				else
					return bad_usage("unknown project template", argv[i]);
			} else if (strcmp(a, "--watch") == 0) {
				o->watch = 1;
			} else if (strcmp(a, "--json") == 0) {
				o->json = 1;
			} else if (strcmp(a, "--flame") == 0) {
				o->flame = 1;
			} else if (strcmp(a, "--no-root-check") == 0) {
				o->no_root_check = 1;
			} else if (strcmp(a, "--check-regression") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->check_regression = argv[++i];
				o->diff = 1;
			} else if (strcmp(a, "--diff") == 0) {   /* docs/tools.md §2.9 */
				o->diff = 1;
			} else if (strcmp(a, "--raw") == 0) {   /* docs/prof.md §1 */
				o->raw = 1;
			} else if (strcmp(a, "--prof") == 0) {   /* docs/prof.md §1.1 */
				o->prof_image = 1;
			} else if (strcmp(a, "--source") == 0 || strcmp(a, "--event") == 0 ||
				   strcmp(a, "--rate") == 0 || strcmp(a, "--samples") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				const char **dst = a[3] == 'o' ? &o->source : a[2] == 'e' ? &o->event
					: a[2] == 'r' ? &o->rate : &o->samples;
				*dst = argv[++i];
			} else if (strcmp(a, "--gpu-debug") == 0) {
				o->gpu_debug = 1;
			} else if (strcmp(a, "--gpu") == 0) {   /* docs/gpu.md §7 */
				o->prof_gpu = 1;
			} else if (strcmp(a, "--runs") == 0 || strcmp(a, "--shader") == 0) {
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				const char **dst = a[2] == 'r' ? &o->runs : &o->shader;
				*dst = argv[++i];
			} else if (strncmp(a, "--why=", 6) == 0) {
				o->why = a + 6;
			} else if (strncmp(a, "--after=", 8) == 0) {
				o->after = a + 8;
			} else if (strncmp(a, "--target=", 9) == 0) {
				o->target = a + 9;
			} else if (strcmp(a, "--identity") == 0) {   /* sign: refused (docs/host.md §11) */
				if (i + 1 >= argc)
					return bad_usage("missing argument for option", a);
				o->identity = argv[++i];
			} else if (strncmp(a, "--host=", 7) == 0) {
				o->host = a + 7;
			} else if (strncmp(a, "--std=", 6) == 0) {
				o->std = a + 6;
			} else {
				return bad_usage("unknown option", a);
			}
		} else if (o->cmd == CMD_NONE && strcmp(a, "help") == 0) {
			/* gyr help [COMMAND]: what follows the command is not read */
			if (i + 1 >= argc) {
				usage(stdout);
				return EXIT_OK;
			}
			if (cmd_lookup(argv[i + 1]) == CMD_NONE)
				return bad_usage("unknown command", argv[i + 1]);
			usage_cmd(stdout, argv[i + 1]);
			return EXIT_OK;
		} else if (o->cmd == CMD_NONE) {
			o->cmd = cmd_lookup(a);
			if (o->cmd == CMD_NONE)
				return bad_usage("unknown command", a);
		} else if (o->cmd == CMD_TEST || o->cmd == CMD_BENCH) {
			if (!o->suite_paths)
				o->suite_paths = arena_alloc(paths, (size_t)argc * sizeof *o->suite_paths);
			o->suite_paths[o->nsuite_paths++] = a;
		} else {
			if (o->ninputs == OPTS_MAX_INPUTS)
				return bad_usage("too many input files at", a);
			o->inputs[o->ninputs++] = a;
		}
	}

	if (o->emit_shaders && o->cmd != CMD_CHECK)
		return bad_usage("--emit-shaders requires", "check");
	if (o->cmd == CMD_NONE) {
		usage(stderr);
		return EXIT_USAGE;
	}
	if (o->test_filter && o->cmd != CMD_TEST)
		return bad_usage("option only for test", "--filter");
	if (o->affected && o->cmd != CMD_TEST)
		return bad_usage("option only for test", "--affected");
	if (o->watch && o->cmd != CMD_RUN && o->cmd != CMD_TEST)
		return bad_usage("option only for run or test", "--watch");
	if (o->pins && o->cmd != CMD_CHECK)
		return bad_usage("option only for check", "--pins");
	return -1;
}

int main(int argc, char **argv)
{
#ifdef _WIN32
	/* stdin, stdout and stderr in binary mode, as every file gyr opens is
	 * (binmode.obj, meson.build): \n out is \n, and an image piped through
	 * is its bytes. */
	_setmode(0, _O_BINARY);
	_setmode(1, _O_BINARY);
	_setmode(2, _O_BINARY);
#endif
	struct opts o = {0};
	o.argv0 = argv[0];
	arena paths = {0};
	int rc = parse_args(argc, argv, &o, &paths);
	if (rc < 0)
		rc = driver_run(&o);
	arena_free(&paths);
	return rc;
}
