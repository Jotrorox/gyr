#ifndef GYR_SIM_CM_H
#define GYR_SIM_CM_H

/* The Cortex-M instruction-level simulator and the Thumb decoder it will
 * share with the Thumb backend and gyr timing. The specification is
 * docs/sim_cm.md.
 *
 * Three parts:
 *   - the decoder (cm_*, sim_cm_dec.c): halfwords -> kind, size, operands
 *     and the Cortex-M0+ cycle counts, the one table of Thumb cycles in
 *     the tree, and the text arm-none-eabi-objdump prints (§3, §10);
 *   - the machine (struct cm_machine): the memory map with per-region
 *     access costs, the cores, the NVIC's size, the pins and the
 *     peripherals, from a .machine record (§2) — later from a manifest;
 *   - the simulator (cms_*, sim_cm.c and sim_cm_io.c): the cores over one
 *     bus, exceptions, the NVIC, SysTick, the peripheral interface, and
 *     the script, report, trace, VCD and disassembly through sim_common.
 *
 * Everything the simulator allocates comes from the arena given to
 * cms_new(); files are read through the source map. */

#include "arena.h"
#include "diag.h"
#include "sim_common.h"

#include <stdint.h>
#include <stdio.h>

/* ---- the decoder (§3) --------------------------------------------------------- */

/* The architectures in the order of what they add (an instruction's arch is
 * the least that has it): ARMv6-M (the Cortex-M0+), ARMv7E-M (Thumb-2,
 * the DSP extension and FPv4-SP: the Cortex-M4F), ARMv8-M Main (the stack
 * limits, load-acquire and store-release, FPv5's VSEL, VMAXNM, VRINT and
 * directed VCVT, PMSAv8: the Cortex-M33). */
enum cm_arch { CM_V6M = 0, CM_V7EM = 1, CM_V8M_MAIN = 2 };
/* A core that is not an Arm core at all: an RV32 core (sim_rv32.h,
 * docs/sim_rv32.md), named per core in cm_machine.rv[]. */

enum cm_op {
	CM_UNDEF,                 /* no instruction of an architecture the decoder knows */
	CM_LSL_I, CM_LSR_I, CM_ASR_I, CM_ADD_R, CM_SUB_R, CM_ADD_I3, CM_SUB_I3,
	CM_MOV_I, CM_CMP_I, CM_ADD_I8, CM_SUB_I8,
	CM_AND, CM_EOR, CM_LSL_R, CM_LSR_R, CM_ASR_R, CM_ADC, CM_SBC, CM_ROR,
	CM_TST, CM_RSB, CM_CMP_R, CM_CMN, CM_ORR, CM_MUL, CM_BIC, CM_MVN,
	CM_ADD_HI, CM_CMP_HI, CM_MOV_HI, CM_BX, CM_BLX,
	CM_LDR_LIT,
	CM_STR_R, CM_STRH_R, CM_STRB_R, CM_LDRSB_R, CM_LDR_R, CM_LDRH_R, CM_LDRB_R, CM_LDRSH_R,
	CM_STR_I, CM_LDR_I, CM_STRB_I, CM_LDRB_I, CM_STRH_I, CM_LDRH_I, CM_STR_SP, CM_LDR_SP,
	CM_ADR, CM_ADD_RSP, CM_ADD_SP, CM_SUB_SP,
	CM_SXTH, CM_SXTB, CM_UXTH, CM_UXTB, CM_PUSH, CM_POP, CM_CPS,
	CM_REV, CM_REV16, CM_REVSH, CM_BKPT,
	CM_NOP, CM_YIELD, CM_WFE, CM_WFI, CM_SEV, CM_HINT,
	CM_STM, CM_LDM, CM_BCOND, CM_UDF, CM_SVC, CM_B,
	CM_BL, CM_MSR, CM_MRS, CM_DSB, CM_DMB, CM_ISB, CM_UDF_W,
	CM_CBZ, CM_CBNZ, CM_IT,   /* ARMv8-M Main from here on: undefined on ARMv6-M */
	/* Thumb-2 data processing: a modified immediate, or with CMF_REG a
	 * register shifted by sh/shn (docs/sim_cm.md §3.1) */
	CM_AND_W, CM_BIC_W, CM_ORR_W, CM_ORN_W, CM_EOR_W, CM_ADD_W, CM_ADC_W, CM_SBC_W,
	CM_SUB_W, CM_RSB_W, CM_TST_W, CM_TEQ_W, CM_CMP_W, CM_CMN_W, CM_MOV_W, CM_MVN_W,
	CM_SHIFT_W,               /* LSL/LSR/ASR/ROR Rd, Rn, Rm (sh) */
	CM_MOVW, CM_MOVT, CM_ADDW, CM_SUBW, CM_ADR_W,
	/* loads and stores: imm12, imm8 with P/U/W, or with CMF_REG [Rn, Rm,
	 * lsl #shn]; Rn 15 is the literal form; CMF_T an LDRT/STRT */
	CM_LDR_W, CM_LDRB_W, CM_LDRH_W, CM_LDRSB_W, CM_LDRSH_W, CM_STR_W, CM_STRB_W, CM_STRH_W,
	CM_PLD, CM_PLI,
	CM_LDRD, CM_STRD,         /* rd Rt, ra Rt2 */
	CM_LDM_W, CM_STM_W,       /* CMF_DB: decrement before; CMF_W: write back */
	CM_B_W, CM_BCOND_W, CM_TBB, CM_TBH,
	CM_MUL_W, CM_MLA, CM_MLS, CM_UMULL, CM_SMULL, CM_UMLAL, CM_SMLAL, CM_SDIV, CM_UDIV,
	CM_BFI, CM_BFC, CM_UBFX, CM_SBFX,   /* shn the lsb, width the width */
	CM_CLZ, CM_RBIT, CM_REV_W, CM_REV16_W, CM_REVSH_W,
	CM_SXTB_W, CM_SXTH_W, CM_UXTB_W, CM_UXTH_W,   /* shn: the rotation */
	CM_SSAT, CM_USAT,         /* width: the saturation bits; sh/shn the shift */
	/* exclusives, acquire and release: width the access's bytes; ra STREX's status */
	CM_LDREX, CM_STREX, CM_CLREX, CM_LDA, CM_STL, CM_LDAEX, CM_STLEX,
	/* the FPv5 single-precision FPU (sim_cm_fp.c): rd, rn, rm are S registers */
	CM_VADD, CM_VSUB, CM_VMUL, CM_VNMUL, CM_VDIV, CM_VSQRT, CM_VABS, CM_VNEG,
	CM_VMLA, CM_VMLS, CM_VNMLA, CM_VNMLS, CM_VFMA, CM_VFMS, CM_VFNMA, CM_VFNMS,
	CM_VCMP,                  /* CMF_E: VCMPE; CMF_Z: with #0.0 */
	CM_VMOV, CM_VMOV_I, CM_VMOV_SR, CM_VMOV_RS, CM_VMOV_SSRR, CM_VMOV_RRSS,
	CM_VMRS, CM_VMSR,
	CM_VLDR, CM_VSTR, CM_VLDM, CM_VSTM,   /* CMF_DBL: D registers (pairs of S) */
	CM_VCVT_TOI, CM_VCVT_TOF, CM_VCVT_FIX,   /* fp: the rounding; CMF_SGN: signed */
	CM_VSEL, CM_VMAXNM, CM_VMINNM, CM_VRINT,
	CM_OP__COUNT
};

