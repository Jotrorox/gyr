#ifndef GYR_ANDROID_H
#define GYR_ANDROID_H

#include <stddef.h>
#include <stdint.h>

struct a64_image;
struct sha256;
struct opts;
struct program;

#define ANDROID_ACTIVITY "org.gyr.GyrActivity"

int cmd_android(const struct opts *o);
void android_relay_log(const struct a64_image *image, const char *line);
int android_deploy(const struct opts *o, struct program *p, const char *root, unsigned minimum,
		   const char *apk, const struct a64_image *image);
int android_hash_file(struct sha256 *hash, const char *path);
int android_devices(const char *root);
int android_variant(const struct opts *o, const char *host, const char *path);
int android_build(const struct opts *o, struct program *p, const struct a64_image *image);

#endif
