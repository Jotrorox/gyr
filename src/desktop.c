/* Desktop packaging is selected by the target, also for cross-builds.
 * All outputs are inside a new directory. No build installs anything. */
#define _XOPEN_SOURCE 700
#include "desktop.h"
#include "host.h"
#include "macho.h"
#include "pe.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>
#ifdef __APPLE__
#include <sys/wait.h>
#endif

/* Decode one non-NUL scalar for display names and Windows UTF-16. */
static uint32_t scalar(const char **at)
{
	const uint8_t *s = (const uint8_t *)*at;
	uint32_t n = *s < 128 ? 1 : *s < 194 ? 0 : *s < 224 ? 2 : *s < 240 ? 3 : *s < 245 ? 4 : 0;
	if (!n)
		return 0;
	uint32_t u = n == 1 ? *s : *s & (127u >> n);
	for (uint32_t i = 1; i < n; i++) {
		if ((s[i] & 192u) != 128u)
			return 0;
		u = (u << 6) | (s[i] & 63u);
	}
	if ((n == 3 && u < 2048) || (n == 4 && u < 65536) || (u >= 0xd800 && u <= 0xdfff) ||
	    u > 0x10ffff || u == 0xfffe || u == 0xffff)
		return 0;
	*at += n;
	return u;
}

static int letter(char c)
{
	return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}

static int digit(char c) { return c >= '0' && c <= '9'; }

/* These strings become launcher names, file names and registration keys. */
static int identifier(const char *id, int android)
{
	int dot = 0;
	if (!letter(*id))
		return 0;
	for (; *id; id++) {
		if (*id == '.') {
			if (!letter(id[1]))
				return 0;
			dot = 1;
		} else if (!letter(*id) && !digit(*id) && *id != (android ? '_' : '-'))
			return 0;
	}
	return dot;
}

static int version_parts(const char *p, uint16_t parts[3])
{
	for (unsigned i = 0; i < 3; i++) {
		if (!digit(*p))
			return 0;
		unsigned x = 0;
		while (digit(*p)) {
			x = x * 10u + (unsigned)(*p++ - '0');
			if (x > UINT16_MAX)
				return 0;
		}
		parts[i] = (uint16_t)x;
		if (!*p)
			return 1;
		if (*p++ != '.')
			return 0;
	}
	return 0;
}

uint32_t ios_minimum(const char *text)
{
	uint16_t parts[3] = {0};
	if (!version_parts(text, parts) || parts[0] < 14 || parts[1] > 255 || parts[2] > 255)
		return 0;
	return MACHO_VERSION(parts[0], parts[1], parts[2]);
}

static int association(const char *s, int scheme)
{
	if (!*s || (scheme && !letter(*s)))
		return 0;
	for (; *s; s++)
		if (!(*s >= 'a' && *s <= 'z') && !digit(*s) && *s != '-' &&
		    !(scheme && (*s == '+' || *s == '.')))
			return 0;
	return 1;
}

int ios_usage_valid(const char *text)
{
	int visible = 0;
	while (*text) {
		uint32_t u = scalar(&text);
		if (u < 32 || (u >= 127 && u <= 159))
			return 0;
		visible |= u != ' ';
	}
	return visible;
}

int desktop_validate(struct desktop_app *app, int android)
{
	int before = diag_error_count();
	const char *p = app->name;
	int ok = *p && *p != '.' && *p != ' ' && p[strlen(p) - 1] != ' ' && !strpbrk(p, "/\\:");
	while (*p && ok) {
		uint32_t u = scalar(&p);
		ok = u >= 32 && !(u >= 127 && u <= 159);
	}
	if (!ok)
		error_at(app->table, "[app] name must be a display name without path separators or control characters");
	if (!identifier(app->id, android))
		error_at(app->table, android ? "[app] Android identifier needs at least two dot-separated names "
			 "starting with a letter and containing only letters, digits or underscores"
			 : "[app] identifier must be a dotted identifier such as com.example.MyApp");
	if (!app->version[0])
		strcpy(app->version, "1.0.0");
	if (!version_parts(app->version, app->parts))
		error_at(app->table, "[app] version must have one to three decimal components in 0..65535");
	for (int scheme = 0; scheme <= 1; scheme++) {
		uint32_t count = scheme ? app->nschemes : app->nextensions;
		char (*items)[APP_TOKEN_MAX + 1] = scheme ? app->schemes : app->extensions;
		for (uint32_t i = 0; i < count; i++) {
			if (!association(items[i], scheme))
				error_at(app->table, "[app] invalid %s '%s'", scheme ? "URL scheme" : "extension", items[i]);
			for (uint32_t j = 0; j < i; j++)
				if (!strcmp(items[i], items[j]))
					error_at(app->table, "[app] duplicate association '%s'", items[i]);
		}
	}
	return before == diag_error_count() ? 0 : -1;
}