#define CMF_S 0x01                /* sets the flags */
#define CMF_REG 0x02              /* a register operand (shifted) rather than an immediate */
#define CMF_P 0x04                /* pre-indexed (the offset applies before the access) */
#define CMF_U 0x08                /* the offset is added */
#define CMF_W 0x10                /* write back */
#define CMF_T 0x20                /* LDRT/STRT: unprivileged (no MPU: a plain access) */
#define CMF_DB 0x40               /* LDM/STM/VLDM/VSTM: decrement before */
#define CMF_ROT 0x80              /* a modified immediate that rotated: C is its bit 31 */
/* the same bits on FP instructions */
#define CMF_E CMF_P               /* VCMPE */
#define CMF_Z CMF_U               /* VCMP with #0.0 */
#define CMF_DBL CMF_REG           /* VLDM/VSTM/VLDR/VSTR/VMOV on D registers */
#define CMF_SGN CMF_S             /* VCVT: a signed integer */
#define CMF_TOFIX CMF_T           /* VCVT (fixed): to fixed point; with CMF_ROT 16-bit */

/* The roundings of VCVT and VRINT (fp): FPSCR.RMode's values, then the others. */
enum { CMFR_N, CMFR_P, CMFR_M, CMFR_Z, CMFR_A, CMFR_FPSCR, CMFR_X };

struct cm_insn {
	uint8_t op;               /* enum cm_op */
	uint8_t size;             /* 2 or 4 bytes */
	uint8_t arch;             /* the first architecture that has it */
	uint8_t unpred;           /* an UNPREDICTABLE form (the simulator refuses it) */
	uint8_t rd, rn, rm;       /* Rd / Rt / Rdn; Rn; Rm (0..15) */
	uint8_t cond;             /* B<c>; IT: firstcond; CPS: 1 disable, 0 enable */
	uint8_t cycles;           /* base cycles: not taken, 2-cycle memory, no waits */
	uint16_t list;            /* PUSH/POP/LDM/STM: registers (bit 14 lr, bit 15 pc) */
	int32_t imm;              /* immediate, byte offset, branch offset from the PC (insn + 4),
				     SYSm; IT: the mask; CPS: the a/i/f bits */
	uint32_t enc;             /* the encoding: hw1, or hw1 << 16 | hw2 */
	/* ARMv8-M Main's 32-bit forms (docs/sim_cm.md §3.1) */
	uint8_t ra;               /* Ra; RdHi; Rt2; STREX's status register */
	uint8_t sh;               /* shift type: 0 LSL, 1 LSR, 2 ASR, 3 ROR, 4 RRX */
	uint8_t shn;              /* shift amount; bit-field lsb; extend rotation; VCVT fraction bits */
	uint8_t width;            /* bit-field width; saturation bits; an exclusive access's bytes */
	uint8_t flags;            /* CMF_* */
	uint8_t fp;               /* VCVT/VRINT: the rounding (CMFR_*); VMOV.F32 #: imm8 */
};

/* Decodes the instruction whose first halfword is hw1 (hw2: the next).
 * Returns its size in bytes (2 or 4), or 0 for an undefined encoding,
 * which leaves i->op = CM_UNDEF and i->size the encoding's length. */
