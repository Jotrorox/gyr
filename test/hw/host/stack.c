/* A C program over libstack (test/hw/host/stack.mt, docs/export.md §11.3):
 * the first call reserves the library's data stack, the second grows it
 * past a megabyte, the third finds it reserved. */
#include <inttypes.h>
#include <stdio.h>

#include "stack.h"

int main(void)
{
	printf("%" PRIu64 "\n", mote_sum_squares(1000));
	printf("%" PRIu64 "\n", mote_sum_squares(200000));
	printf("%" PRIu64 "\n", mote_sum_squares(3));
	return 0;
}
