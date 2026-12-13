/* The relocations of the linker (docs/link.md §6): Thumb's, as ELF for the
 * Arm Architecture defines them (REL: the addend is in the place), and
 * RV32's, as the RISC-V ELF psABI does (RELA). A type that is not applied
 * is refused by name; a value that does not fit its field is an error
 * that names the place, the type, the symbol and the distance. */

#include "link_impl.h"

#include <stdlib.h>
#include <string.h>

struct rname {
	uint8_t type;
	const char *name;
};

static const struct rname arm_names[] = {
	{0, "R_ARM_NONE"}, {1, "R_ARM_PC24"}, {2, "R_ARM_ABS32"}, {3, "R_ARM_REL32"},
	{4, "R_ARM_LDR_PC_G0"}, {5, "R_ARM_ABS16"}, {6, "R_ARM_ABS12"}, {7, "R_ARM_THM_ABS5"},
	{8, "R_ARM_ABS8"}, {9, "R_ARM_SBREL32"}, {10, "R_ARM_THM_CALL"}, {11, "R_ARM_THM_PC8"},
	{12, "R_ARM_BREL_ADJ"}, {13, "R_ARM_TLS_DESC"}, {17, "R_ARM_TLS_DTPMOD32"},
	{18, "R_ARM_TLS_DTPOFF32"}, {19, "R_ARM_TLS_TPOFF32"}, {24, "R_ARM_GOTOFF32"},
	{25, "R_ARM_BASE_PREL"}, {26, "R_ARM_GOT_BREL"}, {27, "R_ARM_PLT32"}, {28, "R_ARM_CALL"},
	{29, "R_ARM_JUMP24"}, {30, "R_ARM_THM_JUMP24"}, {31, "R_ARM_BASE_ABS"},
	{38, "R_ARM_TARGET1"}, {40, "R_ARM_V4BX"}, {41, "R_ARM_TARGET2"}, {42, "R_ARM_PREL31"},
	{43, "R_ARM_MOVW_ABS_NC"}, {44, "R_ARM_MOVT_ABS"}, {45, "R_ARM_MOVW_PREL_NC"},
	{46, "R_ARM_MOVT_PREL"}, {47, "R_ARM_THM_MOVW_ABS_NC"}, {48, "R_ARM_THM_MOVT_ABS"},
	{49, "R_ARM_THM_MOVW_PREL_NC"}, {50, "R_ARM_THM_MOVT_PREL"}, {51, "R_ARM_THM_JUMP19"},
	{52, "R_ARM_THM_JUMP6"}, {53, "R_ARM_THM_ALU_PREL_11_0"}, {54, "R_ARM_THM_PC12"},
	{55, "R_ARM_ABS32_NOI"}, {56, "R_ARM_REL32_NOI"}, {96, "R_ARM_GOT_PREL"},
	{102, "R_ARM_THM_JUMP11"}, {103, "R_ARM_THM_JUMP8"}, {104, "R_ARM_TLS_GD32"},
	{107, "R_ARM_TLS_IE32"}, {108, "R_ARM_TLS_LE32"}, {132, "R_ARM_THM_ALU_ABS_G0_NC"},
	{133, "R_ARM_THM_ALU_ABS_G1_NC"}, {134, "R_ARM_THM_ALU_ABS_G2_NC"},
	{135, "R_ARM_THM_ALU_ABS_G3"},
};

