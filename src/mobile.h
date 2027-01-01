#ifndef GYR_MOBILE_H
#define GYR_MOBILE_H

#include <stddef.h>
#include <stdint.h>

struct a64_image;
struct opts;
struct program;

/* Share staging and process handling between the two native app drivers. */
int mobile_invoke(const char *platform, const char *const *args, const char *cwd, const char *output);
const char *mobile_input_path(struct program *p, const char *file, const char *token, const char *variant);
int mobile_stage(const char *path, const void *bytes, size_t n);
int mobile_build(const struct opts *o, struct program *p, const struct a64_image *image,
		 const char *ext, int (*build)(const struct opts *, struct program *, const char *, const char *, const struct a64_image *));

#endif
