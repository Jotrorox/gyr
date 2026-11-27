/* mote fuse: an ESP part's eFuse read and decoded by the manifest's
 * EFUSE_TABLE, and the dry run of a burn (docs/esp.md §14). Nothing here
 * writes an eFuse: the reading is esp_read_regs's READ_REG, a plan is
 * printed and never sent, and the command has no mode that burns
 * (docs/esp.md §14.5, §14.6). */

#include "fuse.h"
#include "diag.h"
#include "driver.h"
#include "esp_image.h"
#include "esp_secure.h"
#include "flash.h"
#include "flash_esp.h"
#include "intern.h"
#include "resolve.h"
#include "types.h"

#include <ctype.h>
#include <inttypes.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

/* ---- fields ------------------------------------------------------------------------- */

const struct mf_efuse_field *fuse_field(const struct mf_efuse *t, const char *name)
{
	for (uint32_t i = 0; i < t->nfields; i++)
		if (!strcasecmp(t->fields[i].name, name))
			return &t->fields[i];
	return NULL;
}

int fuse_block(const struct mf_efuse *t, const char *name)
{
	for (uint32_t i = 0; i < t->nblocks; i++)
		if (!strcasecmp(t->blocks[i].name, name))
			return (int)i;
	const struct mf_efuse_field *f = fuse_field(t, name);
	if (f && f->kind == MF_EF_BYTES && f->bit == 0 && f->width == 32u * t->blocks[f->block].words)
		return f->block;
	return -1;
}

static int bit_of(const struct fuse_state *s, uint32_t block, uint32_t bit)
{
	return (int)(s->w[block][bit / 32] >> (bit % 32) & 1);
}

void fuse_get(const struct fuse_state *s, const struct mf_efuse_field *f, fuse_value v)
{
	memset(v, 0, FUSE_VALUE_BYTES);
	for (uint32_t j = 0; j < f->width; j++)
		if (bit_of(s, f->block, f->bit + j))
			v[j / 8] |= (uint8_t)(1u << (j % 8));
}

uint32_t fuse_get32(const struct fuse_state *s, const struct mf_efuse_field *f)
{
	fuse_value v;
	fuse_get(s, f, v);
	return (uint32_t)v[0] | (uint32_t)v[1] << 8 | (uint32_t)v[2] << 16 | (uint32_t)v[3] << 24;
}

void fuse_put(struct fuse_state *s, const struct mf_efuse_field *f, const fuse_value v)
{
	for (uint32_t j = 0; j < f->width; j++) {
		uint32_t b = f->bit + j, m = 1u << (b % 32);
		if (v[j / 8] >> (j % 8) & 1)
			s->w[f->block][b / 32] |= m;
		else
			s->w[f->block][b / 32] &= ~m;
	}
}

static int named_bit(const struct mf_efuse *t, const struct fuse_state *s, const char *name, int k)
{
	const struct mf_efuse_field *f = fuse_field(t, name);
	if (!f || k < 0 || k >= f->width)
		return 0;
	return bit_of(s, f->block, f->bit + (uint32_t)k);
}

int fuse_wr_set(const struct mf_efuse *t, const struct fuse_state *s, int wr)
{
	return named_bit(t, s, "WR_DIS", wr);
}

int fuse_rd_set(const struct mf_efuse *t, const struct fuse_state *s, int rd)
{
	return named_bit(t, s, "RD_DIS", rd);
}

static int zero(const fuse_value v)
{
	for (int i = 0; i < FUSE_VALUE_BYTES; i++)
		if (v[i])
			return 0;
	return 1;
}

static int ones(const fuse_value v)
{
	int n = 0;
	for (int i = 0; i < FUSE_VALUE_BYTES; i++)
		for (int b = 0; b < 8; b++)
			n += v[i] >> b & 1;
	return n;
}

static uint32_t num(const fuse_value v)
{
	return (uint32_t)v[0] | (uint32_t)v[1] << 8 | (uint32_t)v[2] << 16 | (uint32_t)v[3] << 24;
}

static const char *purpose_name(const struct mf_efuse *t, uint32_t k)
{
	return k < t->npurposes && t->purposes[k][0] ? t->purposes[k] : NULL;
}

void fuse_format(const struct mf_efuse *t, const struct mf_efuse_field *f, const fuse_value v,
		 char *buf, size_t n)
{
	uint32_t x = num(v);
	size_t k = 0;
	buf[0] = 0;
	switch (f->kind) {
	case MF_EF_BOOL:
		snprintf(buf, n, "%" PRIu32, x);
		break;
	case MF_EF_UINT:
		if (f->width <= 8)
			snprintf(buf, n, "%" PRIu32, x);
		else
			snprintf(buf, n, "0x%0*" PRIx32, (f->width + 3) / 4, x);
		break;
	case MF_EF_PARITY:
		snprintf(buf, n, "%" PRIu32 " (%s)", x, ones(v) % 2 ? "odd: on" : "even: off");
		break;
	case MF_EF_PURPOSE: {
		const char *p = purpose_name(t, x);
		snprintf(buf, n, "%" PRIu32 " %s", x, p ? p : "(unassigned)");
		break;
	}
	case MF_EF_MAC:
		for (int i = 5; i >= 0 && k + 4 <= n; i--)
			k += (size_t)snprintf(buf + k, n - k, "%02x%s", v[i], i ? ":" : "");
		break;
	default:   /* MF_EF_BYTES: memory order */
		for (uint32_t i = 0; i < f->width / 8u && k + 3 <= n; i++)
			k += (size_t)snprintf(buf + k, n - k, "%02x", v[i]);
		break;
	}
}

/* ---- dumps ------------------------------------------------------------------------- */

