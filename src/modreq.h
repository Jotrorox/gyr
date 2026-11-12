#ifndef MOTE_MODREQ_H
#define MOTE_MODREQ_H

struct program;

/* A standard-library module's REQUIRES against the part's CAPS, read
 * from the trees before names are resolved (docs/dma.md §7, modreq.c):
 * the errors reported, each at the `use` of the module. */
int modules_require(struct program *p);

#endif
