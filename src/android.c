/* Package native Gyr objects and the bundled NativeActivity subclass
 * using the Android SDK and, for App Bundles, bundletool. */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "android.h"

#include "cabi.h"
#include "cache.h"
#include "path.h"
#include "driver.h"
#include "host.h"
#include "library.h"
#include "mobile.h"

#ifndef _WIN32
#include <dirent.h>
#include <errno.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>
#include <unistd.h>

static const char *env(const char *key)
{
	const char *s = getenv(key);
	return s && *s ? s : NULL;
}

static int invoke(const char *const *args)
{
	return mobile_invoke("Android", args, NULL, NULL);
}

/* Numeric order, including side-by-side NDKs and platforms like android-37.2.
 * Ignore previews and incomplete installations. */
static const char *latest(arena *a, const char *root, const char *prefix, const char *file, unsigned *api)
{
	DIR *dir = opendir(root);
	if (!dir)
		return NULL;
	unsigned best[3] = {0};
	const char *path = NULL;
	struct dirent *e;
	while ((e = readdir(dir))) {
		if (strncmp(e->d_name, prefix, strlen(prefix)))
			continue;
		const char *s = e->d_name + strlen(prefix);
		unsigned v[3] = {0};
		for (unsigned i = 0; i < 3; i++) {
			if (*s < '0' || *s > '9')
				break;
			char *end;
			unsigned long n = strtoul(s, &end, 10);
			if (n > UINT32_MAX)
				break;
			v[i] = (unsigned)n;
			s = end;
			if (*s != '.' || !s[1] || i == 2)
				break;
			s++;
		}
		if (*s || !v[0] || v[0] < best[0] || (v[0] == best[0] &&
		    (v[1] < best[1] || (v[1] == best[1] && v[2] <= best[2]))))
			continue;
		const char *candidate = lib_join(a, root, e->d_name);
		if (lib_exists(lib_join(a, candidate, file))) {
			path = candidate;
			memcpy(best, v, sizeof best);
		}
	}
	closedir(dir);
	if (api)
		*api = best[0];
	return path;
}

struct sdk {
	const char *root, *tools, *jar, *clang;
	unsigned minimum, target;
};

static const char *sdk_root(arena *a)
{
#ifdef __APPLE__
	const char *location = "Library/Android/sdk";
#else
	const char *location = "Android/Sdk";
#endif
	const char *root = env("ANDROID_HOME");
	if (!root)
		root = env("ANDROID_SDK_ROOT");
	if (!root && env("HOME"))
		root = lib_join(a, env("HOME"), location);
	if (!root || !lib_exists(root)) {
		error_plain("Android: set ANDROID_HOME to the Android SDK directory (docs/android.md)");
		return NULL;
	}
	return root;
}

static int discover(arena *a, const struct android_config *cfg, struct sdk *s)
{
#ifdef __APPLE__
	const char *compiler = "toolchains/llvm/prebuilt/darwin-x86_64/bin/clang";
#else
	const char *compiler = "toolchains/llvm/prebuilt/linux-x86_64/bin/clang";
#endif
	const char *root = sdk_root(a);
	if (!root)
		return -1;
	s->root = root;
	unsigned api = 0, build_tools = 0;
	s->tools = latest(a, lib_join(a, root, "build-tools"), "", "aapt2", &build_tools);
	const char *platform = latest(a, lib_join(a, root, "platforms"), "android-", "android.jar", &api);
	s->minimum = cfg->min_sdk ? cfg->min_sdk : ANDROID_MIN_SDK;
	s->target = cfg->target_sdk ? cfg->target_sdk : api;
	unsigned required = s->target > s->minimum ? s->target : s->minimum;
	if (required < 33)
		required = 33;  /* compile the API 33 back callback, guarded at runtime */
	if (!platform || api < required || !s->tools || build_tools < 35) {
		error_plain("Android: install SDK Build Tools 35 or newer and a platform with API level %u or newer in '%s' "
			    "(sdkmanager \"platforms;android-%u\" \"build-tools;36.0.0\")", required, root, required);
		return -1;
	}
	s->jar = lib_join(a, platform, "android.jar");
	const char *ndk = env("ANDROID_NDK_HOME");
	if (!ndk)
		ndk = env("ANDROID_NDK_ROOT");
	if (!ndk)
		ndk = latest(a, lib_join(a, root, "ndk"), "", compiler, NULL);
	if (!ndk || access(s->clang = lib_join(a, ndk, compiler), X_OK)) {
		error_plain("Android: install the NDK under '%s/ndk' with sdkmanager \"ndk;28.2.13676358\" or set ANDROID_NDK_HOME", root);
		return -1;
	}
	return 0;
}

static int directory(const char *path)
{
	if (!mkdir(path, 0700))
		return 0;
	error_plain("Android: cannot create '%s': %s", path, strerror(errno));
	return -1;
}

static const char *abi_library(arena *a, const char *abi)
{
	return lib_join(a, lib_join(a, "lib", abi), "libgyr.so");
}

