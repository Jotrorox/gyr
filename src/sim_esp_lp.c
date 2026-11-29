/* sim_esp_lp.c: what keeps running while an ESP part's core sleeps, and
 * the sleep that resets (Phase 3 task 59) — the ESP32-C3's RTC_CNTL with
 * its main timer, deep sleep and wake causes (`esprtc`), and the
 * ESP32-C6's PMU (`c6pmu`), LP_CLKRST's reset cause (`lpclkrst`), the LP
 * timer (`lptimer`), the LP peripherals' interrupt status (`lpperi`) and
 * the LP pins (`lpio`), beside the LP core of the machine. The
 * specification is docs/sim_esp.md §15; the registers are those of each
 * part's regs.gyr (Espressif's SVD), the behaviour the Technical Reference
 * Manuals' as ESP-IDF v5.2.1 drives it. A block whose configuration has
 * the parameter `kept` keeps its state while a core is powered down.
 *
 * Every register is a 32-bit word: an access of another size or at an
 * address that is no multiple of 4 is a bus error. */

#include "sim_cm_impl.h"

#include <inttypes.h>
#include <string.h>

enum { LP_WORDS = 256 };   /* each block's register file: 1 KB */

/* The reset causes the startup and wake_cause read (ESP-IDF's
 * soc/reset_reasons.h, the C3's and the C6's alike): power-on, a software
 * reset of the system, a core's deep sleep. */
enum { CAUSE_POWERON = 1, CAUSE_SW = 3, CAUSE_DEEP_SLEEP = 5 };

static int word(uint32_t off, unsigned size)
{
	return size == 4 && !(off & 3) && off / 4 < LP_WORDS;
}

/* The slow clock's count at time t (docs/sim_esp.md §15: RC_SLOW from
 * power-on, through every reset and sleep). */
static uint64_t slow_count(struct cms_periph *p, uint64_t t)
{
	return simc_muldiv(t, cms_param(p, "hz", 136000), cms_clock(p->s));
}

/* The first time at or after `from` the count reaches `target`. */
static uint64_t slow_time(struct cms_periph *p, uint64_t target)
{
	uint64_t hz = cms_param(p, "hz", 136000), clk = cms_clock(p->s);
	uint64_t t = simc_muldiv(target, clk, hz);
	while (slow_count(p, t) < target)
		t++;
	return t;
}

/* ---- esprtc: the ESP32-C3's RTC_CNTL (§15.1) ------------------------------------------------ */

enum {
	RTC_OPTIONS0 = 0x00, RTC_SLP_TIMER0 = 0x04, RTC_SLP_TIMER1 = 0x08, RTC_TIME_UPDATE = 0x0C,
	RTC_TIME_LOW0 = 0x10, RTC_TIME_HIGH0 = 0x14, RTC_STATE0 = 0x18, RTC_RESET_STATE = 0x38,
	RTC_WAKEUP_STATE = 0x3C, RTC_INT_ENA = 0x40, RTC_INT_RAW = 0x44, RTC_INT_ST = 0x48,
	RTC_INT_CLR = 0x4C, RTC_SLP_REJECT_CONF = 0x68, RTC_DIG_PWC = 0x88, RTC_REJECT_CAUSE = 0xF0,
	RTC_WAKEUP_CAUSE = 0xF8,
	RTC_WAKE_GPIO = 1 << 2, RTC_WAKE_TIMER = 1 << 3,   /* soc/rtc.h's RTC_GPIO_TRIG_EN, RTC_TIMER_TRIG_EN */
	/* INT_RAW's slp_wakeup (0), slp_reject (1) and main_timer (10) */
	RTC_INT_WAKEUP = 1 << 0, RTC_INT_REJECT = 1 << 1, RTC_INT_TIMER = 1 << 10,
};

/* DIG_PWC's dg_wrap_force_pu (20) and dg_wrap_pd_en (31) */
#define RTC_DG_WRAP_FORCE_PU (1u << 20)
#define RTC_DG_WRAP_PD_EN (1u << 31)

/* The registers' values at the RTC domain's reset, as Espressif's SVD
 * (svd/esp32c3.svd, the source of regs.gyr) gives them; the second-stage
 * bootloader leaves these alone (only ESP-IDF's application startup,
 * rtc_init, clears DIG_PWC's and DIG_ISO's forces). DIG_PWC's
 * 0x00555010 has dg_wrap_force_pu and cpu_top_force_pu set: a sleep_en
 * then keeps the digital domain powered, a light sleep. */