static uint32_t be32(const uint8_t *p)
{
	return (uint32_t)p[0] << 24 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 8 | p[3];
}

/* ICNS and modern PE resources can carry PNG directly. Xcode's asset
 * compiler makes the smaller iPhone sizes from one 1024px PNG. */
int app_icon(struct desktop_app *app, const uint8_t *png, size_t n, enum icon_target target)
{
	if (n < 45 || n > (target == ICON_DESKTOP ? APP_ICON_BYTES_MAX : MOBILE_ICON_BYTES_MAX) ||
	    memcmp(png, "\211PNG\r\n\032\n\0\0\0\rIHDR", 16))
		goto invalid;
	uint32_t w = be32(png + 16);
	int indexed = (target == ICON_ANDROID || target == ICON_ANDROID_SPLASH) && png[25] == 3;
	if (w != be32(png + 20) || png[26] || png[27] || png[28] > 1 ||
	    (png[24] != 8 && !(indexed && (png[24] == 1 || png[24] == 2 || png[24] == 4))))
		goto invalid;
	if (target == ICON_DESKTOP) {
		if (w < 16 || w > 256 || (w & (w - 1u)) || png[25] != 6)
			goto invalid;
	} else if (w < 16 || w > 1024 || (target == ICON_IOS && w != 1024) ||
		   (!indexed && png[25] != 2 && png[25] != 6)) {
		goto invalid;
	}
	int data = 0, palette = 0;
	for (size_t off = 8; n - off >= 12;) {
		const uint8_t *chunk = png + off;
		uint32_t len = be32(chunk);
		if (len > n - off - 12)
			goto invalid;
		off += len + 12;
		if (indexed && !memcmp(chunk + 4, "PLTE", 4)) {
			if (data || palette || !len || len % 3 || len / 3 > (1u << png[24]))
				goto invalid;
			palette = 1;
		}
		if (!memcmp(chunk + 4, "IDAT", 4) && len)
			data = 1;
		if (!memcmp(chunk + 4, "IEND", 4) && !len && data && (!indexed || palette) && off == n) {
			app->png = png;
			app->png_len = (uint32_t)n;
			app->pixels = w;
			return 0;
		}
	}
invalid:
	if (target == ICON_ANDROID || target == ICON_ANDROID_SPLASH)
		error_at(app->table, "%s needs a square RGB, RGBA or indexed PNG of 16 to 1024 pixels",
			 target == ICON_ANDROID ? "[app] Android icon" : "[android] splash_icon");
	else if (target == ICON_IOS)
		error_at(app->table, "[app] iOS icon needs a 1024 by 1024 8-bit RGB or RGBA PNG");
	else
		error_at(app->table, "[app] icon needs a square 8-bit RGBA PNG of 16, 32, 64, 128 or 256 pixels");
	return -1;
}

/* Windows resource trees have three sorted levels (type, ID, language).
 * The version block is a DWORD-aligned tree of length-prefixed UTF-16
 * records. Its strings are bounded by APP_NAME_MAX and APP_ID_MAX. */
static void put16(uint8_t *p, uint32_t x)
{
	p[0] = (uint8_t)x;
	p[1] = (uint8_t)(x >> 8);
}

static void put32(uint8_t *p, uint32_t x)
{
	put16(p, x);
	put16(p + 2, x >> 16);
}

static uint32_t align4(uint32_t n) { return (n + 3u) & ~3u; }

static uint32_t wide(uint8_t *p, const char *s)
{
	uint32_t n = 0;
	while (*s) {
		uint32_t u = scalar(&s);
		if (!u)
			break;
		if (u > 65535) {
			u -= 65536;
			put16(p + n, 0xd800 + (u >> 10));
			n += 2;
			u = 0xdc00 + (u & 1023u);
		}
		put16(p + n, u);
		n += 2;
	}
	return n + 2; /* trailing NUL in the zeroed arena */
}

static uint32_t record(uint8_t *p, const char *key, uint32_t size, int text)
{
	put16(p + 2, size);
	put16(p + 4, (uint32_t)text);
	return align4(6 + wide(p + 6, key));
}

