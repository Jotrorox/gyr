/* Golden test runner. C11 + POSIX, no other dependencies.
 *
 * Every .mt file under test/ (recursively) is a case. Its first line names the command:
 *
 *     // mote: lex
 *     // mote: build --target attiny85
 *
 * The runner executes `<mote> <args> <case>.mt` from the case's directory
 * and compares
 *
 *     <stdout>
 *     --- stderr          (only if stderr is non-empty)
 *     <stderr>
 *     --- exit N
 *
 * against <case>.expected. With --update (or UPDATE=1 in the environment)
 * expectations are rewritten instead.
 *
 * Cases expected to fail carry annotations anywhere in the source:
 *
 *     // error@LINE: message     LINE is absolute (12) or relative (+1, -2)
 *
 * For those, the reported errors (file:line:col: error: message) must match
 * the annotations exactly as a multiset of (line, message) pairs, and the
 * exit code must be non-zero. A .expected file, if present, is checked as
 * well, which is what locks the diagnostic layout.
 *
 * usage: golden --mote PATH [--root DIR] [--update] [case.mt | dir]...
 */

#define _XOPEN_SOURCE 700

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#if defined(__GNUC__) || defined(__clang__)
#define PRINTF_LIKE(f, a) __attribute__((format(printf, f, a)))
#else
#define PRINTF_LIKE(f, a)
#endif

/* ---- small utilities ---------------------------------------------------- */

PRINTF_LIKE(1, 2)
static void die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fputs("golden: ", stderr);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(2);
}

static void *xrealloc(void *p, size_t n)
{
	p = realloc(p, n ? n : 1);
	if (!p)
		die("out of memory");
	return p;
}

static char *xstrdup(const char *s)
{
	size_t n = strlen(s) + 1;
	return memcpy(xrealloc(NULL, n), s, n);
}

PRINTF_LIKE(1, 2)
static char *xasprintf(const char *fmt, ...)
{
	va_list ap, ap2;
	va_start(ap, fmt);
	va_copy(ap2, ap);
	int n = vsnprintf(NULL, 0, fmt, ap);
	va_end(ap);
	char *s = xrealloc(NULL, (size_t)n + 1);
	vsnprintf(s, (size_t)n + 1, fmt, ap2);
	va_end(ap2);
	return s;
}

typedef struct {
	char *data;
	size_t len, cap;
} buf;

static void buf_add(buf *b, const char *s, size_t n)
{
	if (n >= SIZE_MAX / 4 - b->len)
		die("out of memory");
	if (b->len + n + 1 > b->cap) {
		b->cap = (b->len + n + 1) * 2;
		b->data = xrealloc(b->data, b->cap);
	}
	memcpy(b->data + b->len, s, n);
	b->len += n;
	b->data[b->len] = '\0';
}

static void buf_str(buf *b, const char *s) { buf_add(b, s, strlen(s)); }

static int read_fp(FILE *f, buf *b)
{
	char tmp[4096];
	size_t n;
	while ((n = fread(tmp, 1, sizeof tmp, f)) > 0)
		buf_add(b, tmp, n);
	if (!b->data)
		buf_add(b, "", 0);
	return ferror(f) ? -1 : 0;
}

/* Returns 0 and fills b, or -1 if the file cannot be opened. */
static int read_file(const char *path, buf *b)
{
	FILE *f = fopen(path, "rb");
	if (!f)
		return -1;
	int rc = read_fp(f, b);
	fclose(f);
	return rc;
}

typedef struct {
	char **v;
	size_t n, cap;
} strvec;

static void vec_push(strvec *sv, char *s)
{
	if (sv->n == sv->cap) {
		sv->cap = sv->cap ? sv->cap * 2 : 16;
		sv->v = xrealloc(sv->v, sv->cap * sizeof *sv->v);
	}
	sv->v[sv->n++] = s;
}

static void vec_free(strvec *sv)
{
	for (size_t i = 0; i < sv->n; i++)
		free(sv->v[i]);
	free(sv->v);
	*sv = (strvec){0};
}

static int cmp_str(const void *a, const void *b)
{
	return strcmp(*(char *const *)a, *(char *const *)b);
}

/* Splits text into lines (without '\n'). A trailing newline does not
 * produce an empty last line. */
static strvec split_lines(const char *text)
{
	strvec sv = {0};
	const char *p = text;
	while (*p) {
		const char *nl = strchr(p, '\n');
		size_t n = nl ? (size_t)(nl - p) : strlen(p);
		char *line = xrealloc(NULL, n + 1);
		memcpy(line, p, n);
		line[n] = '\0';
		vec_push(&sv, line);
		p += n + (nl != NULL);
	}
	return sv;
}

/* ---- discovery ---------------------------------------------------------- */

