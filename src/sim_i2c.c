/* Open-drain I2C bus, AHT20 and BMP280 (docs/stdlib.md). */
#include "sim_i2c.h"
#include "diag.h"

#include <inttypes.h>
#include <string.h>

/* The AHT20's commands (Aosong, "AHT20 Product Manual", §5.3-5.4: a
 * command byte and, for the first two, two parameter bytes), its status
 * byte's bits, and its measuring times. */
enum {
	AHT_MEASURE = 0xAC, AHT_INIT = 0xBE, AHT_RESET = 0xBA, AHT_STATUS = 0x71,
	AHT_BUSY = 0x80, AHT_CAL = 0x08, AHT_IDLE = 0x18,
	AHT_MEASURE_NS = 80000000, AHT_INIT_NS = 10000000, AHT_RESET_NS = 20000000,
};

static const char *const kind_names[SIM_I2C__KINDS] = {"aht20", "bmp280"};

/* Standard mode (NXP UM10204, table "Characteristics of the SDA and SCL
 * bus lines"), in nanoseconds. */
enum {
	T_HD_STA, T_LOW, T_HIGH, T_SU_STA, T_SU_DAT, T_SU_STO, T_BUF, T_PERIOD, T__COUNT
};
static const struct {
	const char *name, *what;
	uint32_t ns;
} limits[T__COUNT] = {
	{"t_HD;STA", "from a start to SCL falling", 4000},
	{"t_LOW", "SCL low", 4700},
	{"t_HIGH", "SCL high", 4000},
	{"t_SU;STA", "from SCL rising to a repeated start", 4700},
	{"t_SU;DAT", "from SDA changing to SCL rising", 250},
	{"t_SU;STO", "from SCL rising to a stop", 4000},
	{"t_BUF", "from a stop to the next start", 4700},
	{"1 / f_SCL", "from one SCL rising edge to the next", 10000},
};

/* Where the slave side of the bus is. */
enum { B_IDLE, B_ADDR, B_WRITE, B_READ, B_IGNORE };

struct dev {
	uint8_t kind, addr;
	int32_t t_mc, rh_m;          /* what it measures */
	uint8_t out[7];              /* a measurement, ready to read (AHT20 data from out[1]) */
	uint8_t ready, pos;          /* out holds one not yet read out; the next byte read */
	uint8_t reg;                 /* BMP280 register pointer, retained across START */
	uint8_t got_cmd;             /* this write transaction had its command byte */
	uint8_t cmd[3], ncmd;        /* the AHT20: the bytes this write transaction gave */
	uint8_t rbusy;               /* the AHT20: this read's status said busy */
	uint64_t busy_until;         /* measuring (or resetting) until then */
	uint32_t measurements, reads, busy_reads;
};

struct sim_i2c {
	uint64_t clock_hz;
	uint8_t sda, scl;            /* the lines */
	uint8_t m_sda_low;           /* the part pulls SDA low */
	uint8_t d_sda_low;           /* the addressed device pulls SDA low */
	uint8_t state, bit, shift, rw, clocked, acked;
	int cur;                     /* the addressed device, or -1 */
	struct dev dev[SIM_I2C_MAX_DEVICES];
	uint32_t ndev;
	/* Timing: when each line last moved, and the shortest of each phase. */
	uint8_t in_tx, after_stop, had_rise, sda_moved;
	uint64_t t_rise, t_fall, t_start, t_stop, t_sda, first_fall;
	uint64_t min_high, min_low, min_period;   /* cycles; UINT64_MAX when none */
	uint32_t transactions, nacked, violations;
	uint8_t reported[T__COUNT];
};

uint8_t sim_i2c_crc8(const uint8_t *p, uint32_t n)
{
	uint8_t c = 0xFF;
	for (uint32_t i = 0; i < n; i++) {
		c ^= p[i];
		for (int k = 0; k < 8; k++)
			c = (uint8_t)(c & 0x80 ? (c << 1) ^ 0x31 : c << 1);
	}
	return c;
}

