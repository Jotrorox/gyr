/* Replace only the Apple side of std.mobile, including the delay until
 * the first motion sample. A stopped service models restricted access. */
#include "bridge.h"
#include "mobile.h"

#include <assert.h>
#include <string.h>

static bool awake, started, stopped;
static float brightness = 0.4f;

size_t gyr_mobile_device_info(uint32_t field, uint8_t *out, size_t cap)
{
	static const char *const fields[] = {"iPhone", "iOS", "17.3"};
	assert(field < 3);
	size_t n = strlen(fields[field]);
	assert(cap >= n);
	memcpy(out, fields[field], n);
	return n;
}

bool gyr_mobile_simulator(void) { return false; }
float gyr_mobile_battery_level(void) { return 0; }
uint32_t gyr_mobile_battery_state(void) { return 2; }
bool gyr_mobile_low_power_mode(void) { return true; }
uint32_t gyr_mobile_orientation(bool interface_only) { return interface_only ? 3 : 6; }
float gyr_mobile_brightness(void) { return brightness; }

bool gyr_mobile_set_brightness(float level)
{
	assert(level >= 0 && level <= 1);
	brightness = level;
	return true;
}

bool gyr_mobile_restore_brightness(void)
{
	brightness = 0.4f;
	return true;
}

bool gyr_mobile_keep_screen_awake(bool enabled)
{
	assert(awake != enabled);
	awake = enabled;
	return true;
}

uint32_t gyr_mobile_motion_status(bool gyro)
{
	if (stopped)
		return gyro ? GYR_DENIED : GYR_MISSING_DESCRIPTION;
	return gyro ? GYR_UNDETERMINED : GYR_AVAILABLE;
}

bool gyr_mobile_motion(bool gyro, GyrMotion *out)
{
	if (stopped)
		return false;
	if (!started) {
		started = true;
		return false;
	}
	*out = gyro ? (GyrMotion){5000000002, 1.5f, -2, 3.25f} : (GyrMotion){5000000001, -0.5f, 0.25f, 1};
	return true;
}

void gyr_mobile_stop_motion(void) { stopped = true; }

int main(void)
{
	check_mobile();
	assert(started && stopped && !awake);
	return 0;
}