static int native_library(struct program *p, const char *dir, const struct sdk *s, const char *abi,
			  const char *object, int symbols)
{
	arena *a = &p->a;
	const char *dest = lib_join(a, dir, abi_library(a, abi));
	const char *debug = lib_join(a, dir, lib_join(a, "symbols", abi));
	if (directory(lib_join(a, dir, lib_join(a, "lib", abi))) || (symbols && directory(debug)))
		return -1;
	const char *out = symbols ? lib_join(a, debug, "libgyr.so") : dest;
	char target[64];
	snprintf(target, sizeof target, "--target=%s-linux-android%u", !strcmp(abi, "x86_64") ? "x86_64" : "aarch64", s->minimum);
	const char *args[32 + CFG_MAX_C_FILES + HOST_MAX_SHARED] = {
		s->clang, target, "-std=c11", "-Wall", "-Wextra", "-Werror", "-Wno-unused-parameter", "-fPIC", "-shared",
		"-Wl,-soname,libgyr.so", "-Wl,-z,defs", "-Wl,-z,max-page-size=16384",
		"-Wl,--build-id=sha1", symbols ? "-g" : "-Wl,--strip-all",
		p->opt == 2 ? "-O2" : "-Os", "-o", out,
		lib_join(a, p->std, "hal/android/main.c"), object,
	};
	unsigned n = 0;
	while (args[n])
		n++;
	if (symbols) {
		size_t cap = strlen(p->std) + sizeof "-fdebug-prefix-map==std";
		char *map = arena_alloc(a, cap);
		snprintf(map, cap, "-fdebug-prefix-map=%s=std", p->std);
		args[n++] = map;
		args[n++] = "-fdebug-compilation-dir=.";
	}
	for (uint32_t i = 0; p->c && i < p->c->nfiles; i++) {
		const char *path = mobile_input_path(p, p->c->files[i].path, "{abi}", abi);
		char *absolute = realpath(path, NULL);
		struct stat st;
		if (p->c->files[i].symbols || !absolute || stat(absolute, &st) || !S_ISREG(st.st_mode)) {
			error_at(p->c->files[i].sp, "Android: expected a native object or archive at '%s'", path);
			free(absolute);
			return -1;
		}
		args[n++] = arena_strndup(a, absolute, strlen(absolute));
		free(absolute);
	}
	args[n++] = "-landroid";
	args[n++] = "-llog";
	args[n++] = "-lvulkan";
	for (uint32_t i = 0; i < p->host_mf->nneeded; i++) {
		const char *lib = p->host_mf->needed[i];
		size_t len = strlen(lib);
		if (len < 7 || strncmp(lib, "lib", 3) || strcmp(lib + len - 3, ".so") ||
		    strpbrk(lib, "/, \r\n")) {
			error_plain("Android: expected an NDK library such as liblog.so, got '%s'", lib);
			return -1;
		}
		if (!strcmp(lib, "libaaudio.so"))
			args[n++] = "-DGYR_AAUDIO=1";
		char *arg = arena_alloc(a, len + 4);
		snprintf(arg, len + 4, "-l:%s", lib);
		args[n++] = arg;
	}
	args[n] = NULL;
	if (invoke(args))
		return -1;
	if (!symbols)
		return 0;
	const char *bin = arena_strndup(a, s->clang, (size_t)(strrchr(s->clang, '/') - s->clang));
	return invoke((const char *[]){lib_join(a, bin, "llvm-strip"), "--strip-unneeded", "-o", dest, out, NULL});
}

static int splash(const struct android_config *cfg)
{
	return cfg->splash_background[0] || cfg->splash_png;
}

static int artwork(struct program *p, const char *res)
{
	arena *a = &p->a;
	const struct android_config *cfg = &p->cfg.android;
	if (directory(res) || directory(lib_join(a, res, "drawable")))
		return -1;
	if (p->cfg.app.png && mobile_stage(lib_join(a, res, "drawable/icon.png"), p->cfg.app.png, p->cfg.app.png_len))
		return -1;
	if (!*cfg->icon_background && !splash(cfg))
		return 0;
	const char *values = lib_join(a, res, "values");
	const char *bg = *cfg->icon_background ? cfg->icon_background : "#FFFFFF";
	char xml[1024];
	snprintf(xml, sizeof xml, "<resources><color name=\"icon_bg\">%s</color>"
		 "<color name=\"splash_bg\">%s</color></resources>", bg,
		 *cfg->splash_background ? cfg->splash_background : bg);
	if (directory(values) || mobile_stage(lib_join(a, values, "colors.xml"), xml, strlen(xml)))
		return -1;
	if (*cfg->icon_background) {
		/* All supported devices understand adaptive icons (API 26). */
		static const char icon[] = "<adaptive-icon xmlns:android=\"http://schemas.android.com/apk/res/android\">"
					   "<background android:drawable=\"@color/icon_bg\"/>"
					   "<foreground android:drawable=\"@drawable/icon\"/></adaptive-icon>";
		if (directory(lib_join(a, res, "mipmap-anydpi")) ||
		    mobile_stage(lib_join(a, res, "mipmap-anydpi/launcher.xml"), icon, sizeof icon - 1))
			return -1;
	}
	if (!splash(cfg))
		return 0;
	if (cfg->splash_png && mobile_stage(lib_join(a, res, "drawable/splash_icon.png"), cfg->splash_png, cfg->splash_len))
		return -1;
	const char *logo = cfg->splash_png ? "@drawable/splash_icon" : p->cfg.app.png ? "@drawable/icon" : NULL;
	/* The launch window before Android 12. Do not start a second activity
	 * or keep the splash on screen for an artificial delay. */
	snprintf(xml, sizeof xml, "<layer-list xmlns:android=\"http://schemas.android.com/apk/res/android\">"
		 "<item android:drawable=\"@color/splash_bg\"/>%s%s%s</layer-list>",
		 logo ? "<item android:gravity=\"center\" android:width=\"108dp\" android:height=\"108dp\" android:drawable=\"" : "",
		 logo ? logo : "", logo ? "\"/>" : "");
	if (mobile_stage(lib_join(a, res, "drawable/launch.xml"), xml, strlen(xml)))
		return -1;
	static const char theme[] = "<resources><style name=\"GyrLaunch\" parent=\"@android:style/Theme.Material.NoActionBar\">"
				    "<item name=\"android:windowBackground\">@drawable/launch</item></style></resources>";
	const char *modern = lib_join(a, res, "values-v31");
	snprintf(xml, sizeof xml, "<resources><style name=\"GyrLaunch\" parent=\"@android:style/Theme.Material.NoActionBar\">"
		 "<item name=\"android:windowBackground\">@color/splash_bg</item>"
		 "<item name=\"android:windowSplashScreenBackground\">@color/splash_bg</item>%s%s%s</style></resources>",
		 logo ? "<item name=\"android:windowSplashScreenAnimatedIcon\">" : "", logo ? logo : "", logo ? "</item>" : "");
	return mobile_stage(lib_join(a, values, "launch.xml"), theme, sizeof theme - 1) ||
	       directory(modern) || mobile_stage(lib_join(a, modern, "launch.xml"), xml, strlen(xml));
}

