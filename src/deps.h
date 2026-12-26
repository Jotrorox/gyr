/* A project's dependencies (docs/deps.md): [deps] path and git entries,
 * the git cache under $GYR_HOME/deps, their entries in gyr.lock,
 * --locked, gyr check --deps, and the check of a package's requires and
 * tier against the target's capability set. */
#ifndef GYR_DEPS_H
#define GYR_DEPS_H

#include <stdint.h>
#include <stdio.h>

#include "diag.h"

struct program;
struct manifest;
struct ct_package;
int deps_compatible(const struct program *p, const struct ct_package *pk, char *why, size_t n);
struct host_manifest;

#define DEPS_MAX 32          /* packages in one program */
#define DEPS_MAX_PATH 1024

/* Locate the bundled packages beside std, honoring GYR_LIB. */
int deps_lib_dir(const char *std, char *buf, size_t cap);

struct deps_opts {
	int locked;     /* --locked: refuse a dependency gyr.lock does not record */
	int no_fetch;   /* gyr lsp: never run git (a missing cache entry is an error) */
	int dump;       /* --deps: print the table */
	FILE *out;      /* where the dump goes; NULL: stdout */
	const char *family; /* the part's family: which NAME.FAMILY.gyr files load (docs/manifest.md §19) */
	const char *target; /* --target: the part whose C ABI use c.NAME reads with (docs/bindgen.md §5) */
	const char *arch;   /* "riscv": NAME.riscv.gyr files in place of NAME.gyr (docs/manifest.md §24.10) */
	const char *host;   /* the host whose C ABI use c.NAME reads with (docs/host.md §19.2) */
	int wasm_scalar; /* use c.NAME: omit __wasm_simd128__ under --no-simd */
	const char *gpu_backend; /* the module gpu.backend names (docs/gpu.md §10.1) */
};

struct dep {
	char name[64];             /* the name use gives it */
	int git;
	int lib;                   /* lib = "NAME": src is NAME, of the lib/ beside std */
	char src[DEPS_MAX_PATH];   /* path, git source or lib package as written */
	char tag[128], rev[72];    /* git: one of them */
	char commit[72];           /* git: the resolved commit */
	char key[17];              /* git: the cache entry's name */
	char from[64];             /* the dependency that lists it; "" for the project */
	const char *dir;           /* canonical directory of the package */
	const char *shown;         /* the package as modules are loaded from it and shown:
				    * the path joined to its gyr.toml's directory, or the
				    * cache entry */
	int fetched;               /* git: fetched in this run (else a cache hit) */
	span sp;                   /* the [deps] key */
	uint32_t edges;            /* bit i: it lists dependency i */
};

struct deps {
	struct dep d[DEPS_MAX];
	int n;
};

/* Reads the [deps] of the project's gyr.toml (p->proj; p->toml set) and
 * resolves every dependency, transitively: path dependencies as
 * directories, git ones from the cache or fetched with git. Sets
 * p->deps and p->lock_deps; prints the table when o->dump. Returns the
 * number of errors reported. */
int deps_resolve(struct program *p, const struct deps_opts *o);

/* The dependency use reaches by name, or NULL. */
const struct dep *deps_find(const struct program *p, const char *name);

/* The requires of every package the program loaded (its gyr.toml's
 * [package] requires), checked against the grammar whatever the part:
 * a name that is no capability, a comparison written wrongly, a hal.X
 * that is no trait of hal.traits (which it loads). Call before
 * program_resolve(). Returns the number of errors reported
 * (docs/deps.md §7). */
int deps_check_requires(struct program *p);

/* Every package's requires and tier against the device's capability set,
 * its CAPS (docs/manifest.md §17): the manifest pass calls it. Returns
 * the number of errors reported (docs/deps.md §7). */
int deps_check_caps(struct program *p, const struct manifest *m);

/* The part's tier: the highest of the presets its set meets. */
uint8_t deps_tier(const struct manifest *m);

/* The capability set as one line, as the requires grammar writes it
 * ("ram = 512 B, flash = 8 KB, exact-timing, cores = 1"). */
void deps_caps_text(const struct manifest *m, char *buf, size_t n);

/* gyr test: 1 when the part or host p is built for lacks what the test
 * project's [project] requires (toml: its gyr.toml), why saying which. */
int deps_suite_unmet(const struct program *p, const char *toml, char *why, size_t cap);

/* Host capability equivalents (docs/host.md). */
int deps_check_host_caps(struct program *p, const struct host_manifest *h);
uint8_t deps_host_tier(const struct host_manifest *h);
void deps_host_caps_text(const struct host_manifest *h, char *buf, size_t n);

#endif
