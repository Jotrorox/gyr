#ifndef GYR_SIM_CM_IMPL_H
#define GYR_SIM_CM_IMPL_H

/* The Cortex-M simulator's state, shared by sim_cm.c (the cores, the
 * bus, exceptions, the NVIC, SysTick, the run), sim_cm_v8.c and
 * sim_cm_fp.c (ARMv8-M Main's 32-bit instructions and the FPU) and
 * sim_cm_io.c (the machine record, images, the script, the report, the
 * trace, the VCD and the disassembly). Not an interface: sim_cm.h is.
 * docs/sim_cm.md. */

#include "sim_cm.h"
#include "sim_rv32.h"

#include <stdarg.h>

/* CS_OFF: powered down; CS_GATED: its clock stopped by a light sleep, its
 * state kept (docs/sim_esp.md §15) */
enum { CS_RUN, CS_WFI, CS_WFE, CS_HELD, CS_LOCKUP, CS_OFF, CS_GATED };
enum {
	EXC_RESET = 1, EXC_NMI = 2, EXC_HARDFAULT = 3, EXC_MEMMANAGE = 4, EXC_BUSFAULT = 5,
	EXC_USAGEFAULT = 6, EXC_SVC = 11, EXC_PENDSV = 14, EXC_SYSTICK = 15, EXC_IRQ0 = 16,
};
#define CM_NEXC (EXC_IRQ0 + CM_MAX_IRQS)
#define CM_SIG_SLEEP CM_MAX_PINS      /* timeline: the pins, then each core's sleep */

/* APSR flags */
#define F_N 0x80000000u
#define F_Z 0x40000000u
#define F_C 0x20000000u
#define F_V 0x10000000u
#define F_Q 0x08000000u

/* CFSR's bits (ARMv8-M B3.2): UsageFault, BusFault, MemManage. */
#define UF_UNDEFINSTR (1u << 16)
#define UF_INVSTATE (1u << 17)
#define UF_INVPC (1u << 18)
#define UF_NOCP (1u << 19)
#define UF_STKOF (1u << 20)
#define UF_UNALIGNED (1u << 24)
#define UF_DIVBYZERO (1u << 25)
#define BF_IBUSERR (1u << 8)
#define BF_PRECISERR (1u << 9)
#define BF_BFARVALID (1u << 15)
#define MM_IACCVIOL (1u << 0)
#define MM_DACCVIOL (1u << 1)
#define MM_MUNSTKERR (1u << 3)
#define MM_MSTKERR (1u << 4)
#define MM_MMARVALID (1u << 7)

/* The MPU (sim_cm_mpu.c, docs/sim_cm.md §5.1) */
#define CM_MPU_MAX 16
enum { CM_MPU_READ, CM_MPU_WRITE, CM_MPU_EXEC };

/* FPCCR's bits (§3.3) */
#define FPCCR_LSPACT 0x1u
#define FPCCR_USER 0x2u
#define FPCCR_S 0x4u
#define FPCCR_THREAD 0x8u
#define FPCCR_HFRDY 0x10u
#define FPCCR_LSPEN 0x40000000u
#define FPCCR_ASPEN 0x80000000u
#define CONTROL_FPCA 0x4u

/* The System Control Space (ARMv6-M B3.2, B3.3). */
#define SCS_BASE 0xE000E000u
#define PPB_BASE 0xE0000000u
#define PPB_END 0xE0100000u