struct sim_i2c *sim_i2c_new(arena *a, uint64_t clock_hz)
{
	struct sim_i2c *b = arena_alloc(a, sizeof *b);
	memset(b, 0, sizeof *b);
	b->clock_hz = clock_hz ? clock_hz : 1;
	b->sda = b->scl = 1;
	b->cur = -1;
	b->min_high = b->min_low = b->min_period = UINT64_MAX;
	return b;
}

int sim_i2c_find(const struct sim_i2c *b, uint8_t addr)
{
	for (uint32_t i = 0; i < b->ndev; i++)
		if (b->dev[i].addr == addr)
			return (int)i;
	return -1;
}

const char *sim_i2c_kind_name(int kind)
{
	return kind >= 0 && kind < SIM_I2C__KINDS ? kind_names[kind] : "?";
}

int sim_i2c_add(struct sim_i2c *b, int kind, uint8_t addr, int32_t t_mc, int32_t rh_m)
{
	if (b->ndev == SIM_I2C_MAX_DEVICES || sim_i2c_find(b, addr) >= 0)
		return -1;
	struct dev *d = &b->dev[b->ndev];
	memset(d, 0, sizeof *d);
	d->kind = (uint8_t)kind;
	d->addr = addr;
	d->t_mc = t_mc;
	d->rh_m = rh_m;
	if (kind == SIM_I2C_AHT20)
		d->out[6] = sim_i2c_crc8((const uint8_t[]){AHT_IDLE, 0, 0, 0, 0, 0}, 6);
	return (int)b->ndev++;
}

int sim_i2c_kind(const struct sim_i2c *b, int dev)
{
	return b->dev[dev].kind;
}

void sim_i2c_set(struct sim_i2c *b, int dev, int32_t t_mc, int32_t rh_m)
{
	b->dev[dev].t_mc = t_mc;
	b->dev[dev].rh_m = rh_m;
}

uint32_t sim_i2c_reads(const struct sim_i2c *b, int dev)
{
	return b->dev[dev].reads;
}

static uint64_t cycles_of(const struct sim_i2c *b, uint64_t ns)
{
	return (ns * b->clock_hz + 999999999u) / 1000000000u;
}

/* ---- the AHT20 (§8.10) ----------------------------------------------------------- */

/* x in thousandths, as the sensor's 20-bit value for -off + range x S / 2^20
 * (rounded, held to 0 .. 2^20 - 1). */
static uint32_t aht20_value(int32_t x, int64_t off, int64_t range)
{
	int64_t v = (int64_t)x + off * 1000;
	if (v <= 0)
		return 0;
	int64_t s = (v * 1048576 + range * 500) / (range * 1000);
	return (uint32_t)(s > 1048575 ? 1048575 : s);
}

static void aht20_measure(struct sim_i2c *b, struct dev *d, uint64_t t)
{
	uint32_t h = aht20_value(d->rh_m, 0, 100), tv = aht20_value(d->t_mc, 50, 200);
	d->out[0] = AHT_IDLE;
	d->out[1] = (uint8_t)(h >> 12);
	d->out[2] = (uint8_t)(h >> 4);
	d->out[3] = (uint8_t)((h & 0x0F) << 4 | tv >> 16);
	d->out[4] = (uint8_t)(tv >> 8);
	d->out[5] = (uint8_t)tv;
	d->out[6] = sim_i2c_crc8(d->out, 6);
	d->ready = 1;
	d->busy_until = t + cycles_of(b, AHT_MEASURE_NS);
	d->measurements++;
}

/* A byte written to the AHT20: 1 to acknowledge it. A command is its byte
 * and, for a measurement (0xAC 0x33 0x00) or an initialisation (0xBE 0x08
 * 0x00), two parameters; it acts on its last byte. */