static const struct rname riscv_names[] = {
	{0, "R_RISCV_NONE"}, {1, "R_RISCV_32"}, {2, "R_RISCV_64"}, {3, "R_RISCV_RELATIVE"},
	{4, "R_RISCV_COPY"}, {5, "R_RISCV_JUMP_SLOT"}, {6, "R_RISCV_TLS_DTPMOD32"},
	{8, "R_RISCV_TLS_DTPREL32"}, {10, "R_RISCV_TLS_TPREL32"}, {16, "R_RISCV_BRANCH"},
	{17, "R_RISCV_JAL"}, {18, "R_RISCV_CALL"}, {19, "R_RISCV_CALL_PLT"},
	{20, "R_RISCV_GOT_HI20"}, {21, "R_RISCV_TLS_GOT_HI20"}, {22, "R_RISCV_TLS_GD_HI20"},
	{23, "R_RISCV_PCREL_HI20"}, {24, "R_RISCV_PCREL_LO12_I"}, {25, "R_RISCV_PCREL_LO12_S"},
	{26, "R_RISCV_HI20"}, {27, "R_RISCV_LO12_I"}, {28, "R_RISCV_LO12_S"},
	{29, "R_RISCV_TPREL_HI20"}, {30, "R_RISCV_TPREL_LO12_I"}, {31, "R_RISCV_TPREL_LO12_S"},
	{32, "R_RISCV_TPREL_ADD"}, {33, "R_RISCV_ADD8"}, {34, "R_RISCV_ADD16"},
	{35, "R_RISCV_ADD32"}, {36, "R_RISCV_ADD64"}, {37, "R_RISCV_SUB8"}, {38, "R_RISCV_SUB16"},
	{39, "R_RISCV_SUB32"}, {40, "R_RISCV_SUB64"}, {43, "R_RISCV_ALIGN"},
	{44, "R_RISCV_RVC_BRANCH"}, {45, "R_RISCV_RVC_JUMP"}, {46, "R_RISCV_RVC_LUI"},
	{51, "R_RISCV_RELAX"}, {52, "R_RISCV_SUB6"}, {53, "R_RISCV_SET6"}, {54, "R_RISCV_SET8"},
	{55, "R_RISCV_SET16"}, {56, "R_RISCV_SET32"}, {57, "R_RISCV_32_PCREL"},
	{58, "R_RISCV_IRELATIVE"}, {59, "R_RISCV_PLT32"}, {60, "R_RISCV_SET_ULEB128"},
	{61, "R_RISCV_SUB_ULEB128"},
};

const char *link_reloc_name(int machine, unsigned type)
{
	const struct rname *t = machine == LK_EM_ARM ? arm_names : riscv_names;
	size_t n = machine == LK_EM_ARM ? sizeof arm_names / sizeof arm_names[0]
					: sizeof riscv_names / sizeof riscv_names[0];
	if (machine != LK_EM_ARM && machine != LK_EM_RISCV)
		return NULL;
	for (size_t i = 0; i < n; i++)
		if (t[i].type == type)
			return t[i].name;
	return NULL;
}

/* One relocation being applied: what its messages name. */
struct rctx {
	struct link *L;
	struct lk_obj *o;
	const struct lk_sec *sec;
	const struct lk_rel *r;
	uint8_t *p;             /* the place's bytes */
	uint32_t P;             /* its address */
	uint32_t left;          /* bytes of the section from the place on */
};

static const char *rtype(const struct rctx *c, char *buf, size_t n)
{
	const char *s = link_reloc_name(c->o->machine, c->r->type);
	if (s)
		return s;
	snprintf(buf, n, "relocation type %u", c->r->type);
	return buf;
}

static const char *rsym(const struct rctx *c)
{
	const struct lk_sym *s = &c->o->syms[c->r->sym];
	if (s->name[0])
		return s->name;
	if (s->shndx && s->shndx < c->o->nsecs)
		return c->o->secs[s->shndx].name;
	return "(no symbol)";
}

static int rfail(struct rctx *c, const char *why)
{
	char t[32];
	lk_error(c->L, "%s: %s+0x%x: %s to '%s' %s", c->o->name, c->sec->name, c->r->off,
		 rtype(c, t, sizeof t), rsym(c), why);
	return -1;
}

/* The place holds n bytes? */
static int need(struct rctx *c, uint32_t n)
{
	if (c->left >= n)
		return 0;
	return rfail(c, "is at the end of its section: the place is cut short");
}