static const struct { uint16_t off; uint32_t v; } rtc_resets[] = {
	{0x00, 0x1C00A000}, {0x1C, 0x28140403}, {0x2C, 0x00008000}, {0x34, 0x00C40000},
	{0x38, 0x00003000}, {0x3C, 0x00060000}, {0x70, 0x11583218}, {0x74, 0x00400000},
	{0x78, 0x0AB0BE0A}, {0x7C, 0x00010800}, {0x88, 0x00555010}, {0x8C, 0xAA805080},
};

struct esprtc {
	uint32_t w[LP_WORDS];
	uint8_t inited, armed, asleep, light;
	uint64_t alarm;           /* the main timer's alarm, a slow-clock count */
	uint32_t ena;             /* the wake enables of the sleep in progress */
	uint32_t cause, woke;     /* RESET_STATE's reset cause, SLP_WAKEUP_CAUSE */
	uint32_t raw, rejected;   /* INT_RAW's bits, SLP_REJECT_CAUSE */
	uint32_t sleeps, lights, rejects;
};

static void rtc_reset(struct cms_periph *p)
{
	struct esprtc *r = p->st;
	/* the RTC domain is not reset by the digital system's reset: its
	 * registers and timer go on, and the cause says what happened */
	if (!r->inited) {
		memset(r, 0, sizeof *r);
		r->inited = 1;
		r->cause = CAUSE_POWERON;
		for (size_t k = 0; k < sizeof rtc_resets / sizeof *rtc_resets; k++)
			r->w[rtc_resets[k].off / 4] = rtc_resets[k].v;
	} else {
		r->cause = CAUSE_SW;
		r->woke = 0;
		r->asleep = 0;
	}
}

static int rtc_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct esprtc *r = p->st;
	if (!word(off, size))
		return -1;
	switch (off) {
	case RTC_RESET_STATE: *v = (r->w[off / 4] & ~0x3Fu) | r->cause; break;
	case RTC_WAKEUP_CAUSE: *v = r->woke; break;
	case RTC_REJECT_CAUSE: *v = r->rejected; break;
	case RTC_SLP_TIMER1: *v = r->w[off / 4] & 0xFFFF; break;
	case RTC_INT_RAW: *v = r->raw; break;
	case RTC_INT_ST: *v = r->raw & r->w[RTC_INT_ENA / 4]; break;
	case RTC_INT_CLR: *v = 0; break;
	default: *v = r->w[off / 4]; break;
	}
	return 0;
}

/* The wake sources that are already asking: the RTC timer past its alarm
 * (its main_timer_int_raw not cleared since). */
static uint32_t rtc_pending(struct cms_periph *p)
{
	struct esprtc *r = p->st;
	return (r->raw & RTC_INT_TIMER) || (r->armed && r->alarm <= slow_count(p, cms_now(p->s)))
		? RTC_WAKE_TIMER : 0;
}

/* STATE0's sleep_en (ESP-IDF's rtc_sleep_start, rtc_deep_sleep_start). */
static void rtc_sleep(struct cms_periph *p)
{
	struct esprtc *r = p->st;
	uint32_t pwc = r->w[RTC_DIG_PWC / 4], rej = r->w[RTC_SLP_REJECT_CONF / 4];
	/* the digital domain powers down only when dg_wrap_pd_en asks and
	 * dg_wrap_force_pu does not hold it up (rtc_cntl_reg.h; rtc_init
	 * clears the force) */
	int deep = (pwc & RTC_DG_WRAP_PD_EN) && !(pwc & RTC_DG_WRAP_FORCE_PU);
	r->ena = r->w[RTC_WAKEUP_STATE / 4] >> 15;
	/* a rejection: SLP_REJECT_CONF's deep_slp_reject_en (31) or
	 * light_slp_reject_en (30), and a source of sleep_reject_ena (bits
	 * 12..29) already asking */
	uint32_t asking = rtc_pending(p) & (rej >> 12 & 0x3FFFF);
	if (asking && (rej >> (deep ? 31 : 30) & 1)) {
		r->rejected = asking;
		r->raw |= RTC_INT_REJECT;
		r->rejects++;
		cms_trace_event(p->s, 0, cms_now(p->s), "%s: the sleep is rejected (cause 0x%" PRIx32 ")",
				p->cfg->name, asking);
		return;
	}
	if (!(r->ena & (RTC_WAKE_TIMER | RTC_WAKE_GPIO)))
		cms_fail(p->s, "%s: a %s sleep with no wake source enabled (WAKEUP_STATE 0x%08" PRIx32 "): "
			 "the part would sleep until it is reset", p->cfg->name, deep ? "deep" : "light",
			 r->w[RTC_WAKEUP_STATE / 4]);
	if ((r->ena & RTC_WAKE_TIMER) && (!r->armed || r->alarm <= slow_count(p, cms_now(p->s))))
		cms_fail(p->s, "%s: a %s sleep that the RTC timer wakes, and its alarm is not ahead "
			 "(armed %u, alarm %" PRIu64 ", count %" PRIu64 ")", p->cfg->name, deep ? "deep" : "light",
			 r->armed, r->alarm, slow_count(p, cms_now(p->s)));
	r->asleep = 1;
	r->light = (uint8_t)!deep;
	if (deep) {
		r->sleeps++;
		cms_power_down(p->s, 0, p->cfg->name);
	} else {
		/* DIG_PWC holds the digital domain up (dg_wrap_force_pu, its
		 * reset value): the core's clock stops, its state is kept, and
		 * at the wake it goes on after the store (§15.1) */
		r->lights++;
		cms_core_gate(p->s, 0, p->cfg->name);
	}
}

