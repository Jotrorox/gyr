/* The RP2350's accelerators in the Cortex-M simulator (docs/sim_rp2.md
 * §14): its SHA-256 block (kind "sha256") and its true random number
 * generator (kind "trng"). The DMA sniffer is the DMA's (sim_dma.c).
 *
 * Both are behavioural: the registers a program sees and when they
 * change, not the logic behind them. The SHA-256 block takes message
 * bytes through WDATA, runs FIPS 180-4's compression function over each
 * 64 of them (sha256.c's, the host's own) and is not ready for
 * SHA_CYCLES of clk_sys meanwhile. The TRNG has no entropy: its words are
 * a documented sequence from a seed the script may set (`trng SEED`), so
 * a run is the same every time.
 *
 * What is not modelled is an error, never a guess: the TRNG's built-in
 * self test and autocorrelation registers; its debug control is kept and
 * read back, with no check behind it to bypass. */

#include "sim_dma.h"

#include "sha256.h"
#include "sim_cm_impl.h"
#include "sim_common.h"

#include <inttypes.h>
#include <stdio.h>
#include <string.h>

/* Time-base cycles of n cycles of clk_sys, rounded up. */
static uint64_t sys_cycles(const struct cms_periph *p, uint64_t n)
{
	uint64_t clock = cms_clock(p->s), hz = cms_core_clock(p->s);
	if (hz == clock || !hz)
		return n;
	uint64_t t = simc_muldiv(n, clock, hz);
	return simc_muldiv(t, hz, clock) < n ? t + 1 : t;
}

static int in_reset(struct cms_periph *p, uint32_t off, int write)
{
	return rp2_held(p, off, write);
}

/* ---- SHA-256 ------------------------------------------------------------------------------ */

enum { SHA_CSR = 0x00, SHA_WDATA = 0x04, SHA_SUM0 = 0x08, SHA_END = 0x28 };
enum { CSR_START = 1, CSR_WDATA_RDY = 2, CSR_SUM_VLD = 4, CSR_ERR = 16, CSR_DMASIZE = 0x300,
       CSR_BSWAP = 0x1000 };
/* clk_sys cycles the core takes over one block: "after writing 16 words,
 * this flag [WDATA_RDY] will go low for 57 cycles whilst the core
 * completes its digest" (pico-sdk hardware/regs/sha256.h, CSR_WDATA_RDY;
 * datasheet §12.13). */
enum { SHA_CYCLES = 57 };

static const uint32_t sha_h0[8] = {
	0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19,
};

struct sha {
	uint32_t cfg;             /* CSR's DMASIZE and BSWAP */
	uint32_t h[8];
	uint8_t block[64];
	uint32_t fill;            /* bytes of the block so far */
	uint8_t busy, err, valid, dreq_lv, used;
	uint64_t ready_at;
	uint64_t blocks;
	int dreq;
	cms_dreq_fn dreq_fn;
	void *dreq_ctx;
};

static void sha_line(struct cms_periph *p)
{
	struct sha *a = p->st;
	uint8_t lv = !a->busy;
	if (lv == a->dreq_lv)
		return;
	a->dreq_lv = lv;
	if (a->dreq_fn && a->dreq >= 0)
		a->dreq_fn(a->dreq_ctx, a->dreq, lv);
}

uint32_t cms_sha_dreq(struct cms_periph *sha)
{
	return ((struct sha *)sha->st)->dreq_lv;
}

void cms_sha_on_dreq(struct cms_periph *sha, cms_dreq_fn fn, void *ctx)
{
	struct sha *a = sha->st;
	a->dreq_fn = fn;
	a->dreq_ctx = ctx;
}

static int sha_init(struct cms_periph *p)
{
	struct sha *a = p->st;
	uint32_t dq = cms_param(p, "dreq", 0xFFFFFFFFu);
	a->dreq = dq < 64 ? (int)dq : -1;
	return 0;
}

