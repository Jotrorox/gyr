#ifndef GYR_MANIFEST_H
#define GYR_MANIFEST_H

#include "resolve.h"

#include <stdint.h>
#include <stdio.h>

/* Device manifests. The specification is docs/manifest.md.
 *
 * A device manifest is a Gyr module, hal.devices.NAME in the standard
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
 * the queries below; nothing downstream reads the Gyr source again. */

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
	uint32_t addr;         /* data-space address (AVR), bus address (Cortex-M) */
	uint8_t size;          /* bytes */
	uint8_t inout;         /* in and out reach it */
	uint8_t bit;           /* sbi, cbi, sbis and sbic reach it */
	/* Its atomic aliases (docs/manifest.md §16): a store of m to set does
	 * R |= m, to clr R &= ~m, to xor R ^= m, in one access; 0: none. */
	uint32_t set, clr, xor;
};

struct mf_pin {
	const char *name;      /* the constant that names it: PB0 */
	struct decl *decl;
	uint8_t port;          /* the port letter: 'B' */
	uint8_t bit;
};

/* A pin claimed by a call of a #[claim] function (docs/manifest.md §8). */
struct mf_claim {
	uint8_t port, bit;
	span sp;               /* the pin argument of the call */
	const char *owner;     /* the binding the call initialises, or NULL */
	struct decl *fn;       /* the #[claim] function called */
	const char *engine;    /* the hal.accel module the call is in, or NULL (docs/accel.md §4) */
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
	/* POWER (§26): the regions of MEMORY the mode keeps (bit k: regions[k];
	 * all of them when POWER does not list the mode), and whether waking
	 * from it is a reset */
	uint64_t keeps;
	uint8_t reset_on_wake;
};

/* ENABLES (docs/manifest.md §12): the field that turns on a vector's
 * interrupt. */
struct mf_enable {
	uint32_t vector;       /* its number in VECTORS */
	const char *reg;       /* interned: the device's register */
	const char *field;     /* interned: the field */
	uint32_t addr;         /* the register's address */
	uint32_t mask;         /* the field's bits in the register */
};

/* The registers the runtime and the simulator find by what they do
 * (docs/manifest.md §14): SYSTEM, TIMER0, PIN_CHANGES, USARTS, USI and FLAGS.
 * A NULL register: the manifest does not say (the feature is absent). */
struct mf_system {
	const struct mf_reg *reset_flags;   /* porf, extrf, borf, wdrf */
	const struct mf_reg *watchdog;      /* wdp, wde, wdce, wdie, wdif (wdp3) */
	const struct mf_reg *sleep;         /* se, sm */
	const struct mf_reg *pull_ups;      /* pud */
	const struct mf_reg *int_sense;     /* isc0 */
};

struct mf_timer8 {
	const struct mf_reg *control_a, *control_b, *count, *compare_a, *compare_b, *prescaler;
	int overflow, match_a, match_b;   /* vector numbers, -1 when not named */
};

struct mf_timer16 {
	const struct mf_reg *control_a, *control_b, *count, *compare_a, *compare_b;
	int overflow, match_a, match_b;   /* vector numbers */
	const struct mf_reg *top;   /* a Timer8Fast's (§14): OCR1C; NULL for a Timer16 */
	uint8_t small;              /* a Timer8Fast: the ATtiny85's 8-bit Timer1 */
};

struct mf_pcint {
	uint32_t vector;       /* a pin interrupt of INTERRUPTS */
	const struct mf_reg *mask;
};

struct mf_usart {
	const struct mf_reg *control_a, *control_b, *control_c, *baud, *data;
	uint32_t tx;           /* index into manifest.pins */
};

/* The USI (docs/manifest.md §14): its registers and its two-wire pins. */
struct mf_usi {
	const struct mf_reg *data, *buffer, *status, *control;
	uint32_t sda, scl;     /* indices into manifest.pins */
};