static int rtc_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct esprtc *r = p->st;
	if (!word(off, size))
		return -1;
	if (off == RTC_INT_CLR) {
		r->raw &= ~v;
		return 0;
	}
	if (off == RTC_INT_RAW || off == RTC_INT_ST)
		return 0;
	r->w[off / 4] = v;
	uint32_t mask = cms_param(p, "reset_mask", 0);
	if (mask && off == cms_param(p, "reset", 0) && (v & mask)) {   /* the software reset (§9) */
		cms_sys_reset(p->s, p->cfg->name);
		return 0;
	}
	if (off == RTC_SLP_TIMER1 && (v & 1u << 16)) {   /* main_timer_alarm_en */
		r->alarm = (uint64_t)(v & 0xFFFF) << 32 | r->w[RTC_SLP_TIMER0 / 4];
		r->armed = 1;
	} else if (off == RTC_TIME_UPDATE && (v & 1u << 31)) {   /* time_update: the count latched */
		uint64_t n = slow_count(p, cms_now(p->s));
		r->w[RTC_TIME_LOW0 / 4] = (uint32_t)n;
		r->w[RTC_TIME_HIGH0 / 4] = (uint32_t)(n >> 32) & 0xFFFF;
	} else if (off == RTC_STATE0 && (v & 1u << 31)) {   /* sleep_en */
		r->w[off / 4] &= ~(1u << 31);
		rtc_sleep(p);
	}
	return 0;
}

static uint64_t rtc_next(struct cms_periph *p)
{
	struct esprtc *r = p->st;
	return r->armed ? slow_time(p, r->alarm) : UINT64_MAX;
}

static void rtc_advance(struct cms_periph *p, uint64_t t)
{
	struct esprtc *r = p->st;
	if (!r->armed || slow_count(p, t) < r->alarm)
		return;
	r->armed = 0;
	r->raw |= RTC_INT_TIMER;   /* main_timer_int_raw */
	if (!r->asleep || !(r->ena & RTC_WAKE_TIMER))
		return;
	r->asleep = 0;
	r->woke = RTC_WAKE_TIMER;
	if (r->light) {
		/* the core goes on where it stopped; INT_RAW says it woke */
		r->raw |= RTC_INT_WAKEUP;
		cms_core_ungate(p->s, 0, "the RTC timer");
	} else {
		r->cause = CAUSE_DEEP_SLEEP;
		cms_power_up(p->s, 0, "the RTC timer");
	}
}

static void rtc_report(struct cms_periph *p, FILE *out)
{
	struct esprtc *r = p->st;
	if (!r->sleeps && !r->lights && !r->rejects)
		return;
	fprintf(out, "%-9s", p->cfg->name);
	if (r->sleeps)
		fprintf(out, " %" PRIu32 " deep sleep%s,", r->sleeps, r->sleeps == 1 ? "" : "s");
	if (r->lights)
		fprintf(out, " %" PRIu32 " light sleep%s (the digital domain held up),", r->lights,
			r->lights == 1 ? "" : "s");
	if (r->rejects)
		fprintf(out, " %" PRIu32 " rejected,", r->rejects);
	fprintf(out, " the RTC timer at %" PRIu64 " counts\n", slow_count(p, cms_now(p->s)));
}

