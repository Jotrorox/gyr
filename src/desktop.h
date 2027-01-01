#ifndef GYR_DESKTOP_H
#define GYR_DESKTOP_H

#include "arena.h"
#include "diag.h"

#define APP_NAME_MAX 128
#define APP_ID_MAX 128
#define APP_ICON_PATH_MAX 512
#define APP_ICON_BYTES_MAX (1024u * 1024u)
#define MOBILE_ICON_BYTES_MAX (8u * 1024u * 1024u)
#define IOS_USAGE_MAX 512
#define APP_ASSOC_MAX 16
#define APP_TOKEN_MAX 32
#define BUNDLE_PATH_MAX 4096

/* One [app] table. An empty table is diagnosed rather than silently
 * producing a console executable. Icon bytes live in the program arena. */
struct desktop_app {
	span table;
	char name[APP_NAME_MAX + 1], id[APP_ID_MAX + 1], version[24], icon[APP_ICON_PATH_MAX + 1];
	uint16_t parts[3];
	uint32_t nextensions, nschemes;
	char extensions[APP_ASSOC_MAX][APP_TOKEN_MAX + 1], schemes[APP_ASSOC_MAX][APP_TOKEN_MAX + 1];
	const uint8_t *png;
	uint32_t png_len, pixels;
};

/* [ios] applies to both the device and Simulator, including --lib.
 * Orientations keep the author's order (the first is the preferred one). */
enum ios_orientation {
	IOS_PORTRAIT, IOS_PORTRAIT_UPSIDE_DOWN, IOS_LANDSCAPE_LEFT, IOS_LANDSCAPE_RIGHT, IOS_ORIENTATION_COUNT,
};
struct ios_config {
	span table;
	uint32_t minimum;  /* packed Mach-O version, 0 for the platform default */
	uint32_t count;
	enum ios_orientation orientations[IOS_ORIENTATION_COUNT];
	char microphone_usage[IOS_USAGE_MAX + 1];
	char motion_usage[IOS_USAGE_MAX + 1];
};

#define ANDROID_MIN_SDK 28u
#define ANDROID_PERMISSIONS_MAX 32
#define ANDROID_ABIS_MAX 2
struct android_config {
	span table;
	uint32_t min_sdk, target_sdk, version_code;
	uint32_t nabis;
	char abis[ANDROID_ABIS_MAX][16];
	char icon_background[8], splash_background[8], splash_icon[APP_ICON_PATH_MAX + 1];
	const uint8_t *splash_png;
	uint32_t splash_len;
	char release_keystore[APP_ICON_PATH_MAX + 1], release_key_alias[128];
	uint32_t npermissions;
	char permissions[ANDROID_PERMISSIONS_MAX][96];
	uint8_t permissions_seen;
	uint8_t internet;  /* 0 absent, 1 false, 2 true */
};

struct host_manifest;
struct pe_extra_sect;

int desktop_validate(struct desktop_app *app, int android);
int mobile_assets(const char *project, const char *dir);
uint32_t ios_minimum(const char *text);
int ios_usage_valid(const char *text);
enum icon_target { ICON_DESKTOP, ICON_IOS, ICON_ANDROID, ICON_ANDROID_SPLASH };
int app_icon(struct desktop_app *app, const uint8_t *png, size_t n, enum icon_target target);
void desktop_win_resources(arena *a, const struct desktop_app *app, uint32_t rva, struct pe_extra_sect *out);
int desktop_bundle_paths(const struct desktop_app *app, const struct host_manifest *host, const char *output,
			 char *bundle, char *path, size_t cap);
int desktop_bundle(const struct desktop_app *app, const struct host_manifest *host, const char *project,
		   const char *dir);
int desktop_sign(const char *dir);
/* Stage a flat iOS bundle's metadata and assets for Xcode. */
int ios_resources(const struct desktop_app *app, const struct ios_config *ios, const char *project,
		  const char *dir);

#endif