/* A Cortex-M part (docs/manifest.md §16): CORTEX, MEMORY and BLOCKS. */
#define MF_MAX_STACKS 4
#define MF_MAX_PARAMS 4
struct mf_cortex {
	uint8_t present;       /* the manifest declares CORTEX */
	uint8_t prio_bits, irqs;
	uint32_t vectors;      /* VTOR when the program starts */
	uint32_t stacks[MF_MAX_STACKS];   /* each core's initial MSP */
	uint32_t nstacks;
	uint64_t systick_ref_hz;
	uint32_t cpuid;
	const char *launch;    /* interned: "sio-fifo", or "" */
};

/* EXECUTORS (docs/manifest.md §21): the software interrupts the priority
 * executors run in (docs/exec.md §15), executor 1 (high) first, then 2
 * (mid): a vector the program pends, and the NVIC priority the startup
 * gives it, below the device interrupts' 0. */
#define MF_MAX_EXECUTORS 2
#define MF_MAX_CORE_VECTORS 8   /* CORE_VECTORS (§23) */
struct mf_executor {
	const char *level;     /* interned: "high", "mid" */
	uint32_t vector;       /* its number in VECTORS: PendSV (13) or 15 + n */
	uint8_t priority;      /* the priority byte (its top prio_bits bits) */
};

/* ACCEL (docs/accel.md §2): an engine of an accelerated trait. */
#define MF_MAX_ACCEL 8
struct mf_accel {
	const char *name;      /* interned: the trait's, "sha256" */
	const char *engine;    /* interned: its module's last name, "rp2350_sha256" */
};

/* BOOT2 (docs/manifest.md §16.6): the second-stage loader [target] boot2
 * picks (the first by default), placed at `at` (DEVICE.flash.start)
 * before the vector table; the boot ROM copies it to `load` and runs it. */
struct mf_boot2 {
	uint8_t present;
	uint8_t crc;           /* its last four bytes: the CRC-32/MPEG-2 of the others */
	const char *name;      /* interned: "w25q080" */
	const uint8_t *bytes;  /* in the program's arena */
	uint32_t size, code;   /* bytes, and the instructions' bytes at the start */
	uint32_t at, load;
};

/* UF2 (docs/flash.md §9): the part is flashed by copying a UF2 file to the
 * USB drive its boot ROM shows. */
struct mf_uf2 {
	uint8_t present;
	uint32_t family;       /* the UF2 family ID */
	const char *board;     /* INFO_UF2.TXT's Board-ID (interned) */
	const char *volume;    /* the drive's volume name (interned) */
};

/* SWD (docs/manifest.md §16.7, docs/flash.md §10): the part as a CMSIS-DAP
 * probe reads it over SWD, and how its boot ROM's flash functions are found
 * and called. */
#define MF_MAX_ROMCALLS 4
struct mf_swd {
	uint8_t present;
	uint32_t dpidr, targetid, targetsel, ap;
	uint32_t rom_at, table, flags;
	uint8_t magic[8];
	uint32_t nmagic;
	struct { char code[3]; uint32_t arg; } setup[MF_MAX_ROMCALLS];
	uint32_t nsetup;
	char functions[6][3];  /* connect, exit XIP, erase, program, flush, enter XIP */
	uint32_t scratch, sector, block, block_cmd;
	uint32_t rom_cpacr;    /* CPACR as the boot ROM leaves it, and what its functions need */
};

/* IMAGE_DEF (docs/manifest.md §20.2): the metadata block a boot ROM wants
 * within the first `within` bytes of an image (the RP2350's), placed by
 * the backend right after the vector table. */
#define MF_MAX_IMAGEDEF 64
struct mf_imagedef {
	uint8_t present;
	uint32_t words[MF_MAX_IMAGEDEF];
	uint32_t nwords, within;
};

/* PROTECT (docs/manifest.md §28): the part's memory protection unit, which
 * [security] mpu = "guard" programs (docs/security.md). */
enum { MF_PROT_NONE, MF_PROT_PMSAV8, MF_PROT_PMSAV6, MF_PROT_PMP, MF_PROT_PMP_NAPOT /* no TOR */ };
#define MF_MAX_PROTECT 16      /* regions (PMP: entries) */
struct mf_protect {
	uint8_t kind;          /* MF_PROT_*; MF_PROT_NONE without PROTECT */
	uint8_t regions;
	uint32_t granule;      /* bytes: a region's alignment, a guard's size */
	uint32_t rom_start, rom_size;   /* a boot ROM the image calls; size 0: none */
};