const struct cms_periph_ops cms_esprtc_ops = {
	.kind = "esprtc", .state = sizeof(struct esprtc), .reset = rtc_reset, .read = rtc_read,
	.write = rtc_write, .next = rtc_next, .advance = rtc_advance, .report = rtc_report,
};

/* ---- esptimg: a timer group with the slow clock's calibration (§15.1.1) --------------------- */

/* TIMG's registers that count (timer_group_reg.h): RTCCALICFG (0x68:
 * start_cycling 12, clk_sel 13..14, rdy 15, max 16..30, start 31),
 * RTCCALICFG1 (0x6C: cycling_data_vld 0, value 7..31), RTCCALICFG2 (0x80:
 * timeout 0, timeout_thres 7..31). Every other register keeps what is
 * written (the watchdog, which never bites). */
enum { T_CALI = 0x68, T_CALI1 = 0x6C, T_CALI2 = 0x80, T_RC_FAST_D256 = 17500000 / 256 };

struct esptimg {
	uint32_t w[LP_WORDS];
	uint8_t running, timedout;
	uint64_t done_at;     /* the one-off count's end */
	uint32_t value;       /* its crystal cycles */
	uint32_t counts;
};

/* The clock clk_sel counts: 0 the RTC's slow clock (the esprtc block's
 * `hz`, RC_SLOW, whatever the slow clock source: rtc_time.c), 1 RC_FAST /
 * 256, 2 the 32 kHz crystal (none on the board: 0, a timeout). */
static uint64_t timg_cal_hz(struct cms_periph *p, uint32_t sel)
{
	if (sel == 1)
		return T_RC_FAST_D256;
	if (sel != 0)
		return 0;
	struct cms_periph *rtc = cms_find_periph(p->s, "esprtc", 0);
	return rtc ? cms_param(rtc, "hz", 136000) : 136000;
}

static void timg_reset(struct cms_periph *p)
{
	struct esptimg *t = p->st;
	uint32_t counts = t->counts, value = t->value;
	memset(t, 0, sizeof *t);
	t->counts = counts;   /* the report's, across a power-down */
	t->value = value;
	t->w[T_CALI / 4] = 0x00013000;    /* the SVD's: cycling on, clk_sel 1, max 1 */
	t->w[T_CALI2 / 4] = 0xFFFFFF98;
}

static void timg_catch_up(struct cms_periph *p)
{
	struct esptimg *t = p->st;
	if (t->running && cms_now(p->s) >= t->done_at)
		t->running = 0;
}

static int timg_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct esptimg *t = p->st;
	if (!word(off, size))
		return -1;
	timg_catch_up(p);
	uint32_t cfg = t->w[T_CALI / 4];
	int cycling = cfg >> 12 & 1;
	int rdy = cycling || ((cfg >> 31) && !t->running && !t->timedout);
	switch (off) {
	case T_CALI: *v = (cfg & ~(1u << 15)) | (uint32_t)rdy << 15; break;
	case T_CALI1: *v = (uint32_t)cycling | (rdy && !cycling ? t->value << 7 : 0); break;
	case T_CALI2: *v = (t->w[off / 4] & ~1u) | t->timedout; break;
	default: *v = t->w[off / 4]; break;
	}
	return 0;
}

static int timg_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct esptimg *t = p->st;
	if (!word(off, size))
		return -1;
	uint32_t was = t->w[off / 4];
	t->w[off / 4] = v;
	if (off == T_CALI2 && (v >> 7) == 1)
		t->timedout = 1;   /* a threshold of 1 ends a cycling count at once (rtc_time.c) */
	if (off != T_CALI || !(v >> 31) || (was >> 31))
		return 0;
	/* start 0 -> 1: a one-off count of max slow cycles in crystal cycles */
	uint64_t hz = timg_cal_hz(p, v >> 13 & 3), max = v >> 16 & 0x7FFF;
	uint64_t xtal = cms_param(p, "xtal", 40000000), thres = t->w[T_CALI2 / 4] >> 7;
	t->timedout = 0;
	t->counts++;
	if (!hz || !max || max * xtal / hz > thres) {
		t->timedout = 1;   /* no such clock, or more than the threshold */
		t->running = 0;
		return 0;
	}
	t->value = (uint32_t)(max * xtal / hz);
	t->running = 1;
	t->done_at = cms_now(p->s) + simc_muldiv(max, cms_clock(p->s), hz);
	return 0;
}

