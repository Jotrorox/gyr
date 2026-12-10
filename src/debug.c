/* gyr debug (docs/debug.md §7, §8): the wrapper that launches an
 * external gdb or lldb with a program's ELF file, an init script and the
 * register helper generated from the part's manifest; --dump, the ELF
 * file decoded by the independent reader (elf_read.c) with the checks of
 * its line table; --decode, a register value's fields by name; --regs,
 * the register helper alone. */

#define _XOPEN_SOURCE 700  /* POSIX: realpath, getcwd, fork, execl */
#define _DARWIN_C_SOURCE   /* macOS: mkdtemp, which POSIX puts in stdlib.h */

#include "driver.h"
#include "diag.h"
#include "dap.h"
#include "elf.h"
#include "dwarf64_read.h"
#include "gdbstub.h"
#include "manifest.h"
#include "resolve.h"
#include "types.h"

#include <errno.h>
#include <fcntl.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define DEBUG_MAX_ELF (64u << 20)   /* bytes of an ELF file gyr debug --dump reads */

static pid_t run_debugger(const char *dbg, const char *dname, int lldb, const char *script);

static int has_suffix(const char *s, const char *x)
{
	size_t n = strlen(s), m = strlen(x);
	return n >= m && !strcmp(s + n - m, x);
}

/* The program's name: the project directory's, or the first input's
 * without .gyr (as gyr build names the image). */
static void prog_name(const struct opts *o, char *buf, size_t n)
{
	const char *in = o->project ? o->project : o->inputs[0];
	size_t len = strlen(in);
	while (len > 1 && in[len - 1] == '/')
		len--;
	const char *b = in;
	for (size_t i = 0; i + 1 < len; i++)
		if (in[i] == '/')
			b = in + i + 1;
	len -= (size_t)(b - in);
	if (!o->project && len > 4 && !strncmp(b + len - 4, ".gyr", 4))
		len -= 4;
	snprintf(buf, n, "%.*s", (int)len, b);
}

/* Reads a whole file (an ELF file) into a's memory. */
static uint8_t *read_file(arena *a, const char *path, size_t *n)
{
	FILE *f = fopen(path, "rb");
	if (!f) {
		error_plain("cannot read '%s'", path);
		return NULL;
	}
	size_t cap = 1 << 16, len = 0;
	uint8_t *b = arena_alloc(a, cap);
	for (;;) {
		size_t got = fread(b + len, 1, cap - len, f);
		len += got;
		if (len < cap)
			break;
		if (cap >= DEBUG_MAX_ELF) {
			error_plain("%s is larger than DEBUG_MAX_ELF (%u bytes)", path, DEBUG_MAX_ELF);
			fclose(f);
			return NULL;
		}
		uint8_t *nb = arena_alloc(a, 2 * cap);
		memcpy(nb, b, len);
		b = nb;
		cap *= 2;
	}
	fclose(f);
	*n = len;
	return b;
}

/* A directory of its own under $TMPDIR for a build gyr debug does not
 * keep (--dump of a program, --dry-run). */
static int temp_dir(char *buf, size_t n)
{
	const char *t = getenv("TMPDIR");
	snprintf(buf, n, "%s/gyr-debug.XXXXXX", t && *t ? t : "/tmp");
	if (!mkdtemp(buf)) {
		error_plain("cannot make a temporary directory in %s", t && *t ? t : "/tmp");
		return -1;
	}
	return 0;
}

static void remove_dir(const char *dir, const char *name)
{
	static const char *const ext[] = {".hex", ".uf2", ".fmt", ".elf", ".regions"};
	char p[4300];
	for (size_t i = 0; i < sizeof ext / sizeof ext[0]; i++) {
		snprintf(p, sizeof p, "%s/%s%s", dir, name, ext[i]);
		unlink(p);
	}
	rmdir(dir);
}

/* Builds the program of o as gyr build does, with -o DIR/NAME.hex; the
 * ELF file is DIR/NAME.elf. 0, or the exit code. */
static int build_into(const struct opts *o, const char *dir, const char *name, char *elf, size_t n)
{
	char hex[4300];
	snprintf(hex, sizeof hex, "%s/%s.hex", dir, name);
	struct opts b = *o;
	b.cmd = CMD_BUILD;
	b.output = hex;
	b.need_part = 1;
	b.strip = 0;
	b.asm_ = 0;
	b.debug = 0;
	int rc = cmd_build(&b);
	snprintf(elf, n, "%s/%s.elf", dir, name);
	return rc;
}

/* ---- --dump ----------------------------------------------------------------------- */

static int debug_dump_host(const struct opts *o);
static int host_program(const struct opts *o);

static int debug_dump(const struct opts *o)
{
	if (o->ninputs != 1) {
		error_plain("debug --dump: give one ELF file, or one program (FILE.gyr or a project)");
		diag_summary();
		return EXIT_USAGE;
	}
	if (host_program(o))   /* a host image's DWARF (docs/debug.md §14.7) */
		return debug_dump_host(o);
	char dir[4200] = "", name[256], elf[4300];
	const char *path = o->inputs[0];
	if (!has_suffix(path, ".elf")) {
		prog_name(o, name, sizeof name);
		if (temp_dir(dir, sizeof dir) != 0) {
			diag_summary();
			return EXIT_USAGE;
		}
		int rc = build_into(o, dir, name, elf, sizeof elf);
		if (rc != EXIT_OK) {
			remove_dir(dir, name);
			return rc;
		}
		path = elf;
	}
	arena a = {0};
	size_t n = 0;
	uint8_t *b = read_file(&a, path, &n);
	int rc = b ? elf_dump(b, n, stdout, o->line) : -1;
	arena_free(&a);
	if (dir[0])
		remove_dir(dir, name);
	fflush(stdout);
	diag_summary();
	return rc < 0 ? EXIT_USAGE : rc ? EXIT_ERRORS : EXIT_OK;
}

