/* Name resolution. A clean golden case proves nothing was reported; this
 * checks that what was attached is right:
 *
 *   - in test/resolve/ok.gyr and every module it loads, each identifier in
 *     a reference position has a decl, and chosen names point where they
 *     should;
 *   - a module split over two files shares one namespace, in both
 *     directions, and a name defined in both files is a duplicate.
 *
 * usage: test_resolve DIR   (DIR is test/resolve) */

#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE  /* mkdtemp on macOS */

#include "resolve.h"
#include "check.h"
#include "deps.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static int missing;  /* reference identifiers without a decl */

/* Visits x; slots that hold names rather than references are skipped. */
static void walk(struct node *x, void (*fn)(struct node *, void *), void *ctx)
{
	if (!x)
		return;
	switch (x->kind) {
	case N_USE: case N_OPAQUE: case N_ATTR:
		return;
	case N_STRUCT:     /* b: layout */
		walk(x->a, fn, ctx);
		break;
	case N_BINDING:    /* d: memory space */
		walk(x->a, fn, ctx);
		walk(x->b, fn, ctx);
		walk(x->c, fn, ctx);
		break;
	case N_TY_REF:     /* b: memory space */
		walk(x->a, fn, ctx);
		walk(x->c, fn, ctx);
		walk(x->d, fn, ctx);
		break;
	default:
		walk(x->a, fn, ctx);
		walk(x->b, fn, ctx);
		walk(x->c, fn, ctx);
		walk(x->d, fn, ctx);
		break;
	}
	for (uint32_t i = 0; i < x->n; i++)
		walk(x->list[i], fn, ctx);
	fn(x, ctx);
}

static void require_decl(struct node *x, void *ctx)
{
	(void)ctx;
	if (x->kind == N_IDENT && strcmp(x->name, "_") != 0 && !x->decl) {
		uint32_t line, col;
		diag_line_col(x->sp.file, x->sp.start, &line, &col);
		fprintf(stderr, "%s:%u:%u: '%s' has no decl\n", diag_file(x->sp.file)->name,
			line, col, x->name);
		missing++;
	}
}

struct expect {
	const char *name;
	enum decl_kind kind;
	const char *module;  /* owning module (or the module named), NULL: any */
	int seen;
	int wrong;
};

static void check_named(struct node *x, void *ctx)
{
	struct expect *e = ctx;
	if ((x->kind != N_IDENT && x->kind != N_MEMBER && x->kind != N_REST) || !x->decl ||
	    strcmp(x->name, e->name) != 0)
		return;
	e->seen++;
	if (x->decl->kind != e->kind ||
	    (e->module && (!x->decl->mod || strcmp(x->decl->mod->name, e->module) != 0)))
		e->wrong++;
}

struct same {
	struct decl *first;
	int count, differ;
};

static void same_c(struct node *x, void *ctx)
{
	struct same *s = ctx;
	if (x->kind != N_IDENT || strcmp(x->name, "c") != 0)
		return;
	if (!s->count++)
		s->first = x->decl;
	else if (x->decl != s->first)
		s->differ = 1;
}

static void walk_program(struct program *p, void (*fn)(struct node *, void *), void *ctx)
{
	for (uint32_t i = 0; i < p->nmods; i++)
		for (uint32_t j = 0; j < p->mods[i]->nfiles; j++)
			walk(p->mods[i]->files[j].root, fn, ctx);
}

