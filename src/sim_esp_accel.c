/* sim_esp_accel.c: the ESP32-C3's SHA and AES accelerators on the machine
 * of the Cortex-M and RV32 simulator (docs/sim_esp.md §13): kinds
 * "espsha" and "espaes". The random number register is the espregs file's
 * (sim_esp.c, its `rng` parameter).
 *
 * Both are behavioural and serve the accelerators' typical (CPU-fed) mode
 * only: the program writes a block into the registers, starts the
 * operation, polls the busy register and reads the result. The SHA block
 * runs FIPS 180-4's compression function (sha256.c's) over the 64 bytes
 * of M_MEM, the AES block FIPS 197's cipher or its inverse over the 16
 * bytes of TEXT_IN; each is busy for a fixed number of cycles meanwhile.
 * What is not modelled is an error, never a guess: the DMA modes, SHA-1,
 * AES-192 and AES-256, a byte order other than the reset's, and touching a
 * block while it is busy, held in reset or not clocked. */

#include "sha256.h"
#include "sim_cm_impl.h"

#include <inttypes.h>
#include <string.h>

/* A block's clock and reset bits in SYSTEM (parameters `clk`, a bit of
 * PERIP_CLK_EN1 that must be set, and `rst`, bits of PERIP_RST_EN1 that
 * must be clear); 1 after reporting when the block may not be touched. */
static int esp_gated(struct cms_periph *p, const char *what)
{
	uint32_t clk = cms_param(p, "clk", 0), rst = cms_param(p, "rst", 0);
	uint32_t en = cms_esp_system(p->s, ESP_SYS_PERIP_CLK_EN1, 0xFFFFFFFFu);
	uint32_t held = cms_esp_system(p->s, ESP_SYS_PERIP_RST_EN1, 0);
	if ((en & clk) == clk && !(held & rst))
		return 0;
	cms_fail(p->s, "%s: an access while the %s is %s (SYSTEM's PERIP_CLK_EN1 0x%08" PRIx32
		 ", PERIP_RST_EN1 0x%08" PRIx32 "; the block needs 0x%" PRIx32 " set and 0x%" PRIx32
		 " clear)", p->cfg->name, what, (en & clk) != clk ? "not clocked" : "held in reset", en,
		 held, clk, rst);
	return 1;
}

static int esp_word(uint32_t off, unsigned size)
{
	if (size == 4 && !(off & 3))
		return 1;
	return 0;
}

/* ---- SHA (espsha) --------------------------------------------------------------------- */

enum { SHA_MODE = 0x00, SHA_T_STRING = 0x04, SHA_T_LENGTH = 0x08, SHA_DMA_BLOCK_NUM = 0x0C,
       SHA_START = 0x10, SHA_CONTINUE = 0x14, SHA_BUSY = 0x18, SHA_DMA_START = 0x1C,
       SHA_DMA_CONTINUE = 0x20, SHA_CLEAR_IRQ = 0x24, SHA_IRQ_ENA = 0x28, SHA_DATE = 0x2C,
       SHA_H_MEM = 0x40, SHA_M_MEM = 0x80, SHA_M_END = 0xC0 };
#define ESP_SHA_DATE 0x20200616u   /* the SVD's reset value */
/* Cycles of the time base one block takes: the model's figure, until a
 * board measures it (the TRM gives none). */
enum { ESP_SHA_CYCLES = 80 };

static const uint32_t esp_sha256_h0[8] = {
	0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};
/* SHA-224's initial value (FIPS 180-4 §5.3.2). */
static const uint32_t esp_sha224_h0[8] = {
	0xc1059ed8, 0x367cd507, 0x3070dd17, 0xf70e5939, 0xffc00b31, 0x68581511, 0x64f98fa7, 0xbefa4fa4,
};

struct espsha {
	uint32_t mode, t_string, t_length, dma_blocks, irq_ena;
	uint32_t h[8];            /* the state, as the algorithm has it */
	uint32_t m[16];           /* M_MEM, as written */
	uint8_t busy, used;
	uint64_t ready_at;
	uint64_t blocks;
};

static uint32_t bswap32(uint32_t v)
{
	return v >> 24 | (v >> 8 & 0xFF00) | (v << 8 & 0xFF0000) | v << 24;
}