static void sha_reset(struct cms_periph *p)
{
	struct sha *a = p->st;
	int dreq = a->dreq;
	cms_dreq_fn fn = a->dreq_fn;
	void *ctx = a->dreq_ctx;
	uint64_t blocks = a->blocks;
	uint8_t used = a->used;
	memset(a, 0, sizeof *a);
	a->dreq = dreq, a->dreq_fn = fn, a->dreq_ctx = ctx, a->blocks = blocks, a->used = used;
	a->cfg = 2u << 8 | CSR_BSWAP;
	memcpy(a->h, sha_h0, sizeof a->h);
	a->valid = 1;
	a->dreq_lv = 1;
	cms_exact(p, 0);
}

/* The block's 64 cycles are over: the sum is the message's so far. */
static void sha_sync(struct cms_periph *p, uint64_t t)
{
	struct sha *a = p->st;
	if (!a->busy || t < a->ready_at)
		return;
	sha256_compress(a->h, a->block);
	a->busy = 0;
	a->valid = 1;
	a->fill = 0;
	a->blocks++;
	cms_exact(p, 0);
	sha_line(p);
}

static int sha_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct sha *a = p->st;
	uint32_t o = off & 0xFFC, w;
	if (in_reset(p, o, 0))
		return 0;
	sha_sync(p, cms_now(p->s));
	if (o == SHA_CSR) {
		w = a->cfg | (a->busy ? 0 : CSR_WDATA_RDY) | (a->valid ? CSR_SUM_VLD : 0) |
		    (a->err ? CSR_ERR : 0);
	} else if (o == SHA_WDATA) {
		w = 0;   /* write only */
	} else if (o >= SHA_SUM0 && o < SHA_END) {
		w = a->h[(o - SHA_SUM0) / 4];
	} else {
		cms_fail(p->s, "a load from %s at 0x%08" PRIx32 ": the SHA-256 block has no register "
			 "there", p->cfg->name, p->cfg->base + off);
		w = 0;
	}
	*v = size == 4 ? w : (w >> (8 * (off & 3))) & (size == 1 ? 0xFFu : 0xFFFFu);
	return 0;
}

static int sha_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct sha *a = p->st;
	int win = (int)(off >> 12) & 3;
	uint32_t o = off & 0xFFC;
	if (in_reset(p, o, 1))
		return 0;
	sha_sync(p, cms_now(p->s));
	a->used = 1;
	if (o == SHA_WDATA) {
		if (a->busy) {
			a->err = 1;   /* ERR_WDATA_NOT_RDY: the data is lost */
			return 0;
		}
		/* the bus interface assembles bytes and halfwords into a word,
		 * the first in its low byte; BSWAP then puts that byte first in
		 * the message, and without it the word's high byte is */
		for (unsigned k = 0; k < size; k++) {
			uint32_t at = a->fill + k;
			if (!(a->cfg & CSR_BSWAP))
				at = (at & ~3u) | (3 - (at & 3));
			a->block[at & 63] = (uint8_t)(v >> (8 * k));
		}
		a->fill += size;
		a->valid = 0;
		if (a->fill >= 64) {
			a->busy = 1;
			a->ready_at = cms_now(p->s) + sys_cycles(p, SHA_CYCLES);
			cms_exact(p, 1);
			sha_line(p);
		}
		return 0;
	}
	if (size == 1)
		v = (v & 0xFF) * 0x01010101u;
	else if (size == 2)
		v = (v & 0xFFFF) * 0x00010001u;
	if (o != SHA_CSR) {
		cms_fail(p->s, "a store to %s at 0x%08" PRIx32 ": the SHA-256 block has no register a "
			 "program writes there", p->cfg->name, p->cfg->base + off);
		return 0;
	}
	uint32_t old = a->cfg;
	if (win == 1)
		v = old ^ v;
	else if (win == 2)
		v = old | v;
	else if (win == 3)
		v = old & ~v, v &= ~(uint32_t)(CSR_START | CSR_ERR);
	a->cfg = v & (CSR_DMASIZE | CSR_BSWAP);
	if (v & CSR_ERR)
		a->err = 0;   /* write 1 to clear */
	if (v & CSR_START) {
		memcpy(a->h, sha_h0, sizeof a->h);
		a->fill = 0;
		a->busy = 0;
		a->valid = 1;
		cms_exact(p, 0);
		sha_line(p);
	}
	return 0;
}

static uint64_t sha_next(struct cms_periph *p)
{
	struct sha *a = p->st;
	return a->busy ? a->ready_at : UINT64_MAX;
}

