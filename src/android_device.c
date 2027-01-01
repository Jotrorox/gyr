/* Select a compatible device before installing. All adb operations after
 * discovery use an explicit serial, including when a second phone appears. */
#define _POSIX_C_SOURCE 200809L
#include "android.h"

#ifndef _WIN32
#include "cache.h"
#include "driver.h"
#include "host.h"
#include "library.h"
#include "program.h"

#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define ANDROID_DEVICES_MAX 128
#define ANDROID_LIST_MAX 32768
#define BOOT_SECONDS 180

struct device {
	char serial[256], avd[256], state[32], abi[256];
	unsigned api;
	int ready;
};

struct devices {
	const char *adb, *emulator;
	struct device connected[ANDROID_DEVICES_MAX], virtual[ANDROID_DEVICES_MAX];
	unsigned count, avds;
};

static int64_t now_ms(void)
{
	struct timespec t;
	clock_gettime(CLOCK_MONOTONIC, &t);
	return (int64_t)t.tv_sec * 1000 + t.tv_nsec / 1000000;
}

/* Probe commands have small, bounded replies. A stalled transport or a
 * device which disappears during boot must not block selection forever. */
static int command(const char *const *args, char *out, size_t cap, int seconds, int quiet)
{
	FILE *file = out ? tmpfile() : NULL;
	if (out) {
		*out = 0;
		if (!file) {
			error_plain("Android: cannot create temporary file: %s", strerror(errno));
			return -1;
		}
	}
	pid_t child = fork();
	if (!child) {
		if (file && dup2(fileno(file), STDOUT_FILENO) < 0)
			_exit(126);
		if (quiet && !freopen("/dev/null", "w", stderr))
			_exit(126);
		execv(args[0], (char *const *)args);
		_exit(127);
	}
	int status = 0, rc = -1;
	int64_t until = now_ms() + 1000 * seconds;
	while (child > 0) {
		pid_t got = waitpid(child, &status, WNOHANG);
		if (got == child) {
			if (WIFEXITED(status) && !WEXITSTATUS(status))
				rc = 0;
			break;
		}
		if (got < 0 && errno != EINTR)
			break;
		if (now_ms() >= until) {
			kill(child, SIGKILL);
			while (waitpid(child, NULL, 0) < 0 && errno == EINTR) {}
			if (!quiet)
				error_plain("Android: %s timed out after %d seconds", args[0], seconds);
			break;
		}
		nanosleep(&(struct timespec){0, 20000000}, NULL);
	}
	if (file) {
		rewind(file);
		size_t n = fread(out, 1, cap - 1, file);
		out[n] = 0;
		if (fgetc(file) != EOF || ferror(file)) {
			if (!quiet)
				error_plain("Android: %s reply exceeds %zu bytes", args[0], cap - 1);
			rc = -1;
		}
		fclose(file);
		while (n && (out[n - 1] == '\r' || out[n - 1] == '\n')) out[--n] = 0;
	}
	if (rc && !quiet)
		error_plain("Android: %s %s failed", args[0], args[1]);
	return rc;
}

static int has_abi(const char *abis, const char *abi)
{
	for (const char *s = abis; *s;) {
		size_t n = strcspn(s, ",");
		if (n == strlen(abi) && !strncmp(s, abi, n))
			return 1;
		s += n;
		if (*s)
			s++;
	}
	return 0;
}

static int prop(const struct devices *all, const char *serial, const char *key, char *out, size_t cap)
{
	return command((const char *[]){all->adb, "-s", serial, "shell", "getprop", key, NULL}, out, cap, 6, 1);
}

static int connected(struct devices *all)
{
	char list[ANDROID_LIST_MAX];
	all->count = 0;
	if (command((const char *[]){all->adb, "devices", NULL}, list, sizeof list, 15, 0))
		return -1;
	char *save;
	for (char *s = strtok_r(list, "\n\r", &save); s; s = strtok_r(NULL, "\n\r", &save)) {
		if (!strchr(s, '\t'))
			continue;
		if (strcspn(s, "\t") >= sizeof all->connected[0].serial) {
			error_plain("Android: device serial exceeds 255 bytes");
			return -1;
		}
		if (all->count == ANDROID_DEVICES_MAX) {
			error_plain("Android: ANDROID_DEVICES_MAX = %d exceeded", ANDROID_DEVICES_MAX);
			return -1;
		}
		struct device *d = &all->connected[all->count];
		memset(d, 0, sizeof *d);
		if (sscanf(s, "%255s %31s", d->serial, d->state) != 2)
			continue;
		all->count++;
		if (strcmp(d->state, "device"))
			continue;
		char api[32], boot[32];
		if (prop(all, d->serial, "ro.product.cpu.abilist", d->abi, sizeof d->abi) ||
		    prop(all, d->serial, "ro.build.version.sdk", api, sizeof api))
			continue;
		d->api = (unsigned)strtoul(api, NULL, 10);
		d->ready = !prop(all, d->serial, "sys.boot_completed", boot, sizeof boot) && !strcmp(boot, "1");
		if (!strncmp(d->serial, "emulator-", 9)) {
			command((const char *[]){all->adb, "-s", d->serial, "emu", "avd", "name", NULL},
				d->avd, sizeof d->avd, 6, 1);
			d->avd[strcspn(d->avd, "\r\n")] = 0;
		}
	}
	return 0;
}