/* v fits a signed field of bits bits (and is a multiple of mult)? */
static int fits(struct rctx *c, int64_t v, unsigned bits, unsigned mult)
{
	int64_t lim = (int64_t)1 << (bits - 1);
	if (v >= -lim && v < lim && !(v & (int64_t)(mult - 1)))
		return 0;
	char why[160];
	if (v & (int64_t)(mult - 1))
		snprintf(why, sizeof why, "is %lld bytes away, not a multiple of %u", (long long)v, mult);
	else
		snprintf(why, sizeof why, "does not reach: %lld bytes away, and the instruction reaches "
			 "%lld..%lld", (long long)v, (long long)-lim, (long long)(lim - mult));
	return rfail(c, why);
}

static int32_t sext(uint32_t v, unsigned bits)
{
	uint32_t m = 1u << (bits - 1);
	v &= (m << 1) - 1;
	return (int32_t)((v ^ m) - m);
}

/* ---- Thumb (docs/link.md §6.1) ---------------------------------------------- */

static int apply_thumb(struct rctx *c, uint32_t S, int T, int weak)
{
	uint8_t *p = c->p;
	uint32_t P = c->P;
	switch (c->r->type) {
	case R_ARM_NONE:
	case R_ARM_V4BX:
		return 0;
	case R_ARM_ABS32:
	case R_ARM_TARGET1:     /* as ABS32: what a bare-metal link takes it for */
		if (need(c, 4))
			return -1;
		lk_wr32(p, (S + lk_rd32(p)) | (uint32_t)T);
		return 0;
	case R_ARM_REL32:
		if (need(c, 4))
			return -1;
		lk_wr32(p, ((S + lk_rd32(p)) | (uint32_t)T) - P);
		return 0;
	case R_ARM_PREL31: {
		if (need(c, 4))
			return -1;
		uint32_t w = lk_rd32(p);
		uint32_t x = ((S + (uint32_t)sext(w, 31)) | (uint32_t)T) - P;
		lk_wr32(p, (w & 0x80000000u) | (x & 0x7fffffffu));
		return 0;
	}
	case R_ARM_THM_CALL:
	case R_ARM_THM_JUMP24: {
		if (need(c, 4))
			return -1;
		uint32_t hi = lk_rd16(p), lo = lk_rd16(p + 2);
		if ((hi & 0xf800) != 0xf000 || !(lo & 0x8000))
			return rfail(c, "is not on a BL or B.W instruction");
		if (!(lo & 0x1000))
			return rfail(c, c->r->type == R_ARM_THM_CALL
				     ? "is on a BLX to Arm code, which these cores do not run"
				     : "is not on a BL or B.W instruction");
		uint32_t s = (hi >> 10) & 1, j1 = (lo >> 13) & 1, j2 = (lo >> 11) & 1;
		uint32_t i1 = !(j1 ^ s), i2 = !(j2 ^ s);
		int32_t A = sext(s << 24 | i1 << 23 | i2 << 22 | (hi & 0x3ff) << 12 | (lo & 0x7ff) << 1, 25);
		if (weak) {
			/* an undefined weak function: nothing is called, as ld has it */
			if (c->L->thumb2) {
				lk_wr16(p, 0xf3af);     /* nop.w */
				lk_wr16(p + 2, 0x8000);
			} else {
				lk_wr16(p, 0xe000);     /* b.n +0: over the nop */
				lk_wr16(p + 2, 0xbf00);
			}
			return 0;
		}
		const struct lk_sym *sy = &c->o->syms[c->r->sym];
		const struct lk_global *g = sy->g;
		int func = g && g->state == LG_DEF ? g->obj->syms[g->sym].type == LK_STT_FUNC
			   : g && g->state == LG_PROVIDED ? 1 : g && g->state == LG_ABS ? (int)(g->addr & 1)
			   : sy->type == LK_STT_FUNC;
		if (func && !T)
			return rfail(c, "calls Arm code, which these cores do not run (build the "
				     "object with -mthumb)");
		int64_t x = (int64_t)S + A - (int64_t)P;
		if (fits(c, x, 25, 2))
			return -1;
		uint32_t X = (uint32_t)x;
		s = (X >> 24) & 1;
		j1 = (~(X >> 23) ^ s) & 1;
		j2 = (~(X >> 22) ^ s) & 1;
		lk_wr16(p, (hi & 0xf800) | s << 10 | ((X >> 12) & 0x3ff));
		lk_wr16(p + 2, (lo & 0xd000) | j1 << 13 | j2 << 11 | ((X >> 1) & 0x7ff));
		return 0;
	}
	case R_ARM_THM_JUMP19: {
		if (need(c, 4))
			return -1;
		uint32_t hi = lk_rd16(p), lo = lk_rd16(p + 2);
		if ((hi & 0xf800) != 0xf000 || (lo & 0xd000) != 0x8000)
			return rfail(c, "is not on a B<cond>.W instruction");
		uint32_t s = (hi >> 10) & 1, j1 = (lo >> 13) & 1, j2 = (lo >> 11) & 1;
		int32_t A = sext(s << 20 | j2 << 19 | j1 << 18 | (hi & 0x3f) << 12 | (lo & 0x7ff) << 1, 21);
		int64_t x = weak ? 0 : (int64_t)S + A - (int64_t)P;
		if (fits(c, x, 21, 2))
			return -1;
		uint32_t X = (uint32_t)x;
		lk_wr16(p, (hi & 0xfbc0) | ((X >> 20) & 1) << 10 | ((X >> 12) & 0x3f));
		lk_wr16(p + 2, (lo & 0xd000) | ((X >> 18) & 1) << 13 | ((X >> 19) & 1) << 11 |
			       ((X >> 1) & 0x7ff));
		return 0;
	}
	case R_ARM_THM_JUMP11: {
		if (need(c, 2))
			return -1;
		uint32_t w = lk_rd16(p);
		if ((w & 0xf800) != 0xe000)
			return rfail(c, "is not on a 16-bit B instruction");
		int64_t x = weak ? 0 : (int64_t)S + sext((w & 0x7ff) << 1, 12) - (int64_t)P;
		if (fits(c, x, 12, 2))
			return -1;
		lk_wr16(p, (w & 0xf800) | (((uint32_t)x >> 1) & 0x7ff));
		return 0;
	}
	case R_ARM_THM_JUMP8: {
		if (need(c, 2))
			return -1;
		uint32_t w = lk_rd16(p);
		if ((w & 0xf000) != 0xd000)
			return rfail(c, "is not on a 16-bit B<cond> instruction");
		int64_t x = weak ? 0 : (int64_t)S + sext((w & 0xff) << 1, 9) - (int64_t)P;
		if (fits(c, x, 9, 2))
			return -1;
		lk_wr16(p, (w & 0xff00) | (((uint32_t)x >> 1) & 0xff));
		return 0;
	}
	case R_ARM_THM_MOVW_ABS_NC:
	case R_ARM_THM_MOVT_ABS: {
		if (need(c, 4))
			return -1;
		uint32_t hi = lk_rd16(p), lo = lk_rd16(p + 2);
		if ((hi & 0xfb70) != 0xf240 || (lo & 0x8000))
			return rfail(c, "is not on a MOVW or MOVT instruction");
		uint32_t imm = (hi & 15) << 12 | ((hi >> 10) & 1) << 11 | ((lo >> 12) & 7) << 8 | (lo & 0xff);
		uint32_t v = S + (uint32_t)sext(imm, 16);
		v = c->r->type == R_ARM_THM_MOVT_ABS ? v >> 16 : (v | (uint32_t)T) & 0xffff;
		lk_wr16(p, (hi & 0xfbf0) | ((v >> 11) & 1) << 10 | (v >> 12));
		lk_wr16(p + 2, (lo & 0x8f00) | ((v >> 8) & 7) << 12 | (v & 0xff));
		return 0;
	}
	default:
		return rfail(c, "is a relocation the linker does not apply (docs/toolchain.md)");
	}
}

