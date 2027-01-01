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

bool gyr_ios_save(const uint8_t *bytes, size_t count);
int64_t gyr_ios_restore(uint8_t *out, size_t cap);

enum GyrHaptic {
	GYR_HAPTIC_SELECTION,
	GYR_HAPTIC_LIGHT, GYR_HAPTIC_MEDIUM, GYR_HAPTIC_HEAVY, GYR_HAPTIC_SOFT, GYR_HAPTIC_RIGID,
	GYR_HAPTIC_IMPACT,
	GYR_HAPTIC_SUCCESS, GYR_HAPTIC_WARNING, GYR_HAPTIC_ERROR,
};
bool gyr_ios_haptics_supported(void);
bool gyr_ios_haptic(uint32_t effect, float intensity, bool prepare);

// std/mobile/device.mobile.gyr. The app owns one foreground scene and one
// motion manager. Data returned to Gyr never borrows an Objective-C object.
#ifdef __OBJC__
@class UIWindowScene;
void gyr_ios_mobile_active(UIWindowScene *scene);
#endif
void gyr_ios_mobile_reset(void);
typedef struct {
	uint64_t timestamp_us;
	float x, y, z;
} GyrMotion;
enum GyrSensorStatus { GYR_UNAVAILABLE, GYR_MISSING_DESCRIPTION, GYR_UNDETERMINED, GYR_DENIED, GYR_AVAILABLE };
size_t gyr_mobile_device_info(uint32_t field, uint8_t *out, size_t cap);
bool gyr_mobile_simulator(void);
float gyr_mobile_battery_level(void);
uint32_t gyr_mobile_battery_state(void);
bool gyr_mobile_low_power_mode(void);
uint32_t gyr_mobile_orientation(bool interface_only);
float gyr_mobile_brightness(void);
bool gyr_mobile_set_brightness(float level);
bool gyr_mobile_restore_brightness(void);
bool gyr_mobile_keep_screen_awake(bool enabled);
uint32_t gyr_mobile_motion_status(bool gyro);
bool gyr_mobile_motion(bool gyro, GyrMotion *out);
void gyr_mobile_stop_motion(void);

#if GYR_AUDIO
void gyr_ios_audio_active(bool active);
bool gyr_ios_audio_prepare(bool input);
void gyr_ios_audio_queue(bool input, uintptr_t handle);
bool gyr_ios_audio_resume(void);
uint32_t gyr_ios_microphone(bool request);
#endif

#endif