int fuse_dump_parse(const struct mf_efuse *t, const char *text, size_t n, struct fuse_state *s,
		    char *err, size_t errlen)
{
	int seen[MF_MAX_EFUSE_BLOCKS] = {0};
	uint32_t line = 0;
	memset(s, 0, sizeof *s);
	for (size_t at = 0; at < n;) {
		size_t end = at;
		while (end < n && text[end] != '\n')
			end++;
		char buf[512];
		size_t len = end - at;
		line++;
		if (len >= sizeof buf) {
			snprintf(err, errlen, "line %" PRIu32 ": longer than %zu bytes", line, sizeof buf - 1);
			return -1;
		}
		memcpy(buf, text + at, len);
		buf[len] = 0;
		at = end + 1;
		char *tok = strtok(buf, " \t\r");
		if (!tok || tok[0] == '#')
			continue;
		int b = -1;
		for (uint32_t i = 0; i < t->nblocks; i++)
			if (!strcmp(t->blocks[i].name, tok))
				b = (int)i;
		if (b < 0) {
			snprintf(err, errlen, "line %" PRIu32 ": '%s' is no block of the eFuse", line, tok);
			return -1;
		}
		if (seen[b]++) {
			snprintf(err, errlen, "line %" PRIu32 ": %s a second time", line, tok);
			return -1;
		}
		uint32_t k = 0;
		while ((tok = strtok(NULL, " \t\r")) != NULL) {
			char *e;
			unsigned long v = strtoul(tok, &e, 16);
			if (strlen(tok) != 8 || *e || !isxdigit((unsigned char)tok[0])) {
				snprintf(err, errlen, "line %" PRIu32 ": '%s' is not a word of eight hexadecimal "
					 "digits", line, tok);
				return -1;
			}
			if (k == t->blocks[b].words) {
				snprintf(err, errlen, "line %" PRIu32 ": %s has %u words, and the line more",
					 line, t->blocks[b].name, t->blocks[b].words);
				return -1;
			}
			s->w[b][k++] = (uint32_t)v;
		}
		if (k != t->blocks[b].words) {
			snprintf(err, errlen, "line %" PRIu32 ": %s has %u words, and the line %" PRIu32, line,
				 t->blocks[b].name, t->blocks[b].words, k);
			return -1;
		}
	}
	for (uint32_t i = 0; i < t->nblocks; i++)
		if (!seen[i]) {
			snprintf(err, errlen, "%s is missing", t->blocks[i].name);
			return -1;
		}
	return 0;
}

void fuse_dump_write(FILE *out, const struct mf_efuse *t, const struct fuse_state *s,
		     const char *title)
{
	fprintf(out, "# mote fuse: %s eFuse\n", title);
	for (uint32_t i = 0; i < t->nblocks; i++) {
		fputs(t->blocks[i].name, out);
		for (uint32_t k = 0; k < t->blocks[i].words; k++)
			fprintf(out, " %08" PRIx32, s->w[i][k]);
		fputc('\n', out);
	}
}

/* ---- the table and the read ------------------------------------------------------------- */

static const char *const kind_names[] = {"bool", "uint", "parity", "purpose", "bytes", "mac"};

static const char *bitname(int b, char buf[12])
{
	if (b < 0)
		return "-";
	snprintf(buf, 12, "%d", b);
	return buf;
}

void fuse_print_table(FILE *out, const struct manifest *m)
{
	const struct mf_efuse *t = m->efuse;
	char a[12], b[12];
	fprintf(out, "eFuse of the %s: registers 0x%08" PRIx32 " + 0x%" PRIx32 ", %" PRIu32 " blocks, "
		"%" PRIu32 " fields\n", m->name, t->base, t->size, t->nblocks, t->nfields);
	fputs("blocks:\n  name     address     words  wr  rd  code\n", out);
	for (uint32_t i = 0; i < t->nblocks; i++) {
		const struct mf_efuse_block *k = &t->blocks[i];
		fprintf(out, "  %-8s 0x%08" PRIx32 "  %5u  %2s  %2s  %s\n", k->name, k->addr, k->words,
			bitname(k->wr, a), bitname(k->rd, b), k->rs ? "rs" : "none");
	}
	fputs("fields:\n  name                               block  bit width kind     wr  rd  "
	      "description\n", out);
	for (uint32_t i = 0; i < t->nfields; i++) {
		const struct mf_efuse_field *f = &t->fields[i];
		fprintf(out, "  %-34s %5u %4u %5u %-7s %3s %3s  %s\n", f->name, f->block, f->bit,
			f->width, kind_names[f->kind], bitname(f->wr, a), bitname(f->rd, b), f->desc);
	}
	fputs("purposes:\n", out);
	for (uint32_t i = 0; i < t->npurposes; i++)
		if (t->purposes[i][0])
			fprintf(out, "  %2" PRIu32 " %s\n", i, t->purposes[i]);
}

/* A field's flags: write-protected, its block read-protected. */
static const char *flags(const struct mf_efuse *t, const struct fuse_state *s,
			 const struct mf_efuse_field *f)
{
	int wp = fuse_wr_set(t, s, f->wr), rp = fuse_rd_set(t, s, f->rd) ||
		fuse_rd_set(t, s, t->blocks[f->block].rd);
	return wp && rp ? "wp rp" : wp ? "wp" : rp ? "rp" : "";
}

static int key_fields(const struct mf_efuse *t, int k, const struct mf_efuse_field **key,
		      const struct mf_efuse_field **purpose)
{
	char a[32], b[32];
	snprintf(a, sizeof a, "BLOCK_KEY%d", k);
	snprintf(b, sizeof b, "KEY_PURPOSE_%d", k);
	*key = fuse_field(t, a);
	*purpose = fuse_field(t, b);
	return *key && *purpose && (*purpose)->kind == MF_EF_PURPOSE && (*key)->kind == MF_EF_BYTES;
}