static void timg_report(struct cms_periph *p, FILE *out)
{
	struct esptimg *t = p->st;
	if (t->counts)
		fprintf(out, "%-9s %" PRIu32 " slow-clock calibration%s, the last %" PRIu32 " crystal cycles\n",
			p->cfg->name, t->counts, t->counts == 1 ? "" : "s", t->value);
}

const struct cms_periph_ops cms_esptimg_ops = {
	.kind = "esptimg", .state = sizeof(struct esptimg), .reset = timg_reset, .read = timg_read,
	.write = timg_write, .report = timg_report,
};

/* ---- lpclkrst: the ESP32-C6's LP_CLKRST and its reset cause (§15.2) ----------------------- */

enum { CLK_RESET_CAUSE = 0x10 };

struct lpclkrst {
	uint32_t w[LP_WORDS];
	uint8_t inited;
	uint32_t cause;
};

static void clkrst_reset(struct cms_periph *p)
{
	struct lpclkrst *c = p->st;
	if (!c->inited) {
		memset(c, 0, sizeof *c);
		c->inited = 1;
		c->cause = CAUSE_POWERON;
	} else {
		c->cause = CAUSE_SW;
	}
}

static int clkrst_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct lpclkrst *c = p->st;
	if (!word(off, size))
		return -1;
	*v = off == CLK_RESET_CAUSE ? (c->w[off / 4] & ~0x1Fu) | c->cause : c->w[off / 4];
	return 0;
}

static int clkrst_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct lpclkrst *c = p->st;
	if (!word(off, size))
		return -1;
	c->w[off / 4] = v;
	return 0;
}

const struct cms_periph_ops cms_lpclkrst_ops = {
	.kind = "lpclkrst", .state = sizeof(struct lpclkrst), .reset = clkrst_reset, .read = clkrst_read,
	.write = clkrst_write,
};

/* ---- c6pmu: the ESP32-C6's PMU (§15.2) --------------------------------------------------- */

enum {
	PMU_SLP_CNTL0 = 0x120, PMU_SLP_CNTL2 = 0x128, PMU_SLP_STATUS0 = 0x140,
	PMU_LP_CPU_PWR1 = 0x180, PMU_HP_LP_CPU_COMM = 0x184,
};

struct c6pmu {
	uint32_t w[LP_WORDS];
	uint32_t status;          /* SLP_WAKEUP_STATUS0: what woke the HP core last */
	uint32_t ena;             /* the wake enables of the sleep in progress */
	uint8_t asleep;
	uint32_t sleeps, lp_starts, lp_requests;
};

static void pmu_reset(struct cms_periph *p)
{
	memset(p->st, 0, sizeof(struct c6pmu));
}

/* The HP core woken by source bit `bit` of the wake enables, when it is
 * enabled; 1 when it woke. */
static int pmu_wake(struct cms_periph *p, uint32_t bit, const char *by)
{
	struct c6pmu *u = p->st;
	if (!u->asleep || !(u->ena & bit))
		return 0;
	u->asleep = 0;
	u->status = bit;
	struct cms_periph *c = cms_find_periph(p->s, "lpclkrst", 0);
	if (c)
		((struct lpclkrst *)c->st)->cause = CAUSE_DEEP_SLEEP;
	cms_power_up(p->s, 0, by);
	return 1;
}

static int pmu_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct c6pmu *u = p->st;
	if (!word(off, size))
		return -1;
	*v = off == PMU_SLP_STATUS0 ? u->status : off == PMU_SLP_CNTL0 || off == PMU_HP_LP_CPU_COMM ? 0
		: u->w[off / 4];
	return 0;
}

