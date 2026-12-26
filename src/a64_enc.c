#include "a64_enc.h"

#include <assert.h>
#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* ---- Internal helpers --------------------------------------------------------- */

static inline uint32_t ureg(int r)
{
	assert(r >= 0 && r <= 31);
	return (uint32_t)r;
}

static inline uint32_t usf(int sf)
{
	assert(sf == 0 || sf == 1);
	return (uint32_t)sf;
}

static inline uint32_t uq(int q)
{
	assert(q == 0 || q == 1);
	return (uint32_t)q;
}

static inline uint32_t uarr_q(int arr)
{
	assert(arr >= A64_ARR_8B && arr <= A64_ARR_2D);
	return (uint32_t)arr & 1u;
}

static inline uint32_t uarr_sz(int arr)
{
	assert(arr >= A64_ARR_8B && arr <= A64_ARR_2D);
	return ((uint32_t)arr >> 1) & 3u;
}

static int64_t sext(uint32_t v, unsigned bits)
{
	uint64_t mask = (1ULL << bits) - 1u;
	uint64_t sign = 1ULL << (bits - 1u);
	uint64_t u = (uint64_t)v & mask;
	return (int64_t)((u ^ sign) - sign);
}

static unsigned ctz64(uint64_t x)
{
	unsigned n = 0;
	assert(x != 0);
	while ((x & 1u) == 0) {
		x >>= 1;
		n++;
	}
	return n;
}

static unsigned popcnt64(uint64_t x)
{
	unsigned n = 0;
	while (x != 0) {
		x &= x - 1u;
		n++;
	}
	return n;
}

/* ---- 1. Logical bitmask immediate encoder & decoder --------------------------- */

int a64_encode_bitmask(uint64_t val, int sf, uint32_t *out)
{
	unsigned size, ones, immr, imms, nbit;
	uint64_t mask, smask;

	assert(sf == 0 || sf == 1);
	size = sf ? 64u : 32u;
	mask = sf ? UINT64_MAX : 0xFFFFFFFFULL;
	val &= mask;
	if (val == 0 || val == mask)
		return 0;

	/* Shrink to the smallest repeating element width in {2,4,8,16,32,64}. */
	while (size > 2u) {
		unsigned half = size / 2u;
		uint64_t hmask = (1ULL << half) - 1u;
		if ((val & hmask) == ((val >> half) & hmask)) {
			size = half;
			val &= hmask;
		} else {
			break;
		}
	}

	smask = (size == 64u) ? UINT64_MAX : ((1ULL << size) - 1u);
	if ((val & 1u) == 0) {
		unsigned tz = ctz64(val);
		uint64_t u = val >> tz;
		if ((u & (u + 1u)) != 0)
			return 0;
		ones = popcnt64(u);
		immr = (size - tz) & (size - 1u);
	} else {
		uint64_t inv = (~val) & smask;
		unsigned tz_inv = ctz64(inv);
		uint64_t u_inv = inv >> tz_inv;
		unsigned zeros, start;
		if ((u_inv & (u_inv + 1u)) != 0)
			return 0;
		zeros = popcnt64(u_inv);
		ones = size - zeros;
		start = tz_inv + zeros;
		immr = (size - start) & (size - 1u);
	}

	nbit = (size == 64u) ? 1u : 0u;
	imms = ((0u - (size << 1)) & 0x3Fu) | (ones - 1u);
	if (out != NULL)
		*out = (nbit << 12) | (immr << 6) | imms;
	return 1;
}

int a64_decode_bitmask(int sf, uint32_t imm13, uint64_t *out)
{
	unsigned nbit = (imm13 >> 12) & 1u;
	unsigned immr = (imm13 >> 6) & 0x3Fu;
	unsigned imms = imm13 & 0x3Fu;
	unsigned combined, len, levels, s, r, esize, width;
	uint64_t smask, welem, rot, res;

	if ((imm13 & ~0x1FFFu) != 0)
		return 0;
	if (!sf && nbit)
		return 0;

	combined = (nbit << 6) | (~imms & 0x3Fu);
	if (combined == 0)
		return 0;
	len = 0;
	while ((combined >> (len + 1u)) != 0)
		len++;
	if (len < 1u)
		return 0;

	levels = (1u << len) - 1u;
	s = imms & levels;
	r = immr & levels;
	if (s == levels)
		return 0;

	esize = 1u << len;
	smask = (esize == 64u) ? UINT64_MAX : ((1ULL << esize) - 1u);
	welem = (1ULL << (s + 1u)) - 1u;
	if (r == 0)
		rot = welem;
	else
		rot = ((welem >> r) | (welem << (esize - r))) & smask;

	width = sf ? 64u : 32u;
	res = rot;
	while (esize < width) {
		res |= res << esize;
		esize <<= 1;
	}
	if (!sf)
		res &= 0xFFFFFFFFULL;
	if (out != NULL)
		*out = res;
	return 1;
}

/* ---- 2. Data processing (immediate) ------------------------------------------- */