static void sha_advance(struct cms_periph *p, uint64_t t)
{
	sha_sync(p, t);
}

static void sha_report(struct cms_periph *p, FILE *out)
{
	struct sha *a = p->st;
	if (a->used)
		fprintf(out, "%-9s %" PRIu64 " block%s%s\n", p->cfg->name, a->blocks,
			a->blocks == 1 ? "" : "s", a->err ? ", ERR_WDATA_NOT_RDY" : "");
}

static const char *sha_reg(struct cms_periph *p, uint32_t off)
{
	static const char *const names[10] = {"CSR", "WDATA", "SUM0", "SUM1", "SUM2", "SUM3", "SUM4",
					      "SUM5", "SUM6", "SUM7"};
	(void)p;
	off &= 0xFFC;
	return off < SHA_END ? names[off / 4] : NULL;
}

/* ---- the TRNG ----------------------------------------------------------------------------- */

enum { RNG_IMR = 0x100, RNG_ISR = 0x104, RNG_ICR = 0x108, TRNG_CONFIG = 0x10C, TRNG_VALID = 0x110,
       EHR_DATA0 = 0x114, EHR_DATA5 = 0x128, RND_SOURCE_ENABLE = 0x12C, SAMPLE_CNT1 = 0x130,
       DEBUG_CONTROL = 0x138, TRNG_SW_RESET = 0x140, TRNG_BUSY = 0x1B8, RNG_VERSION = 0x1C0 };
/* TRNG_DEBUG_CONTROL's bits: the bypasses of the von Neumann decorrelator,
 * the CRNGT and the autocorrelation test (pico-sdk hardware/regs/trng.h,
 * TRNG_TRNG_DEBUG_CONTROL_BITS). The model has none of them to bypass:
 * the register is kept and read back. */
#define DEBUG_BITS 0x0000000Eu
/* The seed of a run whose script gives none. */
#define TRNG_SEED 0x4D6F7465u   /* the model's fixed default seed */
/* The seed of the sample the boot ROM leaves in EHR_DATA (`boot`), a
 * sequence of its own so that the run's from TRNG_SEED is not used up. */
#define TRNG_BOOT_SEED 0x626F6F74u   /* "boot" */

struct trng {
	uint64_t state;           /* the sequence's (splitmix64) */
	uint32_t ehr[6];
	uint32_t imr, isr, config, sample, debug;
	uint8_t on, collecting, used, irq_lv;
	uint64_t valid_at;
	uint64_t words;
	int irq;
};

/* The next word of the sequence (docs/sim_rp2.md §14.2): the high half
 * of splitmix64's next output. */
uint32_t cms_splitmix_word(uint64_t *state)
{
	uint64_t z = (*state += 0x9E3779B97F4A7C15ull);
	z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
	z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
	z ^= z >> 31;
	return (uint32_t)(z >> 32);
}

static uint32_t trng_word(struct trng *r)
{
	return cms_splitmix_word(&r->state);
}

void cms_trng_seed(struct cms_periph *trng, uint64_t seed)
{
	((struct trng *)trng->st)->state = seed;
}

static void trng_line(struct cms_periph *p)
{
	struct trng *r = p->st;
	uint8_t lv = (r->isr & ~r->imr & 0xF) != 0;
	if (lv != r->irq_lv && r->irq >= 0)
		cms_irq_level(p->s, r->irq, lv);
	r->irq_lv = lv;
}

/* 192 bits, each after SAMPLE_CNT1 cycles of the source, which the model
 * counts on clk_sys. */
static void trng_collect(struct cms_periph *p)
{
	struct trng *r = p->st;
	if (!r->on || r->collecting || (r->isr & 1))
		return;
	r->collecting = 1;
	r->valid_at = cms_now(p->s) + sys_cycles(p, 192ull * (r->sample ? r->sample : 1));
	cms_exact(p, 1);
}

static void trng_sync(struct cms_periph *p, uint64_t t)
{
	struct trng *r = p->st;
	if (!r->collecting || t < r->valid_at)
		return;
	r->collecting = 0;
	for (int k = 0; k < 6; k++)
		r->ehr[k] = trng_word(r);
	r->isr |= 1;   /* EHR_VALID */
	cms_exact(p, 0);
	trng_line(p);
}

