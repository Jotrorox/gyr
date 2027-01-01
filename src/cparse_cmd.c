/* gyr cparse (docs/cparse.md §7): the bundled C parser as a command, the
 * [c] headers of gyr.toml, and the target's C ABI from its manifest. */

#define _XOPEN_SOURCE 700  /* realpath */

#include "bindgen.h"
#include "cparse.h"
#include "driver.h"
#include "host.h"
#include "macho.h"
#include "manifest.h"
#include "path.h"
#include "resolve.h"
#include "types.h"

#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

/* ---- gyr.toml ---------------------------------------------------------------- */

struct toml {
	uint32_t file;
	const char *s;
	uint32_t i, len;
};

static void toml_ws(struct toml *t, int newlines)
{
	for (;;) {
		while (t->i < t->len && (t->s[t->i] == ' ' || t->s[t->i] == '\t' || t->s[t->i] == '\r' ||
					 (newlines && t->s[t->i] == '\n')))
			t->i++;
		if (t->i < t->len && t->s[t->i] == '#') {
			while (t->i < t->len && t->s[t->i] != '\n')
				t->i++;
			continue;
		}
		return;
	}
}

static void toml_line(struct toml *t)
{
	while (t->i < t->len && t->s[t->i] != '\n')
		t->i++;
}

/* A basic string at t->i into buf: 0, or -1. */
static int toml_str(struct toml *t, char *buf, size_t cap)
{
	size_t n = 0;
	if (t->i >= t->len || t->s[t->i] != '"')
		return -1;
	t->i++;
	while (t->i < t->len && t->s[t->i] != '"' && t->s[t->i] != '\n') {
		char c = t->s[t->i++];
		if (c == '\\' && t->i < t->len)
			c = t->s[t->i++];
		if (n + 1 < cap)
			buf[n++] = c;
	}
	if (t->i >= t->len || t->s[t->i] != '"')
		return -1;
	t->i++;
	buf[n] = 0;
	return 0;
}

/* [c] headers = ["dir", ...], [c] defines = ["NAME=V", ...] (docs/
 * bindgen.md §5; into defs when not NULL) and, for the command, [target]
 * device, WebAssembly, Android or Darwin host of the gyr.toml at path. */