static void test_ok(const char *dir)
{
	char path[1024], std[1024];
	snprintf(path, sizeof path, "%s/ok.gyr", dir);
	snprintf(std, sizeof std, "%s/stdlib", dir);
	const char *files[] = {path};
	int before = diag_error_count();
	struct program p;
	CHECK(program_load(&p, files, 1, std) == 0);
	CHECK(p.parse_errors == 0);
	program_resolve(&p);
	CHECK(diag_error_count() == before);

	/* main, sensor, util, hal.gpio, aht20 */
	CHECK(p.nmods == 5);
	walk_program(&p, require_decl, NULL);
	CHECK(missing == 0);

	struct expect want[] = {
		{"read", DK_FN, "sensor", 0, 0},           /* imported item */
		{"LIMIT", DK_CONST, "sensor", 0, 0},       /* pattern constant and sensor.LIMIT */
		{"sample", DK_FN, "sensor", 0, 0},         /* from the other file of sensor */
		{"OFFSET", DK_CONST, "sensor", 0, 0},      /* declared after its use */
		{"gpio", DK_MODULE, "hal.gpio", 0, 0},     /* module import */
		{"u", DK_MODULE, "util", 0, 0},            /* use util.{self as u} */
		{"Dev", DK_STRUCT, "aht20", 0, 0},         /* member of a module: aht20.Dev */
		{"Level", DK_ENUM, "main", 0, 0},
		{"count", DK_STATIC, "main", 0, 0},
		{"prev", DK_LOCAL, NULL, 0, 0},            /* if let */
		{"rest", DK_LOCAL, NULL, 0, 0},            /* ..rest */
		{"left", DK_LOCAL, NULL, 0, 0},            /* field shorthand in a pattern */
		{"N", DK_PARAM, NULL, 0, 0},               /* comptime param used in a type */
		{"T", DK_GENERIC, NULL, 0, 0},
		{"acc", DK_PARAM, NULL, 0, 0},             /* trailing block parameter */
		{"None", DK_BUILTIN, NULL, 0, 0},
	};
	for (size_t i = 0; i < sizeof want / sizeof *want; i++) {
		walk_program(&p, check_named, &want[i]);
		if (!want[i].seen || want[i].wrong)
			fprintf(stderr, "'%s': seen %d, wrong %d\n", want[i].name, want[i].seen,
				want[i].wrong);
		CHECK(want[i].seen > 0);
		CHECK(want[i].wrong == 0);
	}

	struct node *main_fn = NULL;
	struct node *root = p.mods[0]->files[0].root;
	for (uint32_t i = 0; i < root->n; i++)
		if (root->list[i]->kind == N_FN && strcmp(root->list[i]->name, "main") == 0)
			main_fn = root->list[i];
	CHECK(main_fn != NULL);
	if (main_fn) {
		CHECK(main_fn->attrs && main_fn->attrs->list[0]->op == ATTR_TEST + 1);
		/* `Level.Ok(c) | Level.Hot(c) => ...c...`: one local for all. */
		struct same s = {0};
		walk(main_fn->c, same_c, &s);
		CHECK(s.count == 3 && !s.differ);
	}
	program_free(&p);
}

static void write_file(const char *path, const char *text)
{
	FILE *f = fopen(path, "w");
	CHECK(f != NULL);
	if (f) {
		fputs(text, f);
		fclose(f);
	}
}

/* Project in a temporary directory: main.gyr uses module m, split over two
 * files that call each other. */
