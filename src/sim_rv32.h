#ifndef MOTE_SIM_RV32_H
#define MOTE_SIM_RV32_H

/* The RV32 simulator: the decoder the RV32 backend and mote timing will
 * share, and the RV32 cores of a machine. The specification is
 * docs/sim_rv32.md.
 *
 * An RV32 core is a core of the Cortex-M simulator's machine (struct
 * cm_machine, struct cms in sim_cm.h): the same bus, memory regions with
 * their access costs, peripheral models, pins, script, report, trace and
 * VCD. A machine names a core as RV32 with its flags in
 * cm_machine.rv[core]; every cms_* call of sim_cm.h then works on it, and
 * the calls below reach what only an RV32 core has. */

#include "sim_cm.h"

/* ---- the decoder (§3) ---------------------------------------------------------- */

/* The extension an instruction belongs to. */
enum rv_ext { RVX_I, RVX_M, RVX_A, RVX_ZICSR, RVX_ZB, RVX_PRIV };

enum rv_op {
	RV_UNDEF,
	RV_LUI, RV_AUIPC, RV_JAL, RV_JALR,
	RV_BEQ, RV_BNE, RV_BLT, RV_BGE, RV_BLTU, RV_BGEU,
	RV_LB, RV_LH, RV_LW, RV_LBU, RV_LHU, RV_SB, RV_SH, RV_SW,
	RV_ADDI, RV_SLTI, RV_SLTIU, RV_XORI, RV_ORI, RV_ANDI, RV_SLLI, RV_SRLI, RV_SRAI,
	RV_ADD, RV_SUB, RV_SLL, RV_SLT, RV_SLTU, RV_XOR, RV_SRL, RV_SRA, RV_OR, RV_AND,
	RV_FENCE, RV_FENCE_I, RV_ECALL, RV_EBREAK, RV_MRET, RV_WFI,
	RV_CSRRW, RV_CSRRS, RV_CSRRC, RV_CSRRWI, RV_CSRRSI, RV_CSRRCI,
	RV_MUL, RV_MULH, RV_MULHSU, RV_MULHU, RV_DIV, RV_DIVU, RV_REM, RV_REMU,
	RV_LR_W, RV_SC_W, RV_AMOSWAP, RV_AMOADD, RV_AMOXOR, RV_AMOAND, RV_AMOOR,
	RV_AMOMIN, RV_AMOMAX, RV_AMOMINU, RV_AMOMAXU,
	RV_SH1ADD, RV_SH2ADD, RV_SH3ADD,                                       /* Zba */
	RV_ANDN, RV_ORN, RV_XNOR, RV_CLZ, RV_CTZ, RV_CPOP, RV_MAX, RV_MAXU, RV_MIN, RV_MINU,
	RV_SEXT_B, RV_SEXT_H, RV_ROL, RV_ROR, RV_RORI, RV_ORC_B, RV_REV8,      /* Zbb */
	RV_BCLR, RV_BCLRI, RV_BEXT, RV_BEXTI, RV_BINV, RV_BINVI, RV_BSET, RV_BSETI,   /* Zbs */
	RV_PACK, RV_PACKH, RV_BREV8, RV_ZIP, RV_UNZIP,                         /* Zbkb; zext.h is pack rd, rs1, zero */
	RV_OP__COUNT
};

/* The compressed form an instruction was fetched as (for its text). */
enum rv_cop {
	RVC_NONE, RVC_ADDI4SPN, RVC_LW, RVC_SW, RVC_NOP, RVC_ADDI, RVC_JAL, RVC_LI, RVC_ADDI16SP,
	RVC_LUI, RVC_SRLI, RVC_SRAI, RVC_ANDI, RVC_SUB, RVC_XOR, RVC_OR, RVC_AND, RVC_J, RVC_BEQZ,
	RVC_BNEZ, RVC_SLLI, RVC_LWSP, RVC_JR, RVC_MV, RVC_EBREAK, RVC_JALR, RVC_ADD, RVC_SWSP,
	RVC__COUNT
};

