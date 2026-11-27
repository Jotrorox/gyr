/* Flashing an RP2 part through a CMSIS-DAP probe (docs/flash.md §10.5 -
 * §10.7): the part checked against its manifest's SWD before anything is
 * written, its boot ROM's flash functions found through the ROM's table
 * and called through a trampoline in SRAM, the sectors that differ
 * erased and programmed, everything read back and compared, the part
 * reset to run; and mote flash's programmer cmsis-dap. */

#define _XOPEN_SOURCE 700

#include "dap.h"

#include "diag.h"
#include "driver.h"
#include "resolve.h"
#include "types.h"
#include "uf2.h"

#include <dirent.h>
#include <inttypes.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>

void dap_part_of(const struct manifest *m, struct dap_part *p)
{
	memset(p, 0, sizeof *p);
	snprintf(p->name, sizeof p->name, "%s", m->name);
	p->swd = m->swd;
	p->cpuid = m->cortex.cpuid;
	p->flash_start = m->flash.start;
	p->flash_size = m->flash.size;
	p->family = m->uf2.present ? m->uf2.family : 0;
}

static int ferr(char *err, size_t n, const char *fmt, ...) DIAG_PRINTF(3, 4);
static int ferr(char *err, size_t n, const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	vsnprintf(err, n, fmt, ap);
	va_end(ap);
	return -1;
}

static void say(FILE *log, const char *fmt, ...) DIAG_PRINTF(2, 3);
static void say(FILE *log, const char *fmt, ...)
{
	if (!log)
		return;
	va_list ap;
	va_start(ap, fmt);
	vfprintf(log, fmt, ap);
	va_end(ap);
	fflush(log);
}

static struct dap_target target_of(const struct dap_part *p)
{
	struct dap_target t = {p->swd.dpidr, p->swd.targetsel, p->swd.ap};
	return t;
}

static uint32_t cpu_part(uint32_t cpuid)
{
	return cpuid >> 4 & 0xFFF;
}

/* What the probe found, as a part's identity: "DPIDR 0x…, TARGETID 0x…". */
static void ident(char *out, size_t n, uint32_t dpidr, uint32_t targetid)
{
	if (targetid)
		snprintf(out, n, "DPIDR 0x%08" PRIx32 ", TARGETID 0x%08" PRIx32, dpidr, targetid);
	else
		snprintf(out, n, "DPIDR 0x%08" PRIx32, dpidr);
}

/* Connects as part p expects: 1 when DPIDR and TARGETID are p's, 0 when
 * something else answered (d->dpidr, d->targetid say what), -1 when
 * nothing did (d->err). */
static int connect_as(struct dap *d, const struct dap_part *p)
{
	struct dap_target t = target_of(p);
	d->targetid = 0;
	if (dap_connect(d, &t) != 0)
		return -1;
	if (d->dpidr != p->swd.dpidr)
		return 0;
	return !p->swd.targetid || d->targetid == p->swd.targetid;
}

/* The refusal when the probe finds another part (the plan: "a wrong-part
 * signature refused"), naming both: the known part whose SWD identity
 * answers, tried in turn. */
static int wrong_part(struct dap *d, const struct dap_flash_opts *o, uint32_t dpidr, uint32_t targetid,
		      char *err, size_t errlen)
{
	char got[96], want[96];
	const struct dap_part *p = o->part;
	ident(want, sizeof want, p->swd.dpidr, p->swd.targetid);
	const char *name = NULL;
	if (dpidr) {
		ident(got, sizeof got, dpidr, targetid);
		for (uint32_t k = 0; k < o->nknown && !name; k++)
			if (o->known[k].swd.dpidr == dpidr && (!targetid || o->known[k].swd.targetid == targetid))
				name = o->known[k].name;
	}
	for (uint32_t k = 0; k < o->nknown && !name; k++) {
		const struct dap_part *q = &o->known[k];
		if (!strcmp(q->name, p->name))
			continue;
		int r = connect_as(d, q);
		if (r == 1) {
			name = q->name;
			ident(got, sizeof got, d->dpidr, d->targetid);
		}
	}
	if (!name && !dpidr)
		return -1;   /* nothing answered at all: d->err says so */
	ferr(err, errlen, "the probe finds %s%s (%s), but the image is for the %s (%s); nothing was "
	     "written", name ? "the " : "", name ? name : "a part no manifest names", got, p->name, want);
	return 1;
}

