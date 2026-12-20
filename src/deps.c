/* A project's dependencies: [deps], the git cache, gyr.lock's [[dep]]
 * entries, --locked, gyr check --deps, and requires / tier against the
 * target's capabilities. See docs/deps.md. */

#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE   /* macOS: mkdtemp, which POSIX puts in stdlib.h */

#include "deps.h"
#include "library.h"

#include "comptime.h"
#include "host.h"
#include "manifest.h"
#include "path.h"
#include "resolve.h"

#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <inttypes.h>
#include <limits.h>
#include <poll.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* ---- files ----------------------------------------------------------------- */

static int is_dir(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

static int is_file(const char *path)
{
	struct stat st;
	return stat(path, &st) == 0 && S_ISREG(st.st_mode);
}

static int rm_one(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
	(void)st;
	(void)flag;
	(void)ftw;
	remove(path);
	return 0;
}

/* Removes a directory tree (a fetch that failed). */
void lib_remove_tree(const char *path)
{
	nftw(path, rm_one, 16, FTW_DEPTH | FTW_PHYS);
}

/* $GYR_HOME, else ~/.gyr, into buf; -1 when neither can be named. */
static int gyr_home(char *buf, size_t cap)
{
	const char *h = getenv("GYR_HOME");
	if (h && *h) {
		snprintf(buf, cap, "%s", h);
		return 0;
	}
	h = getenv("HOME");
	if (!h || !*h)
		return -1;
	snprintf(buf, cap, "%s/.gyr", h);
	return 0;
}

/* The commit a cache entry holds (KEY/.git/gyr-commit), or -1. */
static int read_commit(const char *entry, char *out, size_t cap)
{
	char path[DEPS_MAX_PATH + 32];
	snprintf(path, sizeof path, "%s/.git/gyr-commit", entry);
	FILE *f = fopen(path, "r");
	if (!f)
		return -1;
	char line[128] = "";
	int ok = fgets(line, sizeof line, f) != NULL;
	fclose(f);
	line[strcspn(line, "\r\n")] = 0;
	size_t n = strlen(line);
	ok = ok && (n == 40 || n == 64) && strspn(line, "0123456789abcdef") == n;
	if (ok)
		snprintf(out, cap, "%s", line);
	return ok ? 0 : -1;
}

/* ---- running git ----------------------------------------------------------- */

static void append(char *buf, size_t cap, size_t *n, const char *s, size_t len, int keep_last)
{
	if (len >= cap)
		len = cap - 1;
	if (*n + len >= cap) {
		if (!keep_last)
			len = cap - 1 - *n;
		else {
			size_t drop = *n + len - (cap - 1);
			memmove(buf, buf + drop, *n - drop);
			*n -= drop;
		}
	}
	memcpy(buf + *n, s, len);
	*n += len;
	buf[*n] = 0;
}

/* Runs argv (argv[0] the program, found on PATH) with fork and execvp,
 * no shell. Its stdout goes to out, the end of its stderr to err. Returns
 * its exit status, -2 when it cannot be started (*exec_errno), -1 when
 * no process can be made. */
static int run_git(char *const argv[], char *out, size_t outcap, char *err, size_t errcap,
		   int *exec_errno)
{
	int po[2], pe[2], px[2];
	out[0] = err[0] = 0;
	if (pipe(po) != 0)
		return -1;
	if (pipe(pe) != 0) {
		close(po[0]);
		close(po[1]);
		return -1;
	}
	if (pipe(px) != 0) {
		close(po[0]);
		close(po[1]);
		close(pe[0]);
		close(pe[1]);
		return -1;
	}
	fcntl(px[1], F_SETFD, FD_CLOEXEC);
	fflush(NULL);
#ifdef _WIN32
	/* No fork on Windows: git is started with its ends (src/win32/posix.c),
	 * and a program that is not there is known at once. */
	setenv("GIT_TERMINAL_PROMPT", "0", 1);
	int null = open("NUL", O_RDONLY);
	pid_t pid = gyr_spawn((const char *const *)argv, 1, null, po[1], pe[1]);
	int spawn_errno = errno;
	if (null >= 0)
		close(null);
	if (pid < 0 && spawn_errno != EAGAIN && spawn_errno != E2BIG) {
		close(po[0]);
		close(po[1]);
		close(pe[0]);
		close(pe[1]);
		close(px[0]);
		close(px[1]);
		*exec_errno = spawn_errno;
		return -2;
	}
#else
	pid_t pid = fork();
	if (pid == 0) {
		int null = open("/dev/null", O_RDONLY);
		if (null >= 0)
			dup2(null, 0);
		dup2(po[1], 1);
		dup2(pe[1], 2);
		close(po[0]);
		close(po[1]);
		close(pe[0]);
		close(pe[1]);
		close(px[0]);
		setenv("GIT_TERMINAL_PROMPT", "0", 1);
		execvp(argv[0], argv);
		int e = errno;
		ssize_t w = write(px[1], &e, sizeof e);
		(void)w;
		_exit(127);
	}
#endif
	close(po[1]);
	close(pe[1]);
	close(px[1]);
	if (pid < 0) {
		close(po[0]);
		close(pe[0]);
		close(px[0]);
		return -1;
	}
	struct pollfd fds[2] = {{po[0], POLLIN, 0}, {pe[0], POLLIN, 0}};
	size_t no = 0, ne = 0;
	int open_fds = 2;
	while (open_fds) {
		if (poll(fds, 2, -1) < 0) {
			if (errno == EINTR)
				continue;
			break;
		}
		for (int k = 0; k < 2; k++) {
			if (fds[k].fd < 0 || !fds[k].revents)
				continue;
			char buf[512];
			ssize_t r = read(fds[k].fd, buf, sizeof buf);
			if (r <= 0) {
				close(fds[k].fd);
				fds[k].fd = -1;
				open_fds--;
			} else if (k == 0) {
				append(out, outcap, &no, buf, (size_t)r, 0);
			} else {
				append(err, errcap, &ne, buf, (size_t)r, 1);
			}
		}
	}
	for (int k = 0; k < 2; k++)
		if (fds[k].fd >= 0)
			close(fds[k].fd);
	int e = 0;
	ssize_t got = read(px[0], &e, sizeof e);
	close(px[0]);
	int st = 0;
	while (waitpid(pid, &st, 0) < 0 && errno == EINTR)
		;
	if (got == (ssize_t)sizeof e) {
		*exec_errno = e;
		return -2;
	}
	return WIFEXITED(st) ? WEXITSTATUS(st) : 128;
}

/* The last non-empty line of git's stderr, in place. */
static const char *last_line(char *s)
{
	size_t n = strlen(s);
	while (n && (s[n - 1] == '\n' || s[n - 1] == '\r' || s[n - 1] == ' '))
		s[--n] = 0;
	char *nl = strrchr(s, '\n');
	return nl ? nl + 1 : n ? s : "(no output)";
}

/* Export a Git tree without changing the index, checkout or refs. Resolve
 * the revision to a commit before passing it on to git archive. */
static int revision_cmd(char **args, char *out, size_t cap)
{
	char err[1024];
	int e = 0;
	if (run_git(args, out, cap, err, sizeof err, &e)) {
		error_plain("revision: %s: %s", args[0], e ? strerror(e) : last_line(err));
		return -1;
	}
	out[strcspn(out, "\r\n")] = 0;
	return 0;
}

void revision_close(struct revision *r)
{
	if (*r->tmp)
		lib_remove_tree(r->tmp);
	r->tmp[0] = 0;
}

int revision_open(struct revision *r, const char *ref)
{
	char commit[80], repo[4096], prefix[4096], archive[4120], sink[16];
	const char *tmp = getenv("TMPDIR");
	if (!*ref || *ref == '-' || strlen(ref) > 1024) {
		error_plain("invalid Git revision '%s'", ref);
		return -1;
	}
	char spec[1040];
	snprintf(spec, sizeof spec, "%s^{commit}", ref);
	if (revision_cmd((char *[]){"git", "rev-parse", "--verify", spec, NULL}, commit, sizeof commit) ||
	    revision_cmd((char *[]){"git", "rev-parse", "--show-toplevel", NULL}, repo, sizeof repo) ||
	    revision_cmd((char *[]){"git", "rev-parse", "--show-prefix", NULL}, prefix, sizeof prefix))
		return -1;
	if (snprintf(r->tmp, sizeof r->tmp, "%s/gyr-rev.XXXXXX", tmp && *tmp ? tmp : "/tmp") >=
	    (int)sizeof r->tmp || !mkdtemp(r->tmp)) {
		r->tmp[0] = 0;
		error_plain("revision: cannot create temporary directory");
		return -1;
	}
	snprintf(archive, sizeof archive, "%s/tree.tar", r->tmp);
	snprintf(r->root, sizeof r->root, "%s/tree", r->tmp);
	if (mkdir(r->root, 0700) ||
	    revision_cmd((char *[]){"git", "-C", repo, "archive", "-o", archive, commit, NULL},
			 sink, sizeof sink) ||
	    revision_cmd((char *[]){"tar", "-xf", archive, "-C", r->root, NULL}, sink, sizeof sink) ||
	    snprintf(r->dir, sizeof r->dir, "%s/%s", r->root, prefix) >= (int)sizeof r->dir ||
	    !is_dir(r->dir)) {
		error_plain("cannot export '%s' at revision '%s'", prefix, ref);
		revision_close(r);
		return -1;
	}
	return 0;
}

/* ---- gyr.lock's [[dep]] entries ------------------------------------------- */

struct lock_dep {
	char name[64];
	int git, lib;
	char src[DEPS_MAX_PATH], tag[128], rev[72], commit[72];
};

struct locked {
	struct lock_dep e[DEPS_MAX];
	int n;
};

/* The [[dep]] entries of gyr.lock in the project directory, if any. The
 * file is gyr's own, written by ct_write_lock(); what does not parse is
 * left out (it is rewritten at the next build). */
static void lock_read(const struct program *p, struct locked *lk)
{
	char path[DEPS_MAX_PATH + 16];
	snprintf(path, sizeof path, "%sgyr.lock", p->proj ? p->proj : "");
	lk->n = 0;
	FILE *f = fopen(path, "r");
	if (!f)
		return;
	char line[DEPS_MAX_PATH + 64];
	struct lock_dep *cur = NULL;
	while (fgets(line, sizeof line, f)) {
		line[strcspn(line, "\r\n")] = 0;
		if (line[0] == '[') {
			cur = NULL;
			if (!strcmp(line, "[[dep]]") && lk->n < DEPS_MAX) {
				cur = &lk->e[lk->n++];
				memset(cur, 0, sizeof *cur);
			}
			continue;
		}
		char *eq = strstr(line, " = \"");
		size_t len = strlen(line);
		if (!cur || !eq || len < 2 || line[len - 1] != '"')
			continue;
		*eq = 0;
		char v[DEPS_MAX_PATH];
		size_t n = 0;
		for (const char *s = eq + 4; s < line + len - 1 && n + 1 < sizeof v; s++) {
			if (*s == '\\' && s + 1 < line + len - 1)
				s++;
			v[n++] = *s;
		}
		v[n] = 0;
		char *dst = NULL;
		size_t cap = 0;
		if (!strcmp(line, "name"))
			dst = cur->name, cap = sizeof cur->name;
		else if (!strcmp(line, "path") || !strcmp(line, "git") || !strcmp(line, "lib")) {
			cur->git = line[0] == 'g';
			cur->lib = line[0] == 'l';
			dst = cur->src, cap = sizeof cur->src;
		} else if (!strcmp(line, "tag"))
			dst = cur->tag, cap = sizeof cur->tag;
		else if (!strcmp(line, "rev"))
			dst = cur->rev, cap = sizeof cur->rev;
		else if (!strcmp(line, "commit"))
			dst = cur->commit, cap = sizeof cur->commit;
		if (dst && snprintf(dst, cap, "%s", v) >= (int)cap) {
			lk->n--;   /* a value longer than its field: the entry does not parse */
			cur = NULL;
		}
	}
	fclose(f);
}

/* The entry that records e (same name, kind, source and tag or rev), or
 * NULL. */
static const struct lock_dep *lock_match(const struct locked *lk, const struct ct_dep *e)
{
	for (int i = 0; i < lk->n; i++) {
		const struct lock_dep *l = &lk->e[i];
		if (!strcmp(l->name, e->name) && l->git == e->git && l->lib == e->lib &&
		    !strcmp(l->src, e->src) &&
		    !strcmp(l->tag, e->tag) && !strcmp(l->rev, e->rev) && (!e->git || l->commit[0]))
			return l;
	}
	return NULL;
}

static void put_quoted(char *buf, size_t cap, size_t *n, const char *key, const char *v)
{
	*n += (size_t)snprintf(buf + *n, cap - *n, "%s = \"", key);
	for (const char *s = v; *s && *n + 3 < cap; s++) {
		if (*s == '"' || *s == '\\')
			buf[(*n)++] = '\\';
		buf[(*n)++] = *s;
	}
	*n += (size_t)snprintf(buf + *n, cap - *n, "\"\n");
}

static int cmp_dep(const void *a, const void *b)
{
	return strcmp((*(const struct dep *const *)a)->name, (*(const struct dep *const *)b)->name);
}

/* The [[dep]] entries for gyr.lock, sorted by name (docs/deps.md §5). */
static const char *lock_text(struct program *p, const struct deps *ds)
{
	const struct dep *sorted[DEPS_MAX];
	for (int i = 0; i < ds->n; i++)
		sorted[i] = &ds->d[i];
	qsort(sorted, (size_t)ds->n, sizeof *sorted, cmp_dep);
	size_t cap = 64 + (size_t)ds->n * (2 * DEPS_MAX_PATH + 512), n = 0;
	char *buf = arena_alloc(&p->a, cap);
	for (int i = 0; i < ds->n; i++) {
		const struct dep *d = sorted[i];
		n += (size_t)snprintf(buf + n, cap - n, "\n[[dep]]\n");
		put_quoted(buf, cap, &n, "name", d->name);
		put_quoted(buf, cap, &n, d->git ? "git" : d->lib ? "lib" : "path", d->src);
		if (d->tag[0])
			put_quoted(buf, cap, &n, "tag", d->tag);
		if (d->rev[0])
			put_quoted(buf, cap, &n, "rev", d->rev);
		if (d->git)
			put_quoted(buf, cap, &n, "commit", d->commit);
	}
	return buf;
}

/* ---- git dependencies ------------------------------------------------------- */

/* A URL git understands as one (scheme://, or scp's host:path), as
 * against a local path. */
static int is_url(const char *s)
{
	if (strstr(s, "://"))
		return 1;
	const char *colon = strchr(s, ':');
	return colon && colon - s > 1 && !memchr(s, '/', (size_t)(colon - s));
}

static void git_missing(const struct ct_dep *e, const char *git, int err)
{
	error_at(e->sp, "dependency '%s' is fetched with git, and git cannot be run (%s: %s; GIT "
		 "names another program): without git only path dependencies work", e->name, git,
		 strerror(err));
}

/* Fetches e (source src, as git takes it) into TMP, checks the commit
 * against want, and makes it the cache entry. Returns 0 with the commit
 * in d->commit, or -1 after reporting. */
static int git_fetch(const struct ct_dep *e, const char *src, const char *deps_dir,
		     const char *entry, const char *want, struct dep *d)
{
	const char *git = getenv("GIT");
	if (!git || !*git)
		git = "git";
	char tmp[DEPS_MAX_PATH + 32];
	snprintf(tmp, sizeof tmp, "%s/.tmp-XXXXXX", deps_dir);
	if (!mkdtemp(tmp)) {
		error_at(e->sp, "dependency '%s': cannot make a directory in %s: %s", e->name, deps_dir,
			 strerror(errno));
		return -1;
	}
	char out[256], err[1024];
	int xe = 0, rc;
	const char *ref = e->tag[0] ? e->tag : e->rev;
	if (e->tag[0]) {
		char *const argv[] = {(char *)git, "-c", "advice.detachedHead=false", "clone",
				      "--quiet", "--depth", "1", "--branch", (char *)e->tag, "--",
				      (char *)src, tmp, NULL};
		rc = run_git(argv, out, sizeof out, err, sizeof err, &xe);
	} else {
		char *const argv[] = {(char *)git, "clone", "--quiet", "--no-checkout", "--",
				      (char *)src, tmp, NULL};
		rc = run_git(argv, out, sizeof out, err, sizeof err, &xe);
		if (rc == 0) {
			char *const co[] = {(char *)git, "-C", tmp, "-c", "advice.detachedHead=false",
					    "checkout", "--quiet", "--detach", (char *)e->rev, NULL};
			rc = run_git(co, out, sizeof out, err, sizeof err, &xe);
		}
	}
	if (rc == 0) {
		char *const rp[] = {(char *)git, "-C", tmp, "rev-parse", "HEAD", NULL};
		rc = run_git(rp, out, sizeof out, err, sizeof err, &xe);
		out[strcspn(out, "\r\n")] = 0;
		size_t n = strlen(out);
		if (rc == 0 && !((n == 40 || n == 64) && strspn(out, "0123456789abcdef") == n)) {
			snprintf(err, sizeof err, "git rev-parse HEAD printed '%s'", out);
			rc = 1;
		}
	}
	if (rc == -2) {
		git_missing(e, git, xe);
		lib_remove_tree(tmp);
		return -1;
	}
	if (rc != 0) {
		error_at(e->sp, "git could not fetch %s %s of '%s': %s", e->tag[0] ? "tag" : "rev", ref,
			 e->src, rc == -1 ? strerror(errno) : last_line(err));
		lib_remove_tree(tmp);
		return -1;
	}
	if (e->rev[0] && strcmp(out, e->rev) != 0) {
		error_at(e->sp, "rev %s of '%s' checked out as commit %s", e->rev, e->src, out);
		lib_remove_tree(tmp);
		return -1;
	}
	if (want && strcmp(out, want) != 0) {
		error_at(e->sp, "tag %s of '%s' is now commit %s, and gyr.lock has %s (the tag moved "
			 "since the lock was written): delete the dependency's [[dep]] entry from "
			 "gyr.lock to take the new commit", e->tag, e->src, out, want);
		lib_remove_tree(tmp);
		return -1;
	}
	char cpath[DEPS_MAX_PATH + 64];
	snprintf(cpath, sizeof cpath, "%s/.git/gyr-commit", tmp);
	FILE *f = fopen(cpath, "w");
	int ok = f && fprintf(f, "%s\n", out) > 0;
	if (f && fclose(f) != 0)
		ok = 0;
	if (!ok || rename(tmp, entry) != 0) {
		/* Another build may have made the entry first. */
		int raced = ok && read_commit(entry, d->commit, sizeof d->commit) == 0 &&
			    !strcmp(d->commit, out);
		if (!raced)
			error_at(e->sp, "dependency '%s': cannot make the cache entry %s: %s", e->name,
				 entry, strerror(errno));
		lib_remove_tree(tmp);
		return raced ? 0 : -1;
	}
	snprintf(d->commit, sizeof d->commit, "%.*s", (int)sizeof d->commit - 1, out);   /* 40 or 64 */
	d->fetched = 1;
	return 0;
}

/* The cache entry of git dependency e: a hit, or a fetch. Sets d->key,
 * d->commit, d->fetched; *entry is the entry's path. Returns 0, or -1
 * after reporting. */
static int git_obtain(const struct deps_opts *o, const struct ct_dep *e, const char *src,
		      const char *want, struct dep *d, char *entry, size_t cap)
{
	char home[DEPS_MAX_PATH], deps_dir[DEPS_MAX_PATH + 8];
	if (gyr_home(home, sizeof home) != 0) {
		error_at(e->sp, "dependency '%s': neither GYR_HOME nor HOME is set, so there is no "
			 "cache to fetch it into", e->name);
		return -1;
	}
	char id[DEPS_MAX_PATH + 300];
	int n = snprintf(id, sizeof id, "git\n%s\n%s\n%s\n", src, e->tag[0] ? "tag" : "rev",
			 e->tag[0] ? e->tag : e->rev);
	uint8_t h[32];
	ct_sha256((const uint8_t *)id, (size_t)n, h);
	for (int i = 0; i < 8; i++)
		snprintf(d->key + 2 * i, 3, "%02x", h[i]);
	snprintf(deps_dir, sizeof deps_dir, "%s/deps", home);
	snprintf(entry, cap, "%s/%s", deps_dir, d->key);
	if (read_commit(entry, d->commit, sizeof d->commit) == 0) {
		if (want && strcmp(d->commit, want) != 0) {
			error_at(e->sp, "the cache entry %s of dependency '%s' is at commit %s, and "
				 "gyr.lock has %s: remove the entry to fetch it again", entry, e->name,
				 d->commit, want);
			return -1;
		}
		return 0;
	}
	if (is_dir(entry)) {
		error_at(e->sp, "the cache entry %s of dependency '%s' has no .git/gyr-commit: remove "
			 "it to fetch it again", entry, e->name);
		return -1;
	}
	if (o->no_fetch) {
		error_at(e->sp, "dependency '%s' is not fetched yet, and gyr lsp does not fetch: run "
			 "gyr check or gyr build once", e->name);
		return -1;
	}
	if ((mkdir(home, 0777) != 0 && errno != EEXIST) ||
	    (mkdir(deps_dir, 0777) != 0 && errno != EEXIST)) {
		error_at(e->sp, "dependency '%s': cannot make the cache %s: %s", e->name, deps_dir,
			 strerror(errno));
		return -1;
	}
	return git_fetch(e, src, deps_dir, entry, want, d);
}

/* ---- resolving ---------------------------------------------------------------- */

struct resolver {
	struct program *p;
	const struct deps_opts *o;
	struct deps *ds;
	struct locked lk;
	char *projdir;               /* canonical */
	struct ct_dep ents[CT_MAX_DEPS];
};

static int is_name(const char *s)
{
	if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '_'))
		return 0;
	for (; *s; s++)
		if (!((*s >= 'a' && *s <= 'z') || (*s >= 'A' && *s <= 'Z') || *s == '_' ||
		      (*s >= '0' && *s <= '9')))
			return 0;
	return 1;
}

