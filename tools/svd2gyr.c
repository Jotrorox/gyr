/* svd2gyr: a CMSIS-SVD file to Gyr `reg` declarations (docs/manifest.md
 * §16). Reads the peripheral / register / field tree of an SVD (XML) and
 * prints one `reg` per register, its fields from bit 0 up with `_` for the
 * bits no field covers, its access, and `#[reset(V)]` when its reset value
 * is not 0. libc only, like the compiler: the SVD is XML, and a reader of
 * the few elements a register file needs is simpler than a dependency.
 *
 *   svd2gyr FILE.svd [PERIPH[=PREFIX]]...
 *
 * With no PERIPH, every peripheral is printed. A register is named
 * PREFIX + its name, PREFIX being PERIPH_ unless given (`PPB=` for none),
 * and a register name that starts with the peripheral's name without its
 * number (UART0's UARTDR) loses that start (UART0_DR). Field names are
 * lower case; a keyword of Gyr gets a trailing '_'. derivedFrom copies the
 * registers of the peripheral named. A register array (dim, dimIncrement,
 * dimIndex as "a-b" or "x,y,z"; indices 0 .. dim - 1 without) is one reg
 * per element, its index in the place of the name's %s or [%s]. Access: read-only ro, write-only wo,
 * read-write rw, and oneToClear / oneToToggle in modifiedWriteValues w1c
 * / w1t, oneToSet w1s. A cluster (Nordic's PSEL, RAM[%s]) is flattened:
 * its registers are named CLUSTER_NAME and sit at the cluster's offset
 * plus theirs, and a cluster array (dim) is one copy of them per element,
 * its index in the place of the cluster name's %s. Every limit below is
 * an error naming it. */

#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MAX_PERIPHS 128
#define MAX_REGS 8192
#define MAX_FIELDS 65536
#define MAX_NAME 64
#define MAX_DEPTH 16
#define MAX_TEXT 4096
#define MAX_DIM 256
#define MAX_INDEX 64
#define MAX_REG_FIELDS 64
#define MAX_CLUSTERS 8   /* clusters open at once (nested) */

enum { A_NONE = -1, A_RW, A_RO, A_WO, A_W1C, A_W1T, A_W1S };
static const char *const access_names[] = {"rw", "ro", "wo", "w1c", "w1t", "w1s"};

struct field {
	char name[MAX_NAME];
	int lsb, width, access, mwv;
	int dim;             /* a field array's elements (0: a single field) */
	int inc;             /* their distance in bits */
	char index[MAX_INDEX];
};

struct reg {
	char name[MAX_NAME];
	unsigned long offset, reset;
	int size, access;
	int f0, nf;          /* fields[f0 .. f0 + nf) */
	int dim;             /* a register array's elements (0: a single register) */
	unsigned long inc;   /* their distance */
	char index[MAX_INDEX];   /* dimIndex: "a-b" or "x,y,z"; "": 0 .. dim - 1 */
};

struct periph {
	char name[MAX_NAME], derived[MAX_NAME];
	unsigned long base;
	int access, size;
	int r0, nr;          /* regs[r0 .. r0 + nr) */
};

static struct periph periphs[MAX_PERIPHS];
static struct reg regs[MAX_REGS];
static struct field fields[MAX_FIELDS];
static int nperiphs, nregs, nfields;
static int dev_access = A_RW, dev_size = 32;

/* A cluster being read: its registers are regs[r0 .. nregs) when it closes. */
struct cluster {
	char name[MAX_NAME];
	unsigned long offset, inc;
	int dim, r0;
	char index[MAX_INDEX];
};
static struct cluster clusters[MAX_CLUSTERS];
static int nclusters;
static const char *path;
static int line = 1;

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2), noreturn))
#endif
static void die(const char *fmt, ...);
static void die(const char *fmt, ...)
{
	va_list ap;
	va_start(ap, fmt);
	fprintf(stderr, "svd2gyr: %s:%d: ", path, line);
	vfprintf(stderr, fmt, ap);
	fputc('\n', stderr);
	va_end(ap);
	exit(1);
}

