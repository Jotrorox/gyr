/* sim_cm_dec.c: the Thumb decoder, the Cortex-M0+ cycle table and the
 * disassembler's text. The specification is docs/sim_cm.md §3 and §10;
 * the encodings are the ARMv6-M Architecture Reference Manual's (ARM DDI
 * 0419, chapter A5 and A6), the cycles the Cortex-M0+ Technical Reference
 * Manual's (ARM DDI 0484, table 3-1), the text arm-none-eabi-objdump's. */

#include "sim_cm_impl.h"

#include <inttypes.h>
#include <string.h>

static const char *const op_names[CM_OP__COUNT] = {
	"undef", "lsl_i", "lsr_i", "asr_i", "add_r", "sub_r", "add_i3", "sub_i3",
	"mov_i", "cmp_i", "add_i8", "sub_i8",
	"and", "eor", "lsl_r", "lsr_r", "asr_r", "adc", "sbc", "ror",
	"tst", "rsb", "cmp_r", "cmn", "orr", "mul", "bic", "mvn",
	"add_hi", "cmp_hi", "mov_hi", "bx", "blx",
	"ldr_lit",
	"str_r", "strh_r", "strb_r", "ldrsb_r", "ldr_r", "ldrh_r", "ldrb_r", "ldrsh_r",
	"str_i", "ldr_i", "strb_i", "ldrb_i", "strh_i", "ldrh_i", "str_sp", "ldr_sp",
	"adr", "add_rsp", "add_sp", "sub_sp",
	"sxth", "sxtb", "uxth", "uxtb", "push", "pop", "cps",
	"rev", "rev16", "revsh", "bkpt",
	"nop", "yield", "wfe", "wfi", "sev", "hint",
	"stm", "ldm", "bcond", "udf", "svc", "b",
	"bl", "msr", "mrs", "dsb", "dmb", "isb", "udf_w",
	"cbz", "cbnz", "it",
	"and_w", "bic_w", "orr_w", "orn_w", "eor_w", "add_w", "adc_w", "sbc_w",
	"sub_w", "rsb_w", "tst_w", "teq_w", "cmp_w", "cmn_w", "mov_w", "mvn_w",
	"shift_w", "movw", "movt", "addw", "subw", "adr_w",
	"ldr_w", "ldrb_w", "ldrh_w", "ldrsb_w", "ldrsh_w", "str_w", "strb_w", "strh_w",
	"pld", "pli", "ldrd", "strd", "ldm_w", "stm_w", "b_w", "bcond_w", "tbb", "tbh",
	"mul_w", "mla", "mls", "umull", "smull", "umlal", "smlal", "sdiv", "udiv",
	"bfi", "bfc", "ubfx", "sbfx", "clz", "rbit", "rev_w", "rev16_w", "revsh_w",
	"sxtb_w", "sxth_w", "uxtb_w", "uxth_w", "ssat", "usat",
	"ldrex", "strex", "clrex", "lda", "stl", "ldaex", "stlex",
	"vadd", "vsub", "vmul", "vnmul", "vdiv", "vsqrt", "vabs", "vneg",
	"vmla", "vmls", "vnmla", "vnmls", "vfma", "vfms", "vfnma", "vfnms",
	"vcmp", "vmov", "vmov_i", "vmov_sr", "vmov_rs", "vmov_ssrr", "vmov_rrss",
	"vmrs", "vmsr", "vldr", "vstr", "vldm", "vstm", "vcvt_toi", "vcvt_tof", "vcvt_fix",
	"vsel", "vmaxnm", "vminnm", "vrint",
};

const char *cm_op_name(int op)
{
	return op >= 0 && op < CM_OP__COUNT ? op_names[op] : "?";
}

int cm_is32(uint16_t hw1)
{
	return (hw1 >> 11) >= 0x1D;
}

static int32_t sext(uint32_t v, int bits)
{
	uint32_t m = 1u << (bits - 1);
	return (int32_t)((v ^ m) - m);
}

static int popcount16(unsigned v)
{
	int n = 0;
	for (; v; v &= v - 1)
		n++;
	return n;
}

/* The SYSm values ARMv6-M has (B5.1.1); ARMv8-M Main adds MSPLIM, PSPLIM,
 * BASEPRI, BASEPRI_MAX and FAULTMASK (the Non-secure aliases are not
 * modelled, docs/sim_cm.md §3.1). */
static int sysm_ok(unsigned s)
{
	return s <= 3 || (s >= 5 && s <= 9) || s == 16 || s == 20;
}

static int sysm_v8(unsigned s)
{
	return s == 10 || s == 11 || (s >= 17 && s <= 19);
}

/* The least architecture with SYSm s: MSPLIM and PSPLIM are ARMv8-M's,
 * BASEPRI, BASEPRI_MAX and FAULTMASK ARMv7-M's already. */
static uint8_t sysm_arch(unsigned s)
{
	return s == 10 || s == 11 ? CM_V8M_MAIN : CM_V7EM;
}