static int resources(struct program *p, const char *dir, const struct sdk *s, int bundle)
{
	arena *a = &p->a;
	const char *aapt = lib_join(a, s->tools, "aapt2");
	const char *compiled = NULL;
	if (p->cfg.app.png || splash(&p->cfg.android)) {
		const char *res = lib_join(a, dir, "res");
		compiled = lib_join(a, dir, "compiled.zip");
		if (artwork(p, res) || invoke((const char *[]){aapt, "compile", "--dir", res, "-o", compiled, NULL}))
			return -1;
	}
	const char *args[] = {aapt, "link", "-o", lib_join(a, dir, "unsigned.apk"), "-I", s->jar,
			      "--manifest", lib_join(a, dir, "AndroidManifest.xml"), "-A", lib_join(a, dir, "assets"),
			      bundle ? "--proto-format" : compiled, bundle ? compiled : NULL, NULL};
	return invoke(args);
}

static int manifest(const struct program *p, const char *path, const struct sdk *s)
{
	const struct desktop_app *app = &p->cfg.app;
	unsigned code = p->cfg.android.version_code;
	FILE *f = fopen(path, "wx");
	if (!f) {
		error_plain("Android: cannot create '%s': %s", path, strerror(errno));
		return -1;
	}
	fprintf(f, "<manifest xmlns:android=\"http://schemas.android.com/apk/res/android\" package=\"%s\" "
		"android:versionCode=\"%u\" android:versionName=\"%s\">\n"
		"<uses-sdk android:minSdkVersion=\"%u\" android:targetSdkVersion=\"%u\"/>\n",
		app->id, code ? code : 1, app->version, s->minimum, s->target);
	int internet = p->cfg.android.internet == 2;
	for (uint32_t i = 0; i < p->cfg.android.npermissions; i++) {
		const char *perm = p->cfg.android.permissions[i];
		if (!strcmp(perm, "INTERNET"))
			internet = 0;
		fprintf(f, "<uses-permission android:name=\"android.permission.%s\"/>\n", perm);
	}
	if (internet)
		fputs("<uses-permission android:name=\"android.permission.INTERNET\"/>\n", f);
	fprintf(f, "<application android:extractNativeLibs=\"false\" "
		"android:theme=\"%s\" %sandroid:label=\"",
		splash(&p->cfg.android) ? "@style/GyrLaunch" : "@android:style/Theme.Material.NoActionBar",
		*p->cfg.android.icon_background ? "android:icon=\"@mipmap/launcher\" " :
		app->png ? "android:icon=\"@drawable/icon\" " : "");
	/* AAPT treats leading @ and ? as resource references. */
	if (*app->name == '@' || *app->name == '?')
		fputc('\\', f);
	for (const char *c = app->name; *c; c++) {
		if (*c == '&') fputs("&amp;", f);
		else if (*c == '<') fputs("&lt;", f);
		else if (*c == '"') fputs("&quot;", f);
		else fputc((unsigned char)*c, f);
	}
	fputs("\">\n<activity android:name=\"" ANDROID_ACTIVITY "\" android:exported=\"true\" "
	      "android:launchMode=\"singleTask\" android:configChanges=\"orientation|screenSize|keyboardHidden|"
	      "screenLayout|density|uiMode|smallestScreenSize\">\n"
	      "<meta-data android:name=\"android.app.lib_name\" android:value=\"gyr\"/>\n"
	      "<intent-filter><action android:name=\"android.intent.action.MAIN\"/>"
	      "<category android:name=\"android.intent.category.LAUNCHER\"/></intent-filter>\n"
	      "</activity></application></manifest>\n", f);
	int bad = ferror(f);
	if (fclose(f) || bad) {
		error_plain("Android: cannot write '%s'", path);
		return -1;
	}
	return 0;
}

/* The SDK's apksigner script uses java from PATH. Select the same JDK
 * for it and keytool, including Android Studio's bundled runtime. */
