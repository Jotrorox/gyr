/* The region table and its PMSAv8 encoding (docs/security.md §3, §4, §6).
 * The register values are worked out from the ARMv8-M Architecture
 * Reference Manual (ARM DDI 0553, D1.2.112 MPU_RBAR: BASE[31:5], SH[4:3],
 * AP[2:1] with 00 read/write privileged and 10 read-only privileged,
 * XN[0]; D1.2.113 MPU_RLAR: LIMIT[31:5] the last 32-byte block,
 * AttrIndx[3:1], EN[0]), not copied from the implementation. */

#define _POSIX_C_SOURCE 200809L   /* glibc: open_memstream */

#include "check.h"
#include "diag.h"
#include "guard.h"

#include <stdlib.h>
#include <string.h>

/* rv32full's map (docs/security.md §10): 2 MB of flash, 264 KB of SRAM,
 * the peripherals from 0x14000000; a PMP's granule of 32 bytes, the
 * stack's guard 256 bytes. */
static void rv32(struct guard_layout *l)
{
	memset(l, 0, sizeof *l);
	l->part = "rv part";
	l->granule = 32;
	l->stack_guard = 256;
	l->flash_start = 0x10000000;
	l->flash_size = 2u << 20;
	l->ram_start = 0x20000000;
	l->ram_size = 264u << 10;
	l->io_start = 0x14000000;
	l->io_end = 0xE0100000;
	l->statics_end = 0x20000104;   /* the guard: aligned to its 256 bytes, 0x20000200 */
	l->ncores = 1;
	l->cores[0].top = 0x20041f70;
}

/* The RP2350's map: the boot ROM's 32 KB at 0, 4 MB of flash, 520 KB of
 * SRAM, the peripherals up to the private peripheral bus. */
static void rp2350(struct guard_layout *l)
{
	memset(l, 0, sizeof *l);
	l->part = "test part";
	l->granule = 32;
	l->flash_start = 0x10000000;
	l->flash_size = 4u << 20;
	l->rom_start = 0;
	l->rom_size = 32u << 10;
	l->ram_start = 0x20000000;
	l->ram_size = 520u << 10;
	l->io_start = 0x40000000;
	l->io_end = 0xE0000000;
	l->statics_end = 0x20000104;   /* the guard: rounded up to 0x20000120 */
	l->ncores = 1;
	l->cores[0].core = 0;
	l->cores[0].top = 0x20082000;
}

static int errors_of(const struct guard_layout *l, struct guard_table *t)
{
	int before = diag_error_count();
	int n = guard_build(l, t);
	CHECK(diag_error_count() - before == n);
	return n;
}

