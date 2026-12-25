#ifndef GYR_SIM_AVR_H
#define GYR_SIM_AVR_H

/* The AVR instruction-level simulator and the instruction decoder it
 * shares with the backend and gyr timing. The specification is
 * docs/sim.md.
 *
 * Two parts:
 *   - the decoder (avr_*): opcode -> kind, length, operands and cycles,
 *     the one table of AVRe cycle counts in the tree (docs/sim.md §3, §10);
 *   - the simulator (sim_*): a cycle-accurate model of the ATtiny85 core
 *     and its Phase 1 peripherals, the Intel HEX, .sim script and .regions
 *     readers, and the report, VCD and trace writers (docs/sim.md §4-§9).
 *
 * Files are read through the source map (diag_load_file), so their errors
 * are diagnostics at a line; everything the simulator allocates comes
 * from the arena given to sim_new(). */

#include "arena.h"
#include "diag.h"
#include "sim_common.h"

#include <stdint.h>
#include <stdio.h>

/* ---- the decoder --------------------------------------------------------- */

enum avr_op {
	AVR_UNDEF,
	AVR_NOP, AVR_MOVW, AVR_MULS, AVR_MULSU, AVR_FMUL, AVR_FMULS, AVR_FMULSU,
	AVR_CPC, AVR_SBC, AVR_ADD, AVR_CPSE, AVR_CP, AVR_SUB, AVR_ADC,
	AVR_AND, AVR_EOR, AVR_OR, AVR_MOV,
	AVR_CPI, AVR_SBCI, AVR_SUBI, AVR_ORI, AVR_ANDI,
	AVR_LDD, AVR_STD,        /* Y+q / Z+q; q = 0 prints as ld/st Y, Z */
	AVR_LD, AVR_ST,          /* X, X+, -X, Y+, -Y, Z+, -Z */
	AVR_LDS, AVR_STS,
	AVR_LPM, AVR_LPMZ,       /* lpm (r0 <- Z), lpm Rd, Z / Z+ */
	AVR_ELPM, AVR_ELPMZ,
	AVR_POP, AVR_PUSH,
	AVR_XCH, AVR_LAS, AVR_LAC, AVR_LAT,
	AVR_COM, AVR_NEG, AVR_SWAP, AVR_INC, AVR_ASR, AVR_LSR, AVR_ROR, AVR_DEC,
	AVR_JMP, AVR_CALL,
	AVR_BSET, AVR_BCLR,
	AVR_RET, AVR_RETI, AVR_SLEEP, AVR_BREAK, AVR_WDR, AVR_SPM, AVR_SPMZ,
	AVR_IJMP, AVR_EIJMP, AVR_ICALL, AVR_EICALL, AVR_DES,
	AVR_ADIW, AVR_SBIW,
	AVR_CBI, AVR_SBIC, AVR_SBI, AVR_SBIS,
	AVR_MUL,
	AVR_IN, AVR_OUT,
	AVR_RJMP, AVR_RCALL,
	AVR_LDI,
	AVR_BRBS, AVR_BRBC,
	AVR_BLD, AVR_BST, AVR_SBRC, AVR_SBRS,
	AVR_OP__COUNT
};

enum {  /* struct avr_insn.mode, for ld/st/lpm/elpm */
	AVR_PLAIN = 0,
	AVR_POSTINC = 1,         /* X+, Y+, Z+ */
	AVR_PREDEC = 2,          /* -X, -Y, -Z */
};

struct avr_insn {
	uint8_t op;              /* enum avr_op */
	uint8_t words;           /* 1 or 2 */
	uint8_t cycles;          /* no taken branch, no skip (avr_cycles) */
	uint8_t d;               /* Rd; the stored register of st/std/sts/push/out */
	uint8_t r;               /* Rr */
	uint8_t b;               /* bit: sbi/cbi/sbic/sbis/bld/bst/sbrc/sbrs; SREG bit: brbs/brbc/bset/bclr */
	uint8_t ptr;             /* 26 X, 28 Y, 30 Z for ld/st/ldd/std */
	uint8_t mode;            /* AVR_PLAIN, AVR_POSTINC, AVR_PREDEC */
	uint16_t k;              /* immediate, q, I/O address, data address, jmp/call target (words) */
	int16_t rel;             /* rjmp/rcall/branch offset in words, from the next instruction */
	uint16_t w[2];           /* the encoding */
};

