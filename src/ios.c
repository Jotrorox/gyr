#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "ios.h"

#include "cabi.h"
#include "desktop.h"
#include "driver.h"
#include "host.h"
#include "json.h"
#include "library.h"
#include "macho.h"
#include "path.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifndef _WIN32
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

/* Hand argument vectors to Apple's tools directly. In particular neither
 * app names nor arguments after "run --" are shell commands. */
static int invoke_to(const char *const *args, const char *output)
{
	pid_t child = fork();
	if (child < 0) {
		error_plain("iOS: cannot start %s: %s", args[0], strerror(errno));
		return -1;
	}
	if (!child) {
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
		error_plain("iOS: cannot wait for %s: %s", args[0], strerror(errno));
	else if (!WIFEXITED(status))
		error_plain("iOS: %s failed (terminated by signal %d)", args[0], WTERMSIG(status));
	else if (WEXITSTATUS(status) == 127)
		error_plain("iOS: cannot run %s (check PATH and the selected Xcode installation)", args[0]);
	else if (WEXITSTATUS(status))
		error_plain("iOS: %s failed (exit %d)", args[0], WEXITSTATUS(status));
	else
		return 0;
	return -1;
}

static int invoke(const char *const *args)
{
	return invoke_to(args, NULL);
}

static const char *setting(arena *a, const char *key, const char *value)
{
	size_t n = strlen(key) + strlen(value) + 2;
	char *s = arena_alloc(a, n);
	snprintf(s, n, "%s=%s", key, value);
	return s;
}

static int stage(const char *path, const void *bytes, size_t n)
{
	FILE *f = fopen(path, "wbx");
	if (f) {
		int ok = fwrite(bytes, 1, n, f) == n;
		if (fclose(f) == 0 && ok)
			return 0;
	}
	error_plain("iOS: cannot write '%s': %s", path, strerror(errno));
	return -1;
}

static int icon_catalog(arena *a, const char *dir, const struct desktop_app *app)
{
	const char *catalog = lib_join(a, dir, "App.xcassets");
	const char *icon = lib_join(a, catalog, "AppIcon.appiconset");
	if (mkdir(catalog, 0700) || mkdir(icon, 0700)) {
		error_plain("iOS: cannot create asset catalog '%s': %s", catalog, strerror(errno));
		return -1;
	}
	static const char root[] = "{\"info\":{\"version\":1,\"author\":\"gyr\"}}\n";
	static const char contents[] =
		"{\"images\":[{\"filename\":\"AppIcon.png\",\"idiom\":\"universal\","
		"\"platform\":\"ios\",\"size\":\"1024x1024\"}],\"info\":{\"version\":1,\"author\":\"gyr\"}}\n";
	if (stage(lib_join(a, catalog, "Contents.json"), root, sizeof root - 1) ||
	    stage(lib_join(a, icon, "Contents.json"), contents, sizeof contents - 1))
		return -1;
	return stage(lib_join(a, icon, "AppIcon.png"), app->png, app->png_len);
}

/* ld's file list takes one literal path per line. Keep paths with spaces,
 * commas and dollar signs out of Xcode's build-setting expansion. */
static int native_inputs(struct program *p, const char *dir)
{
	const struct c_cfg *c = p->c;
	if (!c || !c->nfiles)
		return 0;
	const char *list = lib_join(&p->a, dir, "NativeInputs");
	FILE *f = fopen(list, "wx");
	if (!f) {
		error_plain("iOS: cannot create '%s': %s", list, strerror(errno));
		return -1;
	}
	int bad = 0;
	for (uint32_t i = 0; i < c->nfiles; i++) {
		if (c->files[i].symbols) {
			error_at(c->files[i].sp, "iOS: [c] symbols is for bare-metal targets");
			bad = 1;
			continue;
		}
		char path[4400];
		cabi_path(p, i, path, sizeof path);
		char *absolute = realpath(path, NULL);
		struct stat st;
		if (!absolute || stat(absolute, &st) || !S_ISREG(st.st_mode) || strpbrk(absolute, "\r\n")) {
			error_at(c->files[i].sp, "iOS: expected a native object or archive file at '%s'", path);
			bad = 1;
		} else {
			fprintf(f, "%s\n", absolute);
		}
		free(absolute);
	}
	int failed = ferror(f);
	if (fclose(f) || failed) {
		error_plain("iOS: cannot write '%s': %s", list, strerror(errno));
		return -1;
	}
	return bad ? -1 : 0;
}

static int prepare(struct program *p, const char *dir, const uint8_t *object, size_t size)
{
	const char *proj = lib_join(&p->a, dir, "Gyr.xcodeproj");
	if (mkdir(proj, 0700)) {
		error_plain("iOS: cannot create '%s': %s", proj, strerror(errno));
		return -1;
	}
	const char *src = lib_join(&p->a, p->std, "hal/ios");
	static const char *const files[] = {"main.m", "audio.m", "mobile.m", "bridge.h", "project.pbxproj"};
	for (size_t i = 0; i < sizeof files / sizeof files[0]; i++) {
		int id = diag_load_file(lib_join(&p->a, src, files[i]));
		if (id < 0)
			return -1;
		const struct source_file *f = diag_file((uint32_t)id);
		const char *dest = !strcmp(files[i], "project.pbxproj") ? proj : dir;
		if (stage(lib_join(&p->a, dest, files[i]), f->text, f->len))
			return -1;
	}
	if (stage(lib_join(&p->a, dir, "Gyr.o"), object, size) || native_inputs(p, dir) ||
	    (p->cfg.app.png && icon_catalog(&p->a, dir, &p->cfg.app)))
		return -1;
	return ios_resources(&p->cfg.app, &p->cfg.ios, p->proj && *p->proj ? p->proj : ".", dir);
}

static const char *env(const char *name)
{
	const char *s = getenv(name);
	return s && *s ? s : NULL;
}

/* Use the selected SDK's link stubs. The manifest contains runtime
 * install names, not files from the build machine. Only validated names
 * can enter the comma-separated clang linker argument. */
static const char *link_flags(struct program *p, int *audio)
{
	static const char base[] = "GYR_LDFLAGS=-Wl,-dead_strip_dylibs";
	static const char files[] = ",-filelist,NativeInputs";
	static const char frameworks[] = "/System/Library/Frameworks/";
	static const char libraries[] = "/usr/lib/lib";
	static const char framework[] = ".framework/";
	static const char dylib[] = ".dylib";
	/* A system library can also have a dotted version, as in libz.1. */
	static const char names[] = ".abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_+-";
	const struct host_manifest *h = p->host_mf;
	int session = 0, queues = 0;
	const char *motion = p->cfg.ios.motion_usage[0] ? ",-framework,CoreMotion" : "";
	size_t cap = sizeof base + sizeof files + strlen(motion);
	for (uint32_t i = 0; i < h->nneeded; i++)
		cap += strlen(h->needed[i]);   /* each flag is shorter than its install name */
	char *flags = arena_alloc(&p->a, cap);
	size_t used = (size_t)snprintf(flags, cap, "%s%s%s", base, motion, p->c && p->c->nfiles ? files : "");
	for (uint32_t i = 0; i < h->nneeded; i++) {
		const char *path = h->needed[i];
		if (!strcmp(path, h->boundary_lib))
			continue;   /* libSystem is implicit */
		if (!strncmp(path, frameworks, sizeof frameworks - 1)) {
			const char *name = path + sizeof frameworks - 1;
			size_t n = strspn(name, names + 1);
			size_t binary = n + sizeof framework - 1;
			if (n && strlen(name) == binary + n && !memcmp(name + n, framework, sizeof framework - 1) &&
			    !memcmp(name, name + binary, n)) {
				used += (size_t)snprintf(flags + used, cap - used, ",-framework,%.*s", (int)n, name);
				session |= !strcmp(name + binary, "AVFAudio");
				queues |= !strcmp(name + binary, "AudioToolbox");
				continue;
			}
		} else if (!strncmp(path, libraries, sizeof libraries - 1)) {
			const char *name = path + sizeof libraries - 1;
			size_t n = strlen(name), suffix = sizeof dylib - 1;
			if (n > suffix && *name != '.' && !strcmp(name + n - suffix, dylib) && strspn(name, names) == n) {
				used += (size_t)snprintf(flags + used, cap - used, ",-l%.*s", (int)(n - suffix), name);
				continue;
			}
		}
		error_plain("iOS: '%s' is not an SDK framework or system library install name (docs/ios.md)", path);
		return NULL;
	}
	*audio = session && queues;
	return flags;
}

struct device_settings {
	const char *team, *profile, *identity, *device;
};

/* Signing is a local choice for one checkout. Do not read it from the
 * project's sources, its dependencies or another app with the same ID. */
static int local_settings(struct program *p, struct device_settings *s)
{
	const char *base = env("XDG_CONFIG_HOME");
	if (!base || *base != '/') {
		const char *home = env("HOME");
		if (!home || *home != '/')
			return 0;
		base = lib_join(&p->a, home, ".config");
	}
	const char *file = lib_join(&p->a, base, "gyr/ios.json");
	struct stat st;
	if (stat(file, &st)) {
		if (errno == ENOENT)
			return 0;
		error_plain("iOS: cannot access '%s': %s", file, strerror(errno));
		return -1;
	}
	if (!S_ISREG(st.st_mode) || st.st_size > JSON_MAX_BYTES) {
		error_plain("iOS: expected a regular settings file of at most %u bytes at '%s'", JSON_MAX_BYTES, file);
		return -1;
	}
	int id = diag_load_file(file);
	if (id < 0)
		return -1;
	const struct source_file *f = diag_file((uint32_t)id);
	char err[256] = "";
	const struct json *map = json_parse(&p->a, f->text, f->len, err, sizeof err);
	if (!map || map->kind != JSON_OBJECT) {
		error_plain("iOS: '%s': %s", file, map ? "expected an object keyed by absolute project directory" : err);
		return -1;
	}
	char *project = realpath(p->proj && *p->proj ? p->proj : ".", NULL);
	if (!project) {
		error_plain("iOS: cannot resolve project directory: %s", strerror(errno));
		return -1;
	}
	const struct json *cfg = NULL;
	for (uint32_t i = 0; i < map->n; i++) {
		if (strcmp(map->k[i], project))
			continue;
		if (cfg || map->v[i]->key_len != strlen(project) || map->v[i]->kind != JSON_OBJECT) {
			error_plain("iOS: expected one settings object for '%s' in '%s'", project, file);
			free(project);
			return -1;
		}
		cfg = map->v[i];
	}
	free(project);
	for (uint32_t i = 0; cfg && i < cfg->n; i++) {
		const char *key = cfg->k[i];
		const struct json *v = cfg->v[i];
		const char **slot = !strcmp(key, "team") ? &s->team : !strcmp(key, "profile") ? &s->profile
			: !strcmp(key, "identity") ? &s->identity : !strcmp(key, "device") ? &s->device : NULL;
		if (!slot || *slot || strlen(key) != v->key_len || v->kind != JSON_STRING || !v->len ||
		    strlen(v->s) != v->len || strpbrk(v->s, "\r\n")) {
			error_plain("iOS: invalid project settings in '%s': use team, profile, identity or device "
				    "once each with nonempty string values", file);
			return -1;
		}
		*slot = v->s;
	}
	return 0;
}

static int read_device_settings(struct program *p, struct device_settings *s, int run)
{
	if (local_settings(p, s))
		return -1;
	/* An explicit signing override replaces the entire signing selection:
	 * don't combine a different team's certificate and local profile. */
	const char *team = env("GYR_IOS_TEAM"), *profile = env("GYR_IOS_PROFILE");
	const char *identity = env("GYR_IOS_SIGN_IDENTITY");
	if (team || profile || identity) {
		s->team = team;
		s->profile = profile;
		s->identity = identity;
	}
	const char *device = env("GYR_IOS_DEVICE");
	if (device)
		s->device = device;
	if (run && (!s->team || !s->device || *s->device == '-')) {
		error_plain("run: set team and device for this project in ~/.config/gyr/ios.json (docs/ios.md) "
			    "or supply GYR_IOS_TEAM and GYR_IOS_DEVICE; use --target ios-sim-aarch64 for Simulator");
		return -1;
	}
	return 0;
}

static int xcode(struct program *p, const char *dir, const char *product, uint32_t version, int sim,
		 const struct device_settings *s)
{
	arena *a = &p->a;
	const char *team = s->team;
	int audio = 0;
	const char *flags = link_flags(p, &audio);
	if (!flags)
		return -1;
	char minimum[24];
	snprintf(minimum, sizeof minimum, "%u.%u", version >> 16, (version >> 8) & 255);
	if (version & 255)
		snprintf(minimum + strlen(minimum), sizeof minimum - strlen(minimum), ".%u", version & 255);
	const char *args[32] = {
		"xcodebuild", "-quiet", "-project", lib_join(a, dir, "Gyr.xcodeproj"), "-target", "Gyr",
		"-configuration", p->opt == 2 ? "Release" : "Debug", "-sdk", sim ? "iphonesimulator" : "iphoneos",
		"ARCHS=arm64", "ONLY_ACTIVE_ARCH=NO", "CONFIGURATION_BUILD_DIR=$(SRCROOT)/products",
		setting(a, "IPHONEOS_DEPLOYMENT_TARGET", minimum),
		setting(a, "PRODUCT_BUNDLE_IDENTIFIER", p->cfg.app.id),
		p->cfg.app.png ? "ASSETCATALOG_COMPILER_APPICON_NAME=AppIcon" : "EXCLUDED_SOURCE_FILE_NAMES=App.xcassets",
		flags,
	};
	int n = 0;
	while (args[n])
		n++;
	int motion = p->cfg.ios.motion_usage[0] != 0;
	if (audio || motion) {
		char defs[sizeof "GYR_AUDIO=1 GYR_MICROPHONE=1 GYR_MOTION=1"];
		snprintf(defs, sizeof defs, "%s%s%s%s", audio ? "GYR_AUDIO=1" : "",
			 audio && p->cfg.ios.microphone_usage[0] ? " GYR_MICROPHONE=1" : "",
			 audio && motion ? " " : "", motion ? "GYR_MOTION=1" : "");
		args[n++] = setting(a, "GCC_PREPROCESSOR_DEFINITIONS", defs);
	}
	if (sim) {
		args[n++] = "CODE_SIGNING_ALLOWED=YES";
		args[n++] = "CODE_SIGN_IDENTITY=-";
	} else if (team) {
		const char *profile = s->profile;
		const char *identity = s->identity;
		if (strlen(team) != 10 || strspn(team, "ABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789") != 10) {
			error_plain("iOS: team (GYR_IOS_TEAM) must be a ten-character Apple team ID");
			return -1;
		}
		args[n++] = "CODE_SIGNING_ALLOWED=YES";
		args[n++] = setting(a, "DEVELOPMENT_TEAM", team);
		if (profile) {
			args[n++] = "CODE_SIGN_STYLE=Manual";
			args[n++] = setting(a, "PROVISIONING_PROFILE_SPECIFIER", profile);
			args[n++] = setting(a, "CODE_SIGN_IDENTITY", identity ? identity : "Apple Development");
		} else if (identity) {
			error_plain("iOS: identity (GYR_IOS_SIGN_IDENTITY) requires GYR_IOS_PROFILE or a local profile");
			return -1;
		} else {
			args[n++] = "CODE_SIGN_STYLE=Automatic";
		}
	} else if (s->profile || s->identity) {
		error_plain("iOS: set GYR_IOS_TEAM or a local project team to sign a device app");
		return -1;
	} else {
		args[n++] = "CODE_SIGNING_ALLOWED=NO";
	}
	args[n] = NULL;
	if (invoke(args))
		return -1;
	if (!lib_exists(lib_join(a, product, "Gyr")) || !lib_exists(lib_join(a, product, "Info.plist"))) {
		error_plain("iOS: Xcode did not produce the expected app at '%s'", product);
		return -1;
	}
	if (team && !lib_exists(lib_join(a, product, "embedded.mobileprovision"))) {
		error_plain("iOS: signed device app is missing its provisioning profile");
		return -1;
	}
	if (sim || team)
		return invoke((const char *[]){"codesign", "--verify", "--strict", product, NULL});
	return 0;
}

/* simctl groups devices by runtime. Prefer a booted iPhone, then a newer
 * runtime. The device name can be changed independently of the model. */
static const char *simulator(arena *a, const char *dir, uint32_t minimum)
{
	const char *file = lib_join(a, dir, "devices.json");
	if (invoke((const char *[]){"xcrun", "simctl", "list", "-j", setting(a, "--json-output", file),
				    "devices", "available", NULL}))
		return NULL;
	int id = diag_load_file(file);
	if (id < 0)
		return NULL;
	const struct source_file *f = diag_file((uint32_t)id);
	char err[256] = "";
	const struct json *root = json_parse(a, f->text, f->len, err, sizeof err);
	const struct json *devices = json_get(root, "devices");
	if (!devices || devices->kind != JSON_OBJECT) {
		error_plain("iOS: invalid simctl device list%s%s", root ? "" : ": ", root ? "" : err);
		return NULL;
	}
	const char *pick = env("GYR_IOS_SIMULATOR"), *best = NULL;
	uint32_t newest = 0;
	int active = 0;
	static const char runtime[] = "com.apple.CoreSimulator.SimRuntime.iOS-";
	static const char phone[] = "com.apple.CoreSimulator.SimDeviceType.iPhone";
	for (uint32_t i = 0; i < devices->n; i++) {
		const struct json *items = devices->v[i];
		const char *key = devices->k[i];
		if (items->kind != JSON_ARRAY || strncmp(key, runtime, sizeof runtime - 1))
			continue;
		key += sizeof runtime - 1;
		char *v = arena_strndup(a, key, strlen(key));
		for (char *c = v; *c; c++)
			if (*c == '-')
				*c = '.';
		uint32_t version = ios_minimum(v);
		if (version < minimum)
			continue;
		for (uint32_t j = 0; j < items->n; j++) {
			const struct json *item = items->v[j];
			const struct json *available = json_get(item, "isAvailable");
			const char *udid = json_get_str(item, "udid");
			const char *type = json_get_str(item, "deviceTypeIdentifier");
			const char *state = json_get_str(item, "state");
			if (!udid || !*udid || !type || !state || (available && available->kind != JSON_TRUE) ||
			    strncmp(type, phone, sizeof phone - 1) ||
			    (pick && strcmp(pick, udid)))
				continue;
			int booted = !strcmp(state, "Booted");
			if (!best || booted > active || (booted == active && version > newest)) {
				best = udid;
				active = booted;
				newest = version;
			}
		}
	}
	if (!best && pick)
		error_plain("iOS: GYR_IOS_SIMULATOR '%s' is not an available iPhone with a compatible runtime", pick);
	else if (!best)
		error_plain("iOS: no compatible iPhone simulator; install the iOS runtime in Xcode and create an iPhone");
	return best;
}

/* Xcode 27 moved the simulator viewer into Device Hub. Select the app
 * in the same Xcode that supplied simctl, including DEVELOPER_DIR
 * overrides. Device Hub needs the booted simulator's ID in a URL. */
static int show_simulator(arena *a, const char *dir, const char *id)
{
	const char *file = lib_join(a, dir, "developer-dir");
	if (invoke_to((const char *[]){"xcode-select", "--print-path", NULL}, file))
		return -1;
	int index = diag_load_file(file);
	if (index < 0)
		return -1;
	const char *path = diag_file((uint32_t)index)->text;
	const char *dev = arena_strndup(a, path, strcspn(path, "\r\n"));
	const char *hub = lib_join(a, dev, "../Applications/DeviceHub.app");
	if (lib_exists(hub)) {
		const char *url = setting(a, "devices://device/open?id", id);
		return invoke((const char *[]){"open", "-a", hub, url, NULL});
	}
	const char *app = lib_join(a, dev, "Applications/Simulator.app");
	return invoke((const char *[]){"open", "-a", lib_exists(app) ? app : "Simulator",
				       "--args", "-CurrentDeviceUDID", id, NULL});
}

/* Keep flags meant for the app out of devicectl's own option parser. */
static int launch_device(const struct opts *o, const char *device, const char *product, const char *bundle)
{
	if (invoke((const char *[]){"xcrun", "devicectl", "device", "install", "app", "--device",
				    device, product, NULL}))
		return -1;
	const char *args[OPTS_MAX_INPUTS + 11] = {"xcrun", "devicectl", "device", "process", "launch",
						  "--device", device, "--terminate-existing", bundle};
	int n = 9;
	int first = o->dashdash > 1 ? o->dashdash - 1 : 1;
	if (first < o->ninputs)
		args[n++] = "--";
	for (int i = first; i < o->ninputs; i++)
		args[n++] = o->inputs[i];
	args[n] = NULL;
	return invoke(args);
}

static int launch_simulator(const struct opts *o, struct program *p, const char *dir, const char *product, uint32_t version)
{
	const char *id = simulator(&p->a, dir, version);
	if (!id || invoke((const char *[]){"xcrun", "simctl", "bootstatus", id, "-b", NULL}) ||
	    invoke((const char *[]){"xcrun", "simctl", "install", id, product, NULL}))
		return -1;
	const char *args[OPTS_MAX_INPUTS + 7] = {"xcrun", "simctl", "launch", "--terminate-running-process",
						 id, p->cfg.app.id};
	int n = 6;
	for (int i = o->dashdash > 1 ? o->dashdash - 1 : 1; i < o->ninputs; i++)
		args[n++] = o->inputs[i];
	args[n] = NULL;
	if (invoke(args))
		return -1;
	const char *headless = env("GYR_IOS_HEADLESS");
	if (!headless || strcmp(headless, "1"))
		return show_simulator(&p->a, dir, id);
	return 0;
}

static int package(arena *a, const char *dir, const char *product, const char *ipa)
{
	const char *payload = lib_join(a, dir, "Payload");
	if (mkdir(payload, 0755) || rename(product, lib_join(a, payload, "Gyr.app"))) {
		error_plain("iOS: cannot stage IPA payload: %s", strerror(errno));
		return -1;
	}
	return invoke((const char *[]){"ditto", "-c", "-k", "--norsrc", "--keepParent", payload, ipa, NULL});
}

static int new_output(const char *output)
{
	struct stat st;
	if (lstat(output, &st) < 0 && errno == ENOENT)
		return 1;
	error_plain("iOS: refusing to overwrite '%s'; give a new -o path", output);
	return 0;
}

static int build_staged(const struct opts *o, struct program *p, const char *dir, const char *output)
{
	const char *product = lib_join(&p->a, dir, "products/Gyr.app");
	int sim = p->host_mf->os == HOST_OS_IOS_SIM;
	struct device_settings settings = {0};
	if (!sim && read_device_settings(p, &settings, o->cmd == CMD_RUN))
		return -1;
	uint32_t version = p->cfg.ios.minimum ? p->cfg.ios.minimum : MACHO_IOS_DEFAULT_MINOS;
	if (xcode(p, dir, product, version, sim, &settings))
		return -1;
	if (o->cmd == CMD_RUN)
		return sim ? launch_simulator(o, p, dir, product, version)
			   : launch_device(o, settings.device, product, p->cfg.app.id);
	int ipa = o->cmd == CMD_PACKAGE;
	if (ipa) {
		const char *packed = lib_join(&p->a, dir, "packed.ipa");
		if (package(&p->a, dir, product, packed))
			return -1;
		product = packed;
	}
	/* Another build may have published to this path while Xcode ran.
	 * link never clobbers a file and rename refuses populated bundles. */
	if (!new_output(output))
		return -1;
	if (ipa ? link(product, output) : rename(product, output)) {
		error_plain("iOS: cannot publish '%s': %s", output, strerror(errno));
		return -1;
	}
	printf("%s: %s (%s)\n", p->host_mf->name, output,
	       sim ? "Simulator" : settings.team ? "signed" : "unsigned; set GYR_IOS_TEAM to sign for a device");
	return 0;
}

static int build_local(const struct opts *o, struct program *p, const uint8_t *object, size_t size)
{
	char name[APP_NAME_MAX + 5];
	snprintf(name, sizeof name, "%s.%s", p->cfg.app.name, o->cmd == CMD_PACKAGE ? "ipa" : "app");
	const char *output = o->output ? o->output : name;
	const char *parent = ".";
	if (o->cmd == CMD_RUN) {
		parent = env("TMPDIR");
	} else {
		if (!new_output(output))
			return -1;
		const char *slash = strrchr(output, '/');
		if (slash)
			parent = arena_strndup(&p->a, output, (size_t)(slash - output) + 1);
	}
	/* Keep the temporary tree on the output filesystem. A failed
	 * build or signing step never publishes a half-written bundle. */
	char tmp[BUNDLE_PATH_MAX];
	if (snprintf(tmp, sizeof tmp, "%s/.gyr-ios.XXXXXX", parent ? parent : "/tmp") >= BUNDLE_PATH_MAX) {
		error_plain("iOS: BUNDLE_PATH_MAX = %d exceeded", BUNDLE_PATH_MAX);
		return -1;
	}
	if (!mkdtemp(tmp)) {
		error_plain("iOS: cannot create staging directory '%s': %s", tmp, strerror(errno));
		return -1;
	}
	char *dir = realpath(tmp, NULL);
	int rc = -1;
	if (!dir)
		error_plain("iOS: cannot resolve '%s': %s", tmp, strerror(errno));
	else if (!prepare(p, dir, object, size))
		rc = build_staged(o, p, dir, output);
	free(dir);
	lib_remove_tree(tmp);
	return rc;
}
#endif

int ios_build(const struct opts *o, struct program *p, const uint8_t *object, size_t size)
{
#ifdef _WIN32
	(void)o;
	(void)p;
	(void)object;
	(void)size;
#else
	char tool[BUNDLE_PATH_MAX];
	if (path_executable("xcodebuild", tool, sizeof tool))
		return build_local(o, p, object, size);
#endif
	error_plain("iOS apps require Xcode on macOS; use gyr build --lib to cross-compile an object or archive");
	return -1;
}
