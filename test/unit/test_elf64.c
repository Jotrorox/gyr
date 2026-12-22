/* Unit tests for the 64-bit ELF writer (src/elf64.h, src/elf64.c):
 *  - SysV hash test vectors
 *  - Minimal static AArch64 executable (< 1 KB, 2 phdrs, no data segment, no shdrs)
 *  - Static x86-64 executable with .data + .bss (3 phdrs, page alignment) and BSS-only
 *  - Static executable with debug = 1, symbols and extra DWARF sections
 *  - Dynamic executables (AArch64 & x86-64) with PT_INTERP, DT_NEEDED, GLOB_DAT GOT (no PLT)
 *  - Shared libraries (.so, ET_DYN) with exported symbols, SysV .hash, DT_SONAME, and imports
 *  - Validation / error handling
 *
 * Passing --dump-dir DIR writes the generated ELF files to DIR so external tools
 * such as llvm-readelf can inspect them. */

#include "check.h"
#include "elf64.h"

#include <stdio.h>
#include <string.h>

static const char *dump_dir;

static uint16_t rd16(const uint8_t *p)
{
	return (uint16_t)((uint16_t)p[0] | ((uint16_t)p[1] << 8));
}

static uint32_t rd32(const uint8_t *p)
{
	return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) |
	       ((uint32_t)p[3] << 24);
}

static uint64_t rd64(const uint8_t *p)
{
	return (uint64_t)rd32(p) | ((uint64_t)rd32(p + 4) << 32);
}

static void maybe_dump(const char *name, const struct elf64_buf *buf)
{
	if (!dump_dir)
		return;
	char path[512];
	int n = snprintf(path, sizeof path, "%s/%s", dump_dir, name);
	CHECK(n > 0 && (size_t)n < sizeof path);
	FILE *fp = fopen(path, "wb");
	CHECK(fp != NULL);
	if (fp) {
		CHECK(elf64_write_fp(buf, fp) == 0);
		CHECK(fclose(fp) == 0);
	}
}

/* Looks up a symbol name in a raw SysV .hash + .dynsym + .dynstr trio.
 * Returns the dynsym index (> 0) if found, or 0 if absent. */
static uint32_t sysv_hash_lookup(const uint8_t *hash_sec, const uint8_t *dynsym_sec,
				 const uint8_t *dynstr_sec, uint64_t dynstr_sz, const char *name)
{
	uint32_t nbuckets = rd32(hash_sec + 0);
	uint32_t nchains = rd32(hash_sec + 4);
	if (nbuckets == 0)
		return 0;
	const uint8_t *buckets = hash_sec + 8;
	const uint8_t *chains = buckets + (size_t)nbuckets * 4;
	uint32_t h = elf64_sysv_hash(name);
	uint32_t idx = rd32(buckets + (size_t)(h % nbuckets) * 4);
	uint32_t steps = 0;
	while (idx != 0 && steps < nchains) {
		CHECK(idx < nchains);
		uint32_t st_name = rd32(dynsym_sec + (size_t)idx * 24);
		CHECK(st_name < dynstr_sz);
		if (st_name < dynstr_sz && strcmp((const char *)(dynstr_sec + st_name), name) == 0)
			return idx;
		idx = rd32(chains + (size_t)idx * 4);
		steps++;
	}
	return 0;
}

/* Finds a section header by name in a parsed ELF64 buffer. Returns offset into
 * buf->bytes of the Elf64_Shdr, or 0 if not found. */
static uint64_t find_shdr(const struct elf64_buf *buf, const char *want, uint16_t *out_idx)
{
	uint64_t shoff = rd64(buf->bytes + 40);
	uint16_t shentsize = rd16(buf->bytes + 58);
	uint16_t shnum = rd16(buf->bytes + 60);
	uint16_t shstrndx = rd16(buf->bytes + 62);
	if (shoff == 0 || shnum == 0 || shstrndx >= shnum || shentsize != 64)
		return 0;
	const uint8_t *str_sh = buf->bytes + shoff + (size_t)shstrndx * 64;
	uint64_t str_off = rd64(str_sh + 24);
	uint64_t str_sz = rd64(str_sh + 32);
	for (uint16_t i = 0; i < shnum; i++) {
		uint64_t pos = shoff + (uint64_t)i * 64;
		uint32_t noff = rd32(buf->bytes + pos);
		if (noff < str_sz && strcmp((const char *)(buf->bytes + str_off + noff), want) == 0) {
			if (out_idx)
				*out_idx = i;
			return pos;
		}
	}
	return 0;
}

static void test_sysv_hash(void)
{
	/* Standard ELF SysV hash vectors. */
	CHECK(elf64_sysv_hash("") == 0x00000000u);
	CHECK(elf64_sysv_hash("printf") == 0x077905a6u);
	CHECK(elf64_sysv_hash("exit") == 0x0006cf04u);
	CHECK(elf64_sysv_hash("puts") == 0x00077cb3u);
	/* Long name exercising the high-nibble fold (g = h & 0xf0000000). */
	CHECK(elf64_sysv_hash("vkCreateInstance") == 0x0d1522f5u);
}