struct cm_core {
	uint8_t id, state, handler, t_bit, primask, control, event;
	uint8_t rv;               /* an RV32 core: RV_ON and its flags (struct rv_core holds its own state) */
	uint32_t r[16];           /* r13 is msp or psp, r15 is pc */
	uint32_t msp, psp;
	uint32_t apsr;            /* N Z C V in bits 31..28, Q in 27 */
	uint32_t ipsr;            /* the exception number in Handler mode */
	uint32_t pc, ipc;         /* the next instruction, and the current one */
	uint64_t t;               /* its time: where its next step starts */
	uint64_t cycles, asleep;  /* executed, and asleep */
	/* the NVIC and the SCB */
	uint64_t nvic_en, nvic_pend;
	uint8_t ipr[CM_MAX_IRQS];
	uint8_t active[CM_NEXC];
	uint8_t pend_nmi, pend_sv, pend_st;
	uint32_t vtor, scr, shpr2, shpr3;
	/* SysTick: its value at time st_t */
	uint32_t st_csr, st_rvr, st_cvr;
	uint64_t st_t;
	/* the watermark (§9.5) */
	uint32_t msp_top, msp_min, psp_top, psp_min;
	/* the blob threads' stacks (§9.5): an sp in [tstk_lo, tstk_hi) is a
	 * thread's of the blob OS layer, in the [c] blob_heap, and leaves the
	 * main stack's watermark alone; tsp_min the lowest of them */
	uint32_t tstk_lo, tstk_hi, tsp_min;
	/* the report's counts */
	uint64_t taken, tails;
	unsigned depth, max_depth;
	uint8_t faulted;          /* this instruction faulted: stop executing it */
	uint64_t clk_rem;         /* the time base's remainder of its cycles (§7.1) */
	uint64_t clk_num, clk_den;   /* a core with a clock of its own (cm_machine.core_clock); 0: the machine's */
	uint64_t off;             /* time powered down (docs/sim_esp.md §15) */
	/* ARMv8-M Main (§3.1, §4.1, §5) */
	uint8_t itstate;          /* ITSTATE: firstcond and mask for the next instruction */
	uint8_t basepri, faultmask, prigroup;
	uint8_t excl, excl_size;  /* the local exclusive monitor: open (0) or exclusive (1) */
	uint32_t excl_addr;
	uint32_t msplim, psplim;
	uint32_t shpr1, shcsr, cfsr, hfsr, bfar, mmfar, ccr;
	/* the MPU (§5.1): MPU_CTRL, MPU_RNR, each region's RBAR and RLAR, MAIR0/1 */
	uint32_t mpu_ctrl, mpu_rnr, mpu_rbar[CM_MPU_MAX], mpu_rlar[CM_MPU_MAX], mpu_mair[2];
	/* the FPU (§3.3) */
	uint32_t s[32];
	uint32_t fpscr, cpacr, fpccr, fpcar, fpdscr;
	int extra;                /* cycles the instruction adds beyond cm_cycles: a divide, a lazy save */
	int16_t itc;              /* the running instruction's IT condition (-1: none), for the trace */
};

/* An sp in the blob threads' stacks (§9.5). */
static inline int cms_in_threads(const struct cm_core *c, uint32_t v)
{
	return v >= c->tstk_lo && v < c->tstk_hi;
}

/* The watermark of the main stack, or of the threads' when sp is theirs. */
static inline void cms_mark_msp(struct cm_core *c, uint32_t v)
{
	if (cms_in_threads(c, v)) {
		if (v < c->tsp_min)
			c->tsp_min = v;
	} else if (v < c->msp_min) {
		c->msp_min = v;
	}
}

/* What an RV32 core has beyond a struct cm_core's id, state, pc, time,
 * cycle counts, trap counts (taken, depth), reservation (excl) and
 * watermark (msp_top, msp_min hold sp's): docs/sim_rv32.md §4-§6. The
 * forced external interrupts (Xh3irq's meifa; a pulse elsewhere) are the
 * struct cm_core's nvic_pend. */
struct rv_core {
	uint32_t x[32];
	uint32_t mstatus;         /* MIE and MPIE */
	uint32_t mie, mtvec, mscratch, mepc, mcause;
	uint32_t mip_lines;       /* MTIP and MSIP as the models hold them */
	uint64_t mcycle, minstret;
	uint8_t inhibit;          /* mcountinhibit */
	uint8_t cnt_written;      /* the running instruction wrote a counter */
	/* Xh3irq (§6.1) */
	uint64_t meiea;
	uint8_t meipra[CM_MAX_IRQS];
	uint8_t preempt, ppreempt, pppreempt, noirq, mreteirq;
	uint16_t irq;
	int16_t next;             /* meinext as the running instruction read it (-2: not read) */
	/* Hazard3's timing (§3.3): the register the last instruction loaded,
	 * whether it was an exclusive access, and the branch predictor */
	uint8_t load_rd, excl_prev, bp_valid;
	uint32_t bp_pc;
	/* the PMP (§5.1): each entry's configuration byte and address */
	uint8_t pmpcfg[16];
	uint32_t pmpaddr[16];
	/* mtval, and what the running instruction's fault puts there */
	uint32_t mtval, tval;
};