int cm_decode(uint16_t hw1, uint16_t hw2, struct cm_insn *i);
/* 1 if hw1 starts a 32-bit encoding. */
int cm_is32(uint16_t hw1);
/* Cycles of one execution from zero-wait memory with 2-cycle loads and
 * stores: the base, +1 for a taken conditional branch or CBZ/CBNZ
 * (docs/sim_cm.md §3, §3.2). A divide's are the least: cm_cycles_max. */
unsigned cm_cycles(const struct cm_insn *i, int taken);
/* The most cycles of one execution (a divide's data-dependent worst
 * case, docs/sim_cm.md §3.2); cm_cycles(i, 1) for every other. */
unsigned cm_cycles_max(const struct cm_insn *i);
/* SDIV/UDIV's cycles for these operands (docs/sim_cm.md §3.2). */
unsigned cm_div_cycles(uint32_t n, uint32_t d, int sgn);
/* Does the instruction set the flags outside an IT block (the 16-bit
 * forms that do not inside one, ARMv7-M A4.1.2)? */
int cm_sets_flags_outside_it(const struct cm_insn *i);
/* The kind's name ("ldr_i", "bcond", ...). */
const char *cm_op_name(int op);

/* The instruction as arm-none-eabi-objdump -m armv6s-m prints it:
 * mnemonic, operands and the comment after the operands' tab ("@ 0xff",
 * "@ (0x10000058)"; empty when none). tab: a tab follows the mnemonic
 * even with no operands. pc: its address. */
struct cm_text {
	char mnem[20];
	char ops[80];
	char comment[64];
	uint8_t tab;
};
void cm_text(const struct cm_insn *i, uint32_t pc, struct cm_text *t);
/* The text inside an IT block (objdump -m armv8-m.main's): itcond the
 * condition the block gives the instruction, or -1 outside one. */
void cm_text_it(const struct cm_insn *i, uint32_t pc, int itcond, struct cm_text *t);
/* The text as one string: "mnem ops" (the comment left out). */
void cm_text_line(const struct cm_insn *i, uint32_t pc, char *buf, size_t n);
void cm_text_line_it(const struct cm_insn *i, uint32_t pc, int itcond, char *buf, size_t n);
/* An IT block across a disassembly: the state after IT (firstcond, mask),
 * the condition of the next instruction (-1: none), and the advance past
 * an instruction. */
void cm_it_start(uint8_t *itstate, const struct cm_insn *i);
int cm_it_cond(uint8_t itstate);
/* The condition with 0x100 when the instruction is not the block's last: what
 * cm_text_it takes. */
int cm_it_text_cond(uint8_t itstate);
void cm_it_advance(uint8_t *itstate);

/* sim_cm_v8.c and sim_cm_fp.c, called by cm_decode and cm_text: the 32-bit
 * encodings of ARMv8-M Main and of the FPU. */
void cm_decode_t32(uint16_t hw1, uint16_t hw2, struct cm_insn *i);
void cm_decode_fp(uint16_t hw1, uint16_t hw2, struct cm_insn *i);
void cm_text_t32(const struct cm_insn *i, uint32_t pc, int itcond, struct cm_text *t);
void cm_text_fp(const struct cm_insn *i, uint32_t pc, int itcond, struct cm_text *t);
uint8_t cm_base_cycles_t32(const struct cm_insn *i);

/* ---- the machine (§2) ------------------------------------------------------------ */

#define CM_MAX_CORES 2
#define CM_MAX_REGIONS 32
#define CM_ROM_SIZE 0x4000         /* the boot ROM's stand-in (docs/sim_rp2.md §2.3) */
#define CM_MAX_PERIPHS 24
#define CM_MAX_IRQS 64            /* external interrupts: 32 on ARMv6-M (CM_V6M_MAX_IRQS), 64 on ARMv8-M */
#define CM_V6M_MAX_IRQS 32
#define CM_MAX_PINS 64             /* the nRF52840 has 48 */
#define CM_MAX_PARAMS 4

enum { CM_MEM_RAM, CM_MEM_ROM, CM_MEM_PERIPH };

struct cm_region {
	char name[16];
	uint32_t base, size;
	uint8_t kind;             /* CM_MEM_RAM (rw), CM_MEM_ROM (r), CM_MEM_PERIPH */
	uint8_t exec;             /* instructions may be fetched from it */
	uint8_t cost;             /* cycles of a single load or store in it (2; 1: single-cycle I/O) */
	uint8_t wait;             /* wait states added to every access, fetches included */
	uint16_t miss;            /* the cache: extra cycles on the first access of each line (0: none) */
	uint16_t line;            /* its line size in bytes, a power of two */
	uint8_t periph;           /* CM_MEM_PERIPH: the index into periphs[] */
	/* 1 + the region whose bytes this one is again at its own address (0:
	 * its own): the ESP32-C3's SRAM on its two buses, its flash in the
	 * cache's two windows (docs/sim_esp.md §2) */
	uint8_t mirror;
};

struct cm_param {
	char key[16];
	uint32_t value;
};

struct cm_periph_cfg {
	char kind[16];            /* the model (cms_periph_kinds[]) */
	char name[16];
	uint32_t base, size;
	uint8_t nparams;
	struct cm_param params[CM_MAX_PARAMS];
};