/* The block's cycles are over: H is the compression of M into it. M_MEM's
 * words are the message's bytes in memory order, the first in the low
 * byte (a word stored from memory as a little-endian core loads it). */
static void sha_sync(struct cms_periph *p)
{
	struct espsha *a = p->st;
	if (!a->busy || cms_now(p->s) < a->ready_at)
		return;
	uint8_t block[64];
	for (int k = 0; k < 64; k++)
		block[k] = (uint8_t)(a->m[k / 4] >> (8 * (k & 3)));
	sha256_compress(a->h, block);
	a->busy = 0;
	a->blocks++;
}

static void sha_reset(struct cms_periph *p)
{
	struct espsha *a = p->st;
	uint64_t blocks = a->blocks;
	uint8_t used = a->used;
	memset(a, 0, sizeof *a);
	a->blocks = blocks, a->used = used;
}

static int sha_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct espsha *a = p->st;
	if (!esp_word(off, size))
		return -1;
	if (esp_gated(p, "SHA accelerator"))
		return 0;
	sha_sync(p);
	a->used = 1;
	switch (off) {
	case SHA_MODE: *v = a->mode; return 0;
	case SHA_T_STRING: *v = a->t_string; return 0;
	case SHA_T_LENGTH: *v = a->t_length; return 0;
	case SHA_DMA_BLOCK_NUM: *v = a->dma_blocks; return 0;
	case SHA_BUSY: *v = a->busy; return 0;
	case SHA_IRQ_ENA: *v = a->irq_ena; return 0;
	case SHA_DATE: *v = ESP_SHA_DATE; return 0;
	default: break;
	}
	if (off >= SHA_H_MEM && off < SHA_H_MEM + 32) {
		if (a->busy) {
			cms_fail(p->s, "%s: a load from H_MEM%u while the block is busy (SHA_BUSY): its value "
				 "is not the digest yet", p->cfg->name, (unsigned)(off - SHA_H_MEM) / 4);
			return 0;
		}
		/* the state's words with their bytes in memory order: H_MEM0
		 * stored as a word is the digest's first four bytes */
		*v = bswap32(a->h[(off - SHA_H_MEM) / 4]);
		return 0;
	}
	if (off >= SHA_M_MEM && off < SHA_M_END) {
		*v = a->m[(off - SHA_M_MEM) / 4];
		return 0;
	}
	cms_fail(p->s, "a load from %s at 0x%08" PRIx32 ": the SHA accelerator has no register there "
		 "the model reads", p->cfg->name, p->cfg->base + off);
	return 0;
}

static int sha_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct espsha *a = p->st;
	if (!esp_word(off, size))
		return -1;
	if (esp_gated(p, "SHA accelerator"))
		return 0;
	sha_sync(p);
	a->used = 1;
	if (off == SHA_CLEAR_IRQ)
		return 0;   /* the interrupt is the DMA mode's */
	if (off == SHA_IRQ_ENA) {
		a->irq_ena = v & 1;
		return 0;
	}
	if (off == SHA_DMA_START || off == SHA_DMA_CONTINUE) {
		cms_fail(p->s, "%s: %s: the SHA accelerator's DMA mode is not modelled (docs/sim_esp.md "
			 "§13: the typical mode's M_MEM, START and CONTINUE are)", p->cfg->name,
			 off == SHA_DMA_START ? "DMA_START" : "DMA_CONTINUE");
		return 0;
	}
	if (a->busy) {
		cms_fail(p->s, "%s: a store to 0x%08" PRIx32 " while the block is busy (SHA_BUSY): the "
			 "program must wait for it", p->cfg->name, p->cfg->base + off);
		return 0;
	}
	switch (off) {
	case SHA_MODE: a->mode = v & 7; return 0;
	case SHA_T_STRING: a->t_string = v; return 0;
	case SHA_T_LENGTH: a->t_length = v & 0x3F; return 0;
	case SHA_DMA_BLOCK_NUM: a->dma_blocks = v & 0x3F; return 0;
	case SHA_START:
	case SHA_CONTINUE:
		if (a->mode != 1 && a->mode != 2) {
			cms_fail(p->s, "%s: %s with SHA_MODE %" PRIu32 ": the model has SHA-224 (1) and "
				 "SHA-256 (2)%s", p->cfg->name, off == SHA_START ? "START" : "CONTINUE",
				 a->mode, a->mode == 0 ? "; SHA-1 is not modelled" : "");
			return 0;
		}
		if (off == SHA_START)
			memcpy(a->h, a->mode == 1 ? esp_sha224_h0 : esp_sha256_h0, sizeof a->h);
		a->busy = 1;
		a->ready_at = cms_now(p->s) + ESP_SHA_CYCLES;
		return 0;
	default: break;
	}
	if (off >= SHA_H_MEM && off < SHA_H_MEM + 32) {
		a->h[(off - SHA_H_MEM) / 4] = bswap32(v);
		return 0;
	}
	if (off >= SHA_M_MEM && off < SHA_M_END) {
		a->m[(off - SHA_M_MEM) / 4] = v;
		return 0;
	}
	cms_fail(p->s, "a store to %s at 0x%08" PRIx32 ": the SHA accelerator has no register there "
		 "the model writes", p->cfg->name, p->cfg->base + off);
	return 0;
}