/* EFUSE_TABLE (docs/manifest.md §29): the part's eFuse as the host reads
 * it, for gyr fuse (docs/esp.md §14). */
#define MF_MAX_EFUSE_BLOCKS 16
#define MF_MAX_EFUSE_FIELDS 192
#define MF_MAX_EFUSE_PURPOSES 16
#define MF_MAX_ROM_FILE 47       /* MASK_ROM.file's bytes (§30) */
#define MF_EFUSE_WORDS 8       /* words of a block, at most */
enum { MF_EF_BOOL, MF_EF_UINT, MF_EF_PARITY, MF_EF_PURPOSE, MF_EF_BYTES, MF_EF_MAC };
struct mf_efuse_block {
	const char *name;
	uint32_t addr;         /* the read register of its first word */
	uint8_t words;
	int8_t wr, rd;         /* WR_DIS and RD_DIS bits; -1: none */
	uint8_t rs;            /* Reed-Solomon coded: written once */
};
struct mf_efuse_field {
	const char *name, *desc;
	uint8_t block, kind;   /* MF_EF_* */
	uint16_t bit, width;   /* within the block, from its first word's bit 0 */
	int8_t wr, rd;
};
struct mf_efuse {
	uint32_t base, size;   /* the controller's register window */
	struct mf_efuse_block blocks[MF_MAX_EFUSE_BLOCKS];
	uint32_t nblocks;
	struct mf_efuse_field *fields;
	uint32_t nfields;
	const char *purposes[MF_MAX_EFUSE_PURPOSES];   /* "" for an unassigned number */
	uint32_t npurposes;
};

/* MASK_ROM (§30): the mask ROM's ELF file the simulator loads, by name and
 * SHA-256, and the regions of MEMORY it fills (a bit per region index,
 * their mirrors included). */
struct mf_maskrom {
	uint8_t present;
	const char *file;
	uint8_t sha256[32];
	uint32_t regions;
};

struct mf_region {         /* MEMORY */
	const char *name;
	uint32_t start, size;
	uint8_t write, exec;   /* RAM; instructions may be fetched from it */
	uint8_t cost, wait;
	uint16_t miss, line;
	uint8_t shared;        /* SHARED names it: every core reaches it (docs/cores.md §3) */
	uint8_t mirror;        /* MIRRORS (§24.2): 1 + the region whose bytes these are; 0: its own */
	uint8_t kept;          /* a mode of POWER keeps it across a sleep that resets (§26) */
};

struct mf_block {          /* BLOCKS */
	const char *model, *name;
	uint32_t base, size;
	uint8_t cost, wait;
	uint32_t nparams;
	struct { const char *key; uint32_t value; } params[MF_MAX_PARAMS];
};

/* CAPS (docs/manifest.md §17) and the tier computed from it. */
#define MF_MAX_KINDS 8
struct mf_caps {
	uint8_t present;
	uint8_t softfloat, softfloat64, fpu32, fpu64, exact_timing, datastacks, dma, radio, usb;
	uint8_t cores;
	const char *programs;  /* interned: "pio", or "" */
	uint8_t tier;          /* the presets it meets (deps_tier, docs/deps.md §7) */
	/* RADIO (§17): what the radio speaks, by name (interned) */
	const char *radios[MF_MAX_KINDS];
	uint32_t nradios;
};

/* ---- RISC-V parts and named cores (docs/manifest.md §24, §25) ----------------
 * Phase 3 tasks 48 and 56; read by the RISC-V block of manifest.c. */

/* An ISA string read apart: "rv32imc", "rv32imac_zba_zbb_zbs_zbkb", "rv32ec". */
struct mf_isa {
	const char *text;      /* interned, as the manifest wrote it */
	uint8_t e, m, a, c, zb;
	uint8_t registers;     /* 32, or 16 with e */
	uint8_t masked;        /* atomics = "masked": Atomic<T> masks interrupts */
};