/* The directory of the packages kept beside the standard library
 * (lib = "NAME" in [deps]): $GYR_LIB, else the lib/ beside std/ (the
 * source tree's lib/, or share/gyr/lib beside share/gyr/std installed). */
int deps_lib_dir(const char *std, char *buf, size_t cap)
{
	const char *env = getenv("GYR_LIB");
	if (env && *env) {
		snprintf(buf, cap, "%s", env);
	} else if (std && *std) {
		size_t n = strlen(std);
		while (n > 1 && std[n - 1] == '/')
			n--;
		if (n >= 3 && !strncmp(std + n - 3, "std", 3) && (n == 3 || std[n - 4] == '/'))
			snprintf(buf, cap, "%.*slib", (int)(n - 3), std);
		else
			snprintf(buf, cap, "%.*s/../lib", (int)n, std);
	} else {
		return -1;
	}
	for (size_t n = strlen(buf); n > 1 && buf[n - 1] == '/'; n--)
		buf[n - 1] = 0;
	return 0;
}

/* The same package: the same directory, or the same cache entry. */
static int same_package(const struct dep *d, const struct ct_dep *e, const char *dir,
			const char *key)
{
	if (d->git != e->git)
		return 0;
	return d->git ? !strcmp(d->key, key) : !strcmp(d->dir, dir);
}