struct cm_machine {
	char name[32];
	uint8_t arch;             /* CM_V6M or CM_V8M_MAIN */
	uint8_t fpu;              /* ARMv8-M Main: the FPv5 single-precision FPU is there (docs/sim_cm.md §3.3) */
	uint8_t mpu;              /* ARMv8-M Main: the MPU's regions (docs/sim_cm.md §5.1), 0: no MPU */
	uint8_t ncores;
	/* The cores that are RV32 (docs/sim_rv32.md §2): per core 0 for an Arm
	 * core of arch, or RV_ON with its flags (sim_rv32.h); their interrupt
	 * controller (RV_IRQC_*) and cycle table (RV_TIMING_*). */
	uint8_t rv[CM_MAX_CORES];
	uint8_t rv_irqc, rv_timing;
	/* their PMP (docs/sim_rv32.md §5.1): entries (0: none), the grain G (a
	 * granule of 2^(G+2) bytes), NAPOT and NA4 only (no TOR); and whether
	 * an access fault writes its address to mtval (else mtval reads 0) */
	uint8_t rv_pmp, rv_pmp_grain, rv_pmp_napot, rv_mtval;
	/* A core released at reset at entry_pc with the stack pointer entry_sp
	 * (a test machine's stand-in for a launch protocol, docs/sim_rv32.md §2). */
	uint8_t entry[CM_MAX_CORES];
	uint32_t entry_pc[CM_MAX_CORES], entry_sp[CM_MAX_CORES];
	/* Phase 3 task 59 (docs/sim_esp.md §15): a core's own clock (0: the
	 * machine's core clock); a core (1 + its index, 0: none) whose
	 * interrupts are one line, mcause lp_line, which its sources share:
	 * bit k of its status register is source lp_src[k] - 1 (0: none) */
	uint64_t core_clock[CM_MAX_CORES];
	uint64_t kept;            /* bit k: regions[k] keeps its bytes while a core is powered down */
	uint8_t lp_core, lp_line;
	uint8_t lp_src[32];
	uint8_t prio_bits;        /* implemented priority bits: 2 on the M0+ (four levels), 3..8 on ARMv8-M */
	uint8_t nirqs;            /* external interrupts */
	uint64_t clock_hz;
	uint64_t core_hz;         /* the core clock at reset when it is not clock_hz (0: clock_hz), §7.1 */
	uint32_t boot;            /* the vector table at reset: VTOR's reset value */
	/* The boot ROM's second stage (docs/sim_rp2.md §2.1): stage2_size bytes
	 * at stage2_at that it copies to stage2_load and calls, after checking
	 * their CRC-32 (stage2_crc), when an image holds them; 0: none. */
	uint32_t stage2_at, stage2_size, stage2_load;
	uint8_t stage2_crc;
	/* The boot ROM's image check (docs/sim_rp2.md §2.2): an image must hold
	 * a valid block loop with an IMAGE_DEF within the first imagedef_scan
	 * bytes at imagedef_at, or it does not start (0: no such check). */
	uint32_t imagedef_at, imagedef_scan;
	uint32_t uf2_family;      /* the UF2 family of its images (0: none), for gyr sim PROG.uf2 */
	/* The boot ROM's stand-in (docs/sim_rp2.md §2.3): the region rom - 1
	 * (0: none) at 0 holds the magic at rom_at, the
	 * well-known pointers from rom_table on and the functions the
	 * simulator models; with rom_flags its table's entries carry flags
	 * (the RP2350's) and rom_flags is the one its functions are entered by. */
	uint8_t rom;
	uint32_t rom_at, rom_table, rom_flags;
	/* CPACR as the boot ROM leaves it for the image and what its functions
	 * need (the manifest's SWD.rom_cpacr: the RP2350's CP7, the RCP); these
	 * bits are writable beside the FPU's, and reboot faults without them. */
	uint32_t rom_cpacr;
	uint8_t rom_magic[3];
	/* The part's mask ROM (docs/sim_esp.md §14): the ELF file a run that
	 * calls into it loads, by name and SHA-256, and the regions it fills
	 * (a bit per region index, their mirrors included); "": none. */
	char maskrom_file[48];
	uint8_t maskrom_sha[32];
	uint32_t maskrom_regions;
	uint32_t cpuid;
	uint32_t systick_ref;     /* processor cycles per SysTick reference tick (0: none) */
	uint8_t nregions;
	struct cm_region regions[CM_MAX_REGIONS];
	uint8_t nperiphs;
	struct cm_periph_cfg periphs[CM_MAX_PERIPHS];
	uint8_t npins;
	char pin_names[CM_MAX_PINS][12];
	char irq_names[CM_MAX_IRQS][24];   /* "" for an unnamed one */
};

/* Reads a .machine record (docs/sim_cm.md §2) into m; returns the errors
 * reported at its lines. */
int cm_machine_load(uint32_t file, struct cm_machine *m);
/* The machine as gyr sim --manifest prints it. */
void cm_machine_print(FILE *out, const struct cm_machine *m);

/* ---- the simulator ------------------------------------------------------------------ */

#define CMS_MAX_FAULTS 16         /* faults the report lists */
#define CMS_MAX_PROFILE 4096      /* functions --profile times (§9.9) */
#define CMS_MAX_PROFILE_DEPTH 64  /* nested calls and exceptions it follows per core */

/* Cycles of the exception sequences (docs/sim_cm.md §4), counted from the
 * end of the last instruction before them to the start of the next one. */
#define CM_ENTRY_CYCLES 15        /* stacking and the vector fetch */
#define CM_RETURN_CYCLES 15       /* after the returning instruction: unstacking */
#define CM_TAILCHAIN_CYCLES 11    /* after the returning instruction: the next vector */
/* The same on ARMv8-M Main (the Cortex-M33, docs/sim_cm.md §4.1), and what
 * the FP state costs: its 17 words (S0-S15, FPSCR) stored by a lazy save
 * or an entry with FPCCR.LSPEN clear, or loaded by a return. */