static int field(const char *path, const char *key, char *out, size_t cap)
{
	FILE *f = fopen(path, "r");
	if (!f)
		return 0;
	char line[4096];
	size_t n = strlen(key);
	int found = 0;
	while (fgets(line, sizeof line, f)) {
		if (strncmp(line, key, n) || line[n] != '=')
			continue;
		line[strcspn(line, "\r\n")] = 0;
		if (strlen(line + n + 1) < cap) {
			strcpy(out, line + n + 1);
			found = 1;
		}
		break;
	}
	fclose(f);
	return found;
}

static int virtual_devices(struct devices *all, arena *a)
{
	if (access(all->emulator, X_OK))
		return 0;
	const char *home = getenv("ANDROID_AVD_HOME");
	if (!home || !*home) {
		const char *user = getenv("ANDROID_USER_HOME");
		if (user && *user)
			home = lib_join(a, user, "avd");
		else if (getenv("HOME"))
			home = lib_join(a, getenv("HOME"), ".android/avd");
		else
			return 0;
	}
	char list[ANDROID_LIST_MAX];
	if (command((const char *[]){all->emulator, "-list-avds", NULL}, list, sizeof list, 15, 0))
		return -1;
	char *save;
	for (char *s = strtok_r(list, "\r\n", &save); s; s = strtok_r(NULL, "\r\n", &save)) {
		if (strlen(s) >= sizeof all->virtual[0].avd || strchr(s, '/'))
			continue;
		if (all->avds == ANDROID_DEVICES_MAX) {
			error_plain("Android: ANDROID_DEVICES_MAX = %d exceeded", ANDROID_DEVICES_MAX);
			return -1;
		}
		struct device *d = &all->virtual[all->avds++];
		strcpy(d->avd, s);
		char ini[268], path[4096], target[64];
		snprintf(ini, sizeof ini, "%s.ini", s);
		const char *meta = lib_join(a, home, ini);
		if (field(meta, "target", target, sizeof target))
			sscanf(target, "android-%u", &d->api);
		if (field(meta, "path", path, sizeof path))
			field(lib_join(a, path, "config.ini"), "abi.type", d->abi, sizeof d->abi);
	}
	return 0;
}

static struct devices *inventory(arena *a, const char *root)
{
	struct devices *all = arena_alloc(a, sizeof *all);
	all->adb = lib_join(a, root, "platform-tools/adb");
	all->emulator = lib_join(a, root, "emulator/emulator");
	if (access(all->adb, X_OK)) {
		error_plain("Android: install Platform Tools with sdkmanager \"platform-tools\" under '%s'", root);
		return NULL;
	}
	return connected(all) ? NULL : all;
}

int android_devices(const char *root)
{
	arena a = {0};
	struct devices *all = inventory(&a, root);
	int bad = !all || virtual_devices(all, &a);
	if (!bad) {
		puts("Connected devices");
		for (unsigned i = 0; i < all->count; i++) {
			struct device *d = &all->connected[i];
			printf("  %s  %s  API %u  %s  %s\n", d->serial, d->ready ? "ready" : d->state,
			       d->api, d->abi, d->avd);
		}
		puts("Emulator profiles");
		for (unsigned i = 0; i < all->avds; i++) {
			struct device *d = &all->virtual[i];
			printf("  avd:%s  API %u  %s\n", d->avd, d->api, d->abi);
		}
		if (!all->avds && !all->count)
			puts("No devices. Connect a phone or create an ARM64 or x86-64 emulator in Android Studio.");
	}
	arena_free(&a);
	return bad ? -1 : 0;
}

/* Detach the emulator so it stays up for the next run. Do not retain
 * the caller's terminal, pipes or signing credentials. */