static int toml_read(const char *path, arena *a, const char **dirs, int max, struct cparse_target *target,
		     const char **defs, int maxdefs, int *ndefs)
{
	int file = diag_load_file(path);
	if (file < 0)
		return -1;
	const struct source_file *f = diag_file((uint32_t)file);
	struct toml t = {(uint32_t)file, f->text, 0, f->len};
	const char *slash = strrchr(path, '/');
	int base = slash ? (int)(slash - path + 1) : 0;
	int n = 0, bad = 0;
	char table[32] = "";
	while (t.i < t.len) {
		toml_ws(&t, 1);
		if (t.i >= t.len)
			break;
		if (t.s[t.i] == '[') {
			t.i++;
			toml_ws(&t, 0);
			uint32_t s = t.i;
			while (t.i < t.len && t.s[t.i] != ']' && t.s[t.i] != '\n')
				t.i++;
			uint32_t end = t.i;
			while (end > s && (t.s[end - 1] == ' ' || t.s[end - 1] == '\t'))
				end--;
			snprintf(table, sizeof table, "%.*s", (int)(end - s), t.s + s);
			toml_line(&t);
			continue;
		}
		uint32_t ka = t.i;
		while (t.i < t.len && (t.s[t.i] == '_' || t.s[t.i] == '-' || (t.s[t.i] >= 'a' && t.s[t.i] <= 'z') ||
				       (t.s[t.i] >= 'A' && t.s[t.i] <= 'Z') || (t.s[t.i] >= '0' && t.s[t.i] <= '9')))
			t.i++;
		uint32_t kb = t.i;
		toml_ws(&t, 0);
		int is_headers = !strcmp(table, "c") && kb - ka == 7 && !strncmp(t.s + ka, "headers", 7);
		int is_device = target && !strcmp(table, "target") && kb - ka == 6 && !strncmp(t.s + ka, "device", 6);
		int is_host = target && !strcmp(table, "target") && kb - ka == 4 && !strncmp(t.s + ka, "host", 4);
		int is_min = target && !strcmp(table, "ios") && kb - ka == 15 && !strncmp(t.s + ka, "minimum_version", 15);
		int android_min = target && !strcmp(table, "android") && kb - ka == 7 && !strncmp(t.s + ka, "min_sdk", 7);
		if (android_min && t.i < t.len && t.s[t.i] == '=') {
			t.i++;
			toml_ws(&t, 0);
			unsigned v = 0;
			while (t.i < t.len && v < 1000) {
				char c = t.s[t.i];
				if (c != '_' && (c < '0' || c > '9'))
					break;
				t.i++;
				if (c == '_')
					continue;
				v = 10 * v + (unsigned)(c - '0');
			}
			if (v >= ANDROID_MIN_SDK && v < 1000)
				target->android_minimum = v;
			toml_line(&t);
			continue;
		}
		int is_defines = defs && !strcmp(table, "c") && kb - ka == 7 && !strncmp(t.s + ka, "defines", 7);
		if (t.i >= t.len || t.s[t.i] != '=' || (!is_headers && !is_device && !is_host && !is_min && !is_defines)) {
			/* another table's line, which may be an array over several lines */
			int depth = 0;
			while (t.i < t.len && (t.s[t.i] != '\n' || depth > 0)) {
				if (t.s[t.i] == '"') {
					for (t.i++; t.i < t.len && t.s[t.i] != '"' && t.s[t.i] != '\n'; t.i++)
						if (t.s[t.i] == '\\')
							t.i++;
				} else if (t.s[t.i] == '[') {
					depth++;
				} else if (t.s[t.i] == ']') {
					depth--;
				} else if (t.s[t.i] == '#') {
					toml_line(&t);
					continue;
				}
				if (t.i < t.len)
					t.i++;
			}
			continue;
		}
		t.i++;
		toml_ws(&t, 0);
		span key = {t.file, ka, kb};
		char v[1024];
		if (is_device || is_host || is_min) {
			if (toml_str(&t, v, sizeof v) == 0) {
				if (is_min)
					target->ios_minimum = ios_minimum(v);
				else if (is_device || host_wasm_name(v) || host_android_name(v) || host_darwin_name(v))
					snprintf(target->name, sizeof target->name, "%.63s", v);
			}
			toml_line(&t);   /* what is wrong with [target] is gyr check's to say */
			continue;
		}
		if (is_defines) {
			/* macros defined before the headers, as -D does */
			int ok = t.i < t.len && t.s[t.i] == '[';
			for (t.i += ok; ok;) {
				toml_ws(&t, 1);
				if (t.i < t.len && t.s[t.i] == ']') {
					t.i++;
					break;
				}
				if (toml_str(&t, v, sizeof v) != 0 || !v[0] || v[0] == '=') {
					ok = 0;
					break;
				}
				if (*ndefs == maxdefs) {
					error_at(key, "[c] defines lists more than the %d macros there is room for", maxdefs);
					bad = 1;
					break;
				}
				defs[(*ndefs)++] = arena_strndup(a, v, strlen(v));
				toml_ws(&t, 1);
				if (t.i < t.len && t.s[t.i] == ',')
					t.i++;
			}
			if (!ok) {
				error_at(key, "[c] defines must be an array of macros, as in defines = [\"PICO_RP2040=1\"]");
				bad = 1;
			}
			toml_line(&t);
			continue;
		}
		if (t.i >= t.len || t.s[t.i] != '[') {
			error_at(key, "[c] headers must be an array of directories, as in headers = [\"vendor/include\"]");
			bad = 1;
			toml_line(&t);
			continue;
		}
		t.i++;
		for (;;) {
			toml_ws(&t, 1);
			if (t.i < t.len && t.s[t.i] == ']') {
				t.i++;
				break;
			}
			uint32_t va = t.i;
			if (toml_str(&t, v, sizeof v) != 0 || !v[0]) {
				error_at((span){t.file, va, va + 1}, "[c] headers must be an array of directories, as in "
					 "headers = [\"vendor/include\"]");
				bad = 1;
				toml_line(&t);
				break;
			}
			if (n == max) {
				error_at((span){t.file, va, t.i}, "[c] headers lists more than the %d directories there is "
					 "room for (CPP_MAX_DIRS = %d with those of -I)", max, CPP_MAX_DIRS);
				bad = 1;
				toml_line(&t);
				break;
			}
			/* relative to the gyr.toml that lists it */
			char full[2200];
			if (path_is_abs(v))
				snprintf(full, sizeof full, "%s", v);
			else
				snprintf(full, sizeof full, "%.*s%s", base, path, v);
			dirs[n++] = arena_strndup(a, full, strlen(full));
			toml_ws(&t, 1);
			if (t.i < t.len && t.s[t.i] == ',')
				t.i++;
		}
	}
	return bad ? -1 : n;
}