/* RISCV: the core the image starts on. */
struct mf_riscv {
	uint8_t present;
	struct mf_isa isa;
	const char *irqc;      /* interned: "c3", "xh3irq", "none" */
	uint8_t lines;         /* CPU interrupt lines (0: the sources are the lines) */
	uint32_t vector_align; /* what mtvec's base is aligned to */
	uint32_t boot, stack;  /* where the core enters the image; its initial sp */
	const char *timing;    /* interned: "c3", "hazard3" */
	/* IRQ_MATRIX (§24.3): the interrupt matrix's registers by what they do;
	 * matrix 0 when the part has none */
	uint8_t matrix;
	uint32_t mx_map, mx_enable, mx_kind, mx_clear, mx_priority, mx_threshold;
};

/* CORES: a core of a part whose cores differ. */
#define MF_MAX_CORES 4
#define MF_MAX_CORE_PERIPHS 8
struct mf_core {
	const char *name;      /* interned: "hp", "lp" */
	struct mf_isa isa;
	uint64_t clock_hz;
	uint32_t ram, code;    /* indices into regions */
	uint64_t reaches;      /* bit k: it can address regions[k] */
	uint32_t vectors;      /* 0: where its program puts the table */
	int loaded_by;         /* the core that loads and starts it; -1: it starts at reset */
	const char *via;       /* interned: "PMU"; "" for a reset core */
	uint8_t tier;          /* the preset its program is compiled under */
	uint8_t exec_full;     /* its default executor */
	const char *peripherals[MF_MAX_CORE_PERIPHS];   /* the blocks only it may claim */
	uint32_t nperipherals;
	/* LOADED_CORES (§25.1, Phase 3 task 59): a loaded core's start address,
	 * its one interrupt line (mcause) and the register whose bit k says
	 * source k asks for it; present 0 for a core no row names */
	struct {
		uint8_t present, line, nsources;
		uint32_t entry, status;
		int16_t source[32];      /* bit k's vector number; -1: none */
	} load;
};
/* IRQ_ENABLES and RESET (docs/manifest.md §24.4): a RISC-V
 * part's HAL enables written as an NVIC's words, and its reset register;
 * 0 when the part states none. */
struct mf_rvhal {
	uint32_t irq_set, irq_clear;
	uint32_t reset_reg, reset_value;
};

/* LAUNCH (docs/manifest.md §24.10, Phase 3 task 49): a RISC-V part's start
 * method and its cores' initial sp; method NULL when the part states none. */