/* Adds entry e of the gyr.toml in directory base (shown as prefix
 * shown_base), listed by dependency parent (-1: the project). */
static void add_dep(struct resolver *r, const struct ct_dep *e, int parent, const char *shown_base)
{
	struct program *p = r->p;
	struct deps *ds = r->ds;
	if (!is_name(e->name)) {
		error_at(e->sp, "dependency '%s' is not a name use can give it", e->name);
		return;
	}
	char probe[DEPS_MAX_PATH * 2];
	if (!strcmp(e->name, "std") || !strcmp(e->name, "drivers") ||
	    (p->std && (snprintf(probe, sizeof probe, "%s/%s", p->std, e->name), is_dir(probe)))) {
		error_at(e->sp, "dependency '%s' has the name of the standard library's module %s%s; "
			 "only drivers (std/drivers/NAME) can be shadowed", e->name,
			 strcmp(e->name, "std") ? "std." : "", e->name);
		return;
	}
	char shown[DEPS_MAX_PATH * 2], entry[DEPS_MAX_PATH * 2], key[17] = "";
	if (e->lib) {
		char lib[DEPS_MAX_PATH];
		if (deps_lib_dir(p->std, lib, sizeof lib) != 0) {
			error_at(e->sp, "dependency '%s': no lib/ directory to find '%s' in (there is no "
				 "standard library to find it beside: use --std DIR, GYR_STD or GYR_LIB)",
				 e->name, e->src);
			return;
		}
		snprintf(shown, sizeof shown, "%s/%s", lib, e->src);
	} else {
		snprintf(shown, sizeof shown, "%s%s", path_is_abs(e->src) ? "" : shown_base, e->src);
	}
	for (size_t n = strlen(shown); n > 1 && shown[n - 1] == '/'; n--)
		shown[n - 1] = 0;
	char *real = NULL;
	char gsrc[DEPS_MAX_PATH * 2];
	if (e->lib) {
		real = realpath(shown, NULL);
		if (!real || !is_dir(real)) {
			error_at(e->sp, "dependency '%s': the toolchain's lib/ has no package '%s' (looked "
				 "for %s)", e->name, e->src, shown);
			free(real);
			return;
		}
	} else if (!e->git) {
		real = realpath(shown, NULL);
		if (!real || !is_dir(real)) {
			error_at(e->sp, "dependency '%s': '%s' is not a directory (a path is relative to the "
				 "gyr.toml that lists it)", e->name, e->src);
			free(real);
			return;
		}
	} else if (is_url(e->src)) {
		snprintf(gsrc, sizeof gsrc, "%s", e->src);
	} else {
		char *g = realpath(shown, NULL);
		if (!g) {
			error_at(e->sp, "dependency '%s': the git repository '%s' does not exist (a path is "
				 "relative to the gyr.toml that lists it)", e->name, e->src);
			return;
		}
		snprintf(gsrc, sizeof gsrc, "%s", g);
		free(g);
	}
	if (e->git) {
		/* The key alone, to compare with an entry of the same name. */
		char id[DEPS_MAX_PATH * 2 + 300];
		int n = snprintf(id, sizeof id, "git\n%s\n%s\n%s\n", gsrc, e->tag[0] ? "tag" : "rev",
				 e->tag[0] ? e->tag : e->rev);
		uint8_t h[32];
		ct_sha256((const uint8_t *)id, (size_t)n, h);
		for (int i = 0; i < 8; i++)
			snprintf(key + 2 * i, 3, "%02x", h[i]);
	}
	for (int i = 0; i < ds->n; i++) {
		struct dep *d = &ds->d[i];
		if (strcmp(d->name, e->name) != 0)
			continue;
		if (same_package(d, e, real, key)) {
			if (parent >= 0)
				ds->d[parent].edges |= 1u << i;
		} else {
			error_at(e->sp, "dependency '%s' is asked for twice, from different places", e->name);
			note_at(d->sp, "'%s' is first asked for here", e->name);
		}
		free(real);
		return;
	}
	if (ds->n == DEPS_MAX) {
		error_at(e->sp, "the program has more than DEPS_MAX = %d dependencies", DEPS_MAX);
		free(real);
		return;
	}
	const struct lock_dep *l = lock_match(&r->lk, e);
	if (r->o->locked && !l) {
		error_at(e->sp, "--locked: dependency '%s' (%s \"%s\"%s%s%s) is not in gyr.lock; run "
			 "once without --locked to record it", e->name,
			 e->git ? "git" : e->lib ? "lib" : "path", e->src,
			 e->tag[0] ? ", tag " : e->rev[0] ? ", rev " : "", e->tag, e->rev);
		free(real);
		return;
	}
	struct dep *d = &ds->d[ds->n];
	memset(d, 0, sizeof *d);
	if (e->git) {
		if (git_obtain(r->o, e, gsrc, l ? l->commit : NULL, d, entry, sizeof entry) != 0)
			return;
		real = realpath(entry, NULL);
		snprintf(shown, sizeof shown, "%s", entry);
		if (!real) {
			error_at(e->sp, "dependency '%s': cannot resolve %s: %s", e->name, entry,
				 strerror(errno));
			return;
		}
	}
	char toml[DEPS_MAX_PATH * 2 + 16], src[DEPS_MAX_PATH * 2 + 16];
	snprintf(toml, sizeof toml, "%s/gyr.toml", real);
	snprintf(src, sizeof src, "%s/src", real);
	const char *what = !is_file(toml) ? "gyr.toml" : !is_dir(src) ? "src/ directory" : NULL;
	if (what) {
		error_at(e->sp, "dependency '%s' (%s) has no %s: a dependency is a directory with a "
			 "gyr.toml and a src/, as a driver of the standard library (docs/stdlib.md)",
			 e->name, e->src, what);
		free(real);
		return;
	}
	if (!strcmp(real, r->projdir)) {
		error_at(e->sp, "dependency cycle: '%s' is the project itself", e->name);
		free(real);
		return;
	}
	/* The project's own module of that name, unless it is the package. */
	snprintf(probe, sizeof probe, "%s%s", p->root, e->name);
	char *own = is_dir(probe) ? realpath(probe, NULL) : NULL;
	int clash = own && strcmp(own, real) != 0;
	free(own);
	if (clash) {
		error_at(e->sp, "dependency '%s' clashes with the project's own module %s", e->name,
			 e->name);
		free(real);
		return;
	}
	snprintf(d->name, sizeof d->name, "%s", e->name);
	d->git = e->git;
	d->lib = e->lib;
	snprintf(d->src, sizeof d->src, "%s", e->src);
	snprintf(d->tag, sizeof d->tag, "%s", e->tag);
	snprintf(d->rev, sizeof d->rev, "%s", e->rev);
	if (parent >= 0) {   /* d is past parent's entry; memmove keeps gcc's -Wrestrict quiet */
		const char *pn = ds->d[parent].name;
		size_t pl = strnlen(pn, sizeof d->from - 1u);
		memmove(d->from, pn, pl);
		d->from[pl] = 0;
	}
	d->dir = arena_strndup(&p->a, real, strlen(real));
	d->shown = arena_strndup(&p->a, shown, strlen(shown));
	d->sp = e->sp;
	free(real);
	if (parent >= 0)
		ds->d[parent].edges |= 1u << ds->n;
	ds->n++;
}