static int trng_init(struct cms_periph *p)
{
	struct trng *r = p->st;
	uint32_t irq = cms_param(p, "irq", 0xFFFFFFFFu);
	if (irq != 0xFFFFFFFFu && irq >= CM_MAX_IRQS) {
		error_plain("trng %s: irq is below %d", p->cfg->name, CM_MAX_IRQS);
		return -1;
	}
	r->irq = irq == 0xFFFFFFFFu ? -1 : (int)irq;
	r->state = TRNG_SEED;
	return 0;
}

static void trng_clear(struct cms_periph *p)
{
	struct trng *r = p->st;
	uint64_t state = r->state, words = r->words;
	int irq = r->irq;
	uint8_t used = r->used;
	if (r->irq_lv && irq >= 0)
		cms_irq_level(p->s, irq, 0);
	memset(r, 0, sizeof *r);
	r->state = state, r->words = words, r->irq = irq, r->used = used;
	r->imr = 0xF;
	r->sample = 0xFFFF;
	cms_exact(p, 0);
}

/* A reset of the part, or of the block by RESETS. With `boot` the TRNG is
 * as the RP2350's boot ROM leaves it for the image when RESETS does not
 * hold it (docs/sim_rp2.md §14.2; pico-bootrom-rp2350
 * src/main/arm/varm_boot_path.c, the per-boot random, as datasheet
 * §12.12.4.1 shows it): released from reset, SAMPLE_CNT1 0, every check
 * bypassed (DEBUG_CONTROL written 0xff), its last sample whole in EHR_DATA
 * and RNG_ISR's EHR_VALID set (the ROM asserts RNG_ISR == EHR_VALID after
 * the loop), TRNG_CONFIG 0 and the source stopped (RND_SOURCE_ENABLE 0):
 * no sample follows the one there until a program starts the source. */
static void trng_reset(struct cms_periph *p)
{
	struct trng *r = p->st;
	trng_clear(p);
	if (!cms_param(p, "boot", 0) || rp2_in_reset(p))
		return;
	uint64_t st = TRNG_BOOT_SEED;
	for (int k = 0; k < 6; k++)
		r->ehr[k] = cms_splitmix_word(&st);
	r->sample = 0;
	r->debug = DEBUG_BITS;
	r->isr = 1;
	trng_line(p);
}

static int trng_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct trng *r = p->st;
	uint32_t o = off & 0xFFC, w = 0;
	if (in_reset(p, o, 0))
		return 0;
	trng_sync(p, cms_now(p->s));
	r->used = 1;
	if (o == RNG_IMR) {
		w = r->imr;
	} else if (o == RNG_ISR) {
		w = r->isr;
	} else if (o == TRNG_CONFIG) {
		w = r->config;
	} else if (o == TRNG_VALID) {
		w = r->isr & 1;
	} else if (o >= EHR_DATA0 && o <= EHR_DATA5) {
		/* without a valid sample the registers read 0, and the last one
		 * read ends the sample: the next collection starts */
		w = (r->isr & 1) ? r->ehr[(o - EHR_DATA0) / 4] : 0;
		if (r->isr & 1)
			r->words++;
		if (o == EHR_DATA5 && (r->isr & 1)) {
			r->isr &= ~1u;
			trng_line(p);
			trng_collect(p);
		}
	} else if (o == RND_SOURCE_ENABLE) {
		w = r->on;
	} else if (o == SAMPLE_CNT1) {
		w = r->sample;
	} else if (o == DEBUG_CONTROL) {
		w = r->debug;
	} else if (o == TRNG_BUSY) {
		w = r->collecting;
	} else if (o == RNG_VERSION) {
		w = 0;
	} else {
		cms_fail(p->s, "a load from %s at 0x%08" PRIx32 ": a register of the TRNG the simulator "
			 "does not model", p->cfg->name, p->cfg->base + off);
	}
	*v = size == 4 ? w : (w >> (8 * (off & 3))) & (size == 1 ? 0xFFu : 0xFFFFu);
	return 0;
}