/* The trace's snapshot of a core (sim_cm.c, sim_cm_io.c): r0-r12, sp, lr,
 * APSR, PRIMASK, CONTROL, then S0-S31 and FPSCR. */
#define CMS_SNAP 51

struct cm_fault_rec {
	uint64_t cycle;
	uint32_t pc;
	uint8_t core;
	char exc[40];             /* the exception it took: "HardFault", "UsageFault", ... */
	char why[112];
};

struct cm_reset_rec {
	uint64_t t;
	const char *why;   /* NULL: SYSRESETREQ; else what asked for it (a watchdog's trigger) */
};

struct cms {
	arena *a;
	struct cm_machine m;
	uint8_t *mem[CM_MAX_REGIONS];      /* the bytes of each memory region */
	uint8_t *loaded[CM_MAX_REGIONS];   /* per byte: put there by the image */
	uint8_t *lines[CM_MAX_REGIONS];    /* per cache line: accessed since reset */
	unsigned ins_miss;                 /* the running instruction's misses in cycles (the profile) */
	struct cms_periph periph[CM_MAX_PERIPHS];
	/* cms_find_periph's answers, by the kind's address (the models ask
	 * by literal, every cycle): the machine's peripherals are all there
	 * before the simulator is made, and never move */
	struct { const char *kind; int nth; struct cms_periph *p; } found[64];
	int nfound;
	struct cm_core core[CM_MAX_CORES];
	struct rv_core rvc[CM_MAX_CORES];
	uint64_t now;
	enum cms_stop stop;
	/* CMS_STOP_RADIO: the radio's block and the address touched */
	char radio_name[24];
	uint32_t radio_addr;
	uint32_t stop_pc;
	uint8_t stop_core;
	struct simc_host host;
	struct simc_script sc;
	/* the pins: the script's drive, the models', and the level */
	uint8_t drive[CM_MAX_PINS], pdrive[CM_MAX_PINS], level[CM_MAX_PINS];
	uint64_t warned;          /* contention, per pin */
	uint64_t irq_line[CM_MAX_CORES];  /* external interrupt lines held high, per core */
	/* The core clock against the time base (§7.1): a core cycle is clk_num /
	 * clk_den cycles of time (1 / 1 while clk_sys is the machine's clock). */
	uint64_t clk_num, clk_den;
	uint8_t cur;              /* the core whose step is running (cms_core) */
	uint8_t sleep_sig;
	uint8_t in_insn, pins_dirty;  /* a store drives pins: they change at its end (§7) */
	/* The exact models (§8), a bit per peripheral, and the pins the running
	 * instruction drove (dirty), held back while they run inside it (hold). */
	uint32_t exact, idle;    /* idle: turned off, not advanced either */
	uint64_t dirty, hold;
	FILE *trace;
	struct { uint32_t addr, v; uint8_t size; } tw[8];
	uint32_t ntw;
	struct cm_fault_rec faults[CMS_MAX_FAULTS];
	uint32_t nfaults;
	struct cm_reset_rec resets[CMS_MAX_FAULTS];
	uint32_t nresets;
	/* the sleeps that reset (docs/sim_esp.md §15): when a core powered
	 * down, when it woke (0: not yet) and what woke it */
	struct { uint64_t t0, t1; uint8_t core, light; const char *by, *woke; } deeps[CMS_MAX_FAULTS];
	uint32_t ndeeps;
	uint8_t *snap[CM_MAX_REGIONS];   /* a RAM region's bytes the image put there, as loaded */
	char why[112];            /* the reason of the fault being raised */
	struct cms_prof *prof;    /* --profile (§9.9, sim_cm_prof.c), NULL without */
	/* the cache's misses served by a model (cms_set_miss_hook) */
	struct cms_periph *miss_p;
	void (*miss_fn)(struct cms_periph *, uint32_t);
	/* the model that programs read-only regions (cms_set_rom_write_hook) */
	struct cms_periph *romw_p;
	int (*romw_fn)(struct cms_periph *, uint32_t, unsigned, uint32_t);
	uint8_t booted_rom;       /* the last reset started through the boot ROM's second stage */
	uint32_t stage2_crc;      /* the CRC it checked */
	uint32_t imagedef;        /* the IMAGE_DEF block the boot ROM started the image by (0: none) */
	uint32_t imagedef_pc;     /* an RV32 core's: where it entered the image (docs/sim_rp2.md §2.2) */
	/* the script's I2C bus on two pins (sim_cm_i2c.c, docs/sim_esp.md §6), or NULL */
	struct sim_i2c *bus;
	uint8_t bus_sda, bus_scl;
	/* the boot ROM's stand-in (docs/sim_rp2.md §2.3): the reboot into
	 * BOOTSEL that stopped the run, its time and arguments */
	uint64_t bootsel_t;
	uint32_t bootsel_args[4];
	/* a reboot armed and returning (§2.3): its call's arguments, the
	 * calls; and what took the part into BOOTSEL by the watchdog's boot
	 * vector (NULL: the reboot's own call) */
	uint32_t armed_args[4];
	uint32_t narmed;
	const char *bootsel_by;
	uint8_t bootsel_uf2;      /* the stop is a UF2 bootloader's (nrf_boot_magic) */
	/* the part's mask ROM, loaded (sim_rom.c, docs/sim_esp.md §14), or NULL */
	struct cms_maskrom *maskrom;
};