/* One cycle among the dependencies, reported with its chain. */
static void find_cycle(const struct deps *ds)
{
	uint32_t reach[DEPS_MAX];
	for (int i = 0; i < ds->n; i++)
		reach[i] = ds->d[i].edges;
	for (int k = 0; k < ds->n; k++)
		for (int i = 0; i < ds->n; i++)
			for (int j = 0; j < ds->n; j++)
				if (reach[i] >> j & 1)
					reach[i] |= reach[j];
	for (int i = 0; i < ds->n; i++) {
		if (!(reach[i] >> i & 1))
			continue;
		/* The shortest way back to i, breadth first. */
		int prev[DEPS_MAX], queue[DEPS_MAX], head = 0, tail = 0, back = -1;
		for (int j = 0; j < ds->n; j++)
			prev[j] = -1;
		queue[tail++] = i;
		while (head < tail && back < 0) {
			int c = queue[head++];
			for (int j = 0; j < ds->n && back < 0; j++) {
				if (!(ds->d[c].edges >> j & 1))
					continue;
				if (j == i)
					back = c;
				else if (prev[j] < 0 && j != i) {
					prev[j] = c;
					queue[tail++] = j;
				}
			}
		}
		int chain[DEPS_MAX + 1], n = 0;
		for (int c = back; c >= 0 && c != i && n < DEPS_MAX; c = prev[c])
			chain[n++] = c;
		char text[DEPS_MAX * 70] = "";
		size_t len = (size_t)snprintf(text, sizeof text, "%s", ds->d[i].name);
		while (n-- > 0)
			len += (size_t)snprintf(text + len, sizeof text - len, " -> %s",
						ds->d[chain[n]].name);
		snprintf(text + len, sizeof text - len, " -> %s", ds->d[i].name);
		error_at(ds->d[i].sp, "dependency cycle: %s", text);
		return;
	}
}

