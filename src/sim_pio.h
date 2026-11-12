#ifndef MOTE_SIM_PIO_H
#define MOTE_SIM_PIO_H

/* The RP2040's PIO in the Cortex-M simulator (docs/sim_pio.md).
 *
 * Two layers in sim_pio.c:
 *   - the engine (pio_core_*): one block's four state machines, the
 *     shared instruction memory, the FIFOs, the IRQ flags and the pad
 *     latches, clocked one cycle at a time with the GPIO inputs it sees.
 *     It knows no time, no bus and no simulator; test_sim_pio drives it
 *     directly (test/sim/pio/pio.txt);
 *   - the model (cms_pio_ops, kind "pio"): the engine behind the block's
 *     registers on the Cortex-M simulator's peripheral interface, with
 *     the clock dividers on clk_sys, the input synchroniser, the
 *     interrupts and the DMA request lines. */

#include "sim_cm.h"

#include <stddef.h>
#include <stdint.h>

#define PIO_NSM 4
#define PIO_IMEM 32
#define PIO_FIFO 4                /* a FIFO's depth; 8 when joined (SHIFTCTRL.FJOIN_*) */

/* Reset values (datasheet §3.7). */
#define PIO_CLKDIV_RESET 0x00010000u
#define PIO_EXECCTRL_RESET 0x0001F000u
#define PIO_SHIFTCTRL_RESET 0x000C0000u
#define PIO_PINCTRL_RESET 0x14000000u

/* What one cycle of a state machine did (pio_sm.result). */
enum { PIO_DONE, PIO_STALL, PIO_PROGRESS };
/* What a cycle changed (pio_core_cycle's result). */
enum { PIO_CH_PINS = 1, PIO_CH_IRQ = 2, PIO_CH_FIFO = 4 };

struct pio_sm {
	/* the configuration registers */
	uint32_t clkdiv, execctrl, shiftctrl, pinctrl;
	/* the state */
	uint32_t x, y, isr, osr;
	uint8_t isr_n, osr_n;     /* shift counts, 0..32; osr_n 32 is an empty OSR */
	uint8_t pc;
	uint8_t delay;            /* idle cycles left before the next instruction */
	uint8_t stalled;          /* the current instruction stalled: it is retried, its side-set is not */
	uint8_t irq_wait;         /* IRQ wait: its flag is raised, waiting for it to drop */
	uint8_t has_exec;         /* exec runs instead of imem[pc] (OUT/MOV EXEC, SMx_INSTR) */
	uint16_t exec;
	uint32_t tx[2 * PIO_FIFO], rx[2 * PIO_FIFO];
	uint8_t txh, txn, rxh, rxn;
	/* OUT_STICKY: the last OUT/SET writes, asserted again every cycle */
	uint32_t st_pm, st_pv, st_dm, st_dv;
	/* this cycle's writes: OUT, SET and MOV (w_), side-set (s_); pins and directions */
	uint32_t w_pm, w_pv, w_dm, w_dv, s_pm, s_pv, s_dm, s_dv;
	uint8_t result;           /* PIO_DONE, PIO_STALL or PIO_PROGRESS: its last instruction cycle */
	uint64_t executed;        /* instructions completed */
};

struct pio_core {
	uint16_t imem[PIO_IMEM];
	struct pio_sm sm[PIO_NSM];
	uint8_t en;               /* CTRL.SM_ENABLE: the sticky writes of enabled machines only */
	uint8_t irq;              /* the eight IRQ flags */
	uint8_t irq_set, irq_clr; /* this cycle's */
	uint32_t padout, padoe;   /* the pad latches the state machines write */
	uint32_t fdebug;
	/* a reserved encoding or configuration: the state machine, the word, why */
	int bad;
	uint16_t bad_word;
	const char *bad_why;
};

void pio_core_reset(struct pio_core *c);
/* CTRL.SM_RESTART: the shift counters, the ISR, the delay, the wait on an
 * IRQ, a stalled EXEC'd instruction and the sticky writes. */
void pio_sm_restart(struct pio_core *c, int n);
/* One cycle of the state machines whose clock enable is high (mask bit
 * n: machine n), seeing the GPIO inputs in (bit k: GPIOk). Returns the
 * PIO_CH_* bits of what changed. */
unsigned pio_core_cycle(struct pio_core *c, unsigned mask, uint32_t in);
/* The FIFOs from the system's side: 0, or -1 (full: TXOVER; empty:
 * RXUNDER, *v 0). */
int pio_tx_push(struct pio_core *c, int n, uint32_t v);
int pio_rx_pop(struct pio_core *c, int n, uint32_t *v);
int pio_tx_cap(const struct pio_sm *m);
int pio_rx_cap(const struct pio_sm *m);
uint32_t pio_core_fstat(const struct pio_core *c);
uint32_t pio_core_flevel(const struct pio_core *c);
/* INTR: RXNEMPTY (bits 0..3), TXNFULL (4..7), the flags 0..3 (8..11). */
uint32_t pio_core_intr(const struct pio_core *c);
/* The DMA request lines: TX FIFO n not full (bit n), RX FIFO n not empty
 * (bit 4 + n). */
uint32_t pio_core_dreq(const struct pio_core *c);
/* The flag an IRQ or WAIT index names for machine n (the rel form). */
int pio_irq_index(unsigned idx, int n);

/* An instruction as pioasm writes it ("out x, 1 side 0 [2]"), side-set and
 * delay split by PINCTRL.SIDESET_COUNT and EXECCTRL.SIDE_EN;
 * a reserved encoding is ".word 0x...". */
void pio_disasm(uint16_t w, uint32_t pinctrl, uint32_t execctrl, char *buf, size_t size);

/* The model's DMA request lines (docs/sim_pio.md §8): the block's lines
 * now (as pio_core_dreq), and a hook called at cms_now() with the DREQ
 * number (the block's `dreq` parameter + the bit) whenever one changes. */
typedef void (*cms_dreq_fn)(void *ctx, int dreq, int level);
uint32_t cms_pio_dreq(struct cms_periph *pio);
void cms_pio_on_dreq(struct cms_periph *pio, cms_dreq_fn fn, void *ctx);
/* The engine of a model, for tests. */
struct pio_core *cms_pio_core(struct cms_periph *pio);

#endif