static int access_of(const char *t)
{
	if (!strcmp(t, "read-only"))
		return A_RO;
	/* writeonce, read-writeonce: Nordic's spelling */
	if (!strcmp(t, "write-only") || !strcmp(t, "writeOnce") || !strcmp(t, "writeonce"))
		return A_WO;
	if (!strcmp(t, "read-write") || !strcmp(t, "read-writeOnce") || !strcmp(t, "read-writeonce"))
		return A_RW;
	die("unknown access '%s'", t);
	return A_RW;
}

static unsigned long num(const char *t)
{
	char *end;
	unsigned long v = strtoul(t, &end, 0);
	if (end == t || *end)
		die("'%s' is not a number", t);
	return v;
}

/* The element path while reading: tag names, outermost first. */
static char stack[MAX_DEPTH][MAX_NAME];
static int depth;

/* Is the element at the top `tag`, inside `parent`? */
static int at(const char *tag, const char *parent)
{
	return depth >= 2 && !strcmp(stack[depth - 1], tag) && !strcmp(stack[depth - 2], parent);
}

static void copy_name(char *dst, const char *src)
{
	if (strlen(src) >= MAX_NAME)
		die("the name '%s' is longer than MAX_NAME = %d", src, MAX_NAME - 1);
	strcpy(dst, src);
}

/* The text of an element whose end tag was just read. */
static void text_of(const char *tag, const char *t)
{
	struct periph *p = nperiphs ? &periphs[nperiphs - 1] : NULL;
	struct reg *r = nregs ? &regs[nregs - 1] : NULL;
	struct field *f = nfields ? &fields[nfields - 1] : NULL;
	if (depth == 2 && !strcmp(stack[0], "device")) {   /* device-level defaults */
		if (!strcmp(tag, "access"))
			dev_access = access_of(t);
		else if (!strcmp(tag, "size"))
			dev_size = (int)num(t);
		return;
	}
	if (at(tag, "peripheral") && p) {
		if (!strcmp(tag, "name"))
			copy_name(p->name, t);
		else if (!strcmp(tag, "baseAddress"))
			p->base = num(t);
		else if (!strcmp(tag, "access"))
			p->access = access_of(t);
		else if (!strcmp(tag, "size"))
			p->size = (int)num(t);
	} else if (at(tag, "register") && r) {
		if (!strcmp(tag, "name"))
			copy_name(r->name, t);
		else if (!strcmp(tag, "addressOffset"))
			r->offset = num(t);
		else if (!strcmp(tag, "resetValue"))
			r->reset = num(t);
		else if (!strcmp(tag, "access"))
			r->access = access_of(t);
		else if (!strcmp(tag, "size"))
			r->size = (int)num(t);
		else if (!strcmp(tag, "dim")) {
			unsigned long d = num(t);
			if (d < 1 || d > MAX_DIM)
				die("a register array of %lu elements; 1 to MAX_DIM = %d are supported", d, MAX_DIM);
			r->dim = (int)d;
		} else if (!strcmp(tag, "dimIncrement")) {
			r->inc = num(t);
		} else if (!strcmp(tag, "dimIndex")) {
			if (strlen(t) >= MAX_INDEX)
				die("the dimIndex '%s' is longer than MAX_INDEX = %d", t, MAX_INDEX - 1);
			strcpy(r->index, t);
		}
	} else if (at(tag, "field") && f) {
		if (!strcmp(tag, "name")) {
			copy_name(f->name, t);
		} else if (!strcmp(tag, "bitRange")) {
			int m, l;
			if (sscanf(t, "[%d:%d]", &m, &l) != 2 || m < l)
				die("bitRange '%s' is not [msb:lsb]", t);
			f->lsb = l, f->width = m - l + 1;
		} else if (!strcmp(tag, "bitOffset")) {
			f->lsb = (int)num(t);
		} else if (!strcmp(tag, "bitWidth")) {
			f->width = (int)num(t);
		} else if (!strcmp(tag, "lsb")) {
			f->lsb = (int)num(t);
		} else if (!strcmp(tag, "msb")) {
			f->width = (int)num(t) - f->lsb + 1;
		} else if (!strcmp(tag, "access")) {
			f->access = access_of(t);
		} else if (!strcmp(tag, "modifiedWriteValues")) {
			f->mwv = !strcmp(t, "oneToClear") ? A_W1C : !strcmp(t, "oneToToggle") ? A_W1T
				: !strcmp(t, "oneToSet") ? A_W1S : A_NONE;
		} else if (!strcmp(tag, "dim")) {
			unsigned long d = num(t);
			if (d < 1 || d > 32)
				die("a field array of %lu elements; a register has at most 32", d);
			f->dim = (int)d;
		} else if (!strcmp(tag, "dimIncrement")) {
			f->inc = (int)num(t);
		} else if (!strcmp(tag, "dimIndex")) {
			if (strlen(t) >= MAX_INDEX)
				die("the dimIndex '%s' is longer than MAX_INDEX = %d", t, MAX_INDEX - 1);
			strcpy(f->index, t);
		}
	} else if (at(tag, "cluster") && nclusters) {
		struct cluster *c = &clusters[nclusters - 1];
		if (!strcmp(tag, "name"))
			copy_name(c->name, t);
		else if (!strcmp(tag, "addressOffset"))
			c->offset = num(t);
		else if (!strcmp(tag, "dim")) {
			unsigned long d = num(t);
			if (d < 1 || d > MAX_DIM)
				die("a cluster array of %lu elements; 1 to MAX_DIM = %d are supported", d, MAX_DIM);
			c->dim = (int)d;
		} else if (!strcmp(tag, "dimIncrement")) {
			c->inc = num(t);
		} else if (!strcmp(tag, "dimIndex")) {
			if (strlen(t) >= MAX_INDEX)
				die("the dimIndex '%s' is longer than MAX_INDEX = %d", t, MAX_INDEX - 1);
			strcpy(c->index, t);
		}
	} else if (!strcmp(tag, "dim")) {
		die("arrays (dim) of peripherals are not supported");
	}
}

