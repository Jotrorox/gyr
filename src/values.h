#ifndef GYR_VALUES_H
#define GYR_VALUES_H

#include "resolve.h"

/* The run-time value rules (values.c): in every function that runs in the
 * program, rather than only in the comptime interpreter, no function,
 * future, range or type is stored, returned or chosen at run time, and no
 * operation is written that exists at compile time only. Runs after the
 * comptime pass, on a program without errors. Returns the number of errors
 * it reported. */
int values_check(struct program *p);

#endif