static int pmu_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct c6pmu *u = p->st;
	struct cms *s = p->s;
	if (!word(off, size))
		return -1;
	u->w[off / 4] = v;
	int lp = s->m.lp_core ? s->m.lp_core - 1 : -1;
	if (off == PMU_SLP_CNTL0 && (v & 1u << 31)) {   /* sleep_req: the HP system to sleep */
		if (cms_core(s) != 0) {
			cms_fail(s, "%s: sleep_req from core %d; the HP core asks for its own sleep", p->cfg->name,
				 cms_core(s));
			return 0;
		}
		u->ena = u->w[PMU_SLP_CNTL2 / 4];
		if (!u->ena)
			cms_fail(s, "%s: a sleep with no wake source enabled (SLP_WAKEUP_CNTL2 0): the part would "
				 "sleep until it is reset", p->cfg->name);
		u->asleep = 1;
		u->sleeps++;
		cms_power_down(s, 0, p->cfg->name);
	} else if (off == PMU_HP_LP_CPU_COMM) {
		if ((v & 1u << 31) && lp >= 0 && cms_core_held(s, lp)) {   /* hp_trigger_lp: the LP core starts */
			u->lp_starts++;
			cms_core_start(s, lp, cms_param(p, "entry", 0x50000080), 0);
			cms_trace_event(s, lp, cms_now(s), "started by %s at 0x%08" PRIx32, p->cfg->name,
					cms_param(p, "entry", 0x50000080));
		}
		if (v & 1u << 30) {   /* lp_trigger_hp: the LP core asks for the HP core */
			u->lp_requests++;
			pmu_wake(p, 1u << cms_param(p, "lpcore", 11), "the LP core's request");
		}
	}
	return 0;
}

static void pmu_report(struct cms_periph *p, FILE *out)
{
	struct c6pmu *u = p->st;
	if (u->sleeps || u->lp_starts || u->lp_requests)
		fprintf(out, "%-9s %" PRIu32 " sleep%s of the HP core, the LP core started %" PRIu32 " time%s, "
			"%" PRIu32 " request%s from it\n", p->cfg->name, u->sleeps, u->sleeps == 1 ? "" : "s",
			u->lp_starts, u->lp_starts == 1 ? "" : "s", u->lp_requests, u->lp_requests == 1 ? "" : "s");
}

const struct cms_periph_ops cms_c6pmu_ops = {
	.kind = "c6pmu", .state = sizeof(struct c6pmu), .reset = pmu_reset, .read = pmu_read,
	.write = pmu_write, .report = pmu_report,
};

/* ---- lptimer: the ESP32-C6's LP timer (§15.3) --------------------------------------------- */

enum {
	LT_TAR0_LOW = 0x00, LT_TAR0_HIGH = 0x04, LT_TAR1_LOW = 0x08, LT_TAR1_HIGH = 0x0C, LT_UPDATE = 0x10,
	LT_BUF0_LOW = 0x14, LT_BUF0_HIGH = 0x18, LT_INT_RAW = 0x28, LT_INT_ST = 0x2C, LT_INT_ENA = 0x30,
	LT_INT_CLR = 0x34, LT_LP_INT_RAW = 0x38, LT_LP_INT_ST = 0x3C, LT_LP_INT_ENA = 0x40,
	LT_LP_INT_CLR = 0x44,
};
#define LT_FIRED 0x80000000u   /* soc_wakeup_int (target 0), main_timer_lp_int (target 1) */

struct lptimer {
	uint32_t w[LP_WORDS];
	uint64_t target[2];
	uint8_t armed[2];
	uint32_t raw, lp_raw;     /* target 0's flag, for the HP side; target 1's, for the LP core */
	uint32_t fired[2];
	int irq;
};

static void lt_line(struct cms_periph *p)
{
	struct lptimer *l = p->st;
	cms_irq_level(p->s, l->irq, (l->raw & l->w[LT_INT_ENA / 4]) != 0 ||
		      (l->lp_raw & l->w[LT_LP_INT_ENA / 4]) != 0);
}

static int lt_init(struct cms_periph *p)
{
	struct lptimer *l = p->st;
	uint32_t irq = cms_param(p, "irq", 7);
	if (irq >= CM_MAX_IRQS || !cms_param(p, "hz", 136000)) {
		error_plain("lptimer %s: irq is below %d, hz its slow clock", p->cfg->name, CM_MAX_IRQS);
		return -1;
	}
	l->irq = (int)irq;
	return 0;
}

static void lt_reset(struct cms_periph *p)
{
	struct lptimer *l = p->st;
	int irq = l->irq;
	uint32_t f0 = l->fired[0], f1 = l->fired[1];
	memset(l, 0, sizeof *l);
	l->irq = irq;
	l->fired[0] = f0, l->fired[1] = f1;
	lt_line(p);
}

static uint64_t lt_next(struct cms_periph *p)
{
	struct lptimer *l = p->st;
	uint64_t t = UINT64_MAX;
	for (int k = 0; k < 2; k++)
		if (l->armed[k]) {
			uint64_t at = slow_time(p, l->target[k]);
			if (at < t)
				t = at;
		}
	return t;
}