/* ---- RV32 (docs/link.md §6.2) ----------------------------------------------- */

static int hi20_cmp(const void *x, const void *y)
{
	const struct lk_rel *a = *(const struct lk_rel *const *)x, *b = *(const struct lk_rel *const *)y;
	if (a->sec != b->sec)
		return a->sec < b->sec ? -1 : 1;
	return a->off < b->off ? -1 : a->off > b->off;
}

static void index_hi20(struct link *L, struct lk_obj *o)
{
	uint32_t n = 0;
	for (uint32_t i = 0; i < o->nrels; i++)
		n += o->rels[i].type == R_RISCV_PCREL_HI20;
	o->hi20 = arena_alloc(L->a, ((size_t)n + 1) * sizeof *o->hi20);
	o->nhi20 = 0;
	for (uint32_t i = 0; i < o->nrels; i++)
		if (o->rels[i].type == R_RISCV_PCREL_HI20)
			o->hi20[o->nhi20++] = &o->rels[i];
	qsort(o->hi20, o->nhi20, sizeof *o->hi20, hi20_cmp);
}

/* The distance the PCREL_HI20 at the label a PCREL_LO12 names stands for. */
static int pcrel_pair(struct rctx *c, int64_t *out)
{
	struct lk_obj *o = c->o;
	const struct lk_sym *lab = &o->syms[c->r->sym];
	if (lab->g || lab->shndx == 0 || lab->shndx >= o->nsecs)
		return rfail(c, "does not name a label of its own object");
	if (c->r->addend)
		return rfail(c, "has an addend, which a %pcrel_lo may not have");
	uint32_t lo = 0, hi = o->nhi20;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		const struct lk_rel *h = o->hi20[mid];
		if (h->sec < lab->shndx || (h->sec == lab->shndx && h->off < lab->value))
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo == o->nhi20 || o->hi20[lo]->sec != lab->shndx || o->hi20[lo]->off != lab->value)
		return rfail(c, "names a label with no R_RISCV_PCREL_HI20 on it");
	const struct lk_rel *h = o->hi20[lo];
	uint32_t S;
	int thumb, weak;
	if (lk_sym_value(c->L, o, h->sym, &S, &thumb, &weak) != 0)
		return -1;
	*out = (int64_t)(int32_t)(S + (uint32_t)h->addend - (o->secs[h->sec].addr + h->off));
	return 0;
}