unsigned cm_cycles(const struct cm_insn *i, int taken)
{
	int cond = i->op == CM_BCOND || i->op == CM_BCOND_W || i->op == CM_CBZ || i->op == CM_CBNZ;
	return i->cycles + (cond && taken ? 1u : 0u);
}

unsigned cm_cycles_max(const struct cm_insn *i)
{
	if (i->op == CM_SDIV || i->op == CM_UDIV)
		return 11;
	return cm_cycles(i, 1);
}

unsigned cm_exc_cycles(int arch, int which)
{
	static const unsigned v6[3] = {CM_ENTRY_CYCLES, CM_RETURN_CYCLES, CM_TAILCHAIN_CYCLES};
	static const unsigned v8[3] = {CM_V8_ENTRY_CYCLES, CM_V8_RETURN_CYCLES, CM_V8_TAILCHAIN_CYCLES};
	return arch >= CM_V7EM ? v8[which] : v6[which];
}

int cm_sets_flags_outside_it(const struct cm_insn *i)
{
	switch (i->op) {
	case CM_LSL_I: case CM_LSR_I: case CM_ASR_I: case CM_ADD_R: case CM_SUB_R: case CM_ADD_I3:
	case CM_SUB_I3: case CM_MOV_I: case CM_ADD_I8: case CM_SUB_I8: case CM_AND: case CM_EOR:
	case CM_LSL_R: case CM_LSR_R: case CM_ASR_R: case CM_ADC: case CM_SBC: case CM_ROR: case CM_RSB:
	case CM_ORR: case CM_MUL: case CM_BIC: case CM_MVN:
		return 1;
	default:
		return 0;
	}
}

void cm_it_start(uint8_t *itstate, const struct cm_insn *i)
{
	*itstate = (uint8_t)(i->cond << 4 | (i->imm & 15));
}

int cm_it_cond(uint8_t itstate)
{
	return itstate & 15 ? itstate >> 4 : -1;
}

int cm_it_text_cond(uint8_t itstate)
{
	int c = cm_it_cond(itstate);
	return c >= 0 && (itstate & 7) ? c | 0x100 : c;
}

void cm_it_advance(uint8_t *itstate)
{
	if (!(*itstate & 7))
		*itstate = 0;
	else
		*itstate = (uint8_t)((*itstate & 0xE0) | ((*itstate << 1) & 0x1F));
}

/* The base cycles (docs/sim_cm.md §3; TRM table 3-1). */
static uint8_t base_cycles(const struct cm_insn *i)
{
	switch (i->op) {
	case CM_ADD_HI: case CM_MOV_HI:
		return i->rd == 15 ? 2 : 1;
	case CM_LDR_LIT: case CM_STR_R: case CM_STRH_R: case CM_STRB_R: case CM_LDRSB_R:
	case CM_LDR_R: case CM_LDRH_R: case CM_LDRB_R: case CM_LDRSH_R: case CM_STR_I:
	case CM_LDR_I: case CM_STRB_I: case CM_LDRB_I: case CM_STRH_I: case CM_LDRH_I:
	case CM_STR_SP: case CM_LDR_SP:
		return 2;
	case CM_PUSH: case CM_STM: case CM_LDM:
		return (uint8_t)(1 + popcount16(i->list));
	case CM_POP:
		return (uint8_t)(1 + popcount16(i->list) + (i->list & 0x8000 ? 2 : 0));
	case CM_B: case CM_BX: case CM_BLX:
		return 2;
	case CM_BL:
		return 3;
	case CM_MSR: case CM_MRS: case CM_DSB: case CM_DMB: case CM_ISB:
		return 3;
	case CM_WFE: case CM_WFI:
		return 2;
	case CM_BKPT: case CM_UDF: case CM_UDF_W: case CM_SVC: case CM_UNDEF:
		return 0;   /* a halt or an exception: its entry is counted (§4) */
	case CM_CBZ: case CM_CBNZ: case CM_IT:
		return 1;
	default:
		return i->op > CM_IT ? cm_base_cycles_t32(i) : 1;
	}
}

