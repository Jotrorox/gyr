/* test/export/c/host.c: crc.gyr's exports called from C on an AArch64 host
 * (docs/export.md §10.4): the library built by gyr build --lib --host,
 * linked by the system's C compiler into this program, run. With an
 * argument, gyr_div divides by it: 0 is a failed check, which ends the
 * process as an image's trap does (exit 129, "gyr: trap: div_zero at
 * text+0xOFF"). */

#include "crc.h"

#include <stdio.h>
#include <stdlib.h>

int main(int argc, char **argv)
{
	static const uint8_t s[] = "123456789";
	printf("crc32 \"123456789\" %08x\n", (unsigned)gyr_crc32(s, 9));
	printf("crc32 \"\" %08x\n", (unsigned)gyr_crc32(s, 0));
	printf("calls %u, last %08x\n", (unsigned)gyr_crc32_calls(), (unsigned)gyr_crc32_last());
	printf("200 +%% 100 as u8 = %u\n", (unsigned)gyr_add8(200, 100));
	Pair p = gyr_split(0x12345678u);
	printf("split 0x12345678: lo %x, hi %x\n", (unsigned)p.lo, (unsigned)p.hi);
	printf("100 / 7 = %u\n", (unsigned)gyr_div(100, 7));
	fflush(stdout);
	if (argc > 1)
		printf("1 / %s = %u\n", argv[1], (unsigned)gyr_div(1, (uint32_t)atoi(argv[1])));
	return 0;
}