/* Decodes the instruction whose first word is w0 (w1: the next word).
 * Returns its length in words (1 or 2), or 0 for an undefined encoding,
 * which leaves i->op = AVR_UNDEF and i->words = 1. */
int avr_decode(uint16_t w0, uint16_t w1, struct avr_insn *i);

/* Cycles of one execution: the base, +1 when a branch is taken, + the
 * skipped instruction's words when cpse/sbrc/sbrs/sbic/sbis skips. */
unsigned avr_cycles(const struct avr_insn *i, int taken, unsigned skipped_words);

/* 1 if the ATtiny85 core (avr25) has the instruction (docs/sim.md §3). */
int avr_avr25(int op);

/* The manual's name of the kind ("ldd", "brbs", ...). */
const char *avr_op_name(int op);

/* The instruction as avr-objdump prints it: mnemonic, operands and the
 * comment after "; " (empty when none). pc: its byte address. */
struct avr_text {
	char mnem[8];
	char ops[32];
	char comment[24];
};
void avr_text(const struct avr_insn *i, uint32_t pc, struct avr_text *t);

/* ---- the device ------------------------------------------------------------ */

/* The device (docs/sim.md §2): the memory map, and the peripheral models
 * by kind, each with its registers' data addresses and fields' bits as the
 * part's manifest gives them (docs/manifest.md §14). Nothing here is one
 * part's: gyr sim builds the table from the manifest. A register address
 * 0 is a register the part does not have. */

/* The registers of the models, by what they do. */
enum sim_reg {
	SIM_T0A, SIM_T0B, SIM_T0CNT, SIM_T0OCA, SIM_T0OCB, SIM_T0PS,   /* Timer/Counter0 */
	SIM_SLEEP, SIM_PUD, SIM_ISC, SIM_RSTF, SIM_WDT,                /* SYSTEM */
	SIM_T1A, SIM_T1B, SIM_T1CNT, SIM_T1OCA, SIM_T1OCB,            /* Timer/Counter1 (16-bit) */
	SIM_T1TOP,                    /* Timer/Counter1 of 8 bits: OCR1C, its TOP in CTC mode */
	SIM_REG__COUNT
};
extern const char *const sim_reg_roles[SIM_REG__COUNT];

/* The interrupt sources the models raise. */
enum sim_src { SIM_INT0, SIM_PCINT, SIM_T0OVF, SIM_T0CMPA, SIM_T0CMPB, SIM_WDTI, SIM_T1OVF, SIM_T1CMPA,
	       SIM_T1CMPB };

#define SIM_MAX_PORTS 4              /* ports of 8 pins: pin p is port p / 8, bit p % 8 */
#define SIM_MAX_PINS (8 * SIM_MAX_PORTS)
#define SIM_MAX_IRQS 16
#define SIM_MAX_USARTS 2
#define SIM_MAX_UNMODELLED 96
#define SIM_IO_SPAN 0xE0             /* data addresses 0x20 .. 0xFF: I/O and extended I/O */

struct sim_irq {
	uint8_t src;                 /* enum sim_src */
	uint8_t vec;                 /* its number in the vector table */
	uint16_t en, fl;             /* the enable's and the flag's registers */
	uint8_t en_mask, fl_mask;
	uint16_t pcmsk;              /* SIM_PCINT: the mask register */
	uint8_t pins[8];             /* SIM_PCINT: the pin of each mask bit (0xFF: none) */
	char name[24];               /* the vector's name */
};

struct sim_port {
	char letter;                 /* 'B' */
	uint16_t pin, ddr, port;     /* PINx, DDRx, PORTx */
	uint8_t mask;                /* the bits that are pins */
};