static int java_path(arena *a)
{
	const char *jdk = env("JAVA_HOME");
	if (!jdk) {
#ifdef __APPLE__
		jdk = "/Applications/Android Studio.app/Contents/jbr/Contents/Home";
#else
		jdk = "/opt/android-studio/jbr";
#endif
		if (!lib_exists(jdk))
			return 0;
	}
	const char *bin = lib_join(a, jdk, "bin");
	const char *path = env("PATH");
	size_t n = strlen(bin) + (path ? strlen(path) + 1 : 0) + 1;
	char *value = arena_alloc(a, n);
	snprintf(value, n, "%s%s%s", bin, path ? ":" : "", path ? path : "");
	if (setenv("PATH", value, 1)) {
		error_plain("Android: cannot select the JDK at '%s': %s", jdk, strerror(errno));
		return -1;
	}
	return 0;
}

/* Use the standard Android development key. Publish a newly generated
 * key with link(2) so simultaneous first builds agree on the winner. */
static const char *debug_key(arena *a)
{
	const char *home = env("HOME");
	if (!home || *home != '/') {
		error_plain("Android: set HOME for the debug keystore or provide GYR_ANDROID_KEYSTORE");
		return NULL;
	}
	const char *base = lib_join(a, home, ".android");
	const char *key = lib_join(a, base, "debug.keystore");
	if (lib_exists(key))
		return key;
	if (mkdir(base, 0700) && errno != EEXIST) {
		error_plain("Android: cannot create '%s': %s", base, strerror(errno));
		return NULL;
	}
	char tmp[BUNDLE_PATH_MAX];
	if (snprintf(tmp, sizeof tmp, "%s/.gyr-key.XXXXXX", base) >= BUNDLE_PATH_MAX || !mkdtemp(tmp)) {
		error_plain("Android: cannot stage a debug keystore in '%s'", base);
		return NULL;
	}
	const char *out = lib_join(a, tmp, "debug.keystore");
	int bad = invoke((const char *[]){"keytool", "-genkeypair", "-keystore", out, "-storepass", "android",
		"-alias", "androiddebugkey", "-keypass", "android", "-keyalg", "RSA", "-keysize", "2048",
		"-validity", "10000", "-dname", "CN=Android Debug,O=Android,C=US", "-noprompt", NULL});
	if (!bad && (chmod(out, 0600) || (link(out, key) && errno != EEXIST))) {
		error_plain("Android: cannot publish '%s': %s", key, strerror(errno));
		bad = 1;
	}
	lib_remove_tree(tmp);
	return bad ? NULL : key;
}

static int toolchain(arena *a, const struct sdk *s, int doctor)
{
	if (java_path(a))
		return -1;
	int bad = 0;
	const char *commands[] = {"java", "javac", "jar", "keytool", "zip"};
	for (size_t i = 0; i < sizeof commands / sizeof *commands; i++) {
		char path[BUNDLE_PATH_MAX];
		if (!path_executable(commands[i], path, sizeof path)) {
			error_plain("Android: missing %s. %s", commands[i], i == 4 ?
				    "Install zip on PATH" : "Set JAVA_HOME to a JDK (Java 17 recommended)");
			bad = 1;
		} else if (doctor)
			printf("%s: %s\n", commands[i], path);
	}
	const char *tools[] = {"aapt2", "zipalign", "apksigner", "d8"};
	for (size_t i = 0; i < sizeof tools / sizeof *tools; i++) {
		if (access(lib_join(a, s->tools, tools[i]), X_OK)) {
			error_plain("Android: missing %s in %s. Install sdkmanager \"build-tools;36.0.0\"", tools[i], s->tools);
			bad = 1;
		}
	}
	if (doctor) {
		printf("SDK: %s\nPlatform: %s\nBuild Tools: %s\nNDK: %s\n", s->root, s->jar, s->tools, s->clang);
		const char *adb = lib_join(a, s->root, "platform-tools/adb");
		if (access(adb, X_OK)) {
			error_plain("Android: install adb with sdkmanager \"platform-tools\"");
			bad = 1;
		} else
			printf("adb: %s\n", adb);
		printf("Emulator: %s\n", access(lib_join(a, s->root, "emulator/emulator"), X_OK) ?
		       "optional, install with sdkmanager \"emulator\"" : "installed");
		if (!bad && invoke((const char *[]){"javac", "-version", NULL})) {
			error_plain("Android: set JAVA_HOME to a working JDK (Java 17 recommended)");
			bad = 1;
		}
	}
	return bad ? -1 : 0;
}

/* Cache the bridge separately from the APK. Editing Gyr code doesn't
 * require javac or D8, and an unchanged debug run skips all build tools. */
int android_hash_file(struct sha256 *hash, const char *path)
{
	FILE *file = fopen(path, "rb");
	if (!file)
		return -1;
	uint8_t bytes[16384];
	size_t n;
	while ((n = fread(bytes, 1, sizeof bytes, file)) != 0)
		sha256_update(hash, bytes, n);
	int bad = ferror(file);
	fclose(file);
	return bad ? -1 : 0;
}

static int hash_input(struct sha256 *hash, const char *path)
{
	struct sha256 file;
	uint8_t digest[SHA256_LEN];
	sha256_init(&file);
	if (android_hash_file(&file, path))
		return -1;
	sha256_final(&file, digest);
	sha256_update(hash, digest, sizeof digest);
	return 0;
}