static int apply_riscv(struct rctx *c, uint32_t S)
{
	uint8_t *p = c->p;
	uint32_t V = S + (uint32_t)c->r->addend;        /* S + A */
	int64_t X = (int64_t)(int32_t)(V - c->P);       /* S + A - P, in 32 bits */
	switch (c->r->type) {
	case R_RISCV_NONE:
	case R_RISCV_RELAX:     /* honoured by not relaxing */
	case R_RISCV_ALIGN:     /* done when the object was read (lk_riscv_align) */
		return 0;
	case R_RISCV_32:
		if (need(c, 4))
			return -1;
		lk_wr32(p, V);
		return 0;
	case R_RISCV_32_PCREL:
		if (need(c, 4))
			return -1;
		lk_wr32(p, (uint32_t)X);
		return 0;
	case R_RISCV_HI20:
	case R_RISCV_PCREL_HI20: {
		if (need(c, 4))
			return -1;
		uint32_t v = c->r->type == R_RISCV_HI20 ? V : (uint32_t)X;
		lk_wr32(p, (lk_rd32(p) & 0xfff) | ((v + 0x800) & 0xfffff000u));
		return 0;
	}
	case R_RISCV_LO12_I:
	case R_RISCV_LO12_S:
	case R_RISCV_PCREL_LO12_I:
	case R_RISCV_PCREL_LO12_S: {
		if (need(c, 4))
			return -1;
		uint32_t v = V;
		int stype = c->r->type == R_RISCV_LO12_S || c->r->type == R_RISCV_PCREL_LO12_S;
		if (c->r->type == R_RISCV_PCREL_LO12_I || c->r->type == R_RISCV_PCREL_LO12_S) {
			int64_t d = 0;
			if (pcrel_pair(c, &d) != 0)
				return -1;
			v = (uint32_t)d;
		}
		uint32_t w = lk_rd32(p), lo = v & 0xfff;
		if (stype)
			w = (w & 0x01fff07fu) | (lo >> 5) << 25 | (lo & 31) << 7;
		else
			w = (w & 0x000fffffu) | lo << 20;
		lk_wr32(p, w);
		return 0;
	}
	case R_RISCV_CALL:
	case R_RISCV_CALL_PLT: {
		if (need(c, 8))
			return -1;
		uint32_t x = (uint32_t)X;
		lk_wr32(p, (lk_rd32(p) & 0xfff) | ((x + 0x800) & 0xfffff000u));
		lk_wr32(p + 4, (lk_rd32(p + 4) & 0x000fffffu) | (x & 0xfff) << 20);
		return 0;
	}
	case R_RISCV_BRANCH: {
		if (need(c, 4) || fits(c, X, 13, 2))
			return -1;
		uint32_t x = (uint32_t)X;
		lk_wr32(p, (lk_rd32(p) & 0x01fff07fu) | ((x >> 12) & 1) << 31 | ((x >> 5) & 0x3f) << 25 |
			   ((x >> 1) & 15) << 8 | ((x >> 11) & 1) << 7);
		return 0;
	}
	case R_RISCV_JAL: {
		if (need(c, 4) || fits(c, X, 21, 2))
			return -1;
		uint32_t x = (uint32_t)X;
		lk_wr32(p, (lk_rd32(p) & 0xfff) | ((x >> 20) & 1) << 31 | ((x >> 1) & 0x3ff) << 21 |
			   ((x >> 11) & 1) << 20 | ((x >> 12) & 0xff) << 12);
		return 0;
	}
	case R_RISCV_RVC_BRANCH: {
		if (need(c, 2) || fits(c, X, 9, 2))
			return -1;
		uint32_t x = (uint32_t)X;
		lk_wr16(p, (lk_rd16(p) & 0xe383) | ((x >> 8) & 1) << 12 | ((x >> 3) & 3) << 10 |
			   ((x >> 6) & 3) << 5 | ((x >> 1) & 3) << 3 | ((x >> 5) & 1) << 2);
		return 0;
	}
	case R_RISCV_RVC_JUMP: {
		if (need(c, 2) || fits(c, X, 12, 2))
			return -1;
		uint32_t x = (uint32_t)X;
		lk_wr16(p, (lk_rd16(p) & 0xe003) | ((x >> 11) & 1) << 12 | ((x >> 4) & 1) << 11 |
			   ((x >> 8) & 3) << 9 | ((x >> 10) & 1) << 8 | ((x >> 6) & 1) << 7 |
			   ((x >> 7) & 1) << 6 | ((x >> 1) & 7) << 3 | ((x >> 5) & 1) << 2);
		return 0;
	}
	case R_RISCV_ADD8: case R_RISCV_SUB8: case R_RISCV_SET8:
		if (need(c, 1))
			return -1;
		p[0] = (uint8_t)(c->r->type == R_RISCV_SET8 ? V : c->r->type == R_RISCV_ADD8 ? p[0] + V : p[0] - V);
		return 0;
	case R_RISCV_ADD16: case R_RISCV_SUB16: case R_RISCV_SET16: {
		if (need(c, 2))
			return -1;
		uint32_t w = lk_rd16(p);
		lk_wr16(p, c->r->type == R_RISCV_SET16 ? V : c->r->type == R_RISCV_ADD16 ? w + V : w - V);
		return 0;
	}
	case R_RISCV_ADD32: case R_RISCV_SUB32: case R_RISCV_SET32: {
		if (need(c, 4))
			return -1;
		uint32_t w = lk_rd32(p);
		lk_wr32(p, c->r->type == R_RISCV_SET32 ? V : c->r->type == R_RISCV_ADD32 ? w + V : w - V);
		return 0;
	}
	case R_RISCV_SUB6: case R_RISCV_SET6:
		if (need(c, 1))
			return -1;
		p[0] = (uint8_t)((p[0] & 0xc0) | ((c->r->type == R_RISCV_SET6 ? V : (p[0] & 0x3f) - V) & 0x3f));
		return 0;
	default:
		return rfail(c, "is a relocation the linker does not apply (docs/toolchain.md)");
	}
}