/* ---- the boot ROM ---------------------------------------------------------------------- */

static int read16(struct dap *d, uint32_t addr, uint32_t *v)
{
	uint8_t b[2];
	if (dap_read_mem(d, addr, b, 2) != 0)
		return -1;
	*v = (uint32_t)(b[0] | b[1] << 8);
	return 0;
}

static uint32_t popcount(uint32_t v)
{
	uint32_t n = 0;
	for (; v; v &= v - 1)
		n++;
	return n;
}

#define ROM_TABLE_MAX 512          /* entries looked through */

/* The address of the function code (two letters) in the boot ROM's table
 * (docs/flash.md §10.5): the halfword at SWD.table points at it; its
 * entries are (code, address) halfword pairs, or with SWD.flags (code,
 * flags, a halfword per flag set), the one for SWD.flags taken. 0, or -1
 * with err (d->err when the probe failed). */
static int rom_lookup(struct dap *d, const struct mf_swd *s, const char *code, uint32_t *addr,
		      char *err, size_t errlen)
{
	uint32_t want = (uint32_t)((uint8_t)code[0] | (uint8_t)code[1] << 8), p = 0;
	if (read16(d, s->table, &p) != 0)
		return ferr(err, errlen, "%s", d->err);
	for (int k = 0; k < ROM_TABLE_MAX; k++) {
		uint32_t c = 0, f = 0, v = 0;
		if (read16(d, p, &c) != 0)
			return ferr(err, errlen, "%s", d->err);
		if (c == 0)
			break;
		if (!s->flags) {
			if (read16(d, p + 2, &v) != 0)
				return ferr(err, errlen, "%s", d->err);
			if (c == want) {
				*addr = v;
				return 0;
			}
			p += 4;
			continue;
		}
		if (read16(d, p + 2, &f) != 0)
			return ferr(err, errlen, "%s", d->err);
		uint32_t match = f & s->flags;
		if (c == want && match) {
			uint32_t low = match & (~match + 1);   /* the lowest flag asked for */
			if (read16(d, p + 4 + 2 * popcount(f & (low - 1)), &v) != 0)
				return ferr(err, errlen, "%s", d->err);
			*addr = v;
			return 0;
		}
		p += 4 + 2 * popcount(f);
	}
	return ferr(err, errlen, "the boot ROM's table (at 0x%04" PRIx32 ") has no function '%s'%s", p, code,
		    s->flags ? " for the flags asked" : "");
}

/* blx r7; bkpt #0 */
static const uint8_t trampoline[4] = {0xB8, 0x47, 0x00, 0xBE};

/* Calls the boot ROM function at fn with args in r0..r3: the core, halted,
 * starts at the trampoline with r7 = fn, SP at the scratch's stack, the
 * interrupts masked, and must halt at its bkpt within ms. */
static int rom_call(struct dap *d, const struct mf_swd *s, const char *name, uint32_t fn,
		    const uint32_t *args, int nargs, int ms, char *err, size_t errlen)
{
	for (int k = 0; k < nargs; k++)
		if (dap_reg_write(d, (uint32_t)k, args[k]) != 0)
			return ferr(err, errlen, "%s", d->err);
	if (dap_reg_write(d, 7, fn | 1) != 0 || dap_reg_write(d, 13, s->scratch + DAP_STACK) != 0 ||
	    dap_reg_write(d, 14, s->scratch | 1) != 0 || dap_reg_write(d, 15, s->scratch) != 0 ||
	    dap_reg_write(d, 16, 0x01000000u) != 0 || dap_write32(d, DAP_DFSR, 0x1Fu) != 0 ||
	    dap_run(d, 1) != 0)
		return ferr(err, errlen, "%s", d->err);
	if (dap_wait_halt(d, ms) != 0) {
		dap_halt(d);
		return ferr(err, errlen, "the boot ROM's %s (0x%04" PRIx32 ") did not come back: %s", name, fn,
			    d->err);
	}
	uint32_t pc = 0;
	if (dap_reg_read(d, 15, &pc) != 0)
		return ferr(err, errlen, "%s", d->err);
	if (pc != s->scratch + 2)
		return ferr(err, errlen, "the boot ROM's %s (0x%04" PRIx32 ") stopped at 0x%08" PRIx32 ", not at "
			    "the trampoline's bkpt at 0x%08" PRIx32, name, fn, pc, s->scratch + 2);
	return 0;
}