static void sha_report(struct cms_periph *p, FILE *out)
{
	struct espsha *a = p->st;
	sha_sync(p);
	if (a->used)
		fprintf(out, "%-9s %" PRIu64 " block%s\n", p->cfg->name, a->blocks, a->blocks == 1 ? "" : "s");
}

static const char *sha_reg(struct cms_periph *p, uint32_t off)
{
	static const char *const names[12] = {"MODE", "T_STRING", "T_LENGTH", "DMA_BLOCK_NUM", "START",
					      "CONTINUE", "BUSY", "DMA_START", "DMA_CONTINUE",
					      "CLEAR_IRQ", "IRQ_ENA", "DATE"};
	static const char *const h[8] = {"H_MEM0", "H_MEM1", "H_MEM2", "H_MEM3",
					 "H_MEM4", "H_MEM5", "H_MEM6", "H_MEM7"};
	static const char *const m[16] = {"M_MEM0", "M_MEM1", "M_MEM2", "M_MEM3", "M_MEM4", "M_MEM5",
					  "M_MEM6", "M_MEM7", "M_MEM8", "M_MEM9", "M_MEM10", "M_MEM11",
					  "M_MEM12", "M_MEM13", "M_MEM14", "M_MEM15"};
	(void)p;
	if (off & 3)
		return NULL;
	if (off <= SHA_DATE)
		return names[off / 4];
	if (off >= SHA_H_MEM && off < SHA_H_MEM + 32)
		return h[(off - SHA_H_MEM) / 4];
	if (off >= SHA_M_MEM && off < SHA_M_END)
		return m[(off - SHA_M_MEM) / 4];
	return NULL;
}

const struct cms_periph_ops cms_espsha_ops = {
	.kind = "espsha", .state = sizeof(struct espsha), .reset = sha_reset, .read = sha_read,
	.write = sha_write, .report = sha_report, .reg_name = sha_reg,
};

/* ---- AES (espaes) --------------------------------------------------------------------- */

enum { AES_KEY = 0x00, AES_TEXT_IN = 0x20, AES_TEXT_OUT = 0x30, AES_MODE = 0x40,
       AES_ENDIAN = 0x44, AES_TRIGGER = 0x48, AES_STATE = 0x4C, AES_IV_MEM = 0x50,
       AES_DMA_ENABLE = 0x90, AES_BLOCK_MODE = 0x94, AES_BLOCK_NUM = 0x98, AES_INC_SEL = 0x9C,
       AES_AAD_BLOCK_NUM = 0xA0, AES_REMAINDER_BIT_NUM = 0xA4, AES_CONTINUE = 0xA8,
       AES_INT_CLEAR = 0xAC, AES_INT_ENA = 0xB0, AES_DATE = 0xB4, AES_DMA_EXIT = 0xB8 };
#define ESP_AES_DATE 0x20191210u   /* the SVD's reset value */
/* Cycles of the time base one block takes: the model's figure, until a
 * board measures it. */
enum { ESP_AES_CYCLES = 24 };