/* sim_rom.c: is region r the mask ROM's while it is not loaded; an
 * instruction from pc from to pc to, counted (s->maskrom set) */
int cms_maskrom_missing(const struct cms *s, int r);
void cms_maskrom_step(struct cms *s, uint32_t from, uint32_t to);
void cms_maskrom_report(const struct cms *s, FILE *out);

/* sim_cm_mpu.c: is the SCS offset off a register of the MPU; its registers;
 * MPUCheck for a byte (0, or -1 with the reason in s->why) */
int cms_mpu_reg(const struct cms *s, uint32_t off);
int cms_mpu_read(struct cms *s, struct cm_core *c, uint32_t off, uint32_t *v);
int cms_mpu_write(struct cms *s, struct cm_core *c, uint32_t off, uint32_t v);
int cms_mpu_check(struct cms *s, const struct cm_core *c, uint32_t addr, int access, int priv, int negpri);

/* An RV32 core's PMP (sim_rv32_pmp.c, docs/sim_rv32.md §5.1): a CSR of
 * pmpcfg0..3 and pmpaddr0..15 read or written (-1: the machine has no
 * PMP, or csr is none of them), and the check of a machine-mode access of
 * size bytes at addr (RV_PMP_R, _W, _X): 0, or -1 with s->why set. */
enum { RV_PMP_R = 1, RV_PMP_W = 2, RV_PMP_X = 4 };
int rv_pmp_get(struct cms *s, struct cm_core *c, unsigned csr, uint32_t *v);
int rv_pmp_put(struct cms *s, struct cm_core *c, unsigned csr, uint32_t v);
int rv_pmp_check(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, int access);

/* sim_cm.c */
int cms_region_of(const struct cms *s, uint32_t addr);
void cms_pins_update(struct cms *s, uint64_t t);
void cms_trace_event(struct cms *s, int core, uint64_t t, const char *fmt, ...) DIAG_PRINTF(4, 5);
uint32_t cms_sp(const struct cm_core *c);
const char *cms_exc_name(const struct cms *s, int exc, char *buf, size_t n);

/* What one instruction's execution leaves for the end of exec (§3). */
struct cm_xs {
	int cyc;                  /* the accesses' cycles beyond the base: fetch, waits, misses */
	int taken;                /* a conditional branch was taken */
	int do_ret;               /* an exception return follows (ret the EXC_RETURN) */
	uint32_t ret;
	uint32_t next;            /* the next instruction's address */
};
/* The core's helpers for sim_cm_v8.c and sim_cm_fp.c. */
uint32_t cmx_rget(const struct cm_core *c, unsigned n);
void cmx_rset(struct cm_core *c, unsigned n, uint32_t v);
/* The SP an instruction writes, against MSPLIM/PSPLIM (§4.1): 0, or -1
 * after the UsageFault STKOF (the SP unchanged). cmx_sp_ok checks only. */
int cmx_set_sp(struct cms *s, struct cm_core *c, uint32_t v);
int cmx_sp_ok(struct cms *s, struct cm_core *c, uint32_t v);
void cmx_nz(struct cm_core *c, uint32_t r);
void cmx_setc(struct cm_core *c, unsigned carry);
unsigned cmx_carry(const struct cm_core *c);
uint32_t cmx_addc(struct cm_core *c, uint32_t x, uint32_t y, unsigned cin, int set);
/* Shift_C by type (0 LSL, 1 LSR, 2 ASR, 3 ROR, 4 RRX) and n: the result, and
 * the carry out in *co (cin when n is 0). */
