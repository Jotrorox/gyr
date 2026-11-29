/* Asks the device manifests the questions later passes will ask, through
 * the query API rather than a dump:
 *
 *   - on the ATtiny85, PORTB is in sbi/cbi reach and TCCR0A is not (in/out
 *     only); the same holds on the ATmega328P, whose WDTCSR takes lds/sts;
 *   - field positions, widths and access kinds come from the declarations;
 *   - pin change interrupts sense any change but not one edge (so task 18
 *     can reject pcint.enable(btn, edge = falling)), INT0 senses edges;
 *   - memory maps, vectors and pin-to-interrupt mask bits.
 *
 * usage: test_manifest TESTDIR STDDIR   (test/manifest and std) */

#define _XOPEN_SOURCE 700

#include "comptime.h"
#include "manifest.h"
#include "roots.h"
#include "types.h"
#include "check.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static const char *testdir, *stddir;

/* Loads an empty program with --target target and runs every stage up to
 * the manifest pass. Returns the manifest, or NULL if a stage failed. */
static const struct manifest *load(struct program *p, const char *target)
{
	char path[2048], dotted[128];
	const char *files[1] = {path};
	snprintf(path, sizeof path, "%s/ok_portable.gyr", testdir);
	snprintf(dotted, sizeof dotted, "hal.devices.%s", target);
	if (program_load(p, files, 1, stddir) != 0 || p->parse_errors ||
	    !program_add_module(p, dotted))
		return NULL;
	int before = diag_error_count();
	program_resolve(p);
	struct comptime_opts co = {.no_lock = 1};
	struct manifest_opts mo = {.target = target};
	if (diag_error_count() != before || types_check(p, 0, stdout) != 0 ||
	    roots_check(p, 0, stdout) != 0 || comptime_run(p, &co) != 0 ||
	    manifest_check(p, &mo) != 0)
		return NULL;
	return p->manifest;
}

static void done(struct program *p)
{
	types_reset();
	program_free(p);
}

static const struct reg_field *field(const struct mf_reg *r, const char *name)
{
	for (uint32_t i = 0; r && i < r->decl->reg->n; i++)
		if (!strcmp(r->decl->reg->f[i].name, name))
			return &r->decl->reg->f[i];
	return NULL;
}

static void test_attiny85(void)
{
	struct program p;
	const struct manifest *m = load(&p, "attiny85");
	CHECK(m != NULL);
	if (!m) {
		done(&p);
		return;
	}
	CHECK(!strcmp(m->name, "attiny85"));
	CHECK(!strcmp(m->arch, "Avr25"));
	CHECK(m->flash.size == 8192 && m->sram.start == 0x60 && m->sram.size == 512);
	CHECK(m->eeprom.size == 512 && m->reserved == 2);
	CHECK(m->signature[0] == 0x1E && m->signature[1] == 0x93 && m->signature[2] == 0x0B);

	/* The question the backend asks before emitting sbi. */
	const struct mf_reg *portb = manifest_reg(m, "PORTB");
	const struct mf_reg *tccr0a = manifest_reg(m, "TCCR0A");
	CHECK(portb && portb->addr == 0x38 && portb->bit && portb->inout);
	CHECK(tccr0a && tccr0a->addr == 0x4A && !tccr0a->bit && tccr0a->inout);
	CHECK(manifest_reg(m, "TCCR1A") == NULL);  /* not in the Phase 1 manifest */

	const struct reg_field *cs0 = field(manifest_reg(m, "TCCR0B"), "cs0");
	CHECK(cs0 && cs0->lsb == 0 && cs0->width == 3 && cs0->access == RA_RW);
	const struct reg_field *foc0a = field(manifest_reg(m, "TCCR0B"), "foc0a");
	CHECK(foc0a && foc0a->lsb == 7 && foc0a->access == RA_WO);
	const struct reg_field *tov0 = field(manifest_reg(m, "TIFR"), "tov0");
	CHECK(tov0 && tov0->lsb == 1 && tov0->access == RA_W1C);
	const struct reg_field *usidc = field(manifest_reg(m, "USISR"), "usidc");
	CHECK(usidc && usidc->lsb == 4 && usidc->access == RA_RO);
	const struct reg_field *pinb3 = field(manifest_reg(m, "PINB"), "pinb3");
	CHECK(pinb3 && pinb3->lsb == 3 && pinb3->access == RA_W1T);

	/* Edge and level facts. */
	CHECK(manifest_senses(m, "PCINT0", SENSE_CHANGE) == 1);
	CHECK(manifest_senses(m, "PCINT0", SENSE_FALLING) == 0);
	CHECK(manifest_senses(m, "PCINT0", SENSE_RISING) == 0);
	CHECK(manifest_senses(m, "INT0", SENSE_FALLING) == 1);
	CHECK(manifest_senses(m, "INT0", SENSE_LOW) == 1);
	CHECK(manifest_senses(m, "TIMER0_OVF", SENSE_CHANGE) == -1);

	/* PB2 is PCINT2 (mask bit 2) and the only INT0 pin. */
	const struct mf_pin *pb2 = manifest_pin(m, "PB2");
	const struct mf_irq *pc = manifest_irq(m, "PCINT0"), *i0 = manifest_irq(m, "INT0");
	CHECK(pb2 && pb2->port == 'B' && pb2->bit == 2);
	CHECK(pc && pc->npins == 6 && &m->pins[pc->pins[2]] == pb2);
	CHECK(i0 && i0->npins == 1 && &m->pins[i0->pins[0]] == pb2);

	CHECK(m->nvectors == 15 && manifest_vector(m, "RESET") == 0);
	CHECK(manifest_vector(m, "TIMER0_OVF") == 5 && manifest_vector(m, "USI_OVF") == 14);
	done(&p);
}

static void test_atmega328p(void)
{
	struct program p;
	const struct manifest *m = load(&p, "atmega328p");
	CHECK(m != NULL);
	if (!m) {
		done(&p);
		return;
	}
	CHECK(!strcmp(m->arch, "Avr5") && m->flash.size == 32768 && m->sram.start == 0x100);
	const struct mf_reg *portb = manifest_reg(m, "PORTB");
	const struct mf_reg *tccr0a = manifest_reg(m, "TCCR0A");
	const struct mf_reg *wdt = manifest_reg(m, "WDTCSR");
	const struct mf_reg *tcnt1 = manifest_reg(m, "TCNT1");
	CHECK(portb && portb->addr == 0x25 && portb->bit);
	CHECK(tccr0a && tccr0a->addr == 0x44 && !tccr0a->bit && tccr0a->inout);
	CHECK(wdt && wdt->addr == 0x60 && !wdt->bit && !wdt->inout);
	CHECK(tcnt1 && tcnt1->size == 2 && !tcnt1->bit);
	CHECK(manifest_senses(m, "PCINT2", SENSE_FALLING) == 0);
	CHECK(manifest_senses(m, "INT1", SENSE_RISING) == 1);
	const struct mf_irq *pc1 = manifest_irq(m, "PCINT1");
	CHECK(pc1 && pc1->npins == 7 && !strcmp(m->pins[pc1->pins[6]].name, "PC6"));
	CHECK(m->nvectors == 26 && manifest_vector(m, "TIMER0_OVF") == 16);
	done(&p);
}

int main(int argc, char **argv)
{
	if (argc != 3) {
		fprintf(stderr, "usage: test_manifest TESTDIR STDDIR\n");
		return 2;
	}
	testdir = argv[1];
	stddir = argv[2];
	test_attiny85();
	test_atmega328p();
	return CHECK_DONE();
}