static uint32_t version_info(uint8_t *p, const struct desktop_app *app)
{
	uint32_t n = record(p, "VS_VERSION_INFO", 52, 0);
	uint8_t *info = p + n;
	put32(info, 0xfeef04bd);
	put32(info + 4, 0x10000);
	for (unsigned i = 0; i < 2; i++) {
		put32(info + 8 + 8 * i, ((uint32_t)app->parts[0] << 16) | app->parts[1]);
		put32(info + 12 + 8 * i, (uint32_t)app->parts[2] << 16);
	}
	put32(info + 24, 0x3f);
	put32(info + 32, 0x40004); /* NT, Win32 */
	put32(info + 36, 1);      /* VFT_APP */
	n += 52;
	uint32_t strings = n;
	n += record(p + n, "StringFileInfo", 0, 1);
	uint32_t table = n;
	n += record(p + n, "040904B0", 0, 1);
	const char *fields[][2] = {{"FileDescription", app->name}, {"FileVersion", app->version},
				   {"InternalName", app->id}, {"ProductName", app->name},
				   {"ProductVersion", app->version}};
	for (size_t i = 0; i < sizeof fields / sizeof *fields; i++) {
		uint32_t start = n;
		n += record(p + n, fields[i][0], 0, 1);
		uint32_t bytes = wide(p + n, fields[i][1]);
		n += bytes;
		put16(p + start, n - start);
		put16(p + start + 2, bytes / 2);
		n = align4(n);
	}
	put16(p + table, n - table);
	put16(p + strings, n - strings);
	uint32_t vars = n;
	n += record(p + n, "VarFileInfo", 0, 1);
	uint32_t translation = n;
	n += record(p + n, "Translation", 4, 0);
	put16(p + n, 0x409);
	put16(p + n + 2, 1200);
	n += 4;
	put16(p + translation, n - translation);
	put16(p + vars, n - vars);
	put16(p, n);
	return n;
}

void desktop_win_resources(arena *a, const struct desktop_app *app, uint32_t rva, struct pe_extra_sect *out)
{
	/* Layout: root, then per type two one-child directories and one
	 * 16-byte data entry. All refs except payload RVAs are section-relative. */
	uint32_t types = app->png ? 3u : 1u, dirs = 16 + 8 * types, n = dirs + 64 * types;
	uint8_t *p = arena_alloc(a, n + app->png_len + 24 + 1024 + APP_NAME_MAX * 4 + APP_ID_MAX * 2);
	put16(p + 14, types);
	for (uint32_t i = 0; i < types; i++) {
		uint32_t type = i == types - 1 ? 16 : i ? 14 : 3; /* VERSION, GROUP_ICON, ICON */
		uint32_t at = dirs + i * 64;
		put32(p + 16 + 8 * i, type);
		put32(p + 20 + 8 * i, 0x80000000u | at);
		put16(p + at + 14, 1);
		put32(p + at + 16, 1);
		put32(p + at + 20, 0x80000000u | (at + 24));
		put16(p + at + 38, 1);
		put32(p + at + 40, 0x409);
		put32(p + at + 44, at + 48);
		uint32_t size;
		if (type == 3) {
			size = app->png_len;
			memcpy(p + n, app->png, size);
		} else if (type == 14) {
			size = 20;
			put16(p + n + 2, 1);
			put16(p + n + 4, 1);
			p[n + 6] = p[n + 7] = (uint8_t)app->pixels;
			put16(p + n + 10, 1);
			put16(p + n + 12, 32);
			put32(p + n + 14, app->png_len);
			put16(p + n + 18, 1);
		} else {
			size = version_info(p + n, app);
		}
		put32(p + at + 48, rva + n);
		put32(p + at + 52, size);
		n += align4(size);
	}
	*out = (struct pe_extra_sect){".rsrc", p, n};
}

/* Host bundles contain only regular files in the project's assets/
 * tree. Never follow links, overwrite a directory or copy the output
 * back into itself. Keep recursion and path growth explicitly bounded. */
#define BUNDLE_DEPTH_MAX 32