static void test_split_module(void)
{
	const char *tmp = getenv("TMPDIR");
	char root[200];
	snprintf(root, sizeof root, "%s/gyr_resolve_XXXXXX", tmp && *tmp ? tmp : "/tmp");
	if (!mkdtemp(root)) {
		CHECK(!"mkdtemp failed");
		return;
	}
	char p1[256], p2[256], p3[256], p4[256], dir[256];
	snprintf(p1, sizeof p1, "%s/gyr.toml", root);
	snprintf(dir, sizeof dir, "%s/m", root);
	snprintf(p2, sizeof p2, "%s/m/a.gyr", root);
	snprintf(p3, sizeof p3, "%s/m/b.gyr", root);
	snprintf(p4, sizeof p4, "%s/main.gyr", root);
	write_file(p1, "");
	CHECK(mkdir(dir, 0700) == 0);
	write_file(p2, "pub fn f() -> u8 { g() }\nprogram blink { wait 2 }\n");
	write_file(p3, "fn g() -> u8 { K }\nconst K: u8 = 1\n");
	write_file(p4, "use m\nfn main() { m.f() }\n");

	const char *files[] = {p4};
	struct program p;
	module_cache_enable(1);
	int before = diag_error_count();
	CHECK(program_load(&p, files, 1, NULL) == 0);
	program_resolve(&p);
	CHECK(diag_error_count() == before);
	CHECK(p.nmods == 2);
	struct expect f = {"f", DK_FN, "m", 0, 0}, g = {"g", DK_FN, "m", 0, 0};
	walk_program(&p, check_named, &f);
	walk_program(&p, check_named, &g);
	CHECK(f.seen == 1 && !f.wrong);  /* the MEMBER m.f */
	CHECK(g.seen == 1 && !g.wrong);
	program_free(&p);

	/* A discovery load needs the signature and imports but no bodies.
	 * The next ordinary load must still see the complete snapshots. */
	CHECK(module_cache_hits() == 0);
	module_cache_discovery(1);
	CHECK(program_load(&p, files, 1, NULL) == 0);
	module_cache_discovery(0);
	CHECK(module_cache_hits() == 3 && p.nmods == 2);
	struct node *sig = p.mods[1]->files[0].root->list[0];
	CHECK(sig->kind == N_FN && sig->b && !sig->c);
	program_free(&p);

	/* The edit leaves two snapshots reusable. Resolve their names anew,
	 * including the reference in a.gyr to the changed sibling b.gyr. */
	write_file(p3, "fn g() -> u8 { K }\nconst K: u8 = 2\n");
	uint32_t old_files = diag_file_count();
	CHECK(program_load(&p, files, 1, NULL) == 0);
	CHECK(module_cache_hits() == 5);
	program_resolve(&p);
	CHECK(diag_error_count() == before);
	g.seen = 0;
	walk_program(&p, check_named, &g);
	CHECK(g.seen == 1 && !g.wrong);
	struct node *a = p.mods[1]->files[0].root->list[0];
	struct node *b = p.mods[1]->files[1].root->list[0];
	CHECK(a->sp.file >= old_files && a->nsp.file == a->sp.file);
	struct decl *callee = a->c->list[0]->a->decl;
	CHECK(callee && callee->node == b);
	struct node *blink = p.mods[1]->files[0].root->list[1];
	CHECK(blink->aux.file == a->sp.file && blink->ntoks == 4);
	for (uint32_t i = 0; i < blink->ntoks; i++)
		CHECK(blink->toks[i].sp.file == a->sp.file);
	program_free(&p);

	/* The same name in both files of m is one duplicate. */
	write_file(p3, "fn g() -> u8 { 1 }\nfn f() {}\n");
	fprintf(stderr, "(one duplicate-definition error expected below)\n");
	before = diag_error_count();
	CHECK(program_load(&p, files, 1, NULL) == 0);
	program_resolve(&p);
	CHECK(diag_error_count() == before + 1);
	CHECK(module_cache_hits() == 7);
	program_free(&p);
	module_cache_enable(0);
	CHECK(module_cache_hits() == 0);

	unlink(p1);
	unlink(p2);
	unlink(p3);
	unlink(p4);
	rmdir(dir);
	rmdir(root);
}

/* Transitive pub use, module re-exports, sibling-file visibility, mutual
 * non-cyclic pub use, cyclic pub use, duplicate pub use, and std.gpu.Error. */