static void dump(const struct deps *ds, FILE *out)
{
	if (!ds->n) {
		fprintf(out, "deps     none\n");
		return;
	}
	fprintf(out, "deps     %d package%s\n", ds->n, ds->n == 1 ? "" : "s");
	for (int i = 0; i < ds->n; i++) {
		const struct dep *d = &ds->d[i];
		fprintf(out, "%-8s %s %s", d->name, d->git ? "git" : d->lib ? "lib" : "path", d->src);
		if (d->git)
			fprintf(out, " %s %s, commit %s, %s GYR_HOME/deps/%s", d->tag[0] ? "tag" : "rev",
				d->tag[0] ? d->tag : d->rev, d->commit,
				d->fetched ? "fetched into" : "cached in", d->key);
		if (d->from[0])
			fprintf(out, " (from %s)", d->from);
		fprintf(out, "\n");
	}
}

int deps_resolve(struct program *p, const struct deps_opts *o)
{
	int before = diag_error_count();
	struct resolver *r = arena_alloc(&p->a, sizeof *r);
	r->p = p;
	r->o = o;
	r->ds = arena_alloc(&p->a, sizeof *r->ds);
	r->projdir = realpath(p->proj[0] ? p->proj : ".", NULL);
	if (!r->projdir)
		return 0;
	lock_read(p, &r->lk);
	char toml[DEPS_MAX_PATH * 2 + 16];
	snprintf(toml, sizeof toml, "%sgyr.toml", p->proj);
	int n = 0;
	ct_deps_load(toml, r->ents, CT_MAX_DEPS, &n);
	for (int i = 0; i < n; i++)
		add_dep(r, &r->ents[i], -1, p->proj);
	/* Breadth first: each package's own [deps], relative to it. */
	for (int k = 0; k < r->ds->n; k++) {
		char base[DEPS_MAX_PATH + 2];
		snprintf(base, sizeof base, "%s/", r->ds->d[k].shown);
		snprintf(toml, sizeof toml, "%sgyr.toml", base);
		ct_deps_load(toml, r->ents, CT_MAX_DEPS, &n);
		for (int i = 0; i < n; i++)
			add_dep(r, &r->ents[i], k, base);
	}
	find_cycle(r->ds);
	free(r->projdir);
	if (r->ds->n) {
		p->deps = r->ds;
		p->lock_deps = lock_text(p, r->ds);
	}
	if (o->dump)
		dump(r->ds, o->out ? o->out : stdout);
	return diag_error_count() - before;
}

const struct dep *deps_find(const struct program *p, const char *name)
{
	for (int i = 0; p->deps && name && i < p->deps->n; i++)
		if (!strcmp(p->deps->d[i].name, name))
			return &p->deps->d[i];
	return NULL;
}

/* ---- requires and tier (docs/deps.md §7) -------------------------------------- */

/* The capability names (doc.pdf's table). mmu, os, threads and gpu are the
 * hosts': no device manifest has them. accel.X is an engine of the
 * manifest's ACCEL (docs/accel.md §2).*/
static const char *const cap_names[] = {
	"ram", "flash", "softfloat", "softfloat64", "fpu32", "fpu64", "exact-timing", "datastacks",
	"dma", "radio", "usb", "cores", "programs", "mmu", "os", "threads", "gpu",
	"simd", "net", "fs",
};

/* The tier presets (doc.pdf's tier table): what tier t needs beyond tier
 * t - 1, each a requirement of the requires grammar. The part's tier
 * (deps_tier) and a package's tier = N are both this table. */
#define TIER_NEEDS 6
static const char *const tier_needs[4][TIER_NEEDS] = {
	{NULL},
	{"ram >= 1 KB", "softfloat", "datastacks"},
	{"ram >= 64 KB | dma", "cores >= 2 | programs | radio | fpu32"},
	{"ram >= 1 MB", "mmu", "os", "threads", "fpu32", "fpu64"},
};

/* The part's capability set as `name = value` entries: what CAPS and
 * DEVICE declare (docs/manifest.md §17). At most 13. */
#define CAPS_MAX (13 + MF_MAX_ACCEL)
struct cap {
	char name[24], value[64];
};

struct caps {
	const char *part;
	struct cap c[CAPS_MAX];
	int n;
};