static int bundle_copy(const char *src, const char *dst, const char *output, unsigned depth)
{
	struct stat st;
	if (depth > BUNDLE_DEPTH_MAX) {
		error_plain("bundle: BUNDLE_DEPTH_MAX = %d exceeded at '%s'", BUNDLE_DEPTH_MAX, src);
		return -1;
	}
#ifdef _MSC_VER
	/* The UCRT's stat follows reparse points, including junctions. */
	if (gyr_is_reparse_point(src)) {
		error_plain("bundle: expected only regular files and directories: '%s'", src);
		return -1;
	}
#endif
	if (lstat(src, &st) != 0) {
		if (!depth && errno == ENOENT)
			return 0;
		goto fail;
	}
	if (S_ISDIR(st.st_mode)) {
		char *resolved = realpath(src, NULL);
		if (!resolved)
			goto fail;
		int inside = !strcmp(resolved, output);
		free(resolved);
		if (inside) {
			error_plain("bundle: output directory inside assets");
			return -1;
		}
		if (mkdir(dst, 0755) != 0)
			goto fail;
		DIR *dir = opendir(src);
		if (!dir)
			goto fail;
		int bad = 0;
		while (!bad) {
			errno = 0;
			struct dirent *e = readdir(dir);
			if (!e) {
				if (errno) {
					error_plain("bundle: cannot read '%s': %s", src, strerror(errno));
					bad = -1;
				}
				break;
			}
			if (!strcmp(e->d_name, ".") || !strcmp(e->d_name, ".."))
				continue;
			char in[BUNDLE_PATH_MAX], out[BUNDLE_PATH_MAX];
			if (snprintf(in, sizeof in, "%s/%s", src, e->d_name) >= BUNDLE_PATH_MAX ||
			    snprintf(out, sizeof out, "%s/%s", dst, e->d_name) >= BUNDLE_PATH_MAX) {
				error_plain("bundle: BUNDLE_PATH_MAX = %d exceeded", BUNDLE_PATH_MAX);
				bad = -1;
				break;
			}
			bad = bundle_copy(in, out, output, depth + 1);
		}
		closedir(dir);
		return bad;
	}
	if (!S_ISREG(st.st_mode) || !depth) {
		error_plain("bundle: expected an assets directory containing only regular files and directories: '%s'", src);
		return -1;
	}
	FILE *in = fopen(src, "rb");
	if (!in)
		goto fail;
	FILE *out = fopen(dst, "wbx");
	if (!out) {
		fclose(in);
		goto fail;
	}
	unsigned char buf[8192];
	size_t n;
	while ((n = fread(buf, 1, sizeof buf, in)) && fwrite(buf, 1, n, out) == n)
		;
	int bad = n != 0 || ferror(in);
	fclose(in);
	if (!fclose(out) && !bad)
		return 0;
fail:
	error_plain("bundle: cannot copy '%s' to '%s': %s", src, dst, strerror(errno));
	return -1;
}

int desktop_bundle_paths(const struct desktop_app *app, const struct host_manifest *host, const char *output,
			 char *bundle, char *path, size_t cap)
{
	int mac = app->name[0] && host->image == HOST_IMAGE_MACHO64;
	const char *base = app->name[0] ? app->name : path;
	const char *exe = !app->name[0] ? "game" : mac ? app->name : app->id;
	const char *suffix = host->image == HOST_IMAGE_PE64 ? ".exe" : "";
	if (snprintf(bundle, BUNDLE_PATH_MAX, "%s%s", output ? output : base, output ? "" : mac ? ".app" : ".dist")
		>= BUNDLE_PATH_MAX ||
	    (size_t)snprintf(path, cap, "%s/%s%s%s", bundle, mac ? "Contents/MacOS/" : "", exe, suffix) >= cap ||
	    (app->name[0] && strlen(bundle) + APP_ID_MAX + 32 >= BUNDLE_PATH_MAX)) {
		error_plain("bundle: BUNDLE_PATH_MAX = %d exceeded", BUNDLE_PATH_MAX);
		return -1;
	}
	return 0;
}

/* The caller bounds dir and all generated names in desktop_bundle_paths. */
static FILE *create(const char *dir, const char *base, const char *suffix)
{
	char path[BUNDLE_PATH_MAX];
	if (snprintf(path, sizeof path, "%s/%s%s", dir, base, suffix) >= BUNDLE_PATH_MAX) {
		error_plain("bundle: BUNDLE_PATH_MAX = %d exceeded", BUNDLE_PATH_MAX);
		return NULL;
	}
	FILE *f = fopen(path, "wbx");
	if (!f)
		error_plain("bundle: cannot create '%s': %s", path, strerror(errno));
	return f;
}

