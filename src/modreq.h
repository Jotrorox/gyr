#ifndef MOTE_MODREQ_H
#define MOTE_MODREQ_H

struct program;

/* A standard-library module's REQUIRES against the part's CAPS, read
 * from the trees before names are resolved (docs/dma.md §7, modreq.c):
 * the errors reported, each at the `use` of the module. */
int modules_require(struct program *p);

/* [memory] net of mote.toml into net.mem's constants, before names are
 * resolved (docs/net.md §3): each constant the table gives gets its
 * value as its initialiser, so every pass reads the same number. */
void modules_configure(struct program *p);

#endif
