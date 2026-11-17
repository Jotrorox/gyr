/* The simulator's network device (docs/sim_net.md): its registers (§2),
 * a host on a descriptor in lockstep (§3) with the records written ahead
 * into a socket pair so that one process plays both sides, the host's
 * errors, the end of the stream, and --net's refusals (§4). */

#include "check.h"
#include "diag.h"
#include "sim_cm.h"

#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <unistd.h>

#define NET 0x40000000u

static const char machine[] =
	"version 1\nmachine net-test\narch rv32\nirqs 32\nclock 1000000\nboot 0x10000000\n"
	"region flash 0x10000000 0x1000 rx\nregion sram 0x20000000 0x1000 rwx\n"
	"periph netdev NET 0x40000000 0x100 irq 5 mac 0x01020304\n";

static struct cms *make(arena *a, const char *text)
{
	struct cm_machine m;
	diag_reset();
	uint32_t f = diag_add_file("net.machine", text, (uint32_t)strlen(text));
	if (cm_machine_load(f, &m) != 0)
		return NULL;
	struct cms *s = cms_new(a, &m);
	static const uint8_t loop[4] = {0x6f, 0, 0, 0};   /* j . */
	if (s && (cms_load_bytes(s, 0x10000000, loop, 4) != 0 || cms_reset(s) != 0))
		return NULL;
	return s;
}

static uint32_t rd(struct cms *s, uint32_t off)
{
	char why[160];
	uint32_t v = 0xdeadbeef;
	CHECK(cms_bus_access(s, 0, NET + off, 4, &v, why, sizeof why) == 0);
	return v;
}

static void wr(struct cms *s, uint32_t off, uint32_t v)
{
	char why[160];
	CHECK(cms_bus_access(s, 1, NET + off, 4, &v, why, sizeof why) == 0);
}

static void put(int fd, char type, const uint8_t *b, unsigned n)
{
	uint8_t h[3] = {(uint8_t)type, (uint8_t)(n >> 8), (uint8_t)n};
	CHECK(write(fd, h, 3) == 3);
	if (n)
		CHECK(write(fd, b, n) == (ssize_t)n);
}

static void frame(uint8_t *f, unsigned n, uint8_t seed)
{
	for (unsigned k = 0; k < n; k++)
		f[k] = (uint8_t)(seed + k);
}

static char *report(struct cms *s)
{
	static char buf[4096];
	FILE *out = tmpfile();
	buf[0] = 0;
	if (!out)
		return buf;
	cms_report(s, out);
	rewind(out);
	size_t n = fread(buf, 1, sizeof buf - 1, out);
	buf[n] = 0;
	fclose(out);
	return buf;
}

/* §2: the registers with no host */
static void test_registers(void)
{
	arena a = {0};
	struct cms *s = make(&a, machine);
	CHECK(s != NULL);
	if (!s)
		return;
	CHECK(rd(s, 0x00) == 0x4E455430);
	CHECK(rd(s, 0x28) == (0x02u | 0x00u << 8 | 0x01u << 16 | 0x02u << 24));
	CHECK(rd(s, 0x2C) == (0x03u | 0x04u << 8));
	CHECK(rd(s, 0x08) == 0 && rd(s, 0x0C) == 0 && rd(s, 0x10) == 0 && rd(s, 0x24) == 0);
	wr(s, 0x04, 0xffffffff);
	CHECK(rd(s, 0x04) == 1);
	wr(s, 0x00, 5);                      /* read-only: ignored */
	CHECK(rd(s, 0x00) == 0x4E455430);
	CHECK(rd(s, 0x14) == 0);             /* write-only: reads 0 */
	char why[160];
	uint32_t v = 0;
	CHECK(cms_bus_access(s, 0, NET + 0x04, 2, &v, why, sizeof why) != 0);
	CHECK(cms_bus_access(s, 1, NET + 0x30, 4, &v, why, sizeof why) != 0);
	/* a frame with no host is counted, one too short counted bad */
	wr(s, 0x18, 20);
	for (int k = 0; k < 6; k++)
		wr(s, 0x1C, 0x11111111u * (uint32_t)k);
	wr(s, 0x20, 1);
	wr(s, 0x18, 10);
	wr(s, 0x20, 1);
	wr(s, 0x14, 1);                      /* RXNEXT with nothing waiting */
	const char *r = report(s);
	CHECK(strstr(r, "NET       tx 1 frame (20 bytes), rx 0 frames (0 bytes), 0 dropped, 1 bad\n") != NULL);
	arena_free(&a);
	diag_reset();
}