static void dim_name(const char *index, const char *name, int dim, int k, char *out, size_t n);

/* A cluster closes: its registers named CLUSTER_NAME at its offset plus
 * theirs, and for an array one copy of them per element after the first. */
static void close_cluster(void)
{
	struct cluster *c = &clusters[--nclusters];
	int n = nregs - c->r0;
	if (strstr(c->name, "%s") && !c->dim)
		die("cluster %s has %%s in its name and no dim", c->name);
	for (int k = 1; k < (c->dim ? c->dim : 1); k++) {
		if (nregs + n > MAX_REGS)
			die("more than MAX_REGS = %d registers", MAX_REGS);
		memcpy(&regs[nregs], &regs[c->r0], (size_t)n * sizeof *regs);
		nregs += n;
		periphs[nperiphs - 1].nr += n;
	}
	for (int k = 0; k < (c->dim ? c->dim : 1); k++) {
		char cname[MAX_NAME];
		if (c->dim) {
			if (c->inc == 0)
				die("cluster array %s has no dimIncrement", c->name);
			dim_name(c->index, c->name, c->dim, k, cname, sizeof cname);
		} else {
			strcpy(cname, c->name);
		}
		for (int i = 0; i < n; i++) {
			struct reg *r = &regs[c->r0 + k * n + i];
			char full[2 * MAX_NAME + 2];
			snprintf(full, sizeof full, "%s_%s", cname, r->name);
			copy_name(r->name, full);
			r->offset += c->offset + (unsigned long)k * c->inc;
		}
	}
}