static void test_pub_use(const char *dir)
{
	const char *tmp = getenv("TMPDIR");
	char root[200];
	snprintf(root, sizeof root, "%s/gyr_pubuse_XXXXXX", tmp && *tmp ? tmp : "/tmp");
	if (!mkdtemp(root)) {
		CHECK(!"mkdtemp failed");
		return;
	}
	char toml[256], da[256], db[256], dc[256];
	char fa1[256], fa2[256], fb[256], fc[256], fmain[256];
	snprintf(toml, sizeof toml, "%s/gyr.toml", root);
	snprintf(da, sizeof da, "%s/ma", root);
	snprintf(db, sizeof db, "%s/mb", root);
	snprintf(dc, sizeof dc, "%s/mc", root);
	snprintf(fa1, sizeof fa1, "%s/ma/a.gyr", root);
	snprintf(fa2, sizeof fa2, "%s/ma/sib.gyr", root);
	snprintf(fb, sizeof fb, "%s/mb/b.gyr", root);
	snprintf(fc, sizeof fc, "%s/mc/c.gyr", root);
	snprintf(fmain, sizeof fmain, "%s/main.gyr", root);
	write_file(toml, "");
	CHECK(mkdir(da, 0700) == 0);
	CHECK(mkdir(db, 0700) == 0);
	CHECK(mkdir(dc, 0700) == 0);

	/* 1. Transitive re-export (main -> ma -> mb -> mc), re-exported module,
	 *    sibling-file visibility of pub use, and mutual non-cyclic pub use. */
	write_file(fc, "pub enum Err { Bad, Lost }\npub const CODE: u8 = 7\n");
	write_file(fb, "pub use mc.Err\npub use mc as raw\npub use ma.LOCAL_OK\n");
	write_file(fa1, "pub use mb.Err as AErr\npub use mb.raw as sub\npub const LOCAL_OK: u8 = 1\n");
	write_file(fa2, "pub fn fail() -> AErr { AErr.Bad }\n");
	write_file(fmain, "use ma\nuse ma.AErr\nuse ma.sub.CODE\nuse mb\n"
			  "fn main() -> u8 {\n"
			  "    let _: ma.AErr = ma.fail()\n"
			  "    let _: AErr = ma.AErr.Lost\n"
			  "    let _: u8 = mb.LOCAL_OK\n"
			  "    ma.sub.CODE + CODE\n"
			  "}\n");

	const char *files[] = {fmain};
	struct program p;
	int before = diag_error_count();
	CHECK(program_load(&p, files, 1, NULL) == 0);
	CHECK(p.parse_errors == 0);
	program_resolve(&p);
	CHECK(diag_error_count() == before);
	struct expect e_err = {"AErr", DK_ENUM, "mc", 0, 0};
	struct expect e_code = {"CODE", DK_CONST, "mc", 0, 0};
	walk_program(&p, check_named, &e_err);
	walk_program(&p, check_named, &e_code);
	CHECK(e_err.seen >= 3 && !e_err.wrong);
	CHECK(e_code.seen >= 2 && !e_code.wrong);
	program_free(&p);

	/* 2. Cyclic pub use (ma.X <-> mb.X) reports an error and terminates. */
	write_file(fa1, "pub use mb.X\n");
	write_file(fa2, "");
	write_file(fb, "pub use ma.X\n");
	write_file(fmain, "use ma.X\nfn main() {}\n");
	fprintf(stderr, "(cyclic pub use errors expected below)\n");
	before = diag_error_count();
	CHECK(program_load(&p, files, 1, NULL) == 0);
	program_resolve(&p);
	CHECK(diag_error_count() > before);
	program_free(&p);

	/* 3. Duplicate pub use across sibling files of the same module. */
	write_file(fa1, "pub use mc.Err\n");
	write_file(fa2, "pub use mc.Err\n");
	write_file(fmain, "use ma\nfn main() {}\n");
	fprintf(stderr, "(duplicate pub use error expected below)\n");
	before = diag_error_count();
	CHECK(program_load(&p, files, 1, NULL) == 0);
	program_resolve(&p);
	CHECK(diag_error_count() == before + 1);
	program_free(&p);

	/* 4. std.gpu.Error re-export (pub use gpu.backend.Error in std/gpu/gpu.gyr). */
	char std_dir[1024];
	snprintf(std_dir, sizeof std_dir, "%s/../../std", dir);
	write_file(fmain, "use hal.hosts.macos_aarch64\nuse gpu\nuse gpu.Error\n"
			  "fn f(e: gpu.Error) -> Error { e }\n");
	struct deps_opts dop;
	memset(&dop, 0, sizeof dop);
	dop.family = "macos";
	dop.arch = "aarch64";
	dop.gpu_backend = "gpu.cpu";
	before = diag_error_count();
	CHECK(program_load_deps(&p, files, 1, std_dir, &dop) == 0);
	CHECK(p.parse_errors == 0);
	program_resolve(&p);
	CHECK(diag_error_count() == before);
	struct expect e_gpu = {"Error", DK_ENUM, "gpu.cpu", 0, 0};
	walk(p.mods[0]->files[0].root, check_named, &e_gpu);
	CHECK(e_gpu.seen == 2 && !e_gpu.wrong);
	program_free(&p);

	unlink(toml);
	unlink(fa1);
	unlink(fa2);
	unlink(fb);
	unlink(fc);
	unlink(fmain);
	rmdir(da);
	rmdir(db);
	rmdir(dc);
	rmdir(root);
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: test_resolve DIR\n");
		return 2;
	}
	module_cache_enable(1);
	test_ok(argv[1]);
	CHECK(module_cache_hits() == 0);
	diag_reset();
	test_ok(argv[1]);
	CHECK(module_cache_hits() >= 5);
	module_cache_enable(0);
	test_split_module();
	test_pub_use(argv[1]);
	return CHECK_DONE();
}