static int purpose_number(const struct mf_efuse *t, const char *name)
{
	for (uint32_t i = 0; i < t->npurposes; i++)
		if (t->purposes[i][0] && !strcasecmp(t->purposes[i], name))
			return (int)i;
	return -1;
}

/* The key number whose purpose is SECURE_BOOT_DIGESTn in s, or -1. */
static int digest_key(const struct mf_efuse *t, const struct fuse_state *s, int slot)
{
	char pn[32];
	snprintf(pn, sizeof pn, "SECURE_BOOT_DIGEST%d", slot);
	int want = purpose_number(t, pn);
	const struct mf_efuse_field *key, *pur;
	for (int k = 0; want >= 0 && key_fields(t, k, &key, &pur); k++)
		if ((int)fuse_get32(s, pur) == want)
			return k;
	return -1;
}

static void print_security(FILE *out, const struct mf_efuse *t, const struct fuse_state *s)
{
	const struct mf_efuse_field *f = fuse_field(t, "SECURE_BOOT_EN"), *key, *pur;
	char v[80];
	if (f)
		fprintf(out, "  secure boot: %s (SECURE_BOOT_EN %" PRIu32 ")\n",
			fuse_get32(s, f) ? "on" : "off", fuse_get32(s, f));
	for (int slot = 0; slot < 3 && purpose_number(t, "SECURE_BOOT_DIGEST0") >= 0; slot++) {
		char rn[40];
		snprintf(rn, sizeof rn, "SECURE_BOOT_KEY_REVOKE%d", slot);
		const struct mf_efuse_field *rv = fuse_field(t, rn);
		int k = digest_key(t, s, slot), revoked = rv && fuse_get32(s, rv);
		fprintf(out, "  digest slot %d: ", slot);
		if (k < 0) {
			fprintf(out, "none%s\n", revoked ? ", revoked" : "");
			continue;
		}
		key_fields(t, k, &key, &pur);
		fuse_value d;
		fuse_get(s, key, d);
		fuse_format(t, key, d, v, sizeof v);
		fprintf(out, "%s%s, digest %s\n", key->name, revoked ? " (revoked)" : "", v);
	}
	if ((f = fuse_field(t, "SPI_BOOT_CRYPT_CNT")) != NULL) {
		fuse_value x;
		fuse_get(s, f, x);
		fprintf(out, "  flash encryption: %s (SPI_BOOT_CRYPT_CNT %" PRIu32 ")\n",
			ones(x) % 2 ? "on" : "off", num(x));
	}
}

void fuse_print_read(FILE *out, const struct mf_efuse *t, const struct fuse_state *s,
		     const char *title, const char *source)
{
	char v[96], a[12];
	fprintf(out, "fuse: the %s's eFuse, %s\n", title, source);
	fputs("blocks:\n", out);
	for (uint32_t i = 0; i < t->nblocks; i++) {
		const struct mf_efuse_block *b = &t->blocks[i];
		int wp = fuse_wr_set(t, s, b->wr), rp = fuse_rd_set(t, s, b->rd);
		fprintf(out, "  %-8s 0x%08" PRIx32 " ", b->name, b->addr);
		for (uint32_t k = 0; k < b->words; k++)
			fprintf(out, " %08" PRIx32, s->w[i][k]);
		for (uint32_t k = b->words; (wp || rp) && k < MF_EFUSE_WORDS; k++)
			fputs("         ", out);
		if (wp)
			fprintf(out, "  write-protected (WR_DIS %s)", bitname(b->wr, a));
		if (rp)
			fprintf(out, "  read-protected (RD_DIS %s)", bitname(b->rd, a));
		fputc('\n', out);
	}
	fputs("fields:\n  name                               block  bit width  value                    "
	      "flags  description\n", out);
	for (uint32_t i = 0; i < t->nfields; i++) {
		const struct mf_efuse_field *f = &t->fields[i];
		fuse_value x;
		fuse_get(s, f, x);
		fuse_format(t, f, x, v, sizeof v);
		fprintf(out, "  %-34s %5u %4u %5u  %-24s %-5s  %s\n", f->name, f->block, f->bit, f->width,
			v, flags(t, s, f), f->desc);
	}
	const struct mf_efuse_field *key, *pur;
	if (key_fields(t, 0, &key, &pur))
		fputs("keys:\n", out);
	for (int k = 0; key_fields(t, k, &key, &pur); k++) {
		fuse_value d, p;
		fuse_get(s, key, d);
		fuse_get(s, pur, p);
		fuse_format(t, pur, p, v, sizeof v);
		int wp = fuse_wr_set(t, s, key->wr), rp = fuse_rd_set(t, s, key->rd);
		fprintf(out, "  %-11s purpose %-30s %s%s%s%s\n", key->name, v,
			rp ? "unknown (reads as zeros)" : zero(d) ? "empty" : "written",
			wp ? ", write-protected" : "", rp ? ", read-protected" : "",
			fuse_wr_set(t, s, pur->wr) ? ", purpose write-protected" : "");
	}
	fputs("security:\n", out);
	print_security(out, t, s);
}

/* ---- dry runs ----------------------------------------------------------------------- */

static int hexval(int c)
{
	return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10
		: c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
}

/* A number: decimal, 0x… or 0b…, into v; -1 when it is none or wider than
 * 64 bits. */
static int parse_number(const char *s, fuse_value v)
{
	int base = 10;
	uint64_t x = 0;
	memset(v, 0, FUSE_VALUE_BYTES);
	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X'))
		base = 16, s += 2;
	else if (s[0] == '0' && (s[1] == 'b' || s[1] == 'B'))
		base = 2, s += 2;
	if (!*s)
		return -1;
	for (; *s; s++) {
		int d = hexval(*s);
		if (d < 0 || d >= base || x > (UINT64_MAX - (uint64_t)d) / (uint64_t)base)
			return -1;
		x = x * (uint64_t)base + (uint64_t)d;
	}
	for (int i = 0; i < 8; i++)
		v[i] = (uint8_t)(x >> (8 * i));
	return 0;
}