static int hash_tool(struct sha256 *h, const char *path)
{
	struct stat st;
	if (stat(path, &st))
		return -1;
	sha256_update(h, path, strlen(path) + 1);
	sha256_update(h, &st.st_size, sizeof st.st_size);
	sha256_update(h, &st.st_mtime, sizeof st.st_mtime);
	sha256_update(h, &st.st_ino, sizeof st.st_ino);
	return 0;
}

/* Walk only the private, already depth-checked mobile_assets copy. */
static int hash_assets(arena *a, struct sha256 *hash, const char *path, size_t prefix)
{
	DIR *dir = opendir(path);
	if (!dir)
		return -1;
	int bad = 0;
	while (!bad) {
		errno = 0;
		struct dirent *entry = readdir(dir);
		if (!entry) {
			bad = errno != 0;
			break;
		}
		if (!strcmp(entry->d_name, ".") || !strcmp(entry->d_name, ".."))
			continue;
		const char *file = lib_join(a, path, entry->d_name);
		struct stat st;
		if (lstat(file, &st))
			bad = 1;
		else if (S_ISDIR(st.st_mode))
			bad = hash_assets(a, hash, file, prefix);
		else {
			sha256_update(hash, file + prefix, strlen(file + prefix) + 1);
			bad = !S_ISREG(st.st_mode) || hash_input(hash, file);
		}
	}
	closedir(dir);
	return bad;
}

static int cached(struct program *p, enum cache_kind kind, struct sha256 *hash, uint8_t key[32], const char *file)
{
	uint8_t digest[32];
	sha256_final(hash, digest);
	cache_key(p->cache, kind, digest, sizeof digest, key);
	const uint8_t *data;
	size_t n;
	if (cache_lookup(p->cache, &p->a, kind, key, &data, &n) != CACHE_HIT)
		return 0;
	return mobile_stage(file, data, n) ? -1 : 1;
}

static void remember(struct program *p, enum cache_kind kind, const uint8_t key[32], const char *path)
{
	struct stat st;
	if (stat(path, &st) || st.st_size <= 0 || st.st_size > CACHE_MAX_ENTRY - CACHE_HEADER_LEN)
		return;
	FILE *file = fopen(path, "rb");
	if (!file)
		return;
	size_t n = (size_t)st.st_size;
	uint8_t *bytes = arena_alloc(&p->a, n);
	if (fread(bytes, 1, n, file) == n)
		cache_store(p->cache, kind, key, bytes, n);
	fclose(file);
}

static int bridge(struct program *p, const struct sdk *s, const char *dir)
{
	arena *a = &p->a;
	const char *java = lib_join(a, p->std, "hal/android/GyrActivity.java");
	const char *classes = lib_join(a, dir, "classes");
	const char *jar = lib_join(a, dir, "bridge.jar");
	const char *dex = lib_join(a, dir, "classes.dex");
	const char *d8 = lib_join(a, s->tools, "d8");
	char minimum[16], javac[BUNDLE_PATH_MAX];
	snprintf(minimum, sizeof minimum, "%u", s->minimum);
	struct sha256 hash;
	sha256_init(&hash);
	sha256_update(&hash, minimum, strlen(minimum) + 1);
	uint8_t key[32];
	int cache = p->cache && path_executable("javac", javac, sizeof javac) && !hash_tool(&hash, javac) &&
		    !hash_tool(&hash, s->jar) && !hash_tool(&hash, d8) && !hash_input(&hash, java);
	if (cache) {
		int hit = cached(p, CACHE_KIND_ANDROID_DEX, &hash, key, dex);
		if (hit)
			return hit < 0 ? -1 : 0;
	}
	if (directory(classes))
		return -1;
	if (invoke((const char *[]){"javac", "-source", "8", "-target", "8", "-Xlint:-options", "-encoding", "UTF-8",
				    "-bootclasspath", s->jar, "-d", classes, java, NULL})) {
		error_plain("Android: check JAVA_HOME and the selected SDK with gyr android doctor");
		return -1;
	}
	if (invoke((const char *[]){"jar", "cf", jar, "-C", classes, ".", NULL}) ||
	    invoke((const char *[]){d8, "--min-api", minimum, "--lib", s->jar, "--output", dir, jar, NULL}))
		return -1;
	if (cache)
		remember(p, CACHE_KIND_ANDROID_DEX, key, dex);
	return 0;
}

/* Never reuse a distribution signature. External C link inputs can refer
 * to other files, so leave those links to the NDK on every build. */
