/* Replace only the UIKit side of the callback boundary. */
#include "bridge.h"
#include "input.h"

#include <assert.h>
#include <string.h>

static GyrDisplay screen = { .width = 1170, .height = 2532, .scale = 3, .top = 141, .bottom = 102, .active = true };
static GyrDisplayFn display;
static GyrTouchFn touch;
static GyrKeyFn key;
static GyrTextFn text;

uintptr_t gyr_ios_open(GyrDisplayFn d, GyrTouchFn t, GyrKeyFn k, GyrTextFn input, GyrLaunchFn launch)
{
	assert(!display);
	display = d;
	touch = t;
	key = k;
	text = input;
	display(&screen);
	launch((const uint8_t *)"demo://open", 11, true);
	return 42;
}

void gyr_ios_title(const uint8_t *bytes, size_t count)
{
	assert(count == 4 && !memcmp(bytes, "Test", count));
}

void gyr_ios_close(void)
{
	assert(display);
	display = NULL;
}

void send_events(uint32_t step)
{
	assert(display);
	switch (step) {
	case 0:
		touch(99, 0, 2, 120.5f, 60, 1 << 17);
		touch(77, 0, 1, 200, 200, 0);
		touch(99, 1, 2, 130, 70, 0);
		touch(99, 1, 2, 150, 100, 0);
		break;
	case 1:
		touch(99, 4, 2, 150, 100, 0);
		touch(77, 1, 1, 300, 240, 0);
		touch(77, 3, 1, 300, 240, 0);
		key(4, 1 << 20, true);
		key(4, 1 << 20, true);
		text((const uint8_t *)"a\xc3\xa9", 3);
		break;
	case 2:
		touch(88, 0, 1, 10, 20, 0);
		screen.active = false;
		display(&screen);
		touch(88, 4, 1, 10, 20, 0);
		key(4, 0, false);
		text((const uint8_t *)"late", 4);
		break;
	case 3:
		screen.active = true;
		screen.top = 0;
		screen.reduce = true;
		display(&screen);
		display(&screen);
		break;
	case 4:
		touch(99, 0, 1, 43, 45, 0);
		touch(99, 3, 1, 50, 60, 0);
		break;
	}
}

int main(void)
{
	check_input();
	assert(!display);
	return 0;
}