struct espaes {
	uint32_t key[8], in[4], out[4];
	uint32_t mode, endian, dma, regs[21];   /* regs: 0x50..0x8C and 0x94..0xA4, kept */
	uint32_t int_ena;
	uint8_t busy, decrypt, used;
	uint64_t ready_at;
	uint64_t enc, dec;
};

/* FIPS 197's S-box and its inverse, made once from their definition
 * (§5.1.1: the multiplicative inverse in GF(2^8), then the affine
 * transformation), so that no table is copied by hand. */
static uint8_t aes_sbox[256], aes_inv[256];

static uint8_t gmul(uint8_t a, uint8_t b)
{
	uint8_t r = 0;
	while (b) {
		if (b & 1)
			r ^= a;
		a = (uint8_t)(a << 1 ^ (a & 0x80 ? 0x1B : 0));
		b >>= 1;
	}
	return r;
}

static void aes_tables(void)
{
	if (aes_sbox[0] == 0x63)
		return;
	for (int x = 0; x < 256; x++) {
		uint8_t inv = 0;
		for (int y = 1; y < 256 && x; y++)
			if (gmul((uint8_t)x, (uint8_t)y) == 1) {
				inv = (uint8_t)y;
				break;
			}
		uint8_t s = inv;
		for (int k = 1; k < 5; k++)
			s ^= (uint8_t)(inv << k | inv >> (8 - k));
		s ^= 0x63;
		aes_sbox[x] = s;
		aes_inv[s] = (uint8_t)x;
	}
}

/* The key schedule of AES-128 (§5.2): 44 words as 176 bytes. */
static void aes_expand(const uint8_t key[16], uint8_t rk[176])
{
	uint8_t rcon = 1;
	memcpy(rk, key, 16);
	for (int i = 16; i < 176; i += 4) {
		uint8_t t[4] = {rk[i - 4], rk[i - 3], rk[i - 2], rk[i - 1]};
		if (i % 16 == 0) {
			uint8_t u = t[0];
			t[0] = (uint8_t)(aes_sbox[t[1]] ^ rcon);
			t[1] = aes_sbox[t[2]];
			t[2] = aes_sbox[t[3]];
			t[3] = aes_sbox[u];
			rcon = gmul(rcon, 2);
		}
		for (int k = 0; k < 4; k++)
			rk[i + k] = rk[i + k - 16] ^ t[k];
	}
}

static void aes_round_key(uint8_t s[16], const uint8_t *rk)
{
	for (int k = 0; k < 16; k++)
		s[k] ^= rk[k];
}

/* ShiftRows (§5.1.2) or its inverse (§5.3.1): byte r of column c moves to
 * column c - r (c + r back). */
static void aes_shift(uint8_t s[16], int inverse)
{
	uint8_t t[16];
	for (int c = 0; c < 4; c++)
		for (int r = 0; r < 4; r++)
			t[4 * c + r] = s[4 * ((inverse ? c - r + 4 : c + r) % 4) + r];
	memcpy(s, t, 16);
}

/* MixColumns (§5.1.3) or InvMixColumns (§5.3.3). */
static void aes_mix(uint8_t s[16], int inverse)
{
	static const uint8_t f[4] = {2, 3, 1, 1}, g[4] = {14, 11, 13, 9};
	const uint8_t *m = inverse ? g : f;
	for (int c = 0; c < 4; c++) {
		uint8_t a[4] = {s[4 * c], s[4 * c + 1], s[4 * c + 2], s[4 * c + 3]};
		for (int r = 0; r < 4; r++)
			s[4 * c + r] = gmul(a[0], m[(4 - r) % 4]) ^ gmul(a[1], m[(5 - r) % 4]) ^
				       gmul(a[2], m[(6 - r) % 4]) ^ gmul(a[3], m[(7 - r) % 4]);
	}
}

