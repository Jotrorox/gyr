#ifndef MOTE_DWARF64_READ_H
#define MOTE_DWARF64_READ_H

/* mote debug --dump of a host image (docs/debug.md §14.7): an ELF64 file's
 * or a dSYM's DWARF 5 decoded by a reader that shares nothing with
 * src/dwarf64.c: its units' entries with their attributes, the line rows,
 * and the checks. */

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

/* Prints the DWARF of the ELF64 or Mach-O file b[0 .. n) to out, paths
 * relative to cwd. Returns the number of failed checks (0: all passed), or
 * -1 when b is neither or has no DWARF (after printing why). */
int dwarf64_dump(FILE *out, const uint8_t *b, size_t n, const char *cwd);

#endif
