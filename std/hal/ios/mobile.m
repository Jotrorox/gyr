// Device services run on UIKit's main thread. Pull the latest Core Motion
// sample on demand, so a slow frame never accumulates a queue of callbacks.
#import <UIKit/UIKit.h>
#if GYR_MOTION
#import <CoreMotion/CoreMotion.h>
#endif
#include "bridge.h"

static __weak UIWindowScene *scene;
static bool monitoringBattery, monitoringOrientation, keepAwake;
static CGFloat originalBrightness, appliedBrightness;
static bool changedBrightness;
#if GYR_MOTION
static CMMotionManager *motion;
#endif

static bool active(void)
{
	return [NSThread isMainThread] && scene != nil;
}

size_t gyr_mobile_device_info(uint32_t field, uint8_t *out, size_t cap)
{
	if (![NSThread isMainThread])
		return 0;
	UIDevice *device = UIDevice.currentDevice;
	NSString *value;
	switch (field) {
	case 0: value = device.model; break;
	case 1: value = device.systemName; break;
	case 2: value = device.systemVersion; break;
	default: return 0;
	}
	NSUInteger count = 0;
	[value getBytes:out maxLength:cap usedLength:&count encoding:NSUTF8StringEncoding
		options:0 range:NSMakeRange(0, value.length) remainingRange:NULL];
	return count;
}

bool gyr_mobile_simulator(void)
{
	return TARGET_OS_SIMULATOR;
}

static UIDevice *batteryDevice(void)
{
	if (!active() || TARGET_OS_SIMULATOR)
		return nil;
	UIDevice *device = UIDevice.currentDevice;
	if (!device.batteryMonitoringEnabled) {
		device.batteryMonitoringEnabled = YES;
		monitoringBattery = true;
	}
	return device;
}

float gyr_mobile_battery_level(void)
{
	UIDevice *device = batteryDevice();
	return device ? device.batteryLevel : -1;
}

uint32_t gyr_mobile_battery_state(void)
{
	return (uint32_t)batteryDevice().batteryState;
}

bool gyr_mobile_low_power_mode(void)
{
	return NSProcessInfo.processInfo.lowPowerModeEnabled;
}

uint32_t gyr_mobile_orientation(bool interface_only)
{
	if (!active())
		return 0;
	if (!interface_only) {
		if (!monitoringOrientation) {
			[UIDevice.currentDevice beginGeneratingDeviceOrientationNotifications];
			monitoringOrientation = true;
		}
		return (uint32_t)UIDevice.currentDevice.orientation;
	}

	// UIKit's two landscape interface constants have the opposite
	// numeric values to the device orientations with the same names.
	UIInterfaceOrientation orientation;
#if __IPHONE_OS_VERSION_MIN_REQUIRED >= 160000
	orientation = scene.effectiveGeometry.interfaceOrientation;
#else
#if __IPHONE_OS_VERSION_MAX_ALLOWED >= 160000
	if (@available(iOS 16.0, *))
		orientation = scene.effectiveGeometry.interfaceOrientation;
	else
#endif
		orientation = scene.interfaceOrientation;
#endif
	switch (orientation) {
	case UIInterfaceOrientationLandscapeLeft: return UIDeviceOrientationLandscapeLeft;
	case UIInterfaceOrientationLandscapeRight: return UIDeviceOrientationLandscapeRight;
	default: return (uint32_t)orientation;
	}
}

float gyr_mobile_brightness(void)
{
	return active() && !TARGET_OS_SIMULATOR ? (float)scene.screen.brightness : -1;
}

bool gyr_mobile_set_brightness(float level)
{
	if (!active() || TARGET_OS_SIMULATOR || !(level >= 0 && level <= 1))
		return false;
	UIScreen *screen = scene.screen;
	// If the user adjusted brightness in between calls, keep that choice.
	if (!changedBrightness || screen.brightness != appliedBrightness)
		originalBrightness = screen.brightness;
	screen.brightness = level;
	appliedBrightness = screen.brightness;
	changedBrightness = true;
	return true;
}