static int ends_with(const char *s, const char *suffix)
{
	size_t n = strlen(s), k = strlen(suffix);
	return n >= k && strcmp(s + n - k, suffix) == 0;
}

static void collect(const char *path, strvec *out)
{
	struct stat st;
	if (stat(path, &st) != 0)
		die("%s: %s", path, strerror(errno));
	if (!S_ISDIR(st.st_mode)) {
		char *abs = realpath(path, NULL);
		if (!abs)
			die("%s: %s", path, strerror(errno));
		vec_push(out, abs);
		return;
	}
	DIR *d = opendir(path);
	if (!d)
		die("%s: %s", path, strerror(errno));
	struct dirent *e;
	while ((e = readdir(d)) != NULL) {
		if (e->d_name[0] == '.')
			continue;
		char *child = xasprintf("%s/%s", path, e->d_name);
		if (stat(child, &st) == 0 && S_ISDIR(st.st_mode))
			collect(child, out);
		else if (ends_with(e->d_name, ".mt"))
			collect(child, out);
		free(child);
	}
	closedir(d);
}

/* ---- running a case ----------------------------------------------------- */

struct result {
	buf out, err;
	int code;
};

/* Runs argv in dir with stdin from /dev/null, capturing stdout and stderr
 * separately. code is the exit status, or 128+signal. */