struct sim_usart {
	uint16_t ctrl_a, ctrl_b, ctrl_c, baud, data;
	uint8_t tx;                  /* its TX pin */
};

/* The USI (docs/sim.md §8.7): its registers and its two-wire pins. */
struct sim_usi {
	uint16_t data, buffer, status, control;   /* 0: the part has none */
	uint8_t sda, scl;
};

struct sim_device {
	char name[32];
	uint64_t clock_hz;
	uint32_t flash_size;         /* bytes, a power of two */
	uint8_t avr5;                /* the core has jmp, call and mul */
	uint8_t vector_words;        /* 1 (rjmp) or 2 (jmp) per vector */
	uint16_t sram_start, sram_size;
	uint16_t reserved;           /* bytes at the top of SRAM */
	uint16_t io_base, io_bit_end, io_end;
	uint16_t reg[SIM_REG__COUNT];  /* data addresses, 0: absent */
	char reg_name[SIM_REG__COUNT][16];
	/* Fields: sleep's se and sm, the pull-ups' pud, the reset flags'
	 * porf and wdrf, the watchdog's wdif, wdie, wdp3, wdce, wde, wdp. */
	uint8_t se, sm_lsb, sm_mask, pud, porf, wdrf;
	uint8_t wdif, wdie, wdp3, wdce, wde, wdp;
	uint8_t nports;
	struct sim_port ports[SIM_MAX_PORTS];
	uint8_t npins;               /* pin indices below this; a name "" is no pin */
	char pin_names[SIM_MAX_PINS][8];
	uint8_t int0_pin;            /* the pin INT0 senses (0xFF: none) */
	uint8_t nirqs;
	struct sim_irq irqs[SIM_MAX_IRQS];
	uint8_t nusarts;
	struct sim_usart usarts[SIM_MAX_USARTS];
	struct sim_usi usi;
	uint8_t t1_small;            /* Timer1 is the ATtiny85's: 8 bits, its own prescaler
				      * (docs/sim.md §8.3.2) */
	uint32_t wake_cycles;        /* start-up from power-down (docs/sim.md §5) */
	uint64_t reset_delay;        /* watchdog reset to first instruction (§7) */
	/* Registers the manifest names and the simulator does not model. */
	uint32_t nunmodelled;
	char unmodelled_name[SIM_MAX_UNMODELLED][16];
	uint16_t unmodelled_addr[SIM_MAX_UNMODELLED];
};

/* The device table as gyr sim --manifest prints it. */
void sim_device_print(FILE *out, const struct sim_device *d);

/* ---- the simulator --------------------------------------------------------- */

/* Fixed limits; hitting one is an error naming it (and sim_common.h's). */
#define SIM_MAX_RESETS 64            /* resets the report lists */
#define SIM_MAX_PROFILE_DEPTH 512    /* nested calls the profile follows */

enum sim_stop {
	SIM_RUNNING,
	SIM_STOP_UNTIL,
	SIM_STOP_BREAK,
	SIM_STOP_ERROR,
};

struct sim;

/* A simulator for dev, powered on, with erased flash. */
struct sim *sim_new(arena *a, const struct sim_device *dev);

/* Loaders. Each reports its errors at the file's lines and returns the
 * number reported. file: a source-map id (diag_load_file). */
int sim_load_hex(struct sim *s, uint32_t file);
int sim_load_script(struct sim *s, uint32_t file);
int sim_load_regions(struct sim *s, uint32_t file);
/* Copies n words to flash at word address at (for tests). */
void sim_load_words(struct sim *s, uint32_t at, const uint16_t *w, uint32_t n);
/* After the image is loaded: flashes it as the micronucleus 1.06
 * bootloader at byte address boot does, and models that bootloader
 * (docs/sim.md §12): its entry runs for 5.911 s, leaves its exit state
 * and jumps to the program; PCINT0 goes through its forwarder; a start
 * with MCUSR.WDRF set is reset by the watchdog it cannot stop. Returns 0,
 * or -1 after reporting an image it would not run. */
int sim_set_micronucleus(struct sim *s, uint32_t boot);