/* ---- the flash ------------------------------------------------------------------------- */

enum { F_CONNECT, F_EXIT_XIP, F_ERASE, F_PROGRAM, F_FLUSH, F_ENTER_XIP };

struct flasher {
	struct dap *d;
	const struct dap_part *p;
	uint32_t fn[6];
	char *err;
	size_t errlen;
};

static int call(struct flasher *f, int which, const uint32_t *args, int nargs, int ms)
{
	return rom_call(f->d, &f->p->swd, f->p->swd.functions[which], f->fn[which], args, nargs, ms,
			f->err, f->errlen);
}

/* The sectors the blocks touch (in order) and each one's contents: the
 * blocks' bytes, 0xFF elsewhere (erased, as the boot ROM's UF2 copy
 * leaves them). */
struct sectors {
	uint32_t *at;              /* each sector's address */
	uint32_t n;
};

static int sectors_of(const struct dap_part *p, const struct uf2_file *f, arena *a, struct sectors *s,
		      char *err, size_t errlen)
{
	uint32_t sz = p->swd.sector;
	s->at = arena_alloc(a, (f->n + 1) * sizeof *s->at);
	s->n = 0;
	for (uint32_t i = 0; i < f->n; i++) {
		uint32_t addr = f->blocks[i].addr;
		if (addr < p->flash_start || addr + UF2_PAYLOAD > p->flash_start + p->flash_size)
			return ferr(err, errlen, "block %u's address 0x%08" PRIx32 " is outside the %s's flash "
				    "(0x%08" PRIx32 ", %" PRIu32 " bytes)", i, addr, p->name, p->flash_start,
				    p->flash_size);
		uint32_t sec = addr & ~(sz - 1);
		if (!s->n || s->at[s->n - 1] != sec)
			s->at[s->n++] = sec;
	}
	return 0;
}

static void sector_image(const struct dap_part *p, const struct uf2_file *f, uint32_t sec, uint8_t *buf)
{
	uint32_t sz = p->swd.sector;
	memset(buf, 0xFF, sz);
	for (uint32_t i = 0; i < f->n; i++)
		if (f->blocks[i].addr >= sec && f->blocks[i].addr < sec + sz)
			memcpy(buf + (f->blocks[i].addr - sec), f->blocks[i].data, UF2_PAYLOAD);
}

