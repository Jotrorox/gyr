/* syscall2mote: turns a Linux kernel unistd.h or syscall_64.tbl into Mote
 * Syscall table constants (docs/host.md). Nothing but C11 and libc.
 *
 * Usage: syscall2mote [--abi ABI] FILE [NAME...]
 *   FILE   a Linux asm-generic/unistd.h (#define __NR_name num) or
 *          arch/x86/entry/syscalls/syscall_64.tbl (num abi name [entry])
 *   NAME   optional allowlist of syscall names to emit (default: all)
 *   --abi  for .tbl files, ABI filter (default: "64", always includes "common")
 */

#include <ctype.h>
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_SYSCALLS 1024
#define MAX_MACROS   1536
#define NAME_CAP     64

struct sc_entry {
	char name[NAME_CAP];
	uint32_t nr;
};

struct macro_entry {
	char name[NAME_CAP];
	uint32_t val;
};

static struct sc_entry syscalls[MAX_SYSCALLS];
static size_t nsyscalls;

static struct macro_entry macros[MAX_MACROS];
static size_t nmacros;

static void die(const char *msg)
{
	fprintf(stderr, "syscall2mote: %s\n", msg);
	exit(1);
}

static const char *skip_ws(const char *p)
{
	while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n')
		p++;
	return p;
}

static int find_macro(const char *name, uint32_t *out)
{
	for (size_t i = nmacros; i > 0; i--) {
		if (!strcmp(macros[i - 1].name, name)) {
			*out = macros[i - 1].val;
			return 1;
		}
	}
	return 0;
}

static void add_macro(const char *name, uint32_t val)
{
	if (nmacros >= MAX_MACROS || strlen(name) >= NAME_CAP)
		return;
	strcpy(macros[nmacros].name, name);
	macros[nmacros].val = val;
	nmacros++;
}

static void add_syscall(const char *name, uint32_t nr)
{
	if (!name[0] || strlen(name) >= NAME_CAP)
		return;
	if (!strcmp(name, "syscalls") || !strcmp(name, "arch_specific_syscall"))
		return;
	for (size_t i = 0; i < nsyscalls; i++) {
		if (!strcmp(syscalls[i].name, name)) {
			syscalls[i].nr = nr;
			return;
		}
	}
	if (nsyscalls >= MAX_SYSCALLS)
		die("too many syscalls");
	strcpy(syscalls[nsyscalls].name, name);
	syscalls[nsyscalls].nr = nr;
	nsyscalls++;
}

static int parse_term(const char **pp, uint32_t *out)
{
	const char *p = skip_ws(*pp);
	if (*p == '(') {
		p++;
		uint32_t v = 0;
		if (!parse_term(&p, &v))
			return 0;
		p = skip_ws(p);
		while (*p == '+' || *p == '-') {
			char op = *p++;
			uint32_t rhs = 0;
			if (!parse_term(&p, &rhs))
				return 0;
			v = op == '+' ? v + rhs : v - rhs;
			p = skip_ws(p);
		}
		if (*p != ')')
			return 0;
		*pp = p + 1;
		*out = v;
		return 1;
	}
	if (isdigit((unsigned char)*p)) {
		char *end = NULL;
		unsigned long v = strtoul(p, &end, 0);
		if (end == p)
			return 0;
		*pp = end;
		*out = (uint32_t)v;
		return 1;
	}
	if (isalpha((unsigned char)*p) || *p == '_') {
		char id[NAME_CAP];
		size_t n = 0;
		while ((isalnum((unsigned char)*p) || *p == '_') && n + 1 < sizeof id)
			id[n++] = *p++;
		id[n] = '\0';
		if (!find_macro(id, out))
			return 0;
		*pp = p;
		return 1;
	}
	return 0;
}

static int parse_expr(const char *p, uint32_t *out)
{
	uint32_t v = 0;
	if (!parse_term(&p, &v))
		return 0;
	p = skip_ws(p);
	while (*p == '+' || *p == '-') {
		char op = *p++;
		uint32_t rhs = 0;
		if (!parse_term(&p, &rhs))
			return 0;
		v = op == '+' ? v + rhs : v - rhs;
		p = skip_ws(p);
	}
	*out = v;
	return 1;
}

