/* Hand-written for test/cparse/vendor (not part of ESP-IDF's sources).
 *
 * newlib's <machine/endian.h>, which comes with the toolchain. ESP-IDF's
 * platform_include/endian.h builds the BSD byte-order functions on what
 * it defines: the byte order and the three swaps. */
#pragma once
#include <sys/cdefs.h>
#include <stdint.h>

#define _LITTLE_ENDIAN 1234
#define _BIG_ENDIAN 4321
#define _PDP_ENDIAN 3412
#define _BYTE_ORDER _LITTLE_ENDIAN
#define LITTLE_ENDIAN _LITTLE_ENDIAN
#define BIG_ENDIAN _BIG_ENDIAN
#define PDP_ENDIAN _PDP_ENDIAN
#define BYTE_ORDER _BYTE_ORDER

#define __bswap16(x) __builtin_bswap16(x)
#define __bswap32(x) __builtin_bswap32(x)
#define __bswap64(x) __builtin_bswap64(x)
