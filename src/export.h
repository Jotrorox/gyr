#ifndef GYR_EXPORT_H
#define GYR_EXPORT_H

/* gyr build --lib (docs/export.md): the archive (or object) of a
 * library image, the C header beside it, and the summary. */

#include <stdio.h>

struct thumb_image;
struct a64_image;

#define EXPORT_MAX_STRUCTS 128   /* c structs one header declares (docs/export.md §9) */

/* Writes img, built with program.lib, to out (libNAME.a, or NAME.o), and
 * NAME.h beside it; the summary to report. 0, or -1 after reporting. */
int export_write(struct thumb_image *img, const char *out, FILE *report);

/* The same for an AArch64 host's library (docs/export.md §10): img is the
 * backend's relocatable object or shared library. An iOS target also
 * accepts libNAME.a, a BSD archive for Apple's linker. */
int export_write_host(const struct a64_image *img, const char *out, FILE *report);

#endif