static int fits(const struct mf_efuse_field *f, const fuse_value v)
{
	for (uint32_t j = f->width; j < 8u * FUSE_VALUE_BYTES; j++)
		if (v[j / 8] >> (j % 8) & 1)
			return 0;
	return 1;
}

int fuse_parse_value(const struct mf_efuse *t, const struct mf_efuse_field *f, const char *text,
		     fuse_value v, char *err, size_t errlen)
{
	memset(v, 0, FUSE_VALUE_BYTES);
	if (f->kind == MF_EF_BYTES) {
		size_t n = strlen(text), want = f->width / 8u;
		if (n != 2 * want) {
			snprintf(err, errlen, "%s is %zu bytes: give %zu hexadecimal digits, in memory order",
				 f->name, want, 2 * want);
			return -1;
		}
		for (size_t i = 0; i < want; i++) {
			int h = hexval(text[2 * i]), l = hexval(text[2 * i + 1]);
			if (h < 0 || l < 0) {
				snprintf(err, errlen, "%s: '%s' is not hexadecimal", f->name, text);
				return -1;
			}
			v[i] = (uint8_t)(h << 4 | l);
		}
		return 0;
	}
	if (f->kind == MF_EF_MAC) {
		for (int i = 0; i < 6; i++) {
			const char *c = text + 3 * i;
			int h = hexval(c[0]), l = h < 0 ? -1 : hexval(c[1]);
			if (h < 0 || l < 0 || (i < 5 ? c[2] != ':' : c[2] != 0)) {
				snprintf(err, errlen, "%s is a MAC address: give aa:bb:cc:dd:ee:ff, not '%s'",
					 f->name, text);
				return -1;
			}
			v[5 - i] = (uint8_t)(h << 4 | l);
		}
		return 0;
	}
	if (f->kind == MF_EF_PURPOSE && purpose_number(t, text) >= 0) {
		v[0] = (uint8_t)purpose_number(t, text);
		return 0;
	}
	if (parse_number(text, v) != 0) {
		snprintf(err, errlen, "%s: '%s' is not a number (decimal, 0x… or 0b…)%s", f->name, text,
			 f->kind == MF_EF_PURPOSE ? " or a key purpose" : "");
		return -1;
	}
	if (!fits(f, v)) {
		snprintf(err, errlen, "%s is %u bit%s wide, and %s does not fit", f->name, f->width,
			 f->width == 1 ? "" : "s", text);
		return -1;
	}
	if (f->kind == MF_EF_PURPOSE && !purpose_name(t, v[0])) {
		snprintf(err, errlen, "%s: %s is no key purpose of the part", f->name, text);
		return -1;
	}
	return 0;
}

int fuse_plan_add(struct fuse_plan *p, const struct mf_efuse_field *f, const fuse_value v,
		  char *err, size_t errlen)
{
	for (uint32_t i = 0; i < p->n; i++)
		if (p->c[i].f == f) {
			snprintf(err, errlen, "%s is changed twice in one run", f->name);
			return -1;
		}
	if (p->n == FUSE_MAX_CHANGES) {
		snprintf(err, errlen, "more than FUSE_MAX_CHANGES = %d changes in one run",
			 FUSE_MAX_CHANGES);
		return -1;
	}
	p->c[p->n].f = f;
	memcpy(p->c[p->n].v, v, FUSE_VALUE_BYTES);
	p->n++;
	return 0;
}

/* A bit of WR_DIS set in a plan: the field's value with that bit too. */
static int plan_bit(const struct mf_efuse *t, const struct fuse_state *s, struct fuse_plan *p,
		    const char *name, int b, char *err, size_t errlen)
{
	const struct mf_efuse_field *f = fuse_field(t, name);
	if (!f || b < 0 || b >= f->width)
		return 0;
	for (uint32_t i = 0; i < p->n; i++)
		if (p->c[i].f == f) {
			p->c[i].v[b / 8] |= (uint8_t)(1u << (b % 8));
			return 0;
		}
	fuse_value v;
	fuse_get(s, f, v);
	if (v[b / 8] >> (b % 8) & 1)
		return 0;   /* set already */
	v[b / 8] |= (uint8_t)(1u << (b % 8));
	return fuse_plan_add(p, f, v, err, errlen);
}

