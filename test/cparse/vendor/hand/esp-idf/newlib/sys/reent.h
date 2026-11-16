/* Hand-written for test/cparse/vendor (not part of ESP-IDF's sources).
 *
 * newlib's <sys/reent.h>, which comes with the toolchain: ESP-IDF's
 * platform_include/sys/reent.h goes on to it with #include_next. Only the
 * names are needed here; the members of struct _reent are newlib's
 * business, so the struct stays incomplete. */
#pragma once
struct _reent;
struct _glue;