uint32_t cmx_shift(uint32_t x, int type, unsigned n, unsigned cin, unsigned *co);
int cmx_cond(const struct cm_core *c, unsigned cond);
/* A data access of size bytes; unaligned: the instruction may access an
 * unaligned address (ARMv8-M's single loads and stores, §6). 0, or -1 after
 * the fault. */
int cmx_load(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t *v, int *cyc,
	     int unaligned);
int cmx_store(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t v, int *cyc,
	      int unaligned);
int cmx_load_multi(struct cms *s, struct cm_core *c, uint32_t addr, uint32_t *v, int *cyc);
int cmx_store_multi(struct cms *s, struct cm_core *c, uint32_t addr, uint32_t v, int *cyc);
/* A fault of exception exc with CFSR bits cfsr: a HardFault on ARMv6-M, or
 * when the fault is disabled or cannot preempt (escalation, §4.1). */
void cmx_fault(struct cms *s, struct cm_core *c, int exc, uint32_t cfsr, const char *fmt, ...)
	DIAG_PRINTF(5, 6);
/* BXWritePC / LoadWritePC: 1 when v is an exception return (Handler mode). */
int cmx_bx_write_pc(struct cm_core *c, uint32_t v, uint32_t *ret);
int cmx_privileged(const struct cm_core *c);
/* An UNPREDICTABLE form: a simulator error naming it. */
void cmx_unpredictable(struct cms *s, struct cm_core *c, const struct cm_insn *i);
/* The local exclusive monitor (§3.1): cleared by CLREX, an exception's
 * entry and return, and another core's store to the tagged word. */
void cmx_clear_exclusive(struct cm_core *c);

/* sim_cm_v8.c: an instruction of ARMv8-M Main's 32-bit encodings (§3.1). */
void cms_exec_t32(struct cms *s, struct cm_core *c, const struct cm_insn *i, struct cm_xs *x);
/* sim_cm_fp.c: an FP instruction (§3.3); the check every FP instruction
 * makes first (0, or -1 after the UsageFault NOCP), which also does a
 * pending lazy save; and the FP state's words stored and loaded by
 * exception entry and return. */
void cms_exec_fp(struct cms *s, struct cm_core *c, const struct cm_insn *i, struct cm_xs *x);
int cms_fp_check(struct cms *s, struct cm_core *c);
int cms_fp_store_state(struct cms *s, struct cm_core *c, uint32_t at, uint32_t hook_pc);
int cms_fp_load_state(struct cms *s, struct cm_core *c, uint32_t at);

/* What sim_cm.c gives the RV32 cores (sim_rv32.c): the bus as a core
 * reaches it (extra: the wait states and cache misses of the access; a
 * region's cost is the Cortex-M's and not counted), an instruction parcel's
 * fetch, a core's cycles as time, a simulator error at the core, and a
 * fault's record for the report. */
int cmx_bus_read(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t *v, int *extra);
int cmx_bus_write(struct cms *s, struct cm_core *c, uint32_t addr, unsigned size, uint32_t v, int *extra,
		  uint32_t hook_pc);
int cmx_fetch16(struct cms *s, uint32_t addr, uint16_t *hw, unsigned *extra);
uint64_t cmx_core_time(struct cms *s, struct cm_core *c, uint64_t n);
void cmx_fail(struct cms *s, struct cm_core *c, const char *fmt, ...) DIAG_PRINTF(3, 4);
void cmx_record_fault(struct cms *s, struct cm_core *c, const char *exc);

/* sim_rv32.c: an RV32 core's part of the run (docs/sim_rv32.md §4-§7). */
void cms_rv_reset(struct cms *s, struct cm_core *c);
/* The interrupt the core would take now (its mcause without bit 31), or
 * 0; wake: what wakes WFI (mstatus.MIE left out). */
int cms_rv_pending(struct cms *s, struct cm_core *c, int wake);
void cms_rv_interrupt(struct cms *s, struct cm_core *c, int cause);
void cms_rv_exec(struct cms *s, struct cm_core *c);
void cms_rv_start(struct cms *s, struct cm_core *c, uint32_t pc, uint32_t sp);
void cms_rv_disasm(struct cms *s, FILE *out);
/* An RV32 core's register by its name in a script (x5, t0, pc, mstatus,
 * ...): its RVS_R_* number, or -1. */