static pid_t boot(const char *emulator, const char *name)
{
	printf("Android: starting %s\n", name);
	fflush(stdout);
	pid_t child = fork();
	if (!child) {
		if (setsid() < 0 || !freopen("/dev/null", "r", stdin) ||
		    !freopen("/dev/null", "w", stdout) || !freopen("/dev/null", "w", stderr))
			_exit(126);
		unsetenv("GYR_ANDROID_STORE_PASS");
		unsetenv("GYR_ANDROID_KEY_PASS");
		if (getenv("GYR_ANDROID_HEADLESS") && !strcmp(getenv("GYR_ANDROID_HEADLESS"), "1"))
			execl(emulator, emulator, "-avd", name, "-no-window", "-no-audio", "-no-snapshot",
			      "-no-boot-anim", "-gpu", "swiftshader", "-no-metrics", (char *)NULL);
		else
			execl(emulator, emulator, "-avd", name, (char *)NULL);
		_exit(127);
	}
	return child;
}

static const char *select_device(struct devices *all, arena *a, const char *which, unsigned minimum, const char *abi)
{
	const char *avd = which && !strncmp(which, "avd:", 4) ? which + 4 : NULL;
	const char *serial = avd ? NULL : which;
	struct device *picked = NULL;
	for (unsigned i = 0; i < all->count; i++) {
		struct device *d = &all->connected[i];
		if ((serial && strcmp(serial, d->serial)) || (avd && strcmp(avd, d->avd)))
			continue;
		if (!has_abi(d->abi, abi) || d->api < minimum) {
			if (!which)
				continue;
			error_plain("Android: %s (%s) needs authorization, %s and API %u or newer",
				    d->serial, d->state, abi, minimum);
			return NULL;
		}
		if (picked) {
			error_plain("Android: multiple compatible devices. Use gyr run --device SERIAL (gyr android devices)");
			return NULL;
		}
		picked = d;
	}
	pid_t child = -1;
	if (picked) {
		if (picked->ready)
			return picked->serial;
		serial = arena_strndup(a, picked->serial, strlen(picked->serial));
	} else if (serial) {
		error_plain("Android: no connected device '%s'. See gyr android devices", serial);
		return NULL;
	} else {
		if (virtual_devices(all, a))
			return NULL;
		for (unsigned i = 0; i < all->avds; i++) {
			struct device *d = &all->virtual[i];
			if ((avd && strcmp(avd, d->avd)) || !has_abi(d->abi, abi) || d->api < minimum)
				continue;
			if (!picked || d->api > picked->api ||
			    (d->api == picked->api && strcmp(d->avd, picked->avd) < 0))
				picked = d;
		}
		if (!picked) {
			error_plain("Android: no compatible %s. Connect an authorized %s device or create "
				    "an emulator with API %u or newer (gyr android devices)", which ? which : "device", abi, minimum);
			return NULL;
		}
		avd = picked->avd;
		child = boot(all->emulator, avd);
		if (child < 0) {
			error_plain("Android: cannot start %s: %s", avd, strerror(errno));
			return NULL;
		}
	}
	int64_t until = now_ms() + BOOT_SECONDS * 1000;
	while (now_ms() < until) {
		sleep(1);
		/* A launcher may exit successfully after handing off to QEMU. */
		int status;
		if (child > 0 && waitpid(child, &status, WNOHANG) == child) {
			if (!WIFEXITED(status) || WEXITSTATUS(status)) {
				error_plain("Android: emulator %s stopped during startup. Check it in Device Manager", avd);
				return NULL;
			}
			child = -1;
		}
		if (connected(all))
			return NULL;
		for (unsigned i = 0; i < all->count; i++) {
			struct device *d = &all->connected[i];
			if (d->ready && (serial ? !strcmp(serial, d->serial) : !strcmp(avd, d->avd)) &&
			    has_abi(d->abi, abi) && d->api >= minimum)
				return d->serial;
		}
	}
	error_plain("Android: %s did not boot in %d seconds", serial ? serial : avd, BOOT_SECONDS);
	return NULL;
}

/* Only skip installation if the device's actual base APK matches. This
 * survives an uninstall, a reset or another developer replacing the app. */