/* Parses a time (docs/sim.md §7) into cycles of the device clock;
 * returns 0, or -1 if text is not a time. */
int sim_parse_time(const struct sim *s, const char *text, uint64_t *cycles);
/* The run length in cycles; the script's `until` or 1 s if never set. */
void sim_set_until(struct sim *s, uint64_t cycles);
/* The run is to be written as a VCD (sim_write_vcd): the timeline also
 * keeps the core's sleep signal, a change per wake and per sleep, which
 * only the VCD shows. Call before running. */
void sim_set_vcd(struct sim *s);
/* Prints each instruction and event to out (NULL: off). */
void sim_set_trace(struct sim *s, FILE *out);

/* The profile (docs/sim.md §9.9): times every call, from the instruction
 * after the rcall (an ISR: after the vector's rjmp) to the end of the
 * return, in executed cycles without the interrupts that land in it.
 * syms name the entry addresses in the report (may be NULL). */
struct sim_sym {
	uint32_t addr;            /* byte address */
	const char *name;
};
void sim_set_profile(struct sim *s, const struct sim_sym *syms, uint32_t n);
/* The calls that entered at byte_addr and their least and most cycles;
 * returns 0 when there were none. */
int sim_profile(const struct sim *s, uint32_t byte_addr, uint64_t *calls, uint64_t *min,
		uint64_t *max);

/* Runs to a stop (until, break, a simulator error); returns why. */
enum sim_stop sim_run(struct sim *s);
/* One step: an instruction, an interrupt entry, or a stretch of sleep or
 * reset up to the next event. Returns s's stop state afterwards. */
enum sim_stop sim_step(struct sim *s);

/* After the run: checks the script's expectations (each failure is an
 * error at its line) and returns the number that failed. */
int sim_check(struct sim *s);
/* The report of docs/sim.md §9. */
void sim_report(struct sim *s, FILE *out);
/* The VCD of docs/sim.md §9.6. */
void sim_write_vcd(struct sim *s, FILE *out);
/* The disassembly of the loaded image (docs/sim.md §9, --disasm). */
void sim_disasm(struct sim *s, FILE *out);

/* State, for tests and for later tasks (gyr test reads a result byte). */
uint8_t *sim_data(struct sim *s);    /* the data space: registers, I/O, SRAM */
uint32_t sim_data_size(const struct sim *s);
uint32_t sim_pc(const struct sim *s);          /* byte address */
void sim_set_pc(struct sim *s, uint32_t byte_addr);
uint64_t sim_cycles(const struct sim *s);      /* executed */
uint64_t sim_time(const struct sim *s);        /* elapsed, asleep included */
uint64_t sim_asleep(const struct sim *s);
uint32_t sim_resets(const struct sim *s);
uint16_t sim_lowest_sp(const struct sim *s);   /* 0xFFFF before any sample */
/* The image's stack top, for the watermark the report prints (docs/sim.md
 * §9.5): gyr sim FILE.gyr knows it from the build; else RAMEND minus the
 * reserved bytes. */
void sim_set_stack_top(struct sim *s, uint32_t top);
enum sim_stop sim_stopped(const struct sim *s);

/* The deferred log (docs/fmt.md §6): a uart decoder on the pin named
 * `pin` at baud that keeps each byte's time — the script's, when it
 * declares one on that pin, else a new one the report leaves out. Call
 * after loading the script, before running. Returns the decoder, or -1
 * (no such pin, a baud above the clock, SIM_MAX_UARTS decoders). */
int sim_log_uart(struct sim *s, const char *pin, uint32_t baud);
/* For --frames, fall back to the script's sole uart if pin is empty.
 * On success pin and baud describe the decoder actually used. */
int sim_frame_uart(struct sim *s, char *pin, size_t cap, uint32_t *baud);
/* The bytes decoder u kept, and the cycle at which each started (the
 * falling edge of its start bit); returns how many. */
uint32_t sim_uart_bytes(const struct sim *s, int u, const uint8_t **bytes, const uint64_t **times);
uint64_t sim_clock(const struct sim *s);

#endif