static int apk_cache(struct program *p, const struct sdk *s, const char *dir, const char *keystore,
		     uint8_t key[32], const char *apk, int *store)
{
	if (!p->cache || (p->c && p->c->nfiles))
		return 0;
	arena *a = &p->a;
	struct sha256 hash;
	sha256_init(&hash);
	const char *assets = lib_join(a, dir, "assets");
	const char *files[] = {"Gyr.o", "AndroidManifest.xml", "classes.dex"};
	for (size_t i = 0; i < sizeof files / sizeof *files; i++)
		if (hash_input(&hash, lib_join(a, dir, files[i])))
			return 0;
	if (hash_input(&hash, lib_join(a, p->std, "hal/android/main.c")) || hash_input(&hash, keystore) ||
	    hash_tool(&hash, s->clang) || hash_tool(&hash, s->jar) ||
	    hash_tool(&hash, lib_join(a, s->tools, "aapt2")) || hash_tool(&hash, lib_join(a, s->tools, "zipalign")) ||
	    hash_tool(&hash, lib_join(a, s->tools, "apksigner")) || hash_assets(a, &hash, assets, strlen(assets)))
		return 0;
	sha256_update(&hash, &p->opt, sizeof p->opt);
	sha256_update(&hash, p->cfg.android.icon_background, sizeof p->cfg.android.icon_background);
	sha256_update(&hash, p->cfg.android.splash_background, sizeof p->cfg.android.splash_background);
	if (p->cfg.android.splash_png)
		sha256_update(&hash, p->cfg.android.splash_png, p->cfg.android.splash_len);
	if (p->cfg.app.png)
		sha256_update(&hash, p->cfg.app.png, p->cfg.app.png_len);
	for (uint32_t i = 0; i < p->host_mf->nneeded; i++)
		sha256_update(&hash, p->host_mf->needed[i], strlen(p->host_mf->needed[i]) + 1);
	*store = 1;
	return cached(p, CACHE_KIND_ANDROID_APK, &hash, key, apk);
}

struct signing {
	const char *key, *alias;
	int custom, key_pass;
};

/* A project can name the release key. Only an explicit package --release
 * selects that configuration. Passwords never go into gyr.toml or argv. */
static int signing_key(const struct opts *o, struct program *p, struct signing *sign)
{
	const struct android_config *cfg = &p->cfg.android;
	const char *project = p->proj && *p->proj ? p->proj : ".";
	const char *configured = *cfg->release_keystore && !path_is_abs(cfg->release_keystore) ?
				 lib_join(&p->a, project, cfg->release_keystore) : cfg->release_keystore;
	sign->key = env("GYR_ANDROID_KEYSTORE");
	sign->alias = env("GYR_ANDROID_KEY_ALIAS");
	sign->key_pass = env("GYR_ANDROID_KEY_PASS") != NULL;
	/* A development build also copies assets. Check both potential
	 * keystores before staging even when signing with the debug key. */
	char assets[BUNDLE_PATH_MAX], key[BUNDLE_PATH_MAX];
	if (realpath(lib_join(&p->a, project, "assets"), assets)) {
		const char *paths[] = {sign->key, configured};
		size_t len = strlen(assets);
		for (unsigned i = 0; i < 2; i++)
			if (paths[i] && *paths[i] && realpath(paths[i], key) &&
			    !strncmp(key, assets, len) && key[len] == '/') {
				error_plain("Android: keep signing keys outside the app's assets directory");
				return -1;
			}
	}
	if (o->release_sign) {
		if (!sign->key && *configured)
			sign->key = configured;
		if (!sign->alias && *cfg->release_key_alias)
			sign->alias = cfg->release_key_alias;
	}
	if (sign->key || sign->alias || o->release_sign ||
	    (!*cfg->release_keystore && (env("GYR_ANDROID_STORE_PASS") || sign->key_pass))) {
		if (!sign->key || !sign->alias || !env("GYR_ANDROID_STORE_PASS")) {
			error_plain("Android: %sset GYR_ANDROID_KEYSTORE, GYR_ANDROID_KEY_ALIAS and GYR_ANDROID_STORE_PASS together",
				    o->release_sign ? "package --release needs a signing key. " : "");
			return -1;
		}
		if (sign->alias[0] == '-' || (o->release_sign && !strcasecmp(sign->alias, "androiddebugkey"))) {
			error_plain("Android: use a valid release key alias distinct from androiddebugkey");
			return -1;
		}
		sign->custom = 1;
	} else {
		sign->alias = "androiddebugkey";
		sign->key = debug_key(&p->a);
	}
	return sign->key ? 0 : -1;
}

struct package {
	const char *dir, *file;
	const char *abi[ANDROID_ABIS_MAX];
	unsigned count;
	struct signing sign;
	const char *bundletool;
};

static int package_apk(arena *a, const struct sdk *s, const struct package *pkg)
{
	const char *aligned = lib_join(a, pkg->dir, "aligned.apk");
	const char *raw = lib_join(a, pkg->dir, "unsigned.apk");
	const char *zip[6 + ANDROID_ABIS_MAX] = {"zip", "-q", "-0", "unsigned.apk"};
	for (unsigned i = 0; i < pkg->count; i++)
		zip[4 + i] = abi_library(a, pkg->abi[i]);
	zip[4 + pkg->count] = "classes.dex";
	if (mobile_invoke("Android", zip, pkg->dir, NULL) ||
	    invoke((const char *[]){lib_join(a, s->tools, "zipalign"), "-P", "16", "4", raw, aligned, NULL}))
		return -1;
	const char *signer = lib_join(a, s->tools, "apksigner");
	const struct signing *key = &pkg->sign;
	const char *pass = key->custom ? "env:GYR_ANDROID_STORE_PASS" : "pass:android";
	const char *kp = key->custom && key->key_pass ? "env:GYR_ANDROID_KEY_PASS" : pass;
	if (invoke((const char *[]){signer, "sign", "--ks", key->key, "--ks-key-alias", key->alias,
				    "--ks-pass", pass, "--key-pass", kp, "--out", pkg->file, aligned, NULL}))
		return -1;
	return invoke((const char *[]){signer, "verify", pkg->file, NULL});
}