int cparse_toml_headers(const char *path, arena *a, const char **dirs, int max)
{
	return toml_read(path, a, dirs, max, NULL, NULL, 0, NULL);
}

int cparse_toml_c(const char *path, arena *a, const char **dirs, int max, const char **defs, int maxdefs,
		  int *ndefs, struct cparse_target *target)
{
	return toml_read(path, a, dirs, max, target, defs, maxdefs, ndefs);
}

void cabi_android_defines(uint32_t minimum, char *buf, size_t cap)
{
	snprintf(buf, cap, "#define __linux__ 1\n#define __ANDROID__ 1\n#define __ANDROID_API__ %u\n",
		 minimum ? minimum : ANDROID_MIN_SDK);
}

/* Apple headers test decimal deployment versions, e.g. iOS 17.4.1
 * is 170401. --abi alone identifies no particular Apple platform. */
void cabi_darwin_defines(const char *host, uint32_t minimum, char *buf, size_t cap)
{
	const char *ios = host_ios_name(host);
	buf[0] = 0;
	if (!host_darwin_name(host))
		return;
	uint32_t v = ios ? (minimum ? minimum : MACHO_IOS_DEFAULT_MINOS) : MACHO_DEFAULT_MINOS;
	uint32_t decimal = (v >> 16) * 10000 + ((v >> 8) & 255) * 100 + (v & 255);
	snprintf(buf, cap, "#define __ENVIRONMENT_%s_VERSION_MIN_REQUIRED__ %u\n"
		 "#define __ENVIRONMENT_OS_VERSION_MIN_REQUIRED__ %u\n%s",
		 ios ? "IPHONE_OS" : "MAC_OS_X", decimal, decimal,
		 ios && !strcmp(ios, "ios-sim-aarch64") ? "#define __APPLE_EMBEDDED_SIMULATOR__ 1\n" : "");
}

/* The gyr.toml of the project the header is in: in its directory or one
 * above, as a program's is found. */
static int find_toml(const char *input, char *path, size_t cap)
{
	const char *slash = strrchr(input, '/');
	char up[160] = "";
	for (int depth = 0; depth < 32; depth++) {
		char dir[1400];
		struct stat st;
		snprintf(dir, sizeof dir, "%.*s%s", slash ? (int)(slash - input + 1) : 0, input, up);
		snprintf(path, cap, "%sgyr.toml", dir);
		if (stat(path, &st) == 0 && S_ISREG(st.st_mode))
			return 1;
		char *real = realpath(dir[0] ? dir : ".", NULL);
		int top = !real || !strcmp(real, "/");
		free(real);
		if (top)
			break;
		strncat(up, "../", sizeof up - strlen(up) - 1);
	}
	return 0;
}

/* ---- the command ----------------------------------------------------------------- */

/* The C ABI of a part: its manifest's arch says which (docs/cparse.md §4.1). */
static const struct cabi *abi_of_target(const struct opts *o, const char *target, char *defines, size_t cap)
{
	struct opts d = *o;
	struct program p;
	int loaded;
	const struct cabi *abi = NULL;
	char arch[64] = "";
	d.ninputs = 0;
	d.target = target;
	d.need_part = 0;
	d.no_lock = 1;
	if (driver_front_end(&d, &p, &loaded) && p.manifest)
		snprintf(arch, sizeof arch, "%s", p.manifest->arch);
	else if (!diag_error_count())
		error_plain("%s: hal/devices/%s declares no DEVICE", cmd_name(o->cmd), target);
	types_reset();
	program_free(&p);
	if (!arch[0])
		return NULL;
	abi = cabi_of_arch(arch);
	cabi_arch_defines(arch, defines, cap);
	if (!abi)
		error_plain("%s: no C ABI is known for arch %s of target '%s' (give --abi NAME)", cmd_name(o->cmd), arch,
			    target);
	return abi;
}