static void lt_advance(struct cms_periph *p, uint64_t t)
{
	struct lptimer *l = p->st;
	uint64_t n = slow_count(p, t);
	for (int k = 0; k < 2; k++) {
		if (!l->armed[k] || n < l->target[k])
			continue;
		l->armed[k] = 0;   /* one shot: tar_en goes */
		l->fired[k]++;
		if (k == 0) {
			l->raw |= LT_FIRED;
			struct cms_periph *u = cms_find_periph(p->s, "c6pmu", 0);
			if (u)
				pmu_wake(u, 1u << cms_param(u, "lptimer", 4), "the LP timer");
		} else {
			l->lp_raw |= LT_FIRED;
		}
	}
	lt_line(p);
}

static int lt_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct lptimer *l = p->st;
	if (!word(off, size))
		return -1;
	switch (off) {
	case LT_INT_RAW: *v = l->raw; break;
	case LT_INT_ST: *v = l->raw & l->w[LT_INT_ENA / 4]; break;
	case LT_LP_INT_RAW: *v = l->lp_raw; break;
	case LT_LP_INT_ST: *v = l->lp_raw & l->w[LT_LP_INT_ENA / 4]; break;
	case LT_INT_CLR: case LT_LP_INT_CLR: case LT_UPDATE: *v = 0; break;
	case LT_TAR0_HIGH: case LT_TAR1_HIGH: *v = l->w[off / 4] & 0xFFFF; break;
	default: *v = l->w[off / 4]; break;
	}
	return 0;
}

static int lt_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct lptimer *l = p->st;
	if (!word(off, size))
		return -1;
	l->w[off / 4] = v;
	switch (off) {
	case LT_TAR0_HIGH: case LT_TAR1_HIGH: {
		int k = off == LT_TAR1_HIGH;
		if (v & 1u << 31) {   /* main_timer_tar_en */
			l->target[k] = (uint64_t)(v & 0xFFFF) << 32 | l->w[(off - 4) / 4];
			l->armed[k] = 1;
		}
		break;
	}
	case LT_UPDATE:
		if (v & 1u << 28) {   /* main_timer_update: the count into BUF0 */
			uint64_t n = slow_count(p, cms_now(p->s));
			l->w[LT_BUF0_LOW / 4] = (uint32_t)n;
			l->w[LT_BUF0_HIGH / 4] = (uint32_t)(n >> 32) & 0xFFFF;
		}
		break;
	case LT_INT_CLR: l->raw &= ~v; break;
	case LT_LP_INT_CLR: l->lp_raw &= ~v; break;
	default: break;
	}
	lt_advance(p, cms_now(p->s));
	return 0;
}

static void lt_report(struct cms_periph *p, FILE *out)
{
	struct lptimer *l = p->st;
	if (l->fired[0] || l->fired[1])
		fprintf(out, "%-9s target 0 fired %" PRIu32 " time%s, target 1 %" PRIu32 "; at %" PRIu64 " counts\n",
			p->cfg->name, l->fired[0], l->fired[0] == 1 ? "" : "s", l->fired[1],
			slow_count(p, cms_now(p->s)));
}

const struct cms_periph_ops cms_lptimer_ops = {
	.kind = "lptimer", .state = sizeof(struct lptimer), .init = lt_init, .reset = lt_reset,
	.read = lt_read, .write = lt_write, .next = lt_next, .advance = lt_advance, .report = lt_report,
};

/* ---- lpperi: the LP peripherals' interrupt status (§15.4) -------------------------------- */

struct lpperi {
	uint32_t w[LP_WORDS];
};

static void peri_reset(struct cms_periph *p)
{
	memset(p->st, 0, sizeof(struct lpperi));
}

static int peri_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct lpperi *q = p->st;
	struct cms *s = p->s;
	if (!word(off, size))
		return -1;
	if (off == cms_param(p, "status", 0x20) && s->m.lp_core) {
		/* bit k: source lp_src[k] - 1 requests the LP core */
		uint64_t lines = s->irq_line[s->m.lp_core - 1] | s->core[s->m.lp_core - 1].nvic_pend;
		uint32_t b = 0;
		for (int k = 0; k < 32; k++)
			if (s->m.lp_src[k] && (lines >> (s->m.lp_src[k] - 1) & 1))
				b |= 1u << k;
		*v = b;
		return 0;
	}
	*v = q->w[off / 4];
	return 0;
}

