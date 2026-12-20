#ifndef GYR_LIBRARY_H
#define GYR_LIBRARY_H

#include "driver.h"
#include "json.h"

struct lib_dir {
	struct lib_dir *next;
	const char *name, *path;
};

const char *lib_join(arena *a, const char *dir, const char *name);
struct lib_dir *lib_dirs(arena *a, const char *dir);
int lib_exists(const char *path);
void lib_string(struct jw *w, const char *key, const char *value);
int cmd_lib(const struct opts *o);
int cmd_api(const struct opts *o);
void doc_modules(const char *dir, struct jw *w, int human);
int doc_run_example(const struct opts *o, const char *path, int tests);

/* One test image, including the test harness. -1 denotes no bound. */
struct measurement {
	int compiled, ran;
	uint32_t passed, failed;
	int64_t image, flash, ram, stack, data;
	arena *a;
	uint32_t nresident;
	uint64_t *resident;
	char reason[512];
};
void driver_measure(arena *a, const struct opts *o, const char *tests, int run, struct measurement *m);
int driver_has_riscv(const char *std, const char *name);

/* An exported revision, with the caller's repository-relative directory. */
struct revision {
	char tmp[4096], root[4120], dir[8192];
};
int revision_open(struct revision *r, const char *ref);
void revision_close(struct revision *r);
void lib_remove_tree(const char *path);

#endif