int lk_apply_relocs(struct link *L)
{
	for (uint32_t i = 0; i < L->nobjs; i++) {
		struct lk_obj *o = L->objs[i];
		if (L->isa == LINK_RV32)
			index_hi20(L, o);
		for (uint32_t k = 1; k < o->nsecs; k++) {
			const struct lk_sec *sec = &o->secs[k];
			if (sec->region >= LINK_BSS && sec->nrel && sec->region != LK_DISCARD) {
				lk_error(L, "%s: section %s has no bytes in the file and %u relocations",
					 o->name, sec->name, sec->nrel);
				continue;
			}
			if (sec->region >= LINK_BSS)
				continue;
			for (uint32_t j = 0; j < sec->nrel; j++) {
				const struct lk_rel *r = &o->rels[sec->rel0 + j];
				struct rctx c = {L, o, sec, r, NULL, sec->addr + r->off, sec->size - r->off};
				c.p = L->bytes[sec->region] + sec->off + r->off;
				if (L->isa == LINK_THUMB && r->rela) {
					rfail(&c, "has an explicit addend (RELA): Arm objects carry theirs in the "
					      "place");
					continue;
				}
				if (L->isa == LINK_RV32 && !r->rela) {
					rfail(&c, "has no explicit addend (REL): RISC-V objects carry one");
					continue;
				}
				uint32_t S = 0;
				int T = 0, weak = 0;
				int none = L->isa == LINK_RV32
					? r->type == R_RISCV_NONE || r->type == R_RISCV_RELAX || r->type == R_RISCV_ALIGN
					: r->type == R_ARM_NONE || r->type == R_ARM_V4BX;
				if (!none && lk_sym_value(L, o, r->sym, &S, &T, &weak) != 0)
					continue;
				if (L->isa == LINK_THUMB)
					apply_thumb(&c, S, T, weak);
				else
					apply_riscv(&c, S);
			}
		}
	}
	return L->errors ? -1 : 0;
}