static int peri_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct lpperi *q = p->st;
	if (!word(off, size))
		return -1;
	q->w[off / 4] = v;
	return 0;
}

const struct cms_periph_ops cms_lpperi_ops = {
	.kind = "lpperi", .state = sizeof(struct lpperi), .reset = peri_reset, .read = peri_read,
	.write = peri_write,
};

/* ---- lpio: the LP pins (§15.5) ------------------------------------------------------------- */

enum {
	LIO_OUT = 0x00, LIO_OUT_W1TS = 0x04, LIO_OUT_W1TC = 0x08, LIO_ENABLE = 0x0C, LIO_ENABLE_W1TS = 0x10,
	LIO_ENABLE_W1TC = 0x14, LIO_IN = 0x24, LIO_GPIO0 = 0x48, LIO_PINS = 8,
};

struct lpio {
	uint32_t w[LP_WORDS];
	uint32_t out, enable;
};

static void lio_reset(struct cms_periph *p)
{
	memset(p->st, 0, sizeof(struct lpio));
}

/* Does the LP side own pin k: LP_AON_GPIO_MUX's bit k (its address is the
 * parameter `mux`), as ESP-IDF's rtc_gpio_init sets it? */
static int lio_owns(struct cms_periph *p, int k)
{
	uint32_t at = cms_param(p, "mux", 0), v = 0;
	char why[96];
	if (!at || k >= LIO_PINS || cms_bus_access(p->s, 0, at, 4, &v, why, sizeof why) != 0)
		return 0;
	return v >> k & 1;
}

int cms_esp_lp_pin(struct cms *s, int pin, int *out, int *oe)
{
	struct cms_periph *p = cms_find_periph(s, "lpio", 0);
	if (!p || pin >= LIO_PINS || !lio_owns(p, pin))
		return 0;
	struct lpio *l = p->st;
	unsigned fun = l->w[LIO_GPIO0 / 4 + pin] >> 12 & 7;   /* mcu_sel */
	int line;
	if (fun == 1 && cms_esp_i2c_pin(s, pin, &line)) {   /* the LP I2C's line, open drain */
		*out = line, *oe = 1;
		return 2;
	}
	*out = (int)(l->out >> pin & 1), *oe = (int)(l->enable >> pin & 1);
	return 1;
}

static int lio_read(struct cms_periph *p, uint32_t off, unsigned size, uint32_t *v)
{
	struct lpio *l = p->st;
	if (!word(off, size))
		return -1;
	switch (off) {
	case LIO_OUT: *v = l->out; break;
	case LIO_ENABLE: *v = l->enable; break;
	case LIO_IN: {
		uint32_t b = 0;
		for (int k = 0; k < LIO_PINS; k++)
			b |= (uint32_t)(cms_pin_level(p->s, k) == SIMC_Z ? 1 : cms_pin_logic(p->s, k)) << k;
		*v = b;
		break;
	}
	case LIO_OUT_W1TS: case LIO_OUT_W1TC: case LIO_ENABLE_W1TS: case LIO_ENABLE_W1TC: *v = 0; break;
	default: *v = l->w[off / 4]; break;
	}
	return 0;
}

static int lio_write(struct cms_periph *p, uint32_t off, unsigned size, uint32_t v)
{
	struct lpio *l = p->st;
	if (!word(off, size))
		return -1;
	switch (off) {
	case LIO_OUT: l->out = v & 0xFF; break;
	case LIO_OUT_W1TS: l->out |= v & 0xFF; break;
	case LIO_OUT_W1TC: l->out &= ~v; break;
	case LIO_ENABLE: l->enable = v & 0xFF; break;
	case LIO_ENABLE_W1TS: l->enable |= v & 0xFF; break;
	case LIO_ENABLE_W1TC: l->enable &= ~v; break;
	default: l->w[off / 4] = v; break;
	}
	cms_esp_pins(p->s);
	return 0;
}

static void lio_report(struct cms_periph *p, FILE *out)
{
	struct lpio *l = p->st;
	if (l->out || l->enable)
		fprintf(out, "%-9s out 0x%02" PRIx32 ", enable 0x%02" PRIx32 "\n", p->cfg->name, l->out, l->enable);
}

const struct cms_periph_ops cms_lpio_ops = {
	.kind = "lpio", .state = sizeof(struct lpio), .reset = lio_reset, .read = lio_read, .write = lio_write,
	.report = lio_report,
};