/* The cipher (§5.1) or the inverse cipher (§5.3) of AES-128 over s. */
static void aes128(const uint8_t key[16], uint8_t s[16], int inverse)
{
	uint8_t rk[176];
	aes_tables();
	aes_expand(key, rk);
	if (!inverse) {
		aes_round_key(s, rk);
		for (int r = 1; r <= 10; r++) {
			for (int k = 0; k < 16; k++)
				s[k] = aes_sbox[s[k]];
			aes_shift(s, 0);
			if (r != 10)
				aes_mix(s, 0);
			aes_round_key(s, rk + 16 * r);
		}
		return;
	}
	aes_round_key(s, rk + 160);
	for (int r = 9; r >= 0; r--) {
		aes_shift(s, 1);
		for (int k = 0; k < 16; k++)
			s[k] = aes_inv[s[k]];
		aes_round_key(s, rk + 16 * r);
		if (r != 0)
			aes_mix(s, 1);
	}
}

/* The block's cycles are over: TEXT_OUT is the cipher of TEXT_IN. The
 * registers' words hold the bytes in memory order, the first in the low
 * byte, the key's as the block's. */
static void aes_sync(struct cms_periph *p)
{
	struct espaes *a = p->st;
	if (!a->busy || cms_now(p->s) < a->ready_at)
		return;
	uint8_t key[16], s[16];
	for (int k = 0; k < 16; k++) {
		key[k] = (uint8_t)(a->key[k / 4] >> (8 * (k & 3)));
		s[k] = (uint8_t)(a->in[k / 4] >> (8 * (k & 3)));
	}
	aes128(key, s, a->decrypt);
	for (int w = 0; w < 4; w++)
		a->out[w] = (uint32_t)s[4 * w] | (uint32_t)s[4 * w + 1] << 8 | (uint32_t)s[4 * w + 2] << 16 |
			    (uint32_t)s[4 * w + 3] << 24;
	a->busy = 0;
	if (a->decrypt)
		a->dec++;
	else
		a->enc++;
}

static void aes_reset(struct cms_periph *p)
{
	struct espaes *a = p->st;
	uint64_t enc = a->enc, dec = a->dec;
	uint8_t used = a->used;
	memset(a, 0, sizeof *a);
	a->enc = enc, a->dec = dec, a->used = used;
}

/* The kept registers of the DMA modes: IV_MEM..T0_MEM (0x50..0x8C) and
 * BLOCK_MODE..REMAINDER_BIT_NUM (0x94..0xA4); NULL for another. */
static uint32_t *aes_kept(struct espaes *a, uint32_t off)
{
	if (off >= AES_IV_MEM && off < AES_DMA_ENABLE)
		return &a->regs[(off - AES_IV_MEM) / 4];
	if (off >= AES_BLOCK_MODE && off <= AES_REMAINDER_BIT_NUM)
		return &a->regs[16 + (off - AES_BLOCK_MODE) / 4];
	return NULL;
}

static int aes_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct espaes *a = p->st;
	if (!esp_word(off, size))
		return -1;
	if (esp_gated(p, "AES accelerator"))
		return 0;
	aes_sync(p);
	a->used = 1;
	uint32_t *kept = aes_kept(a, off);
	if (kept) {
		*v = *kept;
	} else if (off < AES_TEXT_IN) {
		*v = a->key[off / 4];
	} else if (off < AES_TEXT_OUT) {
		*v = a->in[(off - AES_TEXT_IN) / 4];
	} else if (off < AES_MODE) {
		if (a->busy) {
			cms_fail(p->s, "%s: a load from TEXT_OUT_%u while the block is busy (AES_STATE): "
				 "its value is not the result yet", p->cfg->name,
				 (unsigned)(off - AES_TEXT_OUT) / 4);
			return 0;
		}
		*v = a->out[(off - AES_TEXT_OUT) / 4];
	} else if (off == AES_MODE) {
		*v = a->mode;
	} else if (off == AES_ENDIAN) {
		*v = a->endian;
	} else if (off == AES_STATE) {
		*v = a->busy;   /* 0 idle, 1 busy; 2 (done) is the DMA mode's */
	} else if (off == AES_DMA_ENABLE) {
		*v = a->dma;
	} else if (off == AES_INT_ENA) {
		*v = a->int_ena;
	} else if (off == AES_DATE) {
		*v = ESP_AES_DATE;
	} else {
		cms_fail(p->s, "a load from %s at 0x%08" PRIx32 ": the AES accelerator has no register "
			 "there the model reads", p->cfg->name, p->cfg->base + off);
	}
	return 0;
}