struct rv_insn {
	uint8_t op;               /* enum rv_op */
	uint8_t size;             /* 2 or 4 bytes */
	uint8_t ext;              /* enum rv_ext */
	uint8_t cop;              /* enum rv_cop: the compressed form, or RVC_NONE */
	uint8_t rd, rs1, rs2;     /* registers the instruction names (0 where its format has none) */
	uint8_t aqrl;             /* an A instruction's aq (2) and rl (1) bits */
	uint16_t csr;             /* the CSR's address */
	int32_t imm;              /* immediate; LUI/AUIPC: the 20-bit field; a branch's or JAL's offset
				     from the instruction; a shift amount; a CSR instruction's uimm;
				     FENCE: pred << 4 | succ */
	uint32_t enc;             /* the encoding as fetched: 16 or 32 bits */
	uint32_t base;            /* the 32-bit base encoding it is (a compressed one's expansion) */
};

/* Decodes the instruction whose first parcel is the low 16 bits of word
 * (a 32-bit one's second parcel in the high 16). Returns its size in
 * bytes (2 or 4), or 0 for an encoding the decoder does not know, which
 * leaves i->op = RV_UNDEF and i->size the encoding's length. */
int rv_decode(uint32_t word, struct rv_insn *i);
/* 1 if the parcel starts a 32-bit encoding. */
int rv_is32(uint16_t parcel);
/* A compressed encoding's base form (§3.1) and which form it is; 0 for
 * one RV32C does not define. */
uint32_t rv_expand(uint16_t c, int *cop);

/* The core flags of a machine (cm_machine.rv[core]); 0: an Arm core. */
#define RV_ON 0x01                /* the core is RV32 */
#define RV_E 0x02                 /* RV32E: 16 registers, x16-x31 trap */
#define RV_NO_A 0x04              /* no A extension: its opcodes trap */
#define RV_ZB 0x08                /* Zba, Zbb, Zbs, Zbkb */
#define RV_NO_M 0x10              /* no M extension: mul..remu trap (an RV32EC part) */
/* Is the instruction one a core with these flags has (its extension, its registers)? */
int rv_has(const struct rv_insn *i, unsigned flags);

/* The interrupt controller (cm_machine.rv_irqc) and the cycle table
 * (cm_machine.rv_timing) of a machine's RV32 cores. */
enum { RV_IRQC_NONE, RV_IRQC_XH3IRQ, RV_IRQC_C3 };
enum { RV_TIMING_HAZARD3, RV_TIMING_C3 };

/* Cycles (§3.3), written once: the least cycles of one execution from
 * zero-wait memory (a branch as predicted, no load-use bubble), and the
 * most (a mispredicted branch, a divide's sign correction, a jump to a
 * 32-bit instruction that is not 32-bit aligned; the bubble after a load
 * belongs to the instruction that uses it: RV_LOAD_USE_CYCLES). */
unsigned rv_cycles(const struct rv_insn *i, int timing);
unsigned rv_cycles_max(const struct rv_insn *i, int timing);
/* The cycles of trap entry (to the first instruction of the handler) and
 * what else the tables hold. */
unsigned rv_trap_cycles(int timing);
#define RV_LOAD_USE_CYCLES 1      /* an instruction that uses the register the one before loaded */
#define RV_UNALIGNED_JUMP_CYCLES 1   /* Hazard3: a jump to a 32-bit instruction at 4n + 2 */
/* Does the instruction read register r in the stage a load's data is not
 * yet there (a store's data is not such a use, §3.3)? */
int rv_uses_early(const struct rv_insn *i, unsigned r);

const char *rv_op_name(int op);
const char *rv_reg_name(unsigned r);              /* the ABI name: zero, ra, sp, ... */
const char *rv_csr_name(unsigned csr);            /* NULL for one without a name */
/* The instruction as llvm-objdump -M no-aliases prints it: mnemonic and
 * operands (a branch's target as 0x%x, without llvm's <symbol>). */
struct rv_text {
	char mnem[20];
	char ops[60];
};
void rv_text(const struct rv_insn *i, uint32_t pc, struct rv_text *t);
/* The text as one string: "mnem ops". */
void rv_text_line(const struct rv_insn *i, uint32_t pc, char *buf, size_t n);

/* ---- an RV32 core's state (§4, §5) --------------------------------------------- */

