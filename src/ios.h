#ifndef GYR_IOS_H
#define GYR_IOS_H

#include <stddef.h>
#include <stdint.h>

struct opts;
struct program;

/* Stage a native Mach-O object and the UIKit bridge, then build the app,
 * install it on the simulator or package it in an IPA. */
int ios_build(const struct opts *o, struct program *p, const uint8_t *object, size_t size);

#endif
