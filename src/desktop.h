#ifndef GYR_DESKTOP_H
#define GYR_DESKTOP_H

#include "arena.h"
#include "diag.h"

#define APP_NAME_MAX 128
#define APP_ID_MAX 128
#define APP_ICON_PATH_MAX 512
#define APP_ICON_BYTES_MAX (1024u * 1024u)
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

struct host_manifest;
struct pe_extra_sect;

int desktop_validate(struct desktop_app *app);
int desktop_icon(struct desktop_app *app, const uint8_t *png, size_t n);
void desktop_win_resources(arena *a, const struct desktop_app *app, uint32_t rva, struct pe_extra_sect *out);
int desktop_bundle_paths(const struct desktop_app *app, const struct host_manifest *host, const char *output,
			 char *bundle, char *path, size_t cap);
int desktop_bundle(const struct desktop_app *app, const struct host_manifest *host, const char *project,
		   const char *dir);
int desktop_sign(const char *dir);

#endif