int dap_flash(const struct dap_flash_opts *o, const struct uf2_file *uf, struct dap_flash_stats *st,
	      char *err, size_t errlen)
{
	const struct dap_part *p = o->part;
	const struct mf_swd *s = &p->swd;
	struct dap d;
	memset(st, 0, sizeof *st);
	if ((o->xfer ? dap_open_xfer(&d, o->xfer, o->ctx) : dap_open(&d, o->probe)) != 0)
		return ferr(err, errlen, "%s", d.err);
	say(o->log, "cmsis-dap: %s %s (serial %s, firmware %s, CMSIS-DAP %s) at %s, packets of %" PRIu32
	    " bytes\n", d.vendor, d.product, d.serial[0] ? d.serial : "-", d.fw[0] ? d.fw : "-",
	    d.version[0] ? d.version : "-", o->probe ? o->probe : "(in-process)", d.packet);
	arena a = {0};
	int rc = -1;
	struct flasher fl = {&d, p, {0}, err, errlen};
	struct sectors secs;
	uint32_t cpuid = 0;
	uint8_t magic[9];
	int r = connect_as(&d, p);
	if (r != 1) {
		uint32_t dpidr = r == 0 ? d.dpidr : 0, tid = r == 0 ? d.targetid : 0;
		char first[sizeof d.err];
		memcpy(first, d.err, sizeof first);   /* why the part's own identity failed */
		if (wrong_part(&d, o, dpidr, tid, err, errlen) < 0)
			ferr(err, errlen, "%s", first);
		goto out;
	}
	if (dap_halt(&d) != 0 || dap_read32(&d, DAP_CPUID, &cpuid) != 0 ||
	    dap_read_mem(&d, s->rom_at, magic, s->nmagic + 1) != 0) {
		ferr(err, errlen, "%s", d.err);
		goto out;
	}
	if (cpu_part(cpuid) != cpu_part(p->cpuid) || memcmp(magic, s->magic, s->nmagic)) {
		ferr(err, errlen, "the part answers as the %s's debug port, but its CPUID is 0x%08" PRIx32
		     " (the %s's: 0x%08" PRIx32 ") and its boot ROM's magic %02X %02X %02X (the %s's: %02X "
		     "%02X %02X); nothing was written", p->name, cpuid, p->name, p->cpuid, magic[0], magic[1],
		     magic[2], p->name, s->magic[0], s->magic[1], s->magic[2]);
		goto out;
	}
	say(o->log, "cmsis-dap: the %s (DPIDR 0x%08" PRIx32 ", TARGETID 0x%08" PRIx32 ", CPUID 0x%08" PRIx32
	    ", boot ROM version %u)\n", p->name, d.dpidr, d.targetid, cpuid, magic[s->nmagic]);
	if (dap_reset(&d, 1) != 0) {
		ferr(err, errlen, "%s", d.err);
		goto out;
	}
	uint32_t pc = 0;
	dap_reg_read(&d, 15, &pc);
	say(o->log, "cmsis-dap: reset and halted at its reset vector (pc 0x%08" PRIx32 ")\n", pc);
	/* the functions */
	uint32_t setup_fn[MF_MAX_ROMCALLS];
	for (uint32_t k = 0; k < s->nsetup; k++)
		if (rom_lookup(&d, s, s->setup[k].code, &setup_fn[k], err, errlen) != 0)
			goto out;
	for (int k = 0; k < 6; k++)
		if (rom_lookup(&d, s, s->functions[k], &fl.fn[k], err, errlen) != 0)
			goto out;
	say(o->log, "cmsis-dap: boot ROM functions");
	for (uint32_t k = 0; k < s->nsetup; k++)
		say(o->log, " %s 0x%04" PRIx32, s->setup[k].code, setup_fn[k]);
	for (int k = 0; k < 6; k++)
		say(o->log, " %s 0x%04" PRIx32, s->functions[k], fl.fn[k]);
	say(o->log, "\n");
	if (dap_write_mem(&d, s->scratch, trampoline, sizeof trampoline) != 0) {
		ferr(err, errlen, "%s", d.err);
		goto out;
	}
	for (uint32_t k = 0; k < s->nsetup; k++)
		if (rom_call(&d, s, s->setup[k].code, setup_fn[k], &s->setup[k].arg, 1, DAP_CALL_MS, err,
			     errlen) != 0)
			goto out;
	if (sectors_of(p, uf, &a, &secs, err, errlen) != 0)
		goto out;
	uint32_t sz = s->sector;
	uint8_t *want = arena_alloc(&a, sz), *have = arena_alloc(&a, sz);
	uint8_t *changed = arena_alloc(&a, secs.n + 1);
	/* read what is there through XIP (connect, enter XIP, flush) */
	if (call(&fl, F_CONNECT, NULL, 0, DAP_CALL_MS) != 0 || call(&fl, F_ENTER_XIP, NULL, 0, DAP_CALL_MS) != 0 ||
	    call(&fl, F_FLUSH, NULL, 0, DAP_CALL_MS) != 0)
		goto out;
	st->sectors = secs.n;
	for (uint32_t k = 0; k < secs.n; k++) {
		sector_image(p, uf, secs.at[k], want);
		if (dap_read_mem(&d, secs.at[k], have, sz) != 0) {
			ferr(err, errlen, "%s", d.err);
			goto out;
		}
		changed[k] = memcmp(want, have, sz) != 0;
		st->changed += changed[k];
	}
	say(o->log, "cmsis-dap: %" PRIu32 " sector%s of %" PRIu32 " bytes (0x%08" PRIx32 "..0x%08" PRIx32
	    "): %" PRIu32 " differ%s from the image, %" PRIu32 " already hold%s it\n", secs.n,
	    secs.n == 1 ? "" : "s", sz, secs.at[0], secs.at[secs.n - 1] + sz, st->changed,
	    st->changed == 1 ? "s" : "", secs.n - st->changed, secs.n - st->changed == 1 ? "s" : "");
	if (st->changed) {
		if (call(&fl, F_EXIT_XIP, NULL, 0, DAP_CALL_MS) != 0)
			goto out;
		for (uint32_t k = 0; k < secs.n; k++) {
			if (!changed[k])
				continue;
			uint32_t off = secs.at[k] - p->flash_start;
			uint32_t erase[4] = {off, sz, s->block, s->block_cmd};
			uint32_t prog[3] = {off, s->scratch + DAP_STACK, sz};
			sector_image(p, uf, secs.at[k], want);
			if (call(&fl, F_ERASE, erase, 4, DAP_CALL_MS) != 0 ||
			    dap_write_mem(&d, s->scratch + DAP_STACK, want, sz) != 0 ||
			    call(&fl, F_PROGRAM, prog, 3, DAP_CALL_MS) != 0) {
				if (!err[0])
					ferr(err, errlen, "%s", d.err);
				goto out;
			}
		}
		if (call(&fl, F_FLUSH, NULL, 0, DAP_CALL_MS) != 0 || call(&fl, F_ENTER_XIP, NULL, 0, DAP_CALL_MS) != 0)
			goto out;
		say(o->log, "cmsis-dap: erased and programmed %" PRIu32 " sector%s (%s %s %s %s %s)\n",
		    st->changed, st->changed == 1 ? "" : "s", s->functions[F_EXIT_XIP], s->functions[F_ERASE],
		    s->functions[F_PROGRAM], s->functions[F_FLUSH], s->functions[F_ENTER_XIP]);
	}
	/* verify: every sector read back through XIP and compared */
	for (uint32_t k = 0; k < secs.n; k++) {
		sector_image(p, uf, secs.at[k], want);
		if (dap_read_mem(&d, secs.at[k], have, sz) != 0) {
			ferr(err, errlen, "%s", d.err);
			goto out;
		}
		for (uint32_t i = 0; i < sz; i++)
			if (want[i] != have[i]) {
				ferr(err, errlen, "verify failed at 0x%08" PRIx32 ": wrote 0x%02x, read back 0x%02x",
				     secs.at[k] + i, want[i], have[i]);
				goto out;
			}
		st->bytes += sz;
	}
	say(o->log, "cmsis-dap: verified %" PRIu32 " bytes in %" PRIu32 " sector%s by reading them back\n",
	    st->bytes, secs.n, secs.n == 1 ? "" : "s");
	if (dap_reset(&d, 0) != 0) {
		ferr(err, errlen, "%s", d.err);
		goto out;
	}
	say(o->log, "cmsis-dap: reset: the %s runs the image\n", p->name);
	rc = 0;
out:
	dap_disconnect(&d);
	dap_close(&d);
	arena_free(&a);
	return rc;
}