static int aes_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct espaes *a = p->st;
	if (!esp_word(off, size))
		return -1;
	if (esp_gated(p, "AES accelerator"))
		return 0;
	aes_sync(p);
	a->used = 1;
	if (off == AES_INT_CLEAR)
		return 0;   /* the interrupt is the DMA mode's */
	if (off == AES_INT_ENA) {
		a->int_ena = v & 1;
		return 0;
	}
	if (off == AES_CONTINUE || off == AES_DMA_EXIT) {
		cms_fail(p->s, "%s: %s: the AES accelerator's DMA mode is not modelled (docs/sim_esp.md "
			 "§13: the typical mode's KEY, TEXT_IN, TRIGGER and TEXT_OUT are)", p->cfg->name,
			 off == AES_CONTINUE ? "CONTINUE" : "DMA_EXIT");
		return 0;
	}
	if (a->busy) {
		cms_fail(p->s, "%s: a store to 0x%08" PRIx32 " while the block is busy (AES_STATE): the "
			 "program must wait for it", p->cfg->name, p->cfg->base + off);
		return 0;
	}
	uint32_t *kept = aes_kept(a, off);
	if (kept) {
		*kept = v;
	} else if (off < AES_TEXT_IN) {
		a->key[off / 4] = v;
	} else if (off < AES_TEXT_OUT) {
		a->in[(off - AES_TEXT_IN) / 4] = v;
	} else if (off == AES_MODE) {
		a->mode = v & 7;
	} else if (off == AES_ENDIAN) {
		a->endian = v & 0x3F;
	} else if (off == AES_DMA_ENABLE) {
		a->dma = v & 1;
	} else if (off == AES_TRIGGER) {
		if (!(v & 1))
			return 0;
		if (a->dma) {
			cms_fail(p->s, "%s: TRIGGER with DMA_ENABLE set: the AES accelerator's DMA mode is "
				 "not modelled (docs/sim_esp.md §13)", p->cfg->name);
			return 0;
		}
		if (a->mode != 0 && a->mode != 4) {
			cms_fail(p->s, "%s: TRIGGER with AES_MODE %" PRIu32 ": the model has AES-128, "
				 "encryption (0) and decryption (4)", p->cfg->name, a->mode);
			return 0;
		}
		if (a->endian) {
			cms_fail(p->s, "%s: TRIGGER with AES_ENDIAN 0x%02" PRIx32 ": the model has the byte "
				 "order of reset (0) only", p->cfg->name, a->endian);
			return 0;
		}
		a->decrypt = a->mode == 4;
		a->busy = 1;
		a->ready_at = cms_now(p->s) + ESP_AES_CYCLES;
	} else {
		cms_fail(p->s, "a store to %s at 0x%08" PRIx32 ": the AES accelerator has no register "
			 "there the model writes", p->cfg->name, p->cfg->base + off);
	}
	return 0;
}

static void aes_report(struct cms_periph *p, FILE *out)
{
	struct espaes *a = p->st;
	aes_sync(p);
	if (a->used)
		fprintf(out, "%-9s %" PRIu64 " block%s encrypted, %" PRIu64 " decrypted\n", p->cfg->name,
			a->enc, a->enc == 1 ? "" : "s", a->dec);
}

static const char *aes_reg(struct cms_periph *p, uint32_t off)
{
	static const char *const names[] = {
		"KEY_0", "KEY_1", "KEY_2", "KEY_3", "KEY_4", "KEY_5", "KEY_6", "KEY_7",
		"TEXT_IN_0", "TEXT_IN_1", "TEXT_IN_2", "TEXT_IN_3",
		"TEXT_OUT_0", "TEXT_OUT_1", "TEXT_OUT_2", "TEXT_OUT_3",
		"MODE", "ENDIAN", "TRIGGER", "STATE",
	};
	(void)p;
	if (off & 3)
		return NULL;
	if (off / 4 < sizeof names / sizeof *names)
		return names[off / 4];
	return off == AES_DMA_ENABLE ? "DMA_ENABLE" : NULL;
}

const struct cms_periph_ops cms_espaes_ops = {
	.kind = "espaes", .state = sizeof(struct espaes), .reset = aes_reset, .read = aes_read,
	.write = aes_write, .report = aes_report, .reg_name = aes_reg,
};