static int finish(FILE *f, const char *dir, const char *executable)
{
	int bad = ferror(f);
	if (fclose(f) != 0 || bad) {
		error_plain("bundle: cannot finish writing files in '%s'", dir);
		return -1;
	}
	if (executable) {
		char path[BUNDLE_PATH_MAX];
		if (snprintf(path, sizeof path, "%s/%s", dir, executable) >= BUNDLE_PATH_MAX ||
		    chmod(path, 0755) != 0) {
			error_plain("bundle: cannot make '%s' executable", path);
			return -1;
		}
	}
	return 0;
}

static void xml(FILE *f, const char *value)
{
	for (; *value; value++) {
		if (*value == '&')
			fputs("&amp;", f);
		else if (*value == '<')
			fputs("&lt;", f);
		else if (*value == '>')
			fputs("&gt;", f);
		else
			fputc((unsigned char)*value, f);
	}
}

static void plist(FILE *f, const char *key, const char *value)
{
	fprintf(f, "<key>%s</key><string>", key);
	xml(f, value);
	fputs("</string>\n", f);
}

static void big32(FILE *f, uint32_t n)
{
	for (int i = 24; i >= 0; i -= 8)
		fputc((int)((n >> i) & 255), f);
}

/* Xcode expands build settings inside the plist. Preserve literal dollar
 * signs in user text, even when a name contains the spelling of a setting. */
static void escape_setting(char *out, const char *text)
{
	for (const char *p = text; *p; p++) {
		if (*p == '$') {
			memcpy(out, "$(GYR_DOLLAR)", sizeof "$(GYR_DOLLAR)" - 1);
			out += sizeof "$(GYR_DOLLAR)" - 1;
		} else {
			*out++ = *p;
		}
	}
	*out = 0;
}

static void apple_plist(FILE *f, const struct desktop_app *app, int ios)
{
	char escaped[APP_NAME_MAX * (sizeof "$(GYR_DOLLAR)" - 1) + 1];
	if (ios)
		escape_setting(escaped, app->name);
	else
		strcpy(escaped, app->name);
	fputs("<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<plist version=\"1.0\"><dict>\n", f);
	plist(f, "CFBundlePackageType", "APPL");
	plist(f, "CFBundleInfoDictionaryVersion", "6.0");
	plist(f, "CFBundleExecutable", ios ? "Gyr" : app->name);
	plist(f, "CFBundleIdentifier", app->id);
	plist(f, "CFBundleName", escaped);
	plist(f, "CFBundleDisplayName", escaped);
	plist(f, "CFBundleShortVersionString", app->version);
	plist(f, "CFBundleVersion", app->version);
	if (!ios) {
		plist(f, "LSMinimumSystemVersion", "11.0");
		fputs("<key>NSHighResolutionCapable</key><true/>\n", f);
	}
	if (app->nextensions) {
		fputs("<key>CFBundleDocumentTypes</key><array><dict>\n", f);
		plist(f, "CFBundleTypeName", escaped);
		plist(f, "CFBundleTypeRole", "Editor");
		if (ios) {
			fputs("<key>LSItemContentTypes</key><array>\n", f);
			for (uint32_t i = 0; i < app->nextensions; i++)
				fprintf(f, "<string>%s.%s</string>\n", app->id, app->extensions[i]);
		} else {
			fputs("<key>CFBundleTypeExtensions</key><array>\n", f);
			for (uint32_t i = 0; i < app->nextensions; i++)
				fprintf(f, "<string>%s</string>\n", app->extensions[i]);
		}
		fputs("</array></dict></array>\n", f);
		if (ios) {
			/* The bridge passes a copy in the sandbox to the app. It
			 * doesn't keep a security-scoped URL open after the callback. */
			fputs("<key>LSSupportsOpeningDocumentsInPlace</key><false/>\n", f);
			fputs("<key>UTImportedTypeDeclarations</key><array>\n", f);
			for (uint32_t i = 0; i < app->nextensions; i++)
				fprintf(f, "<dict><key>UTTypeIdentifier</key><string>%s.%s</string>"
					   "<key>UTTypeConformsTo</key><array><string>public.data</string></array>"
					   "<key>UTTypeTagSpecification</key><dict><key>public.filename-extension</key>"
					   "<array><string>%s</string></array></dict></dict>\n",
					app->id, app->extensions[i], app->extensions[i]);
			fputs("</array>\n", f);
		}
	}
	if (app->nschemes) {
		fputs("<key>CFBundleURLTypes</key><array><dict>\n", f);
		plist(f, "CFBundleURLName", app->id);
		fputs("<key>CFBundleURLSchemes</key><array>\n", f);
		for (uint32_t i = 0; i < app->nschemes; i++)
			fprintf(f, "<string>%s</string>\n", app->schemes[i]);
		fputs("</array></dict></array>\n", f);
	}
}