static void size_text(uint64_t bytes, char *buf, size_t n)
{
	if (bytes >= 1048576 && bytes % 1048576 == 0)
		snprintf(buf, n, "%" PRIu64 " MB", bytes / 1048576);
	else if (bytes >= 1024 && bytes % 1024 == 0)
		snprintf(buf, n, "%" PRIu64 " KB", bytes / 1024);
	else
		snprintf(buf, n, "%" PRIu64 " B", bytes);
}

static void caps_add(struct caps *cs, const char *name, const char *value)
{
	assert(cs->n < CAPS_MAX);
	struct cap *c = &cs->c[cs->n++];
	snprintf(c->name, sizeof c->name, "%s", name);
	snprintf(c->value, sizeof c->value, "%s", value);
}

/* "[wifi, ble]": RADIO as the set writes it. */
static void kinds_text(const char *const *names, uint32_t n, char *buf, size_t cap)
{
	size_t k = (size_t)snprintf(buf, cap, "[");
	for (uint32_t i = 0; i < n && k < cap; i++)
		k += (size_t)snprintf(buf + k, cap - k, "%s%s", i ? ", " : "", names[i]);
	if (k < cap)
		snprintf(buf + k, cap - k, "]");
}

static void caps_of(const struct manifest *m, struct caps *cs)
{
	const struct mf_caps *c = &m->caps;
	char v[64];
	cs->part = m->name;
	cs->n = 0;
	size_text(m->sram.size, v, sizeof v);
	caps_add(cs, "ram", v);
	size_text(m->flash.size, v, sizeof v);
	caps_add(cs, "flash", v);
	static const char *const flags[] = {"softfloat", "softfloat64", "fpu32", "fpu64",
					    "exact-timing", "datastacks", "dma", "radio", "usb"};
	const uint8_t on[] = {c->softfloat, c->softfloat64, c->fpu32, c->fpu64, c->exact_timing,
			      c->datastacks, c->dma, c->radio, c->usb};
	for (size_t i = 0; i < sizeof on; i++) {
		if (!on[i])
			continue;
		/* radio = [wifi, ble] where RADIO says what it speaks (§17) */
		v[0] = 0;
		if (!strcmp(flags[i], "radio") && c->nradios)
			kinds_text(c->radios, c->nradios, v, sizeof v);
		caps_add(cs, flags[i], v);
	}
	if (c->cores) {   /* 0: the manifest has no CAPS */
		snprintf(v, sizeof v, "%u", c->cores);
		caps_add(cs, "cores", v);
	}
	if (c->programs && *c->programs)
		caps_add(cs, "programs", c->programs);
	/* the engines of its ACCEL (docs/accel.md §2), as accel.NAME */
	for (uint32_t i = 0; i < m->naccel; i++) {
		char an[24];
		snprintf(an, sizeof an, "accel.%.16s", m->accel[i].name);
		caps_add(cs, an, "");
	}
}

static void caps_join(const struct caps *cs, char *buf, size_t n)
{
	size_t k = 0;
	buf[0] = 0;
	for (int i = 0; i < cs->n && k < n; i++)
		k += (size_t)snprintf(buf + k, n - k, "%s%s%s%s", i ? ", " : "", cs->c[i].name,
				      cs->c[i].value[0] ? " = " : "", cs->c[i].value);
}

void deps_caps_text(const struct manifest *m, char *buf, size_t n)
{
	struct caps cs;
	caps_of(m, &cs);
	caps_join(&cs, buf, n);
}

/* "512 B", "1.5 KB", "2 MB" (K = 1024) or a plain number into *v. */
static int cap_number(const char *s, uint64_t *v)
{
	uint64_t whole = 0, frac = 0, scale = 1;
	int digits = 0;
	while (*s >= '0' && *s <= '9' && whole < 1000000000000ull) {
		whole = whole * 10 + (uint64_t)(*s++ - '0');
		digits++;
	}
	if (*s == '.')
		for (s++; *s >= '0' && *s <= '9' && scale < 1000000; s++) {
			frac = frac * 10 + (uint64_t)(*s - '0');
			scale *= 10;
		}
	while (*s == ' ')
		s++;
	uint64_t unit = !*s ? 1 : !strcmp(s, "B") ? 1
		: !strcmp(s, "KB") || !strcmp(s, "kB") || !strcmp(s, "KiB") ? 1024
		: !strcmp(s, "MB") || !strcmp(s, "MiB") ? 1024 * 1024 : 0;
	if (!digits || !unit)
		return -1;
	*v = whole * unit + frac * unit / scale;
	return 0;
}

static void trim(char *s)
{
	size_t a = strspn(s, " \t"), n = strlen(s);
	while (n > a && (s[n - 1] == ' ' || s[n - 1] == '\t'))
		n--;
	memmove(s, s + a, n - a);
	s[n - a] = 0;
}

/* "NAME", "NAME = V" or "NAME >= V" into name, op ("", "=", ">=") and value. */
static void split(const char *in, char *name, size_t ncap, char *op, char *value, size_t vcap)
{
	char buf[128];
	snprintf(buf, sizeof buf, "%s", in);
	trim(buf);
	char *ge = strstr(buf, ">="), *eq = strchr(buf, '=');
	char *at = ge ? ge : eq;
	op[0] = 0;
	value[0] = 0;
	if (at) {
		snprintf(op, 3, "%s", ge ? ">=" : "=");
		snprintf(value, vcap, "%s", at + (ge ? 2 : 1));
		trim(value);
		*at = 0;
		trim(buf);
	}
	snprintf(name, ncap, "%s", buf);
}

static int known_cap(const char *name)
{
	if (!strncmp(name, "accel.", 6) && name[6])
		return 1;
	for (size_t i = 0; i < sizeof cap_names / sizeof cap_names[0]; i++)
		if (!strcmp(name, cap_names[i]))
			return 1;
	return 0;
}

static const struct cap *cap_get(const struct caps *cs, const char *name)
{
	for (int i = 0; i < cs->n; i++)
		if (!strcmp(cs->c[i].name, name))
			return &cs->c[i];
	return NULL;
}

/* Is one alternative met? hal.X and std.X are not the part's: they were
 * checked when the packages were (deps_check_requires). A bare `cores`
 * is `cores >= 2`. */
static int alt_met(const struct caps *cs, const char *alt)
{
	char name[128], op[3], value[128];   /* as long as split()'s buf */
	split(alt, name, sizeof name, op, value, sizeof value);
	if (!strncmp(name, "std.", 4) || !strncmp(name, "hal.", 4))
		return 1;
	if (!strcmp(name, "cores") && !op[0]) {
		snprintf(op, sizeof op, ">=");
		snprintf(value, sizeof value, "2");
	}
	const struct cap *c = cap_get(cs, name);
	if (!c)
		return 0;
	/* an engine the project's [accel] keeps out (docs/accel.md §7) */
	if (!op[0] && !strncmp(name, "accel.", 6) && !strcmp(c->value, "software"))
		return 0;
	if (!op[0])
		return 1;
	uint64_t have, want;
	int numbers = cap_number(c->value, &have) == 0 && cap_number(value, &want) == 0;
	if (op[0] == '>')
		return numbers && have >= want;
	return numbers ? have == want : !strcmp(c->value, value);
}