/* §3: frames both ways, the FIFO's bound, bad lengths, the syncs, Q */
static void test_host(void)
{
	arena a = {0};
	struct cms *s = make(&a, machine);
	int sv[2];
	CHECK(s != NULL && socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
	if (!s)
		return;
	uint8_t f[1600];
	/* sync 1 (time 0): one frame of 60 bytes; sync 2: nothing; sync 3: 17
	 * frames (15 fit beside the first, two dropped) and one of 10 bytes
	 * (bad); sync 4: Q */
	frame(f, 60, 1);
	put(sv[1], 'F', f, 60);
	put(sv[1], 'G', NULL, 0);
	put(sv[1], 'G', NULL, 0);
	for (int k = 0; k < 17; k++) {
		frame(f, 64, (uint8_t)(10 + k));
		put(sv[1], 'F', f, 64);
	}
	put(sv[1], 'F', f, 10);
	put(sv[1], 'G', NULL, 0);
	put(sv[1], 'Q', NULL, 0);
	char spec[32];
	snprintf(spec, sizeof spec, "fd:%d", sv[0]);
	CHECK(cms_net_attach(s, spec) == 0);
	/* the program sends a frame of 14 bytes before the first sync */
	wr(s, 0x18, 14);
	wr(s, 0x1C, 0x04030201);
	wr(s, 0x1C, 0x08070605);
	wr(s, 0x1C, 0x0c0b0a09);
	wr(s, 0x1C, 0xffff0e0d);             /* bytes past TXLEN are dropped */
	wr(s, 0x20, 0);
	CHECK(cms_run(s) == CMS_STOP_UNTIL);
	/* the fourth sync's time: 3 ms, 3000 cycles at 1 MHz */
	CHECK(cms_time(s) >= 3000 && cms_time(s) < 3010);
	/* what the host got: the frame, then four T records at 0, 1, 2, 3 ms */
	uint8_t got[256];
	ssize_t n = read(sv[1], got, sizeof got);
	CHECK(n == 3 + 14 + 4 * 11);
	if (n == 3 + 14 + 4 * 11) {
		CHECK(got[0] == 'F' && got[1] == 0 && got[2] == 14 && got[3] == 1 && got[16] == 14);
		for (int k = 0; k < 4; k++) {
			const uint8_t *t = got + 17 + 11 * k;
			uint64_t ns = 0;
			for (int j = 0; j < 8; j++)
				ns = ns << 8 | t[3 + j];
			CHECK(t[0] == 'T' && t[1] == 0 && t[2] == 8 && ns == 1000000u * (uint64_t)k);
		}
	}
	/* 16 frames wait: the first of 60 bytes, read word by word */
	CHECK(rd(s, 0x08) == (1u | 16u << 8));
	CHECK(rd(s, 0x0C) == 60);
	CHECK(rd(s, 0x10) == 0x04030201 && rd(s, 0x10) == 0x08070605);
	wr(s, 0x14, 1);
	CHECK(rd(s, 0x0C) == 64 && rd(s, 0x10) == 0x0d0c0b0a);
	for (int k = 0; k < 16; k++)
		(void)rd(s, 0x10);              /* past its end: 0 */
	CHECK(rd(s, 0x10) == 0);
	CHECK(rd(s, 0x24) == 2);
	const char *r = report(s);
	CHECK(strstr(r, "NET       tx 1 frame (14 bytes), rx 16 frames (1020 bytes), 2 dropped, 1 bad, "
			"host fd (4 syncs, quit)\n") != NULL);
	close(sv[0]);
	close(sv[1]);
	arena_free(&a);
	diag_reset();
}

/* §3: a record the host must not send, and the end of the stream */
static void test_host_errors(void)
{
	for (int k = 0; k < 3; k++) {
		arena a = {0};
		struct cms *s = make(&a, machine);
		int sv[2];
		CHECK(s != NULL && socketpair(AF_UNIX, SOCK_STREAM, 0, sv) == 0);
		if (!s)
			return;
		uint8_t f[4] = {0};
		if (k == 0)
			put(sv[1], 'T', f, 4);
		else if (k == 1)
			put(sv[1], 'F', f, 4);         /* a frame cut by the end of the stream */
		char spec[32];
		snprintf(spec, sizeof spec, "fd:%d", sv[0]);
		CHECK(cms_net_attach(s, spec) == 0);
		if (k >= 1)
			close(sv[1]);
		int before = diag_error_count();
		enum cms_stop st = cms_run(s);
		if (k == 0) {
			CHECK(st == CMS_STOP_ERROR && diag_error_count() >= before);
			CHECK(strstr(report(s), "host fd (1 sync, refused)") != NULL);
		} else {
			CHECK(st == CMS_STOP_UNTIL && cms_time(s) < 10);
			CHECK(strstr(report(s), "host fd (1 sync, closed)") != NULL);
			/* a frame sent after the host went: counted, not written */
			wr(s, 0x18, 14);
			wr(s, 0x20, 0);
			CHECK(strstr(report(s), "tx 1 frame (14 bytes)") != NULL);
		}
		close(sv[0]);
		if (k == 0)
			close(sv[1]);
		arena_free(&a);
		diag_reset();
	}
}

/* §4 and the spec's refusals */
static void test_attach(void)
{
	arena a = {0};
	struct cms *s = make(&a, machine);
	CHECK(s != NULL);
	if (!s)
		return;
	static const char *const bad[] = {"udp:1", "fd:", "fd:x", "fd:-1", "fd:999", "tap:"};
	for (size_t k = 0; k < sizeof bad / sizeof *bad; k++) {
		int before = diag_error_count();
		CHECK(cms_net_attach(s, bad[k]) != 0);
		CHECK(diag_error_count() > before);
	}
#ifndef __linux__
	int before = diag_error_count();
	CHECK(cms_net_attach(s, "tap:mote62") != 0 && diag_error_count() > before);
#else
	int before = diag_error_count();
	CHECK(cms_net_attach(s, "tap:a-name-longer-than-ifnamsiz") != 0 && diag_error_count() > before);
#endif
	arena_free(&a);
	diag_reset();
	/* a machine with no network device */
	static const char none[] =
		"version 1\nmachine bare\narch rv32\nclock 1000000\nboot 0x10000000\n"
		"region flash 0x10000000 0x1000 rx\n";
	s = make(&a, none);
	CHECK(s != NULL);
	if (s)
		CHECK(cms_net_attach(s, "fd:0") != 0);
	arena_free(&a);
	/* the block's parameters */
	static const char *const params[] = {
		"version 1\nmachine x\narch rv32\nclock 1000000\nboot 0x10000000\n"
		"region flash 0x10000000 0x1000 rx\nperiph netdev NET 0x40000000 0x100 mac 1\n",
		"version 1\nmachine x\narch rv32\nclock 1000000\nboot 0x10000000\n"
		"region flash 0x10000000 0x1000 rx\nperiph netdev NET 0x40000000 0x100 irq 5 speed 1\n",
	};
	for (size_t k = 0; k < 2; k++) {
		struct cm_machine m;
		diag_reset();
		uint32_t f = diag_add_file("net.machine", params[k], (uint32_t)strlen(params[k]));
		CHECK(cm_machine_load(f, &m) == 0);
		int before2 = diag_error_count();
		CHECK(cms_new(&a, &m) == NULL && diag_error_count() > before2);
		arena_free(&a);
	}
	diag_reset();
}

int main(void)
{
	signal(SIGPIPE, SIG_IGN);
	test_registers();
	test_host();
	test_host_errors();
	test_attach();
	return CHECK_DONE();
}