int mobile_assets(const char *project, const char *dir)
{
	char src[BUNDLE_PATH_MAX], dst[BUNDLE_PATH_MAX];
	if (snprintf(src, sizeof src, "%s/assets", project) >= BUNDLE_PATH_MAX ||
	    snprintf(dst, sizeof dst, "%s/assets", dir) >= BUNDLE_PATH_MAX) {
		error_plain("bundle: BUNDLE_PATH_MAX = %d exceeded", BUNDLE_PATH_MAX);
		return -1;
	}
	if (bundle_copy(src, dst, dir, 0))
		return -1;
	/* Both packaging tools expect a directory even when there are no assets. */
	if (mkdir(dst, 0755) && errno != EEXIST) {
		error_plain("bundle: cannot create '%s': %s", dst, strerror(errno));
		return -1;
	}
	return 0;
}

int ios_resources(const struct desktop_app *app, const struct ios_config *ios, const char *project,
		  const char *dir)
{
	if (mobile_assets(project, dir))
		return -1;
	FILE *f = create(dir, "Info.plist", "");
	if (!f)
		return -1;
	apple_plist(f, app, 1);
	char usage[IOS_USAGE_MAX * (sizeof "$(GYR_DOLLAR)" - 1) + 1];
	if (ios->microphone_usage[0]) {
		escape_setting(usage, ios->microphone_usage);
		plist(f, "NSMicrophoneUsageDescription", usage);
	}
	if (ios->motion_usage[0]) {
		escape_setting(usage, ios->motion_usage);
		plist(f, "NSMotionUsageDescription", usage);
	}
	fputs("<key>LSRequiresIPhoneOS</key><true/>\n"
	      "<key>UILaunchScreen</key><dict/>\n"
	      "<key>UIApplicationSceneManifest</key><dict>\n"
	      "<key>UIApplicationSupportsMultipleScenes</key><false/>\n"
	      "<key>UISceneConfigurations</key><dict>\n"
	      "<key>UIWindowSceneSessionRoleApplication</key><array><dict>\n", f);
	plist(f, "UISceneConfigurationName", "Gyr");
	plist(f, "UISceneDelegateClassName", "GyrSceneDelegate");
	fputs("</dict></array></dict></dict>\n<key>UISupportedInterfaceOrientations</key><array>\n", f);
	static const char *const names[IOS_ORIENTATION_COUNT] = {
		"Portrait", "PortraitUpsideDown", "LandscapeLeft", "LandscapeRight",
	};
	for (uint32_t i = 0; i < (ios->count ? ios->count : 1); i++)
		fprintf(f, "<string>UIInterfaceOrientation%s</string>\n",
			names[ios->count ? ios->orientations[i] : IOS_PORTRAIT]);
	fputs("</array></dict></plist>\n", f);
	return finish(f, dir, NULL);
}

static int mac_bundle(const struct desktop_app *app, const char *dir)
{
	FILE *f = create(dir, "Contents/Info.plist", "");
	if (!f)
		return -1;
	apple_plist(f, app, 0);
	if (app->png)
		plist(f, "CFBundleIconFile", "AppIcon.icns");
	fputs("</dict></plist>\n", f);
	if (finish(f, dir, NULL))
		return -1;
	f = create(dir, "Contents/PkgInfo", "");
	if (!f)
		return -1;
	fputs("APPL????", f);
	if (finish(f, dir, NULL))
		return -1;
	if (!app->png)
		return 0;
	f = create(dir, "Contents/Resources/AppIcon.icns", "");
	if (!f)
		return -1;
	fputs("icns", f);
	big32(f, app->png_len + 16);
	fputs(app->pixels == 16 ? "icp4" : app->pixels == 32 ? "icp5" :
	      app->pixels == 64 ? "icp6" : app->pixels == 128 ? "ic07" : "ic08", f);
	big32(f, app->png_len + 8);
	fwrite(app->png, 1, app->png_len, f);
	return finish(f, dir, NULL);
}

