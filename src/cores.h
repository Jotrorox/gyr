#ifndef MOTE_CORES_H
#define MOTE_CORES_H

#include "resolve.h"

#include <stdio.h>

/* Core blocks as separate programs, the front end's part; the
 * specification is docs/cores.md.
 *
 * cores_check runs after the manifest pass and before calls_check: it
 * finds the core blocks of the root module (p->cores), checks each
 * against the part (CAPS.cores, CORTEX.stacks, the start method), and
 * checks every shared static: a sync type made for two cores, flat type
 * arguments (no reference at any depth), a region every core reaches
 * (SHARED). calls_check then attributes every static to the programs
 * that reach it (docs/calls.md §7, p->cstatics); cores_after checks what
 * that attribution says about the SIO FIFOs (one user per direction) and
 * prints the --cores dump. Each returns the number of errors. */
int cores_check(struct program *p);
int cores_after(struct program *p, int dump, FILE *out);

/* The form of shared static d's Spsc (docs/cores.md §4): 1 when it runs
 * on the SIO FIFO (elements of at most 4 bytes, N at most 8), 0 for a
 * ring, -1 when d is no Spsc. */
int cores_spsc_fifo(const struct decl *d);

/* The executor of core k's program (docs/cores.md §2): whether it runs
 * one, and in *full and *levels what program.exec_full and exec_levels
 * read while its stages run. Core 0 runs one with async fn main; core k
 * with its block's item form, async fn main inside, on the executor
 * [std] exec picks for the image, with the priority levels of the tasks
 * its program spawns (program.core_levels, set by calls_check). */
int cores_exec(const struct program *p, uint32_t k, int *full, int *levels);

/* The core whose block holds fn x (the parser's copy "core.N.NAME" of an
 * item-form block's #[isr] fn, docs/cores.md §1), or 0. */
uint32_t cores_item_core(const struct node *x);

/* A part that names its cores (the manifest's CORES, docs/manifest.md §25,
 * docs/cores.md §1): the driver gives the names, core 0's first, before
 * anything is resolved (names[k] NULL: the cores are numbered), and a core
 * block's name is then a core's number: cores_number("lp") is 1. A number
 * is itself on a part that numbers its cores; -1 for a name that is no
 * core's. */
void cores_set_names(const char *const names[4]);
int cores_number(const char *name, size_t len);

/* The kind of shared static d (docs/cores.md §4, §4a): 1 a Spsc, 2 a
 * Channel, 3 a Watch of std's sync; 0 anything else. */
int cores_shared_kind(const struct decl *d);

/* The first thing in t that is not flat (docs/cores.md §4: a reference, a
 * slice or a growing array, a function value, a future, a task handle, an
 * affine value, a cell or a sync primitive), its path appended to path;
 * NULL when t is flat. std.thread's queues hold flat values too
 * (docs/threads.md §6). */
const char *cores_not_flat(struct type *t, char *path, size_t cap);

#endif