int cm_decode(uint16_t hw, uint16_t hw2, struct cm_insn *i)
{
	memset(i, 0, sizeof *i);
	i->size = 2;
	i->enc = hw;
	unsigned lo3 = hw & 7, mid3 = (hw >> 3) & 7;
	if (cm_is32(hw)) {
		i->size = 4;
		i->enc = (uint32_t)hw << 16 | hw2;
		if ((hw & 0xF800) == 0xF000 && (hw2 & 0xD000) == 0xD000) {
			uint32_t s = (hw >> 10) & 1, j1 = (hw2 >> 13) & 1, j2 = (hw2 >> 11) & 1;
			uint32_t i1 = !(j1 ^ s), i2 = !(j2 ^ s);
			uint32_t v = s << 24 | i1 << 23 | i2 << 22 | (uint32_t)(hw & 0x3FF) << 12 |
				     (uint32_t)(hw2 & 0x7FF) << 1;
			i->op = CM_BL;
			i->imm = sext(v, 25);
		} else if ((hw & 0xFFF0) == 0xF380 && (hw2 & 0xD000) == 0x8000) {
			i->op = CM_MSR;
			i->rn = hw & 15;
			i->imm = hw2 & 0xFF;
			i->cond = (hw2 >> 8) & 15;   /* the mask field */
			if (sysm_v8((unsigned)i->imm))
				i->arch = sysm_arch((unsigned)i->imm);
			i->unpred = i->cond != 8 || i->rn == 13 || i->rn == 15 ||
				    !(sysm_ok((unsigned)i->imm) || sysm_v8((unsigned)i->imm)) || (hw2 & 0x2000);
		} else if (hw == 0xF3EF && (hw2 & 0xD000) == 0x8000) {
			i->op = CM_MRS;
			i->rd = (hw2 >> 8) & 15;
			i->imm = hw2 & 0xFF;
			if (sysm_v8((unsigned)i->imm))
				i->arch = sysm_arch((unsigned)i->imm);
			i->unpred = i->rd == 13 || i->rd == 15 ||
				    !(sysm_ok((unsigned)i->imm) || sysm_v8((unsigned)i->imm));
		} else if (hw == 0xF3BF && (hw2 & 0xFF00) == 0x8F00 && ((hw2 >> 4) & 15) >= 4 &&
			   ((hw2 >> 4) & 15) <= 6) {
			static const uint8_t ops[3] = {CM_DSB, CM_DMB, CM_ISB};
			i->op = ops[((hw2 >> 4) & 15) - 4];
			i->imm = hw2 & 15;
		} else if ((hw & 0xFFF0) == 0xF7F0 && (hw2 & 0xF000) == 0xA000) {
			i->op = CM_UDF_W;
			i->imm = (hw & 15) << 12 | (hw2 & 0xFFF);
		} else {
			cm_decode_t32(hw, hw2, i);
		}
	} else {
		switch (hw >> 11) {
		case 0x00: case 0x01: case 0x02: {
			static const uint8_t ops[3] = {CM_LSL_I, CM_LSR_I, CM_ASR_I};
			i->op = ops[hw >> 11];
			i->rd = (uint8_t)lo3;
			i->rm = (uint8_t)mid3;
			i->imm = (hw >> 6) & 31;
			if (i->imm == 0 && i->op != CM_LSL_I)
				i->imm = 32;
			break;
		}
		case 0x03: {
			static const uint8_t ops[4] = {CM_ADD_R, CM_SUB_R, CM_ADD_I3, CM_SUB_I3};
			i->op = ops[(hw >> 9) & 3];
			i->rd = (uint8_t)lo3;
			i->rn = (uint8_t)mid3;
			i->rm = (hw >> 6) & 7;
			i->imm = (hw >> 6) & 7;
			break;
		}
		case 0x04: case 0x05: case 0x06: case 0x07: {
			static const uint8_t ops[4] = {CM_MOV_I, CM_CMP_I, CM_ADD_I8, CM_SUB_I8};
			i->op = ops[(hw >> 11) & 3];
			i->rd = i->rn = (hw >> 8) & 7;
			i->imm = hw & 0xFF;
			break;
		}
		case 0x08:
			if (!(hw & 0x0400)) {
				static const uint8_t ops[16] = {CM_AND, CM_EOR, CM_LSL_R, CM_LSR_R, CM_ASR_R,
								CM_ADC, CM_SBC, CM_ROR, CM_TST, CM_RSB,
								CM_CMP_R, CM_CMN, CM_ORR, CM_MUL, CM_BIC,
								CM_MVN};
				i->op = ops[(hw >> 6) & 15];
				i->rd = i->rn = (uint8_t)lo3;
				i->rm = (uint8_t)mid3;
			} else {
				unsigned op = (hw >> 8) & 3, rdn = lo3 | ((hw >> 4) & 8), rm = (hw >> 3) & 15;
				if (op == 3) {
					i->op = hw & 0x80 ? CM_BLX : CM_BX;
					i->rm = (uint8_t)rm;
					i->unpred = (hw & 7) != 0 || (i->op == CM_BLX && rm == 15);
				} else {
					static const uint8_t ops[3] = {CM_ADD_HI, CM_CMP_HI, CM_MOV_HI};
					i->op = ops[op];
					i->rd = i->rn = (uint8_t)rdn;
					i->rm = (uint8_t)rm;
					if (op == 0)
						i->unpred = rdn == 15 && rm == 15;
					else if (op == 1)
						i->unpred = (rdn < 8 && rm < 8) || rdn == 15 || rm == 15;
				}
			}
			break;
		case 0x09:
			i->op = CM_LDR_LIT;
			i->rd = (hw >> 8) & 7;
			i->imm = (hw & 0xFF) * 4;
			break;
		case 0x0A: case 0x0B: {
			static const uint8_t ops[8] = {CM_STR_R, CM_STRH_R, CM_STRB_R, CM_LDRSB_R,
						       CM_LDR_R, CM_LDRH_R, CM_LDRB_R, CM_LDRSH_R};
			i->op = ops[(hw >> 9) & 7];
			i->rd = (uint8_t)lo3;
			i->rn = (uint8_t)mid3;
			i->rm = (hw >> 6) & 7;
			break;
		}
		case 0x0C: case 0x0D: case 0x0E: case 0x0F: {
			static const uint8_t ops[4] = {CM_STR_I, CM_LDR_I, CM_STRB_I, CM_LDRB_I};
			i->op = ops[(hw >> 11) & 3];
			i->rd = (uint8_t)lo3;
			i->rn = (uint8_t)mid3;
			i->imm = ((hw >> 6) & 31) * (i->op == CM_STR_I || i->op == CM_LDR_I ? 4 : 1);
			break;
		}
		case 0x10: case 0x11:
			i->op = hw & 0x0800 ? CM_LDRH_I : CM_STRH_I;
			i->rd = (uint8_t)lo3;
			i->rn = (uint8_t)mid3;
			i->imm = ((hw >> 6) & 31) * 2;
			break;
		case 0x12: case 0x13:
			i->op = hw & 0x0800 ? CM_LDR_SP : CM_STR_SP;
			i->rd = (hw >> 8) & 7;
			i->rn = 13;
			i->imm = (hw & 0xFF) * 4;
			break;
		case 0x14: case 0x15:
			i->op = hw & 0x0800 ? CM_ADD_RSP : CM_ADR;
			i->rd = (hw >> 8) & 7;
			i->imm = (hw & 0xFF) * 4;
			break;
		case 0x16: case 0x17:
			if ((hw & 0xFF00) == 0xB000) {
				i->op = hw & 0x80 ? CM_SUB_SP : CM_ADD_SP;
				i->imm = (hw & 0x7F) * 4;
			} else if ((hw & 0xFF00) == 0xB200) {
				static const uint8_t ops[4] = {CM_SXTH, CM_SXTB, CM_UXTH, CM_UXTB};
				i->op = ops[(hw >> 6) & 3];
				i->rd = (uint8_t)lo3;
				i->rm = (uint8_t)mid3;
			} else if ((hw & 0xFE00) == 0xB400) {
				i->op = CM_PUSH;
				i->list = (uint16_t)((hw & 0xFF) | (hw & 0x100 ? 0x4000 : 0));
				i->unpred = !i->list;
			} else if ((hw & 0xFE00) == 0xBC00) {
				i->op = CM_POP;
				i->list = (uint16_t)((hw & 0xFF) | (hw & 0x100 ? 0x8000 : 0));
				i->unpred = !i->list;
			} else if ((hw & 0xFFE8) == 0xB660) {
				i->op = CM_CPS;
				i->cond = (hw >> 4) & 1;
				i->imm = hw & 7;
				if (i->imm == 1 || i->imm == 3)
					i->arch = CM_V7EM;   /* FAULTMASK */
				i->unpred = i->imm == 0 || (i->imm & 4);
			} else if ((hw & 0xFF00) == 0xBA00 && ((hw >> 6) & 3) != 2) {
				static const uint8_t ops[4] = {CM_REV, CM_REV16, CM_UNDEF, CM_REVSH};
				i->op = ops[(hw >> 6) & 3];
				i->rd = (uint8_t)lo3;
				i->rm = (uint8_t)mid3;
			} else if ((hw & 0xFF00) == 0xBE00) {
				i->op = CM_BKPT;
				i->imm = hw & 0xFF;
			} else if ((hw & 0xFF00) == 0xBF00) {
				if (hw & 15) {
					i->op = CM_IT;
					i->arch = CM_V7EM;
					i->cond = (hw >> 4) & 15;
					i->imm = hw & 15;
				} else {
					static const uint8_t ops[5] = {CM_NOP, CM_YIELD, CM_WFE, CM_WFI, CM_SEV};
					unsigned h = (hw >> 4) & 15;
					i->op = h < 5 ? ops[h] : CM_HINT;
					i->imm = (int32_t)h;
				}
			} else if ((hw & 0xF500) == 0xB100) {
				i->op = hw & 0x0800 ? CM_CBNZ : CM_CBZ;
				i->arch = CM_V7EM;
				i->rn = (uint8_t)lo3;
				i->imm = ((hw >> 9) & 1) << 6 | ((hw >> 3) & 31) << 1;
			} else {
				i->op = CM_UNDEF;
			}
			break;
		case 0x18: case 0x19:
			i->op = hw & 0x0800 ? CM_LDM : CM_STM;
			i->rn = (hw >> 8) & 7;
			i->list = hw & 0xFF;
			i->unpred = !i->list;
			if (i->op == CM_STM && (i->list & (1u << i->rn)) && (i->list & ((1u << i->rn) - 1)))
				i->unpred = 1;   /* the base stored, and not lowest */
			break;
		case 0x1A: case 0x1B: {
			unsigned c = (hw >> 8) & 15;
			i->imm = hw & 0xFF;
			if (c == 14) {
				i->op = CM_UDF;
			} else if (c == 15) {
				i->op = CM_SVC;
			} else {
				i->op = CM_BCOND;
				i->cond = (uint8_t)c;
				i->imm = sext(hw & 0xFF, 8) * 2;
			}
			break;
		}
		case 0x1C:
			i->op = CM_B;
			i->imm = sext(hw & 0x7FF, 11) * 2;
			break;
		default:
			i->op = CM_UNDEF;
			break;
		}
	}
	i->cycles = base_cycles(i);
	return i->op == CM_UNDEF ? 0 : i->size;
}