static int linux_bundle(const struct desktop_app *app, const char *dir)
{
	FILE *f = create(dir, "AppRun", "");
	if (!f)
		return -1;
	fprintf(f, "#!/bin/sh\nset -eu\nexec \"$(dirname \"$0\")/%s\" \"$@\"\n", app->id);
	if (finish(f, dir, "AppRun"))
		return -1;
	f = create(dir, app->id, ".desktop");
	if (!f)
		return -1;
	fprintf(f, "[Desktop Entry]\nType=Application\nName=%s\nExec=%s %%U\nTerminal=false\n"
		   "Categories=Utility;\nX-Gyr-Version=%s\n", app->name, app->id, app->version);
	if (app->png)
		fprintf(f, "Icon=%s\n", app->id);
	if (app->nschemes || app->nextensions) {
		fputs("MimeType=", f);
		if (app->nextensions)
			fprintf(f, "application/x-%s;", app->id);
		for (uint32_t i = 0; i < app->nschemes; i++)
			fprintf(f, "x-scheme-handler/%s;", app->schemes[i]);
		fputc('\n', f);
	}
	if (finish(f, dir, NULL))
		return -1;
	if (app->nextensions) {
		f = create(dir, app->id, ".xml");
		if (!f)
			return -1;
		fprintf(f, "<?xml version=\"1.0\"?>\n<mime-info xmlns=\"http://www.freedesktop.org/standards/shared-mime-info\">\n"
			   "<mime-type type=\"application/x-%s\"><comment>", app->id);
		xml(f, app->name);
		fputs("</comment>\n", f);
		for (uint32_t i = 0; i < app->nextensions; i++)
			fprintf(f, "<glob pattern=\"*.%s\"/>\n", app->extensions[i]);
		fputs("</mime-type></mime-info>\n", f);
		if (finish(f, dir, NULL))
			return -1;
	}
	if (app->png) {
		f = create(dir, app->id, ".png");
		if (!f)
			return -1;
		fwrite(app->png, 1, app->png_len, f);
		if (finish(f, dir, NULL))
			return -1;
	}
	/* Registration is always an explicit action. Refuse to replace an
	 * existing command or launcher when installing into the user's home. */
	f = create(dir, "install.sh", "");
	if (!f)
		return -1;
	fprintf(f, "#!/bin/sh\nset -eu\ncd \"$(dirname \"$0\")\"\nid='%s'\n"
		   "data=${XDG_DATA_HOME:-\"$HOME/.local/share\"}\nbin=$HOME/.local/bin\n"
		   "mkdir -p \"$data/applications\" \"$bin\"\n"
		   "mkdir \"$data/$id\"\ncp \"$id\" \"$data/$id/\"\n"
		   "if [ -d assets ]; then cp -R assets \"$data/$id/\"; fi\n"
		   "ln -s \"$data/$id/$id\" \"$bin/$id\"\n", app->id);
	fputs("set -C\n"
	      "# Quote the path for desktop-entry escaping and Exec argument splitting.\n"
	      "exe=$(printf '%s' \"$data/$id/$id\" | sed -e 's/\\\\/\\\\\\\\\\\\\\\\/g' -e 's/[\"$`]/\\\\\\\\&/g' -e 's/%/%%/g')\n"
	      "while IFS= read -r line; do\n"
	      "    case $line in\n"
	      "    Exec=*) printf 'Exec=\"%s\" %%U\\n' \"$exe\" ;;\n"
	      "    *) printf '%s\\n' \"$line\" ;;\n"
	      "    esac\n"
	      "done < \"$id.desktop\" > \"$data/applications/$id.desktop\"\n", f);
	if (app->png)
		fprintf(f, "icons=$data/icons/hicolor/%ux%u/apps\nmkdir -p \"$icons\"\n"
			   "cat \"$id.png\" > \"$icons/$id.png\"\n", app->pixels, app->pixels);
	if (app->nextensions)
		fputs("mkdir -p \"$data/mime/packages\"\ncat \"$id.xml\" > \"$data/mime/packages/$id.xml\"\n"
		      "if command -v update-mime-database >/dev/null; then update-mime-database \"$data/mime\"; fi\n", f);
	fputs("if command -v update-desktop-database >/dev/null; then update-desktop-database \"$data/applications\"; fi\n", f);
	return finish(f, dir, "install.sh");
}