int fuse_digest_plan(const struct mf_efuse *t, const struct fuse_state *s, int slot,
		     const uint8_t digest[32], int key, struct fuse_plan *p, int *chosen,
		     char *err, size_t errlen)
{
	char pn[32];
	const struct mf_efuse_field *kf, *pf;
	snprintf(pn, sizeof pn, "SECURE_BOOT_DIGEST%d", slot);
	int want = purpose_number(t, pn), have = digest_key(t, s, slot);
	*chosen = -1;
	if (want < 0 || !key_fields(t, 0, &kf, &pf)) {
		snprintf(err, errlen, "the part's eFuse has no key purpose %s", pn);
		return -1;
	}
	if (have >= 0) {
		fuse_value d;
		key_fields(t, have, &kf, &pf);
		fuse_get(s, kf, d);
		*chosen = have;
		if (!memcmp(d, digest, 32) && (key < 0 || key == have))
			return 1;
		snprintf(err, errlen, "%s is the purpose of %s already, with another digest%s", pn, kf->name,
			 key >= 0 && key != have ? " and in another block" : "");
		return -1;
	}
	if (key < 0) {
		for (int k = 0; key < 0 && key_fields(t, k, &kf, &pf); k++) {
			fuse_value d;
			fuse_get(s, kf, d);
			if (zero(d) && fuse_get32(s, pf) == 0 && !fuse_wr_set(t, s, kf->wr) &&
			    !fuse_rd_set(t, s, kf->rd) && !fuse_wr_set(t, s, pf->wr))
				key = k;
		}
		if (key < 0) {
			snprintf(err, errlen, "no key block is free (empty, of purpose USER, neither write- "
				 "nor read-protected): name one with --block");
			return -1;
		}
	} else if (!key_fields(t, key, &kf, &pf)) {
		snprintf(err, errlen, "the part has no key block %d", key);
		return -1;
	}
	key_fields(t, key, &kf, &pf);
	*chosen = key;
	fuse_value v, pv;
	memset(v, 0, sizeof v);
	memcpy(v, digest, 32);
	memset(pv, 0, sizeof pv);
	pv[0] = (uint8_t)want;
	if (fuse_plan_add(p, kf, v, err, errlen) || fuse_plan_add(p, pf, pv, err, errlen) ||
	    plan_bit(t, s, p, "WR_DIS", kf->wr, err, errlen) ||
	    plan_bit(t, s, p, "WR_DIS", pf->wr, err, errlen))
		return -1;
	return 0;
}

int fuse_check(const struct mf_efuse *t, const struct fuse_state *s, const struct fuse_plan *p,
	       void (*refuse)(void *ctx, const char *line), void *ctx)
{
	char line[400], v1[96], v2[96];
	int bad = 0;
	for (uint32_t i = 0; i < p->n; i++) {
		const struct mf_efuse_field *f = p->c[i].f;
		const struct mf_efuse_block *b = &t->blocks[f->block];
		fuse_value old, both;
		fuse_get(s, f, old);
		if (!memcmp(old, p->c[i].v, FUSE_VALUE_BYTES))
			continue;   /* no change */
		const char *why = NULL;
		int wr = fuse_wr_set(t, s, f->wr) ? f->wr : fuse_wr_set(t, s, b->wr) ? b->wr : -1;
		int rd = fuse_rd_set(t, s, f->rd) ? f->rd : fuse_rd_set(t, s, b->rd) ? b->rd : -1;
		for (int k = 0; k < FUSE_VALUE_BYTES; k++)
			both[k] = old[k] | p->c[i].v[k];
		if (wr >= 0) {
			snprintf(line, sizeof line, "%s: write-protected by WR_DIS bit %d: no bit of it can be "
				 "burned", f->name, wr);
			why = line;
		} else if (rd >= 0) {
			snprintf(line, sizeof line, "%s: its block %s is read-protected by RD_DIS bit %d: it "
				 "reads as zeros, and what is burned in it cannot be known", f->name, b->name, rd);
			why = line;
		} else if (memcmp(both, p->c[i].v, FUSE_VALUE_BYTES)) {
			fuse_format(t, f, old, v1, sizeof v1);
			fuse_format(t, f, both, v2, sizeof v2);
			snprintf(line, sizeof line, "%s: the change would take a bit from 1 to 0, and a burned "
				 "bit stays 1 (it is %s; the value would have to be %s)", f->name, v1, v2);
			why = line;
		} else if (b->rs) {
			int empty = 1;
			for (uint32_t k = 0; k < b->words; k++)
				empty &= s->w[f->block][k] == 0;
			if (!empty) {
				snprintf(line, sizeof line, "%s: its block %s is Reed-Solomon coded and written "
					 "already: its check bytes were burned with it, so no bit can be added",
					 f->name, b->name);
				why = line;
			}
		}
		if (why) {
			refuse(ctx, why);
			bad++;
		}
	}
	return bad;
}

void fuse_apply(const struct fuse_state *s, const struct fuse_plan *p, struct fuse_state *after)
{
	*after = *s;
	for (uint32_t i = 0; i < p->n; i++)
		fuse_put(after, p->c[i].f, p->c[i].v);
}

/* The names of what WR_DIS bit wr protects, into buf. */
static void protected_by(const struct mf_efuse *t, int wr, char *buf, size_t n)
{
	size_t k = 0;
	buf[0] = 0;
	for (uint32_t i = 0; i < t->nblocks && k < n; i++)
		if (t->blocks[i].wr == wr)
			k += (size_t)snprintf(buf + k, n - k, "%s%s", k ? ", " : "", t->blocks[i].name);
	for (uint32_t i = 0; i < t->nfields && k < n; i++)
		if (t->fields[i].wr == wr)
			k += (size_t)snprintf(buf + k, n - k, "%s%s", k ? ", " : "", t->fields[i].name);
}