/* An element opens: the records it starts. */
static void open_elem(const char *tag, const char *attrs)
{
	if (depth == MAX_DEPTH)
		die("elements nest deeper than MAX_DEPTH = %d", MAX_DEPTH);
	copy_name(stack[depth++], tag);
	if (at("peripheral", "peripherals")) {
		if (nperiphs == MAX_PERIPHS)
			die("more than MAX_PERIPHS = %d peripherals", MAX_PERIPHS);
		struct periph *p = &periphs[nperiphs++];
		memset(p, 0, sizeof *p);
		p->access = A_NONE;
		p->r0 = nregs;
		const char *d = strstr(attrs, "derivedFrom=\"");
		if (d) {
			d += 13;
			const char *e = strchr(d, '"');
			if (!e || e - d >= MAX_NAME)
				die("a bad derivedFrom");
			memcpy(p->derived, d, (size_t)(e - d));
		}
	} else if ((at("cluster", "registers") || at("cluster", "cluster")) && nperiphs) {
		if (nclusters == MAX_CLUSTERS)
			die("clusters nest deeper than MAX_CLUSTERS = %d", MAX_CLUSTERS);
		struct cluster *c = &clusters[nclusters++];
		memset(c, 0, sizeof *c);
		c->r0 = nregs;
	} else if ((at("register", "registers") || at("register", "cluster")) && nperiphs) {
		if (nregs == MAX_REGS)
			die("more than MAX_REGS = %d registers", MAX_REGS);
		struct reg *r = &regs[nregs++];
		memset(r, 0, sizeof *r);
		r->access = A_NONE;
		r->f0 = nfields;
		periphs[nperiphs - 1].nr++;
	} else if (at("field", "fields") && nregs) {
		if (nfields == MAX_FIELDS)
			die("more than MAX_FIELDS = %d fields", MAX_FIELDS);
		struct field *f = &fields[nfields++];
		memset(f, 0, sizeof *f);
		f->access = A_NONE;
		f->mwv = A_NONE;
		regs[nregs - 1].nf++;
	}
}

/* Reads the whole file: tags, end tags, text; comments, declarations and
 * processing instructions skipped. */
static void read_svd(FILE *in)
{
	static char text[MAX_TEXT];
	size_t nt = 0;
	int c;
	while ((c = getc(in)) != EOF) {
		if (c == '\n')
			line++;
		if (c != '<') {
			if (nt < MAX_TEXT - 1)
				text[nt++] = (char)c;
			continue;
		}
		char tag[512];
		size_t n = 0;
		int q = 0;
		while ((c = getc(in)) != EOF && (c != '>' || q)) {
			if (c == '\n')
				line++;
			if (c == '"')
				q = !q;
			if (n < sizeof tag - 1)
				tag[n++] = (char)c;
			if (n >= 3 && !strncmp(tag, "!--", 3)) {   /* a comment: up to --> */
				int a = 0, b = 0;
				while ((c = getc(in)) != EOF && !(a == '-' && b == '-' && c == '>')) {
					if (c == '\n')
						line++;
					a = b, b = c;
				}
				n = 0;
				break;
			}
		}
		if (c == EOF)
			die("the file ends inside a tag");
		tag[n] = 0;
		if (!n || tag[0] == '?' || tag[0] == '!') {
			nt = 0;
			continue;
		}
		if (tag[0] == '/') {
			if (!depth || strcmp(stack[depth - 1], tag + 1))
				die("</%s> closes no open <%s>", tag + 1, tag + 1);
			/* trim the text */
			text[nt] = 0;
			char *t = text;
			while (isspace((unsigned char)*t))
				t++;
			for (size_t k = strlen(t); k && isspace((unsigned char)t[k - 1]); k--)
				t[k - 1] = 0;
			text_of(tag + 1, t);
			if (!strcmp(tag + 1, "cluster") && nclusters)
				close_cluster();
			depth--;
			nt = 0;
			continue;
		}
		int empty = tag[n - 1] == '/';
		if (empty)
			tag[--n] = 0;
		char *sp = tag;
		while (*sp && !isspace((unsigned char)*sp))
			sp++;
		const char *attrs = *sp ? sp + 1 : "";
		*sp = 0;
		open_elem(tag, attrs);
		if (empty)
			depth--;
		nt = 0;
	}
	if (depth)
		die("the file ends inside <%s>", stack[depth - 1]);
}

