#ifndef GYR_SIM_I2C_H
#define GYR_SIM_I2C_H
/* Open-drain I2C bus with pull-ups, standard-mode timing checks,
 * and AHT20 and BMP280 devices (docs/stdlib.md). Each simulator supplies
 * the master drive levels and receives the bus levels and transitions.
 * The bus and devices live in the arena passed to sim_i2c_new(). */
#include "arena.h"
#include <stdint.h>
#include <stdio.h>

#define SIM_I2C_MAX_DEVICES 8        /* devices on the bus */

/* What sim_i2c_lines() saw, as bits of its result. */
enum {
	SIM_I2C_RISE = 1,            /* SCL rose (SDA as it was then: sim_i2c_lines' *sda) */
	SIM_I2C_FALL = 2,            /* SCL fell */
	SIM_I2C_START = 4,           /* SDA fell while SCL was high */
	SIM_I2C_STOP = 8,            /* SDA rose while SCL was high */
};

/* The kinds of mock device. */
enum { SIM_I2C_AHT20, SIM_I2C_BMP280, SIM_I2C__KINDS };

struct sim_i2c;

/* A bus whose pull-ups hold both lines high; times are cycles of a clock
 * of clock_hz. */
struct sim_i2c *sim_i2c_new(arena *a, uint64_t clock_hz);

/* A kind's name as the script and the report write it ("aht20", "bmp280"). */
const char *sim_i2c_kind_name(int kind);

/* Attaches a sensor of the kind at the 7-bit address addr, reading t_mc
 * (milli-degrees Celsius) and rh_m (thousandths of a percent of relative
 * humidity). The BMP280 uses a fixed reference sample. Returns its index, or -1 when SIM_I2C_MAX_DEVICES are
 * attached or a device has that address. */
int sim_i2c_add(struct sim_i2c *b, int kind, uint8_t addr, int32_t t_mc, int32_t rh_m);

/* The device at addr, or -1. */
int sim_i2c_find(const struct sim_i2c *b, uint8_t addr);

/* The kind of the device at index dev. */
int sim_i2c_kind(const struct sim_i2c *b, int dev);

/* What a sensor measures from now on. */
void sim_i2c_set(struct sim_i2c *b, int dev, int32_t t_mc, int32_t rh_m);

/* Its measurements read out to the end (all seven bytes of an AHT20's,
 * the six-byte data burst of a BMP280). */
uint32_t sim_i2c_reads(const struct sim_i2c *b, int dev);

/* At time t the part pulls SDA (SCL) low when sda_low (scl_low), else
 * lets it go. The bus applies the change (SDA before a rising SCL, after
 * a falling one, so that one write that moves both lines makes no
 * condition), lets the devices answer, checks the timing, and returns the
 * SIM_I2C_* bits of what happened, with the lines' levels in *sda and
 * *scl (1 high). */
unsigned sim_i2c_lines(struct sim_i2c *b, uint64_t t, int sda_low, int scl_low, int *sda,
		       int *scl);

/* The report's lines (docs/sim.md §9): the bus on pins sda and scl, and
 * each device. */
void sim_i2c_report(const struct sim_i2c *b, FILE *out, const char *sda, const char *scl);

/* The sensors' CRC-8 (polynomial 0x31, initial value 0xFF) of n bytes. */
uint8_t sim_i2c_crc8(const uint8_t *p, uint32_t n);

#endif