static void consequences(FILE *out, const struct mf_efuse *t, const struct fuse_state *s,
			 const struct fuse_state *a, const struct fuse_plan *p)
{
	char buf[2400];
	int said = 0;
	const struct mf_efuse_field *wd = fuse_field(t, "WR_DIS"), *rdf = fuse_field(t, "RD_DIS");
	for (int b = 0; wd && b < wd->width; b++)
		if (!fuse_wr_set(t, s, b) && fuse_wr_set(t, a, b)) {
			protected_by(t, b, buf, sizeof buf);
			fprintf(out, "  WR_DIS bit %d set: write-protected from then on: %s\n", b,
				buf[0] ? buf : "nothing the table names");
			said++;
		}
	for (int b = 0; rdf && b < rdf->width; b++)
		if (!fuse_rd_set(t, s, b) && fuse_rd_set(t, a, b)) {
			const char *bn = "no block the table names";
			int digest = 0;
			for (uint32_t i = 0; i < t->nblocks; i++)
				if (t->blocks[i].rd == b)
					bn = t->blocks[i].name;
			for (int slot = 0; slot < 3; slot++) {
				const struct mf_efuse_field *kf, *pf;
				int k = digest_key(t, a, slot);
				if (k >= 0 && key_fields(t, k, &kf, &pf) && kf->rd == b)
					digest = 1;
			}
			fprintf(out, "  RD_DIS bit %d set: %s reads as zeros from then on, to software and "
				"to this command%s\n", b, bn, digest ? "; it holds a Secure Boot digest, which "
				"the ROM then reads as zeros: nothing would boot" : "");
			said++;
		}
	const struct mf_efuse_field *sb = fuse_field(t, "SECURE_BOOT_EN");
	if (sb && !fuse_get32(s, sb) && fuse_get32(a, sb)) {
		size_t k = 0;
		buf[0] = 0;
		for (int slot = 0; slot < 3; slot++) {
			char rn[40];
			snprintf(rn, sizeof rn, "SECURE_BOOT_KEY_REVOKE%d", slot);
			const struct mf_efuse_field *rv = fuse_field(t, rn), *kf, *pf;
			int key = digest_key(t, a, slot);
			if (key >= 0 && !(rv && fuse_get32(a, rv)) && key_fields(t, key, &kf, &pf))
				k += (size_t)snprintf(buf + k, sizeof buf - k, "%sslot %d (%s)", k ? ", " : "",
						      slot, kf->name);
		}
		fprintf(out, "  SECURE_BOOT_EN set: the ROM boots only a bootloader signed by a key whose "
			"digest is in an unrevoked slot: %s\n", k ? buf : "there is none, so nothing would "
			"boot");
		fprintf(out, "  SECURE_BOOT_EN set: the bootloader has to verify the application itself, "
			"which vendor/esp32c3/bootloader.bin does not (docs/esp.md §13.7)\n");
		said++;
	}
	for (uint32_t i = 0; i < p->n; i++) {
		const struct mf_efuse_field *f = p->c[i].f, *kf, *pf;
		fuse_value o, n;
		fuse_get(s, f, o);
		fuse_get(a, f, n);
		if (f->kind == MF_EF_PARITY && ones(o) % 2 != ones(n) % 2) {
			fprintf(out, "  %s: an odd number of its bits is set from then on (on)\n", f->name);
			said++;
		}
		for (int k = 0; f->kind == MF_EF_PURPOSE && key_fields(t, k, &kf, &pf); k++) {
			const char *pn = purpose_name(t, n[0]);
			fuse_value d;
			fuse_get(a, kf, d);
			if (pf == f && pn && !strncmp(pn, "SECURE_BOOT_DIGEST", 18) && zero(d)) {
				fprintf(out, "  %s is %s over an empty %s: that slot would accept no key\n",
					f->name, pn, kf->name);
				said++;
			}
			if (pf == f && pn && !strncmp(pn, "SECURE_BOOT_DIGEST", 18) && !zero(d) &&
			    !fuse_wr_set(t, a, kf->wr)) {
				fprintf(out, "  %s holds a Secure Boot digest and stays writable (WR_DIS bit %d "
					"clear): espefuse write-protects it\n", kf->name, kf->wr);
				said++;
			}
			char rn[40];
			snprintf(rn, sizeof rn, "SECURE_BOOT_KEY_REVOKE%s", pn && strlen(pn) == 19 ? pn + 18 : "");
			const struct mf_efuse_field *rv = fuse_field(t, rn);
			if (pf == f && pn && !strncmp(pn, "SECURE_BOOT_DIGEST", 18) && rv && fuse_get32(a, rv)) {
				fprintf(out, "  %s is %s, a slot %s revokes: the ROM ignores it\n", f->name, pn,
					rv->name);
				said++;
			}
			if (pf == f && pn && !strncmp(pn, "SECURE_BOOT_DIGEST", 18) && kf->rd >= 0 &&
			    !fuse_rd_set(t, a, kf->rd)) {
				fprintf(out, "  %s stays readable (RD_DIS bit %d clear), as a digest must\n",
					kf->name, kf->rd);
				said++;
			}
		}
	}
	if (!said)
		fputs("  none beyond the bits\n", out);
}

void fuse_print_plan(FILE *out, const struct mf_efuse *t, const struct fuse_state *before,
		     const struct fuse_plan *p)
{
	struct fuse_state after;
	char v1[96], v2[96];
	int changes = 0;
	fuse_apply(before, p, &after);
	for (uint32_t i = 0; i < p->n; i++) {
		const struct mf_efuse_field *f = p->c[i].f;
		fuse_value o;
		fuse_get(before, f, o);
		fuse_format(t, f, o, v1, sizeof v1);
		fuse_format(t, f, p->c[i].v, v2, sizeof v2);
		if (!memcmp(o, p->c[i].v, FUSE_VALUE_BYTES)) {
			fprintf(out, "  %s: %s already: no change\n", f->name, v1);
			continue;
		}
		changes++;
		fprintf(out, "  %s: block %u bit %u, %u bit%s: %s -> %s\n", f->name, f->block, f->bit,
			f->width, f->width == 1 ? "" : "s", v1, v2);
	}
	if (!changes) {
		fputs("the burn would change nothing\n", out);
		return;
	}
	fputs("the burn would change:\n", out);
	for (uint32_t b = 0; b < t->nblocks; b++)
		for (uint32_t k = 0; k < t->blocks[b].words; k++) {
			uint32_t o = before->w[b][k], n = after.w[b][k];
			if (o != n)
				fprintf(out, "  %-8s word %" PRIu32 "  0x%08" PRIx32 "  %08" PRIx32 " -> %08" PRIx32
					"  sets %08" PRIx32 "\n", t->blocks[b].name, k, t->blocks[b].addr + 4 * k, o,
					n, n & ~o);
		}
	fputs("consequences:\n", out);
	consequences(out, t, before, &after, p);
}