/* ---- the text (objdump's) -------------------------------------------------------- */

static const char *const reg_names[16] = {
	"r0", "r1", "r2", "r3", "r4", "r5", "r6", "r7",
	"r8", "r9", "sl", "fp", "ip", "sp", "lr", "pc",
};
static const char *const cond_names[16] = {
	"eq", "ne", "cs", "cc", "mi", "pl", "vs", "vc",
	"hi", "ls", "ge", "lt", "gt", "le", "", "",
};

/* objdump's names: r10..r12 as sl, fp, ip. */
const char *cm_reg_name(unsigned r)
{
	return reg_names[r & 15];
}

const char *cm_cond_name(unsigned c)
{
	return cond_names[c & 15];
}

/* A condition an IT block gives an instruction: objdump spells AL and the
 * UNPREDICTABLE 1111 too. */
const char *cm_it_cond_name(unsigned c)
{
	return (c & 15) == 14 ? "al" : (c & 15) == 15 ? "<und>" : cond_names[c & 15];
}

#define rn(r) cm_reg_name(r)
#define reglist cm_reglist_text
#define imm_comment cm_imm_comment
#define sysm_name cm_sysm_name

void cm_reglist_text(char *buf, size_t n, uint16_t list)
{
	size_t k = 0;
	k += (size_t)snprintf(buf + k, n - k, "{");
	int first = 1;
	for (unsigned r = 0; r < 16; r++)
		if (list & (1u << r)) {
			k += (size_t)snprintf(buf + k, n - k, "%s%s", first ? "" : ", ", rn(r));
			first = 0;
		}
	snprintf(buf + k, n - k, "}");
}