#define CM_V8_ENTRY_CYCLES 12
#define CM_V8_RETURN_CYCLES 10
#define CM_V8_TAILCHAIN_CYCLES 6
#define CM_FP_STATE_CYCLES 17
/* An exception sequence's cycles on architecture arch (0 entry, 1 return, 2 tail-chain). */
unsigned cm_exc_cycles(int arch, int which);

struct cms;

/* The peripheral interface (docs/sim_cm.md §8). A model is a set of hooks
 * over a region of the bus; it reads the time with cms_now, raises
 * interrupt lines and drives pins through the cms_* calls below. */
struct cms_periph;
struct cms_periph_ops {
	const char *kind;
	size_t state;             /* bytes of its state, zeroed, in p->st */
	/* Checks the configuration (params); 0, or -1 after reporting. */
	int (*init)(struct cms_periph *p);
	void (*reset)(struct cms_periph *p);
	/* An access at offset off of size 1, 2 or 4 bytes at cms_now(): 0, or
	 * -1 for a bus error (the core takes a HardFault). */
	int (*read)(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v);
	int (*write)(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v);
	/* The time of its next change of state on its own (UINT64_MAX: none),
	 * and running its clock to time t. */
	uint64_t (*next)(struct cms_periph *p);
	void (*advance)(struct cms_periph *p, uint64_t t);
	/* A pin's logic level changed at time t (from the script or a model). */
	void (*pin_changed)(struct cms_periph *p, int pin, int level, uint64_t t);
	/* Its report line(s), or NULL. */
	void (*report)(struct cms_periph *p, FILE *out);
	/* The name of the register at off for the trace, or NULL. */
	const char *(*reg_name)(struct cms_periph *p, uint32_t off);
	/* Core 0 powered down (up 0, after the domain's reset) or up again
	 * (up 1) by a sleep that resets (docs/sim_esp.md §15), or NULL. */
	void (*power)(struct cms_periph *p, int up);
};

struct cms_periph {
	const struct cms_periph_ops *ops;
	struct cms *s;
	const struct cm_periph_cfg *cfg;
	void *st;
	int index;
};

/* An access by a bus master that is not a core, the DMA (docs/sim_rp2.md
 * §13): 0, or -1 with the reason in why (sim_cm.c). */
int cms_bus_access(struct cms *s, int write, uint32_t addr, unsigned size, uint32_t *v,
		   char *why, size_t n);
/* The models a .machine can name, NULL-terminated. */
extern const struct cms_periph_ops *const cms_periph_kinds[];
/* The RP2 family's blocks (sim_rp2.c, docs/sim_rp2.md), and the stand-in for
 * a block no model exists for. */
extern const struct cms_periph_ops cms_psm_ops;
extern const struct cms_periph_ops cms_resets_ops, cms_xosc_ops, cms_pll_ops, cms_watchdog_ops,
	cms_clocks_ops, cms_timer_ops, cms_pads_ops, cms_sio_ops, cms_pl011_ops, cms_dwi2c_ops, cms_iobank_ops, cms_ticks_ops,
	cms_absent_ops, cms_pio_ops, cms_ssi_ops, cms_qspipads_ops, cms_dma_ops;
extern const struct cms_periph_ops cms_sha256_ops, cms_trng_ops;   /* sim_accel.c */
/* The ESP32-C3's and -C6's blocks (sim_esp.c, docs/sim_esp.md). */
extern const struct cms_periph_ops cms_plicmx_ops;   /* sim_rv32_irq.c: the ESP32-C6's PLIC MX */
extern const struct cms_periph_ops cms_espsys_ops, cms_espgpio_ops, cms_espiomux_ops, cms_espuart_ops,
	cms_espi2c_ops, cms_systimer_ops, cms_usbjtag_ops, cms_espregs_ops, cms_espradio_ops;
/* What runs on while an ESP core sleeps (sim_esp_lp.c, docs/sim_esp.md §15). */
extern const struct cms_periph_ops cms_esprtc_ops, cms_esptimg_ops, cms_c6pmu_ops, cms_lpclkrst_ops, cms_lptimer_ops,
	cms_lpperi_ops, cms_lpio_ops;
/* An LP pin the LP side owns (§15.5): 1 with its GPIO's out and oe, 2 with
 * an LP I2C line's (open drain), 0 when the LP side does not own it; an
 * I2C master's line on its own pin (espi2c's `pins`); the pins
 * driven again after an LP model changed them. */
int cms_esp_lp_pin(struct cms *s, int pin, int *out, int *oe);
int cms_esp_i2c_pin(struct cms *s, int pin, int *line);
void cms_esp_pins(struct cms *s);
/* The ESP32-C3's SHA and AES accelerators (sim_esp_accel.c, docs/sim_esp.md
 * §13); a word of SYSTEM's register file (dflt without an espsys block),
 * PERIP_CLK_EN1 and PERIP_RST_EN1 among them; `trng SEED` for an espregs
 * block's random number register (0, or -1 when the machine has none). */