/* A requirement (alternatives with |): met, or why not into why. */
static int req_met(const struct caps *cs, const char *req, char *why, size_t cap)
{
	char buf[128];
	snprintf(buf, sizeof buf, "%s", req);
	int alts = 0;
	for (char *s = buf, *bar; s; s = bar ? bar + 1 : NULL) {
		bar = strchr(s, '|');
		if (bar)
			*bar = 0;
		if (alt_met(cs, s))
			return 1;
		alts++;
	}
	if (alts > 1) {
		snprintf(why, cap, "the %s has none of them", cs->part);
		return 0;
	}
	char name[128], op[3], value[128];   /* as long as split()'s buf */
	split(req, name, sizeof name, op, value, sizeof value);
	const struct cap *c = cap_get(cs, name);
	if (c && !strncmp(name, "accel.", 6) && !strcmp(c->value, "software"))
		snprintf(why, cap, "gyr.toml's [accel] %s = \"software\" keeps the %s's engine out",
			 name + 6, cs->part);
	else if (c && c->value[0])
		snprintf(why, cap, "the %s has %s = %s", cs->part, c->name, c->value);
	else
		snprintf(why, cap, "the %s does not have %s", cs->part, name);
	return 0;
}

uint8_t deps_tier(const struct manifest *m)
{
	struct caps cs;
	char why[160];
	caps_of(m, &cs);
	for (int t = 1; t <= 3; t++)
		for (int k = 0; k < TIER_NEEDS && tier_needs[t][k]; k++)
			if (!req_met(&cs, tier_needs[t][k], why, sizeof why))
				return (uint8_t)(t - 1);
	return 3;
}

/* Is one alternative written as the grammar says? 0, or -1 with the
 * error reported at the package's requires. */
static int alt_check(struct program *p, const struct ct_package *pk, const char *alt)
{
	char name[128], op[3], value[128], why[192] = "";   /* split()'s buf; why fits value */
	split(alt, name, sizeof name, op, value, sizeof value);
	if (!strncmp(name, "std.", 4) && name[4] && !op[0])
		return 0;
	if (!strncmp(name, "hal.", 4) && name[4] && !op[0]) {
		struct module *tr = NULL;
		for (uint32_t i = 0; i < p->nmods && !tr; i++)
			if (!strcmp(p->mods[i]->name, "hal.traits"))
				tr = p->mods[i];
		if (!tr && p->std)
			tr = program_add_module(p, "hal.traits");
		struct decl *d = tr ? symtab_get(&tr->items, intern_cstr(&p->names, name + 4)) : NULL;
		if (!tr || (d && d->kind == DK_TRAIT))
			return 0;
		error_at(pk->requires_sp, "unknown trait '%s' in [package] requires: hal.traits has no "
			 "trait %s", name, name + 4);
		return -1;
	}
	if (strpbrk(name, "<>!=")) {
		snprintf(why, sizeof why, "a capability is compared with >= or =, as in \"ram >= 1.2 KB\"");
	} else if (!known_cap(name)) {
		error_at(pk->requires_sp, "unknown capability '%s' in [package] requires (docs/toolchain.md"
			 " lists them)", name);
		return -1;
	} else if (op[0]) {
		int size = !strcmp(name, "ram") || !strcmp(name, "flash"), cores = !strcmp(name, "cores");
		uint64_t v;
		if (!size && !cores && (op[0] == '>' || strcmp(name, "programs")))
			snprintf(why, sizeof why, "%s takes no value", name);
		else if (size && cap_number(value, &v) != 0)
			snprintf(why, sizeof why, "'%s' is not a size (\"1.2 KB\", \"500 B\")", value);
		else if (cores && (!value[0] || strspn(value, "0123456789") != strlen(value)))
			snprintf(why, sizeof why, "'%s' is not a number of cores", value);
		else if (!size && !cores && (!value[0] || strpbrk(value, " <>=")))
			snprintf(why, sizeof why, "'%s' is not an engine (\"programs = pio\")", value);
	}
	if (!why[0])
		return 0;
	char said[128];
	snprintf(said, sizeof said, "%s", alt);
	trim(said);
	error_at(pk->requires_sp, "'%s' in [package] requires is written wrongly: %s", said, why);
	return -1;
}

/* Whether module m is a package's src/ with its gyr.toml beside it; toml
 * gets the file as messages show it: through the dependency's path when
 * it is one, else from the current directory when below it. */
static int package_toml(const struct program *p, const struct module *m, char *toml, size_t n)
{
	size_t l = m->dir ? strlen(m->dir) : 0;
	if (l < 5 || strcmp(m->dir + l - 4, "/src") != 0)
		return 0;
	for (int k = 0; p->deps && k < p->deps->n; k++) {
		const struct dep *d = &p->deps->d[k];
		if (strlen(d->dir) == l - 4 && !strncmp(d->dir, m->dir, l - 4)) {
			snprintf(toml, n, "%s/gyr.toml", d->shown);
			return is_file(toml);
		}
	}
	/* A package of std (std/drivers/NAME) is shown through std's path as
	 * given (--std ../../std), not as realpath made it. */
	char rstd[PATH_MAX];
	size_t sl = m->std && p->std && realpath(p->std, rstd) ? strlen(rstd) : 0;
	if (sl && !strncmp(m->dir, rstd, sl) && m->dir[sl] == '/') {
		snprintf(toml, n, "%s%.*s/gyr.toml", p->std, (int)(l - 4 - sl), m->dir + sl);
		return is_file(toml);
	}
	char cwd[4096];
	size_t cl = getcwd(cwd, sizeof cwd) ? strlen(cwd) : 0;
	if (cl && !strncmp(m->dir, cwd, cl) && m->dir[cl] == '/' && l - 4 > cl)
		snprintf(toml, n, "%.*s/gyr.toml", (int)(l - 4 - cl - 1), m->dir + cl + 1);
	else
		snprintf(toml, n, "%.*s/gyr.toml", (int)(l - 4), m->dir);
	return is_file(toml);
}

int deps_check_requires(struct program *p)
{
	int errors = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		char toml[DEPS_MAX_PATH * 2 + 16];
		struct ct_package pk;
		if (!package_toml(p, p->mods[i], toml, sizeof toml))
			continue;
		if (ct_package_load(toml, &pk) != 0) {
			errors++;
			continue;
		}
		for (int r = 0; r < pk.nrequires; r++) {
			char buf[128];
			snprintf(buf, sizeof buf, "%s", pk.requires[r]);
			for (char *s = buf, *bar; s; s = bar ? bar + 1 : NULL) {
				bar = strchr(s, '|');
				if (bar)
					*bar = 0;
				if (alt_check(p, &pk, s) != 0) {
					errors++;
					break;
				}
			}
		}
	}
	return errors;
}

/* The use that brings module m in: in the root module first. */
static const struct node *use_of(const struct node *t, const struct module *m, int depth)
{
	if (!t || depth > 64)
		return NULL;
	for (uint32_t i = 0; i < t->n; i++)
		if (t->list[i]->decl == &m->self)
			return t->list[i];
	for (uint32_t i = 0; t->a && i < t->a->n; i++) {
		const struct node *u = use_of(t->a->list[i], m, depth + 1);
		if (u)
			return u;
	}
	return NULL;
}

static const struct node *use_site(const struct program *p, const struct module *m)
{
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t i = 0; i < p->nmods; i++) {
			const struct module *mm = p->mods[i];
			if ((pass == 0) != !strcmp(mm->name, "main"))
				continue;
			for (uint32_t f = 0; f < mm->nfiles; f++) {
				const struct node *root = mm->files[f].root;
				for (uint32_t k = 0; root && k < root->n; k++) {
					const struct node *u = root->list[k]->kind == N_USE
						? use_of(root->list[k]->a, m, 0) : NULL;
					if (u)
						return u;
				}
			}
		}
	return NULL;
}