/* objdump adds the value in hex after an immediate above 32. */
void cm_imm_comment(struct cm_text *t, uint32_t v)
{
	if (v > 32)
		snprintf(t->comment, sizeof t->comment, "@ 0x%" PRIx32, v);
}

const char *cm_sysm_name(unsigned s)
{
	switch (s) {
	case 0: return "CPSR";
	case 1: return "IAPSR";
	case 2: return "EAPSR";
	case 3: return "PSR";
	case 5: return "IPSR";
	case 6: return "EPSR";
	case 7: return "IEPSR";
	case 8: return "MSP";
	case 9: return "PSP";
	case 10: return "MSPLIM";
	case 11: return "PSPLIM";
	case 16: return "PRIMASK";
	case 17: return "BASEPRI";
	case 18: return "BASEPRI_MAX";
	case 19: return "FAULTMASK";
	case 20: return "CONTROL";
	default: return "<unknown>";
	}
}

static const char *barrier_name(unsigned o)
{
	static const char *const names[16] = {
		NULL, "oshld", "oshst", "osh", NULL, "unld", "unst", "un",
		NULL, "ishld", "ishst", "ish", NULL, "ld", "st", "sy",
	};
	return names[o & 15];
}

/* The text of ARMv6-M's instructions and CBZ, CBNZ and IT, outside an IT block. */
static void text_v6(const struct cm_insn *i, uint32_t pc, struct cm_text *t)
{
	char *m = t->mnem, *o = t->ops;
	size_t mn = sizeof t->mnem, on = sizeof t->ops;
	static const char *const dp[] = {
		[CM_AND] = "ands", [CM_EOR] = "eors", [CM_LSL_R] = "lsls", [CM_LSR_R] = "lsrs",
		[CM_ASR_R] = "asrs", [CM_ADC] = "adcs", [CM_SBC] = "sbcs", [CM_ROR] = "rors",
		[CM_TST] = "tst", [CM_RSB] = "negs", [CM_CMP_R] = "cmp", [CM_CMN] = "cmn",
		[CM_ORR] = "orrs", [CM_MUL] = "muls", [CM_BIC] = "bics", [CM_MVN] = "mvns",
		[CM_STR_R] = "str", [CM_STRH_R] = "strh", [CM_STRB_R] = "strb", [CM_LDRSB_R] = "ldrsb",
		[CM_LDR_R] = "ldr", [CM_LDRH_R] = "ldrh", [CM_LDRB_R] = "ldrb", [CM_LDRSH_R] = "ldrsh",
		[CM_STR_I] = "str", [CM_LDR_I] = "ldr", [CM_STRB_I] = "strb", [CM_LDRB_I] = "ldrb",
		[CM_STRH_I] = "strh", [CM_LDRH_I] = "ldrh", [CM_STR_SP] = "str", [CM_LDR_SP] = "ldr",
		[CM_SXTH] = "sxth", [CM_SXTB] = "sxtb", [CM_UXTH] = "uxth", [CM_UXTB] = "uxtb",
		[CM_REV] = "rev", [CM_REV16] = "rev16", [CM_REVSH] = "revsh",
		[CM_LSL_I] = "lsls", [CM_LSR_I] = "lsrs", [CM_ASR_I] = "asrs",
		[CM_ADD_R] = "adds", [CM_SUB_R] = "subs", [CM_ADD_I3] = "adds", [CM_SUB_I3] = "subs",
		[CM_MOV_I] = "movs", [CM_CMP_I] = "cmp", [CM_ADD_I8] = "adds", [CM_SUB_I8] = "subs",
	};
	uint32_t target = pc + 4 + (uint32_t)i->imm;
	switch (i->op) {
	case CM_LSL_I:
		if (i->imm == 0) {
			snprintf(m, mn, "movs");
			snprintf(o, on, "%s, %s", rn(i->rd), rn(i->rm));
			break;
		}
		/* fall through */
	case CM_LSR_I: case CM_ASR_I:
		snprintf(m, mn, "%s", dp[i->op]);
		snprintf(o, on, "%s, %s, #%d", rn(i->rd), rn(i->rm), (int)i->imm);
		break;
	case CM_ADD_R: case CM_SUB_R:
		snprintf(m, mn, "%s", dp[i->op]);
		snprintf(o, on, "%s, %s, %s", rn(i->rd), rn(i->rn), rn(i->rm));
		break;
	case CM_ADD_I3: case CM_SUB_I3:
		snprintf(m, mn, "%s", dp[i->op]);
		snprintf(o, on, "%s, %s, #%d", rn(i->rd), rn(i->rn), (int)i->imm);
		break;
	case CM_MOV_I: case CM_CMP_I: case CM_ADD_I8: case CM_SUB_I8:
		snprintf(m, mn, "%s", dp[i->op]);
		snprintf(o, on, "%s, #%d", rn(i->rd), (int)i->imm);
		imm_comment(t, (uint32_t)i->imm);
		break;
	case CM_AND: case CM_EOR: case CM_LSL_R: case CM_LSR_R: case CM_ASR_R: case CM_ADC:
	case CM_SBC: case CM_ROR: case CM_TST: case CM_RSB: case CM_CMP_R: case CM_CMN:
	case CM_ORR: case CM_MUL: case CM_BIC: case CM_MVN: case CM_SXTH: case CM_SXTB:
	case CM_UXTH: case CM_UXTB: case CM_REV: case CM_REV16: case CM_REVSH:
		snprintf(m, mn, "%s", dp[i->op]);
		snprintf(o, on, "%s, %s", rn(i->rd), rn(i->rm));
		break;
	case CM_ADD_HI: case CM_CMP_HI:
		snprintf(m, mn, "%s", i->op == CM_ADD_HI ? "add" : "cmp");
		snprintf(o, on, "%s, %s", rn(i->rd), rn(i->rm));
		break;
	case CM_MOV_HI:
		if (i->rd == 8 && i->rm == 8) {
			snprintf(m, mn, "nop");
			t->tab = 1;
			snprintf(t->comment, sizeof t->comment, "\t@ (mov r8, r8)");
			break;
		}
		snprintf(m, mn, "mov");
		snprintf(o, on, "%s, %s", rn(i->rd), rn(i->rm));
		break;
	case CM_BX: case CM_BLX:
		snprintf(m, mn, "%s", i->op == CM_BX ? "bx" : "blx");
		snprintf(o, on, "%s", rn(i->rm));
		break;
	case CM_LDR_LIT:
		snprintf(m, mn, "ldr");
		snprintf(o, on, "%s, [pc, #%d]", rn(i->rd), (int)i->imm);
		snprintf(t->comment, sizeof t->comment, "@ (0x%" PRIx32 ")",
			 ((pc + 4) & ~3u) + (uint32_t)i->imm);
		break;
	case CM_STR_R: case CM_STRH_R: case CM_STRB_R: case CM_LDRSB_R: case CM_LDR_R:
	case CM_LDRH_R: case CM_LDRB_R: case CM_LDRSH_R:
		snprintf(m, mn, "%s", dp[i->op]);
		snprintf(o, on, "%s, [%s, %s]", rn(i->rd), rn(i->rn), rn(i->rm));
		break;
	case CM_STR_I: case CM_LDR_I: case CM_STRB_I: case CM_LDRB_I: case CM_STRH_I:
	case CM_LDRH_I: case CM_STR_SP: case CM_LDR_SP:
		snprintf(m, mn, "%s", dp[i->op]);
		snprintf(o, on, "%s, [%s, #%d]", rn(i->rd), rn(i->rn), (int)i->imm);
		imm_comment(t, (uint32_t)i->imm);
		break;
	case CM_ADR:
		snprintf(m, mn, "add");
		snprintf(o, on, "%s, pc, #%d", rn(i->rd), (int)i->imm);
		snprintf(t->comment, sizeof t->comment, "@ (adr %s, 0x%" PRIx32 ")", rn(i->rd),
			 ((pc + 4) & ~3u) + (uint32_t)i->imm);
		break;
	case CM_ADD_RSP:
		snprintf(m, mn, "add");
		snprintf(o, on, "%s, sp, #%d", rn(i->rd), (int)i->imm);
		imm_comment(t, (uint32_t)i->imm);
		break;
	case CM_ADD_SP: case CM_SUB_SP:
		snprintf(m, mn, "%s", i->op == CM_ADD_SP ? "add" : "sub");
		snprintf(o, on, "sp, #%d", (int)i->imm);
		imm_comment(t, (uint32_t)i->imm);
		break;
	case CM_PUSH: case CM_POP:
		snprintf(m, mn, "%s", i->op == CM_PUSH ? "push" : "pop");
		reglist(o, on, i->list);
		break;
	case CM_STM: case CM_LDM: {
		char l[48];
		reglist(l, sizeof l, i->list);
		snprintf(m, mn, "%s", i->op == CM_STM ? "stmia" : "ldmia");
		int wb = i->op == CM_STM || !(i->list & (1u << i->rn));
		snprintf(o, on, "%s%s, %s", rn(i->rn), wb ? "!" : "", l);
		break;
	}
	case CM_CPS:
		snprintf(m, mn, "cps%s", i->cond ? "id" : "ie");
		t->tab = 1;
		snprintf(o, on, "%s%s%s", i->imm & 4 ? "a" : "", i->imm & 2 ? "i" : "", i->imm & 1 ? "f" : "");
		break;
	case CM_BKPT:
		snprintf(m, mn, "bkpt");
		snprintf(o, on, "0x%04x", (unsigned)i->imm);
		break;
	case CM_NOP: case CM_YIELD: case CM_WFE: case CM_WFI: case CM_SEV:
		snprintf(m, mn, "%s", i->op == CM_NOP ? "nop" : i->op == CM_YIELD ? "yield"
			 : i->op == CM_WFE ? "wfe" : i->op == CM_WFI ? "wfi" : "sev");
		break;
	case CM_HINT:
		if (i->imm == 5) {
			snprintf(m, mn, "sevl");
		} else {
			snprintf(m, mn, "nop");
			snprintf(o, on, "{%d}", (int)i->imm);
		}
		break;
	case CM_BCOND:
		snprintf(m, mn, "b%s.n", cond_names[i->cond]);
		snprintf(o, on, "0x%" PRIx32, target);
		break;
	case CM_B:
		snprintf(m, mn, "b.n");
		snprintf(o, on, "0x%" PRIx32, target);
		break;
	case CM_BL:
		snprintf(m, mn, "bl");
		snprintf(o, on, "0x%" PRIx32, target);
		break;
	case CM_CBZ: case CM_CBNZ:
		snprintf(m, mn, "%s", i->op == CM_CBZ ? "cbz" : "cbnz");
		snprintf(o, on, "%s, 0x%" PRIx32, rn(i->rn), target);
		break;
	case CM_IT: {
		unsigned mask = (unsigned)i->imm, n = mask & 1 ? 4 : mask & 2 ? 3 : mask & 4 ? 2 : 1;
		char te[6] = "it";
		for (unsigned k = 1; k < n; k++)
			te[1 + k] = (char)(((mask >> (4 - k)) & 1) == (i->cond & 1u) ? 't' : 'e');
		te[1 + n] = '\0';
		snprintf(m, mn, "%s", te);
		snprintf(o, on, "%s", cm_it_cond_name(i->cond));
		break;
	}
	case CM_UDF:
		snprintf(m, mn, "udf");
		snprintf(o, on, "#%d", (int)i->imm);
		imm_comment(t, (uint32_t)i->imm);
		break;
	case CM_UDF_W:
		snprintf(m, mn, "udf.w");
		snprintf(o, on, "#%d", (int)i->imm);
		imm_comment(t, (uint32_t)i->imm);
		break;
	case CM_SVC:
		snprintf(m, mn, "svc");
		snprintf(o, on, "%d", (int)i->imm);
		imm_comment(t, (uint32_t)i->imm);
		break;
	case CM_MSR: {
		snprintf(m, mn, "msr");
		char name[24];
		if (i->imm == 0) {
			unsigned k = i->cond;
			snprintf(name, sizeof name, "CPSR_%s%s%s%s", k & 8 ? "f" : "", k & 4 ? "s" : "",
				 k & 2 ? "x" : "", k & 1 ? "c" : "");
		} else {
			snprintf(name, sizeof name, "%s", sysm_name((unsigned)i->imm));
		}
		snprintf(o, on, "%s, %s", name, rn(i->rn));
		break;
	}
	case CM_MRS:
		snprintf(m, mn, "mrs");
		snprintf(o, on, "%s, %s", rn(i->rd), sysm_name((unsigned)i->imm));
		break;
	case CM_DSB: case CM_DMB: {
		const char *b = barrier_name((unsigned)i->imm);
		if (i->op == CM_DSB && (i->imm == 0 || i->imm == 4)) {
			snprintf(m, mn, "%s", i->imm ? "pssbb" : "ssbb");
			break;
		}
		snprintf(m, mn, "%s", i->op == CM_DSB ? "dsb" : "dmb");
		if (b)
			snprintf(o, on, "%s", b);
		else
			snprintf(o, on, "#%d", (int)i->imm);
		break;
	}
	case CM_ISB:
		snprintf(m, mn, "isb");
		if (i->imm == 15)
			snprintf(o, on, "sy");
		else
			snprintf(o, on, "#%d", (int)i->imm);
		break;
	default: /* CM_UNDEF */
		t->tab = 1;
		if (i->size == 4)
			snprintf(t->comment, sizeof t->comment, "@ <UNDEFINED> instruction: 0x%08" PRIx32, i->enc);
		else
			snprintf(t->comment, sizeof t->comment, "@ <UNDEFINED> instruction: 0x%04" PRIx32, i->enc);
		break;
	}
}