/* The CSRs the simulator has (the others trap), by their addresses. */
#define RV_CSR_MSTATUS 0x300
#define RV_CSR_MISA 0x301
#define RV_CSR_MIE 0x304
#define RV_CSR_MTVEC 0x305
#define RV_CSR_MSTATUSH 0x310
#define RV_CSR_MCOUNTINHIBIT 0x320
#define RV_CSR_MSCRATCH 0x340
#define RV_CSR_MEPC 0x341
#define RV_CSR_MCAUSE 0x342
#define RV_CSR_MTVAL 0x343
#define RV_CSR_MIP 0x344
#define RV_CSR_PMPCFG0 0x3A0       /* pmpcfg0..3 (§5.1) */
#define RV_CSR_PMPADDR0 0x3B0      /* pmpaddr0..15 */
#define RV_CSR_MCYCLE 0xB00
#define RV_CSR_MINSTRET 0xB02
#define RV_CSR_MCYCLEH 0xB80
#define RV_CSR_MINSTRETH 0xB82
#define RV_CSR_MEIEA 0xBE0        /* Xh3irq (§6.1) */
#define RV_CSR_MEIPA 0xBE1
#define RV_CSR_MEIFA 0xBE2
#define RV_CSR_MEIPRA 0xBE3
#define RV_CSR_MEINEXT 0xBE4
#define RV_CSR_MEICONTEXT 0xBE5
#define RV_CSR_MVENDORID 0xF11
#define RV_CSR_MARCHID 0xF12
#define RV_CSR_MIMPID 0xF13
#define RV_CSR_MHARTID 0xF14

#define RV_MSTATUS_MIE 0x8u
#define RV_MSTATUS_MPIE 0x80u
#define RV_MSTATUS_MPP 0x1800u
#define RV_MIP_MSIP 0x8u
#define RV_MIP_MTIP 0x80u
#define RV_MIP_MEIP 0x800u

/* mcause's values (the privileged specification, table 3.6). */
enum {
	RV_EXC_FETCH_ACCESS = 1, RV_EXC_ILLEGAL = 2, RV_EXC_BREAKPOINT = 3, RV_EXC_LOAD_ALIGN = 4,
	RV_EXC_LOAD_ACCESS = 5, RV_EXC_STORE_ALIGN = 6, RV_EXC_STORE_ACCESS = 7, RV_EXC_ECALL_M = 11,
};
#define RV_CAUSE_IRQ 0x80000000u

struct cms;

/* State, for tests and later tasks: registers 0..31 are x0..x31, then
 * these. rvs_reg of a CSR reads it as the hardware holds it, without a
 * CSR instruction's side effects. */
enum { RVS_R_PC = 32, RVS_R_MSTATUS, RVS_R_MIE, RVS_R_MIP, RVS_R_MTVEC, RVS_R_MSCRATCH, RVS_R_MEPC,
       RVS_R_MCAUSE, RVS_R_MTVAL, RVS_R_MEICONTEXT, RVS_R_RESERVATION, RVS_R__COUNT };
uint32_t rvs_reg(const struct cms *s, int core, int r);
void rvs_set_reg(struct cms *s, int core, int r, uint32_t v);
/* A CSR read or written as CSRRS with x0 / CSRRW would: 0, or -1 for a
 * CSR the core does not have (or cannot write). */
int rvs_csr_read(struct cms *s, int core, unsigned csr, uint32_t *v);
int rvs_csr_write(struct cms *s, int core, unsigned csr, uint32_t v);
/* Is core an RV32 core, and its flags. */
unsigned rvs_flags(const struct cms *s, int core);
/* The timer and software interrupt lines of a core's mip (RV_MIP_MTIP,
 * RV_MIP_MSIP), for the models that drive them (the RP2350's SIO, task 49). */
void rvs_irq_line(struct cms *s, int core, uint32_t mip_bit, int high);
/* The lowest sp a core had and the top it is measured from (the first
 * value its program gave sp, or a higher one later); 0xFFFFFFFF before. */
uint32_t rvs_lowest_sp(const struct cms *s, int core);
uint32_t rvs_sp_top(const struct cms *s, int core);
/* Traps taken by a core, and the deepest nesting of them. */
uint64_t rvs_traps(const struct cms *s, int core);

/* The ESP32-C3's interrupt matrix (§6.2), a peripheral model. */
extern const struct cms_periph_ops cms_intmatrix_ops;

#endif