void dap_flash_plan(const struct dap_flash_opts *o, const struct uf2_file *f, const char *why, FILE *out)
{
	const struct dap_part *p = o->part;
	const struct mf_swd *s = &p->swd;
	arena a = {0};
	struct sectors secs;
	char err[300];
	if (o->probe)
		fprintf(out, "cmsis-dap: would flash through the probe %s\n", o->probe);
	else
		fprintf(out, "cmsis-dap: no probe (%s); with one, it would\n", why);
	fprintf(out, "  connect over SWD");
	if (s->targetsel)
		fprintf(out, " (multidrop TARGETSEL 0x%08" PRIx32 ")", s->targetsel);
	fprintf(out, "; check DPIDR 0x%08" PRIx32 ", TARGETID 0x%08" PRIx32 ", the CPUID part 0x%03" PRIx32
		" and the boot ROM's magic", s->dpidr, s->targetid, cpu_part(p->cpuid));
	for (uint32_t k = 0; k < s->nmagic; k++)
		fprintf(out, " %02X", s->magic[k]);
	fprintf(out, " at 0x%" PRIx32 "\n  halt at the reset vector; call the boot ROM's", s->rom_at);
	for (uint32_t k = 0; k < s->nsetup; k++)
		fprintf(out, " %s(%" PRIu32 ")", s->setup[k].code, s->setup[k].arg);
	fprintf(out, " %s %s %s through a trampoline at 0x%08" PRIx32 "\n", s->functions[F_CONNECT],
		s->functions[F_ENTER_XIP], s->functions[F_FLUSH], s->scratch);
	if (sectors_of(p, f, &a, &secs, err, sizeof err) != 0) {
		fprintf(out, "  (%s)\n", err);
	} else {
		fprintf(out, "  compare %" PRIu32 " sector%s of %" PRIu32 " (0x%08" PRIx32 "..0x%08" PRIx32 ") with "
			"the image; erase and program those that differ (%s %s %s %s %s)\n", secs.n,
			secs.n == 1 ? "" : "s", s->sector, secs.n ? secs.at[0] : 0,
			secs.n ? secs.at[secs.n - 1] + s->sector : 0, s->functions[F_EXIT_XIP],
			s->functions[F_ERASE], s->functions[F_PROGRAM], s->functions[F_FLUSH],
			s->functions[F_ENTER_XIP]);
	}
	fprintf(out, "  read every sector back to verify; reset and run\n");
	arena_free(&a);
}