/* ---- the register helper (docs/debug.md §7.2) ----------------------------------------- */

/* The part's manifest: the program's of o's .gyr inputs, else --target's. */
static int load_part(const struct opts *o, struct program *p, const char **names, int *nnames)
{
	struct opts d = *o;
	memset(p, 0, sizeof *p);   /* program_free is safe on it whatever happens */
	d.ninputs = 0;
	*nnames = 0;
	for (int i = 0; i < o->ninputs; i++) {
		if (has_suffix(o->inputs[i], ".gyr"))
			d.inputs[d.ninputs++] = o->inputs[i];
		else
			names[(*nnames)++] = o->inputs[i];
	}
	if (!d.ninputs && !d.target) {
		error_plain("debug: name the part (--target NAME) or give the program (FILE.gyr)");
		return -1;
	}
	d.need_part = 1;
	d.no_lock = 1;
	int loaded;
	if (!driver_front_end(&d, p, &loaded) || !p->manifest) {
		if (!diag_error_count())
			error_plain("debug: the program names no part (--target NAME)");
		return -1;
	}
	return 0;
}

static const struct mf_reg *find_reg(const struct manifest *m, const char *name, size_t len)
{
	for (uint32_t i = 0; i < m->nregs; i++)
		if (strlen(m->regs[i].name) == len && !strncmp(m->regs[i].name, name, len))
			return &m->regs[i];
	return NULL;
}

/* The address a debugger reads a register at: on AVR the data space is
 * binutils' 0x800000 up. */
static uint32_t dbg_addr(const struct manifest *m, const struct mf_reg *r)
{
	return manifest_bus_part(m) ? r->addr : AVR_DATA_OFFSET + r->addr;
}

static const char *c_type(unsigned bytes)
{
	return bytes >= 4 ? "unsigned int" : bytes == 2 ? "unsigned short" : "unsigned char";
}

static unsigned reg_bytes(const struct mf_reg *r)
{
	const struct reg_info *ri = r->decl ? r->decl->reg : NULL;
	return ri && ri->size ? ri->size : r->size ? r->size : 1;
}

static void helper(FILE *out, const struct manifest *m, const struct mf_reg *r, int lldb)
{
	const struct reg_info *ri = r->decl ? r->decl->reg : NULL;
	unsigned bytes = reg_bytes(r);
	uint32_t at = dbg_addr(m, r);
	const char *ty = c_type(bytes);
	if (lldb) {
		fprintf(out, "command alias %s memory read --size %u --format x --count 1 0x%08" PRIx32 "\n",
			r->name, bytes, at);
		for (uint32_t i = 0; ri && i < ri->n; i++)
			if (strcmp(ri->f[i].name, "_"))
				fprintf(out, "command alias %s_%s expression --format d -- (*(%s *)0x%08" PRIx32
					" >> %u) & 0x%" PRIx64 "\n", r->name, ri->f[i].name, ty, at, ri->f[i].lsb,
					(ri->f[i].width >= 64 ? ~(uint64_t)0 : ((uint64_t)1 << ri->f[i].width) - 1));
		return;
	}
	fprintf(out, "define %s\n", r->name);
	fprintf(out, "  set $gyr_v = *(%s *)0x%08" PRIx32 "\n", ty, at);
	fprintf(out, "  printf \"%s @0x%0*" PRIx32 " = 0x%%0%ux\\n\", $gyr_v\n", r->name,
		manifest_bus_part(m) ? 8 : 2, r->addr, 2 * bytes);
	for (uint32_t i = 0; ri && i < ri->n; i++) {
		const struct reg_field *f = &ri->f[i];
		if (!strcmp(f->name, "_"))
			continue;
		fprintf(out, "  printf \"  %-12s = %%u\\n\", ($gyr_v >> %u) & 0x%" PRIx64 "\n", f->name,
			f->lsb, f->width >= 64 ? ~(uint64_t)0 : ((uint64_t)1 << f->width) - 1);
	}
	fprintf(out, "end\ndocument %s\nPrints %s of the %s by field (gyr debug, from the manifest).\nend\n",
		r->name, r->name, m->name);
}

/* Writes the helper of the registers named in names (all when none). */
static int write_helper(FILE *out, const struct manifest *m, const char **names, int nnames, int lldb)
{
	const char *ex = nnames ? names[0] : m->nregs ? m->regs[0].name : "REG";
	fprintf(out, "# The registers of the %s by field, generated by gyr debug from its manifest\n"
		"# (docs/targets.md). ", m->name);
	if (lldb)
		fprintf(out, "lldb's command files have no printf: an alias per register\n"
			"# reads it (%s), an alias per field prints the field (%s_FIELD).\n", ex, ex);
	else
		fprintf(out, "Type a register's name (%s) to see its fields.\n", ex);
	int bad = 0;
	for (int i = 0; i < nnames; i++) {
		const struct mf_reg *r = find_reg(m, names[i], strlen(names[i]));
		if (!r) {
			error_plain("debug: the %s has no register %s", m->name, names[i]);
			bad = 1;
			continue;
		}
		helper(out, m, r, lldb);
	}
	for (uint32_t i = 0; !nnames && i < m->nregs; i++)
		helper(out, m, &m->regs[i], lldb);
	return bad;
}