static const char *const keywords[] = {
	"affine", "as", "asm", "async", "await", "break", "comptime", "const", "continue", "core",
	"else", "enum", "extern", "false", "fn", "for", "from", "if", "in", "let", "loop", "match",
	"mut", "program", "pub", "return", "select", "self", "shader", "shared", "spawn", "static",
	"struct", "trait", "true", "type", "undefined", "use", "var", "while", "defer", "dyn", "impl",
	"mesh", "move", "raygen", "union", "unsafe", "where", "yield", "access", "bits", NULL,
};

static void field_name(const char *svd, char *out, size_t n)
{
	size_t k = 0;
	if (isdigit((unsigned char)svd[0]))
		out[k++] = 'f';
	for (; *svd && k < n - 2; svd++)
		out[k++] = (char)tolower((unsigned char)*svd);
	out[k] = 0;
	for (int i = 0; keywords[i]; i++)
		if (!strcmp(out, keywords[i])) {
			out[k++] = '_';
			out[k] = 0;
		}
}

static int cmp_field(const void *a, const void *b)
{
	const struct field *x = a, *y = b;
	return x->lsb - y->lsb;
}

/* Element k's index of a register array, as its name spells it: dimIndex's
 * kth ("a-b": a + k; "x,y,z": the kth word), or k. */
static void dim_index(const char *index, const char *name, int dim, int k, char *out, size_t n)
{
	const char *dash = strchr(index, '-');
	if (!index[0]) {
		snprintf(out, n, "%d", k);
	} else if (dash && !strchr(index, ',')) {
		char *end;
		unsigned long a = strtoul(index, &end, 10), b = strtoul(dash + 1, NULL, 10);
		if (end != dash || b < a || b - a + 1 != (unsigned long)dim)
			die("the dimIndex '%s' of %s does not count its %d elements", index, name, dim);
		snprintf(out, n, "%lu", a + (unsigned long)k);
	} else {
		const char *s = index;
		for (int i = 0; i < k && s; i++)
			s = strchr(s, ',') ? strchr(s, ',') + 1 : NULL;
		if (!s || !*s || *s == ',')
			die("the dimIndex '%s' of %s names fewer than its %d elements", index, name, dim);
		size_t len = strcspn(s, ",");
		snprintf(out, n, "%.*s", (int)len, s);
	}
}

/* NAME%s and NAME[%s] with element k's index in the place of %s, the
 * brackets gone. */
static void dim_name(const char *index, const char *name, int dim, int k, char *out, size_t n)
{
	char idx[MAX_INDEX];
	const char *pct = strstr(name, "%s");
	dim_index(index, name, dim, k, idx, sizeof idx);
	if (!pct)
		die("the array %s has no %%s in its name", name);
	int open = pct > name && pct[-1] == '[' && pct[2] == ']';
	if (snprintf(out, n, "%.*s%s%s", (int)(pct - name - open), name, idx, pct + 2 + open) >= (int)n)
		die("the name '%s' with its index is longer than MAX_NAME = %d", name, MAX_NAME - 1);
}