/* ---- R_RISCV_ALIGN (docs/link.md §6.3) -------------------------------------- */

struct cut {
	uint32_t at, n;         /* n bytes removed at offset at (of the section as read) */
	uint32_t before;        /* bytes removed by the cuts before this one */
};

static int rel_off_cmp(const void *x, const void *y)
{
	const struct lk_rel *a = *(const struct lk_rel *const *)x, *b = *(const struct lk_rel *const *)y;
	return a->off < b->off ? -1 : a->off > b->off;
}

/* Offset off of the section as read, after the cuts (ascending). */
static uint32_t after_cuts(const struct cut *cuts, uint32_t n, uint32_t off)
{
	uint32_t lo = 0, hi = n;
	while (lo < hi) {
		uint32_t mid = lo + (hi - lo) / 2;
		if (cuts[mid].at < off)
			lo = mid + 1;
		else
			hi = mid;
	}
	if (lo == 0)
		return off;
	const struct cut *c = &cuts[lo - 1];    /* the last cut that starts before off */
	return off - c->before - (off - c->at < c->n ? off - c->at : c->n);
}

int lk_riscv_align(struct link *L, struct lk_obj *o)
{
	for (uint32_t k = 1; k < o->nsecs; k++) {
		struct lk_sec *sec = &o->secs[k];
		uint32_t n = 0;
		for (uint32_t j = 0; j < sec->nrel; j++)
			n += o->rels[sec->rel0 + j].type == R_RISCV_ALIGN;
		if (!n || sec->region == LK_DISCARD || !sec->data)
			continue;
		struct lk_rel **al = arena_alloc(L->a, (size_t)n * sizeof *al);
		n = 0;
		for (uint32_t j = 0; j < sec->nrel; j++)
			if (o->rels[sec->rel0 + j].type == R_RISCV_ALIGN)
				al[n++] = &o->rels[sec->rel0 + j];
		qsort(al, n, sizeof *al, rel_off_cmp);
		struct cut *cuts = arena_alloc(L->a, (size_t)n * sizeof *cuts);
		uint8_t *nb = arena_alloc(L->a, (size_t)sec->size + 1);
		uint32_t ncuts = 0, gone = 0, src = 0, dst = 0;
		for (uint32_t i = 0; i < n; i++) {
			uint32_t off = al[i]->off, pad = (uint32_t)al[i]->addend;
			if (al[i]->addend < 0 || off < src || pad > sec->size - off) {
				lk_error(L, "%s: %s+0x%x: R_RISCV_ALIGN names %d bytes of padding, which the "
					 "section does not hold there", o->name, sec->name, off, al[i]->addend);
				return -1;
			}
			uint32_t align = 4;
			while (align <= pad)
				align <<= 1;
			if (align > sec->align) {
				lk_error(L, "%s: %s+0x%x: R_RISCV_ALIGN aligns to %u bytes in a section "
					 "aligned to %u", o->name, sec->name, off, align, sec->align);
				return -1;
			}
			memcpy(nb + dst, sec->data + src, off - src);
			dst += off - src;
			uint32_t keep = (uint32_t)(-(int32_t)(off - gone)) & (align - 1);
			if (keep > pad) {
				lk_error(L, "%s: %s+0x%x: R_RISCV_ALIGN leaves %u bytes of padding where "
					 "aligning to %u needs %u", o->name, sec->name, off, pad, align, keep);
				return -1;
			}
			/* the padding kept: nops again, a 16-bit one last */
			for (uint32_t b = 0; b + 4 <= keep; b += 4)
				lk_wr32(nb + dst + b, 0x00000013);
			if (keep & 2)
				lk_wr16(nb + dst + (keep & ~3u), 0x0001);
			dst += keep;
			src = off + pad;
			if (pad > keep) {
				cuts[ncuts++] = (struct cut){off + keep, pad - keep, gone};
				gone += pad - keep;
			}
		}
		memcpy(nb + dst, sec->data + src, sec->size - src);
		if (!ncuts) {
			sec->data = nb;
			sec->owned = 1;
			continue;
		}
		for (uint32_t s = 1; s < o->nsyms; s++) {
			struct lk_sym *sy = &o->syms[s];
			if (sy->shndx != k)
				continue;
			uint32_t end = sy->value + sy->size < sy->value ? sy->value : sy->value + sy->size;
			if (end > sec->size)
				end = sec->size;
			uint32_t v = after_cuts(cuts, ncuts, sy->value);
			sy->size = after_cuts(cuts, ncuts, end) - v;
			sy->value = v;
		}
		for (uint32_t j = 0; j < sec->nrel; j++)
			o->rels[sec->rel0 + j].off = after_cuts(cuts, ncuts, o->rels[sec->rel0 + j].off);
		sec->data = nb;
		sec->owned = 1;
		sec->size -= gone;
	}
	return 0;
}
