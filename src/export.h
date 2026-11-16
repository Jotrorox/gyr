#ifndef MOTE_EXPORT_H
#define MOTE_EXPORT_H

/* mote build --lib (docs/export.md): the archive (or object) of a
 * library image, the C header beside it, and the summary. */

#include <stdio.h>

struct thumb_image;

#define EXPORT_MAX_STRUCTS 128   /* c structs one header declares (docs/export.md §9) */

/* Writes img, built with program.lib, to out (libNAME.a, or NAME.o), and
 * NAME.h beside it; the summary to report. 0, or -1 after reporting. */
int export_write(struct thumb_image *img, const char *out, FILE *report);

#endif