static void test_static_aarch64_minimal(void)
{
	arena a = {0};

	/* Minimal AArch64 Linux exit(0) + write(1, msg, 14) stub (44 bytes). */
	static const uint8_t text[44] = {
		0x20, 0x00, 0x80, 0xd2, /* mov x0, #1 */
		0x01, 0x00, 0x00, 0x10, /* adr x1, . (placeholder) */
		0xc2, 0x01, 0x80, 0xd2, /* mov x2, #14 */
		0x08, 0x08, 0x80, 0xd2, /* mov x8, #64 (__NR_write) */
		0x01, 0x00, 0x00, 0xd4, /* svc #0 */
		0x00, 0x00, 0x80, 0xd2, /* mov x0, #0 */
		0xa8, 0x0b, 0x80, 0xd2, /* mov x8, #93 (__NR_exit) */
		0x01, 0x00, 0x00, 0xd4, /* svc #0 */
		0xc0, 0x03, 0x5f, 0xd6, /* ret */
		0x1f, 0x20, 0x03, 0xd5, /* nop */
		0x1f, 0x20, 0x03, 0xd5, /* nop */
	};
	static const uint8_t rodata[15] = "Hello, world!\n";
	const uint64_t rodata_len = 14;

	struct elf64_image img;
	memset(&img, 0, sizeof img);
	img.machine = EM_AARCH64;
	img.text_size = sizeof text;
	img.rodata_size = rodata_len;

	/* Query layout before providing text/rodata bytes. */
	struct elf64_layout lay;
	CHECK(elf64_static_layout(&img, &lay) == 0);
	CHECK(lay.base_vaddr == ELF64_DEFAULT_BASE);
	CHECK(lay.has_rw == 0);
	CHECK(lay.phnum == 2);
	CHECK(lay.data_vaddr == 0 && lay.bss_vaddr == 0);
	CHECK(lay.got_vaddr == 0 && lay.dynamic_vaddr == 0);
	CHECK((lay.text_vaddr & 15) == 0);
	CHECK(lay.rodata_vaddr >= lay.text_vaddr + sizeof text);
	CHECK((lay.rodata_vaddr & 15) == 0);

	img.text = text;
	img.rodata = rodata;
	img.entry = lay.text_vaddr;

	struct elf64_buf out;
	CHECK(elf64_write_static(&a, &img, &out) == 0);
	CHECK(out.size <= 1024);
	CHECK(out.size == lay.rx_filesz);

	/* ELF64 header checks */
	CHECK(memcmp(out.bytes, "\x7f" "ELF\x02\x01\x01\x00", 8) == 0);
	CHECK(rd16(out.bytes + 16) == ELF64_ET_EXEC);
	CHECK(rd16(out.bytes + 18) == EM_AARCH64);
	CHECK(rd32(out.bytes + 20) == 1);
	CHECK(rd64(out.bytes + 24) == lay.text_vaddr); /* e_entry */
	CHECK(rd64(out.bytes + 32) == 64);             /* e_phoff */
	CHECK(rd64(out.bytes + 40) == 0);              /* e_shoff: none */
	CHECK(rd16(out.bytes + 52) == 64);             /* e_ehsize */
	CHECK(rd16(out.bytes + 54) == 56);             /* e_phentsize */
	CHECK(rd16(out.bytes + 56) == 2);              /* e_phnum: RX + GNU_STACK */
	CHECK(rd16(out.bytes + 58) == 0);              /* e_shentsize: none */
	CHECK(rd16(out.bytes + 60) == 0);              /* e_shnum: none */
	CHECK(rd16(out.bytes + 62) == 0);              /* e_shstrndx: none */

	/* Phdr 0: PT_LOAD (PF_R | PF_X) */
	const uint8_t *ph0 = out.bytes + 64;
	CHECK(rd32(ph0 + 0) == ELF64_PT_LOAD);
	CHECK(rd32(ph0 + 4) == (ELF64_PF_R | ELF64_PF_X));
	CHECK(rd64(ph0 + 8) == 0);
	CHECK(rd64(ph0 + 16) == ELF64_DEFAULT_BASE);
	CHECK(rd64(ph0 + 24) == ELF64_DEFAULT_BASE);
	CHECK(rd64(ph0 + 32) == out.size);
	CHECK(rd64(ph0 + 40) == out.size);
	CHECK(rd64(ph0 + 48) == ELF64_PAGE_SIZE);

	/* Phdr 1: PT_GNU_STACK (PF_R | PF_W) */
	const uint8_t *ph1 = out.bytes + 64 + 56;
	CHECK(rd32(ph1 + 0) == ELF64_PT_GNU_STACK);
	CHECK(rd32(ph1 + 4) == (ELF64_PF_R | ELF64_PF_W));

	/* Verify payload bytes sit at exact layout offsets. */
	uint64_t text_off = lay.text_vaddr - lay.base_vaddr;
	uint64_t ro_off = lay.rodata_vaddr - lay.base_vaddr;
	CHECK(memcmp(out.bytes + text_off, text, sizeof text) == 0);
	CHECK(memcmp(out.bytes + ro_off, rodata, rodata_len) == 0);

	maybe_dump("static_aarch64_hello.elf", &out);
	arena_free(&a);
}