static uint32_t enc_addsub_imm(uint32_t base, int sf, int rd, int rn,
			       uint32_t imm12, int shift12)
{
	assert(imm12 <= 0xFFFu);
	assert(shift12 == 0 || shift12 == 1);
	return base | (usf(sf) << 31) | ((uint32_t)shift12 << 22) |
	       (imm12 << 10) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_add_imm(int sf, int rd, int rn, uint32_t imm12, int shift12)
{
	return enc_addsub_imm(0x11000000u, sf, rd, rn, imm12, shift12);
}

uint32_t a64_adds_imm(int sf, int rd, int rn, uint32_t imm12, int shift12)
{
	return enc_addsub_imm(0x31000000u, sf, rd, rn, imm12, shift12);
}

uint32_t a64_sub_imm(int sf, int rd, int rn, uint32_t imm12, int shift12)
{
	return enc_addsub_imm(0x51000000u, sf, rd, rn, imm12, shift12);
}

uint32_t a64_subs_imm(int sf, int rd, int rn, uint32_t imm12, int shift12)
{
	return enc_addsub_imm(0x71000000u, sf, rd, rn, imm12, shift12);
}

uint32_t a64_cmp_imm(int sf, int rn, uint32_t imm12, int shift12)
{
	return a64_subs_imm(sf, A64_XZR, rn, imm12, shift12);
}

uint32_t a64_cmn_imm(int sf, int rn, uint32_t imm12, int shift12)
{
	return a64_adds_imm(sf, A64_XZR, rn, imm12, shift12);
}

uint32_t a64_mov_sp(int sf, int rd, int rn)
{
	return a64_add_imm(sf, rd, rn, 0, 0);
}

static uint32_t enc_log_imm(uint32_t base, int sf, int rd, int rn, uint32_t imm13)
{
	assert((imm13 & ~0x1FFFu) == 0);
	assert(sf || ((imm13 >> 12) == 0));
	return base | (usf(sf) << 31) | (imm13 << 10) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_and_imm(int sf, int rd, int rn, uint32_t imm13)
{
	return enc_log_imm(0x12000000u, sf, rd, rn, imm13);
}

uint32_t a64_orr_imm(int sf, int rd, int rn, uint32_t imm13)
{
	return enc_log_imm(0x32000000u, sf, rd, rn, imm13);
}

uint32_t a64_eor_imm(int sf, int rd, int rn, uint32_t imm13)
{
	return enc_log_imm(0x52000000u, sf, rd, rn, imm13);
}

uint32_t a64_ands_imm(int sf, int rd, int rn, uint32_t imm13)
{
	return enc_log_imm(0x72000000u, sf, rd, rn, imm13);
}

uint32_t a64_tst_imm(int sf, int rn, uint32_t imm13)
{
	return a64_ands_imm(sf, A64_XZR, rn, imm13);
}

static uint32_t enc_movw(uint32_t base, int sf, int rd, uint16_t imm16, unsigned hw)
{
	assert(hw < (sf ? 4u : 2u));
	return base | (usf(sf) << 31) | (hw << 21) | ((uint32_t)imm16 << 5) | ureg(rd);
}

uint32_t a64_movn(int sf, int rd, uint16_t imm16, unsigned hw)
{
	return enc_movw(0x12800000u, sf, rd, imm16, hw);
}

uint32_t a64_movz(int sf, int rd, uint16_t imm16, unsigned hw)
{
	return enc_movw(0x52800000u, sf, rd, imm16, hw);
}

uint32_t a64_movk(int sf, int rd, uint16_t imm16, unsigned hw)
{
	return enc_movw(0x72800000u, sf, rd, imm16, hw);
}

static uint32_t enc_pcrel(uint32_t op, int rd, int32_t imm21)
{
	uint32_t u;
	assert(imm21 >= -(1 << 20) && imm21 <= (1 << 20) - 1);
	u = (uint32_t)imm21 & 0x1FFFFFu;
	return (op << 31) | ((u & 3u) << 29) | 0x10000000u |
	       (((u >> 2) & 0x7FFFFu) << 5) | ureg(rd);
}

uint32_t a64_adr(int rd, int32_t off)
{
	return enc_pcrel(0u, rd, off);
}

uint32_t a64_adrp(int rd, int64_t off)
{
	int64_t pages;
	assert((off & 0xFFF) == 0);
	pages = off >> 12;
	assert(pages >= -(1LL << 20) && pages <= (1LL << 20) - 1);
	return enc_pcrel(1u, rd, (int32_t)pages);
}

static uint32_t enc_bfm(uint32_t base, int sf, int rd, int rn,
			unsigned immr, unsigned imms)
{
	unsigned width = sf ? 64u : 32u;
	assert(immr < width && imms < width);
	return base | (usf(sf) << 31) | (usf(sf) << 22) |
	       (immr << 16) | (imms << 10) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_sbfm(int sf, int rd, int rn, unsigned immr, unsigned imms)
{
	return enc_bfm(0x13000000u, sf, rd, rn, immr, imms);
}

uint32_t a64_bfm(int sf, int rd, int rn, unsigned immr, unsigned imms)
{
	return enc_bfm(0x33000000u, sf, rd, rn, immr, imms);
}

uint32_t a64_ubfm(int sf, int rd, int rn, unsigned immr, unsigned imms)
{
	return enc_bfm(0x53000000u, sf, rd, rn, immr, imms);
}

uint32_t a64_lsl_imm(int sf, int rd, int rn, unsigned shift)
{
	unsigned width = sf ? 64u : 32u;
	assert(shift < width);
	if (shift == 0)
		return a64_ubfm(sf, rd, rn, 0, width - 1u);
	return a64_ubfm(sf, rd, rn, (width - shift) & (width - 1u), width - 1u - shift);
}

uint32_t a64_lsr_imm(int sf, int rd, int rn, unsigned shift)
{
	unsigned width = sf ? 64u : 32u;
	assert(shift < width);
	return a64_ubfm(sf, rd, rn, shift, width - 1u);
}

uint32_t a64_asr_imm(int sf, int rd, int rn, unsigned shift)
{
	unsigned width = sf ? 64u : 32u;
	assert(shift < width);
	return a64_sbfm(sf, rd, rn, shift, width - 1u);
}

uint32_t a64_ubfx(int sf, int rd, int rn, unsigned lsb, unsigned width)
{
	unsigned regw = sf ? 64u : 32u;
	assert(width >= 1u && lsb + width <= regw);
	return a64_ubfm(sf, rd, rn, lsb, lsb + width - 1u);
}

uint32_t a64_sbfx(int sf, int rd, int rn, unsigned lsb, unsigned width)
{
	unsigned regw = sf ? 64u : 32u;
	assert(width >= 1u && lsb + width <= regw);
	return a64_sbfm(sf, rd, rn, lsb, lsb + width - 1u);
}

uint32_t a64_bfi(int sf, int rd, int rn, unsigned lsb, unsigned width)
{
	unsigned regw = sf ? 64u : 32u;
	assert(width >= 1u && lsb + width <= regw);
	return a64_bfm(sf, rd, rn, (regw - lsb) & (regw - 1u), width - 1u);
}

uint32_t a64_bfxil(int sf, int rd, int rn, unsigned lsb, unsigned width)
{
	unsigned regw = sf ? 64u : 32u;
	assert(width >= 1u && lsb + width <= regw);
	return a64_bfm(sf, rd, rn, lsb, lsb + width - 1u);
}

uint32_t a64_sxtb(int sf, int rd, int rn)
{
	return a64_sbfm(sf, rd, rn, 0, 7);
}

uint32_t a64_sxth(int sf, int rd, int rn)
{
	return a64_sbfm(sf, rd, rn, 0, 15);
}

uint32_t a64_sxtw(int rd, int rn)
{
	return a64_sbfm(1, rd, rn, 0, 31);
}

uint32_t a64_uxtb(int rd, int rn)
{
	return a64_ubfm(0, rd, rn, 0, 7);
}

uint32_t a64_uxth(int rd, int rn)
{
	return a64_ubfm(0, rd, rn, 0, 15);
}

uint32_t a64_extr(int sf, int rd, int rn, int rm, unsigned lsb)
{
	unsigned width = sf ? 64u : 32u;
	assert(lsb < width);
	return 0x13800000u | (usf(sf) << 31) | (usf(sf) << 22) |
	       (ureg(rm) << 16) | (lsb << 10) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_ror_imm(int sf, int rd, int rn, unsigned shift)
{
	return a64_extr(sf, rd, rn, rn, shift);
}

/* ---- 3. Data processing (register) -------------------------------------------- */

static uint32_t enc_addsub_reg(uint32_t base, int sf, int rd, int rn, int rm,
			       int shift, unsigned imm6)
{
	unsigned width = sf ? 64u : 32u;
	assert(shift >= A64_LSL && shift <= A64_ASR);
	assert(imm6 < width);
	return base | (usf(sf) << 31) | ((uint32_t)shift << 22) |
	       (ureg(rm) << 16) | (imm6 << 10) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_add_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_addsub_reg(0x0B000000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_adds_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_addsub_reg(0x2B000000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_sub_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_addsub_reg(0x4B000000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_subs_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_addsub_reg(0x6B000000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_cmp_reg(int sf, int rn, int rm, int shift, unsigned imm6)
{
	return a64_subs_reg(sf, A64_XZR, rn, rm, shift, imm6);
}

uint32_t a64_cmn_reg(int sf, int rn, int rm, int shift, unsigned imm6)
{
	return a64_adds_reg(sf, A64_XZR, rn, rm, shift, imm6);
}

uint32_t a64_neg_reg(int sf, int rd, int rm, int shift, unsigned imm6)
{
	return a64_sub_reg(sf, rd, A64_XZR, rm, shift, imm6);
}

uint32_t a64_negs_reg(int sf, int rd, int rm, int shift, unsigned imm6)
{
	return a64_subs_reg(sf, rd, A64_XZR, rm, shift, imm6);
}

static uint32_t enc_addsub_ext(uint32_t base, int sf, int rd, int rn, int rm,
			       int ext, unsigned imm3)
{
	assert(ext >= A64_UXTB && ext <= A64_SXTX);
	assert(imm3 <= 4u);
	return base | (usf(sf) << 31) | 0x00200000u | (ureg(rm) << 16) |
	       ((uint32_t)ext << 13) | (imm3 << 10) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_add_ext(int sf, int rd, int rn, int rm, int ext, unsigned imm3)
{
	return enc_addsub_ext(0x0B000000u, sf, rd, rn, rm, ext, imm3);
}

uint32_t a64_adds_ext(int sf, int rd, int rn, int rm, int ext, unsigned imm3)
{
	return enc_addsub_ext(0x2B000000u, sf, rd, rn, rm, ext, imm3);
}

uint32_t a64_sub_ext(int sf, int rd, int rn, int rm, int ext, unsigned imm3)
{
	return enc_addsub_ext(0x4B000000u, sf, rd, rn, rm, ext, imm3);
}

uint32_t a64_subs_ext(int sf, int rd, int rn, int rm, int ext, unsigned imm3)
{
	return enc_addsub_ext(0x6B000000u, sf, rd, rn, rm, ext, imm3);
}

static uint32_t enc_log_reg(uint32_t base, int sf, int rd, int rn, int rm,
			    int shift, unsigned imm6)
{
	unsigned width = sf ? 64u : 32u;
	assert(shift >= A64_LSL && shift <= A64_ROR);
	assert(imm6 < width);
	return base | (usf(sf) << 31) | ((uint32_t)shift << 22) |
	       (ureg(rm) << 16) | (imm6 << 10) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_and_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_log_reg(0x0A000000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_bic_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_log_reg(0x0A200000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_orr_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_log_reg(0x2A000000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_orn_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_log_reg(0x2A200000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_eor_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_log_reg(0x4A000000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_eon_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_log_reg(0x4A200000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_ands_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_log_reg(0x6A000000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_bics_reg(int sf, int rd, int rn, int rm, int shift, unsigned imm6)
{
	return enc_log_reg(0x6A200000u, sf, rd, rn, rm, shift, imm6);
}

uint32_t a64_mov_reg(int sf, int rd, int rm)
{
	return a64_orr_reg(sf, rd, A64_XZR, rm, A64_LSL, 0);
}

uint32_t a64_mvn_reg(int sf, int rd, int rm)
{
	return a64_orn_reg(sf, rd, A64_XZR, rm, A64_LSL, 0);
}

uint32_t a64_tst_reg(int sf, int rn, int rm, int shift, unsigned imm6)
{
	return a64_ands_reg(sf, A64_XZR, rn, rm, shift, imm6);
}

static uint32_t enc_dp2(uint32_t opcode, int sf, int rd, int rn, int rm)
{
	return 0x1AC00000u | (usf(sf) << 31) | (ureg(rm) << 16) |
	       (opcode << 10) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_crc32cx(int rd, int rn, int rm) { return enc_dp2(0x17u, 1, rd, rn, rm); }
uint32_t a64_udiv(int sf, int rd, int rn, int rm) { return enc_dp2(0x02u, sf, rd, rn, rm); }
uint32_t a64_sdiv(int sf, int rd, int rn, int rm) { return enc_dp2(0x03u, sf, rd, rn, rm); }
uint32_t a64_lslv(int sf, int rd, int rn, int rm) { return enc_dp2(0x08u, sf, rd, rn, rm); }
uint32_t a64_lsrv(int sf, int rd, int rn, int rm) { return enc_dp2(0x09u, sf, rd, rn, rm); }
uint32_t a64_asrv(int sf, int rd, int rn, int rm) { return enc_dp2(0x0Au, sf, rd, rn, rm); }
uint32_t a64_rorv(int sf, int rd, int rn, int rm) { return enc_dp2(0x0Bu, sf, rd, rn, rm); }

static uint32_t enc_dp3(uint32_t base, int sf, int rd, int rn, int rm, int ra)
{
	return base | (usf(sf) << 31) | (ureg(rm) << 16) |
	       (ureg(ra) << 10) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_madd(int sf, int rd, int rn, int rm, int ra)
{
	return enc_dp3(0x1B000000u, sf, rd, rn, rm, ra);
}

uint32_t a64_msub(int sf, int rd, int rn, int rm, int ra)
{
	return enc_dp3(0x1B008000u, sf, rd, rn, rm, ra);
}

uint32_t a64_mul(int sf, int rd, int rn, int rm)
{
	return a64_madd(sf, rd, rn, rm, A64_XZR);
}

uint32_t a64_smaddl(int rd, int rn, int rm, int ra)
{
	return enc_dp3(0x1B200000u, 1, rd, rn, rm, ra);
}

uint32_t a64_umaddl(int rd, int rn, int rm, int ra)
{
	return enc_dp3(0x1BA00000u, 1, rd, rn, rm, ra);
}

uint32_t a64_smull(int rd, int rn, int rm)
{
	return a64_smaddl(rd, rn, rm, A64_XZR);
}

uint32_t a64_umull(int rd, int rn, int rm)
{
	return a64_umaddl(rd, rn, rm, A64_XZR);
}

uint32_t a64_smulh(int rd, int rn, int rm)
{
	return enc_dp3(0x1B400000u, 1, rd, rn, rm, A64_XZR);
}

uint32_t a64_umulh(int rd, int rn, int rm)
{
	return enc_dp3(0x1BC00000u, 1, rd, rn, rm, A64_XZR);
}

static uint32_t enc_csel(uint32_t base, int sf, int rd, int rn, int rm, int cond)
{
	assert(cond >= A64_EQ && cond <= A64_NV);
	return base | (usf(sf) << 31) | (ureg(rm) << 16) |
	       ((uint32_t)cond << 12) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_csel(int sf, int rd, int rn, int rm, int cond)
{
	return enc_csel(0x1A800000u, sf, rd, rn, rm, cond);
}

uint32_t a64_csinc(int sf, int rd, int rn, int rm, int cond)
{
	return enc_csel(0x1A800400u, sf, rd, rn, rm, cond);
}

uint32_t a64_csinv(int sf, int rd, int rn, int rm, int cond)
{
	return enc_csel(0x5A800000u, sf, rd, rn, rm, cond);
}

uint32_t a64_csneg(int sf, int rd, int rn, int rm, int cond)
{
	return enc_csel(0x5A800400u, sf, rd, rn, rm, cond);
}

uint32_t a64_cset(int sf, int rd, int cond)
{
	assert(cond >= A64_EQ && cond < A64_AL);
	return a64_csinc(sf, rd, A64_XZR, A64_XZR, cond ^ 1);
}

uint32_t a64_csetm(int sf, int rd, int cond)
{
	assert(cond >= A64_EQ && cond < A64_AL);
	return a64_csinv(sf, rd, A64_XZR, A64_XZR, cond ^ 1);
}

uint32_t a64_cinc(int sf, int rd, int rn, int cond)
{
	assert(cond >= A64_EQ && cond < A64_AL);
	return a64_csinc(sf, rd, rn, rn, cond ^ 1);
}

static uint32_t enc_dp1(uint32_t opcode, int sf, int rd, int rn)
{
	return 0x5AC00000u | (usf(sf) << 31) | (opcode << 10) |
	       (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_rbit(int sf, int rd, int rn)  { return enc_dp1(0x00u, sf, rd, rn); }
uint32_t a64_rev16(int sf, int rd, int rn) { return enc_dp1(0x01u, sf, rd, rn); }
uint32_t a64_rev32(int rd, int rn)         { return enc_dp1(0x02u, 1, rd, rn); }
uint32_t a64_rev(int sf, int rd, int rn)   { return enc_dp1(sf ? 0x03u : 0x02u, sf, rd, rn); }
uint32_t a64_clz(int sf, int rd, int rn)   { return enc_dp1(0x04u, sf, rd, rn); }

/* ---- 4. Branches, exceptions, system ------------------------------------------ */

static uint32_t enc_b26(uint32_t base, int32_t off)
{
	int32_t imm26;
	assert((off & 3) == 0);
	imm26 = off >> 2;
	assert(imm26 >= -(1 << 25) && imm26 <= (1 << 25) - 1);
	return base | ((uint32_t)imm26 & 0x03FFFFFFu);
}

uint32_t a64_b(int32_t off)  { return enc_b26(0x14000000u, off); }
uint32_t a64_bl(int32_t off) { return enc_b26(0x94000000u, off); }

static uint32_t enc_imm19(int32_t off)
{
	int32_t imm19;
	assert((off & 3) == 0);
	imm19 = off >> 2;
	assert(imm19 >= -(1 << 18) && imm19 <= (1 << 18) - 1);
	return ((uint32_t)imm19 & 0x7FFFFu) << 5;
}

uint32_t a64_b_cond(int cond, int32_t off)
{
	assert(cond >= A64_EQ && cond <= A64_NV);
	return 0x54000000u | enc_imm19(off) | (uint32_t)cond;
}

uint32_t a64_cbz(int sf, int rt, int32_t off)
{
	return 0x34000000u | (usf(sf) << 31) | enc_imm19(off) | ureg(rt);
}

uint32_t a64_cbnz(int sf, int rt, int32_t off)
{
	return 0x35000000u | (usf(sf) << 31) | enc_imm19(off) | ureg(rt);
}

static uint32_t enc_tbz(uint32_t op, int rt, unsigned bit, int32_t off)
{
	int32_t imm14;
	assert(bit < 64u);
	assert((off & 3) == 0);
	imm14 = off >> 2;
	assert(imm14 >= -(1 << 13) && imm14 <= (1 << 13) - 1);
	return 0x36000000u | (op << 24) | ((bit >> 5) << 31) |
	       ((bit & 31u) << 19) | (((uint32_t)imm14 & 0x3FFFu) << 5) | ureg(rt);
}

uint32_t a64_tbz(int rt, unsigned bit, int32_t off)  { return enc_tbz(0u, rt, bit, off); }
uint32_t a64_tbnz(int rt, unsigned bit, int32_t off) { return enc_tbz(1u, rt, bit, off); }

uint32_t a64_br(int rn)  { return 0xD61F0000u | (ureg(rn) << 5); }
uint32_t a64_blr(int rn) { return 0xD63F0000u | (ureg(rn) << 5); }
uint32_t a64_ret(int rn) { return 0xD65F0000u | (ureg(rn) << 5); }

uint32_t a64_svc(uint16_t imm16) { return 0xD4000001u | ((uint32_t)imm16 << 5); }
uint32_t a64_brk(uint16_t imm16) { return 0xD4200000u | ((uint32_t)imm16 << 5); }
uint32_t a64_nop(void)           { return 0xD503201Fu; }
uint32_t a64_yield(void)         { return 0xD503203Fu; }

uint32_t a64_clrex(int crm)
{
	assert(crm >= 0 && crm <= 15);
	return 0xD503305Fu | ((uint32_t)crm << 8);
}

uint32_t a64_dsb(int opt)
{
	assert(opt >= 0 && opt <= 15);
	return 0xD503309Fu | ((uint32_t)opt << 8);
}

uint32_t a64_dmb(int opt)
{
	assert(opt >= 0 && opt <= 15);
	return 0xD50330BFu | ((uint32_t)opt << 8);
}

uint32_t a64_isb(int opt)
{
	assert(opt >= 0 && opt <= 15);
	return 0xD50330DFu | ((uint32_t)opt << 8);
}

uint32_t a64_mrs(int rt, uint32_t sysreg)
{
	assert((sysreg >> 14) == 2u || (sysreg >> 14) == 3u);
	return 0xD5300000u | ((sysreg & 0x7FFFu) << 5) | ureg(rt);
}

uint32_t a64_msr(uint32_t sysreg, int rt)
{
	assert((sysreg >> 14) == 2u || (sysreg >> 14) == 3u);
	return 0xD5100000u | ((sysreg & 0x7FFFu) << 5) | ureg(rt);
}

/* ---- 5. Loads & stores -------------------------------------------------------- */

static uint32_t enc_ls_uimm(uint32_t size, uint32_t v, uint32_t opc, unsigned shift,
			    int rt, int rn, uint32_t off)
{
	uint32_t imm12;
	assert((off & ((1u << shift) - 1u)) == 0);
	imm12 = off >> shift;
	assert(imm12 <= 0xFFFu);
	return 0x39000000u | (size << 30) | (v << 26) | (opc << 22) |
	       (imm12 << 10) | (ureg(rn) << 5) | ureg(rt);
}

static uint32_t enc_ls_imm9(uint32_t size, uint32_t v, uint32_t opc, uint32_t mode,
			    int rt, int rn, int32_t off)
{
	assert(off >= -256 && off <= 255);
	return 0x38000000u | (size << 30) | (v << 26) | (opc << 22) |
	       (((uint32_t)off & 0x1FFu) << 12) | (mode << 10) |
	       (ureg(rn) << 5) | ureg(rt);
}

static uint32_t enc_ls_reg(uint32_t size, uint32_t v, uint32_t opc,
			   int rt, int rn, int rm, int ext, int scale)
{
	assert(ext == A64_UXTW || ext == A64_UXTX || ext == A64_SXTW || ext == A64_SXTX);
	assert(scale == 0 || scale == 1);
	return 0x38200800u | (size << 30) | (v << 26) | (opc << 22) |
	       (ureg(rm) << 16) | ((uint32_t)ext << 13) | ((uint32_t)scale << 12) |
	       (ureg(rn) << 5) | ureg(rt);
}

uint32_t a64_ldr_uimm(int sf, int rt, int rn, uint32_t off)
{
	return enc_ls_uimm(2u + usf(sf), 0u, 1u, 2u + usf(sf), rt, rn, off);
}
uint32_t a64_str_uimm(int sf, int rt, int rn, uint32_t off)
{
	return enc_ls_uimm(2u + usf(sf), 0u, 0u, 2u + usf(sf), rt, rn, off);
}
uint32_t a64_ldrb_uimm(int rt, int rn, uint32_t off)  { return enc_ls_uimm(0u, 0u, 1u, 0u, rt, rn, off); }
uint32_t a64_strb_uimm(int rt, int rn, uint32_t off)  { return enc_ls_uimm(0u, 0u, 0u, 0u, rt, rn, off); }
uint32_t a64_ldrh_uimm(int rt, int rn, uint32_t off)  { return enc_ls_uimm(1u, 0u, 1u, 1u, rt, rn, off); }
uint32_t a64_strh_uimm(int rt, int rn, uint32_t off)  { return enc_ls_uimm(1u, 0u, 0u, 1u, rt, rn, off); }
uint32_t a64_ldrsb_uimm(int sf, int rt, int rn, uint32_t off)
{
	return enc_ls_uimm(0u, 0u, sf ? 2u : 3u, 0u, rt, rn, off);
}
uint32_t a64_ldrsh_uimm(int sf, int rt, int rn, uint32_t off)
{
	return enc_ls_uimm(1u, 0u, sf ? 2u : 3u, 1u, rt, rn, off);
}
uint32_t a64_ldrsw_uimm(int rt, int rn, uint32_t off) { return enc_ls_uimm(2u, 0u, 2u, 2u, rt, rn, off); }

uint32_t a64_ldur(int sf, int rt, int rn, int32_t off) { return enc_ls_imm9(2u + usf(sf), 0u, 1u, 0u, rt, rn, off); }
uint32_t a64_stur(int sf, int rt, int rn, int32_t off) { return enc_ls_imm9(2u + usf(sf), 0u, 0u, 0u, rt, rn, off); }
uint32_t a64_ldurb(int rt, int rn, int32_t off)        { return enc_ls_imm9(0u, 0u, 1u, 0u, rt, rn, off); }
uint32_t a64_sturb(int rt, int rn, int32_t off)        { return enc_ls_imm9(0u, 0u, 0u, 0u, rt, rn, off); }
uint32_t a64_ldurh(int rt, int rn, int32_t off)        { return enc_ls_imm9(1u, 0u, 1u, 0u, rt, rn, off); }
uint32_t a64_sturh(int rt, int rn, int32_t off)        { return enc_ls_imm9(1u, 0u, 0u, 0u, rt, rn, off); }
uint32_t a64_ldursb(int sf, int rt, int rn, int32_t off) { return enc_ls_imm9(0u, 0u, sf ? 2u : 3u, 0u, rt, rn, off); }
uint32_t a64_ldursh(int sf, int rt, int rn, int32_t off) { return enc_ls_imm9(1u, 0u, sf ? 2u : 3u, 0u, rt, rn, off); }
uint32_t a64_ldursw(int rt, int rn, int32_t off)       { return enc_ls_imm9(2u, 0u, 2u, 0u, rt, rn, off); }

uint32_t a64_ldr_pre(int sf, int rt, int rn, int32_t off)  { return enc_ls_imm9(2u + usf(sf), 0u, 1u, 3u, rt, rn, off); }
uint32_t a64_str_pre(int sf, int rt, int rn, int32_t off)  { return enc_ls_imm9(2u + usf(sf), 0u, 0u, 3u, rt, rn, off); }
uint32_t a64_ldr_post(int sf, int rt, int rn, int32_t off) { return enc_ls_imm9(2u + usf(sf), 0u, 1u, 1u, rt, rn, off); }
uint32_t a64_str_post(int sf, int rt, int rn, int32_t off) { return enc_ls_imm9(2u + usf(sf), 0u, 0u, 1u, rt, rn, off); }

uint32_t a64_ldr_reg(int sf, int rt, int rn, int rm, int ext, int scale)
{
	return enc_ls_reg(2u + usf(sf), 0u, 1u, rt, rn, rm, ext, scale);
}
uint32_t a64_str_reg(int sf, int rt, int rn, int rm, int ext, int scale)
{
	return enc_ls_reg(2u + usf(sf), 0u, 0u, rt, rn, rm, ext, scale);
}
uint32_t a64_ldrb_reg(int rt, int rn, int rm, int ext, int scale)
{
	return enc_ls_reg(0u, 0u, 1u, rt, rn, rm, ext, scale);
}
uint32_t a64_strb_reg(int rt, int rn, int rm, int ext, int scale)
{
	return enc_ls_reg(0u, 0u, 0u, rt, rn, rm, ext, scale);
}
uint32_t a64_ldrh_reg(int rt, int rn, int rm, int ext, int scale)
{
	return enc_ls_reg(1u, 0u, 1u, rt, rn, rm, ext, scale);
}
uint32_t a64_strh_reg(int rt, int rn, int rm, int ext, int scale)
{
	return enc_ls_reg(1u, 0u, 0u, rt, rn, rm, ext, scale);
}
uint32_t a64_ldrsb_reg(int sf, int rt, int rn, int rm, int ext, int scale)
{
	return enc_ls_reg(0u, 0u, sf ? 2u : 3u, rt, rn, rm, ext, scale);
}
uint32_t a64_ldrsh_reg(int sf, int rt, int rn, int rm, int ext, int scale)
{
	return enc_ls_reg(1u, 0u, sf ? 2u : 3u, rt, rn, rm, ext, scale);
}
uint32_t a64_ldrsw_reg(int rt, int rn, int rm, int ext, int scale)
{
	return enc_ls_reg(2u, 0u, 2u, rt, rn, rm, ext, scale);
}

/* Pair load/store. mode: 1=post, 2=signed-off, 3=pre. */
static uint32_t enc_ldp_stp(uint32_t opc, uint32_t v, uint32_t mode, uint32_t is_load,
			    unsigned shift, int rt, int rt2, int rn, int32_t off)
{
	int32_t imm7;
	assert((off & ((1 << shift) - 1)) == 0);
	imm7 = off >> shift;
	assert(imm7 >= -64 && imm7 <= 63);
	return 0x28000000u | (opc << 30) | (v << 26) | (mode << 23) |
	       (is_load << 22) | (((uint32_t)imm7 & 0x7Fu) << 15) |
	       (ureg(rt2) << 10) | (ureg(rn) << 5) | ureg(rt);
}

uint32_t a64_ldp(int sf, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp(sf ? 2u : 0u, 0u, 2u, 1u, 2u + usf(sf), rt, rt2, rn, off);
}
uint32_t a64_stp(int sf, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp(sf ? 2u : 0u, 0u, 2u, 0u, 2u + usf(sf), rt, rt2, rn, off);
}
uint32_t a64_ldp_pre(int sf, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp(sf ? 2u : 0u, 0u, 3u, 1u, 2u + usf(sf), rt, rt2, rn, off);
}
uint32_t a64_stp_pre(int sf, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp(sf ? 2u : 0u, 0u, 3u, 0u, 2u + usf(sf), rt, rt2, rn, off);
}
uint32_t a64_ldp_post(int sf, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp(sf ? 2u : 0u, 0u, 1u, 1u, 2u + usf(sf), rt, rt2, rn, off);
}
uint32_t a64_stp_post(int sf, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp(sf ? 2u : 0u, 0u, 1u, 0u, 2u + usf(sf), rt, rt2, rn, off);
}

static unsigned fp_pair_shift(int sz)
{
	assert(sz >= A64_FP_S && sz <= A64_FP_Q);
	return 2u + (unsigned)sz;
}

uint32_t a64_ldp_fp(int sz, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp((uint32_t)sz, 1u, 2u, 1u, fp_pair_shift(sz), rt, rt2, rn, off);
}
uint32_t a64_stp_fp(int sz, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp((uint32_t)sz, 1u, 2u, 0u, fp_pair_shift(sz), rt, rt2, rn, off);
}
uint32_t a64_ldp_fp_pre(int sz, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp((uint32_t)sz, 1u, 3u, 1u, fp_pair_shift(sz), rt, rt2, rn, off);
}
uint32_t a64_stp_fp_pre(int sz, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp((uint32_t)sz, 1u, 3u, 0u, fp_pair_shift(sz), rt, rt2, rn, off);
}
uint32_t a64_ldp_fp_post(int sz, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp((uint32_t)sz, 1u, 1u, 1u, fp_pair_shift(sz), rt, rt2, rn, off);
}
uint32_t a64_stp_fp_post(int sz, int rt, int rt2, int rn, int32_t off)
{
	return enc_ldp_stp((uint32_t)sz, 1u, 1u, 0u, fp_pair_shift(sz), rt, rt2, rn, off);
}

/* Exclusive and acquire/release loads/stores. */
static uint32_t enc_excl(uint32_t size, uint32_t o2, uint32_t is_load,
			 int rs, int rt, int rn)
{
	return 0x0800FC00u | (size << 30) | (o2 << 23) | (is_load << 22) |
	       (ureg(rs) << 16) | (ureg(rn) << 5) | ureg(rt);
}

uint32_t a64_ldaxr(int sf, int rt, int rn)        { return enc_excl(2u + usf(sf), 0u, 1u, 31, rt, rn); }
uint32_t a64_stlxr(int sf, int rs, int rt, int rn){ return enc_excl(2u + usf(sf), 0u, 0u, rs, rt, rn); }
uint32_t a64_ldaxrb(int rt, int rn)               { return enc_excl(0u, 0u, 1u, 31, rt, rn); }
uint32_t a64_stlxrb(int rs, int rt, int rn)       { return enc_excl(0u, 0u, 0u, rs, rt, rn); }
uint32_t a64_ldaxrh(int rt, int rn)               { return enc_excl(1u, 0u, 1u, 31, rt, rn); }
uint32_t a64_stlxrh(int rs, int rt, int rn)       { return enc_excl(1u, 0u, 0u, rs, rt, rn); }
uint32_t a64_ldar(int sf, int rt, int rn)         { return enc_excl(2u + usf(sf), 1u, 1u, 31, rt, rn); }
uint32_t a64_stlr(int sf, int rt, int rn)         { return enc_excl(2u + usf(sf), 1u, 0u, 31, rt, rn); }
uint32_t a64_ldarb(int rt, int rn)                { return enc_excl(0u, 1u, 1u, 31, rt, rn); }
uint32_t a64_stlrb(int rt, int rn)                { return enc_excl(0u, 1u, 0u, 31, rt, rn); }
uint32_t a64_ldarh(int rt, int rn)                { return enc_excl(1u, 1u, 1u, 31, rt, rn); }
uint32_t a64_stlrh(int rt, int rn)                { return enc_excl(1u, 1u, 0u, 31, rt, rn); }

/* FP/SIMD single-register loads & stores (table for S, D, Q). */
struct fp_ls_spec {
	uint32_t size;
	uint32_t opc_base; /* +1 for load */
	unsigned shift;
};

static const struct fp_ls_spec fp_ls_tbl[3] = {
	{ 2u, 0u, 2u }, /* A64_FP_S */
	{ 3u, 0u, 3u }, /* A64_FP_D */
	{ 0u, 2u, 4u }  /* A64_FP_Q */
};

uint32_t a64_ldr_fp_uimm(int sz, int rt, int rn, uint32_t off)
{
	assert(sz >= A64_FP_S && sz <= A64_FP_Q);
	return enc_ls_uimm(fp_ls_tbl[sz].size, 1u, fp_ls_tbl[sz].opc_base + 1u,
			   fp_ls_tbl[sz].shift, rt, rn, off);
}
uint32_t a64_str_fp_uimm(int sz, int rt, int rn, uint32_t off)
{
	assert(sz >= A64_FP_S && sz <= A64_FP_Q);
	return enc_ls_uimm(fp_ls_tbl[sz].size, 1u, fp_ls_tbl[sz].opc_base,
			   fp_ls_tbl[sz].shift, rt, rn, off);
}
uint32_t a64_ldur_fp(int sz, int rt, int rn, int32_t off)
{
	assert(sz >= A64_FP_S && sz <= A64_FP_Q);
	return enc_ls_imm9(fp_ls_tbl[sz].size, 1u, fp_ls_tbl[sz].opc_base + 1u, 0u, rt, rn, off);
}
uint32_t a64_stur_fp(int sz, int rt, int rn, int32_t off)
{
	assert(sz >= A64_FP_S && sz <= A64_FP_Q);
	return enc_ls_imm9(fp_ls_tbl[sz].size, 1u, fp_ls_tbl[sz].opc_base, 0u, rt, rn, off);
}
uint32_t a64_ldr_fp_reg(int sz, int rt, int rn, int rm, int ext, int scale)
{
	assert(sz >= A64_FP_S && sz <= A64_FP_Q);
	return enc_ls_reg(fp_ls_tbl[sz].size, 1u, fp_ls_tbl[sz].opc_base + 1u,
			  rt, rn, rm, ext, scale);
}
uint32_t a64_str_fp_reg(int sz, int rt, int rn, int rm, int ext, int scale)
{
	assert(sz >= A64_FP_S && sz <= A64_FP_Q);
	return enc_ls_reg(fp_ls_tbl[sz].size, 1u, fp_ls_tbl[sz].opc_base,
			  rt, rn, rm, ext, scale);
}
uint32_t a64_ldr_fp_pre(int sz, int rt, int rn, int32_t off)
{
	assert(sz >= A64_FP_S && sz <= A64_FP_Q);
	return enc_ls_imm9(fp_ls_tbl[sz].size, 1u, fp_ls_tbl[sz].opc_base + 1u, 3u, rt, rn, off);
}
uint32_t a64_str_fp_pre(int sz, int rt, int rn, int32_t off)
{
	assert(sz >= A64_FP_S && sz <= A64_FP_Q);
	return enc_ls_imm9(fp_ls_tbl[sz].size, 1u, fp_ls_tbl[sz].opc_base, 3u, rt, rn, off);
}
uint32_t a64_ldr_fp_post(int sz, int rt, int rn, int32_t off)
{
	assert(sz >= A64_FP_S && sz <= A64_FP_Q);
	return enc_ls_imm9(fp_ls_tbl[sz].size, 1u, fp_ls_tbl[sz].opc_base + 1u, 1u, rt, rn, off);
}
uint32_t a64_str_fp_post(int sz, int rt, int rn, int32_t off)
{
	assert(sz >= A64_FP_S && sz <= A64_FP_Q);
	return enc_ls_imm9(fp_ls_tbl[sz].size, 1u, fp_ls_tbl[sz].opc_base, 1u, rt, rn, off);
}

/* ---- 6. Scalar floating-point ------------------------------------------------- */

static inline uint32_t uftype(int sz)
{
	assert(sz == A64_FP_S || sz == A64_FP_D);
	return (uint32_t)sz;
}

static uint32_t enc_fp1(uint32_t opcode, int sz, int rd, int rn)
{
	return 0x1E204000u | (uftype(sz) << 22) | (opcode << 15) |
	       (ureg(rn) << 5) | ureg(rd);
}

static uint32_t enc_fp2(uint32_t opcode, int sz, int rd, int rn, int rm)
{
	return 0x1E200800u | (uftype(sz) << 22) | (ureg(rm) << 16) |
	       (opcode << 12) | (ureg(rn) << 5) | ureg(rd);
}

static uint32_t enc_fp_int(uint32_t rmode, uint32_t opcode, int sf, int sz,
			   int rd, int rn)
{
	return 0x1E200000u | (usf(sf) << 31) | (uftype(sz) << 22) |
	       (rmode << 19) | (opcode << 16) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_fmov_reg(int sz, int rd, int rn)        { return enc_fp1(0x00u, sz, rd, rn); }

/* VFPExpandImm: the bits of the float an FMOV's imm8 stands for */
static uint64_t fp_expand_imm(int sz, uint32_t imm8)
{
	uint64_t sign = (imm8 >> 7) & 1u, b6 = (imm8 >> 6) & 1u, hi = (imm8 >> 4) & 3u, frac = imm8 & 15u;
	if (sz == A64_FP_D) {
		uint64_t exp = ((b6 ^ 1u) << 10) | ((b6 ? 0xFFu : 0u) << 2) | hi;
		return (sign << 63) | (exp << 52) | (frac << 48);
	}
	uint64_t exp = ((b6 ^ 1u) << 7) | ((b6 ? 0x1Fu : 0u) << 2) | hi;
	return (sign << 31) | (exp << 23) | (frac << 19);
}

int a64_fp_imm8(int sz, uint64_t bits, uint32_t *imm8)
{
	if (sz != A64_FP_D)
		bits &= 0xFFFFFFFFu;
	for (uint32_t k = 0; k < 256u; k++)
		if (fp_expand_imm(sz, k) == bits) {
			*imm8 = k;
			return 1;
		}
	return 0;
}

uint32_t a64_fmov_imm(int sz, int rd, uint32_t imm8)
{
	assert(imm8 < 256u);
	return 0x1E201000u | (uftype(sz) << 22) | (imm8 << 13) | ureg(rd);
}
uint32_t a64_fabs(int sz, int rd, int rn)            { return enc_fp1(0x01u, sz, rd, rn); }
uint32_t a64_fneg(int sz, int rd, int rn)            { return enc_fp1(0x02u, sz, rd, rn); }
uint32_t a64_fsqrt(int sz, int rd, int rn)           { return enc_fp1(0x03u, sz, rd, rn); }
uint32_t a64_fcvt_s_to_d(int rd, int rn)             { return enc_fp1(0x05u, A64_FP_S, rd, rn); }
uint32_t a64_fcvt_d_to_s(int rd, int rn)             { return enc_fp1(0x04u, A64_FP_D, rd, rn); }

uint32_t a64_fmul(int sz, int rd, int rn, int rm)    { return enc_fp2(0x0u, sz, rd, rn, rm); }
uint32_t a64_fdiv(int sz, int rd, int rn, int rm)    { return enc_fp2(0x1u, sz, rd, rn, rm); }
uint32_t a64_fadd(int sz, int rd, int rn, int rm)    { return enc_fp2(0x2u, sz, rd, rn, rm); }
uint32_t a64_fsub(int sz, int rd, int rn, int rm)    { return enc_fp2(0x3u, sz, rd, rn, rm); }
uint32_t a64_fmax(int sz, int rd, int rn, int rm)    { return enc_fp2(0x4u, sz, rd, rn, rm); }
uint32_t a64_fmin(int sz, int rd, int rn, int rm)    { return enc_fp2(0x5u, sz, rd, rn, rm); }

uint32_t a64_fmadd(int sz, int rd, int rn, int rm, int ra)
{
	return 0x1F000000u | (uftype(sz) << 22) | (ureg(rm) << 16) |
	       (ureg(ra) << 10) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_fmsub(int sz, int rd, int rn, int rm, int ra)
{
	return 0x1F008000u | (uftype(sz) << 22) | (ureg(rm) << 16) |
	       (ureg(ra) << 10) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_fcmp(int sz, int rn, int rm)
{
	return 0x1E202000u | (uftype(sz) << 22) | (ureg(rm) << 16) | (ureg(rn) << 5);
}

uint32_t a64_fcmp_zero(int sz, int rn)
{
	return 0x1E202008u | (uftype(sz) << 22) | (ureg(rn) << 5);
}

uint32_t a64_fcsel(int sz, int rd, int rn, int rm, int cond)
{
	assert(cond >= A64_EQ && cond <= A64_NV);
	return 0x1E200C00u | (uftype(sz) << 22) | (ureg(rm) << 16) |
	       ((uint32_t)cond << 12) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_fmov_fp_to_gpr(int sz, int rd, int rn)
{
	return enc_fp_int(0u, 6u, sz == A64_FP_D ? 1 : 0, sz, rd, rn);
}

uint32_t a64_fmov_gpr_to_fp(int sz, int rd, int rn)
{
	return enc_fp_int(0u, 7u, sz == A64_FP_D ? 1 : 0, sz, rd, rn);
}

uint32_t a64_scvtf(int sf, int sz, int rd, int rn)  { return enc_fp_int(0u, 2u, sf, sz, rd, rn); }
uint32_t a64_ucvtf(int sf, int sz, int rd, int rn)  { return enc_fp_int(0u, 3u, sf, sz, rd, rn); }
uint32_t a64_fcvtzs(int sf, int sz, int rd, int rn) { return enc_fp_int(3u, 0u, sf, sz, rd, rn); }
uint32_t a64_fcvtzu(int sf, int sz, int rd, int rn) { return enc_fp_int(3u, 1u, sf, sz, rd, rn); }

/* ---- 7. NEON SIMD ------------------------------------------------------------- */

static uint32_t enc_v3same(uint32_t u, uint32_t size, uint32_t opcode,
			   uint32_t q, int rd, int rn, int rm)
{
	return 0x0E200400u | (q << 30) | (u << 29) | (size << 22) |
	       (ureg(rm) << 16) | (opcode << 11) | (ureg(rn) << 5) | ureg(rd);
}

static uint32_t enc_v3same_int(uint32_t u, uint32_t opcode, int arr,
			       int rd, int rn, int rm, int allow_d)
{
	uint32_t sz = uarr_sz(arr);
	uint32_t q = uarr_q(arr);
	assert(allow_d ? (sz <= 3u && !(sz == 3u && q == 0)) : (sz <= 2u));
	return enc_v3same(u, sz, opcode, q, rd, rn, rm);
}

static uint32_t enc_v3same_fp(uint32_t u, uint32_t sz_hi, uint32_t opcode,
			      int arr, int rd, int rn, int rm)
{
	uint32_t sz = uarr_sz(arr);
	uint32_t q = uarr_q(arr);
	uint32_t fsz;
	assert(arr == A64_ARR_2S || arr == A64_ARR_4S || arr == A64_ARR_2D);
	fsz = (sz == 3u) ? 1u : 0u;
	return enc_v3same(u, (sz_hi << 1) | fsz, opcode, q, rd, rn, rm);
}

uint32_t a64_vadd(int arr, int rd, int rn, int rm)  { return enc_v3same_int(0u, 0x10u, arr, rd, rn, rm, 1); }
uint32_t a64_vsub(int arr, int rd, int rn, int rm)  { return enc_v3same_int(1u, 0x10u, arr, rd, rn, rm, 1); }
uint32_t a64_vmul(int arr, int rd, int rn, int rm)  { return enc_v3same_int(0u, 0x13u, arr, rd, rn, rm, 0); }
uint32_t a64_vmla(int arr, int rd, int rn, int rm)  { return enc_v3same_int(0u, 0x12u, arr, rd, rn, rm, 0); }
uint32_t a64_vsshl(int arr, int rd, int rn, int rm) { return enc_v3same_int(0u, 0x08u, arr, rd, rn, rm, 1); }
uint32_t a64_vushl(int arr, int rd, int rn, int rm) { return enc_v3same_int(1u, 0x08u, arr, rd, rn, rm, 1); }
uint32_t a64_vsmax(int arr, int rd, int rn, int rm) { return enc_v3same_int(0u, 0x0Cu, arr, rd, rn, rm, 0); }
uint32_t a64_vsmin(int arr, int rd, int rn, int rm) { return enc_v3same_int(0u, 0x0Du, arr, rd, rn, rm, 0); }
uint32_t a64_vumax(int arr, int rd, int rn, int rm) { return enc_v3same_int(1u, 0x0Cu, arr, rd, rn, rm, 0); }
uint32_t a64_vumin(int arr, int rd, int rn, int rm) { return enc_v3same_int(1u, 0x0Du, arr, rd, rn, rm, 0); }
uint32_t a64_vaddp(int arr, int rd, int rn, int rm) { return enc_v3same_int(0u, 0x17u, arr, rd, rn, rm, 1); }

uint32_t a64_vand(int q, int rd, int rn, int rm) { return enc_v3same(0u, 0u, 0x03u, uq(q), rd, rn, rm); }
uint32_t a64_vbic(int q, int rd, int rn, int rm) { return enc_v3same(0u, 1u, 0x03u, uq(q), rd, rn, rm); }
uint32_t a64_vorr(int q, int rd, int rn, int rm) { return enc_v3same(0u, 2u, 0x03u, uq(q), rd, rn, rm); }
uint32_t a64_aese(int rd, int rn) { return 0x4e284800u | (ureg(rn) << 5) | ureg(rd); }
uint32_t a64_aesd(int rd, int rn) { return 0x4e285800u | (ureg(rn) << 5) | ureg(rd); }
uint32_t a64_aesmc(int rd, int rn) { return 0x4e286800u | (ureg(rn) << 5) | ureg(rd); }
uint32_t a64_aesimc(int rd, int rn) { return 0x4e287800u | (ureg(rn) << 5) | ureg(rd); }
uint32_t a64_veor(int q, int rd, int rn, int rm) { return enc_v3same(1u, 0u, 0x03u, uq(q), rd, rn, rm); }
uint32_t a64_vbsl(int q, int rd, int rn, int rm) { return enc_v3same(1u, 1u, 0x03u, uq(q), rd, rn, rm); }

uint32_t a64_vcmeq(int arr, int rd, int rn, int rm) { return enc_v3same_int(1u, 0x11u, arr, rd, rn, rm, 1); }
uint32_t a64_vcmgt(int arr, int rd, int rn, int rm) { return enc_v3same_int(0u, 0x06u, arr, rd, rn, rm, 1); }
uint32_t a64_vcmge(int arr, int rd, int rn, int rm) { return enc_v3same_int(0u, 0x07u, arr, rd, rn, rm, 1); }
uint32_t a64_vcmhi(int arr, int rd, int rn, int rm) { return enc_v3same_int(1u, 0x06u, arr, rd, rn, rm, 1); }
uint32_t a64_vcmhs(int arr, int rd, int rn, int rm) { return enc_v3same_int(1u, 0x07u, arr, rd, rn, rm, 1); }

uint32_t a64_vfadd(int arr, int rd, int rn, int rm)  { return enc_v3same_fp(0u, 0u, 0x1Au, arr, rd, rn, rm); }
uint32_t a64_vfsub(int arr, int rd, int rn, int rm)  { return enc_v3same_fp(0u, 1u, 0x1Au, arr, rd, rn, rm); }
uint32_t a64_vfmul(int arr, int rd, int rn, int rm)  { return enc_v3same_fp(1u, 0u, 0x1Bu, arr, rd, rn, rm); }
uint32_t a64_vfdiv(int arr, int rd, int rn, int rm)  { return enc_v3same_fp(1u, 0u, 0x1Fu, arr, rd, rn, rm); }
uint32_t a64_vfmla(int arr, int rd, int rn, int rm)  { return enc_v3same_fp(0u, 0u, 0x19u, arr, rd, rn, rm); }
uint32_t a64_vfmax(int arr, int rd, int rn, int rm)  { return enc_v3same_fp(0u, 0u, 0x1Eu, arr, rd, rn, rm); }
uint32_t a64_vfmin(int arr, int rd, int rn, int rm)  { return enc_v3same_fp(0u, 1u, 0x1Eu, arr, rd, rn, rm); }
uint32_t a64_vfcmeq(int arr, int rd, int rn, int rm) { return enc_v3same_fp(0u, 0u, 0x1Cu, arr, rd, rn, rm); }
uint32_t a64_vfcmge(int arr, int rd, int rn, int rm) { return enc_v3same_fp(1u, 0u, 0x1Cu, arr, rd, rn, rm); }
uint32_t a64_vfcmgt(int arr, int rd, int rn, int rm) { return enc_v3same_fp(1u, 1u, 0x1Cu, arr, rd, rn, rm); }
uint32_t a64_vfaddp(int arr, int rd, int rn, int rm) { return enc_v3same_fp(1u, 0u, 0x1Au, arr, rd, rn, rm); }
uint32_t a64_vfmaxp(int arr, int rd, int rn, int rm) { return enc_v3same_fp(1u, 0u, 0x1Eu, arr, rd, rn, rm); }
uint32_t a64_vfminp(int arr, int rd, int rn, int rm) { return enc_v3same_fp(1u, 1u, 0x1Eu, arr, rd, rn, rm); }

/* Two-register misc. */
static uint32_t enc_v2misc(uint32_t u, uint32_t size, uint32_t opcode,
			   uint32_t q, int rd, int rn)
{
	return 0x0E200800u | (q << 30) | (u << 29) | (size << 22) |
	       (opcode << 12) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_vnot(int q, int rd, int rn)
{
	return enc_v2misc(1u, 0u, 0x05u, uq(q), rd, rn);
}

uint32_t a64_vabs(int arr, int rd, int rn)
{
	uint32_t sz = uarr_sz(arr);
	uint32_t q = uarr_q(arr);
	assert(!(sz == 3u && q == 0));
	return enc_v2misc(0u, sz, 0x0Bu, q, rd, rn);
}

uint32_t a64_vneg(int arr, int rd, int rn)
{
	uint32_t sz = uarr_sz(arr);
	uint32_t q = uarr_q(arr);
	assert(!(sz == 3u && q == 0));
	return enc_v2misc(1u, sz, 0x0Bu, q, rd, rn);
}

static uint32_t enc_v2misc_fp(uint32_t u, uint32_t opcode, int arr, int rd, int rn)
{
	uint32_t fsz;
	assert(arr == A64_ARR_2S || arr == A64_ARR_4S || arr == A64_ARR_2D);
	fsz = (uarr_sz(arr) == 3u) ? 1u : 0u;
	return enc_v2misc(u, 2u | fsz, opcode, uarr_q(arr), rd, rn);
}

uint32_t a64_vfabs(int arr, int rd, int rn)  { return enc_v2misc_fp(0u, 0x0Fu, arr, rd, rn); }
uint32_t a64_vfneg(int arr, int rd, int rn)  { return enc_v2misc_fp(1u, 0x0Fu, arr, rd, rn); }
uint32_t a64_vfsqrt(int arr, int rd, int rn) { return enc_v2misc_fp(1u, 0x1Fu, arr, rd, rn); }

/* Shift by immediate. */
static uint32_t enc_vshift_imm(uint32_t u, uint32_t opcode, int arr,
			       int rd, int rn, unsigned imm7)
{
	return 0x0F000400u | (uarr_q(arr) << 30) | (u << 29) |
	       ((imm7 & 0x7Fu) << 16) | (opcode << 11) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_vshl_imm(int arr, int rd, int rn, unsigned shift)
{
	unsigned esize = 8u << uarr_sz(arr);
	assert(!(arr == A64_ARR_1D));
	assert(shift < esize);
	return enc_vshift_imm(0u, 0x0Au, arr, rd, rn, esize + shift);
}

uint32_t a64_vsshr_imm(int arr, int rd, int rn, unsigned shift)
{
	unsigned esize = 8u << uarr_sz(arr);
	assert(!(arr == A64_ARR_1D));
	assert(shift >= 1u && shift <= esize);
	return enc_vshift_imm(0u, 0x00u, arr, rd, rn, (2u * esize) - shift);
}

uint32_t a64_vushr_imm(int arr, int rd, int rn, unsigned shift)
{
	unsigned esize = 8u << uarr_sz(arr);
	assert(!(arr == A64_ARR_1D));
	assert(shift >= 1u && shift <= esize);
	return enc_vshift_imm(1u, 0x00u, arr, rd, rn, (2u * esize) - shift);
}

/* Copy (DUP, INS, UMOV, SMOV). */
static uint32_t enc_vcopy(uint32_t q, uint32_t op, uint32_t imm5, uint32_t imm4,
			  int rd, int rn)
{
	return 0x0E000400u | (q << 30) | (op << 29) | ((imm5 & 0x1Fu) << 16) |
	       ((imm4 & 0xFu) << 11) | (ureg(rn) << 5) | ureg(rd);
}

static uint32_t lane_imm5(int es, unsigned lane)
{
	unsigned max_lanes;
	assert(es >= A64_ES_B && es <= A64_ES_D);
	max_lanes = 16u >> (unsigned)es;
	assert(lane < max_lanes);
	return (1u << (unsigned)es) | (lane << ((unsigned)es + 1u));
}

uint32_t a64_vdup_gpr(int arr, int rd, int rn)
{
	uint32_t sz = uarr_sz(arr);
	uint32_t q = uarr_q(arr);
	assert(!(sz == 3u && q == 0));
	return enc_vcopy(q, 0u, 1u << sz, 0x1u, rd, rn);
}

uint32_t a64_vdup_lane(int arr, int rd, int rn, unsigned lane)
{
	uint32_t sz = uarr_sz(arr);
	uint32_t q = uarr_q(arr);
	assert(!(sz == 3u && q == 0));
	return enc_vcopy(q, 0u, lane_imm5((int)sz, lane), 0x0u, rd, rn);
}

uint32_t a64_vins_gpr(int es, int rd, unsigned lane, int rn)
{
	return enc_vcopy(1u, 0u, lane_imm5(es, lane), 0x3u, rd, rn);
}

uint32_t a64_vins_lane(int es, int rd, unsigned dst_lane, int rn, unsigned src_lane)
{
	unsigned max_lanes = 16u >> (unsigned)es;
	assert(es >= A64_ES_B && es <= A64_ES_D);
	assert(src_lane < max_lanes);
	return enc_vcopy(1u, 1u, lane_imm5(es, dst_lane), src_lane << (unsigned)es, rd, rn);
}

uint32_t a64_vumov(int es, int rd, int rn, unsigned lane)
{
	assert(es >= A64_ES_B && es <= A64_ES_D);
	return enc_vcopy(es == A64_ES_D ? 1u : 0u, 0u, lane_imm5(es, lane), 0x7u, rd, rn);
}

uint32_t a64_vsmov(int sf, int es, int rd, int rn, unsigned lane)
{
	assert(sf == 0 || sf == 1);
	assert(es >= A64_ES_B && es <= (sf ? A64_ES_S : A64_ES_H));
	return enc_vcopy(usf(sf), 0u, lane_imm5(es, lane), 0x5u, rd, rn);
}

/* Permute, TBL, EXT, MOVI. */
uint32_t a64_vtbl(int q, int rd, int rn, unsigned len, int rm)
{
	assert(len >= 1u && len <= 4u);
	return 0x0E000000u | (uq(q) << 30) | (ureg(rm) << 16) |
	       ((len - 1u) << 13) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_vext(int q, int rd, int rn, int rm, unsigned idx)
{
	assert(idx < (q ? 16u : 8u));
	return 0x2E000000u | (uq(q) << 30) | (ureg(rm) << 16) |
	       ((idx & 0xFu) << 11) | (ureg(rn) << 5) | ureg(rd);
}

static uint32_t enc_vperm(uint32_t opcode, int arr, int rd, int rn, int rm)
{
	uint32_t sz = uarr_sz(arr);
	uint32_t q = uarr_q(arr);
	assert(!(sz == 3u && q == 0));
	return 0x0E000800u | (q << 30) | (sz << 22) | (ureg(rm) << 16) |
	       (opcode << 12) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_vuzp1(int arr, int rd, int rn, int rm) { return enc_vperm(1u, arr, rd, rn, rm); }
uint32_t a64_vzip1(int arr, int rd, int rn, int rm) { return enc_vperm(3u, arr, rd, rn, rm); }
uint32_t a64_vuzp2(int arr, int rd, int rn, int rm) { return enc_vperm(5u, arr, rd, rn, rm); }
uint32_t a64_vzip2(int arr, int rd, int rn, int rm) { return enc_vperm(7u, arr, rd, rn, rm); }

uint32_t a64_vrev64(int arr, int rd, int rn)
{
	uint32_t sz = uarr_sz(arr);
	assert(sz <= 2u);
	return enc_v2misc(0u, sz, 0x00u, uarr_q(arr), rd, rn);
}

uint32_t a64_vrev32(int arr, int rd, int rn)
{
	uint32_t sz = uarr_sz(arr);
	assert(sz <= 1u);
	return enc_v2misc(1u, sz, 0x00u, uarr_q(arr), rd, rn);
}

uint32_t a64_vrev16(int arr, int rd, int rn)
{
	uint32_t sz = uarr_sz(arr);
	assert(sz == 0u);
	return enc_v2misc(0u, sz, 0x01u, uarr_q(arr), rd, rn);
}

uint32_t a64_vmovi(int arr, int rd, uint8_t imm8, unsigned lsl_bits)
{
	uint32_t q = uarr_q(arr);
	uint32_t sz = uarr_sz(arr);
	uint32_t op = 0u, cmode = 0u;
	uint32_t abc = ((uint32_t)imm8 >> 5) & 7u;
	uint32_t defgh = (uint32_t)imm8 & 0x1Fu;

	if (sz == 0u) {
		assert(lsl_bits == 0u);
		op = 0u;
		cmode = 0xEu;
	} else if (sz == 1u) {
		assert(lsl_bits == 0u || lsl_bits == 8u);
		op = 0u;
		cmode = (lsl_bits == 8u) ? 0xAu : 0x8u;
	} else if (sz == 2u) {
		assert(lsl_bits == 0u || lsl_bits == 8u || lsl_bits == 16u || lsl_bits == 24u);
		op = 0u;
		cmode = (lsl_bits / 8u) * 2u;
	} else {
		assert(q == 1u && lsl_bits == 0u);
		op = 1u;
		cmode = 0xEu;
	}
	return 0x0F000400u | (q << 30) | (op << 29) | (abc << 16) |
	       (cmode << 12) | (defgh << 5) | ureg(rd);
}

/* Across-lanes reductions. */
static uint32_t enc_vacross(uint32_t u, uint32_t opcode, int arr, int rd, int rn)
{
	uint32_t sz = uarr_sz(arr);
	uint32_t q = uarr_q(arr);
	assert(sz <= 2u && !(sz == 2u && q == 0));
	return 0x0E300800u | (q << 30) | (u << 29) | (sz << 22) |
	       (opcode << 12) | (ureg(rn) << 5) | ureg(rd);
}

uint32_t a64_vsmaxv(int arr, int rd, int rn) { return enc_vacross(0u, 0x0Au, arr, rd, rn); }
uint32_t a64_vsminv(int arr, int rd, int rn) { return enc_vacross(0u, 0x1Au, arr, rd, rn); }
uint32_t a64_vaddv(int arr, int rd, int rn)  { return enc_vacross(0u, 0x1Bu, arr, rd, rn); }
uint32_t a64_vumaxv(int arr, int rd, int rn) { return enc_vacross(1u, 0x0Au, arr, rd, rn); }
uint32_t a64_vuminv(int arr, int rd, int rn) { return enc_vacross(1u, 0x1Au, arr, rd, rn); }
/* UADDLV/SADDLV: the lanes' sum one size wider (h of .8b/.16b, s of .4h/.8h,
 * d of .4s; docs/simd.md §6). */
uint32_t a64_vuaddlv(int arr, int rd, int rn) { return enc_vacross(1u, 0x03u, arr, rd, rn); }
uint32_t a64_vsaddlv(int arr, int rd, int rn) { return enc_vacross(0u, 0x03u, arr, rd, rn); }

/* UDOT Vd.4s, Vn.16b, Vm.16b (q = 1) or .2s, .8b (FEAT_DotProd). */
uint32_t a64_vudot(int q, int rd, int rn, int rm)
{
	return 0x2E809400u | (uq(q) << 30) | (ureg(rm) << 16) | (ureg(rn) << 5) | ureg(rd);
}

/* USHLL/SSHLL #shift (#0: UXTL/SXTL): the lanes of the source
 * arrangement's low half (.8b, .4h, .2s) or, from a whole q register
 * (.16b, .8h, .4s), its high half (the "2" form) extended to twice their
 * width and shifted left (docs/simd.md §6, the conversions of the stage
 * vectorize). */
uint32_t a64_vxtl(int u, int src_arr, int rd, int rn, unsigned shift)
{
	uint32_t sz = uarr_sz(src_arr), q = uarr_q(src_arr);
	assert(sz <= 2u && shift < (8u << sz));
	return 0x0F00A400u | (q << 30) | (uq(u) << 29) | (((0x8u << sz) + shift) << 16) |
	       (ureg(rn) << 5) | ureg(rd);
}

/* XTN (q = 0: into the low half, .8b .4h .2s) and XTN2 (into the high
 * half, .16b .8h .4s): the lanes of a q register of twice the width,
 * truncated. dst_arr is the result's arrangement. */
uint32_t a64_vxtn(int dst_arr, int rd, int rn)
{
	uint32_t sz = uarr_sz(dst_arr), q = uarr_q(dst_arr);
	assert(sz <= 2u);
	return 0x0E212800u | (q << 30) | (sz << 22) | (ureg(rn) << 5) | ureg(rd);
}

/* SHRN (q = 0: into the low half, clearing the high half) and SHRN2 (into
 * the high half): Vn's lanes shifted right by 1..esize and truncated to
 * dst_arr's lanes. */
uint32_t a64_vshrn(int dst_arr, int rd, int rn, unsigned shift)
{
	uint32_t sz = uarr_sz(dst_arr), q = uarr_q(dst_arr), es = 8u << sz;
	assert(sz <= 2u && shift >= 1u && shift <= es);
	return 0x0F008400u | (q << 30) | ((2u * es - shift) << 16) | (ureg(rn) << 5) | ureg(rd);
}

/* UADDW/SADDW (UADDW2/SADDW2 for the high half of a q register, src_arr
 * .16b .8h .4s): Vd = Vn + the narrow lanes of Vm extended. */
uint32_t a64_vaddw(int u, int src_arr, int rd, int rn, int rm)
{
	return 0x0E201000u | (uarr_q(src_arr) << 30) | (uq(u) << 29) | (uarr_sz(src_arr) << 22) |
	       (ureg(rm) << 16) | (ureg(rn) << 5) | ureg(rd);
}

/* FMUL (by element): Vd = Vn * Vm.s[lane] (.2s, .4s) or Vm.d[lane] (.2d). */
uint32_t a64_vfmul_elem(int arr, int rd, int rn, int rm, unsigned lane)
{
	uint32_t q = uarr_q(arr), d = arr == A64_ARR_2D;
	uint32_t hl = d ? ((lane & 1u) << 11) : (((lane >> 1) & 1u) << 11) | ((lane & 1u) << 21);
	assert(arr == A64_ARR_2S || arr == A64_ARR_4S || arr == A64_ARR_2D);
	assert(d ? lane < 2u : lane < 4u);
	return 0x0F809000u | (q << 30) | (d << 22) | hl | (ureg(rm) << 16) | (ureg(rn) << 5) | ureg(rd);
}

/* Vector load/store (LD1 / ST1). */
static const uint32_t ld1_opcodes[4] = { 0x7u, 0xAu, 0x6u, 0x2u };

static uint32_t enc_ld1_st1(uint32_t is_load, uint32_t post, int arr,
			    int rt, unsigned nregs, int rn, int rm)
{
	assert(nregs >= 1u && nregs <= 4u);
	return 0x0C000000u | (uarr_q(arr) << 30) | (post << 23) | (is_load << 22) |
	       (post ? (ureg(rm) << 16) : 0u) | (ld1_opcodes[nregs - 1u] << 12) |
	       (uarr_sz(arr) << 10) | (ureg(rn) << 5) | ureg(rt);
}

uint32_t a64_ld1(int arr, int rt, unsigned nregs, int rn)
{
	return enc_ld1_st1(1u, 0u, arr, rt, nregs, rn, 0);
}
uint32_t a64_st1(int arr, int rt, unsigned nregs, int rn)
{
	return enc_ld1_st1(0u, 0u, arr, rt, nregs, rn, 0);
}
uint32_t a64_ld1_post_imm(int arr, int rt, unsigned nregs, int rn)
{
	return enc_ld1_st1(1u, 1u, arr, rt, nregs, rn, A64_XZR);
}
uint32_t a64_st1_post_imm(int arr, int rt, unsigned nregs, int rn)
{
	return enc_ld1_st1(0u, 1u, arr, rt, nregs, rn, A64_XZR);
}
uint32_t a64_ld1_post_reg(int arr, int rt, unsigned nregs, int rn, int rm)
{
	assert(rm >= 0 && rm < 31);
	return enc_ld1_st1(1u, 1u, arr, rt, nregs, rn, rm);
}
uint32_t a64_st1_post_reg(int arr, int rt, unsigned nregs, int rn, int rm)
{
	assert(rm >= 0 && rm < 31);
	return enc_ld1_st1(0u, 1u, arr, rt, nregs, rn, rm);
}

/* ---- Disassembler ------------------------------------------------------------- */

static const char *const cond_names[16] = {
	"eq", "ne", "hs", "lo", "mi", "pl", "vs", "vc",
	"hi", "ls", "ge", "lt", "gt", "le", "al", "nv"
};

static const char *const shift_names[4] = { "lsl", "lsr", "asr", "ror" };

static const char *const ext_names[8] = {
	"uxtb", "uxth", "uxtw", "uxtx", "sxtb", "sxth", "sxtw", "sxtx"
};

static const char *const arr_names[8] = {
	"8b", "16b", "4h", "8h", "2s", "4s", "1d", "2d"
};

static const char *const es_names[4] = { "b", "h", "s", "d" };

static const char *const fp_prefix[3] = { "s", "d", "q" };

static const char *reg_name(int sf, unsigned r, int sp_ok, char tmp[8])
{
	if (r == 31u)
		return sp_ok ? (sf ? "sp" : "wsp") : (sf ? "xzr" : "wzr");
	snprintf(tmp, 8, "%c%u", sf ? 'x' : 'w', r);
	return tmp;
}

static const char *barrier_name(unsigned opt, char tmp[8])
{
	static const char *const tbl[16] = {
		NULL, "oshld", "oshst", "osh",
		NULL, "nshld", "nshst", "nsh",
		NULL, "ishld", "ishst", "ish",
		NULL, "ld",    "st",    "sy"
	};
	if (opt < 16u && tbl[opt] != NULL)
		return tbl[opt];
	snprintf(tmp, 8, "#%u", opt);
	return tmp;
}

static const char *sysreg_name(uint32_t sysreg, char tmp[24])
{
	static const struct {
		uint32_t code;
		const char *name;
	} tbl[] = {
		{ A64_SYS_NZCV,               "NZCV" },
		{ A64_SYSREG(3, 3, 4, 4, 0),  "FPCR" },
		{ A64_SYSREG(3, 3, 4, 4, 1),  "FPSR" },
		{ A64_SYSREG(3, 3, 0, 0, 1),  "CTR_EL0" },
		{ A64_SYSREG(3, 3, 0, 0, 7),  "DCZID_EL0" },
		{ A64_SYS_TPIDR_EL0,          "TPIDR_EL0" },
		{ A64_SYS_TPIDRRO_EL0,        "TPIDRRO_EL0" },
		{ A64_SYS_CNTFRQ_EL0,         "CNTFRQ_EL0" },
		{ A64_SYS_CNTVCT_EL0,         "CNTVCT_EL0" }
	};
	size_t i;
	for (i = 0; i < sizeof(tbl) / sizeof(tbl[0]); i++) {
		if (tbl[i].code == sysreg)
			return tbl[i].name;
	}
	snprintf(tmp, 24, "S%u_%u_C%u_C%u_%u",
		 (sysreg >> 14) & 3u, (sysreg >> 11) & 7u,
		 (sysreg >> 7) & 15u, (sysreg >> 3) & 15u, sysreg & 7u);
	return tmp;
}

/* LLVM's rules for printing a move-wide or an ORR from zr as mov
 * (AArch64AddressingModes.h): MOVZ wins over MOVN, "lsl #0" over a
 * shifted zero. */
static int movz_alias_any(uint64_t v, unsigned width)
{
	for (unsigned sh = 0; sh + 16u <= width; sh += 16u)
		if ((v & ~(0xFFFFULL << sh)) == 0)
			return 1;
	return 0;
}

static int movz_alias(uint64_t v, unsigned sh, unsigned width)
{
	if (width == 32u)
		v &= 0xFFFFFFFFULL;
	if (v == 0 && sh != 0)
		return 0;
	return (v & ~(0xFFFFULL << sh)) == 0;
}

static int movn_alias(uint64_t v, unsigned sh, unsigned width)
{
	if (movz_alias_any(v, width))
		return 0;
	v = ~v;
	if (width == 32u)
		v &= 0xFFFFFFFFULL;
	return movz_alias(v, sh, width);
}

static int movw_alias_any(uint64_t v, unsigned width)
{
	if (movz_alias_any(v, width))
		return 1;
	v = ~v;
	if (width == 32u)
		v &= 0xFFFFFFFFULL;
	return movz_alias_any(v, width);
}

static int64_t sext_width(uint64_t v, unsigned width)
{
	return width == 32u ? (int64_t)(int32_t)(uint32_t)v : (int64_t)v;
}

static int disasm_dp_imm(uint32_t insn, uint64_t pc, char *buf, size_t n)
{
	unsigned op0 = (insn >> 23) & 7u;
	int sf = (int)((insn >> 31) & 1u);
	unsigned rd = insn & 31u;
	unsigned rn = (insn >> 5) & 31u;
	char rdb[8], rnb[8];

	/* PC-relative: ADR / ADRP */
	if ((op0 & 6u) == 0u) {
		unsigned immlo = (insn >> 29) & 3u;
		unsigned immhi = (insn >> 5) & 0x7FFFFu;
		int64_t imm21 = sext((immhi << 2) | immlo, 21);
		uint64_t target = sf ? ((pc & ~0xFFFULL) + ((uint64_t)imm21 << 12))
				     : (pc + (uint64_t)imm21);
		return snprintf(buf, n, "%s %s, 0x%" PRIx64,
				sf ? "adrp" : "adr", reg_name(1, rd, 0, rdb), target);
	}

	/* Add/Sub (immediate) */
	if ((op0 & 6u) == 2u) {
		unsigned op = (insn >> 30) & 1u;
		unsigned s = (insn >> 29) & 1u;
		unsigned sh = (insn >> 22) & 1u;
		unsigned imm12 = (insn >> 10) & 0xFFFu;
		const char *mn;

		if (!op && !s && sh == 0 && imm12 == 0 && (rd == 31u || rn == 31u)) {
			return snprintf(buf, n, "mov %s, %s",
					reg_name(sf, rd, 1, rdb),
					reg_name(sf, rn, 1, rnb));
		}
		if (s && rd == 31u) {
			mn = op ? "cmp" : "cmn";
			if (sh)
				return snprintf(buf, n, "%s %s, #%u, lsl #12",
						mn, reg_name(sf, rn, 1, rnb), imm12);
			return snprintf(buf, n, "%s %s, #%u",
					mn, reg_name(sf, rn, 1, rnb), imm12);
		}
		mn = op ? (s ? "subs" : "sub") : (s ? "adds" : "add");
		if (sh)
			return snprintf(buf, n, "%s %s, %s, #%u, lsl #12", mn,
					reg_name(sf, rd, !s, rdb),
					reg_name(sf, rn, 1, rnb), imm12);
		return snprintf(buf, n, "%s %s, %s, #%u", mn,
				reg_name(sf, rd, !s, rdb),
				reg_name(sf, rn, 1, rnb), imm12);
	}

	/* Logical (immediate) */
	if (op0 == 4u) {
		static const char *const mn[4] = { "and", "orr", "eor", "ands" };
		unsigned opc = (insn >> 29) & 3u;
		uint32_t imm13 = (insn >> 10) & 0x1FFFu;
		uint64_t val = 0;
		if (!a64_decode_bitmask(sf, imm13, &val))
			return -1;
		if (opc == 1u && rn == 31u && !movw_alias_any(val, sf ? 64u : 32u))
			return snprintf(buf, n, "mov %s, #%" PRId64,
					reg_name(sf, rd, 1, rdb), sext_width(val, sf ? 64u : 32u));
		if (opc == 3u && rd == 31u)
			return snprintf(buf, n, "tst %s, #0x%" PRIx64,
					reg_name(sf, rn, 0, rnb), val);
		return snprintf(buf, n, "%s %s, %s, #0x%" PRIx64, mn[opc],
				reg_name(sf, rd, opc != 3u, rdb),
				reg_name(sf, rn, 0, rnb), val);
	}

	/* Move wide (immediate) */
	if (op0 == 5u) {
		unsigned opc = (insn >> 29) & 3u;
		unsigned hw = (insn >> 21) & 3u;
		unsigned imm16 = (insn >> 5) & 0xFFFFu;
		const char *mn;
		if (opc == 1u || (!sf && hw >= 2u))
			return -1;
		mn = (opc == 0u) ? "movn" : (opc == 2u) ? "movz" : "movk";
		if (opc != 3u) {
			unsigned width = sf ? 64u : 32u;
			uint64_t v = (uint64_t)imm16 << (hw * 16u);
			int alias;
			if (opc == 0u) {
				v = ~v;
				if (!sf)
					v &= 0xFFFFFFFFULL;
				alias = movn_alias(v, hw * 16u, width);
			} else {
				alias = movz_alias(v, hw * 16u, width);
			}
			if (alias)
				return snprintf(buf, n, "mov %s, #%" PRId64,
						reg_name(sf, rd, 0, rdb), sext_width(v, width));
		}
		if (hw != 0u)
			return snprintf(buf, n, "%s %s, #%u, lsl #%u", mn,
					reg_name(sf, rd, 0, rdb), imm16, hw * 16u);
		return snprintf(buf, n, "%s %s, #%u", mn,
				reg_name(sf, rd, 0, rdb), imm16);
	}

	/* Bitfield */
	if (op0 == 6u) {
		unsigned opc = (insn >> 29) & 3u;
		unsigned nbit = (insn >> 22) & 1u;
		unsigned immr = (insn >> 16) & 0x3Fu;
		unsigned imms = (insn >> 10) & 0x3Fu;
		unsigned width = sf ? 64u : 32u;
		if (opc == 3u || nbit != (unsigned)sf)
			return -1;
		if (!sf && (immr >= 32u || imms >= 32u))
			return -1;
		if (opc == 0u) { /* SBFM */
			if (immr == 0u && imms == 7u)
				return snprintf(buf, n, "sxtb %s, %s",
						reg_name(sf, rd, 0, rdb),
						reg_name(0, rn, 0, rnb));
			if (immr == 0u && imms == 15u)
				return snprintf(buf, n, "sxth %s, %s",
						reg_name(sf, rd, 0, rdb),
						reg_name(0, rn, 0, rnb));
			if (sf && immr == 0u && imms == 31u)
				return snprintf(buf, n, "sxtw %s, %s",
						reg_name(1, rd, 0, rdb),
						reg_name(0, rn, 0, rnb));
			if (imms == width - 1u)
				return snprintf(buf, n, "asr %s, %s, #%u",
						reg_name(sf, rd, 0, rdb),
						reg_name(sf, rn, 0, rnb), immr);
			if (imms >= immr)
				return snprintf(buf, n, "sbfx %s, %s, #%u, #%u",
						reg_name(sf, rd, 0, rdb),
						reg_name(sf, rn, 0, rnb),
						immr, imms - immr + 1u);
			return snprintf(buf, n, "sbfiz %s, %s, #%u, #%u",
					reg_name(sf, rd, 0, rdb),
					reg_name(sf, rn, 0, rnb), width - immr, imms + 1u);
		}
		if (opc == 2u) { /* UBFM */
			if (!sf && immr == 0u && imms == 7u)
				return snprintf(buf, n, "uxtb %s, %s",
						reg_name(0, rd, 0, rdb),
						reg_name(0, rn, 0, rnb));
			if (!sf && immr == 0u && imms == 15u)
				return snprintf(buf, n, "uxth %s, %s",
						reg_name(0, rd, 0, rdb),
						reg_name(0, rn, 0, rnb));
			if (imms == width - 1u)
				return snprintf(buf, n, "lsr %s, %s, #%u",
						reg_name(sf, rd, 0, rdb),
						reg_name(sf, rn, 0, rnb), immr);
			if (imms + 1u == immr)
				return snprintf(buf, n, "lsl %s, %s, #%u",
						reg_name(sf, rd, 0, rdb),
						reg_name(sf, rn, 0, rnb), width - immr);
			if (imms >= immr)
				return snprintf(buf, n, "ubfx %s, %s, #%u, #%u",
						reg_name(sf, rd, 0, rdb),
						reg_name(sf, rn, 0, rnb),
						immr, imms - immr + 1u);
			return snprintf(buf, n, "ubfiz %s, %s, #%u, #%u",
					reg_name(sf, rd, 0, rdb),
					reg_name(sf, rn, 0, rnb), width - immr, imms + 1u);
		}
		/* BFM */
		if (imms < immr) {
			if (rn == 31u)
				return snprintf(buf, n, "bfc %s, #%u, #%u",
						reg_name(sf, rd, 0, rdb),
						width - immr, imms + 1u);
			return snprintf(buf, n, "bfi %s, %s, #%u, #%u",
					reg_name(sf, rd, 0, rdb),
					reg_name(sf, rn, 0, rnb),
					width - immr, imms + 1u);
		}
		return snprintf(buf, n, "bfxil %s, %s, #%u, #%u",
				reg_name(sf, rd, 0, rdb),
				reg_name(sf, rn, 0, rnb), immr, imms - immr + 1u);
	}

	/* Extract */
	if (op0 == 7u && ((insn >> 29) & 3u) == 0u && ((insn >> 21) & 1u) == 0u) {
		unsigned nbit = (insn >> 22) & 1u;
		unsigned rm = (insn >> 16) & 31u;
		unsigned imms = (insn >> 10) & 0x3Fu;
		char rmb[8];
		if (nbit != (unsigned)sf || (!sf && imms >= 32u))
			return -1;
		if (rn == rm)
			return snprintf(buf, n, "ror %s, %s, #%u",
					reg_name(sf, rd, 0, rdb),
					reg_name(sf, rn, 0, rnb), imms);
		return snprintf(buf, n, "extr %s, %s, %s, #%u",
				reg_name(sf, rd, 0, rdb),
				reg_name(sf, rn, 0, rnb),
				reg_name(sf, rm, 0, rmb), imms);
	}

	return -1;
}

static int disasm_branch_sys(uint32_t insn, uint64_t pc, char *buf, size_t n)
{
	unsigned top = insn >> 26;
	char rnb[8], tmp[24];

	/* B / BL */
	if (top == 0x05u || top == 0x25u) {
		int64_t off = sext(insn & 0x03FFFFFFu, 26) * 4;
		return snprintf(buf, n, "%s 0x%" PRIx64,
				(top == 0x25u) ? "bl" : "b", pc + (uint64_t)off);
	}

	/* B.cond */
	if ((insn & 0xFF000010u) == 0x54000000u) {
		int64_t off = sext((insn >> 5) & 0x7FFFFu, 19) * 4;
		return snprintf(buf, n, "b.%s 0x%" PRIx64,
				cond_names[insn & 15u], pc + (uint64_t)off);
	}

	/* CBZ / CBNZ */
	if ((insn & 0x7E000000u) == 0x34000000u) {
		int sf = (int)((insn >> 31) & 1u);
		unsigned nz = (insn >> 24) & 1u;
		int64_t off = sext((insn >> 5) & 0x7FFFFu, 19) * 4;
		return snprintf(buf, n, "%s %s, 0x%" PRIx64,
				nz ? "cbnz" : "cbz",
				reg_name(sf, insn & 31u, 0, rnb), pc + (uint64_t)off);
	}

	/* TBZ / TBNZ */
	if ((insn & 0x7E000000u) == 0x36000000u) {
		unsigned b5 = (insn >> 31) & 1u;
		unsigned nz = (insn >> 24) & 1u;
		unsigned b40 = (insn >> 19) & 31u;
		unsigned bit = (b5 << 5) | b40;
		int64_t off = sext((insn >> 5) & 0x3FFFu, 14) * 4;
		return snprintf(buf, n, "%s %s, #%u, 0x%" PRIx64,
				nz ? "tbnz" : "tbz",
				reg_name((int)b5, insn & 31u, 0, rnb), bit,
				pc + (uint64_t)off);
	}

	/* Unconditional branch (register): BR, BLR, RET */
	if ((insn & 0xFE1FFC1Fu) == 0xD61F0000u) {
		unsigned opc = (insn >> 21) & 3u;
		unsigned rn = (insn >> 5) & 31u;
		if (opc == 0u)
			return snprintf(buf, n, "br %s", reg_name(1, rn, 0, rnb));
		if (opc == 1u)
			return snprintf(buf, n, "blr %s", reg_name(1, rn, 0, rnb));
		if (opc == 2u) {
			if (rn == 30u)
				return snprintf(buf, n, "ret");
			return snprintf(buf, n, "ret %s", reg_name(1, rn, 0, rnb));
		}
		return -1;
	}

	/* Exceptions: SVC / BRK */
	if ((insn & 0xFFE0001Fu) == 0xD4000001u || (insn & 0xFFE0001Fu) == 0xD4200000u) {
		unsigned imm16 = (insn >> 5) & 0xFFFFu;
		const char *mn = (insn & 1u) ? "svc" : "brk";
		if (imm16 == 0u)
			return snprintf(buf, n, "%s #0", mn);
		return snprintf(buf, n, "%s #0x%x", mn, imm16);
	}

	/* Hints: NOP, YIELD */
	if (insn == 0xD503201Fu)
		return snprintf(buf, n, "nop");
	if (insn == 0xD503203Fu)
		return snprintf(buf, n, "yield");

	/* Barriers & CLREX */
	if ((insn & 0xFFFFF01Fu) == 0xD503301Fu) {
		unsigned crm = (insn >> 8) & 15u;
		unsigned op2 = (insn >> 5) & 7u;
		if (op2 == 2u) {
			if (crm == 15u)
				return snprintf(buf, n, "clrex");
			return snprintf(buf, n, "clrex #%u", crm);
		}
		if (op2 == 4u)
			return snprintf(buf, n, "dsb %s", barrier_name(crm, tmp));
		if (op2 == 5u)
			return snprintf(buf, n, "dmb %s", barrier_name(crm, tmp));
		if (op2 == 6u) {
			if (crm == 15u)
				return snprintf(buf, n, "isb");
			return snprintf(buf, n, "isb #%u", crm);
		}
		return -1;
	}

	/* MRS / MSR */
	if ((insn & 0xFFD00000u) == 0xD5100000u) {
		unsigned is_mrs = (insn >> 21) & 1u;
		unsigned rt = insn & 31u;
		uint32_t o0 = (insn >> 19) & 1u;
		uint32_t sysreg = ((2u + o0) << 14) | ((insn >> 5) & 0x3FFFu);
		if (is_mrs)
			return snprintf(buf, n, "mrs %s, %s",
					reg_name(1, rt, 0, rnb), sysreg_name(sysreg, tmp));
		return snprintf(buf, n, "msr %s, %s",
				sysreg_name(sysreg, tmp), reg_name(1, rt, 0, rnb));
	}

	return -1;
}

static int disasm_dp_reg(uint32_t insn, char *buf, size_t n)
{
	int sf = (int)((insn >> 31) & 1u);
	unsigned rd = insn & 31u;
	unsigned rn = (insn >> 5) & 31u;
	unsigned rm = (insn >> 16) & 31u;
	char rdb[8], rnb[8], rmb[8], rab[8];

	/* Logical (shifted register) */
	if ((insn & 0x1F000000u) == 0x0A000000u) {
		static const char *const mn[8] = {
			"and", "bic", "orr", "orn", "eor", "eon", "ands", "bics"
		};
		unsigned opc = (insn >> 29) & 3u;
		unsigned shift = (insn >> 22) & 3u;
		unsigned nbit = (insn >> 21) & 1u;
		unsigned imm6 = (insn >> 10) & 0x3Fu;
		unsigned idx = (opc << 1) | nbit;
		if (!sf && imm6 >= 32u)
			return -1;
		if (opc == 1u && nbit == 0u && rn == 31u && shift == 0u && imm6 == 0u)
			return snprintf(buf, n, "mov %s, %s",
					reg_name(sf, rd, 0, rdb), reg_name(sf, rm, 0, rmb));
		if (opc == 1u && nbit == 1u && rn == 31u) {
			if (imm6 != 0u)
				return snprintf(buf, n, "mvn %s, %s, %s #%u",
						reg_name(sf, rd, 0, rdb),
						reg_name(sf, rm, 0, rmb),
						shift_names[shift], imm6);
			return snprintf(buf, n, "mvn %s, %s",
					reg_name(sf, rd, 0, rdb), reg_name(sf, rm, 0, rmb));
		}
		if (opc == 3u && nbit == 0u && rd == 31u) {
			if (imm6 != 0u)
				return snprintf(buf, n, "tst %s, %s, %s #%u",
						reg_name(sf, rn, 0, rnb),
						reg_name(sf, rm, 0, rmb),
						shift_names[shift], imm6);
			return snprintf(buf, n, "tst %s, %s",
					reg_name(sf, rn, 0, rnb), reg_name(sf, rm, 0, rmb));
		}
		if (imm6 != 0u)
			return snprintf(buf, n, "%s %s, %s, %s, %s #%u", mn[idx],
					reg_name(sf, rd, 0, rdb),
					reg_name(sf, rn, 0, rnb),
					reg_name(sf, rm, 0, rmb),
					shift_names[shift], imm6);
		return snprintf(buf, n, "%s %s, %s, %s", mn[idx],
				reg_name(sf, rd, 0, rdb),
				reg_name(sf, rn, 0, rnb),
				reg_name(sf, rm, 0, rmb));
	}

	/* Add/Sub (shifted register) */
	if ((insn & 0x1F200000u) == 0x0B000000u) {
		unsigned op = (insn >> 30) & 1u;
		unsigned s = (insn >> 29) & 1u;
		unsigned shift = (insn >> 22) & 3u;
		unsigned imm6 = (insn >> 10) & 0x3Fu;
		const char *mn;
		if (shift == 3u || (!sf && imm6 >= 32u))
			return -1;
		if (s && rd == 31u) {
			mn = op ? "cmp" : "cmn";
			if (imm6 != 0u)
				return snprintf(buf, n, "%s %s, %s, %s #%u", mn,
						reg_name(sf, rn, 0, rnb),
						reg_name(sf, rm, 0, rmb),
						shift_names[shift], imm6);
			return snprintf(buf, n, "%s %s, %s", mn,
					reg_name(sf, rn, 0, rnb), reg_name(sf, rm, 0, rmb));
		}
		if (op && rn == 31u) {
			mn = s ? "negs" : "neg";
			if (imm6 != 0u)
				return snprintf(buf, n, "%s %s, %s, %s #%u", mn,
						reg_name(sf, rd, 0, rdb),
						reg_name(sf, rm, 0, rmb),
						shift_names[shift], imm6);
			return snprintf(buf, n, "%s %s, %s", mn,
					reg_name(sf, rd, 0, rdb), reg_name(sf, rm, 0, rmb));
		}
		mn = op ? (s ? "subs" : "sub") : (s ? "adds" : "add");
		if (imm6 != 0u)
			return snprintf(buf, n, "%s %s, %s, %s, %s #%u", mn,
					reg_name(sf, rd, 0, rdb),
					reg_name(sf, rn, 0, rnb),
					reg_name(sf, rm, 0, rmb),
					shift_names[shift], imm6);
		return snprintf(buf, n, "%s %s, %s, %s", mn,
				reg_name(sf, rd, 0, rdb),
				reg_name(sf, rn, 0, rnb),
				reg_name(sf, rm, 0, rmb));
	}

	/* Add/Sub (extended register) */
	if ((insn & 0x1FE00000u) == 0x0B200000u) {
		unsigned op = (insn >> 30) & 1u;
		unsigned s = (insn >> 29) & 1u;
		unsigned ext = (insn >> 13) & 7u;
		unsigned imm3 = (insn >> 10) & 7u;
		int rm_sf = (sf && (ext == A64_UXTX || ext == A64_SXTX)) ? 1 : 0;
		const char *mn;
		char extb[16];
		if (imm3 > 4u)
			return -1;
		/* with sp in rd or rn, the extend that changes nothing is lsl,
		 * and lsl #0 is left out (as llvm-objdump prints it) */
		if (((!s && rd == 31u) || rn == 31u) && ext == (sf ? A64_UXTX : A64_UXTW)) {
			if (imm3 != 0u)
				snprintf(extb, sizeof extb, ", lsl #%u", imm3);
			else
				extb[0] = 0;
		} else if (imm3 != 0u) {
			snprintf(extb, sizeof extb, ", %s #%u", ext_names[ext], imm3);
		} else {
			snprintf(extb, sizeof extb, ", %s", ext_names[ext]);
		}
		if (s && rd == 31u)
			return snprintf(buf, n, "%s %s, %s%s", op ? "cmp" : "cmn",
					reg_name(sf, rn, 1, rnb),
					reg_name(rm_sf, rm, 0, rmb), extb);
		mn = op ? (s ? "subs" : "sub") : (s ? "adds" : "add");
		return snprintf(buf, n, "%s %s, %s, %s%s", mn,
				reg_name(sf, rd, !s, rdb),
				reg_name(sf, rn, 1, rnb),
				reg_name(rm_sf, rm, 0, rmb), extb);
	}

	/* Conditional select */
	if ((insn & 0x3FE00800u) == 0x1A800000u) {
		unsigned op = (insn >> 30) & 1u;
		unsigned op2 = (insn >> 10) & 1u;
		unsigned cond = (insn >> 12) & 15u;
		const char *mn;
		if (!op && op2 && rn == 31u && rm == 31u && (cond & 0xEu) != 0xEu)
			return snprintf(buf, n, "cset %s, %s",
					reg_name(sf, rd, 0, rdb), cond_names[cond ^ 1u]);
		if (op && !op2 && rn == 31u && rm == 31u && (cond & 0xEu) != 0xEu)
			return snprintf(buf, n, "csetm %s, %s",
					reg_name(sf, rd, 0, rdb), cond_names[cond ^ 1u]);
		if (!op && op2 && rn == rm && rn != 31u && (cond & 0xEu) != 0xEu)
			return snprintf(buf, n, "cinc %s, %s, %s",
					reg_name(sf, rd, 0, rdb),
					reg_name(sf, rn, 0, rnb), cond_names[cond ^ 1u]);
		if (op && rn == rm && (op2 || rn != 31u) && (cond & 0xEu) != 0xEu)
			return snprintf(buf, n, "%s %s, %s, %s", op2 ? "cneg" : "cinv",
					reg_name(sf, rd, 0, rdb),
					reg_name(sf, rn, 0, rnb), cond_names[cond ^ 1u]);
		mn = op ? (op2 ? "csneg" : "csinv") : (op2 ? "csinc" : "csel");
		return snprintf(buf, n, "%s %s, %s, %s, %s", mn,
				reg_name(sf, rd, 0, rdb), reg_name(sf, rn, 0, rnb),
				reg_name(sf, rm, 0, rmb), cond_names[cond]);
	}

	/* Data-processing (2 source) */
	if ((insn & 0x7FE00000u) == 0x1AC00000u) {
		unsigned opcode = (insn >> 10) & 0x3Fu;
		const char *mn = NULL;
		switch (opcode) {
		case 0x17u:
			if (!sf) return -1;
			return snprintf(buf, n, "crc32cx %s, %s, %s", reg_name(0, rd, 0, rdb),
					reg_name(0, rn, 0, rnb), reg_name(1, rm, 0, rmb));
		case 0x02u: mn = "udiv"; break;
		case 0x03u: mn = "sdiv"; break;
		case 0x08u: mn = "lsl";  break;
		case 0x09u: mn = "lsr";  break;
		case 0x0Au: mn = "asr";  break;
		case 0x0Bu: mn = "ror";  break;
		default: return -1;
		}
		return snprintf(buf, n, "%s %s, %s, %s", mn,
				reg_name(sf, rd, 0, rdb),
				reg_name(sf, rn, 0, rnb),
				reg_name(sf, rm, 0, rmb));
	}

	/* Data-processing (1 source) */
	if ((insn & 0x7FE00000u) == 0x5AC00000u) {
		unsigned op2 = (insn >> 16) & 31u;
		unsigned opcode = (insn >> 10) & 0x3Fu;
		const char *mn = NULL;
		if (op2 != 0u)
			return -1;
		switch (opcode) {
		case 0x00u: mn = "rbit";  break;
		case 0x01u: mn = "rev16"; break;
		case 0x02u: mn = sf ? "rev32" : "rev"; break;
		case 0x03u: if (!sf) return -1; mn = "rev"; break;
		case 0x04u: mn = "clz";   break;
		default: return -1;
		}
		return snprintf(buf, n, "%s %s, %s", mn,
				reg_name(sf, rd, 0, rdb), reg_name(sf, rn, 0, rnb));
	}

	/* Data-processing (3 source) */
	if ((insn & 0x7F000000u) == 0x1B000000u) {
		unsigned op31 = (insn >> 21) & 7u;
		unsigned o0 = (insn >> 15) & 1u;
		unsigned ra = (insn >> 10) & 31u;
		if (op31 == 0u) {
			if (ra == 31u)
				return snprintf(buf, n, "%s %s, %s, %s",
						o0 ? "mneg" : "mul",
						reg_name(sf, rd, 0, rdb),
						reg_name(sf, rn, 0, rnb),
						reg_name(sf, rm, 0, rmb));
			return snprintf(buf, n, "%s %s, %s, %s, %s",
					o0 ? "msub" : "madd",
					reg_name(sf, rd, 0, rdb),
					reg_name(sf, rn, 0, rnb),
					reg_name(sf, rm, 0, rmb),
					reg_name(sf, ra, 0, rab));
		}
		if (sf && (op31 == 1u || op31 == 5u) && o0 == 0u) {
			int is_u = (op31 == 5u);
			if (ra == 31u)
				return snprintf(buf, n, "%s %s, %s, %s",
						is_u ? "umull" : "smull",
						reg_name(1, rd, 0, rdb),
						reg_name(0, rn, 0, rnb),
						reg_name(0, rm, 0, rmb));
			return snprintf(buf, n, "%s %s, %s, %s, %s",
					is_u ? "umaddl" : "smaddl",
					reg_name(1, rd, 0, rdb),
					reg_name(0, rn, 0, rnb),
					reg_name(0, rm, 0, rmb),
					reg_name(1, ra, 0, rab));
		}
		if (sf && (op31 == 2u || op31 == 6u) && o0 == 0u && ra == 31u) {
			return snprintf(buf, n, "%s %s, %s, %s",
					(op31 == 6u) ? "umulh" : "smulh",
					reg_name(1, rd, 0, rdb),
					reg_name(1, rn, 0, rnb),
					reg_name(1, rm, 0, rmb));
		}
	}

	return -1;
}

static int disasm_ldst(uint32_t insn, char *buf, size_t n)
{
	unsigned rt = insn & 31u;
	unsigned rn = (insn >> 5) & 31u;
	char rtb[8], rt2b[8], rnb[8], rmb[8], rsb[8];

	/* Exclusive and acquire/release */
	if ((insn & 0x3F000000u) == 0x08000000u) {
		unsigned size = (insn >> 30) & 3u;
		unsigned o2 = (insn >> 23) & 1u;
		unsigned is_load = (insn >> 22) & 1u;
		unsigned o1 = (insn >> 21) & 1u;
		unsigned rs = (insn >> 16) & 31u;
		unsigned o0 = (insn >> 15) & 1u;
		unsigned rt2 = (insn >> 10) & 31u;
		int sf = (size == 3u);
		const char *sfx = (size == 0u) ? "b" : (size == 1u) ? "h" : "";

		if (o1 != 0u || rt2 != 31u)
			return -1;
		if (!o2 && is_load && rs == 31u) {
			return snprintf(buf, n, "%s%s %s, [%s]",
					o0 ? "ldaxr" : "ldxr", sfx,
					reg_name(sf, rt, 0, rtb), reg_name(1, rn, 1, rnb));
		}
		if (!o2 && !is_load) {
			return snprintf(buf, n, "%s%s %s, %s, [%s]",
					o0 ? "stlxr" : "stxr", sfx,
					reg_name(0, rs, 0, rsb),
					reg_name(sf, rt, 0, rtb), reg_name(1, rn, 1, rnb));
		}
		if (o2 && o0 && rs == 31u) {
			return snprintf(buf, n, "%s%s %s, [%s]",
					is_load ? "ldar" : "stlr", sfx,
					reg_name(sf, rt, 0, rtb), reg_name(1, rn, 1, rnb));
		}
		return -1;
	}

	/* Load/Store Pair */
	if ((insn & 0x3A000000u) == 0x28000000u) {
		unsigned opc = (insn >> 30) & 3u;
		unsigned v = (insn >> 26) & 1u;
		unsigned mode = (insn >> 23) & 7u;
		unsigned is_load = (insn >> 22) & 1u;
		unsigned rt2 = (insn >> 10) & 31u;
		int64_t imm7 = sext((insn >> 15) & 0x7Fu, 7);
		unsigned shift;
		int64_t off;
		const char *mn = is_load ? "ldp" : "stp";

		if (mode < 1u || mode > 3u)
			return -1;
		if (v) {
			if (opc > 2u)
				return -1;
			shift = 2u + opc;
			snprintf(rtb, sizeof(rtb), "%s%u", fp_prefix[opc], rt);
			snprintf(rt2b, sizeof(rt2b), "%s%u", fp_prefix[opc], rt2);
		} else {
			if (opc == 3u || (opc == 1u && !is_load))
				return -1;
			if (opc == 1u) {
				mn = "ldpsw";
				shift = 2u;
				snprintf(rtb, sizeof(rtb), "%s", reg_name(1, rt, 0, rsb));
				snprintf(rt2b, sizeof(rt2b), "%s", reg_name(1, rt2, 0, rmb));
			} else {
				int sf = (opc == 2u);
				shift = 2u + (unsigned)sf;
				snprintf(rtb, sizeof(rtb), "%s", reg_name(sf, rt, 0, rsb));
				snprintf(rt2b, sizeof(rt2b), "%s", reg_name(sf, rt2, 0, rmb));
			}
		}
		off = (int64_t)((uint64_t)imm7 << shift);
		if (mode == 1u)
			return snprintf(buf, n, "%s %s, %s, [%s], #%" PRId64,
					mn, rtb, rt2b, reg_name(1, rn, 1, rnb), off);
		if (mode == 3u)
			return snprintf(buf, n, "%s %s, %s, [%s, #%" PRId64 "]!",
					mn, rtb, rt2b, reg_name(1, rn, 1, rnb), off);
		if (off == 0)
			return snprintf(buf, n, "%s %s, %s, [%s]",
					mn, rtb, rt2b, reg_name(1, rn, 1, rnb));
		return snprintf(buf, n, "%s %s, %s, [%s, #%" PRId64 "]",
				mn, rtb, rt2b, reg_name(1, rn, 1, rnb), off);
	}

	/* Load/Store single register (unsigned imm, unscaled, pre, post, reg offset) */
	if ((insn & 0x3B000000u) == 0x39000000u || (insn & 0x3B000000u) == 0x38000000u) {
		unsigned size = (insn >> 30) & 3u;
		unsigned v = (insn >> 26) & 1u;
		unsigned uimm_form = (insn >> 24) & 1u;
		unsigned opc = (insn >> 22) & 3u;
		unsigned shift = size;
		const char *mn = NULL;
		const char *mn_u = NULL;

		if (v) {
			int fp_sz;
			if (size == 2u && opc <= 1u)      { fp_sz = A64_FP_S; shift = 2u; }
			else if (size == 3u && opc <= 1u) { fp_sz = A64_FP_D; shift = 3u; }
			else if (size == 0u && opc >= 2u) { fp_sz = A64_FP_Q; shift = 4u; }
			else return -1;
			mn = (opc & 1u) ? "ldr" : "str";
			mn_u = (opc & 1u) ? "ldur" : "stur";
			snprintf(rtb, sizeof(rtb), "%s%u", fp_prefix[fp_sz], rt);
		} else {
			int sf = 0;
			if (size == 0u) {
				static const char *const m[4]  = { "strb", "ldrb", "ldrsb", "ldrsb" };
				static const char *const mu[4] = { "sturb", "ldurb", "ldursb", "ldursb" };
				mn = m[opc]; mn_u = mu[opc]; sf = (opc == 2u);
			} else if (size == 1u) {
				static const char *const m[4]  = { "strh", "ldrh", "ldrsh", "ldrsh" };
				static const char *const mu[4] = { "sturh", "ldurh", "ldursh", "ldursh" };
				mn = m[opc]; mn_u = mu[opc]; sf = (opc == 2u);
			} else if (size == 2u) {
				if (opc == 3u) return -1;
				mn   = (opc == 0u) ? "str"  : (opc == 1u) ? "ldr"  : "ldrsw";
				mn_u = (opc == 0u) ? "stur" : (opc == 1u) ? "ldur" : "ldursw";
				sf = (opc == 2u);
			} else {
				if (opc >= 2u) return -1;
				mn   = opc ? "ldr"  : "str";
				mn_u = opc ? "ldur" : "stur";
				sf = 1;
			}
			snprintf(rtb, sizeof(rtb), "%s", reg_name(sf, rt, 0, rsb));
		}

		if (uimm_form) {
			uint32_t off = ((insn >> 10) & 0xFFFu) << shift;
			if (off == 0u)
				return snprintf(buf, n, "%s %s, [%s]",
						mn, rtb, reg_name(1, rn, 1, rnb));
			return snprintf(buf, n, "%s %s, [%s, #%u]",
					mn, rtb, reg_name(1, rn, 1, rnb), off);
		}

		/* Register offset */
		if (((insn >> 21) & 1u) == 1u && ((insn >> 10) & 3u) == 2u) {
			unsigned rm = (insn >> 16) & 31u;
			unsigned opt = (insn >> 13) & 7u;
			unsigned sbit = (insn >> 12) & 1u;
			int rm_sf = (opt & 1u) ? 1 : 0;
			if (opt != 2u && opt != 3u && opt != 6u && opt != 7u)
				return -1;
			if (opt == 3u) {
				if (sbit)
					return snprintf(buf, n, "%s %s, [%s, %s, lsl #%u]",
							mn, rtb, reg_name(1, rn, 1, rnb),
							reg_name(1, rm, 0, rmb), shift);
				return snprintf(buf, n, "%s %s, [%s, %s]",
						mn, rtb, reg_name(1, rn, 1, rnb),
						reg_name(1, rm, 0, rmb));
			}
			if (sbit)
				return snprintf(buf, n, "%s %s, [%s, %s, %s #%u]",
						mn, rtb, reg_name(1, rn, 1, rnb),
						reg_name(rm_sf, rm, 0, rmb),
						ext_names[opt], shift);
			return snprintf(buf, n, "%s %s, [%s, %s, %s]",
					mn, rtb, reg_name(1, rn, 1, rnb),
					reg_name(rm_sf, rm, 0, rmb), ext_names[opt]);
		}

		/* Unscaled / pre-index / post-index */
		if (((insn >> 21) & 1u) == 0u) {
			unsigned mode = (insn >> 10) & 3u;
			int64_t off = sext((insn >> 12) & 0x1FFu, 9);
			if (mode == 0u) {
				if (off == 0)
					return snprintf(buf, n, "%s %s, [%s]",
							mn_u, rtb, reg_name(1, rn, 1, rnb));
				return snprintf(buf, n, "%s %s, [%s, #%" PRId64 "]",
						mn_u, rtb, reg_name(1, rn, 1, rnb), off);
			}
			if (mode == 1u)
				return snprintf(buf, n, "%s %s, [%s], #%" PRId64,
						mn, rtb, reg_name(1, rn, 1, rnb), off);
			if (mode == 3u)
				return snprintf(buf, n, "%s %s, [%s, #%" PRId64 "]!",
						mn, rtb, reg_name(1, rn, 1, rnb), off);
		}
	}

	return -1;
}

static int disasm_fp(uint32_t insn, char *buf, size_t n)
{
	unsigned rd = insn & 31u;
	unsigned rn = (insn >> 5) & 31u;
	unsigned rm = (insn >> 16) & 31u;
	unsigned ftype = (insn >> 22) & 3u;
	char rdb[8], rnb[8];

	/* Scalar FP 3-source (FMADD / FMSUB) */
	if ((insn & 0xFF200000u) == 0x1F000000u) {
		unsigned o0 = (insn >> 15) & 1u;
		unsigned ra = (insn >> 10) & 31u;
		if (ftype > 1u)
			return -1;
		return snprintf(buf, n, "%s %s%u, %s%u, %s%u, %s%u",
				o0 ? "fmsub" : "fmadd",
				fp_prefix[ftype], rd, fp_prefix[ftype], rn,
				fp_prefix[ftype], rm, fp_prefix[ftype], ra);
	}

	/* Scalar FP 1-source */
	if ((insn & 0xFF207C00u) == 0x1E204000u) {
		unsigned opcode = (insn >> 15) & 0x3Fu;
		const char *mn = NULL;
		if (ftype > 1u)
			return -1;
		if (opcode == 0x05u && ftype == 0u)
			return snprintf(buf, n, "fcvt d%u, s%u", rd, rn);
		if (opcode == 0x04u && ftype == 1u)
			return snprintf(buf, n, "fcvt s%u, d%u", rd, rn);
		switch (opcode) {
		case 0x00u: mn = "fmov";  break;
		case 0x01u: mn = "fabs";  break;
		case 0x02u: mn = "fneg";  break;
		case 0x03u: mn = "fsqrt"; break;
		default: return -1;
		}
		return snprintf(buf, n, "%s %s%u, %s%u", mn,
				fp_prefix[ftype], rd, fp_prefix[ftype], rn);
	}

	/* Scalar FP 2-source */
	if ((insn & 0xFF200C00u) == 0x1E200800u) {
		static const char *const mn[6] = {
			"fmul", "fdiv", "fadd", "fsub", "fmax", "fmin"
		};
		unsigned opcode = (insn >> 12) & 15u;
		if (ftype > 1u || opcode >= 6u)
			return -1;
		return snprintf(buf, n, "%s %s%u, %s%u, %s%u", mn[opcode],
				fp_prefix[ftype], rd, fp_prefix[ftype], rn,
				fp_prefix[ftype], rm);
	}

	/* FMOV (scalar, immediate): the value as llvm-objdump prints it */
	if ((insn & 0xFF201FE0u) == 0x1E201000u) {
		if (ftype > 1u)
			return -1;
		uint64_t bits = fp_expand_imm(ftype ? A64_FP_D : A64_FP_S, (insn >> 13) & 0xFFu);
		double v;
		if (ftype) {
			memcpy(&v, &bits, sizeof v);
		} else {
			uint32_t b32 = (uint32_t)bits;
			float fv;
			memcpy(&fv, &b32, sizeof fv);
			v = fv;
		}
		return snprintf(buf, n, "fmov %s%u, #%.8f", fp_prefix[ftype], rd, v);
	}

	/* Scalar FP compare */
	if ((insn & 0xFF20FC17u) == 0x1E202000u) {
		unsigned is_zero = (insn >> 3) & 1u;
		if (ftype > 1u)
			return -1;
		if (is_zero) {
			if (rm != 0u)
				return -1;
			return snprintf(buf, n, "fcmp %s%u, #0.0", fp_prefix[ftype], rn);
		}
		return snprintf(buf, n, "fcmp %s%u, %s%u",
				fp_prefix[ftype], rn, fp_prefix[ftype], rm);
	}

	/* Scalar FP conditional select */
	if ((insn & 0xFF200C00u) == 0x1E200C00u) {
		unsigned cond = (insn >> 12) & 15u;
		if (ftype > 1u)
			return -1;
		return snprintf(buf, n, "fcsel %s%u, %s%u, %s%u, %s",
				fp_prefix[ftype], rd, fp_prefix[ftype], rn,
				fp_prefix[ftype], rm, cond_names[cond]);
	}

	/* Conversion between FP and integer / FMOV GPR <-> FP */
	if ((insn & 0x7F20FC00u) == 0x1E200000u) {
		int sf = (int)((insn >> 31) & 1u);
		unsigned rmode = (insn >> 19) & 3u;
		unsigned opcode = (insn >> 16) & 7u;
		if (ftype > 1u)
			return -1;
		if (rmode == 0u && opcode == 2u)
			return snprintf(buf, n, "scvtf %s%u, %s",
					fp_prefix[ftype], rd, reg_name(sf, rn, 0, rnb));
		if (rmode == 0u && opcode == 3u)
			return snprintf(buf, n, "ucvtf %s%u, %s",
					fp_prefix[ftype], rd, reg_name(sf, rn, 0, rnb));
		if (rmode == 3u && opcode == 0u)
			return snprintf(buf, n, "fcvtzs %s, %s%u",
					reg_name(sf, rd, 0, rdb), fp_prefix[ftype], rn);
		if (rmode == 3u && opcode == 1u)
			return snprintf(buf, n, "fcvtzu %s, %s%u",
					reg_name(sf, rd, 0, rdb), fp_prefix[ftype], rn);
		if (rmode == 0u && opcode == 6u && (unsigned)sf == ftype)
			return snprintf(buf, n, "fmov %s, %s%u",
					reg_name(sf, rd, 0, rdb), fp_prefix[ftype], rn);
		if (rmode == 0u && opcode == 7u && (unsigned)sf == ftype)
			return snprintf(buf, n, "fmov %s%u, %s",
					fp_prefix[ftype], rd, reg_name(sf, rn, 0, rnb));
	}

	return -1;
}

/* Table for NEON three-same instructions. */
struct neon_3same_desc {
	uint8_t u;
	uint8_t opcode;
	uint8_t kind; /* 0=int, 1=bit(size fixed), 2=fp */
	uint8_t sz_match; /* for kind==1: exact size; for kind==2: size>>1 */
	const char *name;
};

static const struct neon_3same_desc neon_3same_tbl[] = {
	{ 0, 0x10, 0, 0, "add" },
	{ 1, 0x10, 0, 0, "sub" },
	{ 0, 0x13, 0, 0, "mul" },
	{ 0, 0x12, 0, 0, "mla" },
	{ 0, 0x08, 0, 0, "sshl" },
	{ 1, 0x08, 0, 0, "ushl" },
	{ 0, 0x0C, 0, 0, "smax" },
	{ 0, 0x0D, 0, 0, "smin" },
	{ 1, 0x0C, 0, 0, "umax" },
	{ 1, 0x0D, 0, 0, "umin" },
	{ 0, 0x17, 0, 0, "addp" },
	{ 1, 0x11, 0, 0, "cmeq" },
	{ 0, 0x06, 0, 0, "cmgt" },
	{ 0, 0x07, 0, 0, "cmge" },
	{ 1, 0x06, 0, 0, "cmhi" },
	{ 1, 0x07, 0, 0, "cmhs" },
	{ 0, 0x03, 1, 0, "and" },
	{ 0, 0x03, 1, 1, "bic" },
	{ 0, 0x03, 1, 2, "orr" },
	{ 1, 0x03, 1, 0, "eor" },
	{ 1, 0x03, 1, 1, "bsl" },
	{ 0, 0x1A, 2, 0, "fadd" },
	{ 0, 0x1A, 2, 1, "fsub" },
	{ 1, 0x1B, 2, 0, "fmul" },
	{ 1, 0x1F, 2, 0, "fdiv" },
	{ 0, 0x19, 2, 0, "fmla" },
	{ 0, 0x1E, 2, 0, "fmax" },
	{ 0, 0x1E, 2, 1, "fmin" },
	{ 0, 0x1C, 2, 0, "fcmeq" },
	{ 1, 0x1C, 2, 0, "fcmge" },
	{ 1, 0x1C, 2, 1, "fcmgt" },
	{ 1, 0x1A, 2, 0, "faddp" },
	{ 1, 0x1E, 2, 0, "fmaxp" },
	{ 1, 0x1E, 2, 1, "fminp" }
};

static int disasm_neon(uint32_t insn, char *buf, size_t n)
{
	unsigned q = (insn >> 30) & 1u;
	unsigned u = (insn >> 29) & 1u;
	unsigned size = (insn >> 22) & 3u;
	unsigned rd = insn & 31u;
	unsigned rn = (insn >> 5) & 31u;
	unsigned rm = (insn >> 16) & 31u;
	char rdb[8], rnb[8], rmb[8];

	if ((insn & 0xFFFFCC00u) == 0x4E284800u) {
		static const char *const aes[] = {"aese", "aesd", "aesmc", "aesimc"};
		return snprintf(buf, n, "%s v%u.16b, v%u.16b", aes[(insn >> 12) & 3u], rd, rn);
	}

	/* LD1 / ST1 multiple structures (no offset & post-index) */
	if ((insn & 0xBF200000u) == 0x0C000000u || (insn & 0xBF800000u) == 0x0C800000u) {
		unsigned post = (insn >> 23) & 1u;
		unsigned is_load = (insn >> 22) & 1u;
		unsigned opc = (insn >> 12) & 15u;
		unsigned esz = (insn >> 10) & 3u;
		unsigned arr = (esz << 1) | q;
		unsigned nregs = 0, i;
		char list[64];
		int pos = 0;

		if (!post && ((insn >> 16) & 31u) != 0u)
			return -1;
		for (i = 0; i < 4u; i++) {
			if (ld1_opcodes[i] == opc) {
				nregs = i + 1u;
				break;
			}
		}
		if (nregs == 0u)
			return -1;
		for (i = 0; i < nregs; i++) {
			pos += snprintf(list + pos, sizeof(list) - (size_t)pos,
					"%sv%u.%s", i ? ", " : "",
					(rd + i) & 31u, arr_names[arr]);
		}
		if (!post)
			return snprintf(buf, n, "%s { %s }, [%s]",
					is_load ? "ld1" : "st1", list,
					reg_name(1, rn, 1, rnb));
		if (rm == 31u)
			return snprintf(buf, n, "%s { %s }, [%s], #%u",
					is_load ? "ld1" : "st1", list,
					reg_name(1, rn, 1, rnb), nregs * (q ? 16u : 8u));
		return snprintf(buf, n, "%s { %s }, [%s], %s",
				is_load ? "ld1" : "st1", list,
				reg_name(1, rn, 1, rnb), reg_name(1, rm, 0, rmb));
	}

	/* USHLL/SSHLL #0 (UXTL/SXTL) */
	if ((insn & 0x9F80FC00u) == 0x0F00A400u && ((insn >> 19) & 0xFu) &&
	    ((insn >> 19) & 0xFu) < 8u) {
		unsigned immh = (insn >> 19) & 0xFu, sz = immh >= 4u ? 2u : immh >= 2u ? 1u : 0u;
		unsigned sh = ((insn >> 16) & 0x7Fu) - (8u << sz);
		return snprintf(buf, n, "%sshll%s v%u.%s, v%u.%s, #%u", u ? "u" : "s", q ? "2" : "", rd,
				arr_names[((sz + 1u) << 1) | 1u], rn, arr_names[(sz << 1) | q], sh);
	}
	/* SHRN, SHRN2 */
	if ((insn & 0x9F80FC00u) == 0x0F008400u && ((insn >> 19) & 0xFu) && ((insn >> 19) & 0xFu) < 8u) {
		unsigned immh = (insn >> 19) & 0xFu, sz = immh >= 4u ? 2u : immh >= 2u ? 1u : 0u;
		unsigned sh = 2u * (8u << sz) - ((insn >> 16) & 0x7Fu);
		return snprintf(buf, n, "shrn%s v%u.%s, v%u.%s, #%u", q ? "2" : "", rd,
				arr_names[(sz << 1) | q], rn, arr_names[((sz + 1u) << 1) | 1u], sh);
	}
	/* UADDW, SADDW (and the "2" forms) */
	if ((insn & 0x9F20FC00u) == 0x0E201000u && size <= 2u)
		return snprintf(buf, n, "%saddw%s v%u.%s, v%u.%s, v%u.%s", u ? "u" : "s", q ? "2" : "", rd,
				arr_names[((size + 1u) << 1) | 1u], rn, arr_names[((size + 1u) << 1) | 1u],
				(insn >> 16) & 31u, arr_names[(size << 1) | q]);
	/* XTN, XTN2 */
	if ((insn & 0xBF3FFC00u) == 0x0E212800u && size <= 2u)
		return snprintf(buf, n, "xtn%s v%u.%s, v%u.%s", q ? "2" : "", rd, arr_names[(size << 1) | q],
				rn, arr_names[((size + 1u) << 1) | 1u]);
	/* FMUL (by element), single (bit 22 clear) and double */
	if ((insn & 0xBF80F400u) == 0x0F809000u) {
		unsigned vm = (insn >> 16) & 31u, h = (insn >> 11) & 1u, l = (insn >> 21) & 1u;
		if ((insn >> 22) & 1u) {   /* .2d by d[h] */
			if (!q || l)
				return -1;
			return snprintf(buf, n, "fmul v%u.2d, v%u.2d, v%u.d[%u]", rd, rn, vm, h);
		}
		return snprintf(buf, n, "fmul v%u.%s, v%u.%s, v%u.s[%u]", rd, q ? "4s" : "2s", rn,
				q ? "4s" : "2s", vm, (h << 1) | l);
	}

	/* UDOT (vector) */
	if ((insn & 0xBFE0FC00u) == 0x2E809400u)
		return snprintf(buf, n, "udot v%u.%s, v%u.%s, v%u.%s", rd, q ? "4s" : "2s", rn,
				q ? "16b" : "8b", (insn >> 16) & 31u, q ? "16b" : "8b");

	/* Across lanes (ADDV, SMAXV, SMINV, UMAXV, UMINV) */
	if ((insn & 0x9F3E0C00u) == 0x0E300800u) {
		unsigned opcode = (insn >> 12) & 0x1Fu;
		unsigned arr = (size << 1) | q;
		const char *mn = NULL;
		const char *dst_p;
		if (size > 2u || (size == 2u && !q))
			return -1;
		dst_p = (size == 0u) ? "b" : (size == 1u) ? "h" : "s";
		if (opcode == 0x03u)   /* uaddlv, saddlv: one size wider */
			return snprintf(buf, n, "%s %s%u, v%u.%s", u ? "uaddlv" : "saddlv",
					(size == 0u) ? "h" : (size == 1u) ? "s" : "d", rd, rn, arr_names[arr]);
		if (!u && opcode == 0x0Au) mn = "smaxv";
		else if (!u && opcode == 0x1Au) mn = "sminv";
		else if (!u && opcode == 0x1Bu) mn = "addv";
		else if (u && opcode == 0x0Au)  mn = "umaxv";
		else if (u && opcode == 0x1Au)  mn = "uminv";
		else return -1;
		return snprintf(buf, n, "%s %s%u, v%u.%s",
				mn, dst_p, rd, rn, arr_names[arr]);
	}

	/* Two-register misc (REV64, REV32, REV16, NOT, ABS, NEG, FABS, FNEG, FSQRT) */
	if ((insn & 0x9F3E0C00u) == 0x0E200800u) {
		unsigned opcode = (insn >> 12) & 0x1Fu;
		unsigned arr = (size << 1) | q;
		if (!u && opcode == 0x00u && size <= 2u)
			return snprintf(buf, n, "rev64 v%u.%s, v%u.%s",
					rd, arr_names[arr], rn, arr_names[arr]);
		if (u && opcode == 0x00u && size <= 1u)
			return snprintf(buf, n, "rev32 v%u.%s, v%u.%s",
					rd, arr_names[arr], rn, arr_names[arr]);
		if (!u && opcode == 0x01u && size == 0u)
			return snprintf(buf, n, "rev16 v%u.%s, v%u.%s",
					rd, arr_names[arr], rn, arr_names[arr]);
		if (u == 1u && size == 0u && opcode == 0x05u)
			return snprintf(buf, n, "mvn v%u.%s, v%u.%s",
					rd, q ? "16b" : "8b", rn, q ? "16b" : "8b");
		if (opcode == 0x0Bu && !(size == 3u && !q))
			return snprintf(buf, n, "%s v%u.%s, v%u.%s",
					u ? "neg" : "abs",
					rd, arr_names[arr], rn, arr_names[arr]);
		if ((size & 2u) != 0u && (opcode == 0x0Fu || (u && opcode == 0x1Fu))) {
			unsigned fsz = size & 1u;
			unsigned farr;
			const char *mn;
			if (fsz && !q)
				return -1;
			farr = fsz ? A64_ARR_2D : (q ? A64_ARR_4S : A64_ARR_2S);
			mn = (opcode == 0x1Fu) ? "fsqrt" : (u ? "fneg" : "fabs");
			return snprintf(buf, n, "%s v%u.%s, v%u.%s", mn,
					rd, arr_names[farr], rn, arr_names[farr]);
		}
		return -1;
	}

	/* Three-same (integer, bitwise, float, comparisons, pairwise) */
	if ((insn & 0x9F200400u) == 0x0E200400u) {
		unsigned opcode = (insn >> 11) & 0x1Fu;
		size_t i;
		for (i = 0; i < sizeof(neon_3same_tbl) / sizeof(neon_3same_tbl[0]); i++) {
			const struct neon_3same_desc *d = &neon_3same_tbl[i];
			if (d->u != u || d->opcode != opcode)
				continue;
			if (d->kind == 1u) {
				const char *a = q ? "16b" : "8b";
				if (size != d->sz_match)
					continue;
				if (!u && size == 2u && rn == rm) /* orr of one register */
					return snprintf(buf, n, "mov v%u.%s, v%u.%s", rd, a, rn, a);
				return snprintf(buf, n, "%s v%u.%s, v%u.%s, v%u.%s",
						d->name, rd, a, rn, a, rm, a);
			}
			if (d->kind == 2u) {
				unsigned fsz = size & 1u;
				unsigned farr;
				if ((size >> 1) != d->sz_match)
					continue;
				if (fsz && !q)
					return -1;
				farr = fsz ? A64_ARR_2D : (q ? A64_ARR_4S : A64_ARR_2S);
				return snprintf(buf, n, "%s v%u.%s, v%u.%s, v%u.%s",
						d->name, rd, arr_names[farr],
						rn, arr_names[farr], rm, arr_names[farr]);
			}
			if (size == 3u && !q)
				return -1;
			{
				unsigned arr = (size << 1) | q;
				return snprintf(buf, n, "%s v%u.%s, v%u.%s, v%u.%s",
						d->name, rd, arr_names[arr],
						rn, arr_names[arr], rm, arr_names[arr]);
			}
		}
		return -1;
	}

	/* Copy (DUP, INS, UMOV, SMOV) */
	if ((insn & 0x9FE08400u) == 0x0E000400u) {
		unsigned imm5 = (insn >> 16) & 0x1Fu;
		unsigned imm4 = (insn >> 11) & 15u;
		unsigned es, lane;
		if (imm5 == 0u)
			return -1;
		es = 0u;
		while (((imm5 >> es) & 1u) == 0u)
			es++;
		if (es > 3u)
			return -1;
		lane = imm5 >> (es + 1u);

		if (u == 0u && imm4 == 0x0u) { /* DUP (element) */
			unsigned arr = (es << 1) | q;
			if (es == 3u && !q)
				return -1;
			return snprintf(buf, n, "dup v%u.%s, v%u.%s[%u]",
					rd, arr_names[arr], rn, es_names[es], lane);
		}
		if (u == 0u && imm4 == 0x1u && lane == 0u) { /* DUP (general) */
			unsigned arr = (es << 1) | q;
			if (es == 3u && !q)
				return -1;
			return snprintf(buf, n, "dup v%u.%s, %s",
					rd, arr_names[arr],
					reg_name(es == 3u ? 1 : 0, rn, 0, rnb));
		}
		if (u == 0u && q == 1u && imm4 == 0x3u) { /* INS (general) */
			return snprintf(buf, n, "mov v%u.%s[%u], %s",
					rd, es_names[es], lane,
					reg_name(es == 3u ? 1 : 0, rn, 0, rnb));
		}
		if (u == 1u && q == 1u) { /* INS (element) */
			unsigned src_lane = imm4 >> es;
			return snprintf(buf, n, "mov v%u.%s[%u], v%u.%s[%u]",
					rd, es_names[es], lane, rn, es_names[es], src_lane);
		}
		if (u == 0u && imm4 == 0x7u) { /* UMOV */
			if ((es == 3u) != (q == 1u))
				return -1;
			return snprintf(buf, n, "%s %s, v%u.%s[%u]", es >= 2u ? "mov" : "umov",
					reg_name((int)q, rd, 0, rdb),
					rn, es_names[es], lane);
		}
		if (u == 0u && imm4 == 0x5u) { /* SMOV */
			if (es > (q ? 2u : 1u))
				return -1;
			return snprintf(buf, n, "smov %s, v%u.%s[%u]",
					reg_name((int)q, rd, 0, rdb),
					rn, es_names[es], lane);
		}
		return -1;
	}

	/* Permute (UZP1, ZIP1, UZP2, ZIP2) */
	if ((insn & 0xBF208C00u) == 0x0E000800u) {
		unsigned opcode = (insn >> 12) & 7u;
		unsigned arr = (size << 1) | q;
		const char *mn = NULL;
		if (size == 3u && !q)
			return -1;
		switch (opcode) {
		case 1u: mn = "uzp1"; break;
		case 3u: mn = "zip1"; break;
		case 5u: mn = "uzp2"; break;
		case 7u: mn = "zip2"; break;
		default: return -1;
		}
		return snprintf(buf, n, "%s v%u.%s, v%u.%s, v%u.%s", mn,
				rd, arr_names[arr], rn, arr_names[arr], rm, arr_names[arr]);
	}

	/* TBL */
	if ((insn & 0xBFE09C00u) == 0x0E000000u) {
		unsigned len = ((insn >> 13) & 3u) + 1u;
		const char *a = q ? "16b" : "8b";
		char list[64];
		int pos = 0;
		unsigned i;
		for (i = 0; i < len; i++) {
			pos += snprintf(list + pos, sizeof(list) - (size_t)pos,
					"%sv%u.16b", i ? ", " : "", (rn + i) & 31u);
		}
		return snprintf(buf, n, "tbl v%u.%s, { %s }, v%u.%s",
				rd, a, list, rm, a);
	}

	/* EXT */
	if ((insn & 0xBFE08400u) == 0x2E000000u) {
		unsigned idx = (insn >> 11) & 15u;
		const char *a = q ? "16b" : "8b";
		if (!q && idx >= 8u)
			return -1;
		return snprintf(buf, n, "ext v%u.%s, v%u.%s, v%u.%s, #%u",
				rd, a, rn, a, rm, a, idx);
	}

	/* Shift by immediate / Modified immediate (MOVI) */
	if ((insn & 0x9F800400u) == 0x0F000400u) {
		unsigned immh = (insn >> 19) & 15u;
		if (immh == 0u) { /* Modified immediate: MOVI */
			unsigned cmode = (insn >> 12) & 15u;
			unsigned abc = (insn >> 16) & 7u;
			unsigned defgh = (insn >> 5) & 31u;
			unsigned imm8 = (abc << 5) | defgh;
			if (!u && cmode == 0xEu)
				return snprintf(buf, n, "movi v%u.%s, #%u",
						rd, q ? "16b" : "8b", imm8);
			if (!u && (cmode == 0x8u || cmode == 0xAu)) {
				unsigned sh = (cmode == 0xAu) ? 8u : 0u;
				if (sh)
					return snprintf(buf, n, "movi v%u.%s, #%u, lsl #%u",
							rd, q ? "8h" : "4h", imm8, sh);
				return snprintf(buf, n, "movi v%u.%s, #%u",
						rd, q ? "8h" : "4h", imm8);
			}
			if (!u && cmode <= 6u && (cmode & 1u) == 0u) {
				unsigned sh = (cmode / 2u) * 8u;
				if (sh)
					return snprintf(buf, n, "movi v%u.%s, #%u, lsl #%u",
							rd, q ? "4s" : "2s", imm8, sh);
				return snprintf(buf, n, "movi v%u.%s, #%u",
						rd, q ? "4s" : "2s", imm8);
			}
			if (u && q && cmode == 0xEu) {
				uint64_t val = 0;
				unsigned i;
				for (i = 0; i < 8u; i++) {
					if ((imm8 >> i) & 1u)
						val |= 0xFFULL << (i * 8u);
				}
				/* as llvm-objdump prints it: printf's %#016x, so
				 * zero has no 0x and a small value fewer digits */
				return snprintf(buf, n, "movi v%u.2d, #%#016" PRIx64,
						rd, val);
			}
			return -1;
		} else { /* Shift by immediate */
			unsigned imm7 = (insn >> 16) & 0x7Fu;
			unsigned opcode = (insn >> 11) & 0x1Fu;
			unsigned es, esize, arr;
			if (immh >= 8u)      es = 3u;
			else if (immh >= 4u) es = 2u;
			else if (immh >= 2u) es = 1u;
			else                 es = 0u;
			if (es == 3u && !q)
				return -1;
			esize = 8u << es;
			arr = (es << 1) | q;
			if (!u && opcode == 0x0Au)
				return snprintf(buf, n, "shl v%u.%s, v%u.%s, #%u",
						rd, arr_names[arr], rn, arr_names[arr],
						imm7 - esize);
			if (opcode == 0x00u)
				return snprintf(buf, n, "%s v%u.%s, v%u.%s, #%u",
						u ? "ushr" : "sshr",
						rd, arr_names[arr], rn, arr_names[arr],
						(2u * esize) - imm7);
			return -1;
		}
	}

	return -1;
}

int a64_disasm(uint32_t insn, uint64_t pc, char *buf, size_t n)
{
	unsigned op0 = (insn >> 25) & 15u;
	int r = -1;

	/* the padding between functions (a64_out.c) */
	if ((insn & 0xFFFF0000u) == 0u)
		return snprintf(buf, n, "udf #%" PRIu32, insn);
	if ((op0 & 0xEu) == 0x8u)
		r = disasm_dp_imm(insn, pc, buf, n);
	else if ((op0 & 0xEu) == 0xAu)
		r = disasm_branch_sys(insn, pc, buf, n);
	else if ((op0 & 0x5u) == 0x4u) {
		r = disasm_ldst(insn, buf, n);
		if (r < 0)
			r = disasm_neon(insn, buf, n);
	}
	else if ((op0 & 0x7u) == 0x5u)
		r = disasm_dp_reg(insn, buf, n);
	else if ((op0 & 0x7u) == 0x7u) {
		r = disasm_fp(insn, buf, n);
		if (r < 0)
			r = disasm_neon(insn, buf, n);
	}

	if (r < 0)
		return snprintf(buf, n, ".inst 0x%08" PRIx32, insn);
	return r;
}