/* Register r, or with elem >= 0 that element of the array it is. */
static void print_reg(const struct periph *p, const struct periph *src, const struct reg *r,
		      const char *prefix, int elem)
{
	int size = r->size ? r->size : src->size ? src->size : dev_size;
	int racc = r->access != A_NONE ? r->access : src->access != A_NONE ? src->access : dev_access;
	if (size != 8 && size != 16 && size != 32)
		die("register %s.%s is %d bits; 8, 16 or 32 are supported", src->name, r->name, size);
	/* An instance of a numbered family (UART0): a register name starting
	 * with the family (UARTDR) loses it. */
	char stem[MAX_NAME];
	strcpy(stem, p->name);
	size_t k0 = strlen(stem);
	for (size_t k = k0; k && isdigit((unsigned char)stem[k - 1]); k--)
		stem[k - 1] = 0;
	if (strlen(stem) == k0 || strlen(stem) < 2)
		stem[0] = 0;   /* no number, or a one-letter stem (Nordic's P0): no family */
	char full[MAX_NAME];
	const char *rn = r->name, *pct = strstr(r->name, "%s");
	if (elem >= 0) {
		dim_name(r->index, r->name, r->dim, elem, full, sizeof full);
		rn = full;
	} else if (pct) {
		die("register %s.%s has %%s in its name and no dim", src->name, r->name);
	}
	size_t sl = strlen(stem);
	if (sl && !strncmp(rn, stem, sl) && rn[sl]) {
		rn += sl;
		if (*rn == '_')
			rn++;
	}
	/* its fields, a field array (dim) as one field per element */
	struct field fs[MAX_REG_FIELDS];
	int nf = 0;
	for (int i = 0; i < r->nf; i++) {
		const struct field *f = &fields[r->f0 + i];
		for (int k = 0; k < (f->dim ? f->dim : 1); k++) {
			if (nf == MAX_REG_FIELDS)
				die("register %s.%s has more than MAX_REG_FIELDS = %d fields", src->name, r->name,
				    MAX_REG_FIELDS);
			fs[nf] = *f;
			if (f->dim) {
				dim_name(f->index, f->name, f->dim, k, fs[nf].name, sizeof fs[nf].name);
				fs[nf].lsb = f->lsb + k * f->inc;
			} else if (strstr(f->name, "%s")) {
				die("field %s.%s.%s has %%s in its name and no dim", src->name, r->name, f->name);
			}
			nf++;
		}
	}
	qsort(fs, (size_t)nf, sizeof *fs, cmp_field);
	for (int i = 0; i < nf; i++) {
		if (fs[i].width < 1 || fs[i].lsb + fs[i].width > size)
			die("field %s.%s.%s does not fit the register", src->name, r->name, fs[i].name);
		if (i && fs[i].lsb < fs[i - 1].lsb + fs[i - 1].width)
			die("fields %s and %s of %s.%s overlap", fs[i - 1].name, fs[i].name, src->name,
			    r->name);
		int a = fs[i].access != A_NONE ? fs[i].access : racc;
		if (fs[i].mwv != A_NONE && a != A_RO)
			a = fs[i].mwv;
		fs[i].access = a;
	}
	if (r->reset)
		printf("#[reset(0x%lX)]\n", r->reset);
	printf("pub reg %s%s @0x%08lX : ", prefix, rn,
	       p->base + r->offset + (elem > 0 ? (unsigned long)elem * r->inc : 0));
	if (nf == 0 || (nf == 1 && fs[0].width == size)) {
		int a = nf ? fs[0].access : racc;
		printf("u%d", size);
		if (a != A_RW)
			printf(" access %s", access_names[a]);
		printf("\n");
		return;
	}
	printf("bits(u%d) {", size);
	int bit = 0, nrw = 0;
	for (int i = 0; i < nf; i++) {
		char fn[MAX_NAME + 2];
		field_name(fs[i].name, fn, sizeof fn);
		for (int j = 0; j < i; j++) {
			char gn[MAX_NAME + 2];
			field_name(fs[j].name, gn, sizeof gn);
			if (!strcmp(fn, gn))
				die("register %s.%s has two fields named %s", src->name, r->name, fn);
		}
		if (fs[i].lsb > bit)
			printf(" _: %d,", fs[i].lsb - bit);
		printf(" %s: %d%s", fn, fs[i].width, i + 1 < nf || fs[i].lsb + fs[i].width < size ? "," : "");
		bit = fs[i].lsb + fs[i].width;
		nrw += fs[i].access == A_RW;
	}
	if (bit < size)
		printf(" _: %d", size - bit);
	printf(" }");
	int all = fs[0].access, same = 1;
	for (int i = 1; i < nf; i++)
		same &= fs[i].access == all;
	if (same && all != A_RW) {
		printf(" access %s", access_names[all]);
	} else if (nrw < nf) {
		printf(" access {");
		for (int i = 0, k = 0; i < nf; i++) {
			if (fs[i].access == A_RW)
				continue;
			char fn[MAX_NAME + 2];
			field_name(fs[i].name, fn, sizeof fn);
			printf("%s %s: %s", k++ ? "," : "", fn, access_names[fs[i].access]);
		}
		printf(" }");
	}
	printf("\n");
}