bool gyr_mobile_restore_brightness(void)
{
	if (!active() || !changedBrightness)
		return false;
	changedBrightness = false;
	if (scene.screen.brightness != appliedBrightness)
		return false;
	scene.screen.brightness = originalBrightness;
	return true;
}

bool gyr_mobile_keep_screen_awake(bool enabled)
{
	if (!active())
		return false;
	UIApplication.sharedApplication.idleTimerDisabled = enabled;
	keepAwake = enabled;
	return true;
}

uint32_t gyr_mobile_motion_status(bool gyro)
{
	if (!active() || TARGET_OS_SIMULATOR)
		return GYR_UNAVAILABLE;
#if GYR_MOTION
	if (![[NSBundle.mainBundle objectForInfoDictionaryKey:@"NSMotionUsageDescription"] length])
		return GYR_MISSING_DESCRIPTION;
	if (!motion)
		motion = [CMMotionManager new];
	if (!(gyro ? motion.gyroAvailable : motion.accelerometerAvailable))
		return GYR_UNAVAILABLE;
#if __IPHONE_OS_VERSION_MAX_ALLOWED >= 270200
	if (@available(iOS 27.2, *)) {
		switch (CMMotionManager.authorizationStatus) {
		case CMAuthorizationStatusDenied:
		case CMAuthorizationStatusRestricted: return GYR_DENIED;
		case CMAuthorizationStatusNotDetermined: return GYR_UNDETERMINED;
		case CMAuthorizationStatusAuthorized: break;
		}
	}
#endif
	return GYR_AVAILABLE;
#else
	(void)gyro;
	return GYR_MISSING_DESCRIPTION;
#endif
}

bool gyr_mobile_motion(bool gyro, GyrMotion *out)
{
#if GYR_MOTION
	uint32_t status = gyr_mobile_motion_status(gyro);
	if (status != GYR_AVAILABLE && status != GYR_UNDETERMINED)
		return false;
	if (gyro) {
		if (!motion.gyroActive) {
			motion.gyroUpdateInterval = 1.0 / 60;
			[motion startGyroUpdates];
		}
		CMGyroData *data = motion.gyroData;
		if (!data)
			return false;
		CMRotationRate r = data.rotationRate;
		*out = (GyrMotion){(uint64_t)(data.timestamp * 1000000), r.x, r.y, r.z};
	} else {
		if (!motion.accelerometerActive) {
			motion.accelerometerUpdateInterval = 1.0 / 60;
			[motion startAccelerometerUpdates];
		}
		CMAccelerometerData *data = motion.accelerometerData;
		if (!data)
			return false;
		CMAcceleration a = data.acceleration;
		*out = (GyrMotion){(uint64_t)(data.timestamp * 1000000), a.x, a.y, a.z};
	}
	return true;
#else
	(void)gyro;
	(void)out;
	return false;
#endif
}

void gyr_mobile_stop_motion(void)
{
	if (![NSThread isMainThread])
		return;
#if GYR_MOTION
	[motion stopAccelerometerUpdates];
	[motion stopGyroUpdates];
	motion = nil;
#endif
	if (monitoringOrientation) {
		[UIDevice.currentDevice endGeneratingDeviceOrientationNotifications];
		monitoringOrientation = false;
	}
}

static void suspendServices(void)
{
	gyr_mobile_stop_motion();
	if (monitoringBattery) {
		UIDevice.currentDevice.batteryMonitoringEnabled = NO;
		monitoringBattery = false;
	}
	gyr_mobile_restore_brightness();
	if (keepAwake)
		UIApplication.sharedApplication.idleTimerDisabled = NO;
}

void gyr_ios_mobile_active(UIWindowScene *foreground)
{
	if (scene && !foreground)
		suspendServices();
	scene = foreground;
	if (foreground && keepAwake)
		UIApplication.sharedApplication.idleTimerDisabled = YES;
}

void gyr_ios_mobile_reset(void)
{
	if (scene)
		suspendServices();
	keepAwake = false;
}