/* ---- mote flash --programmer cmsis-dap ------------------------------------------------- */

uint32_t dap_known_parts(const struct opts *o, struct dap_part *parts)
{
	const char *std = driver_std_dir(o);
	char dir[4200];
	snprintf(dir, sizeof dir, "%s/hal/devices", std ? std : ".");
	DIR *dp = std ? opendir(dir) : NULL;
	uint32_t n = 0;
	struct dirent *e;
	char names[DAP_MAX_PARTS * 2][32];
	uint32_t nn = 0;
	while (dp && nn < DAP_MAX_PARTS * 2 && (e = readdir(dp)) != NULL)
		if (e->d_name[0] != '.' && strlen(e->d_name) < 32)
			snprintf(names[nn++], 32, "%.31s", e->d_name);
	if (dp)
		closedir(dp);
	/* in name order, so the first part tried is always the same */
	for (uint32_t i = 1; i < nn; i++)
		for (uint32_t j = i; j > 0 && strcmp(names[j - 1], names[j]) > 0; j--) {
			char t[32];
			memcpy(t, names[j], 32);
			memcpy(names[j], names[j - 1], 32);
			memcpy(names[j - 1], t, 32);
		}
	for (uint32_t i = 0; i < nn && n < DAP_MAX_PARTS; i++) {
		struct opts d = *o;
		d.ninputs = 0;
		d.target = names[i];
		d.need_part = 0;
		d.project = NULL;
		struct program p;
		int rc, before = diag_error_count();
		if (driver_front_end(&d, &p, &rc) && p.manifest && p.manifest->swd.present)
			dap_part_of(p.manifest, &parts[n++]);
		types_reset();
		program_free(&p);
		if (diag_error_count() != before)
			break;
	}
	return n;
}

int flash_dap_run(const struct opts *o, const struct dap_part *part, const uint8_t *uf2, size_t n)
{
	arena a = {0};
	struct uf2_file f;
	char err[800], path[512], usb[700], why[700];
	int bad = 0;
	if (!part->swd.present) {
		error_plain("flash: the %s's manifest has no SWD, so a CMSIS-DAP probe cannot flash it",
			    part->name);
		return 1;
	}
	if (uf2_read(&a, uf2, n, &f, err, sizeof err) != 0) {
		error_plain("flash: %s", err);
		arena_free(&a);
		return 1;
	}
	int found = dap_choose(o->probe, path, sizeof path, usb, sizeof usb, why, sizeof why);
	struct dap_part known[DAP_MAX_PARTS];
	struct dap_flash_opts fo = {found == 1 ? path : NULL, part, known, 0, stdout, NULL, NULL};
	if (o->dry_run) {
		if (found < 0) {
			error_plain("flash: %s", why);
			bad = 1;
		} else {
			dap_flash_plan(&fo, &f, why, stdout);
		}
	} else if (found != 1) {
		error_plain("flash: %s", why);
		bad = 1;
	} else {
		fo.nknown = dap_known_parts(o, known);
		struct dap_flash_stats st;
		fflush(stdout);
		if (dap_flash(&fo, &f, &st, err, sizeof err) != 0) {
			error_plain("flash: %s", err);
			bad = 1;
		}
	}
	arena_free(&a);
	fflush(stdout);
	return bad;
}
