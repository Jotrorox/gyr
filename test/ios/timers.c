/* Drive the actual UIKit frame entry with a deterministic system clock.
 * The application can be suspended for more than half the timer counter's
 * period, and for more than a full turn over the life of a single timer. */
#include <assert.h>
#include <stdint.h>
#include <time.h>

extern void gyr_frame(void);
static time_t seconds = 2000;
static uint32_t step;

int clock_gettime(clockid_t id, struct timespec *ts)
{
	(void)id;
	ts->tv_sec = seconds;
	ts->tv_nsec = 0;
	return 0;
}

void mark(uint32_t n)
{
	assert(n == step + 1);
	step = n;
}

int main(void)
{
	gyr_frame();
	assert(step == 1);
	seconds += 2400;   /* the one-second timer elapsed while inactive */
	gyr_frame();
	assert(step == 2);
	seconds += 2400;   /* the 3000-second timer still has 600 s to go */
	gyr_frame();
	assert(step == 2);
	seconds += 601;
	gyr_frame();
	assert(step == 3);
	gyr_frame();
	assert(step == 4);
	gyr_frame();       /* main returned, never poll the spawned child */
	assert(step == 4);
	return 0;
}