extern const struct cms_periph_ops cms_espsha_ops, cms_espaes_ops;
enum { ESP_SYS_PERIP_CLK_EN1 = 0x14, ESP_SYS_PERIP_RST_EN1 = 0x1C };
uint32_t cms_esp_system(struct cms *s, uint32_t off, uint32_t dflt);
int cms_esp_rng_seed(struct cms *s, uint64_t seed);
/* The next word of the simulator's random sequence (docs/sim_rp2.md
 * §14.2: the high half of splitmix64's next output), the TRNG's and the
 * ESP32-C3's RNG's. */
uint32_t cms_splitmix_word(uint64_t *state);
/* The USB-Serial-JTAG's bytes out, with the time each was written (the
 * console of a part whose log has no pin, docs/sim_esp.md §8); 0 without
 * the model. */
uint32_t cms_console_bytes(struct cms *s, const uint8_t **bytes, const uint64_t **times);
/* The nRF52 family's blocks (sim_nrf.c, docs/targets.md). nrf_boot_magic:
 * a reset with the UF2 bootloader's GPREGRET 0x57 stops the run in the
 * bootloader (cms_bootloader_stop); 1 when it did. */
extern const struct cms_periph_ops cms_nrfpower_ops, cms_nrfnvmc_ops, cms_nrftimer_ops, cms_nrfuart_ops,
	cms_nrfgpio_ops, cms_nrfgpiote_ops, cms_nrftwim_ops;
void cms_nrf_pins(struct cms *s);
int cms_twim_pull(struct cms *s, int pin);
int nrf_boot_magic(struct cms *s, const char *by);
void cms_bootloader_stop(struct cms *s, const char *by);
/* The simulator's network device (sim_net.c, docs/sim_net.md) and its host:
 * spec is fd:N or tap:NAME (§3, §4); 0, or -1 after reporting. */
extern const struct cms_periph_ops cms_netdev_ops;
int cms_net_attach(struct cms *s, const char *spec);
/* What the RP2 models share across their files (sim_rp2.c, sim_pio.c):
 * every pin's input as the IO bank gives it to the peripherals; whether
 * the block is held in reset (an access is then a simulator error, after
 * which it returns 1); the IO bank driving the pins again after a model
 * changed its outputs; and the PIO blocks told that the inputs'
 * configuration (pads, overrides) changed. */
uint32_t rp2_inputs(struct cms_periph *bank);
int rp2_held(struct cms_periph *p, uint32_t off, int write);
/* Whether RESETS holds the block in reset now (no error). */
int rp2_in_reset(struct cms_periph *p);
/* The watchdog's boot vector of a reset (docs/sim_rp2.md §7.1): 1 when it
 * takes the part into BOOTSEL (the run stopped), else 0. The boot ROM's
 * reboot arming the watchdog and returning: 0, or -1 without one. The
 * stop in BOOTSEL by the vector, by what reset the part. */
int rp2_boot_vector(struct cms *s, const char *by);
/* A SYSRESETREQ that resets the core alone, and the blocks the boot ROM
 * resets (docs/sim_rp2.md §3): 1 when the part's RESETS says so. */
int rp2_warm_reset(struct cms *s);
int rp2_watchdog_reboot(struct cms *s, uint32_t delay_ms, uint32_t p0, uint32_t p1);
void cms_bootsel_vector(struct cms *s, const char *by, uint32_t p0, uint32_t p1);
void rp2_pins_update(struct cms *s);
int rp2_i2c_input(struct cms *s, int role);
int cms_dw_pull(struct cms *s, int pin);
void rp2_pio_inputs(struct cms *s);
/* A PIO block's pad outputs and output enables (DBG_PADOUT, DBG_PADOE). */
void rp2_pio_pads(struct cms_periph *pio, uint32_t *out, uint32_t *oe);
/* A parameter of the configuration, or dflt when absent. */
uint32_t cms_param(const struct cms_periph *p, const char *key, uint32_t dflt);

/* Services for the models. */
uint64_t cms_now(const struct cms *s);
uint64_t cms_clock(const struct cms *s);
/* An interrupt line: a pulse makes the interrupt pending on every core's
 * NVIC; a level keeps it pending while high (docs/sim_cm.md §5). */
void cms_irq_pulse(struct cms *s, int irq);
void cms_irq_level(struct cms *s, int irq, int high);
/* A line to one core's NVIC only (the RP2040's SIO and IO bank interrupts). */
void cms_irq_level_core(struct cms *s, int core, int irq, int high);
/* The core whose instruction is accessing the peripheral (0 or 1). */
int cms_core(const struct cms *s);
/* The nth model of a kind, for models that work together; NULL. */
struct cms_periph *cms_find_periph(struct cms *s, const char *kind, int nth);
/* The core clock (clk_sys) changes to hz; the time base stays the
 * machine's clock, so a core cycle takes clock_hz / hz of it (§7.1). */
void cms_set_core_clock(struct cms *s, uint64_t hz);
uint64_t cms_core_clock(const struct cms *s);
/* A model drives pin (SIMC_LOW / SIMC_HIGH, or SIMC_Z: lets it go). */
void cms_pin_drive(struct cms *s, int pin, int drive);
/* The pin's logic level now (high 1; low and z 0). */
int cms_pin_logic(const struct cms *s, int pin);
/* The pin's value now (SIMC_LOW, SIMC_HIGH or SIMC_Z), and what the models drive it to. */
int cms_pin_level(const struct cms *s, int pin);
int cms_pin_model_drive(const struct cms *s, int pin);
/* Is the core held (not started, docs/sim_cm.md §3)? */
int cms_core_held(const struct cms *s, int core);
/* Is the core an RV32 core (docs/sim_rv32.md §2)? */
int cms_core_rv(const struct cms *s, int core);
/* An RV32 core's mtvec, as the RP2350's boot ROM sets it when it launches
 * core 1 (docs/sim_rp2.md §6). */
