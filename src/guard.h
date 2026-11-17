#ifndef MOTE_GUARD_H
#define MOTE_GUARD_H

/* Memory-protection guards from the layout: [security] mpu = "guard". The
 * specification is docs/security.md.
 *
 * A backend states its image's layout in the architecture-neutral struct
 * guard_layout; guard_build makes the region table of it (rows in priority
 * order: the guards, the code in SRAM, flash, the boot ROM, RAM, the
 * peripherals), which `mote size --mpu` prints and whose row numbers a
 * guard trap reports; an encoder turns the table into a protection unit's
 * registers. This file has ARMv8-M's (PMSAv8, the Cortex-M33); the PMP's
 * for the RV32 parts is another encoder over the same table. */

#include "resolve.h"

#include <stdint.h>
#include <stdio.h>

#define GUARD_MAX_CORES 4
#define GUARD_MAX_DATA 16       /* data stacks with a guard (DS_MAX_STACKS) */
#define GUARD_MAX_ROWS (GUARD_MAX_CORES + GUARD_MAX_DATA + 5)
#define GUARD_MAX_REGIONS 16    /* a unit's regions (MF_MAX_PROTECT) */

/* The granule of the guards of p: the manifest's PROTECT.granule when
 * mote.toml asks for guards and the part's unit can make them; 0: no
 * guards (the build is the one without [security]). */
uint32_t guard_granule(const struct program *p);

/* What a backend knows (docs/security.md §3). Addresses are bus addresses;
 * a size of 0 leaves the area out. */
struct guard_layout {
	const char *part;                      /* the part's name, for messages */
	uint32_t granule;
	uint32_t flash_start, flash_size;
	uint32_t rom_start, rom_size;
	uint32_t ram_start, ram_size;
	uint32_t io_start, io_end;             /* the peripherals, [start, end) */
	uint32_t ramtext_start, ramtext_size;  /* the code in SRAM */
	uint32_t statics_end;                  /* the end of the statics and that code */
	/* the bytes of the guard under each stack, a power of two of at least
	 * the granule, the guard aligned to it (0: the granule). A unit with a
	 * stack limit register needs no more; without one (the PMP) the guard
	 * must be deeper than the frames that could step over it (§10) */
	uint32_t stack_guard;
	/* each core that runs a program: its stack's top (the initial stack
	 * pointer and the reserved bytes above it) */
	uint32_t ncores;
	struct { uint8_t core; uint32_t top; } cores[GUARD_MAX_CORES];
	/* each data stack: where its guard starts (the stack's end) */
	uint32_t ndata;
	struct { uint8_t stack; uint32_t at; } data[GUARD_MAX_DATA];
};

enum guard_kind { GUARD_STACK, GUARD_DATA, GUARD_RAMTEXT, GUARD_FLASH, GUARD_ROM, GUARD_RAM, GUARD_PERIPH };

struct guard_row {
	char name[40];
	uint8_t kind;             /* enum guard_kind */
	uint8_t index;            /* GUARD_STACK: the core; GUARD_DATA: the data stack */
	uint8_t r, w, x;          /* what the row allows; a guard allows nothing */
	uint32_t start, end;      /* [start, end) */
};

struct guard_table {
	const char *part;
	uint32_t granule;
	struct guard_row rows[GUARD_MAX_ROWS];
	uint32_t n;
	/* per core with a program: the lowest address its stack may reach,
	 * the end of its guard (0: the core runs none) */
	uint32_t limit[GUARD_MAX_CORES];
	uint32_t single;          /* one core runs a program: its stack is "the main stack" */
};

/* The table of l. Returns the number of errors (reported through diag). */
int guard_build(const struct guard_layout *l, struct guard_table *t);

/* The row that holds addr, as a guard trap reports it: the first in the
 * table's order, or t->n when no row does. */
uint32_t guard_row_of(const struct guard_table *t, uint32_t addr);

/* ARMv8-M's MPU (PMSAv8): the table as non-overlapping regions, a guard a
 * hole between two of them. row[k] is the table row region k is (part of). */
struct guard_pmsav8 {
	uint32_t n;
	uint32_t rbar[GUARD_MAX_REGIONS], rlar[GUARD_MAX_REGIONS];
	uint8_t row[GUARD_MAX_REGIONS], last[GUARD_MAX_REGIONS];   /* the first and last row it holds */
	uint32_t mair0;
};

/* Encodes t for a unit of `regions` regions. Returns the number of errors:
 * a table that needs more is an error naming the limit and the regions. */
int guard_encode_pmsav8(const struct guard_table *t, uint32_t regions, struct guard_pmsav8 *e);

/* mote size --mpu: the table, and with e the unit's registers. */
void guard_print(const struct guard_table *t, const struct guard_pmsav8 *e, uint32_t regions, FILE *out);

/* RISC-V's PMP (docs/security.md §10): entries in priority order, the
 * lowest-numbered entry that matches an address decides, each NAPOT (NA4
 * for 4 bytes) or the pair of an OFF entry and a TOR one, all locked so
 * they bind machine-mode code. row[k] is the table row entry k is (part
 * of); lo[k]..hi[k] what it matches (a TOR pair's OFF entry: nothing). */
#define GUARD_PMP_L 0x80
#define GUARD_PMP_TOR 0x08
#define GUARD_PMP_NA4 0x10
#define GUARD_PMP_NAPOT 0x18
struct guard_pmp {
	uint32_t n;
	uint32_t addr[GUARD_MAX_REGIONS];   /* pmpaddr: the address bits 33..2 */
	uint8_t cfg[GUARD_MAX_REGIONS];     /* pmpcfg's byte: L, A, X, W, R */
	uint8_t row[GUARD_MAX_REGIONS];
	uint32_t lo[GUARD_MAX_REGIONS];
	uint64_t hi[GUARD_MAX_REGIONS];
};

/* Encodes t for a PMP of `entries` entries; tor: the unit has TOR (else
 * NAPOT and NA4 only, as Hazard3's). Returns the number of errors: a table
 * that needs more entries is an error naming the limit and the entries. */
int guard_encode_pmp(const struct guard_table *t, uint32_t entries, int tor, struct guard_pmp *e);

/* pmpcfg register k's word: the bytes of entries 4k..4k+3. */
uint32_t guard_pmpcfg(const struct guard_pmp *e, uint32_t k);

/* mote size --mpu on a PMP part: the table and the entries. */
void guard_print_pmp(const struct guard_table *t, const struct guard_pmp *e, uint32_t entries, FILE *out);

/* The kinds of a guard trap (bits 8-11 of its trap word, docs/security.md §6). */
enum { GUARD_TRAP_DATA = 1, GUARD_TRAP_EXEC = 2, GUARD_TRAP_STACK = 3, GUARD_TRAP_OTHER = 4 };

/* Is the trap word w, with the word beside it (the reserved word below
 * it, ~ the fault's address), a guard trap (docs/security.md §6): code 4,
 * a kind in bits 8-11 and in bits 0-7 the row of that address? Then 1
 * and its text ("stack overflow in 'guard: main stack' (row 0) at
 * 0x2000003f") for mote sim's and mote test's reports; else 0. */
int guard_trap_of(const struct guard_table *t, uint16_t w, uint32_t beside, char *buf, size_t n);

#endif