static int trng_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct trng *r = p->st;
	uint32_t o = off & 0xFFC;
	if (in_reset(p, o, 1))
		return 0;
	if (off >> 12 & 3) {
		cms_fail(p->s, "a store to %s at 0x%08" PRIx32 ": the TRNG has no set, clear or xor "
			 "alias in the model", p->cfg->name, p->cfg->base + off);
		return 0;
	}
	if (size == 1)
		v = (v & 0xFF) * 0x01010101u;
	else if (size == 2)
		v = (v & 0xFFFF) * 0x00010001u;
	trng_sync(p, cms_now(p->s));
	r->used = 1;
	if (o == RNG_IMR) {
		r->imr = v & 0xF;
	} else if (o == RNG_ICR) {
		r->isr &= ~(v & 0xF);
		trng_line(p);
		trng_collect(p);
		return 0;
	} else if (o == TRNG_CONFIG) {
		r->config = v & 3;
	} else if (o == RND_SOURCE_ENABLE) {
		r->on = v & 1;
		if (!r->on) {
			r->collecting = 0;
			cms_exact(p, 0);
		}
		trng_collect(p);
	} else if (o == SAMPLE_CNT1) {
		r->sample = v;
	} else if (o == DEBUG_CONTROL) {
		r->debug = v & DEBUG_BITS;
	} else if (o == TRNG_SW_RESET) {
		if (v & 1) {
			uint64_t state = r->state;
			trng_clear(p);
			r->state = state;
		}
		return 0;
	} else {
		cms_fail(p->s, "a store to %s at 0x%08" PRIx32 ": a register of the TRNG the simulator "
			 "does not model", p->cfg->name, p->cfg->base + off);
		return 0;
	}
	trng_line(p);
	return 0;
}

static uint64_t trng_next(struct cms_periph *p)
{
	struct trng *r = p->st;
	return r->collecting ? r->valid_at : UINT64_MAX;
}

static void trng_advance(struct cms_periph *p, uint64_t t)
{
	trng_sync(p, t);
}

static void trng_report(struct cms_periph *p, FILE *out)
{
	struct trng *r = p->st;
	if (r->used)
		fprintf(out, "%-9s %" PRIu64 " word%s read\n", p->cfg->name, r->words,
			r->words == 1 ? "" : "s");
}

static const char *trng_reg(struct cms_periph *p, uint32_t off)
{
	static const struct { uint16_t off; const char *name; } names[] = {
		{RNG_IMR, "RNG_IMR"}, {RNG_ISR, "RNG_ISR"}, {RNG_ICR, "RNG_ICR"},
		{TRNG_CONFIG, "TRNG_CONFIG"}, {TRNG_VALID, "TRNG_VALID"}, {0x114, "EHR_DATA0"},
		{0x118, "EHR_DATA1"}, {0x11C, "EHR_DATA2"}, {0x120, "EHR_DATA3"}, {0x124, "EHR_DATA4"},
		{0x128, "EHR_DATA5"}, {RND_SOURCE_ENABLE, "RND_SOURCE_ENABLE"},
		{SAMPLE_CNT1, "SAMPLE_CNT1"}, {DEBUG_CONTROL, "TRNG_DEBUG_CONTROL"},
		{TRNG_SW_RESET, "TRNG_SW_RESET"}, {TRNG_BUSY, "TRNG_BUSY"},
		{RNG_VERSION, "RNG_VERSION"},
	};
	(void)p;
	off &= 0xFFC;
	for (size_t k = 0; k < sizeof names / sizeof *names; k++)
		if (names[k].off == off)
			return names[k].name;
	return NULL;
}

const struct cms_periph_ops cms_sha256_ops = {
	.kind = "sha256", .state = sizeof(struct sha), .init = sha_init, .reset = sha_reset,
	.read = sha_read, .write = sha_write, .next = sha_next, .advance = sha_advance,
	.report = sha_report, .reg_name = sha_reg,
};
const struct cms_periph_ops cms_trng_ops = {
	.kind = "trng", .state = sizeof(struct trng), .init = trng_init, .reset = trng_reset,
	.read = trng_read, .write = trng_write, .next = trng_next, .advance = trng_advance,
	.report = trng_report, .reg_name = trng_reg,
};