int cparse_setup(const struct opts *o, arena *a, struct cparse_opts *co, char *arch_defines, size_t cap)
{
	const char **dirs = arena_alloc(a, CPP_MAX_DIRS * sizeof *dirs);
	const char **defs = arena_alloc(a, 2 * OPTS_MAX_C * sizeof *defs);
	int ndirs = 0, ndefs = 0;
	char toml[1600];
	struct cparse_target config = {0};
	for (int i = 0; i < o->nc_dirs; i++)
		dirs[ndirs++] = o->c_dirs[i];
	for (int i = 0; i < o->nc_defs; i++)
		defs[ndefs++] = o->c_defs[i];
	if (find_toml(o->inputs[0], toml, sizeof toml)) {
		int n = toml_read(toml, a, dirs + ndirs, CPP_MAX_DIRS - ndirs, &config, defs,
				  2 * OPTS_MAX_C, &ndefs);
		if (n > 0)
			ndirs += n;
	}
	const struct cabi *abi = cabi_default();
	const char *target = o->host ? o->host : o->target ? o->target : config.name;
	const char *wasm = host_wasm_name(target);
	arch_defines[0] = 0;
	if (o->abi) {
		abi = cabi_find(o->abi);
		if (!abi)
			error_plain("%s: no C ABI named '%s' (ilp32, avr, arm, rv32, wasm32, lp64, aarch64, "
				    "darwin-aarch64, sysv64, win64)", cmd_name(o->cmd), o->abi);
	} else if (wasm) {
		abi = cabi_find("wasm32");
	} else if (host_darwin_name(target)) {
		abi = cabi_find("darwin-aarch64");
	} else if (host_android_name(target)) {
		abi = cabi_find(strstr(target, "x86") ? "sysv64" : "aarch64");
	} else if (o->target || (!o->host && config.name[0])) {
		abi = abi_of_target(o, target, arch_defines, cap);
	}
	if (wasm && abi == cabi_find("wasm32"))
		cabi_wasm_defines(wasm, o->wasm_scalar, arch_defines, cap);
	if (host_android_name(target) && (abi == cabi_find("aarch64") || abi == cabi_find("sysv64")))
		cabi_android_defines(config.android_minimum, arch_defines, cap);
	if (abi == cabi_find("darwin-aarch64"))
		cabi_darwin_defines(target, config.ios_minimum, arch_defines, cap);
	memset(co, 0, sizeof *co);
	co->abi = abi;
	co->dirs = dirs;
	co->ndirs = ndirs;
	co->defs = defs;
	co->ndefs = ndefs;
	co->arch_defines = arch_defines;
	if (!abi)
		return EXIT_USAGE;
	return diag_error_count() ? EXIT_ERRORS : 0;
}

int cmd_cparse(const struct opts *o)
{
	if (o->ninputs == 0) {
		error_plain("cparse: no header (gyr cparse FILE.h... [--target PART | --abi NAME] [-I DIR]... "
			    "[-D NAME[=VALUE]]... [-E | --skipped | --deps | --asserts])");
		return EXIT_USAGE;
	}
	arena a = {0};
	int rc = EXIT_OK;
	char arch_defines[200];
	struct cparse_opts co;
	int setup = cparse_setup(o, &a, &co, arch_defines, sizeof arch_defines);
	if (setup) {
		diag_summary();
		arena_free(&a);
		return setup;
	}
	co.pp_out = o->pp_only ? stdout : NULL;
	struct cparse t;
	if (cparse_run(&t, &co, o->inputs, o->ninputs) != 0)
		rc = EXIT_USAGE;
	if (o->pp_only)
		;
	else if (o->asserts)
		cparse_dump_asserts(&t, stdout);
	else
		cparse_dump(&t, stdout, o->deps ? CPARSE_DUMP_FILES
				: o->skipped ? CPARSE_DUMP_SKIPPED
				: CPARSE_DUMP_DECLS | CPARSE_DUMP_SKIPPED | (o->verbose ? CPARSE_DUMP_BUILTIN : 0));
	fflush(stdout);
	cparse_free(&t);
	arena_free(&a);
	diag_summary();
	if (rc == EXIT_OK && diag_error_count())
		rc = EXIT_ERRORS;
	return rc;
}
