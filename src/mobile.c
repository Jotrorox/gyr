#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "mobile.h"

#ifndef _WIN32
#include "driver.h"
#include "a64.h"
#include "library.h"
#include "host.h"
#include "path.h"

#include <errno.h>
#include <fcntl.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Hand argument vectors to platform tools directly. In particular neither
 * app names nor arguments after "run --" are shell commands. */
int mobile_invoke(const char *platform, const char *const *args, const char *cwd, const char *output)
{
	pid_t child = fork();
	if (child < 0) {
		error_plain("%s: cannot start %s: %s", platform, args[0], strerror(errno));
		return -1;
	}
	if (!child) {
		if (cwd && chdir(cwd))
			_exit(126);
		if (output) {
			int fd = open(output, O_WRONLY | O_CREAT | O_EXCL, 0600);
			if (fd < 0 || dup2(fd, STDOUT_FILENO) < 0)
				_exit(126);
			if (fd != STDOUT_FILENO)
				close(fd);
		}
		execvp(args[0], (char *const *)args);
		_exit(127);
	}
	int status;
	pid_t got;
	do {
		got = waitpid(child, &status, 0);
	} while (got < 0 && errno == EINTR);
	if (got < 0)
		error_plain("%s: cannot wait for %s: %s", platform, args[0], strerror(errno));
	else if (!WIFEXITED(status))
		error_plain("%s: %s failed (terminated by signal %d)", platform, args[0], WTERMSIG(status));
	else if (WEXITSTATUS(status) == 127)
		error_plain("%s: cannot run %s (check PATH and the selected toolchain)", platform, args[0]);
	else if (WEXITSTATUS(status))
		error_plain("%s: %s failed (exit %d)", platform, args[0], WEXITSTATUS(status));
	else
		return 0;
	return -1;
}

/* Resolve the placeholder only in the declared input name. The
 * project directory itself may contain braces. */
const char *mobile_input_path(struct program *p, const char *file, const char *token, const char *variant)
{
	const char *slot = strstr(file, token);
	if (slot) {
		size_t cap = strlen(file) + strlen(variant) + 1;
		char *expanded = arena_alloc(&p->a, cap);
		snprintf(expanded, cap, "%.*s%s%s", (int)(slot - file), file, variant, slot + strlen(token));
		file = expanded;
	}
	return path_is_abs(file) || !p->proj ? file : lib_join(&p->a, p->proj, file);
}

int mobile_stage(const char *path, const void *bytes, size_t n)
{
	FILE *f = fopen(path, "wbx");
	if (f) {
		int ok = fwrite(bytes, 1, n, f) == n;
		if (fclose(f) == 0 && ok)
			return 0;
	}
	error_plain("bundle: cannot write '%s': %s", path, strerror(errno));
	return -1;
}

int mobile_build(const struct opts *o, struct program *p, const struct a64_image *image,
		 const char *ext, int (*build)(const struct opts *, struct program *, const char *, const char *, const struct a64_image *))
{
	char name[APP_NAME_MAX + 5];
	snprintf(name, sizeof name, "%s.%s", p->cfg.app.name, ext);
	const char *output = o->output ? o->output : name;
	const char *parent = ".";
	if (o->cmd == CMD_RUN) {
		parent = getenv("TMPDIR");
	} else {
		struct stat st;
		if (lstat(output, &st) == 0 || errno != ENOENT) {
			error_plain("bundle: refusing to overwrite '%s'; give a new -o path", output);
			return -1;
		}
		const char *slash = strrchr(output, '/');
		if (slash)
			parent = arena_strndup(&p->a, output, (size_t)(slash - output) + 1);
	}
	/* Keep the temporary tree on the output filesystem. A failed
	 * build or signing step never publishes a half-written bundle. */
	char tmp[BUNDLE_PATH_MAX];
	if (snprintf(tmp, sizeof tmp, "%s/.gyr-%s.XXXXXX", parent && *parent ? parent : "/tmp",
		     host_is_ios(p->host_mf) ? "ios" : "android") >= BUNDLE_PATH_MAX) {
		error_plain("bundle: BUNDLE_PATH_MAX = %d exceeded", BUNDLE_PATH_MAX);
		return -1;
	}
	if (!mkdtemp(tmp)) {
		error_plain("bundle: cannot create staging directory '%s': %s", tmp, strerror(errno));
		return -1;
	}
	char *dir = realpath(tmp, NULL);
	int rc = -1;
	if (!dir)
		error_plain("bundle: cannot resolve '%s': %s", tmp, strerror(errno));
	else if (!mobile_stage(lib_join(&p->a, dir, "Gyr.o"), image->bytes, image->size))
		rc = build(o, p, dir, output, image);
	free(dir);
	lib_remove_tree(tmp);
	return rc;
}
#endif
