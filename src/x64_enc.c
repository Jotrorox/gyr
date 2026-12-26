/* Table-driven x86-64 instruction encoder and disassembler (Phase 4, Task 69).
 *
 * All encodings match the canonical forms emitted by LLVM/GAS for
 * x86_64-linux-gnu (minimal REX, 2-byte VEX where valid, short accumulator
 * immediate forms, short 1-bit shift forms, minimal ModRM/SIB/disp). */

#include "x64_enc.h"

#include <stdio.h>
#include <string.h>

/* ---- Low-level byte emission helpers ---- */

static inline void put_u8(uint8_t *out, size_t *pos, uint8_t v)
{
	out[(*pos)++] = v;
}

static inline void put_u16(uint8_t *out, size_t *pos, uint16_t v)
{
	out[(*pos)++] = (uint8_t)(v & 0xffu);
	out[(*pos)++] = (uint8_t)((v >> 8) & 0xffu);
}

static inline void put_u32(uint8_t *out, size_t *pos, uint32_t v)
{
	out[(*pos)++] = (uint8_t)(v & 0xffu);
	out[(*pos)++] = (uint8_t)((v >> 8) & 0xffu);
	out[(*pos)++] = (uint8_t)((v >> 16) & 0xffu);
	out[(*pos)++] = (uint8_t)((v >> 24) & 0xffu);
}

static inline void put_u64(uint8_t *out, size_t *pos, uint64_t v)
{
	put_u32(out, pos, (uint32_t)(v & 0xffffffffu));
	put_u32(out, pos, (uint32_t)(v >> 32));
}

static inline int is_imm8(int32_t v)
{
	return v >= -128 && v <= 127;
}

static inline int valid_reg(uint8_t r)
{
	return r < 16u;
}

static inline int valid_sz(uint8_t sz)
{
	return sz == X64_SZ8 || sz == X64_SZ16 || sz == X64_SZ32 || sz == X64_SZ64;
}

static inline int scale_bits(uint8_t scale)
{
	switch (scale) {
	case 1: return 0;
	case 2: return 1;
	case 4: return 2;
	case 8: return 3;
	default: return -1;
	}
}

/* Returns REX byte (0x40..0x4F) or 0 if no REX prefix is required. */
static uint8_t make_rex(int w, int r, int x, int b, int force)
{
	uint8_t rex = (uint8_t)((w ? 8u : 0u) | (r ? 4u : 0u) | (x ? 2u : 0u) | (b ? 1u : 0u));
	if (rex || force)
		return (uint8_t)(0x40u | rex);
	return 0;
}

/* Compute REX.X and REX.B bits for a memory operand. */
static int mem_rex_bits(struct x64_mem m, int *rx, int *rb)
{
	*rx = 0;
	*rb = 0;
	if (m.rip_rel)
		return 0;
	if (m.index != X64_NO_REG) {
		if (m.index >= 16u || m.index == X64_RSP || scale_bits(m.scale) < 0)
			return -1;
		*rx = (m.index >> 3) & 1;
	}
	if (m.base != X64_NO_REG) {
		if (m.base >= 16u)
			return -1;
		*rb = (m.base >> 3) & 1;
	}
	return 0;
}

static void emit_modrm_reg(uint8_t *out, size_t *pos, uint8_t reg_field, uint8_t rm_reg)
{
	put_u8(out, pos, (uint8_t)(0xc0u | ((reg_field & 7u) << 3) | (rm_reg & 7u)));
}

static void emit_modrm_mem(uint8_t *out, size_t *pos, uint8_t reg_field, struct x64_mem m)
{
	uint8_t rf = (uint8_t)((reg_field & 7u) << 3);

	if (m.rip_rel) {
		put_u8(out, pos, (uint8_t)(0x05u | rf));
		put_u32(out, pos, (uint32_t)m.disp);
		return;
	}

	/* Absolute disp32 with no base or index: [disp32] via SIB(0,4,5) */
	if (m.base == X64_NO_REG && m.index == X64_NO_REG) {
		put_u8(out, pos, (uint8_t)(0x04u | rf));
		put_u8(out, pos, 0x25u);
		put_u32(out, pos, (uint32_t)m.disp);
		return;
	}

	/* Scaled index without base: [index*scale + disp32] */
	if (m.base == X64_NO_REG) {
		int ss = scale_bits(m.scale);
		put_u8(out, pos, (uint8_t)(0x04u | rf));
		put_u8(out, pos, (uint8_t)((ss << 6) | ((m.index & 7u) << 3) | 5u));
		put_u32(out, pos, (uint32_t)m.disp);
		return;
	}

	uint8_t base_lo = m.base & 7u;
	int need_sib = (m.index != X64_NO_REG) || (base_lo == 4u);
	uint8_t mod;
	if (m.disp == 0 && base_lo != 5u)
		mod = 0u;
	else if (is_imm8(m.disp))
		mod = 1u;
	else
		mod = 2u;

	if (need_sib) {
		int ss = (m.index != X64_NO_REG) ? scale_bits(m.scale) : 0;
		uint8_t idx_lo = (m.index != X64_NO_REG) ? (m.index & 7u) : 4u;
		put_u8(out, pos, (uint8_t)((mod << 6) | rf | 4u));
		put_u8(out, pos, (uint8_t)((ss << 6) | (idx_lo << 3) | base_lo));
	} else {
		put_u8(out, pos, (uint8_t)((mod << 6) | rf | base_lo));
	}

	if (mod == 1u)
		put_u8(out, pos, (uint8_t)(int8_t)m.disp);
	else if (mod == 2u)
		put_u32(out, pos, (uint32_t)m.disp);
}

/* Emits 2-byte (C5) or 3-byte (C4) VEX prefix. */
static void emit_vex(uint8_t *out, size_t *pos, int map, int pp, int l256, int w,
		     uint8_t reg, uint8_t nds, int rx, int rb)
{
	int R = ((reg >> 3) & 1) ^ 1;
	int X = rx ^ 1;
	int B = rb ^ 1;
	uint8_t vvvv = (uint8_t)((~nds) & 0x0fu);

	if (X == 1 && B == 1 && w == 0 && map == 1) {
		put_u8(out, pos, 0xc5u);
		put_u8(out, pos, (uint8_t)((R << 7) | (vvvv << 3) | ((l256 ? 1 : 0) << 2) | (pp & 3)));
	} else {
		put_u8(out, pos, 0xc4u);
		put_u8(out, pos, (uint8_t)((R << 7) | (X << 6) | (B << 5) | (map & 0x1f)));
		put_u8(out, pos, (uint8_t)(((w ? 1 : 0) << 7) | (vvvv << 3) | ((l256 ? 1 : 0) << 2) | (pp & 3)));
	}
}

/* ---- Register and condition-code name tables ---- */

static const char *const gpr64_names[16] = {
	"rax", "rcx", "rdx", "rbx", "rsp", "rbp", "rsi", "rdi",
	"r8",  "r9",  "r10", "r11", "r12", "r13", "r14", "r15",
};
static const char *const gpr32_names[16] = {
	"eax", "ecx", "edx", "ebx", "esp", "ebp", "esi", "edi",
	"r8d", "r9d", "r10d", "r11d", "r12d", "r13d", "r14d", "r15d",
};
static const char *const gpr16_names[16] = {
	"ax", "cx", "dx", "bx", "sp", "bp", "si", "di",
	"r8w", "r9w", "r10w", "r11w", "r12w", "r13w", "r14w", "r15w",
};
static const char *const gpr8_names[16] = {
	"al", "cl", "dl", "bl", "spl", "bpl", "sil", "dil",
	"r8b", "r9b", "r10b", "r11b", "r12b", "r13b", "r14b", "r15b",
};
static const char *const gpr8_norex_names[8] = {
	"al", "cl", "dl", "bl", "ah", "ch", "dh", "bh",
};
static const char *const cc_names[16] = {
	"o", "no", "b", "ae", "e", "ne", "be", "a",
	"s", "ns", "p", "np", "l", "ge", "le", "g",
};
static const char *const alu_names[8] = {
	"add", "or", "adc", "sbb", "and", "sub", "xor", "cmp",
};
static const char *const shift_names[8] = {
	"rol", "ror", "rcl", "rcr", "shl", "shr", "shl", "sar",
};

const char *x64_gpr_name(uint8_t reg, uint8_t sz)
{
	if (reg >= 16u)
		return "?";
	switch (sz) {
	case X64_SZ8:  return gpr8_names[reg];
	case X64_SZ16: return gpr16_names[reg];
	case X64_SZ32: return gpr32_names[reg];
	default:       return gpr64_names[reg];
	}
}

const char *x64_cc_name(enum x64_cc cc)
{
	return ((unsigned)cc < 16u) ? cc_names[cc] : "?";
}

/* ---- Integer data movement ---- */

size_t x64_mov_rr(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src)
{
	if (!out || !valid_sz(sz) || !valid_reg(dst) || !valid_reg(src))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (dst >= 4u || src >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, (src >> 3) & 1, 0, (dst >> 3) & 1, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0x88u : 0x89u);
	emit_modrm_reg(out, &n, src, dst);
	return n;
}

size_t x64_mov_ri32(uint8_t *out, uint8_t sz, uint8_t dst, int32_t imm)
{
	if (!out || !valid_sz(sz) || !valid_reg(dst))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ8) {
		uint8_t rex = make_rex(0, 0, 0, (dst >> 3) & 1, dst >= 4u);
		if (rex)
			put_u8(out, &n, rex);
		put_u8(out, &n, (uint8_t)(0xb0u + (dst & 7u)));
		put_u8(out, &n, (uint8_t)imm);
		return n;
	}
	if (sz == X64_SZ16) {
		put_u8(out, &n, 0x66u);
		uint8_t rex = make_rex(0, 0, 0, (dst >> 3) & 1, 0);
		if (rex)
			put_u8(out, &n, rex);
		put_u8(out, &n, (uint8_t)(0xb8u + (dst & 7u)));
		put_u16(out, &n, (uint16_t)imm);
		return n;
	}
	if (sz == X64_SZ32) {
		uint8_t rex = make_rex(0, 0, 0, (dst >> 3) & 1, 0);
		if (rex)
			put_u8(out, &n, rex);
		put_u8(out, &n, (uint8_t)(0xb8u + (dst & 7u)));
		put_u32(out, &n, (uint32_t)imm);
		return n;
	}
	/* 64-bit sign-extended imm32: REX.W C7 /0 id */
	put_u8(out, &n, make_rex(1, 0, 0, (dst >> 3) & 1, 0));
	put_u8(out, &n, 0xc7u);
	emit_modrm_reg(out, &n, 0, dst);
	put_u32(out, &n, (uint32_t)imm);
	return n;
}

size_t x64_mov_ri64(uint8_t *out, uint8_t dst, uint64_t imm)
{
	if (!out || !valid_reg(dst))
		return 0;
	size_t n = 0;
	put_u8(out, &n, make_rex(1, 0, 0, (dst >> 3) & 1, 0));
	put_u8(out, &n, (uint8_t)(0xb8u + (dst & 7u)));
	put_u64(out, &n, imm);
	return n;
}