static int aht20_write(struct sim_i2c *b, struct dev *d, uint8_t v, uint64_t t)
{
	if (d->ncmd == 3)
		return 0;
	d->cmd[d->ncmd++] = v;
	switch (d->ncmd) {
	case 1:
		if (v == AHT_RESET) {
			d->ready = 0;
			d->busy_until = t + cycles_of(b, AHT_RESET_NS);
			d->ncmd = 3;
			return 1;
		}
		if (v == AHT_STATUS) {
			d->ncmd = 3;
			return 1;
		}
		return v == AHT_MEASURE || v == AHT_INIT;
	case 2:
		return d->cmd[0] == AHT_MEASURE ? v == 0x33 : v == 0x08;
	default:
		if (v != 0x00)
			return 0;
		if (d->cmd[0] == AHT_MEASURE)
			aht20_measure(b, d, t);
		else
			d->busy_until = t + cycles_of(b, AHT_INIT_NS);
		return 1;
	}
}

/* The next byte the AHT20 gives: its status, then the measurement's five
 * bytes and its CRC-8, which a busy status turns to 0xFF; past them, 0xFF. */
static uint8_t aht20_read(struct dev *d, uint64_t t)
{
	if (d->pos == 0) {
		d->pos = 1;
		d->rbusy = t < d->busy_until;
		if (d->rbusy)
			d->busy_reads++;
		return (uint8_t)(d->rbusy ? AHT_IDLE | AHT_BUSY : AHT_IDLE);
	}
	if (d->pos >= 7)
		return 0xFF;
	uint8_t v = d->rbusy ? 0xFF : d->out[d->pos];
	if (++d->pos == 7 && !d->rbusy && d->ready) {
		d->ready = 0;
		d->reads++;
	}
	return v;
}

/* BMP280 forced mode, temperature and pressure oversampled once.
 * The factory trim and raw ADC pair are Bosch's reference example
 * (BST-BMP280-DS001, §3.12), in order of increasing register address.
 * Only the forced mode used by the driver is modelled. */
static int bmp280_write(struct sim_i2c *b, struct dev *d, uint8_t v, uint64_t t)
{
	if (!d->got_cmd) {
		d->got_cmd = 1;
		d->reg = v;
		return 1;
	}
	if (d->reg != 0xF4 || v != 0x25 || t < d->busy_until)
		return 0;
	d->busy_until = t + cycles_of(b, 6400000);
	d->measurements++;
	d->ready = 1;
	d->got_cmd = 0;
	return 1;
}

static uint8_t bmp280_read(struct dev *d, uint64_t t)
{
	static const uint8_t trim[] = {
		 0x70, 0x6B, 0x43, 0x67, 0x18, 0xFC, 0x7D, 0x8E,
		 0x43, 0xD6, 0xD0, 0x0B, 0x27, 0x0B, 0x8C, 0x00,
		 0xF9, 0xFF, 0x8C, 0x3C, 0xF8, 0xC6, 0x70, 0x17,
	};
	static const uint8_t sample[] = {0x65, 0x5A, 0xC0, 0x7E, 0xED, 0x00};
	uint8_t r = d->reg++;
	if (r >= 0x88 && r < 0x88 + sizeof trim)
		return trim[r - 0x88];
	if (r == 0xD0)
		return 0x58;
	if (r == 0xF3)
		return t < d->busy_until ? 8 : 0;
	if (r >= 0xF7 && r <= 0xFC) {
		if (!d->measurements || t < d->busy_until)
			return r == 0xF7 || r == 0xFA ? 0x80 : 0;
		if (r == 0xFC && d->ready && d->pos == 5) {
			d->reads++;
			d->ready = 0;
		}
		d->pos++;
		return sample[r - 0xF7];
	}
	return 0;
}

/* Both sensors acknowledge their address during conversion. Start a
 * fresh command or read burst, preserving the BMP280 register pointer. */
static void dev_address(struct dev *d)
{
	d->got_cmd = 0;
	d->ncmd = 0;
	d->pos = 0;
}

static int dev_write(struct sim_i2c *b, struct dev *d, uint8_t v, uint64_t t)
{
	if (d->kind == SIM_I2C_AHT20)
		return aht20_write(b, d, v, t);
	return bmp280_write(b, d, v, t);
}

static uint8_t dev_read(struct dev *d, uint64_t t)
{
	if (d->kind == SIM_I2C_AHT20)
		return aht20_read(d, t);
	return bmp280_read(d, t);
}

/* ---- timing (standard mode) -------------------------------------------------------- */