/* Use the standalone all-in-one JAR or a bundletool launcher on PATH.
 * Run inside the private staging tree, so --modules and --metadata-file
 * never have to parse punctuation in the project's path. */
static const char *bundletool_path(arena *a)
{
	const char *jar = env("GYR_ANDROID_BUNDLETOOL");
	char path[BUNDLE_PATH_MAX];
	struct stat st;
	if (jar && realpath(jar, path) && !stat(path, &st) && S_ISREG(st.st_mode) && !access(path, R_OK))
		return arena_strndup(a, path, strlen(path));
	if (!jar && path_executable("bundletool", path, sizeof path))
		return "bundletool";
	return NULL;
}

static int bundletool(const struct package *pkg, int validate, int symbols)
{
	const char *args[9 + ANDROID_ABIS_MAX];
	char metadata[ANDROID_ABIS_MAX][192];
	unsigned n = 0;
	if (!strcmp(pkg->bundletool, "bundletool")) {
		args[n++] = "bundletool";
	} else {
		args[n++] = "java";
		args[n++] = "-jar";
		args[n++] = pkg->bundletool;
	}
	if (validate) {
		args[n++] = "validate";
		args[n++] = "--bundle=signed.aab";
	} else {
		args[n++] = "build-bundle";
		args[n++] = "--modules=base.zip";
		args[n++] = "--config=BundleConfig.json";
		args[n++] = "--output=unsigned.aab";
		for (unsigned i = 0; symbols && i < pkg->count; i++) {
			snprintf(metadata[i], sizeof metadata[i], "--metadata-file=com.android.tools.build.debugsymbols/"
				 "%s/libgyr.so.dbg:symbols/%s/libgyr.so", pkg->abi[i], pkg->abi[i]);
			args[n++] = metadata[i];
		}
	}
	args[n] = NULL;
	return mobile_invoke("Android", args, pkg->dir, NULL);
}

static int move_file(arena *a, const char *dir, const char *src, const char *dest)
{
	if (!rename(lib_join(a, dir, src), lib_join(a, dir, dest)))
		return 0;
	error_plain("Android: cannot move %s to %s: %s", src, dest, strerror(errno));
	return -1;
}

static int package_aab(arena *a, const struct package *pkg, int symbols)
{
	const char *dir = pkg->dir;
	const char *base = lib_join(a, dir, "base");
	const char *raw = lib_join(a, dir, "unsigned.aab");
	static const char config[] = "{\"optimizations\":{\"uncompressNativeLibraries\":"
				     "{\"enabled\":true,\"alignment\":\"PAGE_ALIGNMENT_16K\"}}}";
	if (directory(base) || directory(lib_join(a, base, "manifest")) || directory(lib_join(a, base, "dex")) ||
	    mobile_invoke("Android", (const char *[]){"unzip", "-q", "unsigned.apk", "-d", "base", NULL}, dir, NULL) ||
	    move_file(a, dir, "base/AndroidManifest.xml", "base/manifest/AndroidManifest.xml") ||
	    move_file(a, dir, "classes.dex", "base/dex/classes.dex") || move_file(a, dir, "lib", "base/lib") ||
	    mobile_stage(lib_join(a, dir, "BundleConfig.json"), config, sizeof config - 1) ||
	    mobile_invoke("Android", (const char *[]){"zip", "-q", "-0", "-r", "../base.zip", ".", NULL}, base, NULL) ||
	    bundletool(pkg, 0, symbols))
		return -1;
	/* App Bundles use JAR signatures. Verify the selected alias too,
	 * trusting the same keystore so self-signed upload keys are valid. */
	const struct signing *key = &pkg->sign;
	const char *store = key->custom ? "-storepass:env" : "-storepass";
	const char *pass = key->custom ? "GYR_ANDROID_STORE_PASS" : "android";
	const char *kp = key->custom && key->key_pass ? "GYR_ANDROID_KEY_PASS" : pass;
	if (invoke((const char *[]){"jarsigner", "-keystore", key->key, store, pass,
				    key->custom ? "-keypass:env" : "-keypass", kp,
				    "-signedjar", pkg->file, raw, key->alias, NULL}) ||
	    invoke((const char *[]){"jarsigner", "-verify", "-strict", "-keystore", key->key, store, pass,
				    pkg->file, key->alias, NULL}))
		return -1;
	return bundletool(pkg, 1, 0);
}