/* ---- the command ------------------------------------------------------------------------ */

static int has_suffix(const char *s, const char *suffix)
{
	size_t n = strlen(s), k = strlen(suffix);
	return n >= k && !strcmp(s + n - k, suffix);
}

static int env_ms(const char *name, int dflt)
{
	const char *s = getenv(name);
	char *end;
	long v = s && *s ? strtol(s, &end, 10) : -1;
	return s && *s && !*end && v > 0 && v <= 600000 ? (int)v : dflt;
}

static void refuse_line(void *ctx, const char *line)
{
	(void)ctx;
	fflush(stdout);
	error_plain("fuse: refused: %s", line);
}

/* The eFuse now: from --from, or read from the board. 0, or the exit code. */
static int fuse_load(const struct opts *o, const struct manifest *m, const struct esp_chip *chip,
		     struct fuse_state *s, char *source, size_t sn)
{
	const struct mf_efuse *t = m->efuse;
	char err[1200];
	if (o->from) {
		static char text[FUSE_DUMP_MAX + 1];
		FILE *f = fopen(o->from, "rb");
		size_t n = f ? fread(text, 1, sizeof text, f) : 0;
		if (f)
			fclose(f);
		if (!f) {
			error_plain("fuse: cannot read '%s'", o->from);
			return EXIT_ERRORS;
		}
		if (n > FUSE_DUMP_MAX) {
			error_plain("fuse: %s: a dump longer than FUSE_DUMP_MAX (%d bytes)", o->from,
				    FUSE_DUMP_MAX);
			return EXIT_ERRORS;
		}
		if (fuse_dump_parse(t, text, n, s, err, sizeof err) != 0) {
			error_plain("fuse: %s: %s", o->from, err);
			return EXIT_ERRORS;
		}
		snprintf(source, sn, "from %s", o->from);
		return EXIT_OK;
	}
	if (!chip) {
		error_plain("fuse: the %s is no part mote can reach through an ESP ROM loader: give --from "
			    "DUMP", m->name);
		return EXIT_USAGE;
	}
	char found[700], why[700];
	const char *port = o->port ? o->port : getenv("MOTE_PORT");
	if (!port || !*port) {
		if (cdc_choose(NULL, found, sizeof found, why, sizeof why) != 1) {
			error_plain("fuse: %s", why);
			return EXIT_USAGE;
		}
		port = found;
	}
	uint32_t addr[MF_MAX_EFUSE_BLOCKS * MF_EFUSE_WORDS], val[MF_MAX_EFUSE_BLOCKS * MF_EFUSE_WORDS];
	uint32_t n = 0;
	for (uint32_t b = 0; b < t->nblocks; b++)
		for (uint32_t k = 0; k < t->blocks[b].words; k++)
			addr[n++] = t->blocks[b].addr + 4 * k;
	const char *tr = getenv("MOTE_ESP_TRACE"), *lines = getenv("MOTE_ESP_LINES");
	struct esp_flash_opts fo = {
		.port = port, .chip = chip,
		.timeout_ms = env_ms("MOTE_ESP_TIMEOUT_MS", ESP_TIMEOUT_MS), .log = stdout,
		.trace = tr && *tr && strcmp(tr, "0") ? stderr : NULL,
		.lines = lines && *lines ? lines : NULL,
	};
	if (esp_read_regs(&fo, addr, n, val, err, sizeof err) != 0) {
		fflush(stdout);
		error_plain("fuse: %s", err);
		return EXIT_ERRORS;
	}
	n = 0;
	memset(s, 0, sizeof *s);
	for (uint32_t b = 0; b < t->nblocks; b++)
		for (uint32_t k = 0; k < t->blocks[b].words; k++)
			s->w[b][k] = val[n++];
	snprintf(source, sn, "read from %s", port);
	return EXIT_OK;
}