static void check(struct sim_i2c *b, int k, uint64_t from, uint64_t to)
{
	uint64_t d = to - from;
	uint64_t ns = d * 1000000000u / b->clock_hz;
	if (ns >= limits[k].ns)
		return;
	b->violations++;
	if (b->reported[k])
		return;
	b->reported[k] = 1;
	error_plain("i2c: at cycle %" PRIu64 ", %s took %" PRIu64 " cycles (%" PRIu64 ".%03" PRIu64
		    " us); standard mode needs %s >= %" PRIu32 ".%03" PRIu32 " us", to, limits[k].what,
		    d, ns / 1000, ns % 1000, limits[k].name, limits[k].ns / 1000, limits[k].ns % 1000);
}

/* ---- the protocol ---------------------------------------------------------------- */

static void on_start(struct sim_i2c *b, uint64_t t)
{
	if (b->had_rise && b->in_tx)
		check(b, T_SU_STA, b->t_rise, t);
	else if (b->after_stop)
		check(b, T_BUF, b->t_stop, t);
	b->state = B_ADDR;
	b->bit = 0;
	b->shift = 0;
	b->clocked = 0;
	b->cur = -1;
	b->d_sda_low = 0;
	b->in_tx = 1;
	b->had_rise = 0;
	b->first_fall = 1;
	b->t_start = t;
	b->transactions++;
}

static void on_stop(struct sim_i2c *b, uint64_t t)
{
	if (b->had_rise)
		check(b, T_SU_STO, b->t_rise, t);
	b->state = B_IDLE;
	b->cur = -1;
	b->d_sda_low = 0;
	b->in_tx = 0;
	b->after_stop = 1;
	b->t_stop = t;
}

static void on_rise(struct sim_i2c *b, uint64_t t)
{
	if (b->in_tx && !b->first_fall) {
		check(b, T_LOW, b->t_fall, t);
		if (t - b->t_fall < b->min_low)
			b->min_low = t - b->t_fall;
		if (b->sda_moved)
			check(b, T_SU_DAT, b->t_sda, t);
		if (b->had_rise) {
			check(b, T_PERIOD, b->t_rise, t);
			if (t - b->t_rise < b->min_period)
				b->min_period = t - b->t_rise;
		}
	}
	b->had_rise = 1;
	b->sda_moved = 0;
	b->t_rise = t;
	if (b->state == B_IDLE || b->state == B_IGNORE)
		return;
	b->clocked = 1;
	if (b->bit < 8) {
		if (b->state != B_READ)
			b->shift = (uint8_t)(b->shift << 1 | b->sda);
	} else if (b->state == B_READ) {
		b->acked = !b->sda;   /* the part's answer to the byte it read */
	}
}

static void on_fall(struct sim_i2c *b, uint64_t t)
{
	if (b->in_tx) {
		if (b->first_fall)
			check(b, T_HD_STA, b->t_start, t);
		else {
			check(b, T_HIGH, b->t_rise, t);
			if (t - b->t_rise < b->min_high)
				b->min_high = t - b->t_rise;
		}
	}
	b->first_fall = 0;
	b->t_fall = t;
	if (!b->clocked)
		return;
	b->clocked = 0;
	struct dev *d = b->cur >= 0 ? &b->dev[b->cur] : NULL;
	if (b->bit < 7) {
		b->bit++;
		if (b->state == B_READ)
			b->d_sda_low = !((b->shift >> (7 - b->bit)) & 1);
		return;
	}
	if (b->bit == 7) {   /* the eighth clock: the acknowledge comes next */
		b->bit = 8;
		if (b->state == B_READ) {
			b->d_sda_low = 0;   /* the part answers */
			return;
		}
		int ack = 0;
		if (b->state == B_ADDR) {
			b->rw = b->shift & 1;
			int k = sim_i2c_find(b, (uint8_t)(b->shift >> 1));
			if (k >= 0) {
				dev_address(&b->dev[k]);
				b->cur = k;
				ack = 1;
			}
		} else if (d) {
			ack = dev_write(b, d, b->shift, t);
		}
		b->acked = (uint8_t)ack;
		b->d_sda_low = (uint8_t)ack;
		return;
	}
	/* The acknowledge's clock ended. */
	b->bit = 0;
	b->shift = 0;
	b->d_sda_low = 0;
	if (b->state == B_ADDR) {
		if (!b->acked) {
			b->nacked++;
			b->state = B_IGNORE;
			return;
		}
		b->state = b->rw ? B_READ : B_WRITE;
	} else if (b->state == B_WRITE) {
		if (!b->acked) {
			b->state = B_IGNORE;
			return;
		}
	} else if (b->state == B_READ && !b->acked) {
		b->state = B_IGNORE;
		return;
	}
	if (b->state == B_READ) {
		b->shift = dev_read(&b->dev[b->cur], t);
		b->d_sda_low = !(b->shift & 0x80);
	}
}