static int build_staged(const struct opts *o, struct program *p, const char *dir, const char *output,
			const struct a64_image *image)
{
	arena *a = &p->a;
	struct sdk s = {0};
	struct package pkg = {.dir = dir, .file = lib_join(a, dir, o->aab ? "signed.aab" : "signed.apk")};
	const char *primary = p->host_mf->arch == HOST_ARCH_X86_64 ? "x86_64" : "arm64-v8a";
	const struct android_config *cfg = &p->cfg.android;
	size_t len = strlen(output);
	if (len >= 4 && !strcasecmp(output + len - 4, o->aab ? ".apk" : ".aab")) {
		error_plain("Android: '%s' conflicts with %s output. Choose --format %s for this filename",
			    output, o->aab ? "AAB" : "APK", o->aab ? "apk" : "aab");
		return -1;
	}
	if (o->cmd == CMD_PACKAGE && cfg->nabis) {
		for (unsigned i = 0; i < cfg->nabis; i++)
			pkg.abi[pkg.count++] = cfg->abis[i];
	} else {
		pkg.abi[pkg.count++] = primary;
	}
	if (discover(a, cfg, &s) || toolchain(a, &s, 0))
		return -1;
	if (o->aab) {
		pkg.bundletool = bundletool_path(a);
		char path[BUNDLE_PATH_MAX];
		if (!pkg.bundletool) {
			error_plain("Android: install bundletool on PATH or set GYR_ANDROID_BUNDLETOOL to bundletool-all.jar (docs/android.md)");
			return -1;
		}
		if (!path_executable("unzip", path, sizeof path) || !path_executable("jarsigner", path, sizeof path)) {
			error_plain("Android: AAB builds require unzip and the JDK's jarsigner on PATH");
			return -1;
		}
	}
	if (signing_key(o, p, &pkg.sign) || mobile_assets(p->proj && *p->proj ? p->proj : ".", dir) ||
	    manifest(p, lib_join(a, dir, "AndroidManifest.xml"), &s) || bridge(p, &s, dir))
		return -1;
	uint8_t digest[32];
	int store = 0;
	int cache = !o->aab && !pkg.sign.custom && !o->native_symbols && pkg.count == 1 && !strcmp(primary, pkg.abi[0]);
	int hit = cache ? apk_cache(p, &s, dir, pkg.sign.key, digest, pkg.file, &store) : 0;
	if (hit < 0)
		return -1;
	const char *symbols = lib_join(a, dir, "symbols");
	if (!hit) {
		if (directory(lib_join(a, dir, "lib")) || (o->native_symbols && directory(symbols)))
			return -1;
		for (unsigned i = 0; i < pkg.count; i++) {
			const char *abi = pkg.abi[i];
			const char *object = lib_join(a, dir, "Gyr.o");
			if (strcmp(abi, primary)) {
				object = lib_join(a, dir, "Gyr-other.o");
				if (android_variant(o, !strcmp(abi, "x86_64") ? "android-x86_64" : "android-aarch64", object))
					return -1;
			}
			if (native_library(p, dir, &s, abi, object, o->native_symbols))
				return -1;
		}
		if (resources(p, dir, &s, o->aab) ||
		    (o->aab ? package_aab(a, &pkg, o->native_symbols) : package_apk(a, &s, &pkg)))
			return -1;
		if (store)
			remember(p, CACHE_KIND_ANDROID_APK, digest, pkg.file);
	} else {
		puts("Android: reusing unchanged debug APK");
	}
	if (o->cmd == CMD_RUN)
		return android_deploy(o, p, s.root, s.minimum, pkg.file, image);
	char *archive = NULL;
	if (o->native_symbols) {
		const char *zip = lib_join(a, dir, "symbols.zip");
		if (mobile_invoke("Android", (const char *[]){"zip", "-q", "-r", zip, ".", NULL}, symbols, NULL))
			return -1;
		size_t cap = strlen(output) + sizeof ".symbols.zip";
		archive = arena_alloc(a, cap);
		snprintf(archive, cap, "%s.symbols.zip", output);
		if (link(zip, archive)) {
			error_plain("Android: cannot publish '%s': %s", archive, strerror(errno));
			return -1;
		}
	}
	if (link(pkg.file, output)) {
		error_plain("Android: cannot publish '%s': %s", output, strerror(errno));
		if (archive)
			unlink(archive);
		return -1;
	}
	printf("Android: %s (%s", output, pkg.abi[0]);
	for (unsigned i = 1; i < pkg.count; i++)
		printf(", %s", pkg.abi[i]);
	printf(", %s)\n", pkg.sign.custom ? "signed" : "debug-signed, for local testing");
	if (archive)
		printf("Android: native symbols in %s\n", archive);
	return 0;
}
#endif

int android_build(const struct opts *o, struct program *p, const struct a64_image *image)
{
#ifdef _WIN32
	(void)o;
	(void)p;
	(void)image;
	error_plain("Android app builds require macOS or Linux with the Android SDK and NDK (docs/android.md)");
	return -1;
#else
	return mobile_build(o, p, image, o->aab ? "aab" : "apk", build_staged);
#endif
}

int cmd_android(const struct opts *o)
{
	if (o->ninputs != 1 || (strcmp(o->inputs[0], "doctor") && strcmp(o->inputs[0], "devices"))) {
		error_plain("usage: gyr android doctor | devices");
		return EXIT_USAGE;
	}
#ifdef _WIN32
	error_plain("Android tools require macOS or Linux");
	return EXIT_ERRORS;
#else
	arena a = {0};
	int bad;
	if (!strcmp(o->inputs[0], "doctor")) {
		struct sdk s = {0};
		bad = discover(&a, &(struct android_config){0}, &s) || toolchain(&a, &s, 1);
		if (!bad) {
			const char *tool = bundletool_path(&a);
			printf("Bundletool: %s\n", tool ? tool : "optional for AAB, set GYR_ANDROID_BUNDLETOOL");
			puts("Ready to build ARM64 and x86_64 APKs. Run gyr android devices to list deployment targets.");
		}
	} else {
		const char *root = sdk_root(&a);
		bad = !root || android_devices(root);
	}
	arena_free(&a);
	return bad ? EXIT_ERRORS : EXIT_OK;
#endif
}