static void parse_unistd_line(const char *line)
{
	const char *p = skip_ws(line);
	if (*p != '#')
		return;
	p = skip_ws(p + 1);
	if (strncmp(p, "define", 6) != 0 || !isspace((unsigned char)p[6]))
		return;
	p = skip_ws(p + 6);

	char macro[NAME_CAP];
	size_t n = 0;
	while ((isalnum((unsigned char)*p) || *p == '_') && n + 1 < sizeof macro)
		macro[n++] = *p++;
	macro[n] = '\0';
	if (!isspace((unsigned char)*p))
		return;

	uint32_t val = 0;
	if (!parse_expr(p, &val))
		return;
	add_macro(macro, val);

	if (!strncmp(macro, "__NR_", 5) && macro[5])
		add_syscall(macro + 5, val);
}

static void parse_tbl_line(const char *line, const char *want_abi)
{
	const char *p = skip_ws(line);
	if (!*p || *p == '#')
		return;
	char *end = NULL;
	unsigned long nr = strtoul(p, &end, 10);
	if (end == p || !isspace((unsigned char)*end))
		return;
	p = skip_ws(end);

	char abi[32], name[NAME_CAP];
	size_t n = 0;
	while (*p && !isspace((unsigned char)*p) && n + 1 < sizeof abi)
		abi[n++] = *p++;
	abi[n] = '\0';
	p = skip_ws(p);

	n = 0;
	while (*p && !isspace((unsigned char)*p) && n + 1 < sizeof name)
		name[n++] = *p++;
	name[n] = '\0';
	if (!abi[0] || !name[0])
		return;
	if (strcmp(abi, "common") != 0 && strcmp(abi, want_abi) != 0)
		return;
	add_syscall(name, (uint32_t)nr);
}

static int cmp_sc(const void *a, const void *b)
{
	const struct sc_entry *x = a, *y = b;
	if (x->nr != y->nr)
		return x->nr < y->nr ? -1 : 1;
	return strcmp(x->name, y->name);
}

static int wanted(const char *name, char **filters, int nfilters)
{
	if (nfilters == 0)
		return 1;
	for (int i = 0; i < nfilters; i++)
		if (!strcmp(name, filters[i]))
			return 1;
	return 0;
}

int main(int argc, char **argv)
{
	const char *abi = "64";
	int argi = 1;
	if (argi + 1 < argc && !strcmp(argv[argi], "--abi")) {
		abi = argv[argi + 1];
		argi += 2;
	}
	if (argi >= argc) {
		fprintf(stderr, "usage: syscall2mote [--abi ABI] FILE [NAME...]\n");
		return 2;
	}
	const char *path = argv[argi++];
	char **filters = argv + argi;
	int nfilters = argc - argi;

	FILE *f = fopen(path, "r");
	if (!f) {
		fprintf(stderr, "syscall2mote: %s: %s\n", path, strerror(errno));
		return 1;
	}
	size_t plen = strlen(path);
	int is_tbl = plen >= 4 && !strcmp(path + plen - 4, ".tbl");

	char line[1024];
	while (fgets(line, sizeof line, f)) {
		const char *p = skip_ws(line);
		if (is_tbl || isdigit((unsigned char)*p))
			parse_tbl_line(line, abi);
		else
			parse_unistd_line(line);
	}
	fclose(f);

	qsort(syscalls, nsyscalls, sizeof *syscalls, cmp_sc);

	size_t emit = 0;
	for (size_t i = 0; i < nsyscalls; i++)
		if (wanted(syscalls[i].name, filters, nfilters))
			emit++;

	printf("// Generated by syscall2mote from %s.\n", path);
	printf("use hal.host.Syscall\n\n");
	for (size_t i = 0; i < nsyscalls; i++) {
		if (!wanted(syscalls[i].name, filters, nfilters))
			continue;
		printf("pub const SYS_%s: u32 = %u\n", syscalls[i].name, syscalls[i].nr);
	}
	printf("\npub const SYSCALLS: [Syscall; %zu] = [\n", emit);
	for (size_t i = 0; i < nsyscalls; i++) {
		if (!wanted(syscalls[i].name, filters, nfilters))
			continue;
		printf("    Syscall { name: \"%s\", nr: SYS_%s, args: 0 },\n",
		       syscalls[i].name, syscalls[i].name);
	}
	printf("]\n");
	return 0;
}
