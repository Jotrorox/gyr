#ifndef MOTE_MANIFEST_H
#define MOTE_MANIFEST_H

#include "resolve.h"

#include <stdint.h>
#include <stdio.h>

/* Device manifests. The specification is docs/manifest.md.
 *
 * A device manifest is a Mote module, hal.devices.NAME in the standard
 * library, that states a part's facts as constants typed by hal.device
 * (DEVICE, VECTORS, INTERRUPTS, one Pin constant per pin) and declares its
 * registers with `reg`. The type checker turns each reg declaration into a
 * field table (types.h, struct reg_info) and checks every register access
 * against it; the comptime interpreter evaluates the constants and the
 * register addresses; this pass, which runs after it, reads those values
 * into a struct manifest, checks that they agree with each other, and
 * checks the program against them: every #[isr] names a vector of the
 * device and every pin given to a #[claim] parameter is claimed once.
 *
 * Passes after this one read the device's facts from p->manifest through
 * the queries below; nothing downstream reads the Mote source again. */

enum {  /* what a pin interrupt can detect */
	SENSE_LOW = 1,
	SENSE_CHANGE = 2,
	SENSE_FALLING = 4,
	SENSE_RISING = 8,
};

struct mf_mem {
	uint32_t start, size, page;  /* page: 0 when the memory has none */
};

struct mf_reg {
	const char *name;      /* interned */
	struct decl *decl;     /* decl->reg: the fields and their access */
	uint16_t addr;         /* data-space address */
	uint8_t size;          /* bytes */
	uint8_t inout;         /* in and out reach it */
	uint8_t bit;           /* sbi, cbi, sbis and sbic reach it */
};

struct mf_pin {
	const char *name;      /* the constant that names it: PB0 */
	struct decl *decl;
	uint8_t port;          /* the port letter: 'B' */
	uint8_t bit;
};

struct mf_irq {
	const char *vector;    /* interned; one of the device's vectors */
	uint8_t sense;         /* SENSE_* */
	uint16_t *pins;        /* indices into manifest.pins, in mask-bit order */
	uint32_t npins;
};

struct mf_sleep {
	const char *mode;      /* interned; a variant of the manifest's enum Mode */
	uint64_t wake;         /* bit v: vector v wakes the part from it */
};

/* ENABLES (docs/manifest.md §12): the field that turns on a vector's
 * interrupt. */
struct mf_enable {
	uint32_t vector;       /* its number in VECTORS */
	const char *reg;       /* interned: the device's register */
	const char *field;     /* interned: the field */
	uint16_t addr;         /* the register's data address */
	uint16_t mask;         /* the field's bits in the register */
};

struct manifest {
	struct module *mod;    /* hal.devices.NAME */
	const char *name;      /* "attiny85" */
	const char *arch;      /* the hal.device.Arch variant: "Avr25" */
	uint64_t clock_hz;     /* the system clock with factory fuses */
	uint64_t osc_hz;       /* the internal oscillator */
	uint8_t signature[3];
	struct mf_mem flash, sram, eeprom;
	/* Data addresses: I/O address 0 is io_base; sbi/cbi reach
	 * [io_base, io_bit_end), in/out reach [io_base, io_end). */
	uint16_t io_base, io_bit_end, io_end;
	uint16_t reserved;     /* bytes at the top of SRAM kept for the runtime */
	const char **vectors;  /* interned, by vector number */
	uint32_t nvectors;
	struct mf_irq *irqs;
	uint32_t nirqs;
	struct mf_sleep *sleeps;   /* SLEEP: the sleep modes and their wake sources */
	uint32_t nsleeps;
	struct mf_pin *pins;   /* declaration order */
	uint32_t npins;
	struct mf_reg *regs;   /* by address */
	uint32_t nregs;
	struct mf_enable *enables;  /* ENABLES, in its order */
	uint32_t nenables;
	uint8_t enables_complete;   /* every vector but the reset has an enable */
};

struct manifest_opts {
	const char *target;    /* --target NAME: hal.devices.NAME must be the device */
	int dump;              /* print the device table */
	FILE *out;             /* where the dump goes; NULL: stdout */
};

/* Builds p->manifest from the device module, if the program loads one,
 * checks it, and checks #[isr] vectors and #[claim] pins over the whole
 * program. Runs after comptime_run() reported nothing. Returns the number
 * of errors reported. */
int manifest_check(struct program *p, const struct manifest_opts *o);

/* Queries. Names are compared as strings; NULL or -1 when absent. */
const struct mf_reg *manifest_reg(const struct manifest *m, const char *name);
const struct mf_pin *manifest_pin(const struct manifest *m, const char *name);
int manifest_vector(const struct manifest *m, const char *name);
const struct mf_irq *manifest_irq(const struct manifest *m, const char *vector);
/* Can the pin interrupt on vector detect sense (one SENSE_* bit)? 1 or
 * 0; -1 if the device has no pin interrupt on that vector. */
int manifest_senses(const struct manifest *m, const char *vector, int sense);

/* The device table as `mote check --manifest` prints it. */
void manifest_print(FILE *out, const struct manifest *m);

#endif