struct mf_launch {
	const char *method;    /* interned: "sio-fifo" */
	uint32_t stacks[MF_MAX_STACKS];
	uint32_t nstacks;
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
	uint32_t io_base, io_bit_end, io_end;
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
	struct mf_enable *flags;    /* FLAGS: the field a vector's pending interrupt sets */
	uint32_t nflags;
	struct mf_system sys;       /* SYSTEM */
	struct mf_timer8 timer0;    /* TIMER0; control_b NULL when absent */
	struct mf_timer16 timer1;   /* TIMER1; control_b NULL when absent */
	struct mf_pcint *pcints;    /* PIN_CHANGES */
	uint32_t npcints;
	struct mf_usart *usarts;    /* USARTS */
	uint32_t nusarts;
	struct mf_usi usi;          /* USI; control NULL when absent */
	uint8_t vector_words;       /* words per vector table entry: 1 (rjmp) or 2 (jmp) */
	struct mf_cortex cortex;    /* CORTEX; present 0 on an AVR part */
	struct mf_executor executors[MF_MAX_EXECUTORS];   /* EXECUTORS (§21) */
	uint32_t nexecutors;
	/* CORE_VECTORS (§23): a line each core takes on its own, core 0's and
	 * core 1's vector numbers (docs/cores.md §2) */
	struct { uint32_t vector, core1; } core_vectors[MF_MAX_CORE_VECTORS];
	uint32_t ncore_vectors;
	uint32_t core_number;       /* CORE_NUMBER (§23): where a core reads its number; 0: none */
	struct mf_boot2 boot2;      /* BOOT2; present 0 when the part has none */
	struct mf_uf2 uf2;          /* UF2; present 0 when it is not flashed by copy */
	struct mf_swd swd;          /* SWD; present 0 when no probe flashes it */
	struct mf_imagedef imagedef; /* IMAGE_DEF; present 0 when the boot ROM wants none */
	struct mf_protect protect;  /* PROTECT; kind MF_PROT_NONE when the part has none */
	struct mf_region *regions;  /* MEMORY */
	uint32_t nregions;
	struct mf_block *blocks;    /* BLOCKS */
	uint32_t nblocks;
	struct mf_caps caps;        /* CAPS */
	struct mf_accel accel[MF_MAX_ACCEL];   /* ACCEL (docs/accel.md §2) */
	uint32_t naccel;
	struct mf_riscv riscv;      /* RISCV (§24); present 0 on every other part */
	struct mf_rvhal rvhal;      /* IRQ_ENABLES, RESET (§24.4) */
	struct mf_core cores[MF_MAX_CORES];   /* CORES (§25): the named cores, the starting one first */
	uint32_t ncores;            /* 0: the part's cores are alike and numbered */
	struct mf_launch rvlaunch;  /* LAUNCH (§24.10) */
	struct { uint32_t start, end, xor, set, clr; } atomic[MF_MAX_PARAMS];  /* ATOMIC */
	uint32_t natomic;
	uint64_t xosc_hz;           /* XOSC: the crystal (0: none) */
	struct { uint32_t refdiv, fbdiv, postdiv1, postdiv2; } pll;  /* PLL_SYS: for DEVICE.clock */
	struct mf_efuse *efuse;     /* EFUSE_TABLE (§29); NULL when the part has none */
	/* WAKE_RESET (§26, docs/power.md §3): a boot is a wake from a
	 * reset-on-wake sleep when (word at reg & mask) == value; reg 0: none */
	struct { uint32_t reg, mask, value; } wake_reset;
	/* a loaded core's view of the part (docs/rv32.md §16): its CORES
	 * section; NULL in the manifest itself */
	const struct mf_core *view_core;
	struct mf_maskrom maskrom;  /* MASK_ROM (§30) */
	struct mf_claim *claims;    /* every pin the program claims, in program order */
	uint32_t nclaims;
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

/* Is the part one whose registers and memories share a 32-bit bus (a
 * Cortex-M or a RISC-V part, docs/manifest.md §16, §24), with a core
 * section read (CORTEX or RISCV)? */
int manifest_bus_part(const struct manifest *m);
/* Is arch (a hal.device.Arch variant) an Arm architecture with Thumb-2,
 * hardware divide and the exclusives: ArmV7em (the Cortex-M4F) or
 * ArmV8mMain (the Cortex-M33)? */
int manifest_arm_mainline(const char *arch);

/* Queries. Names are compared as strings; NULL or -1 when absent. */
const struct mf_reg *manifest_reg(const struct manifest *m, const char *name);
/* The bits of field `name` of register r (0 when it has none); *lsb gets
 * its first bit. */
uint32_t manifest_field(const struct mf_reg *r, const char *name, int *lsb);
/* FLAGS' and ENABLES' entry of vector v, or NULL. */
const struct mf_enable *manifest_flag(const struct manifest *m, uint32_t v);
const struct mf_enable *manifest_enable(const struct manifest *m, uint32_t v);
const struct mf_pin *manifest_pin(const struct manifest *m, const char *name);
int manifest_vector(const struct manifest *m, const char *name);

/* The vector core k's program binds a library's handler of vector name
 * to (docs/cores.md §2, docs/manifest.md §23): CORE_VECTORS' line of core
 * k for core 0's, else name itself (a line each core's NVIC has, which
 * each core enables for itself). */
const char *manifest_core_vector(const struct manifest *m, const char *name, uint32_t k);
/* A core block's name as a core's number (docs/manifest.md §25,
 * docs/cores.md §1): its index in CORES, or -1 when the part names no such
 * core (or numbers its cores). */
int manifest_core_named(const struct manifest *m, const char *name);
const struct mf_irq *manifest_irq(const struct manifest *m, const char *vector);
/* Can the pin interrupt on vector detect sense (one SENSE_* bit)? 1 or
 * 0; -1 if the device has no pin interrupt on that vector. */
int manifest_senses(const struct manifest *m, const char *vector, int sense);

/* The device table as `gyr check --manifest` prints it. */
void manifest_print(FILE *out, const struct manifest *m);

#endif
