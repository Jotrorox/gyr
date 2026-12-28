#ifndef GYR_IOS_BRIDGE_H
#define GYR_IOS_BRIDGE_H

#include <stddef.h>
#include <stdbool.h>
#include <stdint.h>

// The signatures here and in std/win/app.ios.gyr form the entire input
// boundary. A Gyr byte slice crosses as a pointer followed by its length.
typedef struct {
	uint32_t width, height;
	float scale, top, left, bottom, right;
	bool active, dark, reduce, contrast, fullscreen;
} GyrDisplay;

typedef void (*GyrDisplayFn)(const GyrDisplay *);
typedef void (*GyrTouchFn)(uintptr_t, uint32_t, uint32_t, float, float, uint64_t);
typedef void (*GyrKeyFn)(uint16_t, uint64_t, bool);
typedef void (*GyrTextFn)(const uint8_t *, size_t);
typedef void (*GyrLaunchFn)(const uint8_t *, size_t, bool);

uintptr_t gyr_ios_open(GyrDisplayFn display, GyrTouchFn touch, GyrKeyFn key, GyrTextFn text, GyrLaunchFn launch);
void gyr_ios_close(void);
void gyr_ios_keyboard(bool visible);
void gyr_ios_status_bar(bool light);
void gyr_ios_title(const uint8_t *bytes, size_t count);
bool gyr_ios_open_url(const uint8_t *bytes, size_t count);
void gyr_ios_clipboard_set(const uint8_t *bytes, size_t count);
size_t gyr_ios_clipboard_get(uint8_t *out, size_t cap);

#endif
