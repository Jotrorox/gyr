/* sim_cm_i2c.c: the I2C bus of sim_i2c.c on the pins of the Cortex-M and
 * RV32 simulator's machine, and the script's statements for it — `i2c SDA
 * SCL`, `bmp280 ADDR`, `aht20 ADDR [T RH]`, `at TIME: aht20 ADDR T
 * RH`, `expect aht20 ADDR reads N` — as the AVR simulator has them
 * (docs/sim.md §8.8, §9.1). The specification is docs/sim_esp.md §6.
 *
 * The bus is two open-drain lines with pull-ups on two pins of the
 * machine: a pin is low when the part or the script drives it low, or a
 * device on the bus pulls it low, and high otherwise. cms_pins_update
 * asks cms_i2c_lines for the two levels each time it recomputes the
 * pins. */

#include "sim_cm_impl.h"
#include "sim_i2c.h"

#include <inttypes.h>
#include <stdlib.h>
#include <string.h>

/* The script's kinds beside sim_cm_io.c's own (host_at's ext, host_expect's
 * ext): a sensor's new values, a sensor's read-outs. */
enum { EV_SENSOR = CMS_EV_I2C, X_READS = CMS_X_I2C };

int cms_i2c_lines(struct cms *s, uint64_t t, int *sda, int *scl)
{
	if (!s->bus)
		return 0;
	int a = s->bus_sda, c = s->bus_scl;
	int sda_low = s->pdrive[a] == SIMC_LOW || s->drive[a] == SIMC_LOW;
	int scl_low = s->pdrive[c] == SIMC_LOW || s->drive[c] == SIMC_LOW;
	sim_i2c_lines(s->bus, t, sda_low, scl_low, sda, scl);
	return 1;
}

static int pin_named(const struct cms *s, const struct simc_line *l, uint32_t a, uint32_t b)
{
	for (int p = 0; p < s->m.npins; p++)
		if (simc_tok_is(l, a, b, s->m.pin_names[p]))
			return p;
	return -1;
}

/* A decimal with an optional sign and up to three decimals ("-10.25") in
 * thousandths, within [lo, hi] thousandths; 0, or -1. */
static int parse_milli(const char *t, uint32_t a, uint32_t b, int32_t lo, int32_t hi, int32_t *out)
{
	int neg = a < b && t[a] == '-';
	int64_t v = 0;
	int digits = 0, frac = -1;
	for (uint32_t k = a + (uint32_t)neg; k < b; k++) {
		if (t[k] == '.' && frac < 0) {
			frac = 0;
			continue;
		}
		if (t[k] < '0' || t[k] > '9' || frac == 3 || v > 10000000)
			return -1;
		v = v * 10 + (t[k] - '0');
		digits++;
		if (frac >= 0)
			frac++;
	}
	if (!digits)
		return -1;
	for (int f = frac < 0 ? 0 : frac; f < 3; f++)
		v *= 10;
	if (neg)
		v = -v;
	if (v < lo || v > hi)
		return -1;
	*out = (int32_t)v;
	return 0;
}

static int sensor_kind(const struct simc_line *l, uint32_t a, uint32_t b)
{
	for (int k = 0; k < SIM_I2C__KINDS; k++)
		if (simc_tok_is(l, a, b, sim_i2c_kind_name(k)))
			return k;
	return -1;
}

static int sensor_addr(const struct cms *s, const struct simc_line *l, uint32_t a, uint32_t b,
		       uint8_t *addr, int *dev)
{
	uint64_t v;
	if (simc_parse_num(l->text, a, b, &v) != 0 || v > 0x7F)
		return -1;
	*addr = (uint8_t)v;
	*dev = s->bus ? sim_i2c_find(s->bus, (uint8_t)v) : -1;
	return 0;
}

static int sensor_values(struct simc_line *l, int32_t *t_mc, int32_t *rh_m)
{
	uint32_t a, b;
	return simc_token(l, 1, &a, &b) && parse_milli(l->text, a, b, -50000, 150000, t_mc) == 0 &&
	       simc_token(l, 1, &a, &b) && parse_milli(l->text, a, b, 0, 100000, rh_m) == 0 ? 0 : -1;
}