static int windows_bundle(const struct desktop_app *app, const char *dir)
{
	if (!app->nextensions && !app->nschemes)
		return 0;
	FILE *f = create(dir, "register.ps1", "");
	if (!f)
		return -1;
	/* Offer Open With without silently changing file defaults. A URL
	 * scheme is registered only if it has no existing handler. */
	fprintf(f, "$ErrorActionPreference = 'Stop'\n"
		   "$id = '%s'\n"
		   "$exe = Join-Path $PSScriptRoot ($id + '.exe')\n"
		   "$command = '\"' + $exe + '\" \"%%1\"'\n"
		   "$classes = [Microsoft.Win32.Registry]::CurrentUser.CreateSubKey('Software\\Classes')\n"
		   "function Add-Handler($name) {\n"
		   "    $classes.CreateSubKey($name + '\\shell\\open\\command').SetValue('', $command)\n"
		   "    $classes.CreateSubKey($name + '\\DefaultIcon').SetValue('', '\"' + $exe + '\",0')\n"
		   "}\n", app->id);
	if (app->nextensions) {
		fputs("Add-Handler $id\n", f);
		for (uint32_t i = 0; i < app->nextensions; i++)
			fprintf(f, "$classes.CreateSubKey('.%s\\OpenWithProgids').SetValue($id, '')\n",
				app->extensions[i]);
	}
	for (uint32_t i = 0; i < app->nschemes; i++)
		fprintf(f, "if (!$([Microsoft.Win32.Registry]::ClassesRoot.OpenSubKey('%s'))) {\n"
			   "    $classes.CreateSubKey('%s').SetValue('URL Protocol', '')\n"
			   "    Add-Handler '%s'\n}\n", app->schemes[i], app->schemes[i], app->schemes[i]);
	return finish(f, dir, NULL);
}

int desktop_bundle(const struct desktop_app *app, const struct host_manifest *host, const char *project,
		   const char *dir)
{
	int mac = app->name[0] && host->image == HOST_IMAGE_MACHO64;
	char src[BUNDLE_PATH_MAX], dst[BUNDLE_PATH_MAX];
	if (snprintf(src, sizeof src, "%s/assets", project) >= BUNDLE_PATH_MAX ||
	    snprintf(dst, sizeof dst, "%s%s/assets", dir, mac ? "/Contents/Resources" : "") >= BUNDLE_PATH_MAX) {
		error_plain("bundle: BUNDLE_PATH_MAX = %d exceeded", BUNDLE_PATH_MAX);
		return -1;
	}
	if (mkdir(dir, 0755)) {
		error_plain("bundle: cannot create new directory '%s': %s", dir, strerror(errno));
		return -1;
	}
	if (mac) {
		const char *dirs[] = {"Contents", "Contents/MacOS", "Contents/Resources"};
		for (size_t i = 0; i < sizeof dirs / sizeof *dirs; i++) {
			char path[BUNDLE_PATH_MAX];
			if (snprintf(path, sizeof path, "%s/%s", dir, dirs[i]) >= BUNDLE_PATH_MAX ||
			    mkdir(path, 0755)) {
				error_plain("bundle: cannot create '%s': %s", path, strerror(errno));
				return -1;
			}
		}
	}
	char *output = realpath(dir, NULL);
	if (!output) {
		error_plain("bundle: cannot resolve '%s': %s", dir, strerror(errno));
		return -1;
	}
	int rc = bundle_copy(src, dst, output, 0);
	free(output);
	if (rc || !app->name[0])
		return rc;
	if (mac)
		return mac_bundle(app, dir);
	if (host->image == HOST_IMAGE_PE64)
		return windows_bundle(app, dir);
	return linux_bundle(app, dir);
}

/* Gyr signs the Mach-O on every host. On a Mac, seal the whole bundle
 * as well, including its Info.plist and resources. */
int desktop_sign(const char *dir)
{
#ifdef __APPLE__
	char *real = realpath(dir, NULL);
	if (!real) {
		error_plain("bundle: cannot resolve '%s'", dir);
		return -1;
	}
	pid_t child = fork();
	if (child == 0) {
		execl("/usr/bin/codesign", "codesign", "--force", "--sign", "-", real, (char *)NULL);
		_exit(127);
	}
	free(real);
	int status;
	pid_t got;
	do {
		got = child < 0 ? -1 : waitpid(child, &status, 0);
	} while (child > 0 && got < 0 && errno == EINTR);
	if (got < 0 || !WIFEXITED(status) || WEXITSTATUS(status)) {
		error_plain("bundle: codesign failed for '%s'", dir);
		return -1;
	}
#else
	(void)dir;
#endif
	return 0;
}