static void test_static_x86_64_data_bss(void)
{
	arena a = {0};
	static const uint8_t text[16] = {
		0xb8, 0x3c, 0x00, 0x00, 0x00, /* mov eax, 60 (__NR_exit) */
		0x31, 0xff,                   /* xor edi, edi */
		0x0f, 0x05,                   /* syscall */
		0xc3, 0x90, 0x90, 0x90, 0x90, 0x90, 0x90
	};
	static const uint8_t data[13] = {
		0xde, 0xad, 0xbe, 0xef, 1, 2, 3, 4, 5, 6, 7, 8, 9
	};

	struct elf64_image img;
	memset(&img, 0, sizeof img);
	img.machine = EM_X86_64;
	img.text_size = sizeof text;
	img.data_size = sizeof data;
	img.bss_size = 64;

	struct elf64_layout lay;
	CHECK(elf64_static_layout(&img, &lay) == 0);
	CHECK(lay.has_rw == 1);
	CHECK(lay.phnum == 3);
	CHECK((lay.rw_off % ELF64_PAGE_SIZE) == (lay.rw_vaddr % ELF64_PAGE_SIZE));
	CHECK((lay.rw_vaddr % ELF64_PAGE_SIZE) == 0);
	CHECK(lay.data_vaddr == lay.rw_vaddr);
	CHECK(lay.bss_vaddr >= lay.data_vaddr + sizeof data);
	CHECK((lay.bss_vaddr & 15) == 0);

	img.text = text;
	img.data = data;
	img.entry = lay.text_vaddr;

	struct elf64_buf out;
	CHECK(elf64_write_static(&a, &img, &out) == 0);
	CHECK(rd16(out.bytes + 16) == ELF64_ET_EXEC);
	CHECK(rd16(out.bytes + 18) == EM_X86_64);
	CHECK(rd16(out.bytes + 56) == 3);
	CHECK(rd64(out.bytes + 40) == 0);
	CHECK(rd16(out.bytes + 60) == 0);

	const uint8_t *ph0 = out.bytes + 64;
	const uint8_t *ph1 = out.bytes + 64 + 56;
	const uint8_t *ph2 = out.bytes + 64 + 112;

	/* PT_LOAD RX */
	CHECK(rd32(ph0 + 0) == ELF64_PT_LOAD);
	CHECK(rd32(ph0 + 4) == (ELF64_PF_R | ELF64_PF_X));
	CHECK((rd64(ph0 + 8) % ELF64_PAGE_SIZE) == (rd64(ph0 + 16) % ELF64_PAGE_SIZE));

	/* PT_LOAD RW */
	CHECK(rd32(ph1 + 0) == ELF64_PT_LOAD);
	CHECK(rd32(ph1 + 4) == (ELF64_PF_R | ELF64_PF_W));
	uint64_t rw_off = rd64(ph1 + 8);
	uint64_t rw_vaddr = rd64(ph1 + 16);
	uint64_t rw_filesz = rd64(ph1 + 32);
	uint64_t rw_memsz = rd64(ph1 + 40);
	CHECK((rw_off % ELF64_PAGE_SIZE) == (rw_vaddr % ELF64_PAGE_SIZE));
	CHECK(rw_vaddr >= rd64(ph0 + 16) + rd64(ph0 + 40));
	CHECK(rw_filesz == sizeof data);
	CHECK(rw_memsz == (lay.bss_vaddr + img.bss_size) - rw_vaddr);
	CHECK(rd64(ph1 + 48) == ELF64_PAGE_SIZE);
	CHECK(memcmp(out.bytes + rw_off, data, sizeof data) == 0);

	/* PT_GNU_STACK */
	CHECK(rd32(ph2 + 0) == ELF64_PT_GNU_STACK);
	CHECK(rd32(ph2 + 4) == (ELF64_PF_R | ELF64_PF_W));

	maybe_dump("static_x86_64_data_bss.elf", &out);

	/* Also verify BSS-only static binary (data_size == 0, bss_size > 0). */
	img.data = NULL;
	img.data_size = 0;
	img.bss_size = 128;
	CHECK(elf64_static_layout(&img, &lay) == 0);
	CHECK(lay.has_rw == 1 && lay.phnum == 3);
	CHECK(lay.rw_filesz == 0 && lay.rw_memsz == 128);
	img.entry = lay.text_vaddr;
	struct elf64_buf bss_out;
	CHECK(elf64_write_static(&a, &img, &bss_out) == 0);
	const uint8_t *bph1 = bss_out.bytes + 64 + 56;
	CHECK(rd32(bph1 + 0) == ELF64_PT_LOAD);
	CHECK(rd64(bph1 + 8) <= bss_out.size);
	CHECK(rd64(bph1 + 32) == 0);
	CHECK(rd64(bph1 + 40) == 128);
	maybe_dump("static_x86_64_bss_only.elf", &bss_out);

	arena_free(&a);
}

