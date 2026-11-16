/* Hand-written for test/cparse/vendor (not part of ESP-IDF's sources).
 *
 * <reent.h> is newlib's, which comes with the toolchain and not with
 * ESP-IDF. FreeRTOS.h includes it for the type of a task's C library
 * state, of which the headers read here only use the name. */
#pragma once
#include <sys/reent.h>
