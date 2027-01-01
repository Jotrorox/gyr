#ifndef GYR_IOS_H
#define GYR_IOS_H

#include <stddef.h>
#include <stdint.h>

struct a64_image;
struct opts;
struct program;

/* Stage a native Mach-O object and the UIKit bridge, then build the app,
 * install it on the simulator or package it in an IPA. */
int ios_build(const struct opts *o, struct program *p, const struct a64_image *image);

#endif