static void test_static_debug_dwarf(void)
{
	arena a = {0};
	static const uint8_t text[32] = {0xc3};
	static const uint8_t rodata[8] = "gyr\0\0\0";
	static const uint8_t data[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	static const uint8_t dbg_abbrev[6] = {1, 0x11, 0, 0, 0, 0};
	static const uint8_t dbg_info[12] = {8, 0, 0, 0, 5, 0, 1, 8, 0, 0, 0, 0};
	static const uint8_t dbg_line[10] = {6, 0, 0, 0, 5, 0, 8, 0, 0, 0};

	struct elf64_image img;
	memset(&img, 0, sizeof img);
	img.machine = EM_X86_64;
	img.text = text;
	img.text_size = sizeof text;
	img.rodata = rodata;
	img.rodata_size = sizeof rodata;
	img.data = data;
	img.data_size = sizeof data;
	img.bss_size = 32;

	struct elf64_layout lay_nodbg;
	CHECK(elf64_static_layout(&img, &lay_nodbg) == 0);

	/* Pass symbols in mixed global/local order to verify local-first sorting. */
	struct elf64_sym syms[4] = {
		{"_start", lay_nodbg.text_vaddr, 16, ELF64_STB_GLOBAL, ELF64_STT_FUNC,
		 ELF64_SECT_TEXT},
		{"helper", lay_nodbg.text_vaddr + 16, 16, ELF64_STB_LOCAL, ELF64_STT_FUNC,
		 ELF64_SECT_TEXT},
		{"g_counter", lay_nodbg.data_vaddr, 8, ELF64_STB_GLOBAL, ELF64_STT_OBJECT,
		 ELF64_SECT_DATA},
		{"scratch", lay_nodbg.bss_vaddr, 32, ELF64_STB_LOCAL, ELF64_STT_OBJECT,
		 ELF64_SECT_BSS},
	};
	struct elf64_extra_sect extras[3] = {
		{".debug_abbrev", dbg_abbrev, sizeof dbg_abbrev, 0, 0, 1},
		{".debug_info", dbg_info, sizeof dbg_info, 0, 0, 1},
		{".debug_line", dbg_line, sizeof dbg_line, 0, 0, 1},
	};

	img.entry = lay_nodbg.text_vaddr;
	img.debug = 1;
	img.syms = syms;
	img.nsyms = 4;
	img.extra_sects = extras;
	img.nextra_sects = 3;

	/* Debug flag must not alter loadable segment layout. */
	struct elf64_layout lay_dbg;
	CHECK(elf64_static_layout(&img, &lay_dbg) == 0);
	CHECK(memcmp(&lay_nodbg, &lay_dbg, sizeof lay_dbg) == 0);

	struct elf64_buf out;
	CHECK(elf64_write_static(&a, &img, &out) == 0);
	CHECK(rd64(out.bytes + 40) != 0);
	CHECK(rd16(out.bytes + 58) == 64);
	/* NULL, .text, .rodata, .data, .bss, 3 DWARF, .symtab, .strtab, .shstrtab = 11 */
	CHECK(rd16(out.bytes + 60) == 11);

	uint16_t text_idx = 0, symtab_idx = 0, strtab_idx = 0;
	uint64_t sh_text = find_shdr(&out, ".text", &text_idx);
	uint64_t sh_ro = find_shdr(&out, ".rodata", NULL);
	uint64_t sh_data = find_shdr(&out, ".data", NULL);
	uint64_t sh_bss = find_shdr(&out, ".bss", NULL);
	uint64_t sh_ab = find_shdr(&out, ".debug_abbrev", NULL);
	uint64_t sh_in = find_shdr(&out, ".debug_info", NULL);
	uint64_t sh_ln = find_shdr(&out, ".debug_line", NULL);
	uint64_t sh_sym = find_shdr(&out, ".symtab", &symtab_idx);
	uint64_t sh_str = find_shdr(&out, ".strtab", &strtab_idx);
	uint64_t sh_shstr = find_shdr(&out, ".shstrtab", NULL);
	CHECK(sh_text && sh_ro && sh_data && sh_bss && sh_ab && sh_in && sh_ln && sh_sym &&
	      sh_str && sh_shstr);

	/* Check DWARF section bytes match verbatim. */
	CHECK(rd64(out.bytes + sh_ab + 32) == sizeof dbg_abbrev);
	CHECK(memcmp(out.bytes + rd64(out.bytes + sh_ab + 24), dbg_abbrev, sizeof dbg_abbrev) == 0);
	CHECK(rd64(out.bytes + sh_in + 32) == sizeof dbg_info);
	CHECK(memcmp(out.bytes + rd64(out.bytes + sh_in + 24), dbg_info, sizeof dbg_info) == 0);
	CHECK(rd64(out.bytes + sh_ln + 32) == sizeof dbg_line);
	CHECK(memcmp(out.bytes + rd64(out.bytes + sh_ln + 24), dbg_line, sizeof dbg_line) == 0);

	/* Check .symtab: sh_link == strtab_idx, sh_info == 3 (NULL + 2 locals), 5 entries total. */
	CHECK(rd32(out.bytes + sh_sym + 40) == strtab_idx);
	CHECK(rd32(out.bytes + sh_sym + 44) == 3);
	CHECK(rd64(out.bytes + sh_sym + 32) == 5 * 24);
	uint64_t sym_off = rd64(out.bytes + sh_sym + 24);
	uint64_t str_off = rd64(out.bytes + sh_str + 24);
	/* First two non-null symbols must be LOCAL ("helper", "scratch"). */
	CHECK((out.bytes[sym_off + 1 * 24 + 4] >> 4) == ELF64_STB_LOCAL);
	CHECK((out.bytes[sym_off + 2 * 24 + 4] >> 4) == ELF64_STB_LOCAL);
	CHECK(strcmp((const char *)(out.bytes + str_off + rd32(out.bytes + sym_off + 1 * 24)),
		     "helper") == 0);
	/* Next two must be GLOBAL ("_start", "g_counter"). */
	CHECK((out.bytes[sym_off + 3 * 24 + 4] >> 4) == ELF64_STB_GLOBAL);
	CHECK((out.bytes[sym_off + 4 * 24 + 4] >> 4) == ELF64_STB_GLOBAL);
	CHECK(rd16(out.bytes + sym_off + 3 * 24 + 6) == text_idx);
	CHECK(rd64(out.bytes + sym_off + 3 * 24 + 8) == lay_nodbg.text_vaddr);

	maybe_dump("static_x86_64_debug.elf", &out);
	arena_free(&a);
}

static void test_dynamic_exec(uint16_t machine, const char *dump_name)
{
	arena a = {0};
	static const uint8_t text[32] = {0xc3, 0, 0, 0};
	static const uint8_t rodata[16] = "hello dynamic\n\0";
	static const uint8_t data[8] = {0x11, 0x22, 0x33, 0x44, 0x55, 0x66, 0x77, 0x88};
	static const char *const needed[3] = {"libc.so.6", "libm.so.6", "libvulkan.so.1"};
	static const char *const imports[4] = {"puts", "sin", "vkCreateInstance", "exit"};

	struct elf64_image img;
	memset(&img, 0, sizeof img);
	img.machine = machine;
	img.text_size = sizeof text;
	img.rodata_size = sizeof rodata;
	img.data_size = sizeof data;
	img.bss_size = 48;
	img.needed = needed;
	img.nneeded = 3;
	img.imports = imports;
	img.nimports = 4;

	struct elf64_layout lay;
	CHECK(elf64_dynamic_layout(&img, &lay) == 0);
	CHECK(lay.base_vaddr == ELF64_DEFAULT_BASE);
	CHECK(lay.phnum == 5);
	CHECK(lay.has_rw == 1);
	CHECK(lay.got_vaddr >= lay.dynamic_vaddr);
	CHECK((lay.got_vaddr & 7) == 0);
	CHECK(lay.data_vaddr >= lay.got_vaddr + 4 * 8);
	CHECK(lay.bss_vaddr >= lay.data_vaddr + sizeof data);

	img.text = text;
	img.rodata = rodata;
	img.data = data;
	img.entry = lay.text_vaddr;

	struct elf64_buf out;
	CHECK(elf64_write_dynamic(&a, &img, &out) == 0);

	CHECK(rd16(out.bytes + 16) == ELF64_ET_EXEC);
	CHECK(rd16(out.bytes + 18) == machine);
	CHECK(rd64(out.bytes + 24) == lay.text_vaddr);
	CHECK(rd16(out.bytes + 56) == 5);

	/* Verify program headers: PT_INTERP, PT_LOAD RX, PT_LOAD RW, PT_DYNAMIC, PT_GNU_STACK */
	const uint8_t *ph0 = out.bytes + 64 + 0 * 56;
	const uint8_t *ph1 = out.bytes + 64 + 1 * 56;
	const uint8_t *ph2 = out.bytes + 64 + 2 * 56;
	const uint8_t *ph3 = out.bytes + 64 + 3 * 56;
	const uint8_t *ph4 = out.bytes + 64 + 4 * 56;

	CHECK(rd32(ph0 + 0) == ELF64_PT_INTERP);
	const char *want_interp = (machine == EM_AARCH64) ? ELF64_INTERP_AARCH64
							  : ELF64_INTERP_X86_64;
	CHECK(rd64(ph0 + 32) == strlen(want_interp) + 1);
	CHECK(strcmp((const char *)(out.bytes + rd64(ph0 + 8)), want_interp) == 0);

	CHECK(rd32(ph1 + 0) == ELF64_PT_LOAD && rd32(ph1 + 4) == (ELF64_PF_R | ELF64_PF_X));
	CHECK(rd32(ph2 + 0) == ELF64_PT_LOAD && rd32(ph2 + 4) == (ELF64_PF_R | ELF64_PF_W));
	CHECK((rd64(ph2 + 8) % ELF64_PAGE_SIZE) == (rd64(ph2 + 16) % ELF64_PAGE_SIZE));
	CHECK(rd32(ph3 + 0) == ELF64_PT_DYNAMIC);
	CHECK(rd64(ph3 + 16) == lay.dynamic_vaddr);
	CHECK(rd32(ph4 + 0) == ELF64_PT_GNU_STACK && rd32(ph4 + 4) == (ELF64_PF_R | ELF64_PF_W));

	/* Confirm NO .plt section exists! */
	CHECK(find_shdr(&out, ".plt", NULL) == 0);
	CHECK(find_shdr(&out, ".rela.plt", NULL) == 0);

	/* Verify dynamic section tags. */
	uint64_t sh_dyn = find_shdr(&out, ".dynamic", NULL);
	uint64_t sh_dynstr = find_shdr(&out, ".dynstr", NULL);
	uint64_t sh_dynsym = find_shdr(&out, ".dynsym", NULL);
	uint64_t sh_hash = find_shdr(&out, ".hash", NULL);
	uint64_t sh_rela = find_shdr(&out, ".rela.dyn", NULL);
	uint64_t sh_got = find_shdr(&out, ".got", NULL);
	CHECK(sh_dyn && sh_dynstr && sh_dynsym && sh_hash && sh_rela && sh_got);

	uint64_t dynstr_off = rd64(out.bytes + sh_dynstr + 24);
	uint64_t dynstr_sz = rd64(out.bytes + sh_dynstr + 32);
	uint64_t dyn_off = rd64(out.bytes + sh_dyn + 24);
	uint64_t dyn_sz = rd64(out.bytes + sh_dyn + 32);

	int seen_needed = 0, seen_hash = 0, seen_strtab = 0, seen_symtab = 0;
	int seen_strsz = 0, seen_syment = 0, seen_rela = 0, seen_relasz = 0;
	int seen_relaent = 0, seen_flags = 0, seen_null = 0;

	for (uint64_t pos = 0; pos < dyn_sz; pos += 16) {
		uint64_t tag = rd64(out.bytes + dyn_off + pos);
		uint64_t val = rd64(out.bytes + dyn_off + pos + 8);
		if (tag == ELF64_DT_NEEDED) {
			CHECK(seen_needed < 3);
			CHECK(strcmp((const char *)(out.bytes + dynstr_off + val),
				     needed[seen_needed]) == 0);
			seen_needed++;
		} else if (tag == ELF64_DT_HASH) {
			CHECK(val == rd64(out.bytes + sh_hash + 16));
			seen_hash = 1;
		} else if (tag == ELF64_DT_STRTAB) {
			CHECK(val == rd64(out.bytes + sh_dynstr + 16));
			seen_strtab = 1;
		} else if (tag == ELF64_DT_SYMTAB) {
			CHECK(val == rd64(out.bytes + sh_dynsym + 16));
			seen_symtab = 1;
		} else if (tag == ELF64_DT_STRSZ) {
			CHECK(val == dynstr_sz);
			seen_strsz = 1;
		} else if (tag == ELF64_DT_SYMENT) {
			CHECK(val == 24);
			seen_syment = 1;
		} else if (tag == ELF64_DT_RELA) {
			CHECK(val == rd64(out.bytes + sh_rela + 16));
			seen_rela = 1;
		} else if (tag == ELF64_DT_RELASZ) {
			CHECK(val == 4 * 24);
			seen_relasz = 1;
		} else if (tag == ELF64_DT_RELAENT) {
			CHECK(val == 24);
			seen_relaent = 1;
		} else if (tag == ELF64_DT_FLAGS) {
			CHECK(val == ELF64_DF_BIND_NOW);
			seen_flags = 1;
		} else if (tag == ELF64_DT_NULL) {
			seen_null = 1;
		}
	}
	CHECK(seen_needed == 3 && seen_hash && seen_strtab && seen_symtab && seen_strsz &&
	      seen_syment && seen_rela && seen_relasz && seen_relaent && seen_flags && seen_null);

	/* Verify GLOB_DAT relocations point to got_vaddr + i * 8. */
	uint64_t rela_off = rd64(out.bytes + sh_rela + 24);
	uint32_t want_rtype = (machine == EM_AARCH64) ? ELF64_R_AARCH64_GLOB_DAT
						      : ELF64_R_X86_64_GLOB_DAT;
	for (uint32_t i = 0; i < 4; i++) {
		const uint8_t *r = out.bytes + rela_off + (size_t)i * 24;
		CHECK(rd64(r + 0) == lay.got_vaddr + (uint64_t)i * 8);
		CHECK(rd64(r + 8) == (((uint64_t)(1 + i) << 32) | want_rtype));
		CHECK(rd64(r + 16) == 0);
	}

	/* Verify .got is zero-initialized in the file. */
	uint64_t got_off = rd64(out.bytes + sh_got + 24);
	CHECK(rd64(out.bytes + sh_got + 16) == lay.got_vaddr);
	for (size_t i = 0; i < 4 * 8; i++)
		CHECK(out.bytes[got_off + i] == 0);

	/* Verify SysV .hash finds every imported symbol in .dynsym. */
	const uint8_t *hash_sec = out.bytes + rd64(out.bytes + sh_hash + 24);
	const uint8_t *dynsym_sec = out.bytes + rd64(out.bytes + sh_dynsym + 24);
	const uint8_t *dynstr_sec = out.bytes + dynstr_off;
	for (uint32_t i = 0; i < 4; i++)
		CHECK(sysv_hash_lookup(hash_sec, dynsym_sec, dynstr_sec, dynstr_sz, imports[i]) ==
		      1 + i);

	maybe_dump(dump_name, &out);

	/* Dynamic Gyr threads use one zero-initialized local-exec TLS word. */
	img.tbss_size = 8;
	CHECK(elf64_static_layout(&img, &lay) == -1);
	CHECK(elf64_dynamic_layout(&img, &lay) == 0);
	CHECK(lay.phnum == 6);
	img.entry = lay.text_vaddr;
	CHECK(elf64_write_dynamic(&a, &img, &out) == 0);
	CHECK(rd16(out.bytes + 56) == 6);
	const uint8_t *tls = out.bytes + 64 + 4 * 56;
	CHECK(rd32(tls) == ELF64_PT_TLS && rd32(tls + 4) == ELF64_PF_R);
	CHECK(rd64(tls + 16) == lay.bss_vaddr && !(lay.bss_vaddr & 7));
	CHECK(rd64(tls + 32) == 0 && rd64(tls + 40) == 8 && rd64(tls + 48) == 8);
	CHECK(rd32(tls + 56) == ELF64_PT_GNU_STACK);
	arena_free(&a);
}

static void test_shared_library(uint16_t machine, const char *dump_name, int with_imports)
{
	arena a = {0};
	static const uint8_t text[32] = {
		/* Two dummy functions of 16 bytes each. */
		0x00, 0x00, 0x01, 0x8b, 0xc0, 0x03, 0x5f, 0xd6, 0, 0, 0, 0, 0, 0, 0, 0,
		0x00, 0x7c, 0x01, 0x9b, 0xc0, 0x03, 0x5f, 0xd6, 0, 0, 0, 0, 0, 0, 0, 0,
	};
	static const uint8_t data[8] = {1, 0, 0, 0, 0, 0, 0, 0};
	static const char *const needed[1] = {"libc.so.6"};
	static const char *const imports[1] = {"malloc"};

	/* First pass: populate export names for layout query. */
	struct elf64_sym exports[3] = {
		{"gyr_add", 0, 16, ELF64_STB_GLOBAL, ELF64_STT_FUNC, ELF64_SECT_TEXT},
		{"gyr_mul", 0, 16, ELF64_STB_GLOBAL, ELF64_STT_FUNC, ELF64_SECT_TEXT},
		{"gyr_version", 0, 8, ELF64_STB_GLOBAL, ELF64_STT_OBJECT, ELF64_SECT_DATA},
	};

	struct elf64_image img;
	memset(&img, 0, sizeof img);
	img.machine = machine;
	img.text_size = sizeof text;
	img.data_size = sizeof data;
	img.soname = "libgyr_math.so.1";
	img.exports = exports;
	img.nexports = 3;
	if (with_imports) {
		img.needed = needed;
		img.nneeded = 1;
		img.imports = imports;
		img.nimports = 1;
	}

	struct elf64_layout lay;
	CHECK(elf64_shared_layout(&img, &lay) == 0);
	CHECK(lay.base_vaddr == 0);
	CHECK(lay.phnum == 4);
	CHECK(lay.has_rw == 1);
	if (with_imports)
		CHECK(lay.got_vaddr != 0);
	else
		CHECK(lay.got_vaddr == 0);

	/* Second pass: fill exact addresses and bytes. */
	exports[0].value = lay.text_vaddr;
	exports[1].value = lay.text_vaddr + 16;
	exports[2].value = lay.data_vaddr;
	img.text = text;
	img.data = data;

	struct elf64_buf out;
	CHECK(elf64_write_shared(&a, &img, &out) == 0);

	CHECK(rd16(out.bytes + 16) == ELF64_ET_DYN);
	CHECK(rd16(out.bytes + 18) == machine);
	CHECK(rd64(out.bytes + 24) == 0);
	CHECK(rd16(out.bytes + 56) == 4);

	/* Ensure NO PT_INTERP in .so! */
	for (uint16_t i = 0; i < 4; i++)
		CHECK(rd32(out.bytes + 64 + (size_t)i * 56) != ELF64_PT_INTERP);
	CHECK(rd32(out.bytes + 64 + 0 * 56) == ELF64_PT_LOAD);
	CHECK(rd64(out.bytes + 64 + 0 * 56 + 16) == 0); /* base vaddr 0 */
	CHECK(rd32(out.bytes + 64 + 1 * 56) == ELF64_PT_LOAD);
	CHECK(rd32(out.bytes + 64 + 2 * 56) == ELF64_PT_DYNAMIC);
	CHECK(rd32(out.bytes + 64 + 3 * 56) == ELF64_PT_GNU_STACK);

	/* Verify DT_SONAME in .dynamic. */
	uint64_t sh_dyn = find_shdr(&out, ".dynamic", NULL);
	uint64_t sh_dynstr = find_shdr(&out, ".dynstr", NULL);
	uint64_t sh_dynsym = find_shdr(&out, ".dynsym", NULL);
	uint64_t sh_hash = find_shdr(&out, ".hash", NULL);
	uint16_t text_idx = 0, data_idx = 0;
	CHECK(find_shdr(&out, ".text", &text_idx) != 0);
	CHECK(find_shdr(&out, ".data", &data_idx) != 0);
	CHECK(sh_dyn && sh_dynstr && sh_dynsym && sh_hash);

	uint64_t dyn_off = rd64(out.bytes + sh_dyn + 24);
	uint64_t dyn_sz = rd64(out.bytes + sh_dyn + 32);
	uint64_t dynstr_off = rd64(out.bytes + sh_dynstr + 24);
	uint64_t dynstr_sz = rd64(out.bytes + sh_dynstr + 32);
	int seen_soname = 0;
	for (uint64_t pos = 0; pos < dyn_sz; pos += 16) {
		uint64_t tag = rd64(out.bytes + dyn_off + pos);
		uint64_t val = rd64(out.bytes + dyn_off + pos + 8);
		if (tag == ELF64_DT_SONAME) {
			CHECK(strcmp((const char *)(out.bytes + dynstr_off + val),
				     "libgyr_math.so.1") == 0);
			seen_soname = 1;
		}
	}
	CHECK(seen_soname == 1);

	/* Verify all exported symbols via SysV .hash lookup and check .dynsym fields. */
	const uint8_t *hash_sec = out.bytes + rd64(out.bytes + sh_hash + 24);
	const uint8_t *dynsym_sec = out.bytes + rd64(out.bytes + sh_dynsym + 24);
	const uint8_t *dynstr_sec = out.bytes + dynstr_off;

	uint32_t idx_add = sysv_hash_lookup(hash_sec, dynsym_sec, dynstr_sec, dynstr_sz, "gyr_add");
	uint32_t idx_mul = sysv_hash_lookup(hash_sec, dynsym_sec, dynstr_sec, dynstr_sz, "gyr_mul");
	uint32_t idx_ver =
		sysv_hash_lookup(hash_sec, dynsym_sec, dynstr_sec, dynstr_sz, "gyr_version");
	CHECK(idx_add != 0 && idx_mul != 0 && idx_ver != 0);
	CHECK(sysv_hash_lookup(hash_sec, dynsym_sec, dynstr_sec, dynstr_sz, "does_not_exist") == 0);

	const uint8_t *s_add = dynsym_sec + (size_t)idx_add * 24;
	CHECK(s_add[4] == ((ELF64_STB_GLOBAL << 4) | ELF64_STT_FUNC));
	CHECK(rd16(s_add + 6) == text_idx);
	CHECK(rd64(s_add + 8) == lay.text_vaddr);
	CHECK(rd64(s_add + 16) == 16);

	const uint8_t *s_mul = dynsym_sec + (size_t)idx_mul * 24;
	CHECK(s_mul[4] == ((ELF64_STB_GLOBAL << 4) | ELF64_STT_FUNC));
	CHECK(rd16(s_mul + 6) == text_idx);
	CHECK(rd64(s_mul + 8) == lay.text_vaddr + 16);
	CHECK(rd64(s_mul + 16) == 16);

	const uint8_t *s_ver = dynsym_sec + (size_t)idx_ver * 24;
	CHECK(s_ver[4] == ((ELF64_STB_GLOBAL << 4) | ELF64_STT_OBJECT));
	CHECK(rd16(s_ver + 6) == data_idx);
	CHECK(rd64(s_ver + 8) == lay.data_vaddr);
	CHECK(rd64(s_ver + 16) == 8);

	maybe_dump(dump_name, &out);
	arena_free(&a);
}

static void test_validation(void)
{
	arena a = {0};
	struct elf64_image img;
	struct elf64_layout lay;
	struct elf64_buf out;

	/* Unsupported machine */
	memset(&img, 0, sizeof img);
	img.machine = 40; /* EM_ARM */
	CHECK(elf64_static_layout(&img, &lay) == -1);
	CHECK(elf64_write_static(&a, &img, &out) == -1);

	/* Non-page-aligned base_vaddr */
	memset(&img, 0, sizeof img);
	img.machine = EM_AARCH64;
	img.base_vaddr = 0x400123;
	CHECK(elf64_static_layout(&img, &lay) == -1);
	CHECK(elf64_dynamic_layout(&img, &lay) == -1);
	CHECK(elf64_shared_layout(&img, &lay) == -1);

	/* Non-zero text_size with NULL text on write (allowed on layout) */
	memset(&img, 0, sizeof img);
	img.machine = EM_X86_64;
	img.text_size = 16;
	CHECK(elf64_static_layout(&img, &lay) == 0);
	CHECK(elf64_write_static(&a, &img, &out) == -1);

	/* Invalid non-power-of-two extra section align */
	static const uint8_t dummy[4] = {0};
	struct elf64_extra_sect bad_extra = {".debug_x", dummy, 4, 0, 0, 3};
	img.text = dummy;
	img.text_size = 4;
	img.debug = 1;
	img.extra_sects = &bad_extra;
	img.nextra_sects = 1;
	CHECK(elf64_write_static(&a, &img, &out) == -1);

	arena_free(&a);
}

int main(int argc, char **argv)
{
	if (argc == 3 && strcmp(argv[1], "--dump-dir") == 0)
		dump_dir = argv[2];

	test_sysv_hash();
	test_static_aarch64_minimal();
	test_static_x86_64_data_bss();
	test_static_debug_dwarf();
	test_dynamic_exec(EM_AARCH64, "dynamic_aarch64.elf");
	test_dynamic_exec(EM_X86_64, "dynamic_x86_64.elf");
	test_shared_library(EM_AARCH64, "libgyr_aarch64_pure.so", 0);
	test_shared_library(EM_X86_64, "libgyr_x86_64_imports.so", 1);
	test_validation();

	return CHECK_DONE();
}