static const struct periph *find(const char *name)
{
	for (int i = 0; i < nperiphs; i++)
		if (!strcmp(periphs[i].name, name))
			return &periphs[i];
	return NULL;
}

static void print_periph(const struct periph *p, const char *prefix)
{
	const struct periph *src = p;
	if (p->derived[0] && !(src = find(p->derived)))
		die("%s is derived from %s, which the file does not have", p->name, p->derived);
	if (src->derived[0])
		die("%s is derived from %s, itself derived", p->name, src->name);
	printf("\n// ---- %s at 0x%08lX", p->name, p->base);
	if (src != p)
		printf(", as %s", src->name);
	printf(" ");
	for (int k = (int)strlen(p->name) + (src != p ? (int)strlen(src->name) + 4 : 0); k < 52; k++)
		putchar('-');
	printf("\n\n");
	for (int i = 0; i < src->nr; i++) {
		const struct reg *r = &regs[src->r0 + i];
		if (!r->dim) {
			print_reg(p, src, r, prefix, -1);
			continue;
		}
		if (r->inc * 8 < (unsigned long)(r->size ? r->size : src->size ? src->size : dev_size))
			die("the elements of the register array %s.%s are 0x%lX apart, less than their size",
			    src->name, r->name, r->inc);
		for (int k = 0; k < r->dim; k++)
			print_reg(p, src, r, prefix, k);
	}
}

int main(int argc, char **argv)
{
	if (argc < 2) {
		fprintf(stderr, "usage: svd2gyr FILE.svd [PERIPH[=PREFIX]]...\n");
		return 2;
	}
	path = argv[1];
	FILE *in = fopen(path, "r");
	if (!in) {
		fprintf(stderr, "svd2gyr: cannot read %s\n", path);
		return 2;
	}
	read_svd(in);
	fclose(in);
	printf("// Generated by tools/svd2gyr from %s.\n", strrchr(path, '/') ? strrchr(path, '/') + 1
	       : path);
	if (argc == 2) {
		for (int i = 0; i < nperiphs; i++) {
			char prefix[MAX_NAME + 2];
			snprintf(prefix, sizeof prefix, "%.*s_", MAX_NAME - 1, periphs[i].name);
			print_periph(&periphs[i], prefix);
		}
		return 0;
	}
	for (int k = 2; k < argc; k++) {
		char name[MAX_NAME + 2], prefix[MAX_NAME + 2];
		const char *eq = strchr(argv[k], '=');
		size_t nl = eq ? (size_t)(eq - argv[k]) : strlen(argv[k]);
		if (nl >= MAX_NAME) {
			fprintf(stderr, "svd2gyr: '%s' is not a peripheral name\n", argv[k]);
			return 2;
		}
		memcpy(name, argv[k], nl);
		name[nl] = 0;
		snprintf(prefix, sizeof prefix, "%s", eq ? eq + 1 : name);
		if (!eq)
			strcat(prefix, "_");
		const struct periph *p = find(name);
		if (!p) {
			fprintf(stderr, "svd2gyr: %s has no peripheral %s\n", path, name);
			return 1;
		}
		print_periph(p, prefix);
	}
	return 0;
}