static int installed(const char *adb, const char *serial, const char *id, const char *apk)
{
	char path[2048], digest[2304];
	if (command((const char *[]){adb, "-s", serial, "shell", "pm", "path", id, NULL},
		    path, sizeof path, 10, 1) || strncmp(path, "package:/data/app/", 18))
		return 0;
	const char *file = path + 8;
	if (file[strspn(file, "/~._=-+abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789")] ||
	    command((const char *[]){adb, "-s", serial, "shell", "sha256sum", file, NULL},
		    digest, sizeof digest, 15, 1) || strlen(digest) < 65 || digest[64] != ' ')
		return 0;
	struct sha256 hash;
	uint8_t bytes[32];
	char hex[65];
	sha256_init(&hash);
	if (android_hash_file(&hash, apk))
		return 0;
	sha256_final(&hash, bytes);
	cache_key_hex(bytes, hex);
	return !strncmp(digest, hex, 64);
}

static volatile sig_atomic_t interrupted;
static void interrupt_logs(int sig)
{
	(void)sig;
	interrupted = 1;
}

static int follow(const char *adb, const char *serial, const char *uid, const char *since,
		  const struct a64_image *image)
{
	int fds[2];
	if (pipe(fds))
		return -1;
	struct sigaction action = {0}, previous;
	action.sa_handler = interrupt_logs;
	sigemptyset(&action.sa_mask);
	interrupted = 0;
	sigaction(SIGINT, &action, &previous);
	pid_t child = fork();
	if (!child) {
		close(fds[0]);
		if (dup2(fds[1], STDOUT_FILENO) < 0)
			_exit(126);
		close(fds[1]);
		execl(adb, adb, "-s", serial, "logcat", "-T", since, uid, "-v", "raw", "Gyr:V", "*:S", (char *)NULL);
		_exit(127);
	}
	close(fds[1]);
	FILE *log = fdopen(fds[0], "r");
	int status = -1;
	if (child > 0) {
		char line[4096];
		while (!interrupted && log && fgets(line, sizeof line, log))
			android_relay_log(image, line);
		if (interrupted || !log || ferror(log))
			kill(child, SIGKILL);
		while (waitpid(child, &status, 0) < 0 && errno == EINTR) {}
	}
	if (log)
		fclose(log);
	else
		close(fds[0]);
	sigaction(SIGINT, &previous, NULL);
	if (!interrupted && (status != 0 || !log)) {
		error_plain("Android: cannot follow logcat for %s", serial);
		return -1;
	}
	return 0;
}

int android_deploy(const struct opts *o, struct program *p, const char *root, unsigned minimum,
		   const char *apk, const struct a64_image *image)
{
	struct devices *all = inventory(&p->a, root);
	if (!all)
		return -1;
	const char *which = o->android_device ? o->android_device : getenv("ANDROID_SERIAL");
	const char *abi = p->host_mf->arch == HOST_ARCH_X86_64 ? "x86_64" : "arm64-v8a";
	const char *serial = select_device(all, &p->a, which && *which ? which : NULL, minimum, abi);
	if (!serial)
		return -1;
	const char *adb = all->adb, *id = p->cfg.app.id;
	char component[APP_ID_MAX + 48], uid[40], since[64];
	snprintf(component, sizeof component, "%s/" ANDROID_ACTIVITY, id);
	fflush(stdout);
	if (installed(adb, serial, id, apk))
		printf("Android: unchanged APK on %s, skipping install\n", serial);
	else if (command((const char *[]){adb, "-s", serial, "install", "--no-incremental", "-r", apk, NULL},
			 NULL, 0, 120, 0))
		return -1;
	if (o->logs) {
		/* Start at the device's clock before am start. Filtering by UID
		 * keeps early startup traps even when the process has exited. */
		char reply[8192], prefix[APP_ID_MAX + 20];
		snprintf(prefix, sizeof prefix, "package:%s uid:", id);
		if (command((const char *[]){adb, "-s", serial, "shell", "pm", "list", "packages", "-U", id, NULL},
			    reply, sizeof reply, 15, 0) ||
		    command((const char *[]){adb, "-s", serial, "shell", "date", "+%s.%3N", NULL},
			    since, sizeof since, 10, 0))
			return -1;
		char *found = strstr(reply, prefix);
		unsigned number;
		if (!found || sscanf(found + strlen(prefix), "%u", &number) != 1 || !number) {
			error_plain("Android: could not determine the app UID for %s", id);
			return -1;
		}
		snprintf(uid, sizeof uid, "--uid=%u", number);
	}
	fflush(stdout);
	if (command((const char *[]){adb, "-s", serial, "shell", "am", "start", "-S", "-W", "-n", component, NULL},
		    NULL, 0, 90, 0))
		return -1;
	printf("%s: launched %s on %s%s\n", p->host_mf->name, id, serial, o->logs ? " (Ctrl-C stops logs)" : "");
	fflush(stdout);
	return o->logs ? follow(adb, serial, uid, since, image) : 0;
}
#endif