static void run(const char *dir, char **argv, struct result *r)
{
	FILE *out = tmpfile(), *err = tmpfile();
	if (!out || !err)
		die("tmpfile: %s", strerror(errno));
	fflush(NULL);

	pid_t pid = fork();
	if (pid < 0)
		die("fork: %s", strerror(errno));
	if (pid == 0) {
		int in = open("/dev/null", O_RDONLY);
		if (chdir(dir) != 0 || in < 0 || dup2(in, 0) < 0 ||
		    dup2(fileno(out), 1) < 0 || dup2(fileno(err), 2) < 0)
			_exit(127);
		execv(argv[0], argv);
		dprintf(2, "golden: exec %s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}

	int status;
	while (waitpid(pid, &status, 0) < 0)
		if (errno != EINTR)
			die("waitpid: %s", strerror(errno));
	r->code = WIFEXITED(status) ? WEXITSTATUS(status)
		: WIFSIGNALED(status) ? 128 + WTERMSIG(status) : 255;

	rewind(out);
	rewind(err);
	if (read_fp(out, &r->out) || read_fp(err, &r->err))
		die("reading captured output failed");
	fclose(out);
	fclose(err);
}

/* ---- annotations -------------------------------------------------------- */

static void trim(char **s, size_t *n)
{
	while (*n && (**s == ' ' || **s == '\t')) {
		(*s)++;
		(*n)--;
	}
	while (*n && ((*s)[*n - 1] == ' ' || (*s)[*n - 1] == '\t' || (*s)[*n - 1] == '\r'))
		(*n)--;
}

/* Appends "LINE\tMESSAGE" per annotation. Returns -1 on a malformed one. */
static int annotations(const strvec *src, const char *rel, strvec *out)
{
	static const char tag[] = "// error@";
	for (size_t i = 0; i < src->n; i++) {
		char *s = src->v[i];
		char *p;
		while ((p = strstr(s, tag)) != NULL) {
			p += sizeof tag - 1;
			char *colon = strchr(p, ':');
			if (!colon)
				break;
			char *endp;
			long line = strtol(p, &endp, 10);
			if (endp != colon || endp == p) {
				printf("FAIL %s: bad annotation on line %zu\n", rel, i + 1);
				return -1;
			}
			if (*p == '+' || *p == '-')
				line += (long)i + 1;

			char *msg = colon + 1;
			char *next = strstr(msg, tag);
			size_t n = next ? (size_t)(next - msg) : strlen(msg);
			trim(&msg, &n);
			vec_push(out, xasprintf("%ld\t%.*s", line, (int)n, msg));
			s = next ? next : msg + n;
		}
	}
	return 0;
}

/* Appends "LINE\tMESSAGE" per "file:line:col: error: message" line. */
static void reported(const strvec *err, strvec *out)
{
	for (size_t i = 0; i < err->n; i++) {
		const char *s = err->v[i];
		if (*s == ' ' || *s == ':')
			continue;
		const char *p = strchr(s, ':');
		if (!p)
			continue;
		char *e1, *e2;
		long line = strtol(p + 1, &e1, 10);
		if (e1 == p + 1 || *e1 != ':')
			continue;
		strtol(e1 + 1, &e2, 10);
		if (e2 == e1 + 1 || strncmp(e2, ": error: ", 9) != 0)
			continue;
		vec_push(out, xasprintf("%ld\t%s", line, e2 + 9));
	}
}

/* ---- diff --------------------------------------------------------------- */

#define DIFF_CONTEXT 2
#define DIFF_MAX_CELLS (4u * 1024 * 1024)

/* Prints a line diff of a (expected) against b (actual) using an LCS
 * table, with a few lines of context around each change. */
static void print_diff(const strvec *a, const strvec *b)
{
	size_t n = a->n, m = b->n;
	if ((n + 1) * (m + 1) > DIFF_MAX_CELLS) {
		printf("  (outputs too large to diff: %zu vs %zu lines)\n", n, m);
		return;
	}
	unsigned *L = xrealloc(NULL, (n + 1) * (m + 1) * sizeof *L);
#define AT(i, j) L[(i) * (m + 1) + (j)]
	for (size_t i = n + 1; i-- > 0;)
		for (size_t j = m + 1; j-- > 0;)
			AT(i, j) = (i == n || j == m) ? 0
				: strcmp(a->v[i], b->v[j]) == 0 ? AT(i + 1, j + 1) + 1
				: AT(i + 1, j) > AT(i, j + 1) ? AT(i + 1, j) : AT(i, j + 1);

	/* Build the edit script: ' ', '-', '+' with the line it refers to. */
	size_t cap = n + m, k = 0;
	char *op = xrealloc(NULL, cap);
	const char **txt = xrealloc(NULL, cap * sizeof *txt);
	size_t i = 0, j = 0;
	while (i < n || j < m) {
		if (i < n && j < m && strcmp(a->v[i], b->v[j]) == 0) {
			op[k] = ' ', txt[k++] = a->v[i++], j++;
		} else if (i < n && (j == m || AT(i + 1, j) >= AT(i, j + 1))) {
			op[k] = '-', txt[k++] = a->v[i++];
		} else {
			op[k] = '+', txt[k++] = b->v[j++];
		}
	}
#undef AT

	size_t last = (size_t)-1;  /* last printed index */
	for (size_t x = 0; x < k; x++) {
		int show = 0;
		size_t lo = x >= DIFF_CONTEXT ? x - DIFF_CONTEXT : 0;
		size_t hi = x + DIFF_CONTEXT < k ? x + DIFF_CONTEXT : k - 1;
		for (size_t y = lo; y <= hi && !show; y++)
			show = op[y] != ' ';
		if (!show)
			continue;
		if (last != (size_t)-1 && x != last + 1)
			printf("  ...\n");
		printf("  %c %s\n", op[x], txt[x]);
		last = x;
	}
	free(op);
	free(txt);
	free(L);
}

/* ---- one case ----------------------------------------------------------- */

struct config {
	const char *mote;
	const char *root;
	int update;
};

static const char *relpath(const struct config *c, const char *path)
{
	size_t n = strlen(c->root);
	if (strncmp(path, c->root, n) == 0 && path[n] == '/')
		return path + n + 1;
	return path;
}

/* Returns 1 if the case passed. */
static int run_case(const struct config *c, const char *mt)
{
	const char *rel = relpath(c, mt);
	int ok = 1;

	buf src = {0};
	if (read_file(mt, &src) != 0) {
		printf("FAIL %s: cannot read: %s\n", rel, strerror(errno));
		return 0;
	}
	strvec lines = split_lines(src.data);
	free(src.data);

	/* Directive: "// mote: <args...>" */
	static const char directive[] = "// mote:";
	if (lines.n == 0 || strncmp(lines.v[0], directive, sizeof directive - 1) != 0) {
		printf("FAIL %s: first line must be '// mote: <command>'\n", rel);
		vec_free(&lines);
		return 0;
	}

	char *dir = xstrdup(mt);
	char *slash = strrchr(dir, '/');
	*slash = '\0';
	const char *base = mt + (slash - dir) + 1;

	strvec argv = {0};
	vec_push(&argv, xstrdup(c->mote));
	char *args = xstrdup(lines.v[0] + sizeof directive - 1);
	for (char *tok = strtok(args, " \t\r"); tok; tok = strtok(NULL, " \t\r"))
		vec_push(&argv, xstrdup(tok));
	free(args);
	if (argv.n == 1) {
		printf("FAIL %s: first line must be '// mote: <command>'\n", rel);
		ok = 0;
		goto out;
	}
	vec_push(&argv, xstrdup(base));
	vec_push(&argv, NULL);

	struct result r = {0};
	run(dir, argv.v, &r);
	argv.n--;  /* drop the NULL before vec_free */

	buf actual = {0};
	buf_add(&actual, r.out.data, r.out.len);
	if (r.err.len) {
		buf_str(&actual, "--- stderr\n");
		buf_add(&actual, r.err.data, r.err.len);
	}
	char *exit_line = xasprintf("--- exit %d\n", r.code);
	buf_str(&actual, exit_line);
	free(exit_line);

	/* Annotations. */
	strvec want = {0}, got = {0};
	if (annotations(&lines, rel, &want) != 0) {
		ok = 0;
	} else if (want.n) {
		strvec err_lines = split_lines(r.err.data);
		reported(&err_lines, &got);
		vec_free(&err_lines);
		qsort(want.v, want.n, sizeof *want.v, cmp_str);
		qsort(got.v, got.n, sizeof *got.v, cmp_str);

		int same = want.n == got.n;
		for (size_t i = 0; same && i < want.n; i++)
			same = strcmp(want.v[i], got.v[i]) == 0;
		if (!same) {
			printf("FAIL %s: reported errors differ from annotations\n"
			       "  (- annotated but not reported, + reported but not annotated)\n",
			       rel);
			size_t i = 0, j = 0;
			while (i < want.n || j < got.n) {
				int d = i == want.n ? 1 : j == got.n ? -1 : strcmp(want.v[i], got.v[j]);
				if (d == 0)
					i++, j++;
				else if (d < 0)
					printf("  - %s\n", want.v[i++]);
				else
					printf("  + %s\n", got.v[j++]);
			}
			ok = 0;
		} else if (r.code == 0) {
			printf("FAIL %s: errors annotated but exit code was 0\n", rel);
			ok = 0;
		}
	}

	/* Golden file. */
	char *exp_path = xasprintf("%.*s.expected", (int)(strlen(mt) - 3), mt);
	const char *exp_rel = relpath(c, exp_path);
	buf expected = {0};
	int have_exp = read_file(exp_path, &expected) == 0;

	if (c->update) {
		if (!have_exp || strcmp(expected.data, actual.data) != 0) {
			FILE *f = fopen(exp_path, "wb");
			if (!f || fwrite(actual.data, 1, actual.len, f) != actual.len || fclose(f) != 0)
				die("cannot write %s", exp_path);
			printf("UPDATED %s\n", exp_rel);
		}
	} else if (have_exp) {
		if (strcmp(expected.data, actual.data) != 0) {
			printf("FAIL %s: output differs from %s\n", rel, exp_rel);
			strvec ea = split_lines(expected.data), ab = split_lines(actual.data);
			print_diff(&ea, &ab);
			vec_free(&ea);
			vec_free(&ab);
			ok = 0;
		}
	} else if (want.n == 0) {
		printf("FAIL %s: missing %s (run with --update or UPDATE=1 to create)\n",
		       rel, exp_rel);
		ok = 0;
	}

	free(expected.data);
	free(exp_path);
	vec_free(&want);
	vec_free(&got);
	free(actual.data);
	free(r.out.data);
	free(r.err.data);
out:
	vec_free(&argv);
	vec_free(&lines);
	free(dir);
	return ok;
}

/* ---- main --------------------------------------------------------------- */

int main(int argc, char **argv)
{
	struct config c = {0};
	const char *env = getenv("UPDATE");
	c.update = env && strcmp(env, "1") == 0;
	const char *root = ".";
	strvec paths = {0};

	for (int i = 1; i < argc; i++) {
		const char *a = argv[i];
		if (strcmp(a, "--update") == 0)
			c.update = 1;
		else if (strcmp(a, "--mote") == 0 && i + 1 < argc)
			c.mote = argv[++i];
		else if (strcmp(a, "--root") == 0 && i + 1 < argc)
			root = argv[++i];
		else if (a[0] == '-')
			die("usage: golden --mote PATH [--root DIR] [--update] [case.mt | dir]...");
		else
			vec_push(&paths, xstrdup(a));
	}

	if (!c.mote)
		die("--mote PATH is required");
	char *mote = realpath(c.mote, NULL);
	if (!mote || access(mote, X_OK) != 0)
		die("no executable mote binary at %s", c.mote);
	c.mote = mote;
	char *abs_root = realpath(root, NULL);
	if (!abs_root)
		die("%s: %s", root, strerror(errno));
	c.root = abs_root;
	if (paths.n == 0)
		vec_push(&paths, xasprintf("%s/test", abs_root));

	strvec cases = {0};
	for (size_t i = 0; i < paths.n; i++)
		collect(paths.v[i], &cases);
	qsort(cases.v, cases.n, sizeof *cases.v, cmp_str);

	int pass = 0, fail = 0;
	for (size_t i = 0; i < cases.n; i++) {
		if (run_case(&c, cases.v[i]))
			pass++;
		else
			fail++;
		fflush(stdout);
	}
	printf("%d passed, %d failed\n", pass, fail);

	vec_free(&cases);
	vec_free(&paths);
	free(mote);
	free(abs_root);
	return fail ? 1 : 0;
}