static int debug_regs(const struct opts *o)
{
	int lldb = !strcmp(o->regs, "lldb");
	if (!lldb && strcmp(o->regs, "gdb")) {
		error_plain("debug --regs: gdb or lldb, not '%s'", o->regs);
		diag_summary();
		return EXIT_USAGE;
	}
	struct program p;
	const char *names[OPTS_MAX_INPUTS];
	int nn = 0;
	int rc = load_part(o, &p, names, &nn);
	if (rc == 0)
		rc = write_helper(stdout, p.manifest, names, nn, lldb);
	types_reset();
	program_free(&p);
	fflush(stdout);
	diag_summary();
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* --decode REG=VALUE: the value's fields by name (docs/debug.md §7.3). */
static int debug_decode(const struct opts *o)
{
	struct program p;
	const char *args[OPTS_MAX_INPUTS];
	int na = 0;
	if (load_part(o, &p, args, &na) == 0) {
		const struct manifest *m = p.manifest;
		if (!na)
			error_plain("debug --decode: give REGISTER=VALUE (UART0_CR=0x301)");
		for (int i = 0; i < na; i++) {
			const char *eq = strchr(args[i], '=');
			char *end = NULL;
			uint64_t v = eq ? strtoull(eq + 1, &end, 0) : 0;
			const struct mf_reg *r = eq ? find_reg(m, args[i], (size_t)(eq - args[i])) : NULL;
			if (!eq || !end || *end || end == eq + 1) {
				error_plain("debug --decode: '%s' is not REGISTER=VALUE", args[i]);
				continue;
			}
			if (!r) {
				error_plain("debug --decode: the %s has no register %.*s", m->name,
					    (int)(eq - args[i]), args[i]);
				continue;
			}
			const struct reg_info *ri = r->decl ? r->decl->reg : NULL;
			unsigned bytes = reg_bytes(r);
			if (bytes < 8 && v >> (8 * bytes)) {
				error_plain("debug --decode: 0x%" PRIx64 " does not fit %s's %u bits", v, r->name,
					    8 * bytes);
				continue;
			}
			printf("%s @0x%0*" PRIx32 " = 0x%0*" PRIx64 "\n", r->name, manifest_bus_part(m) ? 8 : 2,
			       r->addr, 2 * bytes, v);
			int w = 1;
			for (uint32_t k = 0; ri && k < ri->n; k++)
				if ((int)strlen(ri->f[k].name) > w)
					w = (int)strlen(ri->f[k].name);
			for (uint32_t k = 0; ri && k < ri->n; k++) {
				const struct reg_field *f = &ri->f[k];
				uint64_t x = (v >> f->lsb) & (f->width >= 64 ? ~(uint64_t)0
							      : ((uint64_t)1 << f->width) - 1);
				char pos[32];
				if (f->width == 1)
					snprintf(pos, sizeof pos, "bit %u", f->lsb);
				else
					snprintf(pos, sizeof pos, "bits %u..%u", f->lsb, f->lsb + f->width - 1);
				if (!strcmp(f->name, "_") && !x)
					continue;   /* reserved and clear */
				printf("  %-*s  %-11s  %" PRIu64, w, f->name, pos, x);
				if (f->width > 3)
					printf(" (0x%" PRIx64 ")", x);
				printf("%s\n", !strcmp(f->name, "_") ? "  reserved, not 0" : "");
			}
		}
	}
	types_reset();
	program_free(&p);
	fflush(stdout);
	diag_summary();
	return diag_error_count() ? EXIT_ERRORS : EXIT_OK;
}

/* ---- the launch (docs/debug.md §7.1) ---------------------------------------------------- */

/* [debug] KEY = "VALUE" of the gyr.toml at or above the program's
 * directory (gyr debug alone reads the table). */
static int toml_key(const char *input, const char *table, const char *key, char *val, size_t n)
{
	const char *slash = strrchr(input, '/');
	char base[2048], up[1024] = "";
	snprintf(base, sizeof base, "%.*s", slash ? (int)(slash - input + 1) : 0, input);
	for (int depth = 0; depth < 32; depth++) {
		char probe[4200];
		snprintf(probe, sizeof probe, "%s%sgyr.toml", base, up);
		FILE *f = fopen(probe, "r");
		if (f) {
			char line[1024];
			int in = 0, found = 0;
			while (!found && fgets(line, sizeof line, f)) {
				char *s = line;
				while (*s == ' ' || *s == '\t')
					s++;
				if (*s == '[') {
					in = !strncmp(s, table, strlen(table));
					continue;
				}
				size_t kl = strlen(key);
				if (!in || strncmp(s, key, kl))
					continue;
				s += kl;
				while (*s == ' ' || *s == '\t')
					s++;
				if (*s++ != '=')
					continue;
				while (*s == ' ' || *s == '\t')
					s++;
				char *q = *s == '"' ? strchr(s + 1, '"') : NULL;
				if (q) {
					snprintf(val, n, "%.*s", (int)(q - s - 1), s + 1);
					found = 1;
				}
			}
			fclose(f);
			return found;
		}
		char real[4200];
		snprintf(probe, sizeof probe, "%s%s", base, up);
		if (!realpath(probe[0] ? probe : ".", real) || !strcmp(real, "/"))
			break;
		strncat(up, "../", sizeof up - strlen(up) - 1);
	}
	return 0;
}

static int toml_debug(const char *input, const char *key, char *val, size_t n)
{
	return toml_key(input, "[debug]", key, val, n);
}

/* Is there an executable NAME on $PATH (or NAME itself, with a slash)? */
static int on_path(const char *name, char *full, size_t n)
{
	if (strchr(name, '/')) {
		snprintf(full, n, "%s", name);
		return access(name, X_OK) == 0;
	}
	const char *path = getenv("PATH");
	while (path && *path) {
		const char *c = strchr(path, ':');
		size_t l = c ? (size_t)(c - path) : strlen(path);
		snprintf(full, n, "%.*s/%s", (int)l, path, name);
		if (l && access(full, X_OK) == 0)
			return 1;
		path = c ? c + 1 : NULL;
	}
	return 0;
}

/* The debugger (docs/debug.md §7.1): --debugger's (gdb, lldb or a path),
 * else $GYR_GDB, $GYR_LLDB, else the first of the part's gdbs and lldb
 * on $PATH. *lldb: it is an lldb. */
static int find_debugger(const struct opts *o, int avr, char *full, size_t n, int *lldb)
{
	static const char *const arm_gdbs[] = {"arm-none-eabi-gdb", "gdb-multiarch", "gdb", NULL};
	static const char *const avr_gdbs[] = {"avr-gdb", "gdb-multiarch", "gdb", NULL};
	const char *want = o->debugger;
	const char *eg = getenv("GYR_GDB"), *el = getenv("GYR_LLDB");
	if (want && strcmp(want, "gdb") && strcmp(want, "lldb")) {
		*lldb = strstr(want, "lldb") != NULL;
		return on_path(want, full, n);
	}
	if ((!want || !strcmp(want, "gdb")) && eg && *eg) {
		*lldb = 0;
		return on_path(eg, full, n);
	}
	if ((!want || !strcmp(want, "lldb")) && el && *el && !(eg && *eg && !want)) {
		*lldb = 1;
		return on_path(el, full, n);
	}
	if (!want || !strcmp(want, "gdb"))
		for (const char *const *g = avr ? avr_gdbs : arm_gdbs; *g; g++)
			if (on_path(*g, full, n)) {
				*lldb = 0;
				return 1;
			}
	if (!want || !strcmp(want, "lldb")) {
		*lldb = 1;
		return on_path("lldb", full, n);
	}
	return 0;
}

/* The probe's gdb server (docs/debug.md §7.1, §12): when a CMSIS-DAP probe
 * is there (--probe, GYR_PROBE, the sysfs scan), gyr serves gdb on a free
 * port of localhost in front of it: the socket is opened here (*lfd, and
 * the probe's device file in probe) and served by a child of
 * debug_launch. A dry run names it localhost:PORT and opens nothing. */
static const char *probe_target(const struct opts *o, char *buf, size_t n, int *lfd, char *probe,
				size_t pn)
{
	char usb[700], why[700];
	*lfd = -1;
	if (dap_choose(o->probe, probe, pn, usb, sizeof usb, why, sizeof why) != 1)
		return NULL;
	if (o->dry_run) {
		snprintf(buf, n, "localhost:PORT");
		return buf;
	}
	int port = 0;
	*lfd = gdb_listen(0, &port);
	if (*lfd < 0)
		return NULL;
	snprintf(buf, n, "localhost:%d", port);
	return buf;
}

/* gyr debug --gdb PORT (docs/debug.md §12): the probe's gdb server alone,
 * for a debugger started by hand or an IDE. */
static int debug_probe_serve(const struct opts *o)
{
	char probe[512], usb[700], why[700], *end;
	long port = strtol(o->gdb, &end, 10);
	if (*end || port < 0 || port > 65535) {
		error_plain("debug: --gdb '%s' is not a port", o->gdb);
		diag_summary();
		return EXIT_USAGE;
	}
	if (dap_choose(o->probe, probe, sizeof probe, usb, sizeof usb, why, sizeof why) != 1) {
		error_plain("debug --gdb: no probe: %s", why);
		diag_summary();
		return EXIT_USAGE;
	}
	int bound = 0, lfd = gdb_listen((int)port, &bound);
	if (lfd < 0) {
		diag_summary();
		return EXIT_USAGE;
	}
	fprintf(stderr, "gdb: listening on localhost:%d\n", bound);
	int rc = dap_gdb_run(o, probe, lfd, o->trace ? stderr : NULL);
	diag_summary();
	return rc ? EXIT_ERRORS : EXIT_OK;
}

/* Does the ELF file have a symbol name? (a cheap look at .strtab: the
 * init script breaks at main only when there is one) */
static int elf_has_name(const uint8_t *b, size_t n, const char *name)
{
	size_t l = strlen(name);
	for (size_t i = 1; i + l + 1 <= n; i++)
		if (b[i - 1] == 0 && !memcmp(b + i, name, l) && b[i + l] == 0)
			return 1;
	return 0;
}

static void init_script(FILE *out, int lldb, const char *elf, const char *regs, const char *target,
			const char *why, int brk)
{
	fprintf(out, "%s gyr debug: %s (docs/targets.md)\n", "#", elf);
	if (lldb) {
		fprintf(out, "target create %s\n", elf);
		fprintf(out, "command source %s\n", regs);
	} else {
		fprintf(out, "set confirm off\nfile %s\n", elf);
		fprintf(out, "source %s\n", regs);
	}
	if (!target) {
		fprintf(out, "# no target (%s):\n"
			"# the ELF file is loaded for inspection (info line, list, disassemble)\n", why);
		return;
	}
	fprintf(out, "# the target: %s\n", why);
	fprintf(out, lldb ? "gdb-remote %s\n" : "target extended-remote %s\n", target);
	if (brk)
		fprintf(out, lldb ? "breakpoint set --name main\n" : "break main\n");
}

/* ---- a host program (docs/debug.md §14.5) ------------------------------------------ */

/* The gyr.toml argument of a program or project: a directory ends in '/'. */
static void toml_input(const struct opts *o, char *buf, size_t n)
{
	const char *in = o->project ? o->project : o->inputs[0];
	struct stat st;
	int dir = stat(in, &st) == 0 && S_ISDIR(st.st_mode);
	snprintf(buf, n, "%s%s", in, dir && in[strlen(in) - 1] != '/' ? "/" : "");
}

/* Is the program built for a host: --host, or [target] host of gyr.toml? */
static int host_program(const struct opts *o)
{
	char in[4200], v[128];
	if (o->host)
		return 1;
	if (o->ninputs != 1)
		return 0;
	toml_input(o, in, sizeof in);
	return toml_key(in, "[target]", "host", v, sizeof v);
}

/* Does an image of these first bytes run on this machine? */
static int image_native(const uint8_t *b, size_t n)
{
	if (n < 20)
		return 0;
#if defined(__APPLE__) && defined(__aarch64__)
	return b[0] == 0xcf && b[1] == 0xfa && b[2] == 0xed && b[3] == 0xfe;
#elif defined(__linux__) && (defined(__aarch64__) || defined(__x86_64__))
	unsigned machine = (unsigned)b[18] | (unsigned)b[19] << 8;
#if defined(__aarch64__)
	return !memcmp(b, "\177ELF", 4) && machine == 183;
#else
	return !memcmp(b, "\177ELF", 4) && machine == 62;
#endif
#elif defined(_WIN32) && (defined(_M_X64) || defined(__x86_64__))
	/* MZ, then at e_lfanew the PE signature and machine 0x8664 */
	if (b[0] != 'M' || b[1] != 'Z' || n < 64)
		return 0;
	size_t pe = (size_t)b[60] | (size_t)b[61] << 8 | (size_t)b[62] << 16 | (size_t)b[63] << 24;
	return pe + 6 <= n && !memcmp(b + pe, "PE\0\0", 4) && b[pe + 4] == 0x64 && b[pe + 5] == 0x86;
#else
	(void)b;
	return 0;
#endif
}

/* The host debugger (§14.5): --debugger, [debug] debugger, $GYR_GDB,
 * $GYR_LLDB, else on $PATH lldb then gdb on macOS, gdb then lldb
 * elsewhere. *named: one was named rather than found. */
static int host_debugger(const struct opts *o, const char *want, char *full, size_t n, int *lldb,
			 int *named)
{
	const char *eg = getenv("GYR_GDB"), *el = getenv("GYR_LLDB");
	*named = 1;
	if (want && strcmp(want, "gdb") && strcmp(want, "lldb")) {
		*lldb = strstr(want, "lldb") != NULL;
		return on_path(want, full, n);
	}
	if ((!want || !strcmp(want, "gdb")) && eg && *eg) {
		*lldb = 0;
		return on_path(eg, full, n);
	}
	if ((!want || !strcmp(want, "lldb")) && el && *el) {
		*lldb = 1;
		return on_path(el, full, n);
	}
	*named = want != NULL;
	(void)o;
#if defined(__APPLE__)
	static const char *const order[] = {"lldb", "gdb"};
#else
	static const char *const order[] = {"gdb", "lldb"};
#endif
	for (int i = 0; i < 2; i++)
		if ((!want || !strcmp(want, order[i])) && on_path(order[i], full, n)) {
			*lldb = !strcmp(order[i], "lldb");
			return 1;
		}
	return 0;
}

static void host_script(FILE *out, int lldb, const char *name, const char *printers, int brk)
{
	fprintf(out, "%s gyr debug: %s (docs/targets.md)\n", "#", name);
	if (lldb) {
		fprintf(out, "target create %s\ncommand source %s\n", name, printers);
		if (brk)
			fprintf(out, "breakpoint set --name main\n");
	} else {
		fprintf(out, "set confirm off\nfile %s\nsource %s\n", name, printers);
		if (brk)
			fprintf(out, "break main\n");
	}
}

/* Prints a file the dry run wrote, for its golden. */
static void cat_file(const char *path)
{
	FILE *f = fopen(path, "r");
	char line[1024];
	while (f && fgets(line, sizeof line, f))
		fputs(line, stdout);
	if (f)
		fclose(f);
}

static void remove_host(const char *dir, const char *name)
{
	static const char *const ext[] = {"", ".gyr.gdb", ".gyr.lldb", ".gdb", ".lldb"};
	char p[4400];
	for (size_t i = 0; i < sizeof ext / sizeof ext[0]; i++) {
		snprintf(p, sizeof p, "%s/%s%s", dir, name, ext[i]);
		unlink(p);
	}
	snprintf(p, sizeof p, "%s/%s.dSYM/Contents/Resources/DWARF/%s", dir, name, name);
	unlink(p);
	static const char *const sub[] = {"/Contents/Resources/DWARF", "/Contents/Resources",
					  "/Contents", ""};
	for (size_t i = 0; i < sizeof sub / sizeof sub[0]; i++) {
		snprintf(p, sizeof p, "%s/%s.dSYM%s", dir, name, sub[i]);
		rmdir(p);
	}
	rmdir(dir);
}

/* gyr build with its line (the image's path and bytes, which depend on
 * the build's directory through the DWARF's paths) not printed: a dump's
 * and a dry run's output is the same on every machine. Errors still go to
 * stderr. */
static int quiet_build(struct opts *b)
{
	fflush(stdout);
	int saved = dup(1), dn = open("/dev/null", O_WRONLY);
	if (saved >= 0 && dn >= 0)
		dup2(dn, 1);
	if (dn >= 0)
		close(dn);
	int rc = cmd_build(b);
	fflush(stdout);
	if (saved >= 0) {
		dup2(saved, 1);
		close(saved);
	}
	return rc;
}

static int debug_host(const struct opts *o)
{
	if (o->ninputs != 1) {
		error_plain("debug: give one program (FILE.gyr or a project)");
		diag_summary();
		return EXIT_USAGE;
	}
	char name[256], dir[4200] = ".", in[4200], want[64], dbg[4200];
	prog_name(o, name, sizeof name);
	toml_input(o, in, sizeof in);
	const char *wanted = o->debugger;
	if (!wanted && toml_debug(in, "debugger", want, sizeof want))
		wanted = want;
	int lldb = 0, named = 0;
	int have = host_debugger(o, wanted, dbg, sizeof dbg, &lldb, &named);
	if (!have && o->dry_run) {   /* says what it would run, by the name asked for */
		snprintf(dbg, sizeof dbg, "%s", wanted ? wanted : "gdb");
		lldb = wanted && strstr(wanted, "lldb");
	} else if (!have) {
		error_plain("debug: no debugger found (%s); install gdb or lldb, or name one with "
			    "--debugger PATH or GYR_GDB / GYR_LLDB", wanted ? wanted : "gdb or lldb");
		diag_summary();
		return EXIT_USAGE;
	}
	if (o->dry_run && temp_dir(dir, sizeof dir) != 0) {
		diag_summary();
		return EXIT_USAGE;
	}
	char image[4500], printers[4600], init[4600];
	snprintf(image, sizeof image, "%s/%s", dir, name);
	snprintf(printers, sizeof printers, "%s.gyr.%s", image, lldb ? "lldb" : "gdb");
	snprintf(init, sizeof init, "%s.%s", image, lldb ? "lldb" : "gdb");
	/* the image with its DWARF (a Mach-O's in NAME.dSYM) and the printers */
	struct opts b = *o;
	b.cmd = CMD_BUILD;
	b.output = image;
	b.debug = 1;
	b.asm_ = 0;
	b.strip = 0;
	b.printers = printers;
	b.printers_lldb = lldb;
	fflush(stdout);
	int rc = o->dry_run ? quiet_build(&b) : cmd_build(&b);
	if (rc != EXIT_OK) {
		if (o->dry_run)
			remove_host(dir, name);
		return rc;
	}
	arena a = {0};
	size_t n = 0;
	uint8_t *bytes = read_file(&a, image, &n);
	int native = bytes && image_native(bytes, n);
	/* break at main: fn main, or async fn main's body, inlined into main.poll (§14.1) */
	int brk = 1;
	arena_free(&a);
	const char *dname = strrchr(dbg, '/') ? strrchr(dbg, '/') + 1 : dbg;
	char shown_p[300];
	snprintf(shown_p, sizeof shown_p, "%s.gyr.%s", name, lldb ? "lldb" : "gdb");
	if (o->dry_run) {
		printf("debugger: %s%s\n", dname, have || wanted ? "" : " (none found)");
		printf("command: %s %s %s.%s\n", dname, lldb ? "-s" : "-q -x", name, lldb ? "lldb" : "gdb");
		printf("--- %s.%s\n", name, lldb ? "lldb" : "gdb");
		host_script(stdout, lldb, name, shown_p, brk);
		printf("--- %s\n", shown_p);
		cat_file(printers);
		remove_host(dir, name);
		diag_summary();
		return EXIT_OK;
	}
	FILE *f = fopen(init, "w");
	if (!f) {
		error_plain("debug: cannot write '%s'", init);
		diag_summary();
		return EXIT_USAGE;
	}
	host_script(f, lldb, name, shown_p, brk);
	fclose(f);
	/* an image of another machine runs where only a debugger the user named
	 * knows how to reach (a container, a remote shell) */
	if (!native && !named) {
		printf("debug: %s is not an image of this machine: run '%s %s %s.%s' where it runs\n",
		       name, dname, lldb ? "-s" : "-q -x", name, lldb ? "lldb" : "gdb");
		diag_summary();
		return EXIT_OK;
	}
	char script[300];
	snprintf(script, sizeof script, "%s.%s", name, lldb ? "lldb" : "gdb");
	fflush(stdout);
	pid_t pid = run_debugger(dbg, dname, lldb, script);
	int st = 0;
	if (pid > 0)
		waitpid(pid, &st, 0);
	diag_summary();
	return pid > 0 && WIFEXITED(st) ? WEXITSTATUS(st) : EXIT_USAGE;
}

/* Starts the debugger dbg (named dname) on a script: lldb -s, gdb -q -x.
 * Its pid, or -1. */
static pid_t run_debugger(const char *dbg, const char *dname, int lldb, const char *script)
{
	const char *argv[5] = {dname, lldb ? "-s" : "-q", lldb ? script : "-x", lldb ? NULL : script, NULL};
#ifdef _WIN32
	(void)dname;
	argv[0] = dbg;
	pid_t pid = gyr_spawn(argv, 0, -1, -1, -1);
	if (pid < 0)
		fprintf(stderr, "gyr: cannot run %s: %s\n", dbg, strerror(errno));
	return pid;
#else
	pid_t pid = fork();
	if (pid == 0) {
		execv(dbg, (char *const *)argv);
		fprintf(stderr, "gyr: cannot run %s: %s\n", dbg, strerror(errno));
		_exit(127);
	}
	return pid;
#endif
}

/* gyr debug --dump of a host program (§14.7): built with --debug into a
 * temporary directory, its ELF64 file's DWARF (a Mach-O's dSYM's) decoded. */
static int debug_dump_host(const struct opts *o)
{
	char dir[4200], name[256], image[4500], dwarf[4900], cwd[4096];
	prog_name(o, name, sizeof name);
	if (temp_dir(dir, sizeof dir) != 0) {
		diag_summary();
		return EXIT_USAGE;
	}
	snprintf(image, sizeof image, "%s/%s", dir, name);
	struct opts b = *o;
	b.cmd = CMD_BUILD;
	b.output = image;
	b.debug = 1;
	b.asm_ = 0;
	b.dump = 0;
	b.printers = image;   /* its name, not the temporary path, in the build's line */
	snprintf(dwarf, sizeof dwarf, "%s.gyr.gdb", image);
	b.printers = dwarf;
	fflush(stdout);
	int rc = quiet_build(&b);
	if (rc != EXIT_OK) {
		remove_host(dir, name);
		return rc;
	}
	arena a = {0};
	size_t n = 0;
	uint8_t *bytes = read_file(&a, image, &n);
	if (bytes && n > 4 && bytes[0] == 0xcf) {   /* a Mach-O: its dSYM */
		snprintf(dwarf, sizeof dwarf, "%s.dSYM/Contents/Resources/DWARF/%s", image, name);
		bytes = read_file(&a, dwarf, &n);
	}
	if (!getcwd(cwd, sizeof cwd))
		cwd[0] = '\0';
	int fails = bytes ? dwarf64_dump(stdout, bytes, n, cwd[0] ? cwd : NULL) : -1;
	arena_free(&a);
	remove_host(dir, name);
	fflush(stdout);
	diag_summary();
	return fails < 0 ? EXIT_USAGE : fails ? EXIT_ERRORS : EXIT_OK;
}

static int debug_launch(const struct opts *o)
{
	if (host_program(o))
		return debug_host(o);
	if (o->ninputs != 1) {
		error_plain("debug: give one program (FILE.gyr or a project) or one ELF file");
		diag_summary();
		return EXIT_USAGE;
	}
	const char *in = o->inputs[0];
	int is_elf = has_suffix(in, ".elf");
	if (is_elf && o->sim) {
		error_plain("debug --sim builds the program for the simulator: give FILE.gyr or a project");
		diag_summary();
		return EXIT_USAGE;
	}
	char name[256], dir[4200] = "", elf[4300], shown[4300];
	if (is_elf) {
		snprintf(elf, sizeof elf, "%s", in);
		snprintf(name, sizeof name, "%.*s", (int)(strlen(in) - 4), in);
	} else {
		prog_name(o, name, sizeof name);
		int rc;
		if (o->dry_run) {
			if (temp_dir(dir, sizeof dir) != 0) {
				diag_summary();
				return EXIT_USAGE;
			}
			rc = build_into(o, dir, name, elf, sizeof elf);
		} else {
			rc = build_into(o, ".", name, elf, sizeof elf);
		}
		if (rc != EXIT_OK) {
			if (dir[0])
				remove_dir(dir, name);
			return rc;
		}
	}
	arena a = {0};
	size_t n = 0;
	uint8_t *b = read_file(&a, elf, &n);
	if (!b || n < 20) {
		arena_free(&a);
		if (dir[0])
			remove_dir(dir, name);
		diag_summary();
		return EXIT_USAGE;
	}
	int avr = (b[18] | b[19] << 8) == EM_AVR;
	int brk = elf_has_name(b, n, "main");
	/* the target: --sim's simulator, --connect, [debug] target, the probe */
	char tval[512];
	const char *target = NULL, *why = NULL;
	char pbuf[64], probe[512];
	int plfd = -1;
	if (o->sim) {
		target = "localhost:PORT";
		why = "gyr sim --gdb, started by gyr debug --sim";
	} else if (o->connect) {
		target = o->connect;
		why = "--connect";
	} else if (toml_debug(o->project ? o->project : in, "target", tval, sizeof tval)) {
		target = tval;
		why = "[debug] target of gyr.toml";
	} else if ((target = probe_target(o, pbuf, sizeof pbuf, &plfd, probe, sizeof probe)) != NULL) {
		why = "the CMSIS-DAP probe, behind gyr's gdb server";
	} else {
		why = "give --connect HOST:PORT, [debug] target in gyr.toml or --sim";
	}
	char dbg[4200];
	int lldb = 0;
	char want[64];
	struct opts oo = *o;
	if (!oo.debugger && toml_debug(o->project ? o->project : in, "debugger", want, sizeof want))
		oo.debugger = want;
	/* a dry run says what it would run, by the name asked for (the same on
	 * every host); a run looks for it */
	int have = o->dry_run && oo.debugger ? 0 : find_debugger(&oo, avr, dbg, sizeof dbg, &lldb);
	if (!have && !o->dry_run) {
		error_plain("debug: no debugger found (%s); install arm-none-eabi-gdb, gdb-multiarch%s or "
			    "lldb, or name one with --debugger PATH or GYR_GDB / GYR_LLDB",
			    oo.debugger ? oo.debugger : "gdb or lldb", avr ? ", avr-gdb" : "");
		if (plfd >= 0)
			gdb_close(plfd);
		arena_free(&a);
		diag_summary();
		return EXIT_USAGE;
	}
	if (!have) {
		snprintf(dbg, sizeof dbg, "%s", oo.debugger ? oo.debugger : avr ? "avr-gdb" : "arm-none-eabi-gdb");
		lldb = oo.debugger && strstr(oo.debugger, "lldb");
	}
	char init[4300], regs[4300];
	snprintf(init, sizeof init, "%s.%s", name, lldb ? "lldb" : "gdb");
	snprintf(regs, sizeof regs, "%s.regs.%s", name, lldb ? "lldb" : "gdb");
	snprintf(shown, sizeof shown, "%s.elf", name);
	const char *dname = strrchr(dbg, '/') ? strrchr(dbg, '/') + 1 : dbg;
	int rc = EXIT_OK;
	if (o->dry_run) {
		printf("debugger: %s%s\n", dname, have || oo.debugger ? "" : " (none found)");
		if (o->sim)
			printf("simulator: gyr sim --gdb PORT %s\n", shown);
		printf("command: %s %s %s\n", dname, lldb ? "-s" : "-q -x", init);
		printf("--- %s\n", init);
		init_script(stdout, lldb, shown, regs, target, why, brk);
		printf("--- %s: gyr debug --regs %s\n", regs, lldb ? "lldb" : "gdb");
	} else {
		/* the register helper and the init script beside the ELF file */
		struct program p;
		const char *nm[OPTS_MAX_INPUTS];
		int nn;
		struct opts po = *o;
		po.ninputs = is_elf ? 0 : 1;
		FILE *rf = NULL;
		if (!is_elf && load_part(&po, &p, nm, &nn) == 0 && (rf = fopen(regs, "w")) != NULL)
			write_helper(rf, p.manifest, nm, 0, lldb);
		else if ((rf = fopen(regs, "w")) != NULL)
			fprintf(rf, "# no manifest: gyr debug was given an ELF file\n");
		if (!is_elf) {
			types_reset();
			program_free(&p);
		}
		FILE *f = rf ? fopen(init, "w") : NULL;
		if (rf)
			fclose(rf);
		int lfd = -1, port = 0;
		char tbuf[64];
		if (f && o->sim) {
			lfd = gdb_listen(0, &port);
			snprintf(tbuf, sizeof tbuf, "localhost:%d", port);
			target = lfd >= 0 ? tbuf : NULL;
		}
		if (!f || (o->sim && lfd < 0)) {
			error_plain("debug: cannot write '%s' or start the simulator's gdb server", init);
			rc = EXIT_USAGE;
		} else {
			init_script(f, lldb, elf, regs, target, why, brk);
			fclose(f);
			fflush(stdout);
			pid_t sim = -1, prb = -1, pid = -1;
			int st = 0;
#ifdef _WIN32
			/* the simulator and the probe's server run in a process of
			 * their own beside the debugger, made by fork */
			if (o->sim || plfd >= 0) {
				error_plain("debug: --sim and a probe need fork, which Windows has not: run "
					    "'gyr sim --gdb' or 'gyr debug --gdb' and point the debugger at it");
				if (lfd >= 0)
					gdb_close(lfd);
			} else {
				pid = run_debugger(dbg, dname, lldb, init);
			}
#else
			if (o->sim) {
				sim = fork();
				if (sim == 0) {
					struct opts so = *o;
					so.cmd = CMD_SIM;
					so.gdb_fd = lfd + 1;
					_exit(cmd_sim(&so));
				}
				gdb_close(lfd);
			}
			if (plfd >= 0) {
				fflush(stderr);
				prb = fork();
				if (prb == 0)
					_exit(dap_gdb_run(o, probe, plfd, NULL));
				gdb_close(plfd);
				plfd = -1;
			}
			pid = run_debugger(dbg, dname, lldb, init);
#endif
			if (pid > 0)
				waitpid(pid, &st, 0);
			if (sim > 0)
				waitpid(sim, NULL, 0);
			if (prb > 0)
				waitpid(prb, NULL, 0);
			rc = pid > 0 && WIFEXITED(st) ? WEXITSTATUS(st) : EXIT_USAGE;
		}
	}
	if (plfd >= 0)
		gdb_close(plfd);
	arena_free(&a);
	if (dir[0])
		remove_dir(dir, name);
	fflush(stdout);
	diag_summary();
	return rc;
}

int cmd_debug(const struct opts *o)
{
	if (o->gdb)
		return debug_probe_serve(o);
	if (o->dump)
		return debug_dump(o);
	if (o->regs)
		return debug_regs(o);
	if (o->decode)
		return debug_decode(o);
	return debug_launch(o);
}