int main(void)
{
	struct guard_layout l;
	struct guard_table t;
	struct guard_pmsav8 e;

	/* one core: a guard above the statics, flash, ROM, RAM, peripherals */
	rp2350(&l);
	CHECK(errors_of(&l, &t) == 0);
	CHECK(t.n == 5 && t.single);
	CHECK(t.rows[0].kind == GUARD_STACK && t.rows[0].start == 0x20000120 && t.rows[0].end == 0x20000140);
	CHECK(!t.rows[0].r && !t.rows[0].w && !t.rows[0].x);
	CHECK(!strcmp(t.rows[0].name, "guard: main stack"));
	CHECK(t.limit[0] == 0x20000140);
	CHECK(t.rows[1].kind == GUARD_FLASH && t.rows[1].r && !t.rows[1].w && t.rows[1].x);
	CHECK(t.rows[3].kind == GUARD_RAM && t.rows[3].r && t.rows[3].w && !t.rows[3].x);
	/* the first row that holds an address names it */
	CHECK(guard_row_of(&t, 0x2000013F) == 0);
	CHECK(guard_row_of(&t, 0x20000140) == 3);
	CHECK(guard_row_of(&t, 0x60000000) == 4);   /* peripherals */
	CHECK(guard_row_of(&t, 0xE0001000) == 5);   /* outside every row */

	CHECK(guard_encode_pmsav8(&t, 8, &e) == 0);
	CHECK(e.n == 4);
	CHECK(e.mair0 == 0x00000444u);   /* attr 0: normal, non-cacheable (0x44); attr 1: Device-nGnRE (0x04) */
	/* the boot ROM and flash, one region over the gap: read-only, executable */
	CHECK(e.rbar[0] == (0x00000000u | 2u << 1 | 0u));
	CHECK(e.rlar[0] == ((0x10400000u - 32) | 0u << 1 | 1u));
	CHECK(e.row[0] == 2 && e.last[0] == 1);
	/* the RAM below the guard and above it: read/write, execute-never */
	CHECK(e.rbar[1] == (0x20000000u | 0u << 1 | 1u));
	CHECK(e.rlar[1] == ((0x20000120u - 32) | 1u));
	CHECK(e.rbar[2] == (0x20000140u | 1u));
	CHECK(e.rlar[2] == ((0x20082000u - 32) | 1u));
	/* the peripherals: AttrIndx 1 */
	CHECK(e.rbar[3] == (0x40000000u | 1u));
	CHECK(e.rlar[3] == ((0xE0000000u - 32) | 1u << 1 | 1u));
	/* a unit of 3 regions is too small: the error names the limit */
	CHECK(guard_encode_pmsav8(&t, 3, &e) == 1);

	/* two cores, a data stack, code in SRAM: core 0's guard above core
	 * 1's top, core 1's above the statics and .ramtext */
	rp2350(&l);
	l.ramtext_start = 0x20000120;
	l.ramtext_size = 0x40;
	l.statics_end = 0x20000160;
	l.ncores = 2;
	l.cores[1].core = 1;
	l.cores[1].top = 0x20081000;
	l.ndata = 1;
	l.data[0].stack = 0;
	l.data[0].at = 0x20000060;
	CHECK(errors_of(&l, &t) == 0);
	CHECK(!t.single && t.n == 8);
	CHECK(!strcmp(t.rows[0].name, "guard: core 0 stack") && t.rows[0].start == 0x20081000);
	CHECK(!strcmp(t.rows[1].name, "guard: core 1 stack") && t.rows[1].start == 0x20000160);
	CHECK(t.limit[0] == 0x20081020 && t.limit[1] == 0x20000180);
	CHECK(!strcmp(t.rows[2].name, "guard: data stack 0") && t.rows[2].start == 0x20000060);
	CHECK(t.rows[3].kind == GUARD_RAMTEXT && t.rows[3].x && !t.rows[3].w);
	CHECK(guard_encode_pmsav8(&t, 8, &e) == 0);
	CHECK(e.n == 7);
	/* .ramtext: read-only, executable, normal memory */
	CHECK(e.rbar[3] == (0x20000120u | 2u << 1) && e.rlar[3] == ((0x20000160u - 32) | 1u));

	/* the trap word (§6): code 4, kind 3, row 1, ~address beside it */
	char buf[200];
	CHECK(guard_trap_of(&t, 0x4301, ~0x2000017Fu, buf, sizeof buf) == 1);
	CHECK(strstr(buf, "stack overflow in 'guard: core 1 stack' (row 1) at 0x2000017f") != NULL);
	CHECK(guard_trap_of(&t, 0xC104, ~0x10000100u, buf, sizeof buf) == 1);   /* bit 15: the boot's */
	CHECK(strstr(buf, "data access in 'flash'") != NULL);
	CHECK(guard_trap_of(&t, 0x4408, ~0xE0001000u, buf, sizeof buf) == 1);
	CHECK(strstr(buf, "fault outside every region (row 8)") != NULL);
	CHECK(guard_trap_of(&t, 0x3301, ~0x2000017Fu, buf, sizeof buf) == 0);   /* code 3 */
	CHECK(guard_trap_of(&t, 0x4501, ~0x2000017Fu, buf, sizeof buf) == 0);   /* kind 5 */
	CHECK(guard_trap_of(&t, 0x4302, ~0x2000017Fu, buf, sizeof buf) == 0);   /* not the address's row */
	CHECK(guard_trap_of(&t, 0x4123, 0x10000234u, buf, sizeof buf) == 0);    /* a check's bl beside it */

	/* the dump */
	char *text = NULL;
	size_t len = 0;
	FILE *f = open_memstream(&text, &len);
	guard_print(&t, &e, 8, f);
	guard_print(&t, NULL, 8, f);
	fclose(f);
	CHECK(strstr(text, "3 guards of 32 bytes (96 bytes of RAM), 7 of 8 regions") != NULL);
	CHECK(strstr(text, "boot rom .. flash") != NULL);
	CHECK(strstr(text, "limit    core 1: the stack pointer stays at or above 0x20000180") != NULL);
	free(text);

	/* the errors (§3) */
	rp2350(&l);
	l.flash_size = 1000;   /* not on the granule */
	CHECK(errors_of(&l, &t) == 1);
	rp2350(&l);
	l.cores[0].top = 0x20000130;   /* no room under the stack's top */
	CHECK(errors_of(&l, &t) == 1);
	rp2350(&l);
	l.ndata = 1;
	l.data[0].at = 0x20000070;   /* off the granule */
	CHECK(errors_of(&l, &t) == 1);
	rp2350(&l);
	l.ndata = 1;
	l.data[0].at = 0x20000120;   /* the main stack's guard's bytes */
	CHECK(errors_of(&l, &t) == 1);
	rp2350(&l);
	l.granule = 0;
	CHECK(errors_of(&l, &t) == 1);

	/* RISC-V's PMP (§10), the entries worked out from the privileged
	 * specification (§3.7: pmpcfg L 7, A 4:3 with TOR 1, NA4 2, NAPOT 3,
	 * X 2, W 1, R 0; a NAPOT pmpaddr is base/4 with size/8 - 1 below) */
	struct guard_pmp p;
	rv32(&l);
	CHECK(errors_of(&l, &t) == 0);
	CHECK(t.n == 4 && t.rows[0].start == 0x20000200 && t.rows[0].end == 0x20000300);
	CHECK(t.limit[0] == 0x20000300);
	CHECK(guard_encode_pmp(&t, 8, 0, &p) == 0);
	CHECK(p.n == 4);
	CHECK(p.addr[0] == 0x0800009f && p.cfg[0] == 0x98);   /* the guard: 256 bytes, no access */
	CHECK(p.addr[1] == 0x0403ffff && p.cfg[1] == 0x9d);   /* flash: 2 MB, r-x */
	CHECK(p.addr[2] == 0x0800ffff && p.cfg[2] == 0x9b);   /* RAM widened to 512 KB: the rest is the peripherals' */
	CHECK(p.lo[2] == 0x20000000 && p.hi[2] == 0x20080000);
	CHECK(p.addr[3] == 0x1fffffff && p.cfg[3] == 0x9b);   /* the peripherals: everything else */
	CHECK(p.hi[3] == 0x100000000ull);
	CHECK(guard_pmpcfg(&p, 0) == 0x9b9b9d98 && guard_pmpcfg(&p, 1) == 0);
	/* .ramtext of 64 bytes at 0x20000120, inside the RAM's row: not widened */
	rv32(&l);
	l.ramtext_start = 0x20000120;
	l.ramtext_size = 64;
	l.statics_end = 0x20000160;
	CHECK(errors_of(&l, &t) == 0);
	CHECK(t.n == 5 && t.rows[1].kind == GUARD_RAMTEXT);
	CHECK(guard_encode_pmp(&t, 16, 1, &p) == 0);   /* with TOR: a pair */
	CHECK(p.n == 6 && p.addr[1] == 0x08000048 && p.cfg[1] == 0x80);
	CHECK(p.addr[2] == 0x08000058 && p.cfg[2] == 0x8d);
	CHECK(guard_pmpcfg(&p, 0) == 0x9d8d8098);
	CHECK(guard_encode_pmp(&t, 8, 0, &p) == 0);    /* without: 32 at 0x120, 32 at 0x140 */
	CHECK(p.n == 6 && p.addr[1] == 0x0800004b && p.cfg[1] == 0x9d);
	CHECK(p.addr[2] == 0x08000053 && p.cfg[2] == 0x9d);
	f = open_memstream(&text, &len);
	guard_print_pmp(&t, &p, 8, f);
	fclose(f);
	CHECK(strstr(text, "2 guards") == NULL && strstr(text, "1 guard (256 bytes of RAM), 6 of 8 PMP entries") != NULL);
	CHECK(strstr(text, "pmpcfg0 0x9d9d9d98, pmpcfg1 0x00009b9b") != NULL);
	free(text);
	f = open_memstream(&text, &len);
	CHECK(guard_encode_pmp(&t, 16, 1, &p) == 0);
	guard_print_pmp(&t, &p, 16, f);
	fclose(f);
	CHECK(strstr(text, "L OFF") != NULL && strstr(text, "L TOR   r-x") != NULL);
	free(text);
	/* a granule of 4: a data stack's guard of 4 bytes is NA4 */
	rv32(&l);
	l.granule = 4;
	l.ndata = 1;
	l.data[0].at = 0x20000040;
	CHECK(errors_of(&l, &t) == 0);
	CHECK(guard_encode_pmp(&t, 16, 1, &p) == 0);
	CHECK(p.addr[1] == 0x08000010 && p.cfg[1] == 0x90);
	/* too many entries: an error naming the limit */
	rv32(&l);
	int before = diag_error_count();
	CHECK(errors_of(&l, &t) == 0);
	CHECK(guard_encode_pmp(&t, 3, 0, &p) == 1 && diag_error_count() == before + 1);

	return CHECK_DONE();
}
