/* Discovery, manifest edits and reports over the same package roots as use. */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "library.h"
#include "cabi.h"
#include "comptime.h"
#include "deps.h"
#include "host.h"
#include "manifest.h"
#include "types.h"

#include <ctype.h>
#include <dirent.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

const char *lib_join(arena *a, const char *dir, const char *name)
{
	size_t n = strlen(dir), cap = n + strlen(name) + 2;
	char *path = arena_alloc(a, cap);
	snprintf(path, cap, "%s%s%s", dir, n && dir[n-1] != '/' ? "/" : "", name);
	return path;
}

int lib_exists(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0;
}

struct lib_dir *lib_dirs(arena *a, const char *dir)
{
	DIR *dp = opendir(dir);
	if (!dp) {
		error_plain("cannot read directory '%s'", dir);
		return NULL;
	}
	struct lib_dir *list = NULL;
	struct dirent *e;
	while ((e = readdir(dp))) {
		if (*e->d_name == '.')
			continue;
		const char *path = lib_join(a, dir, e->d_name);
		struct stat st;
		if (stat(path, &st) || !S_ISDIR(st.st_mode))
			continue;
		struct lib_dir **at = &list;
		while (*at && strcmp((*at)->name, e->d_name) < 0)
			at = &(*at)->next;
		struct lib_dir *d = arena_alloc(a, sizeof *d);
		d->name = strrchr(path, '/') + 1;
		d->path = path;
		d->next = *at;
		*at = d;
	}
	closedir(dp);
	return list;
}

void lib_string(struct jw *w, const char *key, const char *value)
{
	jw_key(w, key);
	jw_str(w, value);
}

struct package {
	struct package *next;
	const char *name, *dir;
	struct ct_package pk;
	struct c_cfg native;
	struct ct_dep deps[CT_MAX_DEPS];
	int n;
};

static int contains(const char *s, const char *q)
{
	for (; *s; s++) {
		size_t i = 0;
		while (q[i] && tolower((unsigned char)s[i]) == tolower((unsigned char)q[i]))
			i++;
		if (!q[i])
			return 1;
	}
	return 0;
}

static struct package *catalog(arena *a, const struct opts *o, const char *name, const char *query)
{
	char dir[DEPS_MAX_PATH];
	if (deps_lib_dir(driver_std_dir(o), dir, sizeof dir)) {
		error_plain("lib: cannot locate bundled libraries, set GYR_LIB");
		return NULL;
	}
	struct package *head = NULL, **tail = &head;
	for (struct lib_dir *d = lib_dirs(a, dir); d; d = d->next) {
		const char *path = lib_join(a, d->path, "gyr.toml");
		if ((name && strcmp(name, d->name)) || !lib_exists(path))
			continue;
		struct package *p = arena_alloc(a, sizeof *p);
		p->name = d->name;
		char *absolute = realpath(d->path, NULL);
		p->dir = absolute ? arena_strndup(a, absolute, strlen(absolute)) : d->path;
		free(absolute);
		if (ct_package_load(path, &p->pk) || ct_deps_load(path, p->deps, CT_MAX_DEPS, &p->n) ||
		    cabi_dep_shared(&p->native, p->dir))
			continue;
		if (!lib_exists(lib_join(a, p->dir, "src")) || strcmp(p->pk.name, p->name)) {
			error_plain("lib: '%s' needs a matching package name and src/ directory", path);
			continue;
		}
		if (query && !contains(p->name, query) && !contains(p->pk.description, query))
			continue;
		*tail = p;
		tail = &p->next;
	}
	if (name && !head && !diag_error_count())
		error_plain("lib: unknown bundled package '%s'", name);
	return head;
}

/* Insert at the deps header. Remove exactly the lines identified by the
 * dependency parser, leaving comments and unrelated tables untouched. */