void cm_text(const struct cm_insn *i, uint32_t pc, struct cm_text *t)
{
	cm_text_it(i, pc, -1, t);
}

void cm_text_it(const struct cm_insn *i, uint32_t pc, int itcond, struct cm_text *t)
{
	memset(t, 0, sizeof *t);
	/* 0x100: not the block's last instruction, where a branch is UNPREDICTABLE */
	int notlast = itcond >= 0 && (itcond & 0x100);
	itcond = itcond < 0 ? -1 : itcond & 0xFF;
	if (notlast && (i->op == CM_B || i->op == CM_B_W || i->op == CM_BL || i->op == CM_BX ||
			i->op == CM_BLX || i->op == CM_TBB || i->op == CM_TBH)) {
		cm_text_it(i, pc, itcond, t);
		snprintf(t->comment, sizeof t->comment, "@ unpredictable branch in IT block");
		return;
	}
	if (i->op > CM_IT && i->op < CM_VADD) {
		cm_text_t32(i, pc, itcond, t);
		return;
	}
	if (i->op >= CM_VADD) {
		cm_text_fp(i, pc, itcond, t);
		return;
	}
	text_v6(i, pc, t);
	if (i->size == 4 && i->op >= CM_NOP && i->op <= CM_HINT) {
		/* the 32-bit hints: nop.w, wfi.w, ... */
		size_t k = strlen(t->mnem);
		snprintf(t->mnem + k, sizeof t->mnem - k, ".w");
	}
	if (itcond >= 0 && (i->op == CM_IT || i->op == CM_CBZ || i->op == CM_CBNZ || i->op == CM_BCOND))
		snprintf(t->comment, sizeof t->comment, "@ unpredictable <IT:%s>",
			 cm_it_cond_name((unsigned)itcond));
	if (itcond < 0 || i->op == CM_UNDEF || i->op == CM_BKPT || i->op == CM_IT || i->op == CM_CBZ ||
	    i->op == CM_CBNZ || i->op == CM_BCOND || i->op == CM_UDF_W)
		return;
	/* inside an IT block a 16-bit instruction that sets the flags outside
	 * one does not (its S goes), and the condition joins the mnemonic
	 * before a width suffix (objdump: "addne", "bgt.n") */
	char base[16], suffix[8] = "", m[32];
	snprintf(base, sizeof base, "%.15s", t->mnem);
	char *dot = strchr(base, '.');
	if (dot) {
		snprintf(suffix, sizeof suffix, "%.7s", dot);
		*dot = '\0';
	}
	size_t n = strlen(base);
	if (cm_sets_flags_outside_it(i) && n > 1 && base[n - 1] == 's')
		base[n - 1] = '\0';
	snprintf(m, sizeof m, "%s%s%s", base, cm_it_cond_name((unsigned)itcond), suffix);
	snprintf(t->mnem, sizeof t->mnem, "%.*s", (int)sizeof t->mnem - 1, m);
}

void cm_text_line_it(const struct cm_insn *i, uint32_t pc, int itcond, char *buf, size_t n)
{
	struct cm_text t;
	cm_text_it(i, pc, itcond, &t);
	if (!t.mnem[0])
		snprintf(buf, n, "%s", t.comment);
	else
		snprintf(buf, n, "%s%s%s", t.mnem, t.ops[0] ? " " : "", t.ops);
}

void cm_text_line(const struct cm_insn *i, uint32_t pc, char *buf, size_t n)
{
	struct cm_text t;
	cm_text(i, pc, &t);
	if (!t.mnem[0])
		snprintf(buf, n, "%s", t.comment);
	else
		snprintf(buf, n, "%s%s%s", t.mnem, t.ops[0] ? " " : "", t.ops);
}