int cms_rv_reg_of(const char *name, size_t n);
const char *cms_rv_reg_text(int r);
/* sim_rv32_irq.c: the ESP32-C3's interrupt matrix for its core (§6.2): the
 * CPU interrupt to take for these sources (0: none), and the pulsed
 * sources of a line dropped when it is taken. */
int rv_c3_best(struct cms_periph *p, uint64_t src);
void rv_c3_taken(struct cms_periph *p, int line, uint64_t *pulses);

/* sim_cm_dec.c: objdump's names and pieces, shared by the decoders' text. */
const char *cm_reg_name(unsigned r);
const char *cm_cond_name(unsigned c);
const char *cm_it_cond_name(unsigned c);
void cm_reglist_text(char *buf, size_t n, uint16_t list);
void cm_imm_comment(struct cm_text *t, uint32_t v);
const char *cm_sysm_name(unsigned s);

/* sim_cm_prof.c: the profile's hooks (§9.9), called only with s->prof */
void cms_prof_insn(struct cms *s, struct cm_core *c, const struct cm_insn *i, uint32_t next, int extra);
/* An RV32 core's instruction (sim_rv32.c): call when it links (jal or jalr
 * with rd != 0), ret when it is a jalr without a link. */
void cms_prof_rv(struct cms *s, struct cm_core *c, int call, int ret, uint32_t next, int extra);
void cms_prof_enter(struct cms *s, struct cm_core *c, unsigned cost, int tail);
void cms_prof_exc_return(struct cms *s, struct cm_core *c);
void cms_prof_resumed(struct cms *s, struct cm_core *c);
void cms_prof_reset(struct cms *s, int core);
void cms_prof_report(const struct cms *s, FILE *out);

/* The script's kinds that are not sim_cm_io.c's own: an event's ext and an
 * expectation's ext, for the I2C bus (sim_cm_i2c.c) and the ESP models
 * (sim_esp.c). */
enum { CMS_EV_I2C = 3, CMS_EV_USBJTAG = 4 };
enum { CMS_X_I2C = 16, CMS_X_USBJTAG = 17 };

/* sim_cm_i2c.c: the script's I2C bus on two pins of the machine. The two
 * lines' levels at t from what the part and the script pull (1 when there
 * is a bus); its statements (1 handled, 0 not one of its own, -1 after an
 * error), event, expectation and report lines. */
struct sim_i2c;
int cms_i2c_lines(struct cms *s, uint64_t t, int *sda, int *scl);
int cms_i2c_statement(struct cms *s, struct simc_line *l, uint32_t a, uint32_t b, span stmt);
int cms_i2c_at(struct cms *s, struct simc_line *l, uint32_t a, uint32_t b, span stmt, struct simc_ev *m);
int cms_i2c_expect(struct cms *s, struct simc_script *sc, struct simc_line *l, uint32_t a, uint32_t b,
		   span stmt);
void cms_i2c_event(struct cms *s, const struct simc_ev *e);
void cms_i2c_check(struct cms *s, const struct simc_expect *x);
void cms_i2c_report(struct cms *s, FILE *out);

/* sim_esp.c: the script's statements for the USB-Serial-JTAG (docs/sim_esp.md
 * §8): `at TIME: usbjtag "TEXT"`, `expect usbjtag "TEXT"`. */
int cms_esp_at(struct cms *s, struct simc_script *sc, struct simc_line *l, uint32_t a, uint32_t b,
	       span stmt, struct simc_ev *m);
int cms_esp_expect(struct cms *s, struct simc_script *sc, struct simc_line *l, uint32_t a, uint32_t b,
		   span stmt);
void cms_esp_event(struct cms *s, const struct simc_ev *e);
void cms_esp_check(struct cms *s, const struct simc_expect *x);

/* sim_cm_io.c */
void cms_host_init(struct cms *s);
void cms_trace_insn(struct cms *s, struct cm_core *c, const struct cm_insn *i, uint64_t t0,
		    unsigned cyc, const uint32_t *before);
const char *cms_reg_name(struct cms *s, uint32_t addr);

#endif