/* The requires and tier of one package against cs. */
static int check_package(const struct caps *cs, const char *has, const struct program *p,
			 const struct module *m, const char *toml)
{
	struct ct_package pk;
	if (ct_package_load(toml, &pk) != 0)
		return 1;
	const char *name = pk.name[0] ? pk.name : m->name;
	const struct node *u = use_site(p, m);
	char why[256];
	int errors = 0;
	for (int r = 0; r < pk.nrequires; r++) {
		if (req_met(cs, pk.requires[r], why, sizeof why))
			continue;
		error_at(u ? u->sp : pk.requires_sp, "package '%s' cannot be used on the %s: it requires "
			 "%s, and %s (it has: %s)", name, cs->part, pk.requires[r], why, has);
		if (u)
			note_at(pk.requires_sp, "'%s' declares what it requires here", name);
		errors++;
	}
	if (pk.tier > 0) {
		char needs[512] = "", lacks[512] = "";
		size_t nn = 0, nl = 0;
		for (int t = 1; t <= pk.tier; t++)
			for (int k = 0; k < TIER_NEEDS && tier_needs[t][k]; k++) {
				const char *q = tier_needs[t][k];
				nn += (size_t)snprintf(needs + nn, sizeof needs - nn, "%s%s", nn ? ", " : "", q);
				if (!req_met(cs, q, why, sizeof why))
					nl += (size_t)snprintf(lacks + nl, sizeof lacks - nl, "%s%s",
							       nl ? ", " : "", q);
			}
		if (nl) {
			error_at(u ? u->sp : pk.tier_sp, "package '%s' (tier %d) cannot be used on the %s: "
				 "tier %d needs %s, and the %s lacks %s (it has: %s)", name, pk.tier, cs->part,
				 pk.tier, needs, cs->part, lacks, has);
			if (u)
				note_at(pk.tier_sp, "'%s' declares its tier here", name);
			errors++;
		}
	}
	return errors;
}

int deps_check_caps(struct program *p, const struct manifest *m)
{
	struct caps cs;
	char has[512];
	caps_of(m, &cs);
	/* [accel] NAME = "software" (docs/accel.md §7): the part has the
	 * engine, and the program does not use it */
	for (uint32_t k = 0; k < p->naccel; k++) {
		char an[24];
		snprintf(an, sizeof an, "accel.%.16s", p->accel[k].name);
		struct cap *c = (struct cap *)cap_get(&cs, an);
		if (c && p->accel[k].cfg == ACCEL_SOFT)
			snprintf(c->value, sizeof c->value, "software");
	}
	caps_join(&cs, has, sizeof has);
	int errors = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		char toml[DEPS_MAX_PATH * 2 + 16];
		if (package_toml(p, p->mods[i], toml, sizeof toml))
			errors += check_package(&cs, has, p, p->mods[i], toml);
	}
	return errors;
}

static void caps_of_host(const struct host_manifest *h, struct caps *cs)
{
	const struct host_caps *c = &h->caps;
	char v[64];
	cs->part = h->name;
	cs->n = 0;
	if (h->data_stack) {
		size_text(h->data_stack, v, sizeof v);
		caps_add(cs, "ram", v);
	}
	if (c->fpu32)
		caps_add(cs, "softfloat", "");
	if (c->fpu64)
		caps_add(cs, "softfloat64", "");
	static const char *const flags[] = {
		"fpu32", "fpu64", "simd", "datastacks", "mmu", "os", "threads", "net", "fs", "gpu"
	};
	const uint8_t on[] = {
		c->fpu32, c->fpu64, c->simd, c->datastacks, c->mmu,
		c->os, c->threads, c->net, c->fs, c->gpu
	};
	for (size_t i = 0; i < sizeof on; i++)
		if (on[i])
			caps_add(cs, flags[i], "");
}

void deps_host_caps_text(const struct host_manifest *h, char *buf, size_t n)
{
	struct caps cs;
	caps_of_host(h, &cs);
	caps_join(&cs, buf, n);
}

uint8_t deps_host_tier(const struct host_manifest *h)
{
	struct caps cs;
	char why[160];
	caps_of_host(h, &cs);
	for (int t = 1; t <= 3; t++)
		for (int k = 0; k < TIER_NEEDS && tier_needs[t][k]; k++)
			if (!req_met(&cs, tier_needs[t][k], why, sizeof why))
				return (uint8_t)(t - 1);
	return 3;
}

/* gyr test: whether the part or host the program is built for lacks
 * something the test project's [project] requires (toml: its gyr.toml),
 * and in why, what: the suite is skipped there, not failed. */
int deps_suite_unmet(const struct program *p, const char *toml, char *why, size_t cap)
{
	struct ct_package pk;
	struct caps cs;
	int before = diag_error_count();
	if (ct_package_load(toml, &pk) != 0 || diag_error_count() != before || !pk.nproj_requires)
		return 0;
	if (p->host_mf)
		caps_of_host(p->host_mf, &cs);
	else if (p->manifest)
		caps_of(p->manifest, &cs);
	else
		return 0;
	for (int r = 0; r < pk.nproj_requires; r++) {
		char w[256];
		if (!req_met(&cs, pk.proj_requires[r], w, sizeof w)) {
			snprintf(why, cap, "it requires %s, and %s", pk.proj_requires[r], w);
			return 1;
		}
	}
	return 0;
}

int deps_check_host_caps(struct program *p, const struct host_manifest *h)
{
	struct caps cs;
	char has[512];
	caps_of_host(h, &cs);
	caps_join(&cs, has, sizeof has);
	int errors = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		char toml[DEPS_MAX_PATH * 2 + 16];
		if (package_toml(p, p->mods[i], toml, sizeof toml))
			errors += check_package(&cs, has, p, p->mods[i], toml);
	}
	return errors;
}

int deps_compatible(const struct program *p, const struct ct_package *pk, char *why, size_t n)
{
	struct caps cs;
	if (p->host_mf)
		caps_of_host(p->host_mf, &cs);
	else if (p->manifest)
		caps_of(p->manifest, &cs);
	else
		return 0;
	char detail[256];
	for (int t = 1; t <= pk->tier; t++)
		for (int k = 0; k < TIER_NEEDS && tier_needs[t][k]; k++)
			if (!req_met(&cs, tier_needs[t][k], detail, sizeof detail)) {
				snprintf(why, n, "tier %d needs %s, %s", pk->tier, tier_needs[t][k], detail);
				return 0;
			}
	for (int i = 0; i < pk->nrequires; i++)
		if (!req_met(&cs, pk->requires[i], detail, sizeof detail)) {
			snprintf(why, n, "requires %s, %s", pk->requires[i], detail);
			return 0;
		}
	return 1;
}

int doc_run_example(const struct opts *o, const char *path, int tests)
{
	char out[1024], err[4096];
	int e = 0;
	char *args[] = {(char *)o->argv0, tests ? "test" : "run", "--host", "native", "--until",
			(char *)(o->until ? o->until : "10s"), (char *)path, "--std", (char *)o->std, NULL};
	if (!o->std)
		args[7] = NULL;
	int rc = run_git(args, out, sizeof out, err, sizeof err, &e);
	if (rc)
		fprintf(stderr, "%s\n", e ? strerror(e) : *err ? err : out);
	return rc;
}