static int edit(arena *a, const struct opts *o, const char *path, int add, struct jw *w)
{
	struct ct_dep *ds = arena_alloc(a, CT_MAX_DEPS * sizeof *ds);
	int nd;
	if (ct_deps_load(path, ds, CT_MAX_DEPS, &nd))
		return EXIT_ERRORS;
	int file = diag_load_file(path);
	if (file < 0)
		return EXIT_ERRORS;
	const struct source_file *input = diag_file((uint32_t)file);
	const char *src = input->text;
	if (strlen(src) != input->len) {
		error_plain("lib: refusing to edit '%s' containing a NUL byte", path);
		return EXIT_ERRORS;
	}
	int drop[CT_MAX_DEPS] = {0}, changes = 0;
	const char *names[OPTS_MAX_INPUTS];
	for (int i = 1; i < o->ninputs; i++) {
		const char *key = o->inputs[i];
		for (int j = 1; j < i; j++)
			if (!strcmp(key, o->inputs[j])) {
				error_plain("lib: duplicate argument '%s'", key);
				return EXIT_USAGE;
			}
		int k = 0;
		while (k < nd && strcmp(ds[k].name, key))
			k++;
		if (add) {
			if (!*key || strlen(key) >= sizeof ds[0].name || isdigit((unsigned char)*key) ||
			    key[strspn(key, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz_0123456789")]) {
				error_plain("lib: invalid package name '%s'", key);
				return EXIT_USAGE;
			}
			if (!catalog(a, o, key, NULL))
				return EXIT_ERRORS;
			if (k < nd && ds[k].lib && !strcmp(ds[k].src, key))
				continue;
			if (k < nd || nd + changes >= CT_MAX_DEPS) {
				error_plain("lib: cannot add '%s': %s", key, k < nd ? "name already in use" :
					    "CT_MAX_DEPS limit exceeded");
				return EXIT_ERRORS;
			}
		} else {
			if (k == nd || !ds[k].lib) {
				error_plain("lib: '%s' is not a direct bundled dependency", key);
				return EXIT_ERRORS;
			}
			drop[k] = 1;
		}
		names[changes++] = key;
	}
	if (changes) {
		const char *nl = strstr(src, "\r\n") ? "\r\n" : "\n";
		char *tmp = arena_alloc(a, strlen(path) + 16);
		sprintf(tmp, "%s.XXXXXX", path);
		struct stat st;
		if (stat(path, &st)) {
			error_plain("lib: cannot read '%s'", path);
			return EXIT_ERRORS;
		}
		int fd = mkstemp(tmp);
#ifdef _WIN32
		FILE *out = fd >= 0 ? _fdopen(fd, "wb") : NULL;
#else
		FILE *out = fd >= 0 ? fdopen(fd, "wb") : NULL;
#endif
		if (!out) {
			if (fd >= 0) {
				close(fd);
				remove(tmp);
			}
			error_plain("lib: cannot create temporary manifest beside '%s'", path);
			return EXIT_ERRORS;
		}
		int inserted = 0;
		for (const char *s = src; ; ) {
			const char *end = s + strcspn(s, "\n");
			end += *end == '\n';
			const char *key = s + strspn(s, " \t");
			int omit = 0;
			for (int k = 0; k < nd; k++)
				if (drop[k] && src + ds[k].sp.start >= s && src + ds[k].sp.start < end)
					omit = 1;
			if (!omit)
				fwrite(s, 1, (size_t)(end - s), out);
			if (add && !inserted && (!*s || !strncmp(key, "[deps]", 6))) {
				if (end > src && end[-1] != '\n')
					fputs(nl, out);
				if (!*s)
					fprintf(out, "%s[deps]%s", nl, nl);
				for (int i = 0; i < changes; i++)
					fprintf(out, "%s = { lib = \"%s\" }%s", names[i], names[i], nl);
				inserted = 1;
			}
			if (!*s)
				break;
			s = end;
		}
		int bad = ferror(out);
		bad |= fclose(out) != 0;
#ifndef _WIN32
		bad |= chmod(tmp, st.st_mode & 0777) != 0;
#endif
		int expected = nd + (add ? changes : -changes);
		if (bad || ct_deps_load(tmp, ds, CT_MAX_DEPS, &nd) || nd != expected || rename(tmp, path)) {
			remove(tmp);
			error_plain("lib: cannot update '%s'", path);
			return EXIT_ERRORS;
		}
	}
	jw_key(w, add ? "added" : "removed");
	jw_arr(w);
	for (int i = 0; i < changes; i++) {
		jw_str(w, names[i]);
		if (!o->json)
			printf("%s %s\n", add ? "added" : "removed", names[i]);
	}
	jw_end(w);
	if (!changes && !o->json)
		puts("Dependencies already present.");
	return 0;
}

static void diagnostic(void *ctx, const char *level, span sp, const char *msg)
{
	(void)sp;
	struct jw *w = ctx;
	jw_obj(w);
	lib_string(w, "level", level);
	lib_string(w, "message", msg);
	jw_end(w);
}

/* Outside a project, inspect the installation itself without fetching
 * packages, changing lockfiles or running library code. */
static int installed(arena *a, const struct opts *o, struct jw *w, int doctor)
{
	struct package *pkgs = catalog(a, o, NULL, NULL);
	if (!pkgs && !diag_error_count())
		error_plain("lib: no bundled packages found");
	jw_key(w, "packages");
	jw_arr(w);
	for (struct package *p = pkgs; p; p = p->next) {
		jw_obj(w);
		lib_string(w, "name", p->name);
		jw_key(w, "dependencies");
		jw_arr(w);
		if (!o->json)
			printf("%s", p->name);
		for (int i = 0; i < p->n; i++) {
			jw_str(w, p->deps[i].name);
			if (!o->json)
				printf("%s%s", i ? ", " : " -> ", p->deps[i].name);
		}
		if (!o->json)
			puts("");
		jw_end(w);
		jw_end(w);
		if (doctor) {
			struct program q = {.proj = lib_join(a, p->dir, ""),
				.root = lib_join(a, p->dir, "src/"), .toml = 1, .std = driver_std_dir(o)};
			struct deps_opts dop = {.no_fetch = 1};
			deps_resolve(&q, &dop);
			arena_free(&q.a);
		}
	}
	jw_end(w);
	if (!o->json && doctor && !diag_error_count())
		puts("Bundled dependencies OK");
	return diag_error_count() ? EXIT_ERRORS : 0;
}

static int project(arena *a, const struct opts *o, struct jw *w, int doctor, int change)
{
	char proj[DEPS_MAX_PATH];
	if (!program_find_proj("gyr.toml", proj, sizeof proj)) {
		if (!change)
			return installed(a, o, w, doctor);
		error_plain("lib: no gyr.toml in this directory or its parents");
		return EXIT_USAGE;
	}
	if (change)
		return edit(a, o, lib_join(a, proj, "gyr.toml"), change > 0, w);
	struct program p = {.proj = proj, .toml = 1, .std = driver_std_dir(o)};
	p.root = lib_join(a, proj, "src/");
	if (!lib_exists(p.root))
		p.root = proj;
	struct deps_opts dop = {.no_fetch = 1, .locked = o->locked};
	deps_resolve(&p, &dop);
	ct_toml_features(&p, &p.cfg);
	/* Check declared dependencies even before the first use is written.
	 * With no entry point, load just the selected target as host/device
	 * list does. */
	struct program checked = {0};
	int loaded = 0, compatible = 0;
	char device[64] = "", host[64] = "";
	if (doctor && !diag_error_count()) {
		const char *main = lib_join(a, p.root, "main.gyr");
		struct opts d = *o;
		d.cmd = CMD_CHECK;
		d.no_lock = 1;
		d.ninputs = 0;
		if (lib_exists(main))
			d.inputs[d.ninputs++] = main;
		else if (!d.host && !d.target) {
			ct_toml_device(&p, device, sizeof device);
			ct_toml_host(&p, host, sizeof host);
			d.target = *device ? device : NULL;
			d.host = *host ? host : NULL;
		}
		if (d.ninputs || d.target || d.host) {
			int rc;
			loaded = 1;
			compatible = driver_front_end(&d, &checked, &rc) &&
				(checked.host_mf || checked.manifest);
		}
	}
	jw_key(w, "dependencies");
	jw_arr(w);
	for (int i = 0; p.deps && i < p.deps->n; i++) {
		const struct dep *d = &p.deps->d[i];
		const char *kind = d->lib ? "lib" : d->git ? "git" : "path";
		jw_obj(w);
		lib_string(w, "name", d->name);
		lib_string(w, "kind", kind);
		lib_string(w, "source", d->src);
		lib_string(w, "from", d->from);
		if (!o->json)
			printf("%s -> %s (%s %s)\n", *d->from ? d->from : "project", d->name, kind, d->src);
		jw_key(w, "dependencies");
		jw_arr(w);
		for (int j = 0; j < p.deps->n; j++)
			if (d->edges & (1u << j)) {
				jw_str(w, p.deps->d[j].name);
				if (!o->json && strcmp(d->name, p.deps->d[j].from))
					printf("%s -> %s\n", d->name, p.deps->d[j].name);
			}
		jw_end(w);
		jw_end(w);
		if (doctor) {
			struct ct_package pk;
			ct_package_load(lib_join(a, d->dir, "gyr.toml"), &pk);
			char why[512];
			if (compatible && !deps_compatible(&checked, &pk, why, sizeof why))
				error_plain("lib: %s is incompatible with %s: %s", d->name,
					    checked.host_mf ? checked.host_mf->name : checked.manifest->name, why);
			for (int j = 0; j < pk.nfeatures; j++) {
				int found = 0;
				for (uint32_t k = 0; k < p.cfg.nstd_features; k++)
					found |= !strcmp(pk.features[j], p.cfg.std_features[k]);
				if (!found)
					error_plain("lib: %s requires [std] feature %s", d->name, pk.features[j]);
			}
		}
	}
	jw_end(w);
	if (loaded) {
		types_reset();
		program_free(&checked);
	}
	if (!o->json && !diag_error_count() && (doctor || !p.deps))
		puts(doctor ? "Dependencies OK" : "No dependencies");
	arena_free(&p.a);
	return diag_error_count() ? EXIT_ERRORS : 0;
}

struct target {
	struct target *next;
	const char *name;
	int host;
	struct program p;
};

static int matches(const char *token, size_t n, const char *name)
{
	if (n == 6 && !strncmp(token, "native", n) && host_native_name())
		return !strcmp(host_native_name(), name);
	if (n < 64 && host_wasm_name(name)) {
		char word[64];
		memcpy(word, token, n);
		word[n] = '\0';
		const char *wasm = host_wasm_name(word);
		return wasm && !strcmp(wasm, name);
	}
	return n == strlen(name) && !strncmp(token, name, n);
}

static int selected(const char *list, const char *name)
{
	if (!strcmp(list, "all"))
		return 1;
	while (*list) {
		size_t n = strcspn(list, ",");
		if (matches(list, n, name))
			return 1;
		list += n;
		if (*list)
			list++;
	}
	return 0;
}

/* Read the actual target manifests, including secondary architectures. */
static struct target *targets(arena *a, const struct opts *o, const char *list)
{
	const char *std = driver_std_dir(o);
	struct target *head = NULL, **tail = &head;
	if (!std || !list) {
		error_plain("lib: cannot locate targets, give --std DIR and --targets LIST");
		return NULL;
	}
	for (int host = 1; host >= 0; host--) {
		const char *dir = lib_join(a, std, host ? "hal/hosts" : "hal/devices");
		if (!lib_exists(dir))
			continue;
		for (struct lib_dir *d = lib_dirs(a, dir); d; d = d->next) {
			int variants = 1 + (!host && driver_has_riscv(std, d->name));
			for (int v = 0; v < variants; v++) {
				char *name = arena_alloc(a, strlen(d->name) + 8);
				sprintf(name, "%s%s", d->name, v ? "-riscv" : "");
				if (host && strchr(name, '_'))
					*strchr(name, '_') = '-';
				if (!selected(list, name))
					continue;
				struct target *t = arena_alloc(a, sizeof *t);
				t->name = name;
				t->host = host;
				*tail = t;
				tail = &t->next;
				struct opts opts = {.cmd = host ? CMD_HOST : CMD_DEVICE, .std = std,
					.argv0 = o->argv0, .host = host ? name : NULL,
					.target = host ? NULL : name, .no_lock = 1};
				int rc;
				if (!driver_front_end(&opts, &t->p, &rc) && !diag_error_count())
					error_plain("lib: cannot read target '%s'", name);
				types_reset();
			}
		}
	}
	if (strcmp(list, "all")) {
		for (;;) {
			size_t n = strcspn(list, ",");
			struct target *t = head;
			while (t && !matches(list, n, t->name))
				t = t->next;
			if (!t)
				error_plain("lib: unknown target '%.*s'", (int)n, list);
			if (!list[n])
				break;
			list += n + 1;
		}
	}
	return head;
}

static void requirements(struct jw *w, const struct package *p, int human)
{
	const struct ct_package *pk = &p->pk;
	jw_key(w, "tier");
	if (pk->tier < 0)
		jw_null(w);
	else
		jw_int(w, pk->tier);
	for (int i = 0; i < 3; i++) {
		const char *key = i == 0 ? "requires" : i == 1 ? "features" : "native";
		jw_key(w, key);
		jw_arr(w);
		if (human)
			printf("  %s:", key);
		int count = i == 0 ? pk->nrequires : i == 1 ? pk->nfeatures : (int)p->native.nshared;
		for (int j = 0; j < count; j++) {
			if (i == 2) {
				static const char *const os[] = {
					[0] = "all", [HOST_OS_LINUX + 1] = "linux", [HOST_OS_MACOS + 1] = "macos",
					[HOST_OS_WINDOWS + 1] = "windows", [HOST_OS_IOS + 1] = "ios",
					[HOST_OS_ANDROID + 1] = "android"
				};
				const char *platform = os[p->native.shared[j].os_only];
				jw_obj(w);
				lib_string(w, "os", platform);
				lib_string(w, "name", p->native.shared[j].name);
				jw_end(w);
				if (human)
					printf(" %s/%s", platform, p->native.shared[j].name);
			} else {
				const char *s = i ? pk->features[j] : pk->requires[j];
				jw_str(w, s);
				if (human)
					printf(" %s", s);
			}
		}
		if (human)
			puts(count ? "" : " none declared");
		jw_end(w);
	}
}

static void info(arena *a, struct jw *w, const struct package *p, struct target *ts, int human)
{
	char why[256];
	jw_key(w, "targets");
	jw_arr(w);
	if (human)
		printf("  compatible by manifest:");
	for (struct target *t = ts; t; t = t->next)
		if (deps_compatible(&t->p, &p->pk, why, sizeof why)) {
			jw_str(w, t->name);
			if (human)
				printf(" %s", t->name);
		}
	jw_end(w);
	jw_key(w, "dependencies");
	jw_arr(w);
	if (human)
		printf("\n  dependencies:");
	for (int i = 0; i < p->n; i++) {
		jw_str(w, p->deps[i].name);
		if (human)
			printf(" %s", p->deps[i].name);
	}
	jw_end(w);
	if (human)
		printf("\n  public modules:");
	jw_key(w, "modules");
	jw_arr(w);
	doc_modules(p->dir, w, human);
	jw_end(w);
	const char *readme = lib_join(a, p->dir, "README.md");
	const char *doc = lib_exists(readme) ? readme : lib_join(a, p->dir, "src");
	lib_string(w, "documentation", doc);
	if (human)
		printf("\n  documentation: %s (gyr doc %s)\n  examples:", doc, p->dir);
	jw_key(w, "examples");
	jw_arr(w);
	const char *candidates[] = {"examples", "README.md", "tests"};
	for (size_t i = 0; i < 3; i++) {
		const char *path = lib_join(a, p->dir, candidates[i]);
		if (lib_exists(path)) {
			jw_str(w, path);
			if (human)
				printf(" %s", path);
		}
	}
	/* In a checkout the runnable projects live alongside lib/. */
	const char *parent = strrchr(p->dir, '/');
	const char *base = parent ? arena_strndup(a, p->dir, (size_t)(parent - p->dir)) : "";
	const char *examples = lib_join(a, base, "../examples");
	if (lib_exists(examples)) {
		struct ct_dep *deps = arena_alloc(a, CT_MAX_DEPS * sizeof *deps);
		for (struct lib_dir *e = lib_dirs(a, examples); e; e = e->next) {
			const char *manifest = lib_join(a, e->path, "gyr.toml");
			int n;
			if (!lib_exists(manifest) || ct_deps_load(manifest, deps, CT_MAX_DEPS, &n))
				continue;
			for (int k = 0; k < n; k++) {
				if (strcmp(deps[k].name, p->name))
					continue;
				char *abs = realpath(e->path, NULL);
				jw_str(w, abs ? abs : e->path);
				if (human)
					printf(" %s", abs ? abs : e->path);
				free(abs);
				break;
			}
		}
	}
	jw_end(w);
	if (human)
		puts("");
}

static void metrics(struct jw *w, const struct measurement *m, const struct measurement *old,
		    int human)
{
	const int64_t now[] = {m->image, m->flash, m->ram, m->stack, m->data};
	const int64_t base[] = {old->image, old->flash, old->ram, old->stack, old->data};
	const char *names[] = {"image", "flash", "ram", "stack", "data_stack"};
	for (int i = 0; i < 5; i++) {
		jw_key(w, names[i]);
		if (now[i] < 0 || !m->compiled) {
			jw_null(w);
			if (human)
				printf(" %s=-", names[i]);
		} else {
			jw_int(w, now[i]);
			if (human)
				printf(" %s=%" PRId64, names[i], now[i]);
			if (old->compiled && base[i] >= 0) {
				char delta[32];
				snprintf(delta, sizeof delta, "%s_delta", names[i]);
				jw_key(w, delta);
				jw_int(w, now[i] - base[i]);
				if (human)
					printf(" (%+" PRId64 ")", now[i] - base[i]);
			}
		}
	}
}

static int matrix(arena *a, const struct opts *o, struct package *pkgs, struct target *ts,
		  struct jw *w, int size)
{
	struct revision rev = {0};
	if (!ts) {
		error_plain("lib: no matching targets");
		return EXIT_USAGE;
	}
	if (o->nwasi || o->wasm_scalar) {
		const struct target *t = ts;
		while (t && (!t->host || !host_wasm_name(t->name)))
			t = t->next;
		if (!t) {
			error_plain("lib matrix: --wasi-dir, --wasi-env and --no-simd require a WebAssembly target");
			return EXIT_USAGE;
		}
	}
	if (o->compare) {
		if (revision_open(&rev, o->compare))
			return EXIT_ERRORS;
		lib_string(w, "compare", o->compare);
		if (!lib_exists(lib_join(a, rev.root, "lib"))) {
			error_plain("lib: no lib/ at revision '%s'", o->compare);
			revision_close(&rev);
			return EXIT_ERRORS;
		}
	}
	int rc = 0;
	lib_string(w, "workload", "test image");
	jw_key(w, "results");
	jw_arr(w);
	if (!o->json)
		puts("Test images in bytes (RAM = statics, data_stack = region, - = unavailable)");
	for (struct package *p = pkgs; p; p = p->next) {
		if (!o->json) {
			printf("%s", p->name);
			if (p->pk.tier >= 0)
				printf("  tier %d", p->pk.tier);
			puts("");
		}
		for (struct target *t = ts; t; t = t->next) {
			struct opts d = *o;
			d.host = t->host ? t->name : NULL;
			d.target = t->host ? NULL : t->name;
			/* A mixed matrix passes WASI grants only to the Wasm runners. */
			if (!t->host || !host_wasm_name(t->name))
				d.nwasi = d.wasm_scalar = 0;
			struct measurement m = {0}, old = {0};
			int compatible = deps_compatible(&t->p, &p->pk, m.reason, sizeof m.reason);
			const char *suite = !t->host && p->pk.device_test[0] ?
				lib_join(a, "tests", p->pk.device_test) : "tests";
			if (compatible) {
				const char *missing = NULL;
				for (int k = 0; k < p->pk.nfixtures; k++)
					if (!lib_exists(p->pk.fixtures[k]))
						missing = p->pk.fixtures[k];
				driver_measure(a, &d, lib_join(a, p->dir, suite), !size && !missing, &m);
				if (!size && missing && m.compiled)
					snprintf(m.reason, sizeof m.reason, "missing test fixture '%s' (see %s/tests)",
						 missing, p->dir);
				if (o->compare) {
					const char *std = lib_join(a, rev.root, "std");
					if (lib_exists(std))
						d.std = std;
					const char *dir = lib_join(a, lib_join(a, rev.root, "lib"), p->name);
					driver_measure(a, &d, lib_join(a, dir, suite), 0, &old);
				}
			}
			const char *status = !compatible ? "incompatible" : !m.compiled ? "build failed" :
				m.failed ? "failed" : m.ran ? "passed" : size ? "built" : "not run";
			if ((size && !m.compiled) || m.failed || (o->compare && compatible && !old.compiled))
				rc = EXIT_ERRORS;
			jw_obj(w);
			lib_string(w, "package", p->name);
			lib_string(w, "target", t->name);
			lib_string(w, "status", status);
			lib_string(w, "suite", suite);
			lib_string(w, "reason", m.reason);
			requirements(w, p, !o->json && t == ts);
			jw_key(w, "compiled");
			jw_bool(w, m.compiled);
			jw_key(w, "ran");
			jw_bool(w, m.ran);
			jw_key(w, "passed");
			jw_int(w, m.passed);
			jw_key(w, "failed");
			jw_int(w, m.failed);
			if (!o->json) {
				printf("  %-17s %-13s %s", t->name, status, suite);
				if (m.ran)
					printf(" %u passed, %u failed", m.passed, m.failed);
			}
			metrics(w, &m, &old, !o->json && m.compiled);
			if (m.nresident) {
				jw_key(w, "data_stack_high_water");
				jw_arr(w);
				if (!o->json)
					printf(" resident high-water=[");
				for (uint32_t k = 0; k < m.nresident; k++) {
					jw_int(w, (int64_t)m.resident[k]);
					if (!o->json)
						printf("%s%" PRIu64, k ? "," : "", m.resident[k]);
				}
				jw_end(w);
				if (!o->json)
					printf("]");
			}
			if (old.reason[0])
				lib_string(w, "baseline_error", old.reason);
			jw_end(w);
			if (!o->json) {
				if (*m.reason)
					printf("  %s", m.reason);
				if (*old.reason)
					printf("  baseline: %s", old.reason);
				puts("");
			}
		}
	}
	jw_end(w);
	revision_close(&rev);
	return rc;
}

static int dispatch(arena *a, const struct opts *o, struct jw *w)
{
	int size = o->cmd == CMD_SIZE;
	const char *sub = size ? "matrix" : o->ninputs ? o->inputs[0] : "";
	int n = o->ninputs - !size;
	const char *arg = n > 0 ? o->inputs[!size] : NULL;
	int report = !strcmp(sub, "matrix"), details = !strcmp(sub, "info");
	int change = !strcmp(sub, "add") ? 1 : !strcmp(sub, "remove") ? -1 : 0;
	int doctor = !strcmp(sub, "doctor");
	if ((!report && (o->targets || o->compare || o->nwasi)) ||
	    (o->targets && (o->target || o->host)) || (o->target && o->host))
		goto usage;
	if ((!n && (doctor || !strcmp(sub, "tree"))) || (change && n > 0))
		return project(a, o, w, doctor, change);
	int search = !strcmp(sub, "search");
	if (!((!strcmp(sub, "list") && !n) || ((search || details) && n == 1) ||
	      (report && n <= 1 && (!size || n == 1))))
		goto usage;
	struct package *pkgs = catalog(a, o, search ? NULL : arg, search ? arg : NULL);
	if (diag_error_count())
		return EXIT_ERRORS;
	struct target *ts = NULL;
	if (report || details) {
		const char *list = o->targets ? o->targets : o->host ? o->host : o->target ? o->target :
			size ? host_native_name() : "all";
		ts = targets(a, o, list);
	}
	int rc = 0;
	if (diag_error_count())
		rc = EXIT_ERRORS;
	else if (report)
		rc = matrix(a, o, pkgs, ts, w, size);
	else {
		jw_key(w, "packages");
		jw_arr(w);
		for (struct package *p = pkgs; p; p = p->next) {
			jw_obj(w);
			lib_string(w, "name", p->name);
			lib_string(w, "version", p->pk.version);
			lib_string(w, "description", p->pk.description);
			if (!o->json) {
				printf("%-16s %-8s", p->name, p->pk.version);
				if (p->pk.tier >= 0)
					printf(" tier %d", p->pk.tier);
				printf("  %s\n", p->pk.description);
			}
			requirements(w, p, details && !o->json);
			if (details)
				info(a, w, p, ts, !o->json);
			jw_end(w);
		}
		jw_end(w);
	}
	for (struct target *t = ts; t; t = t->next)
		program_free(&t->p);
	return rc;
usage:
	error_plain("expected gyr lib list | search TERM | info NAME | add/remove NAME... | tree | "
		    "doctor | matrix [NAME] [--targets LIST], or gyr size --lib NAME");
	return EXIT_USAGE;
}

int cmd_lib(const struct opts *o)
{
	arena a = {0};
	struct jw w = {0}, errors = {0};
	jw_obj(&w);
	jw_arr(&errors);
	if (o->json)
		diag_set_sink(diagnostic, &errors);
	int rc = dispatch(&a, o, &w);
	diag_set_sink(NULL, NULL);
	if (!rc && diag_error_count())
		rc = EXIT_ERRORS;
	jw_end(&errors);
	jw_key(&w, "diagnostics");
	jw_json(&w, errors.buf, errors.len);
	jw_key(&w, "ok");
	jw_bool(&w, !rc);
	jw_end(&w);
	if (o->json)
		puts(w.buf);
	jw_free(&w);
	jw_free(&errors);
	arena_free(&a);
	return rc;
}