size_t x64_mov_rm(uint8_t *out, uint8_t sz, uint8_t dst, struct x64_mem src)
{
	int rx, rb;
	if (!out || !valid_sz(sz) || !valid_reg(dst) || mem_rex_bits(src, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (dst >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, (dst >> 3) & 1, rx, rb, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0x8au : 0x8bu);
	emit_modrm_mem(out, &n, dst, src);
	return n;
}

size_t x64_mov_mr(uint8_t *out, uint8_t sz, struct x64_mem dst, uint8_t src)
{
	int rx, rb;
	if (!out || !valid_sz(sz) || !valid_reg(src) || mem_rex_bits(dst, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (src >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, (src >> 3) & 1, rx, rb, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0x88u : 0x89u);
	emit_modrm_mem(out, &n, src, dst);
	return n;
}

size_t x64_mov_mi(uint8_t *out, uint8_t sz, struct x64_mem dst, int32_t imm)
{
	int rx, rb;
	if (!out || !valid_sz(sz) || mem_rex_bits(dst, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(sz == X64_SZ64, 0, rx, rb, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0xc6u : 0xc7u);
	emit_modrm_mem(out, &n, 0, dst);
	if (sz == X64_SZ8)
		put_u8(out, &n, (uint8_t)imm);
	else if (sz == X64_SZ16)
		put_u16(out, &n, (uint16_t)imm);
	else
		put_u32(out, &n, (uint32_t)imm);
	return n;
}

size_t x64_movzx_rr(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst, uint8_t src)
{
	if (!out || !valid_reg(dst) || !valid_reg(src))
		return 0;
	if ((src_sz != X64_SZ8 && src_sz != X64_SZ16) ||
	    (dst_sz != X64_SZ16 && dst_sz != X64_SZ32 && dst_sz != X64_SZ64) ||
	    dst_sz <= src_sz)
		return 0;
	size_t n = 0;
	if (dst_sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (src_sz == X64_SZ8) && (src >= 4u);
	uint8_t rex = make_rex(dst_sz == X64_SZ64, (dst >> 3) & 1, 0, (src >> 3) & 1, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, src_sz == X64_SZ8 ? 0xb6u : 0xb7u);
	emit_modrm_reg(out, &n, dst, src);
	return n;
}

size_t x64_movzx_rm(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst, struct x64_mem src)
{
	int rx, rb;
	if (!out || !valid_reg(dst) || mem_rex_bits(src, &rx, &rb) < 0)
		return 0;
	if ((src_sz != X64_SZ8 && src_sz != X64_SZ16) ||
	    (dst_sz != X64_SZ16 && dst_sz != X64_SZ32 && dst_sz != X64_SZ64) ||
	    dst_sz <= src_sz)
		return 0;
	size_t n = 0;
	if (dst_sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(dst_sz == X64_SZ64, (dst >> 3) & 1, rx, rb, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, src_sz == X64_SZ8 ? 0xb6u : 0xb7u);
	emit_modrm_mem(out, &n, dst, src);
	return n;
}

size_t x64_movsx_rr(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst, uint8_t src)
{
	if (!out || !valid_reg(dst) || !valid_reg(src))
		return 0;
	if (src_sz == X64_SZ32 && dst_sz == X64_SZ64)
		return x64_movsxd_rr(out, dst, src);
	if ((src_sz != X64_SZ8 && src_sz != X64_SZ16) ||
	    (dst_sz != X64_SZ16 && dst_sz != X64_SZ32 && dst_sz != X64_SZ64) ||
	    dst_sz <= src_sz)
		return 0;
	size_t n = 0;
	if (dst_sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (src_sz == X64_SZ8) && (src >= 4u);
	uint8_t rex = make_rex(dst_sz == X64_SZ64, (dst >> 3) & 1, 0, (src >> 3) & 1, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, src_sz == X64_SZ8 ? 0xbeu : 0xbfu);
	emit_modrm_reg(out, &n, dst, src);
	return n;
}

size_t x64_movsx_rm(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst, struct x64_mem src)
{
	int rx, rb;
	if (!out || !valid_reg(dst) || mem_rex_bits(src, &rx, &rb) < 0)
		return 0;
	if (src_sz == X64_SZ32 && dst_sz == X64_SZ64)
		return x64_movsxd_rm(out, dst, src);
	if ((src_sz != X64_SZ8 && src_sz != X64_SZ16) ||
	    (dst_sz != X64_SZ16 && dst_sz != X64_SZ32 && dst_sz != X64_SZ64) ||
	    dst_sz <= src_sz)
		return 0;
	size_t n = 0;
	if (dst_sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(dst_sz == X64_SZ64, (dst >> 3) & 1, rx, rb, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, src_sz == X64_SZ8 ? 0xbeu : 0xbfu);
	emit_modrm_mem(out, &n, dst, src);
	return n;
}

size_t x64_movsxd_rr(uint8_t *out, uint8_t dst, uint8_t src)
{
	if (!out || !valid_reg(dst) || !valid_reg(src))
		return 0;
	size_t n = 0;
	put_u8(out, &n, make_rex(1, (dst >> 3) & 1, 0, (src >> 3) & 1, 0));
	put_u8(out, &n, 0x63u);
	emit_modrm_reg(out, &n, dst, src);
	return n;
}

size_t x64_movsxd_rm(uint8_t *out, uint8_t dst, struct x64_mem src)
{
	int rx, rb;
	if (!out || !valid_reg(dst) || mem_rex_bits(src, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	put_u8(out, &n, make_rex(1, (dst >> 3) & 1, rx, rb, 0));
	put_u8(out, &n, 0x63u);
	emit_modrm_mem(out, &n, dst, src);
	return n;
}

size_t x64_lea(uint8_t *out, uint8_t sz, uint8_t dst, struct x64_mem src)
{
	int rx, rb;
	if (!out || (sz != X64_SZ32 && sz != X64_SZ64) || !valid_reg(dst) ||
	    mem_rex_bits(src, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	uint8_t rex = make_rex(sz == X64_SZ64, (dst >> 3) & 1, rx, rb, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x8du);
	emit_modrm_mem(out, &n, dst, src);
	return n;
}

size_t x64_push_r(uint8_t *out, uint8_t reg)
{
	if (!out || !valid_reg(reg))
		return 0;
	size_t n = 0;
	if (reg >= 8u)
		put_u8(out, &n, 0x41u);
	put_u8(out, &n, (uint8_t)(0x50u + (reg & 7u)));
	return n;
}

size_t x64_pop_r(uint8_t *out, uint8_t reg)
{
	if (!out || !valid_reg(reg))
		return 0;
	size_t n = 0;
	if (reg >= 8u)
		put_u8(out, &n, 0x41u);
	put_u8(out, &n, (uint8_t)(0x58u + (reg & 7u)));
	return n;
}

size_t x64_push_i(uint8_t *out, int32_t imm)
{
	if (!out)
		return 0;
	size_t n = 0;
	if (is_imm8(imm)) {
		put_u8(out, &n, 0x6au);
		put_u8(out, &n, (uint8_t)(int8_t)imm);
	} else {
		put_u8(out, &n, 0x68u);
		put_u32(out, &n, (uint32_t)imm);
	}
	return n;
}

/* ---- Integer ALU, shifts, multiply/divide, bit ops, atomics ---- */

size_t x64_alu_rr(uint8_t *out, enum x64_alu op, uint8_t sz, uint8_t dst, uint8_t src)
{
	if (!out || (unsigned)op > 7u || !valid_sz(sz) || !valid_reg(dst) || !valid_reg(src))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (dst >= 4u || src >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, (src >> 3) & 1, 0, (dst >> 3) & 1, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, (uint8_t)((op << 3) | (sz == X64_SZ8 ? 0u : 1u)));
	emit_modrm_reg(out, &n, src, dst);
	return n;
}

size_t x64_alu_ri(uint8_t *out, enum x64_alu op, uint8_t sz, uint8_t dst, int32_t imm)
{
	if (!out || (unsigned)op > 7u || !valid_sz(sz) || !valid_reg(dst))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ8) {
		if (dst == X64_RAX) {
			put_u8(out, &n, (uint8_t)((op << 3) | 4u));
			put_u8(out, &n, (uint8_t)imm);
			return n;
		}
		uint8_t rex = make_rex(0, 0, 0, (dst >> 3) & 1, dst >= 4u);
		if (rex)
			put_u8(out, &n, rex);
		put_u8(out, &n, 0x80u);
		emit_modrm_reg(out, &n, (uint8_t)op, dst);
		put_u8(out, &n, (uint8_t)imm);
		return n;
	}
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	if (is_imm8(imm)) {
		uint8_t rex = make_rex(sz == X64_SZ64, 0, 0, (dst >> 3) & 1, 0);
		if (rex)
			put_u8(out, &n, rex);
		put_u8(out, &n, 0x83u);
		emit_modrm_reg(out, &n, (uint8_t)op, dst);
		put_u8(out, &n, (uint8_t)(int8_t)imm);
		return n;
	}
	if (dst == X64_RAX) {
		if (sz == X64_SZ64)
			put_u8(out, &n, 0x48u);
		put_u8(out, &n, (uint8_t)((op << 3) | 5u));
		if (sz == X64_SZ16)
			put_u16(out, &n, (uint16_t)imm);
		else
			put_u32(out, &n, (uint32_t)imm);
		return n;
	}
	uint8_t rex = make_rex(sz == X64_SZ64, 0, 0, (dst >> 3) & 1, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x81u);
	emit_modrm_reg(out, &n, (uint8_t)op, dst);
	if (sz == X64_SZ16)
		put_u16(out, &n, (uint16_t)imm);
	else
		put_u32(out, &n, (uint32_t)imm);
	return n;
}

size_t x64_alu_rm(uint8_t *out, enum x64_alu op, uint8_t sz, uint8_t dst, struct x64_mem src)
{
	int rx, rb;
	if (!out || (unsigned)op > 7u || !valid_sz(sz) || !valid_reg(dst) ||
	    mem_rex_bits(src, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (dst >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, (dst >> 3) & 1, rx, rb, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, (uint8_t)((op << 3) | (sz == X64_SZ8 ? 2u : 3u)));
	emit_modrm_mem(out, &n, dst, src);
	return n;
}

size_t x64_alu_mr(uint8_t *out, enum x64_alu op, uint8_t sz, struct x64_mem dst, uint8_t src)
{
	int rx, rb;
	if (!out || (unsigned)op > 7u || !valid_sz(sz) || !valid_reg(src) ||
	    mem_rex_bits(dst, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (src >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, (src >> 3) & 1, rx, rb, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, (uint8_t)((op << 3) | (sz == X64_SZ8 ? 0u : 1u)));
	emit_modrm_mem(out, &n, src, dst);
	return n;
}

size_t x64_alu_mi(uint8_t *out, enum x64_alu op, uint8_t sz, struct x64_mem dst, int32_t imm)
{
	int rx, rb;
	if (!out || (unsigned)op > 7u || !valid_sz(sz) || mem_rex_bits(dst, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(sz == X64_SZ64, 0, rx, rb, 0);
	if (rex)
		put_u8(out, &n, rex);
	if (sz == X64_SZ8) {
		put_u8(out, &n, 0x80u);
		emit_modrm_mem(out, &n, (uint8_t)op, dst);
		put_u8(out, &n, (uint8_t)imm);
		return n;
	}
	if (is_imm8(imm)) {
		put_u8(out, &n, 0x83u);
		emit_modrm_mem(out, &n, (uint8_t)op, dst);
		put_u8(out, &n, (uint8_t)(int8_t)imm);
		return n;
	}
	put_u8(out, &n, 0x81u);
	emit_modrm_mem(out, &n, (uint8_t)op, dst);
	if (sz == X64_SZ16)
		put_u16(out, &n, (uint16_t)imm);
	else
		put_u32(out, &n, (uint32_t)imm);
	return n;
}

size_t x64_test_rr(uint8_t *out, uint8_t sz, uint8_t a, uint8_t b)
{
	if (!out || !valid_sz(sz) || !valid_reg(a) || !valid_reg(b))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (a >= 4u || b >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, (b >> 3) & 1, 0, (a >> 3) & 1, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0x84u : 0x85u);
	emit_modrm_reg(out, &n, b, a);
	return n;
}

size_t x64_test_ri(uint8_t *out, uint8_t sz, uint8_t a, int32_t imm)
{
	if (!out || !valid_sz(sz) || !valid_reg(a))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	if (a == X64_RAX) {
		if (sz == X64_SZ64)
			put_u8(out, &n, 0x48u);
		put_u8(out, &n, sz == X64_SZ8 ? 0xa8u : 0xa9u);
		if (sz == X64_SZ8)
			put_u8(out, &n, (uint8_t)imm);
		else if (sz == X64_SZ16)
			put_u16(out, &n, (uint16_t)imm);
		else
			put_u32(out, &n, (uint32_t)imm);
		return n;
	}
	int force = (sz == X64_SZ8) && (a >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, 0, 0, (a >> 3) & 1, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0xf6u : 0xf7u);
	emit_modrm_reg(out, &n, 0, a);
	if (sz == X64_SZ8)
		put_u8(out, &n, (uint8_t)imm);
	else if (sz == X64_SZ16)
		put_u16(out, &n, (uint16_t)imm);
	else
		put_u32(out, &n, (uint32_t)imm);
	return n;
}

size_t x64_test_mi(uint8_t *out, uint8_t sz, struct x64_mem a, int32_t imm)
{
	int rx, rb;
	if (!out || !valid_sz(sz) || mem_rex_bits(a, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(sz == X64_SZ64, 0, rx, rb, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0xf6u : 0xf7u);
	emit_modrm_mem(out, &n, 0, a);
	if (sz == X64_SZ8)
		put_u8(out, &n, (uint8_t)imm);
	else if (sz == X64_SZ16)
		put_u16(out, &n, (uint16_t)imm);
	else
		put_u32(out, &n, (uint32_t)imm);
	return n;
}

size_t x64_unary_r(uint8_t *out, enum x64_unary op, uint8_t sz, uint8_t reg)
{
	if (!out || (unsigned)op < 2u || (unsigned)op > 7u || !valid_sz(sz) || !valid_reg(reg))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (reg >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, 0, 0, (reg >> 3) & 1, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0xf6u : 0xf7u);
	emit_modrm_reg(out, &n, (uint8_t)op, reg);
	return n;
}

size_t x64_unary_m(uint8_t *out, enum x64_unary op, uint8_t sz, struct x64_mem m)
{
	int rx, rb;
	if (!out || (unsigned)op < 2u || (unsigned)op > 7u || !valid_sz(sz) ||
	    mem_rex_bits(m, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(sz == X64_SZ64, 0, rx, rb, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0xf6u : 0xf7u);
	emit_modrm_mem(out, &n, (uint8_t)op, m);
	return n;
}

size_t x64_imul_rr(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src)
{
	if (!out || (sz != X64_SZ16 && sz != X64_SZ32 && sz != X64_SZ64) ||
	    !valid_reg(dst) || !valid_reg(src))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(sz == X64_SZ64, (dst >> 3) & 1, 0, (src >> 3) & 1, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, 0xafu);
	emit_modrm_reg(out, &n, dst, src);
	return n;
}

size_t x64_imul_rm(uint8_t *out, uint8_t sz, uint8_t dst, struct x64_mem src)
{
	int rx, rb;
	if (!out || (sz != X64_SZ16 && sz != X64_SZ32 && sz != X64_SZ64) ||
	    !valid_reg(dst) || mem_rex_bits(src, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(sz == X64_SZ64, (dst >> 3) & 1, rx, rb, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, 0xafu);
	emit_modrm_mem(out, &n, dst, src);
	return n;
}

size_t x64_imul_rri(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src, int32_t imm)
{
	if (!out || (sz != X64_SZ16 && sz != X64_SZ32 && sz != X64_SZ64) ||
	    !valid_reg(dst) || !valid_reg(src))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(sz == X64_SZ64, (dst >> 3) & 1, 0, (src >> 3) & 1, 0);
	if (rex)
		put_u8(out, &n, rex);
	if (is_imm8(imm)) {
		put_u8(out, &n, 0x6bu);
		emit_modrm_reg(out, &n, dst, src);
		put_u8(out, &n, (uint8_t)(int8_t)imm);
	} else {
		put_u8(out, &n, 0x69u);
		emit_modrm_reg(out, &n, dst, src);
		if (sz == X64_SZ16)
			put_u16(out, &n, (uint16_t)imm);
		else
			put_u32(out, &n, (uint32_t)imm);
	}
	return n;
}

size_t x64_cdq(uint8_t *out)
{
	if (!out)
		return 0;
	out[0] = 0x99u;
	return 1;
}

size_t x64_cqo(uint8_t *out)
{
	if (!out)
		return 0;
	out[0] = 0x48u;
	out[1] = 0x99u;
	return 2;
}

size_t x64_shift_ri(uint8_t *out, enum x64_shift op, uint8_t sz, uint8_t dst, uint8_t imm8)
{
	if (!out || !valid_sz(sz) || !valid_reg(dst))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (dst >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, 0, 0, (dst >> 3) & 1, force);
	if (rex)
		put_u8(out, &n, rex);
	if (imm8 == 1u) {
		put_u8(out, &n, sz == X64_SZ8 ? 0xd0u : 0xd1u);
		emit_modrm_reg(out, &n, (uint8_t)op, dst);
	} else {
		put_u8(out, &n, sz == X64_SZ8 ? 0xc0u : 0xc1u);
		emit_modrm_reg(out, &n, (uint8_t)op, dst);
		put_u8(out, &n, imm8);
	}
	return n;
}

size_t x64_shift_rcl(uint8_t *out, enum x64_shift op, uint8_t sz, uint8_t dst)
{
	if (!out || !valid_sz(sz) || !valid_reg(dst))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (dst >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, 0, 0, (dst >> 3) & 1, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0xd2u : 0xd3u);
	emit_modrm_reg(out, &n, (uint8_t)op, dst);
	return n;
}

size_t x64_bt_rr(uint8_t *out, enum x64_bt op, uint8_t sz, uint8_t dst, uint8_t bit_reg)
{
	if (!out || (sz != X64_SZ16 && sz != X64_SZ32 && sz != X64_SZ64) ||
	    !valid_reg(dst) || !valid_reg(bit_reg))
		return 0;
	uint8_t opc;
	switch (op) {
	case X64_BT_BT:  opc = 0xa3u; break;
	case X64_BT_BTS: opc = 0xabu; break;
	case X64_BT_BTR: opc = 0xb3u; break;
	case X64_BT_BTC: opc = 0xbbu; break;
	default: return 0;
	}
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(sz == X64_SZ64, (bit_reg >> 3) & 1, 0, (dst >> 3) & 1, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, opc);
	emit_modrm_reg(out, &n, bit_reg, dst);
	return n;
}

size_t x64_bt_ri(uint8_t *out, enum x64_bt op, uint8_t sz, uint8_t dst, uint8_t imm8)
{
	if (!out || (sz != X64_SZ16 && sz != X64_SZ32 && sz != X64_SZ64) ||
	    !valid_reg(dst) || (unsigned)op < 4u || (unsigned)op > 7u)
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(sz == X64_SZ64, 0, 0, (dst >> 3) & 1, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, 0xbau);
	emit_modrm_reg(out, &n, (uint8_t)op, dst);
	put_u8(out, &n, imm8);
	return n;
}

size_t x64_bswap(uint8_t *out, uint8_t sz, uint8_t reg)
{
	if (!out || (sz != X64_SZ32 && sz != X64_SZ64) || !valid_reg(reg))
		return 0;
	size_t n = 0;
	uint8_t rex = make_rex(sz == X64_SZ64, 0, 0, (reg >> 3) & 1, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, (uint8_t)(0xc8u + (reg & 7u)));
	return n;
}

static size_t enc_f3_0f_rr(uint8_t *out, uint8_t opc, uint8_t sz, uint8_t dst, uint8_t src)
{
	if (!out || (sz != X64_SZ16 && sz != X64_SZ32 && sz != X64_SZ64) ||
	    !valid_reg(dst) || !valid_reg(src))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	put_u8(out, &n, 0xf3u);
	uint8_t rex = make_rex(sz == X64_SZ64, (dst >> 3) & 1, 0, (src >> 3) & 1, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, opc);
	emit_modrm_reg(out, &n, dst, src);
	return n;
}

size_t x64_lzcnt_rr(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src)
{
	return enc_f3_0f_rr(out, 0xbdu, sz, dst, src);
}

size_t x64_tzcnt_rr(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src)
{
	return enc_f3_0f_rr(out, 0xbcu, sz, dst, src);
}

size_t x64_popcnt_rr(uint8_t *out, uint8_t sz, uint8_t dst, uint8_t src)
{
	return enc_f3_0f_rr(out, 0xb8u, sz, dst, src);
}

size_t x64_cmovcc_rr(uint8_t *out, enum x64_cc cc, uint8_t sz, uint8_t dst, uint8_t src)
{
	if (!out || (unsigned)cc >= 16u ||
	    (sz != X64_SZ16 && sz != X64_SZ32 && sz != X64_SZ64) ||
	    !valid_reg(dst) || !valid_reg(src))
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	uint8_t rex = make_rex(sz == X64_SZ64, (dst >> 3) & 1, 0, (src >> 3) & 1, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, (uint8_t)(0x40u + (cc & 0x0fu)));
	emit_modrm_reg(out, &n, dst, src);
	return n;
}

size_t x64_setcc_r(uint8_t *out, enum x64_cc cc, uint8_t dst)
{
	if (!out || (unsigned)cc >= 16u || !valid_reg(dst))
		return 0;
	size_t n = 0;
	uint8_t rex = make_rex(0, 0, 0, (dst >> 3) & 1, dst >= 4u);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, (uint8_t)(0x90u + (cc & 0x0fu)));
	emit_modrm_reg(out, &n, 0, dst);
	return n;
}

size_t x64_xchg_rr(uint8_t *out, uint8_t sz, uint8_t a, uint8_t b)
{
	if (!out || !valid_sz(sz) || !valid_reg(a) || !valid_reg(b))
		return 0;
	size_t n = 0;
	if (sz != X64_SZ8 && (a == X64_RAX || b == X64_RAX)) {
		uint8_t other = (a == X64_RAX) ? b : a;
		if (other == X64_RAX && sz != X64_SZ16) {
			/* xchg eax, eax / xchg rax, rax -> canonical 0x90 nop */
			put_u8(out, &n, 0x90u);
			return n;
		}
		if (sz == X64_SZ16)
			put_u8(out, &n, 0x66u);
		uint8_t rex = make_rex(sz == X64_SZ64, 0, 0, (other >> 3) & 1, 0);
		if (rex)
			put_u8(out, &n, rex);
		put_u8(out, &n, (uint8_t)(0x90u + (other & 7u)));
		return n;
	}
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (a >= 4u || b >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, (a >> 3) & 1, 0, (b >> 3) & 1, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0x86u : 0x87u);
	emit_modrm_reg(out, &n, a, b);
	return n;
}

size_t x64_xchg_mr(uint8_t *out, uint8_t sz, struct x64_mem dst, uint8_t src)
{
	int rx, rb;
	if (!out || !valid_sz(sz) || !valid_reg(src) || mem_rex_bits(dst, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (src >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, (src >> 3) & 1, rx, rb, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, sz == X64_SZ8 ? 0x86u : 0x87u);
	emit_modrm_mem(out, &n, src, dst);
	return n;
}

size_t x64_lock_cmpxchg(uint8_t *out, uint8_t sz, struct x64_mem dst, uint8_t src)
{
	int rx, rb;
	if (!out || !valid_sz(sz) || !valid_reg(src) || mem_rex_bits(dst, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	put_u8(out, &n, 0xf0u);
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (src >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, (src >> 3) & 1, rx, rb, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, sz == X64_SZ8 ? 0xb0u : 0xb1u);
	emit_modrm_mem(out, &n, src, dst);
	return n;
}

size_t x64_lock_xadd(uint8_t *out, uint8_t sz, struct x64_mem dst, uint8_t src)
{
	int rx, rb;
	if (!out || !valid_sz(sz) || !valid_reg(src) || mem_rex_bits(dst, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	put_u8(out, &n, 0xf0u);
	if (sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	int force = (sz == X64_SZ8) && (src >= 4u);
	uint8_t rex = make_rex(sz == X64_SZ64, (src >> 3) & 1, rx, rb, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, sz == X64_SZ8 ? 0xc0u : 0xc1u);
	emit_modrm_mem(out, &n, src, dst);
	return n;
}

size_t x64_fence(uint8_t *out, enum x64_fence kind)
{
	if (!out)
		return 0;
	uint8_t modrm;
	switch (kind) {
	case X64_LFENCE: modrm = 0xe8u; break;
	case X64_MFENCE: modrm = 0xf0u; break;
	case X64_SFENCE: modrm = 0xf8u; break;
	default: return 0;
	}
	out[0] = 0x0fu;
	out[1] = 0xaeu;
	out[2] = modrm;
	return 3;
}

/* ---- Control flow & system ---- */

size_t x64_jmp_rel32(uint8_t *out, int32_t rel32)
{
	if (!out)
		return 0;
	size_t n = 0;
	put_u8(out, &n, 0xe9u);
	put_u32(out, &n, (uint32_t)rel32);
	return n;
}

size_t x64_jmp_rel8(uint8_t *out, int8_t rel8)
{
	if (!out)
		return 0;
	out[0] = 0xebu;
	out[1] = (uint8_t)rel8;
	return 2;
}

size_t x64_jcc_rel32(uint8_t *out, enum x64_cc cc, int32_t rel32)
{
	if (!out || (unsigned)cc >= 16u)
		return 0;
	size_t n = 0;
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, (uint8_t)(0x80u + (cc & 0x0fu)));
	put_u32(out, &n, (uint32_t)rel32);
	return n;
}

size_t x64_jcc_rel8(uint8_t *out, enum x64_cc cc, int8_t rel8)
{
	if (!out || (unsigned)cc >= 16u)
		return 0;
	out[0] = (uint8_t)(0x70u + (cc & 0x0fu));
	out[1] = (uint8_t)rel8;
	return 2;
}

size_t x64_call_rel32(uint8_t *out, int32_t rel32)
{
	if (!out)
		return 0;
	size_t n = 0;
	put_u8(out, &n, 0xe8u);
	put_u32(out, &n, (uint32_t)rel32);
	return n;
}

size_t x64_call_r(uint8_t *out, uint8_t reg)
{
	if (!out || !valid_reg(reg))
		return 0;
	size_t n = 0;
	if (reg >= 8u)
		put_u8(out, &n, 0x41u);
	put_u8(out, &n, 0xffu);
	emit_modrm_reg(out, &n, 2, reg);
	return n;
}

size_t x64_call_m(uint8_t *out, struct x64_mem target)
{
	int rx, rb;
	if (!out || mem_rex_bits(target, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	uint8_t rex = make_rex(0, 0, rx, rb, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0xffu);
	emit_modrm_mem(out, &n, 2, target);
	return n;
}

size_t x64_jmp_r(uint8_t *out, uint8_t reg)
{
	if (!out || !valid_reg(reg))
		return 0;
	size_t n = 0;
	if (reg >= 8u)
		put_u8(out, &n, 0x41u);
	put_u8(out, &n, 0xffu);
	emit_modrm_reg(out, &n, 4, reg);
	return n;
}

size_t x64_jmp_m(uint8_t *out, struct x64_mem target)
{
	int rx, rb;
	if (!out || mem_rex_bits(target, &rx, &rb) < 0)
		return 0;
	size_t n = 0;
	uint8_t rex = make_rex(0, 0, rx, rb, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0xffu);
	emit_modrm_mem(out, &n, 4, target);
	return n;
}

size_t x64_ret(uint8_t *out)     { if (!out) return 0; out[0] = 0xc3u; return 1; }
size_t x64_syscall(uint8_t *out) { if (!out) return 0; out[0] = 0x0fu; out[1] = 0x05u; return 2; }
size_t x64_ud2(uint8_t *out)     { if (!out) return 0; out[0] = 0x0fu; out[1] = 0x0bu; return 2; }
size_t x64_int3(uint8_t *out)    { if (!out) return 0; out[0] = 0xccu; return 1; }
size_t x64_nop(uint8_t *out)     { if (!out) return 0; out[0] = 0x90u; return 1; }
size_t x64_rdtsc(uint8_t *out)   { if (!out) return 0; out[0] = 0x0fu; out[1] = 0x31u; return 2; }
size_t x64_cpuid(uint8_t *out)   { if (!out) return 0; out[0] = 0x0fu; out[1] = 0xa2u; return 2; }
size_t x64_pause(uint8_t *out)   { if (!out) return 0; out[0] = 0xf3u; out[1] = 0x90u; return 2; }

/* ---- SSE2 / SSE4.2 descriptor table ---- */

struct sse_desc {
	const char *name;
	uint8_t pfx;       /* 0x00, 0x66, 0xF2, 0xF3 */
	uint8_t map;       /* 1 = 0F, 2 = 0F 38 */
	uint8_t opc;       /* load / reg-reg opcode */
	uint8_t store_opc; /* store opcode (0 if no store form) */
};

static const struct sse_desc sse_tab[X64_SSE__COUNT] = {
	[X64_SSE_MOVSS]    = { "movss",    0xf3, 1, 0x10, 0x11 },
	[X64_SSE_MOVSD]    = { "movsd",    0xf2, 1, 0x10, 0x11 },
	[X64_SSE_ADDSS]    = { "addss",    0xf3, 1, 0x58, 0x00 },
	[X64_SSE_ADDSD]    = { "addsd",    0xf2, 1, 0x58, 0x00 },
	[X64_SSE_SUBSS]    = { "subss",    0xf3, 1, 0x5c, 0x00 },
	[X64_SSE_SUBSD]    = { "subsd",    0xf2, 1, 0x5c, 0x00 },
	[X64_SSE_MULSS]    = { "mulss",    0xf3, 1, 0x59, 0x00 },
	[X64_SSE_MULSD]    = { "mulsd",    0xf2, 1, 0x59, 0x00 },
	[X64_SSE_DIVSS]    = { "divss",    0xf3, 1, 0x5e, 0x00 },
	[X64_SSE_DIVSD]    = { "divsd",    0xf2, 1, 0x5e, 0x00 },
	[X64_SSE_SQRTSS]   = { "sqrtss",   0xf3, 1, 0x51, 0x00 },
	[X64_SSE_SQRTSD]   = { "sqrtsd",   0xf2, 1, 0x51, 0x00 },
	[X64_SSE_MINSS]    = { "minss",    0xf3, 1, 0x5d, 0x00 },
	[X64_SSE_MINSD]    = { "minsd",    0xf2, 1, 0x5d, 0x00 },
	[X64_SSE_MAXSS]    = { "maxss",    0xf3, 1, 0x5f, 0x00 },
	[X64_SSE_MAXSD]    = { "maxsd",    0xf2, 1, 0x5f, 0x00 },
	[X64_SSE_UCOMISS]  = { "ucomiss",  0x00, 1, 0x2e, 0x00 },
	[X64_SSE_UCOMISD]  = { "ucomisd",  0x66, 1, 0x2e, 0x00 },
	[X64_SSE_CVTSS2SD] = { "cvtss2sd", 0xf3, 1, 0x5a, 0x00 },
	[X64_SSE_CVTSD2SS] = { "cvtsd2ss", 0xf2, 1, 0x5a, 0x00 },
	[X64_SSE_XORPS]    = { "xorps",    0x00, 1, 0x57, 0x00 },
	[X64_SSE_XORPD]    = { "xorpd",    0x66, 1, 0x57, 0x00 },
	[X64_SSE_MOVDQU]   = { "movdqu",   0xf3, 1, 0x6f, 0x7f },
	[X64_SSE_MOVDQA]   = { "movdqa",   0x66, 1, 0x6f, 0x7f },
	[X64_SSE_MOVUPS]   = { "movups",   0x00, 1, 0x10, 0x11 },
	[X64_SSE_MOVAPS]   = { "movaps",   0x00, 1, 0x28, 0x29 },
	[X64_SSE_PADDB]    = { "paddb",    0x66, 1, 0xfc, 0x00 },
	[X64_SSE_PADDW]    = { "paddw",    0x66, 1, 0xfd, 0x00 },
	[X64_SSE_PADDD]    = { "paddd",    0x66, 1, 0xfe, 0x00 },
	[X64_SSE_PADDQ]    = { "paddq",    0x66, 1, 0xd4, 0x00 },
	[X64_SSE_PSUBB]    = { "psubb",    0x66, 1, 0xf8, 0x00 },
	[X64_SSE_PSUBW]    = { "psubw",    0x66, 1, 0xf9, 0x00 },
	[X64_SSE_PSUBD]    = { "psubd",    0x66, 1, 0xfa, 0x00 },
	[X64_SSE_PSUBQ]    = { "psubq",    0x66, 1, 0xfb, 0x00 },
	[X64_SSE_PMULLW]   = { "pmullw",   0x66, 1, 0xd5, 0x00 },
	[X64_SSE_PAND]     = { "pand",     0x66, 1, 0xdb, 0x00 },
	[X64_SSE_POR]      = { "por",      0x66, 1, 0xeb, 0x00 },
	[X64_SSE_PXOR]     = { "pxor",     0x66, 1, 0xef, 0x00 },
	[X64_SSE_PANDN]    = { "pandn",    0x66, 1, 0xdf, 0x00 },
	[X64_SSE_PCMPEQB]  = { "pcmpeqb",  0x66, 1, 0x74, 0x00 },
	[X64_SSE_PCMPEQW]  = { "pcmpeqw",  0x66, 1, 0x75, 0x00 },
	[X64_SSE_PCMPEQD]  = { "pcmpeqd",  0x66, 1, 0x76, 0x00 },
	[X64_SSE_PCMPGTB]  = { "pcmpgtb",  0x66, 1, 0x64, 0x00 },
	[X64_SSE_PCMPGTW]  = { "pcmpgtw",  0x66, 1, 0x65, 0x00 },
	[X64_SSE_PCMPGTD]  = { "pcmpgtd",  0x66, 1, 0x66, 0x00 },
	[X64_SSE_ADDPS]    = { "addps",    0x00, 1, 0x58, 0x00 },
	[X64_SSE_SUBPS]    = { "subps",    0x00, 1, 0x5c, 0x00 },
	[X64_SSE_MULPS]    = { "mulps",    0x00, 1, 0x59, 0x00 },
	[X64_SSE_DIVPS]    = { "divps",    0x00, 1, 0x5e, 0x00 },
	[X64_SSE_ADDPD]    = { "addpd",    0x66, 1, 0x58, 0x00 },
	[X64_SSE_SUBPD]    = { "subpd",    0x66, 1, 0x5c, 0x00 },
	[X64_SSE_MULPD]    = { "mulpd",    0x66, 1, 0x59, 0x00 },
	[X64_SSE_DIVPD]    = { "divpd",    0x66, 1, 0x5e, 0x00 },
	[X64_SSE_MINPS]    = { "minps",    0x00, 1, 0x5d, 0x00 },
	[X64_SSE_MAXPS]    = { "maxps",    0x00, 1, 0x5f, 0x00 },
	[X64_SSE_BLENDVPS] = { "blendvps", 0x66, 2, 0x14, 0x00 },
	[X64_SSE_PBLENDVB] = { "pblendvb", 0x66, 2, 0x10, 0x00 },
	[X64_SSE_AESIMC] = { "aesimc", 0x66, 2, 0xdb, 0x00 },
	[X64_SSE_AESENC] = { "aesenc", 0x66, 2, 0xdc, 0x00 },
	[X64_SSE_AESENCLAST] = { "aesenclast", 0x66, 2, 0xdd, 0x00 },
	[X64_SSE_AESDEC] = { "aesdec", 0x66, 2, 0xde, 0x00 },
	[X64_SSE_AESDECLAST] = { "aesdeclast", 0x66, 2, 0xdf, 0x00 },
	[X64_SSE_PMULLD]   = { "pmulld",   0x66, 2, 0x40, 0x00 },
	[X64_SSE_PMINSB]   = { "pminsb",   0x66, 2, 0x38, 0x00 },
	[X64_SSE_PMINSD]   = { "pminsd",   0x66, 2, 0x39, 0x00 },
	[X64_SSE_PMINUW]   = { "pminuw",   0x66, 2, 0x3a, 0x00 },
	[X64_SSE_PMINUD]   = { "pminud",   0x66, 2, 0x3b, 0x00 },
	[X64_SSE_PMAXSB]   = { "pmaxsb",   0x66, 2, 0x3c, 0x00 },
	[X64_SSE_PMAXSD]   = { "pmaxsd",   0x66, 2, 0x3d, 0x00 },
	[X64_SSE_PMAXUW]   = { "pmaxuw",   0x66, 2, 0x3e, 0x00 },
	[X64_SSE_PMAXUD]   = { "pmaxud",   0x66, 2, 0x3f, 0x00 },
	[X64_SSE_PCMPEQQ]  = { "pcmpeqq",  0x66, 2, 0x29, 0x00 },
	[X64_SSE_PCMPGTQ]  = { "pcmpgtq",  0x66, 2, 0x37, 0x00 },
	[X64_SSE_PSADBW]   = { "psadbw",   0x66, 1, 0xf6, 0x00 },
	[X64_SSE_PUNPCKLBW] = { "punpcklbw", 0x66, 1, 0x60, 0x00 },
	[X64_SSE_PUNPCKLWD] = { "punpcklwd", 0x66, 1, 0x61, 0x00 },
	[X64_SSE_PUNPCKLQDQ] = { "punpcklqdq", 0x66, 1, 0x6c, 0x00 },
	[X64_SSE_PMINUB]   = { "pminub",   0x66, 1, 0xda, 0x00 },
	[X64_SSE_PMAXUB]   = { "pmaxub",   0x66, 1, 0xde, 0x00 },
	[X64_SSE_PMINSW]   = { "pminsw",   0x66, 1, 0xea, 0x00 },
	[X64_SSE_PMAXSW]   = { "pmaxsw",   0x66, 1, 0xee, 0x00 },
	[X64_SSE_PSLLW_X]  = { "psllw",    0x66, 1, 0xf1, 0x00 },
	[X64_SSE_PSLLD_X]  = { "pslld",    0x66, 1, 0xf2, 0x00 },
	[X64_SSE_PSLLQ_X]  = { "psllq",    0x66, 1, 0xf3, 0x00 },
	[X64_SSE_PSRLW_X]  = { "psrlw",    0x66, 1, 0xd1, 0x00 },
	[X64_SSE_PSRLD_X]  = { "psrld",    0x66, 1, 0xd2, 0x00 },
	[X64_SSE_PSRLQ_X]  = { "psrlq",    0x66, 1, 0xd3, 0x00 },
	[X64_SSE_PSRAW_X]  = { "psraw",    0x66, 1, 0xe1, 0x00 },
	[X64_SSE_PSRAD_X]  = { "psrad",    0x66, 1, 0xe2, 0x00 },
	[X64_SSE_MINPD]    = { "minpd",    0x66, 1, 0x5d, 0x00 },
	[X64_SSE_MAXPD]    = { "maxpd",    0x66, 1, 0x5f, 0x00 },
	[X64_SSE_PUNPCKHBW] = { "punpckhbw", 0x66, 1, 0x68, 0x00 },
	[X64_SSE_PUNPCKHWD] = { "punpckhwd", 0x66, 1, 0x69, 0x00 },
	[X64_SSE_PUNPCKLDQ] = { "punpckldq", 0x66, 1, 0x62, 0x00 },
	[X64_SSE_PUNPCKHDQ] = { "punpckhdq", 0x66, 1, 0x6a, 0x00 },
	[X64_SSE_PACKUSWB] = { "packuswb", 0x66, 1, 0x67, 0x00 },
	[X64_SSE_PACKSSDW] = { "packssdw", 0x66, 1, 0x6b, 0x00 },
};

static size_t emit_sse_hdr(uint8_t *out, uint8_t pfx, uint8_t map, uint8_t opc,
			   uint8_t rex)
{
	size_t n = 0;
	if (pfx)
		put_u8(out, &n, pfx);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	if (map == 2u)
		put_u8(out, &n, 0x38u);
	else if (map == 3u)
		put_u8(out, &n, 0x3au);
	put_u8(out, &n, opc);
	return n;
}

size_t x64_sse_rr(uint8_t *out, enum x64_sse_op op, uint8_t dst, uint8_t src)
{
	if (!out || (unsigned)op >= X64_SSE__COUNT || !valid_reg(dst) || !valid_reg(src))
		return 0;
	const struct sse_desc *d = &sse_tab[op];
	uint8_t rex = make_rex(0, (dst >> 3) & 1, 0, (src >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, d->pfx, d->map, d->opc, rex);
	emit_modrm_reg(out, &n, dst, src);
	return n;
}

size_t x64_sse_rm(uint8_t *out, enum x64_sse_op op, uint8_t dst, struct x64_mem src)
{
	int rx, rb;
	if (!out || (unsigned)op >= X64_SSE__COUNT || !valid_reg(dst) ||
	    mem_rex_bits(src, &rx, &rb) < 0)
		return 0;
	const struct sse_desc *d = &sse_tab[op];
	uint8_t rex = make_rex(0, (dst >> 3) & 1, rx, rb, 0);
	size_t n = emit_sse_hdr(out, d->pfx, d->map, d->opc, rex);
	emit_modrm_mem(out, &n, dst, src);
	return n;
}

size_t x64_sse_mr(uint8_t *out, enum x64_sse_op op, struct x64_mem dst, uint8_t src)
{
	int rx, rb;
	if (!out || (unsigned)op >= X64_SSE__COUNT || !valid_reg(src) ||
	    mem_rex_bits(dst, &rx, &rb) < 0)
		return 0;
	const struct sse_desc *d = &sse_tab[op];
	if (!d->store_opc)
		return 0;
	uint8_t rex = make_rex(0, (src >> 3) & 1, rx, rb, 0);
	size_t n = emit_sse_hdr(out, d->pfx, d->map, d->store_opc, rex);
	emit_modrm_mem(out, &n, src, dst);
	return n;
}

size_t x64_movd_xr(uint8_t *out, uint8_t sz, uint8_t dst_xmm, uint8_t src_gpr)
{
	if (!out || (sz != X64_SZ32 && sz != X64_SZ64) ||
	    !valid_reg(dst_xmm) || !valid_reg(src_gpr))
		return 0;
	uint8_t rex = make_rex(sz == X64_SZ64, (dst_xmm >> 3) & 1, 0, (src_gpr >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0x66u, 1u, 0x6eu, rex);
	emit_modrm_reg(out, &n, dst_xmm, src_gpr);
	return n;
}

size_t x64_movd_rx(uint8_t *out, uint8_t sz, uint8_t dst_gpr, uint8_t src_xmm)
{
	if (!out || (sz != X64_SZ32 && sz != X64_SZ64) ||
	    !valid_reg(dst_gpr) || !valid_reg(src_xmm))
		return 0;
	uint8_t rex = make_rex(sz == X64_SZ64, (src_xmm >> 3) & 1, 0, (dst_gpr >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0x66u, 1u, 0x7eu, rex);
	emit_modrm_reg(out, &n, src_xmm, dst_gpr);
	return n;
}

size_t x64_cvtsi2ss(uint8_t *out, uint8_t src_sz, uint8_t dst_xmm, uint8_t src_gpr)
{
	if (!out || (src_sz != X64_SZ32 && src_sz != X64_SZ64) ||
	    !valid_reg(dst_xmm) || !valid_reg(src_gpr))
		return 0;
	uint8_t rex = make_rex(src_sz == X64_SZ64, (dst_xmm >> 3) & 1, 0, (src_gpr >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0xf3u, 1u, 0x2au, rex);
	emit_modrm_reg(out, &n, dst_xmm, src_gpr);
	return n;
}

size_t x64_cvtsi2sd(uint8_t *out, uint8_t src_sz, uint8_t dst_xmm, uint8_t src_gpr)
{
	if (!out || (src_sz != X64_SZ32 && src_sz != X64_SZ64) ||
	    !valid_reg(dst_xmm) || !valid_reg(src_gpr))
		return 0;
	uint8_t rex = make_rex(src_sz == X64_SZ64, (dst_xmm >> 3) & 1, 0, (src_gpr >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0xf2u, 1u, 0x2au, rex);
	emit_modrm_reg(out, &n, dst_xmm, src_gpr);
	return n;
}

size_t x64_cvttss2si(uint8_t *out, uint8_t dst_sz, uint8_t dst_gpr, uint8_t src_xmm)
{
	if (!out || (dst_sz != X64_SZ32 && dst_sz != X64_SZ64) ||
	    !valid_reg(dst_gpr) || !valid_reg(src_xmm))
		return 0;
	uint8_t rex = make_rex(dst_sz == X64_SZ64, (dst_gpr >> 3) & 1, 0, (src_xmm >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0xf3u, 1u, 0x2cu, rex);
	emit_modrm_reg(out, &n, dst_gpr, src_xmm);
	return n;
}

size_t x64_cvttsd2si(uint8_t *out, uint8_t dst_sz, uint8_t dst_gpr, uint8_t src_xmm)
{
	if (!out || (dst_sz != X64_SZ32 && dst_sz != X64_SZ64) ||
	    !valid_reg(dst_gpr) || !valid_reg(src_xmm))
		return 0;
	uint8_t rex = make_rex(dst_sz == X64_SZ64, (dst_gpr >> 3) & 1, 0, (src_xmm >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0xf2u, 1u, 0x2cu, rex);
	emit_modrm_reg(out, &n, dst_gpr, src_xmm);
	return n;
}

size_t x64_pmovmskb(uint8_t *out, uint8_t dst_gpr, uint8_t src_xmm)
{
	if (!out || !valid_reg(dst_gpr) || !valid_reg(src_xmm))
		return 0;
	uint8_t rex = make_rex(0, (dst_gpr >> 3) & 1, 0, (src_xmm >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0x66u, 1u, 0xd7u, rex);
	emit_modrm_reg(out, &n, dst_gpr, src_xmm);
	return n;
}

size_t x64_pshufd(uint8_t *out, uint8_t dst_xmm, uint8_t src_xmm, uint8_t imm8)
{
	if (!out || !valid_reg(dst_xmm) || !valid_reg(src_xmm))
		return 0;
	uint8_t rex = make_rex(0, (dst_xmm >> 3) & 1, 0, (src_xmm >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0x66u, 1u, 0x70u, rex);
	emit_modrm_reg(out, &n, dst_xmm, src_xmm);
	put_u8(out, &n, imm8);
	return n;
}

size_t x64_shufps(uint8_t *out, uint8_t dst_xmm, uint8_t src_xmm, uint8_t imm8)
{
	if (!out || !valid_reg(dst_xmm) || !valid_reg(src_xmm))
		return 0;
	uint8_t rex = make_rex(0, (dst_xmm >> 3) & 1, 0, (src_xmm >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0x00u, 1u, 0xc6u, rex);
	emit_modrm_reg(out, &n, dst_xmm, src_xmm);
	put_u8(out, &n, imm8);
	return n;
}

struct pshift_desc {
	const char *name;
	uint8_t opc;
	uint8_t ext;
};

static const struct pshift_desc pshift_tab[X64_PSHIFT__COUNT] = {
	[X64_PSLLW] = { "psllw", 0x71, 6 },
	[X64_PSLLD] = { "pslld", 0x72, 6 },
	[X64_PSLLDQ] = { "pslldq", 0x73, 7 },
	[X64_PSRLDQ] = { "psrldq", 0x73, 3 },
	[X64_PSLLQ] = { "psllq", 0x73, 6 },
	[X64_PSRLW] = { "psrlw", 0x71, 2 },
	[X64_PSRLD] = { "psrld", 0x72, 2 },
	[X64_PSRLQ] = { "psrlq", 0x73, 2 },
	[X64_PSRAW] = { "psraw", 0x71, 4 },
	[X64_PSRAD] = { "psrad", 0x72, 4 },
};

size_t x64_pshift_ri(uint8_t *out, enum x64_pshift op, uint8_t dst_xmm, uint8_t imm8)
{
	if (!out || (unsigned)op >= X64_PSHIFT__COUNT || !valid_reg(dst_xmm))
		return 0;
	const struct pshift_desc *d = &pshift_tab[op];
	uint8_t rex = make_rex(0, 0, 0, (dst_xmm >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0x66u, 1u, d->opc, rex);
	emit_modrm_reg(out, &n, d->ext, dst_xmm);
	put_u8(out, &n, imm8);
	return n;
}

size_t x64_cmpps(uint8_t *out, uint8_t dst_xmm, uint8_t src_xmm, uint8_t imm8)
{
	if (!out || !valid_reg(dst_xmm) || !valid_reg(src_xmm))
		return 0;
	uint8_t rex = make_rex(0, (dst_xmm >> 3) & 1, 0, (src_xmm >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0x00u, 1u, 0xc2u, rex);
	emit_modrm_reg(out, &n, dst_xmm, src_xmm);
	put_u8(out, &n, imm8);
	return n;
}

size_t x64_cmppd(uint8_t *out, uint8_t dst_xmm, uint8_t src_xmm, uint8_t imm8)
{
	if (!out || !valid_reg(dst_xmm) || !valid_reg(src_xmm))
		return 0;
	uint8_t rex = make_rex(0, (dst_xmm >> 3) & 1, 0, (src_xmm >> 3) & 1, 0);
	size_t n = emit_sse_hdr(out, 0x66u, 1u, 0xc2u, rex);
	emit_modrm_reg(out, &n, dst_xmm, src_xmm);
	put_u8(out, &n, imm8);
	return n;
}

size_t x64_crc32_rr(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst_gpr, uint8_t src_gpr)
{
	if (!out || !valid_reg(dst_gpr) || !valid_reg(src_gpr))
		return 0;
	if ((dst_sz != X64_SZ32 && dst_sz != X64_SZ64) || !valid_sz(src_sz))
		return 0;
	if (dst_sz == X64_SZ64 && (src_sz == X64_SZ16 || src_sz == X64_SZ32))
		return 0;
	if (dst_sz == X64_SZ32 && src_sz == X64_SZ64)
		return 0;
	size_t n = 0;
	if (src_sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	put_u8(out, &n, 0xf2u);
	int force = (src_sz == X64_SZ8) && (src_gpr >= 4u);
	uint8_t rex = make_rex(dst_sz == X64_SZ64, (dst_gpr >> 3) & 1, 0, (src_gpr >> 3) & 1, force);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, 0x38u);
	put_u8(out, &n, src_sz == X64_SZ8 ? 0xf0u : 0xf1u);
	emit_modrm_reg(out, &n, dst_gpr, src_gpr);
	return n;
}

size_t x64_crc32_rm(uint8_t *out, uint8_t dst_sz, uint8_t src_sz, uint8_t dst_gpr, struct x64_mem src)
{
	int rx, rb;
	if (!out || !valid_reg(dst_gpr) || mem_rex_bits(src, &rx, &rb) < 0)
		return 0;
	if ((dst_sz != X64_SZ32 && dst_sz != X64_SZ64) || !valid_sz(src_sz))
		return 0;
	if (dst_sz == X64_SZ64 && (src_sz == X64_SZ16 || src_sz == X64_SZ32))
		return 0;
	if (dst_sz == X64_SZ32 && src_sz == X64_SZ64)
		return 0;
	size_t n = 0;
	if (src_sz == X64_SZ16)
		put_u8(out, &n, 0x66u);
	put_u8(out, &n, 0xf2u);
	uint8_t rex = make_rex(dst_sz == X64_SZ64, (dst_gpr >> 3) & 1, rx, rb, 0);
	if (rex)
		put_u8(out, &n, rex);
	put_u8(out, &n, 0x0fu);
	put_u8(out, &n, 0x38u);
	put_u8(out, &n, src_sz == X64_SZ8 ? 0xf0u : 0xf1u);
	emit_modrm_mem(out, &n, dst_gpr, src);
	return n;
}

/* ---- AVX / AVX2 (VEX) descriptor table ---- */

struct avx_desc {
	const char *name;
	uint8_t pp;        /* 0=none, 1=66, 2=F3, 3=F2 */
	uint8_t map;       /* 1=0F, 2=0F38, 3=0F3A */
	uint8_t opc;
	uint8_t store_opc; /* 0 if not a storeable move */
	uint8_t has_nds;   /* 1 for 3-operand (dst, src1, src2) */
	uint8_t comm;      /* 1 if commutative (allows 2-byte VEX when src1<8 && src2>=8) */
};

static const struct avx_desc avx_tab[X64_AVX__COUNT] = {
	[X64_AVX_VMOVDQU]      = { "vmovdqu",      2, 1, 0x6f, 0x7f, 0, 0 },
	[X64_AVX_VMOVUPS]      = { "vmovups",      0, 1, 0x10, 0x11, 0, 0 },
	[X64_AVX_VPBROADCASTB] = { "vpbroadcastb", 1, 2, 0x78, 0x00, 0, 0 },
	[X64_AVX_VPBROADCASTW] = { "vpbroadcastw", 1, 2, 0x79, 0x00, 0, 0 },
	[X64_AVX_VPBROADCASTD] = { "vpbroadcastd", 1, 2, 0x58, 0x00, 0, 0 },
	[X64_AVX_VPBROADCASTQ] = { "vpbroadcastq", 1, 2, 0x59, 0x00, 0, 0 },
	[X64_AVX_VBROADCASTSS] = { "vbroadcastss", 1, 2, 0x18, 0x00, 0, 0 },
	[X64_AVX_VBROADCASTSD] = { "vbroadcastsd", 1, 2, 0x19, 0x00, 0, 0 },
	[X64_AVX_VPADDB]       = { "vpaddb",       1, 1, 0xfc, 0x00, 1, 1 },
	[X64_AVX_VPADDW]       = { "vpaddw",       1, 1, 0xfd, 0x00, 1, 1 },
	[X64_AVX_VPADDD]       = { "vpaddd",       1, 1, 0xfe, 0x00, 1, 1 },
	[X64_AVX_VPADDQ]       = { "vpaddq",       1, 1, 0xd4, 0x00, 1, 1 },
	[X64_AVX_VPSUBB]       = { "vpsubb",       1, 1, 0xf8, 0x00, 1, 0 },
	[X64_AVX_VPSUBW]       = { "vpsubw",       1, 1, 0xf9, 0x00, 1, 0 },
	[X64_AVX_VPSUBD]       = { "vpsubd",       1, 1, 0xfa, 0x00, 1, 0 },
	[X64_AVX_VPSUBQ]       = { "vpsubq",       1, 1, 0xfb, 0x00, 1, 0 },
	[X64_AVX_VPMULLD]      = { "vpmulld",      1, 2, 0x40, 0x00, 1, 1 },
	[X64_AVX_VPAND]        = { "vpand",        1, 1, 0xdb, 0x00, 1, 1 },
	[X64_AVX_VPOR]         = { "vpor",         1, 1, 0xeb, 0x00, 1, 1 },
	[X64_AVX_VPXOR]        = { "vpxor",        1, 1, 0xef, 0x00, 1, 1 },
	[X64_AVX_VPCMPEQB]     = { "vpcmpeqb",     1, 1, 0x74, 0x00, 1, 1 },
	[X64_AVX_VPCMPEQW]     = { "vpcmpeqw",     1, 1, 0x75, 0x00, 1, 1 },
	[X64_AVX_VPCMPEQD]     = { "vpcmpeqd",     1, 1, 0x76, 0x00, 1, 1 },
	[X64_AVX_VPCMPEQQ]     = { "vpcmpeqq",     1, 2, 0x29, 0x00, 1, 1 },
	[X64_AVX_VPCMPGTB]     = { "vpcmpgtb",     1, 1, 0x64, 0x00, 1, 0 },
	[X64_AVX_VPCMPGTW]     = { "vpcmpgtw",     1, 1, 0x65, 0x00, 1, 0 },
	[X64_AVX_VPCMPGTD]     = { "vpcmpgtd",     1, 1, 0x66, 0x00, 1, 0 },
	[X64_AVX_VPCMPGTQ]     = { "vpcmpgtq",     1, 2, 0x37, 0x00, 1, 0 },
	[X64_AVX_VADDPS]       = { "vaddps",       0, 1, 0x58, 0x00, 1, 1 },
	[X64_AVX_VSUBPS]       = { "vsubps",       0, 1, 0x5c, 0x00, 1, 0 },
	[X64_AVX_VMULPS]       = { "vmulps",       0, 1, 0x59, 0x00, 1, 1 },
	[X64_AVX_VDIVPS]       = { "vdivps",       0, 1, 0x5e, 0x00, 1, 0 },
	[X64_AVX_VADDPD]       = { "vaddpd",       1, 1, 0x58, 0x00, 1, 1 },
	[X64_AVX_VSUBPD]       = { "vsubpd",       1, 1, 0x5c, 0x00, 1, 0 },
	[X64_AVX_VMULPD]       = { "vmulpd",       1, 1, 0x59, 0x00, 1, 1 },
	[X64_AVX_VDIVPD]       = { "vdivpd",       1, 1, 0x5e, 0x00, 1, 0 },
	[X64_AVX_VPSADBW]      = { "vpsadbw",      1, 1, 0xf6, 0x00, 1, 1 },
	[X64_AVX_VPMULLW]      = { "vpmullw",      1, 1, 0xd5, 0x00, 1, 1 },
	[X64_AVX_VPMINUB]      = { "vpminub",      1, 1, 0xda, 0x00, 1, 1 },
	[X64_AVX_VPMAXUB]      = { "vpmaxub",      1, 1, 0xde, 0x00, 1, 1 },
	[X64_AVX_VPMINSW]      = { "vpminsw",      1, 1, 0xea, 0x00, 1, 1 },
	[X64_AVX_VPMAXSW]      = { "vpmaxsw",      1, 1, 0xee, 0x00, 1, 1 },
	[X64_AVX_VPMINSB]      = { "vpminsb",      1, 2, 0x38, 0x00, 1, 1 },
	[X64_AVX_VPMAXSB]      = { "vpmaxsb",      1, 2, 0x3c, 0x00, 1, 1 },
	[X64_AVX_VPMINUW]      = { "vpminuw",      1, 2, 0x3a, 0x00, 1, 1 },
	[X64_AVX_VPMAXUW]      = { "vpmaxuw",      1, 2, 0x3e, 0x00, 1, 1 },
	[X64_AVX_VPMINSD]      = { "vpminsd",      1, 2, 0x39, 0x00, 1, 1 },
	[X64_AVX_VPMAXSD]      = { "vpmaxsd",      1, 2, 0x3d, 0x00, 1, 1 },
	[X64_AVX_VPMINUD]      = { "vpminud",      1, 2, 0x3b, 0x00, 1, 1 },
	[X64_AVX_VPMAXUD]      = { "vpmaxud",      1, 2, 0x3f, 0x00, 1, 1 },
	[X64_AVX_VMINPS]       = { "vminps",       0, 1, 0x5d, 0x00, 1, 0 },
	[X64_AVX_VMAXPS]       = { "vmaxps",       0, 1, 0x5f, 0x00, 1, 0 },
	[X64_AVX_VMINPD]       = { "vminpd",       1, 1, 0x5d, 0x00, 1, 0 },
	[X64_AVX_VMAXPD]       = { "vmaxpd",       1, 1, 0x5f, 0x00, 1, 0 },
	[X64_AVX_VPMOVSXBW]    = { "vpmovsxbw",    1, 2, 0x20, 0x00, 0, 0 },
	[X64_AVX_VPMOVSXWD]    = { "vpmovsxwd",    1, 2, 0x23, 0x00, 0, 0 },
	[X64_AVX_VPMOVSXDQ]    = { "vpmovsxdq",    1, 2, 0x25, 0x00, 0, 0 },
	[X64_AVX_VPMOVZXBW]    = { "vpmovzxbw",    1, 2, 0x30, 0x00, 0, 0 },
	[X64_AVX_VPMOVZXWD]    = { "vpmovzxwd",    1, 2, 0x33, 0x00, 0, 0 },
	[X64_AVX_VPMOVZXDQ]    = { "vpmovzxdq",    1, 2, 0x35, 0x00, 0, 0 },
	[X64_AVX_VPACKUSWB]    = { "vpackuswb",    1, 1, 0x67, 0x00, 1, 0 },
	[X64_AVX_VPACKSSDW]    = { "vpackssdw",    1, 1, 0x6b, 0x00, 1, 0 },
	[X64_AVX_VPSLLW_X]     = { "vpsllw",       1, 1, 0xf1, 0x00, 1, 0 },
	[X64_AVX_VPSLLD_X]     = { "vpslld",       1, 1, 0xf2, 0x00, 1, 0 },
	[X64_AVX_VPSLLQ_X]     = { "vpsllq",       1, 1, 0xf3, 0x00, 1, 0 },
	[X64_AVX_VPSRLW_X]     = { "vpsrlw",       1, 1, 0xd1, 0x00, 1, 0 },
	[X64_AVX_VPSRLD_X]     = { "vpsrld",       1, 1, 0xd2, 0x00, 1, 0 },
	[X64_AVX_VPSRLQ_X]     = { "vpsrlq",       1, 1, 0xd3, 0x00, 1, 0 },
	[X64_AVX_VPSRAW_X]     = { "vpsraw",       1, 1, 0xe1, 0x00, 1, 0 },
	[X64_AVX_VPSRAD_X]     = { "vpsrad",       1, 1, 0xe2, 0x00, 1, 0 },
};

size_t x64_avx_rr(uint8_t *out, enum x64_avx_op op, int l256, uint8_t dst, uint8_t src1, uint8_t src2)
{
	if (!out || (unsigned)op >= X64_AVX__COUNT || !valid_reg(dst) || !valid_reg(src2))
		return 0;
	const struct avx_desc *d = &avx_tab[op];
	uint8_t nds = d->has_nds ? src1 : 0u;
	if (d->has_nds && !valid_reg(src1))
		return 0;
	if (d->comm && d->map == 1 && nds < 8u && src2 >= 8u) {
		uint8_t tmp = nds;
		nds = src2;
		src2 = tmp;
	}
	size_t n = 0;
	emit_vex(out, &n, d->map, d->pp, l256, 0, dst, nds, 0, (src2 >> 3) & 1);
	put_u8(out, &n, d->opc);
	emit_modrm_reg(out, &n, dst, src2);
	return n;
}

size_t x64_avx_rm(uint8_t *out, enum x64_avx_op op, int l256, uint8_t dst, uint8_t src1, struct x64_mem src2)
{
	int rx, rb;
	if (!out || (unsigned)op >= X64_AVX__COUNT || !valid_reg(dst) ||
	    mem_rex_bits(src2, &rx, &rb) < 0)
		return 0;
	const struct avx_desc *d = &avx_tab[op];
	uint8_t nds = d->has_nds ? src1 : 0u;
	if (d->has_nds && !valid_reg(src1))
		return 0;
	size_t n = 0;
	emit_vex(out, &n, d->map, d->pp, l256, 0, dst, nds, rx, rb);
	put_u8(out, &n, d->opc);
	emit_modrm_mem(out, &n, dst, src2);
	return n;
}

size_t x64_avx_mr(uint8_t *out, enum x64_avx_op op, int l256, struct x64_mem dst, uint8_t src)
{
	int rx, rb;
	if (!out || (unsigned)op >= X64_AVX__COUNT || !valid_reg(src) ||
	    mem_rex_bits(dst, &rx, &rb) < 0)
		return 0;
	const struct avx_desc *d = &avx_tab[op];
	if (!d->store_opc)
		return 0;
	size_t n = 0;
	emit_vex(out, &n, d->map, d->pp, l256, 0, src, 0, rx, rb);
	put_u8(out, &n, d->store_opc);
	emit_modrm_mem(out, &n, src, dst);
	return n;
}

size_t x64_vpmovmskb(uint8_t *out, int l256, uint8_t dst_gpr, uint8_t src_vec)
{
	if (!out || !valid_reg(dst_gpr) || !valid_reg(src_vec))
		return 0;
	size_t n = 0;
	emit_vex(out, &n, 1, 1, l256, 0, dst_gpr, 0, 0, (src_vec >> 3) & 1);
	put_u8(out, &n, 0xd7u);
	emit_modrm_reg(out, &n, dst_gpr, src_vec);
	return n;
}

size_t x64_vextracti128(uint8_t *out, uint8_t dst_xmm, uint8_t src_ymm, uint8_t imm8)
{
	if (!out || !valid_reg(dst_xmm) || !valid_reg(src_ymm))
		return 0;
	size_t n = 0;
	/* VEX.256.66.0F3A.W0 39 /r ib: ModRM.reg the source, r/m the destination */
	emit_vex(out, &n, 3, 1, 1, 0, src_ymm, 0, 0, (dst_xmm >> 3) & 1);
	put_u8(out, &n, 0x39u);
	emit_modrm_reg(out, &n, src_ymm, dst_xmm);
	put_u8(out, &n, imm8);
	return n;
}

size_t x64_vpshift_ri(uint8_t *out, enum x64_pshift op, int l256, uint8_t dst, uint8_t src, uint8_t imm8)
{
	if (!out || (unsigned)op >= X64_PSHIFT__COUNT || !valid_reg(dst) || !valid_reg(src))
		return 0;
	const struct pshift_desc *d = &pshift_tab[op];
	size_t n = 0;
	emit_vex(out, &n, 1, 1, l256, 0, 0, dst, 0, (src >> 3) & 1);
	put_u8(out, &n, d->opc);
	emit_modrm_reg(out, &n, d->ext, src);
	put_u8(out, &n, imm8);
	return n;
}

size_t x64_vcmpfp(uint8_t *out, int f64, int l256, uint8_t dst, uint8_t src1, uint8_t src2, uint8_t imm8)
{
	if (!out || !valid_reg(dst) || !valid_reg(src1) || !valid_reg(src2))
		return 0;
	size_t n = 0;
	emit_vex(out, &n, 1, f64 ? 1 : 0, l256, 0, dst, src1, 0, (src2 >> 3) & 1);
	put_u8(out, &n, 0xc2u);
	emit_modrm_reg(out, &n, dst, src2);
	put_u8(out, &n, imm8);
	return n;
}

size_t x64_vshufps(uint8_t *out, int l256, uint8_t dst, uint8_t src1, uint8_t src2, uint8_t imm8)
{
	if (!out || !valid_reg(dst) || !valid_reg(src1) || !valid_reg(src2))
		return 0;
	size_t n = 0;
	emit_vex(out, &n, 1, 0, l256, 0, dst, src1, 0, (src2 >> 3) & 1);
	put_u8(out, &n, 0xc6u);
	emit_modrm_reg(out, &n, dst, src2);
	put_u8(out, &n, imm8);
	return n;
}

size_t x64_vpermq(uint8_t *out, uint8_t dst_ymm, uint8_t src_ymm, uint8_t imm8)
{
	if (!out || !valid_reg(dst_ymm) || !valid_reg(src_ymm))
		return 0;
	size_t n = 0;
	emit_vex(out, &n, 3, 1, 1, 1, dst_ymm, 0, 0, (src_ymm >> 3) & 1);
	put_u8(out, &n, 0x00u);
	emit_modrm_reg(out, &n, dst_ymm, src_ymm);
	put_u8(out, &n, imm8);
	return n;
}

size_t x64_vpblendvb(uint8_t *out, int l256, uint8_t dst, uint8_t src1, uint8_t src2, uint8_t mask)
{
	if (!out || !valid_reg(dst) || !valid_reg(src1) || !valid_reg(src2) || !valid_reg(mask))
		return 0;
	size_t n = 0;
	emit_vex(out, &n, 3, 1, l256, 0, dst, src1, 0, (src2 >> 3) & 1);
	put_u8(out, &n, 0x4cu);
	emit_modrm_reg(out, &n, dst, src2);
	put_u8(out, &n, (uint8_t)(mask << 4));
	return n;
}

size_t x64_vblendvps(uint8_t *out, int l256, uint8_t dst, uint8_t src1, uint8_t src2, uint8_t mask)
{
	if (!out || !valid_reg(dst) || !valid_reg(src1) || !valid_reg(src2) || !valid_reg(mask))
		return 0;
	size_t n = 0;
	emit_vex(out, &n, 3, 1, l256, 0, dst, src1, 0, (src2 >> 3) & 1);
	put_u8(out, &n, 0x4au);
	emit_modrm_reg(out, &n, dst, src2);
	put_u8(out, &n, (uint8_t)(mask << 4));
	return n;
}

size_t x64_xgetbv(uint8_t *out)
{
	if (!out)
		return 0;
	out[0] = 0x0fu;
	out[1] = 0x01u;
	out[2] = 0xd0u;
	return 3;
}

/* The VEX.128 form of a legacy SSE instruction (docs/x64.md §5.1): what a
 * function that uses YMM registers runs instead, since a legacy SSE
 * instruction while a register's upper half is dirty costs a state
 * transition on Intel's cores (docs/simd.md §7). vvvv is the destination
 * (nds: the arithmetic, whose legacy form is dst = dst op src), unused
 * (moves, conversions to a GPR, compares that set flags), or the shifted
 * register (shift by an immediate). Returns the new length, or 0 for an
 * instruction it does not know (left as it is). */
enum { VX_NONE, VX_NDS, VX_SHIFT, VX_KEEP };

static int vex_form(int pp, int map, uint8_t opc, int reg_form)
{
	int scalar = pp == 2 || pp == 3;   /* F3, F2 */
	if (map == 1) {
		switch (opc) {
		case 0x10:
			return scalar ? (reg_form ? VX_NDS : VX_NONE) : VX_NONE;
		case 0x11:
			return scalar && reg_form ? VX_KEEP : VX_NONE;
		case 0x28: case 0x29: case 0x6f: case 0x7f: case 0x6e: case 0x7e: case 0xd6: case 0xd7:
		case 0x70: case 0x2e: case 0x2f: case 0x2c: case 0x2d: case 0x5b: case 0xe6:
			return VX_NONE;
		case 0x51: case 0x5a:
			return scalar ? VX_NDS : VX_NONE;
		case 0x2a: case 0xc2: case 0xc6:
			return VX_NDS;
		case 0x71: case 0x72: case 0x73:
			return pp == 1 && reg_form ? VX_SHIFT : VX_KEEP;
		default:
			break;
		}
		if ((opc >= 0x54 && opc <= 0x5f) || (opc >= 0x60 && opc <= 0x6d) ||
		    (opc >= 0x74 && opc <= 0x76) || (opc >= 0xd1 && opc <= 0xd5) ||
		    (opc >= 0xd8 && opc <= 0xdf) || (opc >= 0xe0 && opc <= 0xe5) ||
		    (opc >= 0xe8 && opc <= 0xef) || (opc >= 0xf1 && opc <= 0xf6) ||
		    (opc >= 0xf8 && opc <= 0xfe))
			return VX_NDS;
		return VX_KEEP;
	}
	if (map == 2 && pp == 1) {
		if (opc <= 0x0b || opc == 0x28 || opc == 0x29 || opc == 0x2b || (opc >= 0x37 && opc <= 0x40))
			return VX_NDS;
		if (opc == 0x17 || (opc >= 0x1c && opc <= 0x1e) || (opc >= 0x20 && opc <= 0x25) ||
		    (opc >= 0x30 && opc <= 0x35))
			return VX_NONE;
	}
	return VX_KEEP;
}

size_t x64_vex_of(const uint8_t *in, size_t n, uint8_t *out)
{
	size_t p = 0;
	int pp = 0, map = 1, w = 0, r = 0, x = 0, b = 0;
	if (!in || !out || n < 3)
		return 0;
	if (in[p] == 0x66 || in[p] == 0xf3 || in[p] == 0xf2) {
		pp = in[p] == 0x66 ? 1 : in[p] == 0xf3 ? 2 : 3;
		p++;
	}
	if (p < n && (in[p] & 0xf0) == 0x40) {
		w = (in[p] >> 3) & 1;
		r = (in[p] >> 2) & 1;
		x = (in[p] >> 1) & 1;
		b = in[p] & 1;
		p++;
	}
	if (p + 2 > n || in[p] != 0x0f)
		return 0;
	p++;
	if (in[p] == 0x38 || in[p] == 0x3a) {
		map = in[p] == 0x38 ? 2 : 3;
		p++;
	}
	if (p + 2 > n)
		return 0;
	uint8_t opc = in[p], modrm = in[p + 1];
	int reg_form = (modrm >> 6) == 3;
	int form = vex_form(pp, map, opc, reg_form);
	uint8_t v = 0;
	if (form == VX_KEEP)
		return 0;
	if (form == VX_NDS)
		v = (uint8_t)(((modrm >> 3) & 7) | (r << 3));
	else if (form == VX_SHIFT)
		v = (uint8_t)((modrm & 7) | (b << 3));
	size_t k = 0;
	emit_vex(out, &k, map, pp, 0, w, (uint8_t)(r << 3), v, x, b);
	memcpy(out + k, in + p, n - p);
	return k + (n - p);
}

size_t x64_vzeroupper(uint8_t *out)
{
	if (!out)
		return 0;
	out[0] = 0xc5u;
	out[1] = 0xf8u;
	out[2] = 0x77u;
	return 3;
}

/* ========================================================================== */
/*                             Disassembler                                   */
/* ========================================================================== */

static uint16_t rd_le16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd_le32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) |
	       ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static uint64_t rd_le64(const uint8_t *p)
{
	return (uint64_t)rd_le32(p) | ((uint64_t)rd_le32(p + 4) << 32);
}

static const char *dis_gpr(uint8_t r, uint8_t sz, int has_rex)
{
	if (sz == X64_SZ8 && !has_rex && r < 8u)
		return gpr8_norex_names[r];
	return x64_gpr_name(r, sz);
}

static void fmt_vec(char *dst, size_t n, uint8_t r, int is_ymm)
{
	snprintf(dst, n, "%s%u", is_ymm ? "ymm" : "xmm", (unsigned)(r & 15u));
}

/* Decodes ModRM + optional SIB + displacement. Returns 0 on ok, -1 on truncated. */
static int dis_modrm(const uint8_t *code, size_t len, size_t *pos,
		     int rex_r, int rex_x, int rex_b, int has_rex,
		     uint8_t rm_sz, int rm_is_vec, int rm_is_ymm,
		     uint8_t *out_reg, char *rm_str, size_t rm_cap)
{
	if (*pos >= len)
		return -1;
	uint8_t modrm = code[(*pos)++];
	uint8_t mod = (modrm >> 6) & 3u;
	uint8_t reg = (uint8_t)(((modrm >> 3) & 7u) | (rex_r ? 8u : 0u));
	uint8_t rm  = (uint8_t)((modrm & 7u) | (rex_b ? 8u : 0u));
	*out_reg = reg;

	if (mod == 3u) {
		if (rm_is_vec)
			fmt_vec(rm_str, rm_cap, rm, rm_is_ymm);
		else
			snprintf(rm_str, rm_cap, "%s", dis_gpr(rm, rm_sz, has_rex));
		return 0;
	}

	if (mod == 0u && (modrm & 7u) == 5u) {
		if (*pos + 4 > len)
			return -1;
		int32_t disp = (int32_t)rd_le32(code + *pos);
		*pos += 4;
		if (disp >= 0)
			snprintf(rm_str, rm_cap, "[rip + 0x%x]", (unsigned)disp);
		else
			snprintf(rm_str, rm_cap, "[rip - 0x%x]", (unsigned)(-(int64_t)disp));
		return 0;
	}

	int has_sib = ((modrm & 7u) == 4u);
	uint8_t base = rm;
	uint8_t index = X64_NO_REG;
	uint8_t scale = 1;
	int no_base = 0;

	if (has_sib) {
		if (*pos >= len)
			return -1;
		uint8_t sib = code[(*pos)++];
		scale = (uint8_t)(1u << ((sib >> 6) & 3u));
		uint8_t idx = (uint8_t)(((sib >> 3) & 7u) | (rex_x ? 8u : 0u));
		uint8_t b   = (uint8_t)((sib & 7u) | (rex_b ? 8u : 0u));
		if (idx != 4u)
			index = idx;
		if (mod == 0u && (sib & 7u) == 5u)
			no_base = 1;
		else
			base = b;
	}

	int32_t disp = 0;
	int has_disp = 0;
	if (no_base || mod == 2u) {
		if (*pos + 4 > len)
			return -1;
		disp = (int32_t)rd_le32(code + *pos);
		*pos += 4;
		has_disp = 1;
	} else if (mod == 1u) {
		if (*pos + 1 > len)
			return -1;
		disp = (int8_t)code[(*pos)++];
		has_disp = 1;
	}

	char tmp[96];
	size_t p = 0;
	tmp[p++] = '[';
	int first = 1;
	if (!no_base) {
		int w = snprintf(tmp + p, sizeof tmp - p, "%s", gpr64_names[base & 15u]);
		if (w > 0) p += (size_t)w;
		first = 0;
	}
	if (index != X64_NO_REG) {
		int w = snprintf(tmp + p, sizeof tmp - p, "%s%s", first ? "" : " + ", gpr64_names[index & 15u]);
		if (w > 0) p += (size_t)w;
		if (scale > 1) {
			w = snprintf(tmp + p, sizeof tmp - p, "*%u", (unsigned)scale);
			if (w > 0) p += (size_t)w;
		}
		first = 0;
	}
	if (has_disp && (disp != 0 || first)) {
		int w;
		if (first)
			w = snprintf(tmp + p, sizeof tmp - p, "0x%x", (unsigned)disp);
		else if (disp >= 0)
			w = snprintf(tmp + p, sizeof tmp - p, " + 0x%x", (unsigned)disp);
		else
			w = snprintf(tmp + p, sizeof tmp - p, " - 0x%x", (unsigned)(-(int64_t)disp));
		if (w > 0) p += (size_t)w;
	}
	snprintf(tmp + p, sizeof tmp - p, "]");
	snprintf(rm_str, rm_cap, "%s", tmp);
	return 0;
}

static size_t dis_vex(const uint8_t *code, size_t len, char *buf, size_t n)
{
	size_t pos = 0;
	int map = 1, pp = 0, l256 = 0, rex_r = 0, rex_x = 0, rex_b = 0, rex_w = 0;
	uint8_t nds = 0;

	if (code[0] == 0xc5u) {
		if (len < 3)
			return 0;
		uint8_t b1 = code[1];
		rex_r = ((b1 >> 7) & 1) ^ 1;
		nds   = (uint8_t)((~(b1 >> 3)) & 0x0fu);
		l256  = (b1 >> 2) & 1;
		pp    = b1 & 3;
		pos   = 2;
	} else {
		if (len < 4)
			return 0;
		uint8_t b1 = code[1], b2 = code[2];
		rex_r = ((b1 >> 7) & 1) ^ 1;
		rex_x = ((b1 >> 6) & 1) ^ 1;
		rex_b = ((b1 >> 5) & 1) ^ 1;
		map   = b1 & 0x1f;
		rex_w = (b2 >> 7) & 1;
		nds   = (uint8_t)((~(b2 >> 3)) & 0x0fu);
		l256  = (b2 >> 2) & 1;
		pp    = b2 & 3;
		pos   = 3;
	}

	uint8_t opc = code[pos++];
	if (map == 1 && pp == 0 && opc == 0x77u) {
		snprintf(buf, n, "%s", l256 ? "vzeroall" : "vzeroupper");
		return pos;
	}
	if (map == 1 && pp == 1 && opc == 0xd7u) {
		uint8_t reg = 0;
		char rm[96];
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, 0, X64_SZ32, 1, l256,
			      &reg, rm, sizeof rm) < 0)
			return 0;
		snprintf(buf, n, "vpmovmskb %s, %s", gpr32_names[reg & 15u], rm);
		return pos;
	}
	if (map == 3 && pp == 1 && opc == 0x39u && l256) {   /* vextracti128 xmm, ymm, imm8 */
		uint8_t reg = 0;
		char rm[96];
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, 0, X64_SZ32, 1, 0,
			      &reg, rm, sizeof rm) < 0 || pos >= len)
			return 0;
		snprintf(buf, n, "vextracti128 %s, ymm%u, 0x%x", rm, reg & 15u, code[pos]);
		return pos + 1;
	}
	if (map == 3 && pp == 1 && opc == 0x00u && l256 && rex_w) {   /* vpermq ymm, ymm, imm8 */
		uint8_t reg = 0;
		char rm[96];
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, 0, X64_SZ64, 1, 1,
			      &reg, rm, sizeof rm) < 0 || pos >= len)
			return 0;
		snprintf(buf, n, "vpermq ymm%u, %s, 0x%x", reg & 15u, rm, code[pos]);
		return pos + 1;
	}
	if (map == 3 && pp == 1 && (opc == 0x4cu || opc == 0x4au)) {   /* vpblendvb / vblendvps */
		uint8_t reg = 0;
		char rm[96], rstr[16], vstr[16], mstr[16];
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, 0, X64_SZ64, 1, l256,
			      &reg, rm, sizeof rm) < 0 || pos >= len)
			return 0;
		uint8_t mask = (uint8_t)(code[pos++] >> 4);
		fmt_vec(rstr, sizeof rstr, reg, l256);
		fmt_vec(vstr, sizeof vstr, nds, l256);
		fmt_vec(mstr, sizeof mstr, mask, l256);
		snprintf(buf, n, "%s %s, %s, %s, %s", opc == 0x4cu ? "vpblendvb" : "vblendvps",
			 rstr, vstr, rm, mstr);
		return pos;
	}
	if (map == 1 && (pp == 0 || pp == 1) && opc == 0xc2u) {   /* vcmpps / vcmppd */
		uint8_t reg = 0;
		char rm[96], rstr[16], vstr[16];
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, 0, X64_SZ64, 1, l256,
			      &reg, rm, sizeof rm) < 0 || pos >= len)
			return 0;
		uint8_t imm = code[pos++];
		fmt_vec(rstr, sizeof rstr, reg, l256);
		fmt_vec(vstr, sizeof vstr, nds, l256);
		static const char *const pred[8] = {"eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord"};
		if (imm < 8u)
			snprintf(buf, n, "vcmp%s%s %s, %s, %s", pred[imm], pp ? "pd" : "ps", rstr, vstr, rm);
		else
			snprintf(buf, n, "vcmp%s %s, %s, %s, 0x%x", pp ? "pd" : "ps", rstr, vstr, rm, (unsigned)imm);
		return pos;
	}
	if (map == 1 && pp == 0 && opc == 0xc6u) {   /* vshufps */
		uint8_t reg = 0;
		char rm[96], rstr[16], vstr[16];
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, 0, X64_SZ64, 1, l256,
			      &reg, rm, sizeof rm) < 0 || pos >= len)
			return 0;
		uint8_t imm = code[pos++];
		fmt_vec(rstr, sizeof rstr, reg, l256);
		fmt_vec(vstr, sizeof vstr, nds, l256);
		snprintf(buf, n, "vshufps %s, %s, %s, 0x%x", rstr, vstr, rm, (unsigned)imm);
		return pos;
	}
	if (map == 1 && pp == 1 && opc >= 0x71u && opc <= 0x73u && pos < len && (code[pos] >> 6) == 3) {
		uint8_t reg = 0;
		char rm[96], vstr[16];
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, 0, X64_SZ64, 1, l256,
			      &reg, rm, sizeof rm) < 0 || pos >= len)
			return 0;
		uint8_t imm = code[pos++];
		const char *mn = "vpshift";
		for (unsigned i = 0; i < X64_PSHIFT__COUNT; i++) {
			if (pshift_tab[i].opc == opc && pshift_tab[i].ext == (reg & 7u)) {
				mn = pshift_tab[i].name;
				break;
			}
		}
		fmt_vec(vstr, sizeof vstr, nds, l256);
		snprintf(buf, n, "v%s %s, %s, 0x%x", mn, vstr, rm, (unsigned)imm);
		return pos;
	}

	for (unsigned i = 0; i < X64_AVX__COUNT; i++) {
		const struct avx_desc *d = &avx_tab[i];
		if (d->map != map || d->pp != pp)
			continue;
		if (d->opc == opc || (d->store_opc && d->store_opc == opc)) {
			int is_store = (d->store_opc && d->store_opc == opc);
			int src_ymm = l256;
			if ((i >= X64_AVX_VPBROADCASTB && i <= X64_AVX_VBROADCASTSD) ||
			    (i >= X64_AVX_VPMOVSXBW && i <= X64_AVX_VPMOVZXDQ) ||
			    (i >= X64_AVX_VPSLLW_X && i <= X64_AVX_VPSRAD_X))
				src_ymm = 0;
			uint8_t reg = 0;
			char rm[96], rstr[16], vstr[16];
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, 0, X64_SZ64, 1, src_ymm,
				      &reg, rm, sizeof rm) < 0)
				return 0;
			fmt_vec(rstr, sizeof rstr, reg, l256);
			if (is_store) {
				snprintf(buf, n, "%s %s, %s", d->name, rm, rstr);
			} else if (d->has_nds) {
				fmt_vec(vstr, sizeof vstr, nds, l256);
				snprintf(buf, n, "%s %s, %s, %s", d->name, rstr, vstr, rm);
			} else {
				snprintf(buf, n, "%s %s, %s", d->name, rstr, rm);
			}
			return pos;
		}
	}
	/* VEX.128 of a legacy SSE form (x64_vex_of, docs/simd.md §7) */
	if (!l256 && pos < len) {
		static const uint8_t pfx_of[4] = {0x00, 0x66, 0xf3, 0xf2};
		int reg_form = (code[pos] >> 6) == 3;
		int form = vex_form(pp, map, opc, reg_form);
		const char *name = NULL;
		int store = 0;
		for (unsigned i = 0; i < X64_SSE__COUNT && !name; i++) {
			const struct sse_desc *d = &sse_tab[i];
			if (d->map != map || d->pfx != pfx_of[pp & 3])
				continue;
			if (d->opc == opc)
				name = d->name;
			else if (d->store_opc && d->store_opc == opc)
				name = d->name, store = 1;
		}
		if (map == 1 && pp == 1 && (opc == 0x6eu || opc == 0x7eu))
			name = rex_w ? "movq" : "movd";
		else if (map == 1 && pp >= 2 && opc == 0x2au)
			name = pp == 2 ? "cvtsi2ss" : "cvtsi2sd";
		else if (map == 1 && pp >= 2 && opc == 0x2cu)
			name = pp == 2 ? "cvttss2si" : "cvttsd2si";
		else if (map == 1 && opc == 0x70u)
			name = pp == 1 ? "pshufd" : pp == 2 ? "pshufhw" : "pshuflw";
		else if (map == 1 && opc == 0xc6u && pp == 0)
			name = "shufps";
		else if (map == 1 && pp == 1 && opc >= 0x71u && opc <= 0x73u && reg_form) {
			static const char *const sh[3][8] = {
				{NULL, NULL, "psrlw", NULL, "psraw", NULL, "psllw", NULL},
				{NULL, NULL, "psrld", NULL, "psrad", NULL, "pslld", NULL},
				{NULL, NULL, "psrlq", "psrldq", NULL, NULL, "psllq", "pslldq"}};
			name = sh[opc - 0x71u][(code[pos] >> 3) & 7u];
		}
		if (name && form != VX_KEEP) {
			uint8_t reg = 0;
			char rm[96], rstr[16], vstr[16];
			int gpr_rm = map == 1 && (opc == 0x2au || (opc == 0x6eu && pp == 1));
			int gpr_reg = map == 1 && (opc == 0x2cu || (opc == 0x7eu && pp == 1));
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, 0, rex_w ? X64_SZ64 : X64_SZ32,
				      !gpr_rm, 0, &reg, rm, sizeof rm) < 0)
				return 0;
			if (gpr_reg)
				snprintf(rstr, sizeof rstr, "%s", rex_w ? gpr64_names[reg & 15u] : gpr32_names[reg & 15u]);
			else
				fmt_vec(rstr, sizeof rstr, reg, 0);
			fmt_vec(vstr, sizeof vstr, nds, 0);
			int imm = map == 1 && (opc == 0x70u || opc == 0xc6u || (opc >= 0x71u && opc <= 0x73u));
			char tail[16] = "";
			if (imm) {
				if (pos >= len)
					return 0;
				snprintf(tail, sizeof tail, ", 0x%x", code[pos++]);
			}
			if (form == VX_SHIFT)
				snprintf(buf, n, "v%s %s, %s%s", name, vstr, rm, tail);
			else if (store || (gpr_reg && opc == 0x7eu))
				snprintf(buf, n, "v%s %s, %s%s", name, rm, rstr, tail);
			else if (form == VX_NDS)
				snprintf(buf, n, "v%s %s, %s, %s%s", name, rstr, vstr, rm, tail);
			else
				snprintf(buf, n, "v%s %s, %s%s", name, rstr, rm, tail);
			return pos;
		}
	}
	snprintf(buf, n, "vex_db 0x%02x", opc);
	return pos;
}

size_t x64_disasm(const uint8_t *code, size_t len, uint64_t pc, char *buf, size_t n)
{
	if (!code || len == 0)
		return 0;
	if (!buf || n == 0)
		return 1;

	/* an fs or gs segment override (the TLS reads: Linux's fs, Windows's
	 * TEB through gs, docs/windows.md §4.6): the instruction after it, its
	 * memory operand named by the segment as llvm-objdump does */
	if ((code[0] == 0x64u || code[0] == 0x65u) && len > 1) {
		char t[160];
		size_t k = x64_disasm(code + 1, len - 1, pc + 1, t, sizeof t);
		const char *br = strchr(t, '[');
		if (k && br) {
			snprintf(buf, n, "%.*s%s%s", (int)(br - t), t, code[0] == 0x64u ? "fs:" : "gs:", br);
			return k + 1;
		}
	}

	/* VEX instructions */
	if (code[0] == 0xc4u || code[0] == 0xc5u) {
		size_t vlen = dis_vex(code, len, buf, n);
		if (vlen)
			return vlen;
	}

	size_t pos = 0;
	int pfx_lock = 0, pfx_66 = 0, pfx_f2 = 0, pfx_f3 = 0;
	while (pos < len) {
		uint8_t b = code[pos];
		if (b == 0xf0u) { pfx_lock = 1; pos++; }
		else if (b == 0x66u) { pfx_66 = 1; pos++; }
		else if (b == 0xf2u) { pfx_f2 = 1; pos++; }
		else if (b == 0xf3u) { pfx_f3 = 1; pos++; }
		else break;
	}
	int has_rex = 0, rex_w = 0, rex_r = 0, rex_x = 0, rex_b = 0;
	if (pos < len && (code[pos] & 0xf0u) == 0x40u) {
		uint8_t r = code[pos++];
		has_rex = 1;
		rex_w = (r >> 3) & 1;
		rex_r = (r >> 2) & 1;
		rex_x = (r >> 1) & 1;
		rex_b = r & 1;
	}
	if (pos >= len) {
		snprintf(buf, n, "db 0x%02x", code[0]);
		return 1;
	}

	uint8_t op_sz = rex_w ? X64_SZ64 : (pfx_66 ? X64_SZ16 : X64_SZ32);
	uint8_t opc = code[pos++];
	const char *lock_s = pfx_lock ? "lock " : "";
	uint8_t reg = 0;
	char rm[96];

	/* 2-byte / 3-byte 0F escape */
	if (opc == 0x0fu) {
		if (pos >= len) { snprintf(buf, n, "db 0x0f"); return 1; }
		uint8_t op2 = code[pos++];
		uint8_t mand = pfx_f3 ? 0xf3u : (pfx_f2 ? 0xf2u : (pfx_66 ? 0x66u : 0u));

		/* Simple 0F system instructions */
		if (op2 == 0x05u) { snprintf(buf, n, "syscall"); return pos; }
		if (op2 == 0x0bu) { snprintf(buf, n, "ud2"); return pos; }
		if (op2 == 0x31u) { snprintf(buf, n, "rdtsc"); return pos; }
		if (op2 == 0xa2u) { snprintf(buf, n, "cpuid"); return pos; }
		if (op2 == 0x01u && pos < len && code[pos] == 0xd0u) {
			snprintf(buf, n, "xgetbv");
			return pos + 1;
		}
		if (op2 == 0xaeu && pos < len) {
			uint8_t m = code[pos++];
			if (m == 0xe8u) { snprintf(buf, n, "lfence"); return pos; }
			if (m == 0xf0u) { snprintf(buf, n, "mfence"); return pos; }
			if (m == 0xf8u) { snprintf(buf, n, "sfence"); return pos; }
			snprintf(buf, n, "db 0x0f, 0xae, 0x%02x", m);
			return pos;
		}

		/* 0F 38 escape: SSE4.1/4.2 & CRC32 */
		if (op2 == 0x38u) {
			if (pos >= len) { snprintf(buf, n, "db 0x0f, 0x38"); return 2; }
			uint8_t op3 = code[pos++];
			if (pfx_f2 && (op3 == 0xf0u || op3 == 0xf1u)) {
				uint8_t dst_sz = rex_w ? X64_SZ64 : X64_SZ32;
				uint8_t src_sz = (op3 == 0xf0u) ? X64_SZ8 : (pfx_66 ? X64_SZ16 : dst_sz);
				if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
					      src_sz, 0, 0, &reg, rm, sizeof rm) < 0)
					return 1;
				snprintf(buf, n, "crc32 %s, %s", dis_gpr(reg, dst_sz, has_rex), rm);
				return pos;
			}
			for (unsigned i = 0; i < X64_SSE__COUNT; i++) {
				const struct sse_desc *d = &sse_tab[i];
				if (d->map == 2u && d->pfx == mand && d->opc == op3) {
					if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
						      X64_SZ64, 1, 0, &reg, rm, sizeof rm) < 0)
						return 1;
					char rstr[16];
					fmt_vec(rstr, sizeof rstr, reg, 0);
					snprintf(buf, n, "%s %s, %s", d->name, rstr, rm);
					return pos;
				}
			}
			snprintf(buf, n, "db 0x0f, 0x38, 0x%02x", op3);
			return pos;
		}

		/* Jcc rel32 */
		if (op2 >= 0x80u && op2 <= 0x8fu && pos + 4 <= len) {
			int32_t rel = (int32_t)rd_le32(code + pos);
			pos += 4;
			snprintf(buf, n, "j%s 0x%llx", cc_names[op2 & 0xfu],
				 (unsigned long long)(pc + pos + (int64_t)rel));
			return pos;
		}
		/* the multi-byte nop (x64_out.c's loop alignment) */
		if (op2 == 0x1fu) {
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      op_sz, 0, 0, &reg, rm, sizeof rm) < 0)
				return 1;
			snprintf(buf, n, "nop %s", rm);
			return pos;
		}
		/* CMOVcc */
		if (op2 >= 0x40u && op2 <= 0x4fu) {
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      op_sz, 0, 0, &reg, rm, sizeof rm) < 0)
				return 1;
			snprintf(buf, n, "cmov%s %s, %s", cc_names[op2 & 0xfu],
				 dis_gpr(reg, op_sz, has_rex), rm);
			return pos;
		}
		/* SETcc */
		if (op2 >= 0x90u && op2 <= 0x9fu) {
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      X64_SZ8, 0, 0, &reg, rm, sizeof rm) < 0)
				return 1;
			snprintf(buf, n, "set%s %s", cc_names[op2 & 0xfu], rm);
			return pos;
		}
		/* BSWAP */
		if (op2 >= 0xc8u && op2 <= 0xcfu) {
			uint8_t r = (uint8_t)((op2 & 7u) | (rex_b ? 8u : 0u));
			snprintf(buf, n, "bswap %s", dis_gpr(r, rex_w ? X64_SZ64 : X64_SZ32, has_rex));
			return pos;
		}
		/* MOVZX / MOVSX */
		if (op2 == 0xb6u || op2 == 0xb7u || op2 == 0xbeu || op2 == 0xbfu) {
			uint8_t src_sz = (op2 == 0xb6u || op2 == 0xbeu) ? X64_SZ8 : X64_SZ16;
			const char *mn = (op2 == 0xb6u || op2 == 0xb7u) ? "movzx" : "movsx";
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      src_sz, 0, 0, &reg, rm, sizeof rm) < 0)
				return 1;
			snprintf(buf, n, "%s %s, %s", mn, dis_gpr(reg, op_sz, has_rex), rm);
			return pos;
		}
		/* IMUL r, r/m */
		if (op2 == 0xafu) {
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      op_sz, 0, 0, &reg, rm, sizeof rm) < 0)
				return 1;
			snprintf(buf, n, "imul %s, %s", dis_gpr(reg, op_sz, has_rex), rm);
			return pos;
		}
		/* LZCNT / TZCNT / POPCNT */
		if (pfx_f3 && (op2 == 0xb8u || op2 == 0xbcu || op2 == 0xbdu)) {
			const char *mn = (op2 == 0xb8u) ? "popcnt" : (op2 == 0xbcu ? "tzcnt" : "lzcnt");
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      op_sz, 0, 0, &reg, rm, sizeof rm) < 0)
				return 1;
			snprintf(buf, n, "%s %s, %s", mn, dis_gpr(reg, op_sz, has_rex), rm);
			return pos;
		}
		/* BT / BTS / BTR / BTC */
		if (op2 == 0xa3u || op2 == 0xabu || op2 == 0xb3u || op2 == 0xbbu) {
			const char *mn = (op2 == 0xa3u) ? "bt" : (op2 == 0xabu ? "bts" : (op2 == 0xb3u ? "btr" : "btc"));
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      op_sz, 0, 0, &reg, rm, sizeof rm) < 0)
				return 1;
			snprintf(buf, n, "%s %s, %s", mn, rm, dis_gpr(reg, op_sz, has_rex));
			return pos;
		}
		if (op2 == 0xbau) {
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      op_sz, 0, 0, &reg, rm, sizeof rm) < 0 || pos >= len)
				return 1;
			uint8_t imm = code[pos++];
			const char *mn = ((reg & 7u) == 4u) ? "bt" : ((reg & 7u) == 5u ? "bts" : ((reg & 7u) == 6u ? "btr" : "btc"));
			snprintf(buf, n, "%s %s, 0x%x", mn, rm, (unsigned)imm);
			return pos;
		}
		/* CMPXCHG / XADD */
		if (op2 == 0xb0u || op2 == 0xb1u || op2 == 0xc0u || op2 == 0xc1u) {
			uint8_t sz = (op2 == 0xb0u || op2 == 0xc0u) ? X64_SZ8 : op_sz;
			const char *mn = (op2 == 0xb0u || op2 == 0xb1u) ? "cmpxchg" : "xadd";
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      sz, 0, 0, &reg, rm, sizeof rm) < 0)
				return 1;
			snprintf(buf, n, "%s%s %s, %s", lock_s, mn, rm, dis_gpr(reg, sz, has_rex));
			return pos;
		}
		/* MOVD / MOVQ gpr <-> xmm */
		if (pfx_66 && (op2 == 0x6eu || op2 == 0x7eu)) {
			uint8_t gsz = rex_w ? X64_SZ64 : X64_SZ32;
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      gsz, 0, 0, &reg, rm, sizeof rm) < 0)
				return 1;
			char xstr[16];
			fmt_vec(xstr, sizeof xstr, reg, 0);
			if (op2 == 0x6eu)
				snprintf(buf, n, "%s %s, %s", rex_w ? "movq" : "movd", xstr, rm);
			else
				snprintf(buf, n, "%s %s, %s", rex_w ? "movq" : "movd", rm, xstr);
			return pos;
		}
		/* CVTSI2SS/SD, CVTTSS2SI/SD2SI */
		if ((pfx_f3 || pfx_f2) && (op2 == 0x2au || op2 == 0x2cu)) {
			uint8_t gsz = rex_w ? X64_SZ64 : X64_SZ32;
			if (op2 == 0x2au) {
				if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
					      gsz, 0, 0, &reg, rm, sizeof rm) < 0)
					return 1;
				char xstr[16];
				fmt_vec(xstr, sizeof xstr, reg, 0);
				snprintf(buf, n, "%s %s, %s", pfx_f3 ? "cvtsi2ss" : "cvtsi2sd", xstr, rm);
			} else {
				if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
					      gsz, 1, 0, &reg, rm, sizeof rm) < 0)
					return 1;
				snprintf(buf, n, "%s %s, %s", pfx_f3 ? "cvttss2si" : "cvttsd2si",
					 dis_gpr(reg, gsz, has_rex), rm);
			}
			return pos;
		}
		/* PMOVMSKB */
		if (pfx_66 && op2 == 0xd7u) {
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      X64_SZ32, 1, 0, &reg, rm, sizeof rm) < 0)
				return 1;
			snprintf(buf, n, "pmovmskb %s, %s", dis_gpr(reg, X64_SZ32, has_rex), rm);
			return pos;
		}
		/* PSHUFD / CMPPS / CMPPD / SHUFPS */
		if ((pfx_66 && (op2 == 0x70u || op2 == 0xc2u)) || (!mand && (op2 == 0xc2u || op2 == 0xc6u))) {
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      X64_SZ64, 1, 0, &reg, rm, sizeof rm) < 0 || pos >= len)
				return 1;
			uint8_t imm = code[pos++];
			char xstr[16];
			fmt_vec(xstr, sizeof xstr, reg, 0);
			static const char *const pred[8] = {"eq", "lt", "le", "unord", "neq", "nlt", "nle", "ord"};
			if (op2 == 0xc2u && imm < 8u)   /* as llvm-objdump names it: cmpltps / cmpltpd */
				snprintf(buf, n, "cmp%s%s %s, %s", pred[imm], pfx_66 ? "pd" : "ps", xstr, rm);
			else
				snprintf(buf, n, "%s %s, %s, 0x%x", op2 == 0x70u ? "pshufd" : op2 == 0xc6u
					 ? "shufps" : pfx_66 ? "cmppd" : "cmpps", xstr, rm, (unsigned)imm);
			return pos;
		}
		/* Packed shifts imm8 */
		if (pfx_66 && (op2 == 0x71u || op2 == 0x72u || op2 == 0x73u)) {
			if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
				      X64_SZ64, 1, 0, &reg, rm, sizeof rm) < 0 || pos >= len)
				return 1;
			uint8_t imm = code[pos++];
			const char *mn = "pshift";
			for (unsigned i = 0; i < X64_PSHIFT__COUNT; i++) {
				if (pshift_tab[i].opc == op2 && pshift_tab[i].ext == (reg & 7u)) {
					mn = pshift_tab[i].name;
					break;
				}
			}
			snprintf(buf, n, "%s %s, 0x%x", mn, rm, (unsigned)imm);
			return pos;
		}
		/* Table-driven SSE2 0F opcodes */
		for (unsigned i = 0; i < X64_SSE__COUNT; i++) {
			const struct sse_desc *d = &sse_tab[i];
			if (d->map != 1u || d->pfx != mand)
				continue;
			if (d->opc == op2 || (d->store_opc && d->store_opc == op2)) {
				int is_store = (d->store_opc && d->store_opc == op2);
				if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
					      X64_SZ64, 1, 0, &reg, rm, sizeof rm) < 0)
					return 1;
				char xstr[16];
				fmt_vec(xstr, sizeof xstr, reg, 0);
				if (is_store)
					snprintf(buf, n, "%s %s, %s", d->name, rm, xstr);
				else
					snprintf(buf, n, "%s %s, %s", d->name, xstr, rm);
				return pos;
			}
		}
		snprintf(buf, n, "db 0x0f, 0x%02x", op2);
		return pos;
	}

	/* Single-byte opcodes */
	if (opc == 0x90u) {
		if (pfx_f3) { snprintf(buf, n, "pause"); return pos; }
		if (!rex_b) { snprintf(buf, n, "nop"); return pos; }
	}
	if (opc == 0xc3u) { snprintf(buf, n, "ret"); return pos; }
	if (opc == 0xccu) { snprintf(buf, n, "int3"); return pos; }
	if (opc == 0x99u) { snprintf(buf, n, "%s", rex_w ? "cqo" : "cdq"); return pos; }

	/* PUSH / POP reg */
	if (opc >= 0x50u && opc <= 0x57u) {
		uint8_t r = (uint8_t)((opc & 7u) | (rex_b ? 8u : 0u));
		snprintf(buf, n, "push %s", gpr64_names[r]);
		return pos;
	}
	if (opc >= 0x58u && opc <= 0x5fu) {
		uint8_t r = (uint8_t)((opc & 7u) | (rex_b ? 8u : 0u));
		snprintf(buf, n, "pop %s", gpr64_names[r]);
		return pos;
	}
	if (opc == 0x6au && pos < len) {
		int8_t imm = (int8_t)code[pos++];
		snprintf(buf, n, "push 0x%x", (unsigned)(int32_t)imm);
		return pos;
	}
	if (opc == 0x68u && pos + 4 <= len) {
		int32_t imm = (int32_t)rd_le32(code + pos);
		pos += 4;
		snprintf(buf, n, "push 0x%x", (unsigned)imm);
		return pos;
	}
	/* XCHG rAX, r */
	if (opc >= 0x90u && opc <= 0x97u) {
		uint8_t r = (uint8_t)((opc & 7u) | (rex_b ? 8u : 0u));
		snprintf(buf, n, "xchg %s, %s", dis_gpr(0, op_sz, has_rex), dis_gpr(r, op_sz, has_rex));
		return pos;
	}
	/* MOV r, imm */
	if (opc >= 0xb0u && opc <= 0xb7u && pos < len) {
		uint8_t r = (uint8_t)((opc & 7u) | (rex_b ? 8u : 0u));
		uint8_t imm = code[pos++];
		snprintf(buf, n, "mov %s, 0x%x", dis_gpr(r, X64_SZ8, has_rex), (unsigned)imm);
		return pos;
	}
	if (opc >= 0xb8u && opc <= 0xbfu) {
		uint8_t r = (uint8_t)((opc & 7u) | (rex_b ? 8u : 0u));
		if (rex_w) {
			if (pos + 8 > len) return 1;
			uint64_t imm = rd_le64(code + pos);
			pos += 8;
			snprintf(buf, n, "movabs %s, 0x%llx", gpr64_names[r], (unsigned long long)imm);
			return pos;
		}
		if (pfx_66) {
			if (pos + 2 > len) return 1;
			uint16_t imm = rd_le16(code + pos);
			pos += 2;
			snprintf(buf, n, "mov %s, 0x%x", gpr16_names[r], (unsigned)imm);
			return pos;
		}
		if (pos + 4 > len) return 1;
		uint32_t imm = rd_le32(code + pos);
		pos += 4;
		snprintf(buf, n, "mov %s, 0x%x", gpr32_names[r], (unsigned)imm);
		return pos;
	}
	/* JMP / CALL rel */
	if (opc == 0xe8u && pos + 4 <= len) {
		int32_t rel = (int32_t)rd_le32(code + pos);
		pos += 4;
		snprintf(buf, n, "call 0x%llx", (unsigned long long)(pc + pos + (int64_t)rel));
		return pos;
	}
	if (opc == 0xe9u && pos + 4 <= len) {
		int32_t rel = (int32_t)rd_le32(code + pos);
		pos += 4;
		snprintf(buf, n, "jmp 0x%llx", (unsigned long long)(pc + pos + (int64_t)rel));
		return pos;
	}
	if (opc == 0xebu && pos < len) {
		int8_t rel = (int8_t)code[pos++];
		snprintf(buf, n, "jmp 0x%llx", (unsigned long long)(pc + pos + (int64_t)rel));
		return pos;
	}
	if (opc >= 0x70u && opc <= 0x7fu && pos < len) {
		int8_t rel = (int8_t)code[pos++];
		snprintf(buf, n, "j%s 0x%llx", cc_names[opc & 0xfu],
			 (unsigned long long)(pc + pos + (int64_t)rel));
		return pos;
	}

	/* Standard ALU r/m,r | r,r/m | rAX,imm */
	if ((opc & 0xc0u) == 0x00u && (opc & 7u) <= 5u) {
		uint8_t aop = (opc >> 3) & 7u;
		uint8_t low = opc & 7u;
		uint8_t sz = (low == 0u || low == 2u || low == 4u) ? X64_SZ8 : op_sz;
		if (low == 4u || low == 5u) {
			uint64_t imm = 0;
			if (sz == X64_SZ8) { if (pos >= len) return 1; imm = code[pos++]; }
			else if (sz == X64_SZ16) { if (pos + 2 > len) return 1; imm = rd_le16(code + pos); pos += 2; }
			else { if (pos + 4 > len) return 1; imm = rd_le32(code + pos); pos += 4; }
			snprintf(buf, n, "%s %s, 0x%llx", alu_names[aop], dis_gpr(0, sz, has_rex),
				 (unsigned long long)imm);
			return pos;
		}
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
			      sz, 0, 0, &reg, rm, sizeof rm) < 0)
			return 1;
		if (low == 0u || low == 1u)
			snprintf(buf, n, "%s%s %s, %s", lock_s, alu_names[aop], rm, dis_gpr(reg, sz, has_rex));
		else
			snprintf(buf, n, "%s %s, %s", alu_names[aop], dis_gpr(reg, sz, has_rex), rm);
		return pos;
	}
	/* ALU r/m, imm */
	if (opc == 0x80u || opc == 0x81u || opc == 0x83u) {
		uint8_t sz = (opc == 0x80u) ? X64_SZ8 : op_sz;
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
			      sz, 0, 0, &reg, rm, sizeof rm) < 0)
			return 1;
		int64_t imm = 0;
		if (opc == 0x80u) { if (pos >= len) return 1; imm = code[pos++]; }
		else if (opc == 0x83u) { if (pos >= len) return 1; imm = (int8_t)code[pos++]; }
		else if (sz == X64_SZ16) { if (pos + 2 > len) return 1; imm = rd_le16(code + pos); pos += 2; }
		else { if (pos + 4 > len) return 1; imm = (int32_t)rd_le32(code + pos); pos += 4; }
		snprintf(buf, n, "%s%s %s, 0x%llx", lock_s, alu_names[reg & 7u], rm,
			 (unsigned long long)(uint64_t)(imm & 0xffffffffull));
		return pos;
	}
	/* MOV r/m,r | r,r/m | r/m,imm */
	if (opc == 0x88u || opc == 0x89u || opc == 0x8au || opc == 0x8bu) {
		uint8_t sz = (opc == 0x88u || opc == 0x8au) ? X64_SZ8 : op_sz;
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
			      sz, 0, 0, &reg, rm, sizeof rm) < 0)
			return 1;
		if (opc == 0x88u || opc == 0x89u)
			snprintf(buf, n, "mov %s, %s", rm, dis_gpr(reg, sz, has_rex));
		else
			snprintf(buf, n, "mov %s, %s", dis_gpr(reg, sz, has_rex), rm);
		return pos;
	}
	if (opc == 0xc6u || opc == 0xc7u) {
		uint8_t sz = (opc == 0xc6u) ? X64_SZ8 : op_sz;
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
			      sz, 0, 0, &reg, rm, sizeof rm) < 0)
			return 1;
		uint32_t imm = 0;
		if (sz == X64_SZ8) { if (pos >= len) return 1; imm = code[pos++]; }
		else if (sz == X64_SZ16) { if (pos + 2 > len) return 1; imm = rd_le16(code + pos); pos += 2; }
		else { if (pos + 4 > len) return 1; imm = rd_le32(code + pos); pos += 4; }
		snprintf(buf, n, "mov %s, 0x%x", rm, (unsigned)imm);
		return pos;
	}
	/* LEA / MOVSXD */
	if (opc == 0x8du || opc == 0x63u) {
		uint8_t msz = (opc == 0x63u) ? X64_SZ32 : op_sz;
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
			      msz, 0, 0, &reg, rm, sizeof rm) < 0)
			return 1;
		snprintf(buf, n, "%s %s, %s", opc == 0x8du ? "lea" : "movsxd",
			 dis_gpr(reg, op_sz, has_rex), rm);
		return pos;
	}
	/* TEST / XCHG */
	if (opc == 0x84u || opc == 0x85u || opc == 0x86u || opc == 0x87u) {
		uint8_t sz = (opc == 0x84u || opc == 0x86u) ? X64_SZ8 : op_sz;
		const char *mn = (opc == 0x84u || opc == 0x85u) ? "test" : "xchg";
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
			      sz, 0, 0, &reg, rm, sizeof rm) < 0)
			return 1;
		snprintf(buf, n, "%s %s, %s", mn, rm, dis_gpr(reg, sz, has_rex));
		return pos;
	}
	if (opc == 0xa8u || opc == 0xa9u) {
		uint8_t sz = (opc == 0xa8u) ? X64_SZ8 : op_sz;
		uint32_t imm = 0;
		if (sz == X64_SZ8) { if (pos >= len) return 1; imm = code[pos++]; }
		else if (sz == X64_SZ16) { if (pos + 2 > len) return 1; imm = rd_le16(code + pos); pos += 2; }
		else { if (pos + 4 > len) return 1; imm = rd_le32(code + pos); pos += 4; }
		snprintf(buf, n, "test %s, 0x%x", dis_gpr(0, sz, has_rex), (unsigned)imm);
		return pos;
	}
	/* IMUL r, r/m, imm */
	if (opc == 0x69u || opc == 0x6bu) {
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
			      op_sz, 0, 0, &reg, rm, sizeof rm) < 0)
			return 1;
		int32_t imm = 0;
		if (opc == 0x6bu) { if (pos >= len) return 1; imm = (int8_t)code[pos++]; }
		else if (op_sz == X64_SZ16) { if (pos + 2 > len) return 1; imm = (int16_t)rd_le16(code + pos); pos += 2; }
		else { if (pos + 4 > len) return 1; imm = (int32_t)rd_le32(code + pos); pos += 4; }
		snprintf(buf, n, "imul %s, %s, 0x%x", dis_gpr(reg, op_sz, has_rex), rm, (unsigned)imm);
		return pos;
	}
	/* Shifts */
	if (opc == 0xc0u || opc == 0xc1u || opc == 0xd0u || opc == 0xd1u || opc == 0xd2u || opc == 0xd3u) {
		uint8_t sz = (opc & 1u) ? op_sz : X64_SZ8;
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
			      sz, 0, 0, &reg, rm, sizeof rm) < 0)
			return 1;
		if (opc == 0xc0u || opc == 0xc1u) {
			if (pos >= len) return 1;
			uint8_t imm = code[pos++];
			snprintf(buf, n, "%s %s, 0x%x", shift_names[reg & 7u], rm, (unsigned)imm);
		} else if (opc == 0xd0u || opc == 0xd1u) {
			snprintf(buf, n, "%s %s, 1", shift_names[reg & 7u], rm);
		} else {
			snprintf(buf, n, "%s %s, cl", shift_names[reg & 7u], rm);
		}
		return pos;
	}
	/* Group 3: F6 / F7 (test, not, neg, mul, imul, div, idiv) */
	if (opc == 0xf6u || opc == 0xf7u) {
		uint8_t sz = (opc == 0xf6u) ? X64_SZ8 : op_sz;
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
			      sz, 0, 0, &reg, rm, sizeof rm) < 0)
			return 1;
		uint8_t ext = reg & 7u;
		if (ext == 0u || ext == 1u) {
			uint32_t imm = 0;
			if (sz == X64_SZ8) { if (pos >= len) return 1; imm = code[pos++]; }
			else if (sz == X64_SZ16) { if (pos + 2 > len) return 1; imm = rd_le16(code + pos); pos += 2; }
			else { if (pos + 4 > len) return 1; imm = rd_le32(code + pos); pos += 4; }
			snprintf(buf, n, "test %s, 0x%x", rm, (unsigned)imm);
		} else {
			static const char *const un[8] = {
				"test", "test", "not", "neg", "mul", "imul", "div", "idiv"
			};
			snprintf(buf, n, "%s %s", un[ext], rm);
		}
		return pos;
	}
	/* Group 5: FF (call r/m64, jmp r/m64, push r/m64) */
	if (opc == 0xffu) {
		if (dis_modrm(code, len, &pos, rex_r, rex_x, rex_b, has_rex,
			      X64_SZ64, 0, 0, &reg, rm, sizeof rm) < 0)
			return 1;
		uint8_t ext = reg & 7u;
		const char *mn = (ext == 2u) ? "call" : (ext == 4u ? "jmp" : (ext == 6u ? "push" : "ff"));
		snprintf(buf, n, "%s %s", mn, rm);
		return pos;
	}

	snprintf(buf, n, "db 0x%02x", opc);
	return pos;
}