static int fuse_run(const struct opts *o, const struct manifest *m, const char **names, int nn)
{
	const struct mf_efuse *t = m->efuse;
	const struct esp_chip *chip = esp_chip_by_name(m->name);
	const char *title = chip ? chip->title : m->name;
	struct fuse_state s;
	char source[1200], err[600];
	if (o->fuse_table) {
		fuse_print_table(stdout, m);
		return EXIT_OK;
	}
	if (o->fuse_read) {
		if (nn) {
			error_plain("fuse: --read takes no field names ('%s'); a dry run is NAME[=VALUE] "
				    "--dry-run", names[0]);
			return EXIT_USAGE;
		}
		int rc = fuse_load(o, m, chip, &s, source, sizeof source);
		if (rc)
			return rc;
		fuse_print_read(stdout, t, &s, title, source);
		if (o->output) {
			FILE *f = fopen(o->output, "w");
			if (!f) {
				error_plain("fuse: cannot write '%s'", o->output);
				return EXIT_ERRORS;
			}
			fuse_dump_write(f, t, &s, title);
			if (fclose(f) != 0) {
				error_plain("fuse: cannot write '%s'", o->output);
				return EXIT_ERRORS;
			}
		}
		return EXIT_OK;
	}
	if (!nn) {
		error_plain("fuse: give --read, --table, or NAME[=VALUE]… --dry-run");
		return EXIT_USAGE;
	}
	if (!o->dry_run) {
		error_plain("fuse: burning an eFuse is not implemented: task 67's third step is deferred "
			    "(docs/esp.md §14.6); --dry-run prints what a burn would change");
		return EXIT_USAGE;
	}
	if (o->output) {
		error_plain("fuse: -o writes the dump of --read; a dry run writes nothing");
		return EXIT_USAGE;
	}
	/* the changes, parsed before anything is read */
	struct fuse_plan plan_s, *plan = &plan_s;
	memset(plan, 0, sizeof *plan);
	int digest_slot[3] = {0, 0, 0}, ndig = 0, bad = 0;
	fuse_value v;
	for (int i = 0; i < nn; i++) {
		char name[96];
		const char *eq = strchr(names[i], '=');
		size_t len = eq ? (size_t)(eq - names[i]) : strlen(names[i]);
		snprintf(name, sizeof name, "%.*s", (int)(len < sizeof name ? len : sizeof name - 1),
			 names[i]);
		if (!strncasecmp(name, "secure_boot_digest", 18) && name[18] >= '0' && name[18] <= '2' &&
		    !name[19]) {
			if (eq) {
				error_plain("fuse: %s takes no value: the digest is --key's", name);
				bad = 1;
			} else if (digest_slot[name[18] - '0']++) {
				error_plain("fuse: %s twice", name);
				bad = 1;
			}
			ndig++;
			continue;
		}
		const struct mf_efuse_field *f = fuse_field(t, name);
		if (!f) {
			error_plain("fuse: the %s's eFuse has no field '%s' (mote fuse --table lists them)",
				    title, name);
			bad = 1;
			continue;
		}
		if (!eq && f->width != 1) {
			error_plain("fuse: %s is %u bits: give %s=VALUE", f->name, f->width, f->name);
			bad = 1;
			continue;
		}
		if (eq ? fuse_parse_value(t, f, eq + 1, v, err, sizeof err) != 0 : (memset(v, 0, sizeof v),
		    v[0] = 1, 0)) {
			error_plain("fuse: %s", err);
			bad = 1;
			continue;
		}
		if (fuse_plan_add(plan, f, v, err, sizeof err) != 0) {
			error_plain("fuse: %s", err);
			bad = 1;
		}
	}
	if (bad || (ndig && !o->key) || (!ndig && (o->key || o->block))) {
		if (!bad)
			error_plain(ndig ? "fuse: secure_boot_digestN takes --key KEY.pem"
				    : "fuse: --key and --block go with secure_boot_digestN");
		return bad ? EXIT_ERRORS : EXIT_USAGE;
	}
	int key = -1;
	if (o->block) {
		int b = fuse_block(t, o->block);
		const struct mf_efuse_field *kf = NULL, *pf;
		for (int k = 0; b >= 0 && key < 0 && key_fields(t, k, &kf, &pf); k++)
			if (kf->block == b)
				key = k;
		if (key < 0) {
			error_plain("fuse: --block %s is no key block", o->block);
				return EXIT_USAGE;
		}
	}
	struct esp_sign_key sk;
	memset(&sk, 0, sizeof sk);
	if (ndig && esp_secure_load_key(o->key, &sk, err, sizeof err) != 0) {
		error_plain("fuse: %s", err);
		return EXIT_ERRORS;
	}
	esp_secure_wipe_key(&sk);   /* the digest is all a dry run takes */
	int rc = fuse_load(o, m, chip, &s, source, sizeof source);
	if (rc) {
		return rc;
	}
	printf("fuse: dry run against the %s's eFuse, %s; nothing is written\n", title, source);
	for (int slot = 0; slot < 3 && !rc; slot++) {
		char dh[65];
		int chosen;
		if (!digest_slot[slot])
			continue;
		for (int i = 0; i < 32; i++)
			snprintf(dh + 2 * i, 3, "%02x", sk.digest[i]);
		int r = fuse_digest_plan(t, &s, slot, sk.digest, key, plan, &chosen, err, sizeof err);
		if (r < 0) {
			fflush(stdout);
			error_plain("fuse: refused: secure_boot_digest%d: %s", slot, err);
			rc = EXIT_ERRORS;
		} else if (r == 1) {
			printf("  secure_boot_digest%d: the digest %s of %s is in BLOCK_KEY%d under "
			       "SECURE_BOOT_DIGEST%d already\n", slot, dh, o->key, chosen, slot);
		} else {
			printf("  secure_boot_digest%d: the digest %s of %s into BLOCK_KEY%d, its purpose "
			       "SECURE_BOOT_DIGEST%d, both write-protected; its read protection stays "
			       "clear\n", slot, dh, o->key, chosen, slot);
		}
	}
	if (!rc && fuse_check(t, &s, plan, refuse_line, NULL))
		rc = EXIT_ERRORS;
	if (!rc)
		fuse_print_plan(stdout, t, &s, plan);
	return rc;
}

int cmd_fuse(const struct opts *o)
{
	struct opts d = *o;
	const char *names[OPTS_MAX_INPUTS];
	int nn = 0;
	d.ninputs = 0;
	for (int i = 0; i < o->ninputs; i++) {
		if (has_suffix(o->inputs[i], ".mt"))
			d.inputs[d.ninputs++] = o->inputs[i];
		else
			names[nn++] = o->inputs[i];
	}
	if (!d.ninputs && !d.target) {
		error_plain("fuse: name the part (--target NAME) or give the program (FILE.mt or a "
			    "project)");
		diag_summary();
		return EXIT_USAGE;
	}
	struct program p;
	int loaded, rc;
	memset(&p, 0, sizeof p);
	d.need_part = 1;
	d.no_lock = 1;
	if (!driver_front_end(&d, &p, &loaded) || !p.manifest) {
		if (!diag_error_count())
			error_plain("fuse: the program names no part (--target NAME)");
		rc = diag_error_count() ? EXIT_ERRORS : EXIT_USAGE;
	} else if (!p.manifest->efuse) {
		error_plain("fuse: the %s's manifest declares no EFUSE_TABLE (docs/manifest.md §29)",
			    p.manifest->name);
		rc = EXIT_USAGE;
	} else {
		rc = fuse_run(o, p.manifest, names, nn);
	}
	fflush(stdout);
	types_reset();
	program_free(&p);
	diag_summary();
	return rc;
}