void cms_rv_set_mtvec(struct cms *s, int core, uint32_t v);
/* The cores of the machine. */
int cms_ncores(const struct cms *s);
/* While a model is exact (on), its next() events are steps of their own
 * (docs/sim_cm.md §8): it is advanced to each at its time, between the
 * cores' steps and inside a long instruction, so the pins it drives change
 * at their exact times. A model with nothing running turns it off, and
 * then costs the run nothing. */
void cms_exact(struct cms_periph *p, int on);
/* The model that serves the misses of the memory caches (the XIP flash
 * interface, docs/sim_rp2.md §9): fn runs at every cache miss with the
 * address, and may fail the run. */
void cms_set_miss_hook(struct cms *s, struct cms_periph *p, void (*fn)(struct cms_periph *, uint32_t));
/* The model that programs the read-only regions (the nRF52's NVMC,
 * docs/targets.md): fn runs at every store to one, and returns 0 when
 * it took the store, -1 to refuse it (the store faults as without a
 * hook). cms_mem_at: the bytes of a memory region at [addr, addr + n), or
 * NULL when no one region holds them. */
void cms_set_rom_write_hook(struct cms *s, struct cms_periph *p,
			    int (*fn)(struct cms_periph *, uint32_t addr, unsigned size, uint32_t v));
uint8_t *cms_mem_at(struct cms *s, uint32_t addr, uint32_t n);
/* A simulator error from a model: ends the run. */
void cms_fail(struct cms *s, const char *fmt, ...) DIAG_PRINTF(2, 3);
/* A sleep that resets (docs/sim_esp.md §15): the core powers down, its
 * cycles stop, the RAM regions not kept forget their bytes and the blocks
 * whose configuration has no `kept` parameter are reset; by tells the
 * report what put it there. cms_power_up wakes it with a reset of that
 * core alone, from the boot address (core 0) as at power-on. */
void cms_power_down(struct cms *s, int core, const char *by);
void cms_power_up(struct cms *s, int core, const char *by);
/* Is the core powered down? */
int cms_core_off(const struct cms *s, int core);
void cms_core_gate(struct cms *s, int core, const char *by);
void cms_core_ungate(struct cms *s, int core, const char *by);
/* A peripheral model resets the machine (a watchdog's trigger), as an Arm
 * core's SYSRESETREQ does: every core and block as cms_reset leaves them,
 * the memories kept, the reset reported with `why`. */
void cms_sys_reset(struct cms *s, const char *why);

enum cms_stop {
	CMS_RUNNING,
	CMS_STOP_UNTIL,
	CMS_STOP_BREAK,
	CMS_STOP_ERROR,
	CMS_STOP_BOOTSEL,         /* the boot ROM's reboot into BOOTSEL (docs/sim_rp2.md §2.3) */
	CMS_STOP_RADIO,           /* a radio's registers, not modelled (docs/sim_esp.md §16) */
};

/* A simulator for m, powered on, with erased memories (core 0 not yet
 * started: cms_reset after loading the image). NULL after reporting a
 * peripheral configuration it refuses. */
struct cms *cms_new(arena *a, const struct cm_machine *m);
/* Loaders; each returns the errors reported at the file's lines. */
int cms_load_hex(struct cms *s, uint32_t file);
int cms_load_script(struct cms *s, uint32_t file);
int cms_load_regions(struct cms *s, uint32_t file);
/* Copies n bytes to memory at addr (any memory region; for tests).
 * Returns 0, or -1 when a byte is in no memory region. */
int cms_load_bytes(struct cms *s, uint32_t addr, const uint8_t *b, uint32_t n);
/* The part's mask ROM (sim_rom.c, docs/sim_esp.md §14): the n bytes of the
 * ELF file at path checked against the machine's maskrom_sha and placed;
 * 0, or -1 after errors. A SHA-256 as 64 hexadecimal digits: 0, or -1. */
int cms_load_maskrom(struct cms *s, const char *path, const uint8_t *b, size_t n);
int cms_maskrom_sha(const char *hex, uint8_t out[32]);
/* The reset of docs/sim_cm.md §4: core 0 starts from the vector table at
 * the boot address (its initial SP and reset vector); the others are
 * held. When the machine has a second stage and the image holds it, core
 * 0 starts as the boot ROM leaves it instead (docs/sim_rp2.md §2.1): the
 * second stage checked, copied and called with lr 0. Returns 0, or -1
 * after reporting a vector table it cannot read or a second stage the
 * boot ROM would refuse. */
int cms_reset(struct cms *s);
/* Releases a held core at pc with SP sp (what a launch protocol does). */
void cms_core_start(struct cms *s, int core, uint32_t pc, uint32_t sp);

int cms_parse_time(const struct cms *s, const char *text, uint64_t *cycles);
void cms_set_until(struct cms *s, uint64_t cycles);
void cms_set_vcd(struct cms *s);
void cms_set_trace(struct cms *s, FILE *out);

enum cms_stop cms_run(struct cms *s);
/* cms_run, asking after(ctx) after each step whether to pause there: then
 * it returns CMS_RUNNING and may be called again (gyr sim --gdb's
 * breakpoints, docs/debug.md §9). */