int cms_i2c_statement(struct cms *s, struct simc_line *l, uint32_t a, uint32_t b, span stmt)
{
	uint32_t c, e;
	if (simc_tok_is(l, a, b, "i2c")) {
		int ps = -1, pc = -1;
		if (!simc_token(l, 1, &c, &e) || (ps = pin_named(s, l, c, e)) < 0 ||
		    !simc_token(l, 1, &c, &e) || (pc = pin_named(s, l, c, e)) < 0 || ps == pc) {
			error_at(stmt, "i2c SDA SCL (two pins of the %s)", s->m.name);
			return -1;
		}
		if (s->bus) {
			error_at(stmt, "an i2c bus is already declared (the simulator models one)");
			return -1;
		}
		s->bus = sim_i2c_new(s->a, s->m.clock_hz);
		s->bus_sda = (uint8_t)ps;
		s->bus_scl = (uint8_t)pc;
		cms_pins_update(s, s->now);
		return 1;
	}
	int kind = sensor_kind(l, a, b);
	if (kind < 0)
		return 0;
	const char *name = sim_i2c_kind_name(kind);
	uint8_t addr;
	int dev;
	int32_t tv = 25000, rv = 50000;
	if (!simc_token(l, 1, &c, &e) || sensor_addr(s, l, c, e, &addr, &dev) != 0) {
		if (kind == SIM_I2C_BMP280)
			error_at(stmt, "bmp280 ADDR (0x76 or 0x77)");
		else
			error_at(stmt, "%s ADDR [T RH] (a 7-bit address; T degrees C, RH %%)", name);
		return -1;
	}
	struct simc_line rest = *l;
	if (kind == SIM_I2C_BMP280) {
		if ((addr != 0x76 && addr != 0x77) || simc_token(&rest, 1, &c, &e)) {
			error_at(stmt, "bmp280 ADDR (0x76 or 0x77)");
			return -1;
		}
	} else if (simc_token(&rest, 1, &c, &e) && sensor_values(l, &tv, &rv) != 0) {
		error_at(stmt, "%s ADDR [T RH] (T from -50 to 150 degrees C, RH from 0 to 100 %%, up to "
			 "three decimals)", name);
		return -1;
	}
	if (!s->bus) {
		error_at(stmt, "%s needs the bus it is on: an 'i2c SDA SCL' statement before it", name);
		return -1;
	}
	if (sim_i2c_add(s->bus, kind, addr, tv, rv) < 0) {
		error_at(stmt, dev >= 0 ? "a device is already attached at 0x%02x"
			 : "too many devices on the bus at 0x%02x (SIM_I2C_MAX_DEVICES = 8)", addr);
		return -1;
	}
	return 1;
}

int cms_i2c_at(struct cms *s, struct simc_line *l, uint32_t a, uint32_t b, span stmt, struct simc_ev *m)
{
	int kind = sensor_kind(l, a, b);
	if (kind < 0)
		return 0;
	const char *name = sim_i2c_kind_name(kind);
	uint8_t addr;
	int dev;
	uint32_t c, e;
	if (kind == SIM_I2C_BMP280) {
		error_at(stmt, "bmp280 uses a fixed reference sample");
		return -1;
	}
	if (!simc_token(l, 1, &c, &e) || sensor_addr(s, l, c, e, &addr, &dev) != 0 ||
	    sensor_values(l, &m->x, &m->y) != 0) {
		error_at(stmt, "at TIME: %s ADDR T RH (T from -50 to 150 degrees C, RH from 0 to 100 %%, up "
			 "to three decimals)", name);
		return -1;
	}
	if (dev < 0 || sim_i2c_kind(s->bus, dev) != kind) {
		error_at(stmt, "no %s is attached at 0x%02x (an %s statement before this one attaches it)",
			 name, addr, name);
		return -1;
	}
	m->ext = EV_SENSOR;
	m->dev = (uint8_t)dev;
	return 1;
}

int cms_i2c_expect(struct cms *s, struct simc_script *sc, struct simc_line *l, uint32_t a, uint32_t b,
		   span stmt)
{
	int kind = sensor_kind(l, a, b);
	if (kind < 0)
		return 0;
	const char *name = sim_i2c_kind_name(kind);
	uint32_t c, e;
	uint8_t addr;
	int dev;
	uint64_t v;
	if (!simc_token(l, 1, &c, &e) || sensor_addr(s, l, c, e, &addr, &dev) != 0 ||
	    !simc_token(l, 1, &c, &e) || !simc_tok_is(l, c, e, "reads") || !simc_token(l, 1, &c, &e) ||
	    simc_parse_num(l->text, c, e, &v) != 0) {
		error_at(stmt, "expect %s ADDR reads N", name);
		return -1;
	}
	if (dev < 0 || sim_i2c_kind(s->bus, dev) != kind) {
		error_at(stmt, "no %s is attached at 0x%02x", name, addr);
		return -1;
	}
	struct simc_expect *x = simc_new_expect(sc, stmt, SIMC_X_EXT);
	if (!x)
		return -1;
	x->ext = X_READS;
	x->addr = (uint32_t)dev;
	x->n = v;
	return 1;
}

void cms_i2c_event(struct cms *s, const struct simc_ev *e)
{
	sim_i2c_set(s->bus, e->dev, e->x, e->y);
	cms_trace_event(s, 0, e->t, "%s %d: %d.%03d C, %d.%03d %%RH (script)",
			sim_i2c_kind_name(sim_i2c_kind(s->bus, e->dev)), e->dev, e->x / 1000,
			abs(e->x % 1000), e->y / 1000, abs(e->y % 1000));
}

void cms_i2c_check(struct cms *s, const struct simc_expect *x)
{
	if (sim_i2c_reads(s->bus, (int)x->addr) != x->n)
		error_at(x->sp, "expectation failed: %" PRIu32 " measurements read out",
			 sim_i2c_reads(s->bus, (int)x->addr));
}

void cms_i2c_report(struct cms *s, FILE *out)
{
	if (s->bus)
		sim_i2c_report(s->bus, out, s->m.pin_names[s->bus_sda], s->m.pin_names[s->bus_scl]);
}