/* SDA from what the part and the device pull; a change while SCL is high
 * is a start or a stop. */
static unsigned sda_settle(struct sim_i2c *b, uint64_t t)
{
	int v = !(b->m_sda_low || b->d_sda_low);
	if (v == b->sda)
		return 0;
	b->sda = (uint8_t)v;
	b->t_sda = t;
	b->sda_moved = 1;
	if (!b->scl)
		return 0;
	if (!v) {
		on_start(b, t);
		return SIM_I2C_START;
	}
	on_stop(b, t);
	return SIM_I2C_STOP;
}

unsigned sim_i2c_lines(struct sim_i2c *b, uint64_t t, int sda_low, int scl_low, int *sda,
		       int *scl)
{
	unsigned ev = 0;
	int new_scl = !scl_low;   /* the mock devices never stretch the clock */
	b->m_sda_low = (uint8_t)(sda_low != 0);
	if (new_scl == b->scl) {
		ev |= sda_settle(b, t);
	} else if (new_scl) {
		ev |= sda_settle(b, t);
		b->scl = 1;
		on_rise(b, t);
		ev |= SIM_I2C_RISE;
	} else {
		b->scl = 0;
		on_fall(b, t);
		ev |= SIM_I2C_FALL;
		ev |= sda_settle(b, t);
	}
	*sda = b->sda;
	*scl = b->scl;
	return ev;
}

/* ---- the report ------------------------------------------------------------------- */

static void put_us(const struct sim_i2c *b, FILE *out, uint64_t cycles)
{
	uint64_t ns = cycles * 1000000000u / b->clock_hz;
	fprintf(out, "%" PRIu64 ".%03" PRIu64 " us", ns / 1000, ns % 1000);
}

void sim_i2c_report(const struct sim_i2c *b, FILE *out, const char *sda, const char *scl)
{
	fprintf(out, "i2c       SDA %s, SCL %s: %" PRIu32 " transaction%s, %" PRIu32
		" not acknowledged", sda, scl, b->transactions, b->transactions == 1 ? "" : "s",
		b->nacked);
	if (b->min_period != UINT64_MAX) {
		uint64_t ns = b->min_period * 1000000000u / b->clock_hz;
		uint64_t k10 = ns ? 10000000u / ns : 0;   /* tenths of a kHz */
		fprintf(out, "; SCL at most %" PRIu64 ".%" PRIu64 " kHz (high ", k10 / 10, k10 % 10);
		put_us(b, out, b->min_high);
		fprintf(out, ", low ");
		put_us(b, out, b->min_low);
		fprintf(out, " at least)");
	}
	if (b->violations)
		fprintf(out, ", %" PRIu32 " timing violation%s", b->violations,
			b->violations == 1 ? "" : "s");
	fputc('\n', out);
	for (uint32_t i = 0; i < b->ndev; i++) {
		const struct dev *d = &b->dev[i];
		fprintf(out, "%-10s0x%02x: %" PRIu32 " measurement%s, %" PRIu32 " read out",
			kind_names[d->kind], d->addr, d->measurements, d->measurements == 1 ? "" : "s",
			d->reads);
		if (d->kind == SIM_I2C_AHT20)
			fprintf(out, ", %" PRIu32 " read%s while busy", d->busy_reads,
				d->busy_reads == 1 ? "" : "s");
		fputc('\n', out);
	}
}