enum cms_stop cms_run_hook(struct cms *s, int (*after)(void *ctx), void *ctx);
/* One step of one core: an instruction, an exception entry, a wake-up,
 * or a stretch of sleep up to the next event. */
enum cms_stop cms_step(struct cms *s);

int cms_check(struct cms *s);
void cms_report(struct cms *s, FILE *out);
void cms_write_vcd(struct cms *s, FILE *out);
void cms_disasm(struct cms *s, FILE *out);

/* State, for tests and later tasks. */
enum { CMS_R_SP = 13, CMS_R_LR = 14, CMS_R_PC = 15, CMS_R_XPSR, CMS_R_MSP, CMS_R_PSP,
       CMS_R_PRIMASK, CMS_R_CONTROL, CMS_R_EVENT,
       /* ARMv8-M Main (docs/sim_cm.md §3.1, §3.3): XPSR above carries ITSTATE
	* in EPSR's IT bits and Q */
       CMS_R_BASEPRI, CMS_R_FAULTMASK, CMS_R_MSPLIM, CMS_R_PSPLIM, CMS_R_FPSCR, CMS_R_CPACR,
       CMS_R_FPCCR, CMS_R_FPCAR, CMS_R_CFSR, CMS_R_HFSR, CMS_R_SHCSR, CMS_R_CCR, CMS_R_MONITOR,
       CMS_R_S0, CMS_R__COUNT = CMS_R_S0 + 32,
       /* the MPU (§5.1): MMFAR, MPU_CTRL, MPU_RNR, MPU_MAIR0, each region's RBAR and RLAR */
       CMS_R_MMFAR = CMS_R__COUNT, CMS_R_MPU_CTRL, CMS_R_MPU_RNR, CMS_R_MPU_MAIR0,
       CMS_R_MPU_RBAR0, CMS_R_MPU_RLAR0 = CMS_R_MPU_RBAR0 + 16, CMS_R__END = CMS_R_MPU_RLAR0 + 16 };
uint32_t cms_reg(const struct cms *s, int core, int r);
void cms_set_reg(struct cms *s, int core, int r, uint32_t v);
/* A word stored by core at addr through the bus as a store would (the
 * System Control Space and the peripherals included), by no instruction:
 * 0, or -1 when the store would fault. XPSR above also makes its exception
 * number the one active exception (a test puts the core in a handler). */
int cms_store(struct cms *s, int core, uint32_t addr, uint32_t v);
/* Bytes of memory (0 where nothing is mapped) and their writing (memory
 * regions only), by no instruction. */
uint8_t cms_peek(const struct cms *s, uint32_t addr);
int cms_poke(struct cms *s, uint32_t addr, uint8_t v);
uint64_t cms_cycles(const struct cms *s, int core);      /* executed */
uint64_t cms_asleep(const struct cms *s, int core);
uint64_t cms_time(const struct cms *s);
uint64_t cms_exceptions(const struct cms *s, int core);  /* taken, tail-chains included */
uint64_t cms_tailchains(const struct cms *s, int core);
/* The watermark (docs/sim_cm.md §9.5): the lowest MSP and PSP each core
 * had, 0xFFFFFFFF before any sample. */
/* --profile (§9.9): times every call and exception (names from syms, n of
 * them), and the calls that entered at addr with their least and most
 * cycles as from SRAM; 0 when there were none. */
struct sim_sym;
void cms_set_profile(struct cms *s, const struct sim_sym *syms, uint32_t n);
int cms_profile(const struct cms *s, uint32_t addr, uint64_t *calls, uint64_t *min, uint64_t *max);
/* The same calls with the cycles of the cache misses they took (docs/sim_cm.md
 * §9.9): the most cycles with them, and the most misses' cycles. */
int cms_profile_misses(const struct cms *s, uint32_t addr, uint64_t *real_max, uint64_t *miss_max);
/* The resets the core requested (SYSRESETREQ) so far. */
uint32_t cms_resets(const struct cms *s);
/* The log UART: a decoder of pin at baud (its index, or -1), and the bytes
 * it decoded with the time each started (docs/fmt.md §6). */
int cms_log_uart(struct cms *s, const char *pin, uint32_t baud);
/* For --frames, fall back to the script's sole uart if pin is empty.
 * On success pin and baud describe the decoder actually used. */
int cms_frame_uart(struct cms *s, char *pin, size_t cap, uint32_t *baud);
uint32_t cms_uart_bytes(const struct cms *s, int u, const uint8_t **bytes, const uint64_t **times);
uint32_t cms_lowest_msp(const struct cms *s, int core);
/* The blob OS layer's threads run on stacks in the [c] blob_heap, [lo, hi):
 * an sp there marks the threads' watermark, not the main stack's
 * (docs/sim_cm.md §9.5); the lowest such sp (0xFFFFFFFF: none). */
void cms_thread_stacks(struct cms *s, uint32_t lo, uint32_t hi);
/* The program touched a radio's registers (block NAME, address ADDR), which
 * the simulator does not model: the run stops there (docs/sim_esp.md §16). */
void cms_stop_radio(struct cms *s, const char *name, uint32_t addr);
uint32_t cms_lowest_thread_sp(const struct cms *s, int core);
uint32_t cms_lowest_psp(const struct cms *s, int core);
enum cms_stop cms_stopped(const struct cms *s);
int cms_asleep_now(const struct cms *s, int core);

#endif
