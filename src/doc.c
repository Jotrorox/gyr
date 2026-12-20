/* gyr doc: parse each file independently, keeping just the API and its
 * comments. No target, import resolution or comptime execution required. */
#define _XOPEN_SOURCE 700
#define _DARWIN_C_SOURCE
#include "ast.h"
#include "library.h"
#include "comptime.h"
#include "deps.h"
#include <ctype.h>
#include <stdlib.h>
#include <unistd.h>
#include "driver.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

struct member {
	const char *name, *comment;
	uint32_t line;
};

struct item {
	const char *kind, *name, *signature, *comment;
	struct member *members;
	uint32_t line, nmembers;
};

struct import {
	struct import *next;
	const char *alias, *path;
};

struct page {
	struct page *next;
	const char *path, *intro, *module, *availability;
	struct import *imports;
	int tier;
	uint32_t n, id;
	struct item items[];
};

struct symbol {
	const char *key, *signature, *path;
	uint32_t page, item;
};

struct docs {
	arena a;
	intern_table names;
	struct page *first, *last;
	uint32_t files;
	int private, failed, check;
	struct symbol *symbols;
	size_t count;
	const char *prefix, *package, *root, *availability;
	const struct ct_package *pk;
	int tier, standard;
	const struct opts *test;
	unsigned passed, failed_examples, sources;
	size_t strip;  /* absolute directory prefix */
};

static const char *line_start(const struct source_file *f, uint32_t i)
{
	const char *s = f->text + f->line_starts[i];
	return s + strspn(s, " \t");
}

/* Whole-line // and /// comments immediately before the declaration or its
 * attributes. Keep blank // lines and indentation within examples. */
static const char *comments(arena *a, const struct source_file *f, uint32_t lo, uint32_t hi)
{
	if (lo == hi)
		return "";
	uint32_t end = hi < f->nlines ? f->line_starts[hi] : f->len;
	char *text = arena_alloc(a, end - f->line_starts[lo] + 1);
	char *p = text;
	for (uint32_t i = lo; i < hi; i++) {
		const char *s = line_start(f, i) + 2;
		if (*s == '/' || *s == '!')
			s++;
		if (*s == ' ')
			s++;
		size_t n = strcspn(s, "\r\n");
		if (i != lo)
			*p++ = '\n';
		memcpy(p, s, n);
		p += n;
	}
	return text;
}

static uint32_t item_line(const struct node *x)
{
	uint32_t line, col;
	span sp = x->attrs && x->op != TOK_KW_EXTERN ? x->attrs->sp : x->sp;
	diag_line_col(sp.file, sp.start, &line, &col);
	return line;
}

static const char *leading(arena *a, const struct source_file *f, uint32_t line, uint32_t floor)
{
	uint32_t start = line - 1;
	while (start > floor && !strncmp(line_start(f, start - 1), "//", 2))
		start--;
	return comments(a, f, start, line - 1);
}

/* The standard library often documents fields and variants after the comma. */
static void member_docs(arena *a, const struct source_file *f, struct item *it, const struct node *x, int check)
{
	if (x->kind != N_STRUCT && x->kind != N_ENUM && x->kind != N_TRAIT)
		return;
	for (uint32_t i = 0; i < x->n; i++) {
		const struct node *m = x->list[i];
		if (!m->name)
			continue;
		const char *text = leading(a, f, item_line(m), it->line);
		if (!*text) {
			const char *s = f->text + m->sp.end;
			s += strspn(s, ",; \t");
			if (!strncmp(s, "//", 2)) {
				s += 2;
				s += strspn(s, " \t");
				text = arena_strndup(a, s, strcspn(s, "\r\n"));
			} else if (!check)
				continue;
		}
		if (!it->members)
			it->members = arena_alloc(a, x->n * sizeof *it->members);
		it->members[it->nmembers++] = (struct member){m->name, text, item_line(m)};
	}
}

static const char *item_kind(const struct node *x)
{
	switch (x->kind) {
	case N_BINDING: return tok_spelling(x->op);
	case N_TYPE_ALIAS: return "type";
	case N_OPAQUE: return tok_spelling(x->op);
	case N_FN: return x->op == TOK_KW_CORE ? "core" : "fn";
	default: return node_kind_name(x->kind);
	}
}

static const char *item_name(arena *a, const struct node *x)
{
	if (x->kind == N_USE) {
		const struct node *t = x->a;
		return t->name ? t->name : t->list[t->n - 1]->name;
	}
	if (x->kind == N_BINDING && x->a->name)
		return x->a->name;
	if (x->name && x->op != TOK_KW_CORE)
		return x->name;
	if (x->aux.end > x->aux.start)
		return arena_strndup(a, diag_file(x->aux.file)->text + x->aux.start,
				     x->aux.end - x->aux.start);
	return item_kind(x);
}

/* This command owns the tree. Trim it in place, then print a one-item
 * file so the canonical printer also includes the item's attributes. */
static const char *signature(struct docs *d, arena *tmp, struct node *x, const char *name)
{
	if (x->kind == N_PROGRAM || x->kind == N_SHADER || x->kind == N_OPAQUE ||
	    x->op == TOK_KW_CORE) {
		const char *kind = item_kind(x);
		size_t cap = strlen(kind) + strlen(name) + 6;
		char *s = arena_alloc(&d->a, cap);
		snprintf(s, cap, "%s%s %s", x->flags & NF_PUB ? "pub " : "", kind, name);
		return s;
	}
	if (x->kind == N_FN) {
		x->c = NULL;
		x->op = 0; /* print an extern block's hoisted function standalone */
	} else if (x->kind == N_BINDING && x->op == TOK_KW_STATIC) {
		x->c = NULL;
	} else if (x->kind == N_STRUCT && !d->private) {
		uint32_t n = 0;
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->flags & NF_PUB)
				x->list[n++] = x->list[i];
		x->n = n;
	} else if (x->kind == N_TRAIT) {
		for (uint32_t i = 0; i < x->n; i++)
			if (x->list[i]->kind == N_FN)
				x->list[i]->c = NULL;
	}
	struct node file = {.kind = N_FILE, .list = &x, .n = 1};
	size_t len;
	const char *s = ast_print(tmp, &file, &len);
	return arena_strndup(&d->a, s, len ? len - 1 : 0);
}

static const char *qualified(arena *a, const char *base, const char *name)
{
	size_t n = strlen(base) + strlen(name) + 2;
	char *s = arena_alloc(a, n);
	snprintf(s, n, "%s%s%s", base, *base && *name ? "." : "", name);
	return s;
}

static void imports(struct docs *d, struct page *p, const struct node *tree, const char *base)
{
	const char *path = base;
	for (uint32_t i = 0; i < tree->n; i++)
		path = qualified(&d->a, path, tree->list[i]->name);
	if (tree->a) {
		for (uint32_t i = 0; i < tree->a->n; i++)
			imports(d, p, tree->a->list[i], path);
	} else if (tree->n) {
		struct import *imp = arena_alloc(&d->a, sizeof *imp);
		imp->alias = tree->name ? tree->name : tree->list[tree->n - 1]->name;
		imp->path = path;
		imp->next = p->imports;
		p->imports = imp;
	}
}

/* Directories are modules. A package's src/ contributes no segment. */
static const char *module_name(struct docs *d, const char *path)
{
	const char *name = d->package ? d->package : "";
	while (strchr(path, '/')) {
		size_t n = (size_t)(strchr(path, '/') - path);
		if (n && !(n == 3 && !strncmp(path, "src", 3)) && !(n == 1 && *path == '.'))
			name = qualified(&d->a, name, arena_strndup(&d->a, path, n));
		path += n + 1;
	}
	return name;
}

/* A grouped pub use exports each leaf under its own name. Splitting it
 * also keeps merely regrouping imports out of the API diff. */
static size_t leaves(const struct node *tree)
{
	if (!tree->a)
		return 1;
	size_t n = 0;
	for (uint32_t i = 0; i < tree->a->n; i++)
		n += leaves(tree->a->list[i]);
	return n;
}

static const char *availability(arena *a, const struct ct_package *pk)
{
	const char *targets = pk->tier == 3 ? "Hosts" : pk->tier >= 0 ? "Devices and hosts" : "";
	char *req = arena_alloc(a, sizeof pk->requires + 128);
	strcpy(req, targets);
	for (int i = 0; i < pk->nrequires; i++) {
		if (*req)
			strcat(req, i ? ", " : " · ");
		strcat(req, pk->requires[i]);
	}
	return *req ? req : NULL;
}

static void collect(struct docs *d, arena *tmp, const struct node *root, uint32_t id)
{
	const struct source_file *f = diag_file(id);
	size_t capacity = root->n;
	for (uint32_t i = 0; i < root->n; i++)
		if (root->list[i]->kind == N_USE && root->list[i]->a->a)
			capacity += leaves(root->list[i]->a);
	struct page *p = arena_alloc(&d->a, sizeof *p + capacity * sizeof *p->items);
	const char *rel = f->name + d->strip;
	p->path = d->prefix ? lib_join(&d->a, d->prefix, rel) : rel;
	p->module = module_name(d, d->root ? f->name + strlen(d->root) : rel);
	p->tier = d->tier;
	p->availability = d->availability;
	if (d->standard) {
		const char *part = strstr(p->module, ".hal.devices.");
		if (!part)
			part = strstr(p->module, ".hal.hosts.");
		if (part)
			p->availability = strrchr(part, '.') + 1;
	}
	uint32_t intro = 0;
	while (intro < f->nlines && !strncmp(line_start(f, intro), "//", 2))
		intro++;
	/* A detached opening paragraph, or one before an import, describes
	 * the file. Otherwise the first declaration owns it. */
	if (root->n && intro + 1 == item_line(root->list[0]) &&
	    root->list[0]->kind != N_USE && strncmp(line_start(f, 0), "//!", 3))
		intro = 0;
	p->intro = comments(&d->a, f, 0, intro);
	for (uint32_t i = 0; i < root->n; i++) {
		struct node *x = root->list[i];
		if (x->kind == N_USE) {
			struct import *before = p->imports;
			imports(d, p, x->a, "");
			if ((x->flags & NF_PUB) && x->a->a) {
				uint32_t line = item_line(x);
				const char *comment = leading(&d->a, f, line, intro);
				p->n += (uint32_t)leaves(x->a);
				uint32_t k = p->n;
				for (struct import *u = p->imports; u != before; u = u->next) {
					const char *last = strrchr(u->path, '.');
					int alias = strcmp(last ? last + 1 : u->path, u->alias);
					size_t len = strlen(u->path) + strlen(u->alias) + 16;
					char *signature = arena_alloc(&d->a, len);
					snprintf(signature, len, "pub use %s%s%s", u->path, alias ? " as " : "",
						 alias ? u->alias : "");
					p->items[--k] = (struct item){.kind = "use", .name = u->alias,
						.line = line, .comment = comment, .signature = signature};
				}
				continue;
			}
		}
		/* The parser also lists extern functions and core handlers at
		 * file scope. Keep the extern functions, skip the core internals. */
		if (x->kind == N_EXTERN || (x->kind == N_FN && x->op != TOK_KW_CORE &&
					    !strncmp(x->name, "core.", 5)))
			continue;
		if (!(x->flags & NF_PUB) && (!d->private || x->kind == N_USE))
			continue;
		struct item *it = &p->items[p->n++];
		it->kind = item_kind(x);
		it->name = item_name(&d->a, x);
		it->line = item_line(x);
		it->comment = leading(&d->a, f, it->line, intro);
		it->signature = signature(d, tmp, x, it->name);
		if (!strcmp(it->name, "REQUIRES") && strchr(it->signature, '"')) {
			const char *r = strchr(it->signature, '"') + 1;
			p->availability = arena_strndup(&d->a, r, strcspn(r, "\""));
		}
		member_docs(&d->a, f, it, x, d->check); /* after removing private fields */
	}
	if (!p->n)
		return;
	if (d->last)
		d->last->next = p;
	else
		d->first = p;
	d->last = p;
	p->id = ++d->files;
	d->count += p->n;
}

/* Only complete programs and explicit run fences execute. Documentation
 * often contains type fragments and deliberately incomplete sketches. */
static void examples(struct docs *d, const char *path, const char *s)
{
	const char *fence = "```gyr";
	while ((s = strstr(s, fence))) {
		s += strlen(fence);
		int explicit_run = !strncmp(s, ",run", 4);
		if (explicit_run)
			s += 4;
		if (*s != '\n' && *s != '\r')
			continue;
		s += strspn(s, "\r\n");
		const char *end = strstr(s, "```");
		if (!end) {
			error_plain("doc: unterminated example in %s", path);
			return;
		}
		const char *code = arena_strndup(&d->a, s, (size_t)(end - s));
		s = end + 3;
		int tests = strstr(code, "#[test]") != NULL;
		if (!tests && !strstr(code, "fn main(") && !explicit_run)
			continue;
		char dir[4096];
		const char *tmp = getenv("TMPDIR");
		if (snprintf(dir, sizeof dir, "%s/gyr-doc.XXXXXX", tmp && *tmp ? tmp : "/tmp") >=
		    (int)sizeof dir || !mkdtemp(dir)) {
			error_plain("doc: cannot create example directory");
			return;
		}
		const char *file = lib_join(&d->a, dir, "example.gyr");
		FILE *src = fopen(file, "w");
		FILE *manifest = fopen(lib_join(&d->a, dir, "gyr.toml"), "w");
		int bad = !src || !manifest;
		if (manifest) {
			fputs("[project]\nname = \"example\"\n[target]\nhost = \"native\"\n", manifest);
			if (d->pk && d->pk->nfeatures) {
				fputs("[std]\nfeatures = [", manifest);
				for (int k = 0; k < d->pk->nfeatures; k++)
					fprintf(manifest, "%s\"%s\"", k ? ", " : "", d->pk->features[k]);
				fputs("]\n", manifest);
			}
			if (d->pk && d->package && *d->package && !d->standard) {
				char *abs = realpath(d->root, NULL);
				if (!abs || strpbrk(abs, "\"\r\n"))
					bad = 1;
				else
					fprintf(manifest, "[deps]\n%s = { path = \"%s\" }\n", d->package, abs);
				free(abs);
			}
			bad |= fclose(manifest) != 0;
		}
		if (src) {
			if (explicit_run && !tests && !strstr(code, "fn main("))
				fprintf(src, "fn main() {\n%s\n}\n", code);
			else
				fputs(code, src);
			bad |= fclose(src) != 0;
		}
		if (bad || doc_run_example(d->test, file, tests)) {
			error_plain("doc: example failed in %s", path);
			d->failed_examples++;
		} else {
			if (!d->test->json)
				printf("ok  %s\n", path);
			d->passed++;
		}
		lib_remove_tree(dir);
	}
}

static void read_source(const char *path, void *ctx)
{
	struct docs *d = ctx;
	if (d->standard && (strstr(path + d->strip, "/tests/") || strstr(path + d->strip, "/examples/")))
		return;
	if (d->standard && !d->test) {
		const char *src = strstr(path + d->strip, "/src/");
		d->tier = -1;
		d->availability = NULL;
		if (src) {
			const char *dir = arena_strndup(&d->a, path, (size_t)(src - path));
			const char *toml = lib_join(&d->a, dir, "gyr.toml");
			struct ct_package pk;
			if (lib_exists(toml) && !ct_package_load(toml, &pk)) {
				d->tier = pk.tier;
				d->availability = availability(&d->a, &pk);
			}
		}
	}
	int id = diag_load_file(path);
	if (id < 0) {
		d->failed = 1;
		return;
	}
	d->sources++;
	if (d->test) {
		const struct source_file *f = diag_file((uint32_t)id);
		for (uint32_t i = 0; i < f->nlines; ) {
			uint32_t start = i;
			while (i < f->nlines && !strncmp(line_start(f, i), "//", 2))
				i++;
			if (i > start)
				examples(d, path, comments(&d->a, f, start, i));
			else
				i++;
		}
		return;
	}
	arena tmp = {0};
	int before = diag_error_count();
	uint32_t n;
	struct token *t = lex(&tmp, (uint32_t)id, &n);
	struct node *root = parse_file(&tmp, &d->names, (uint32_t)id, t, n);
	if (diag_error_count() == before)
		collect(d, &tmp, root, (uint32_t)id);
	arena_free(&tmp);
}

/* Escape all source-derived text, including paths, before inserting it
 * into HTML. Markdown signatures are literal fenced code. */
static void escape_n(FILE *out, const char *s, size_t n)
{
	for (size_t i = 0; i < n; i++, s++) {
		switch (*s) {
		case '&': fputs("&amp;", out); break;
		case '<': fputs("&lt;", out); break;
		case '>': fputs("&gt;", out); break;
		default: fputc(*s, out);
		}
	}
}

static void escape(FILE *out, const char *s)
{
	escape_n(out, s, strlen(s));
}

static int by_symbol(const void *a, const void *b)
{
	const struct symbol *x = a, *y = b;
	int c = strcmp(x->key, y->key);
	if (!c)
		c = strcmp(x->path, y->path);
	return c ? c : strcmp(x->signature, y->signature);
}

static void index_docs(struct docs *d)
{
	d->symbols = arena_alloc(&d->a, (d->count + 1) * sizeof *d->symbols);
	size_t k = 0;
	for (struct page *p = d->first; p; p = p->next)
		for (uint32_t i = 0; i < p->n; i++) {
			const struct item *it = &p->items[i];
			d->symbols[k++] = (struct symbol){qualified(&d->a, p->module, it->name),
				it->signature, p->path, p->id, i};
		}
	qsort(d->symbols, k, sizeof *d->symbols, by_symbol);
}

static const struct symbol *lookup(const struct docs *d, const char *key)
{
	size_t lo = 0, hi = d->count;
	while (lo < hi) {
		size_t mid = lo + (hi - lo) / 2;
		if (strcmp(d->symbols[mid].key, key) < 0)
			lo = mid + 1;
		else
			hi = mid;
	}
	return lo < d->count && !strcmp(d->symbols[lo].key, key) ? &d->symbols[lo] : NULL;
}

static const struct symbol *resolve(const struct docs *d, const struct page *p, const char *s, size_t n)
{
	char key[1024];
	size_t first = 0;
	while (first < n && s[first] != '.')
		first++;
	const char *base = first == n ? p->module : "";
	for (const struct import *u = p->imports; u; u = u->next)
		if (strlen(u->alias) == first && !strncmp(s, u->alias, first)) {
			base = u->path;
			s += first;
			n -= first;
			if (n && *s == '.') {
				n--;
				s++;
			}
			break;
		}
	if (strlen(base) + n + 6 >= sizeof key)
		return NULL;
	snprintf(key, sizeof key, "std.%s%s%.*s", base, *base && n ? "." : "", (int)n, s);
	const struct symbol *sym = lookup(d, key + 4);
	return sym ? sym : lookup(d, key);
}

/* Resolve a signature's dotted paths through that file's use tree. Keep
 * unresolvable paths literal, including the declaration's own name. */
static void linked(FILE *out, const struct docs *d, const struct page *p, uint32_t i)
{
	const char *s = p->items[i].signature;
	while (*s) {
		if (*s == '"' || *s == '\'') {
			const char *start = s++;
			while (*s && *s != *start) {
				if (*s == '\\' && s[1])
					s++;
				s++;
			}
			s += *s != 0;
			escape_n(out, start, (size_t)(s - start));
			continue;
		}
		if (!isalpha((unsigned char)*s) && *s != '_') {
			escape_n(out, s++, 1);
			continue;
		}
		size_t n = 1;
		while (isalnum((unsigned char)s[n]) || s[n] == '_' || s[n] == '.')
			n++;
		const struct symbol *sym = resolve(d, p, s, n);
		if (sym && (sym->page != p->id || sym->item != i))
			fprintf(out, "<a class=\"ref\" href=\"#f%u-%u\">%.*s</a>", sym->page,
				sym->item, (int)n, s);
		else
			escape_n(out, s, n);
		s += n;
	}
}

static void badges(FILE *out, const struct page *p, int md)
{
	if (p->tier < 0 && !p->availability)
		return;
	fputs(md ? "**" : "<div class=\"availability\">", out);
	if (p->tier >= 0)
		fprintf(out, "Tier %d+", p->tier);
	if (p->availability) {
		if (p->tier >= 0)
			fputs(" · ", out);
		escape(out, p->availability);
	}
	fputs(md ? "**\n\n" : "</div>\n", out);
}

/* Reflow prose, keeping paragraph breaks and four-space examples like
 * those in std/. Markdown already understands indented code blocks. */
static void prose(FILE *out, const char *s, int md)
{
	while (*s) {
		s += strspn(s, "\n");
		if (!*s)
			break;
		int code = !strncmp(s, "    ", 4);
		if (!md)
			fputs(code ? "<pre><code>" : "<p>", out);
		for (;;) {
			size_t n = strcspn(s, "\n");
			if (md && code)
				fwrite(s, 1, n, out);
			else {
				size_t skip = code && n ? 4 : 0;
				escape_n(out, s + skip, n - skip);
			}
			s += n;
			if (*s)
				s++;
			/* Keep a blank line between two lines of example code. */
			const char *next = code && *s == '\n' ? s + 1 : s;
			if (!*next || *next == '\n' || code != !strncmp(next, "    ", 4))
				break;
			fputc('\n', out);
		}
		fputs(md ? "\n\n" : code ? "</code></pre>\n" : "</p>\n", out);
	}
}

static const char empty[] = "No public declarations found. Use --private to include internal declarations.";

static void markdown(FILE *out, const struct docs *d)
{
	fputs("# Gyr API reference\n", out);
	if (!d->first)
		fprintf(out, "\n%s\n", empty);
	for (const struct page *p = d->first; p; p = p->next) {
		fputs(p == d->first ? "\n## " : "## ", out);
		escape(out, p->path);
		fputs("\n\n", out);
		badges(out, p, 1);
		prose(out, p->intro, 1);
		for (uint32_t i = 0; i < p->n; i++) {
			const struct item *it = &p->items[i];
			fprintf(out, "### %s `%s`\n\n```gyr\n%s\n```\n", it->kind, it->name, it->signature);
			if (*it->comment || it->nmembers || i + 1 < p->n || p->next)
				fputc('\n', out);
			prose(out, it->comment, 1);
			for (uint32_t j = 0; j < it->nmembers; j++) {
				fprintf(out, "**`%s`** ", it->members[j].name);
				prose(out, it->members[j].comment, 1);
			}
		}
	}
}

static const char style[] =
	":root{color-scheme:light dark;--paper:#fff;--ink:#172139;--text:#414f67;--sub:#5e6b83;\n"
	"--rule:#dfe4ed;--panel:#f5f7fb;--accent:#3156cb;--wash:#e5ecff;\n"
	"--mono:ui-monospace,\"SFMono-Regular\",Consolas,\"Liberation Mono\",monospace}\n"
	"@media(prefers-color-scheme:dark){:root{--paper:#101521;--ink:#edf2ff;--text:#c0cbe0;\n"
	"--sub:#a4b2cb;--rule:#2e394e;--panel:#192133;--accent:#99b5ff;--wash:#25365a}}\n"
	"*{box-sizing:border-box}\n"
	"body{margin:auto;max-width:1240px;color:var(--ink);background:var(--paper);\n"
	"font:16px/1.65 system-ui,sans-serif;display:grid;grid-template-columns:296px 1fr;overflow-wrap:anywhere}\n"
	"a{color:inherit;text-decoration:none}\n"
	"a:hover,article:target h3{color:var(--accent)}\n"
	":focus-visible{outline:2px solid var(--accent);outline-offset:2px}\n"
	"aside{position:sticky;top:0;height:100vh;display:flex;flex-direction:column;\n"
	"padding:36px 24px 12px;border-right:1px solid var(--rule);min-width:0}\n"
	"h1,h2,h3{line-height:1.2;letter-spacing:-.04em;margin:0}\n"
	"h1{display:flex;align-items:center;gap:10px;font-size:25px}\n"
	"h1 span{font-size:14px;font-weight:500;letter-spacing:0;color:var(--sub);\n"
	"border-left:1px solid var(--rule);margin-left:4px;padding-left:14px}\n"
	"svg{color:var(--accent);flex:none}\n"
	"label{position:relative;margin:28px 0 20px}\n"
	"label svg,kbd{position:absolute;top:50%;transform:translateY(-50%);color:var(--sub);pointer-events:none}\n"
	"label svg{left:12px}\n"
	"kbd{right:11px;padding:2px 6px;border:1px solid var(--rule);border-radius:4px;font:12px var(--mono)}\n"
	"input{font:inherit;font-size:14px;width:100%;padding:8px 10px 8px 38px;\n"
	"color:inherit;background:var(--panel);border:1px solid var(--rule);border-radius:8px}\n"
	"input:focus+kbd,input:not(:placeholder-shown)+kbd{display:none}\n"
	"button{display:none}\n"
	"nav{min-height:0;overflow:auto;overscroll-behavior:contain;font-size:14px;\n"
	"margin-right:-16px;padding:4px 12px 4px 4px;scrollbar-gutter:stable;\n"
	"scrollbar-width:thin;scrollbar-color:color-mix(in srgb,var(--sub) 45%,transparent) transparent}\n"
	"nav::-webkit-scrollbar{width:6px}\n"
	"nav::-webkit-scrollbar-track{background:transparent}\n"
	"nav::-webkit-scrollbar-thumb{background:var(--rule);border-radius:6px}\n"
	"nav::-webkit-scrollbar-thumb:hover{background:var(--sub)}\n"
	"summary{cursor:pointer;display:grid;grid-template-columns:12px minmax(0,1fr);gap:10px;\n"
	"align-items:center;font-weight:600;line-height:1.4;padding:8px 0;list-style:none;border-radius:4px}\n"
	"summary strong{font-weight:inherit}summary:hover{color:var(--accent)}\n"
	"summary span{display:block;color:var(--sub);font-size:12px;font-weight:400;margin-bottom:2px}\n"
	"summary::-webkit-details-marker{display:none}\n"
	"summary:before{content:\"\";width:7px;height:7px;justify-self:center;\n"
	"border:solid var(--sub);border-width:0 1.5px 1.5px 0;transform:rotate(-45deg)}\n"
	"details[open] summary:before{transform:rotate(45deg)}\n"
	"nav a:not([hidden]){display:block;color:var(--sub);padding:6px 14px;margin-left:5px;\n"
	"border-left:2px solid var(--rule);font:13px/1.6 var(--mono);border-radius:0 5px 5px 0}\n"
	"nav a:is(:hover,.active):not([hidden]){background:var(--wash);border-color:var(--accent);color:var(--accent)}\n"
	"details{margin-bottom:4px}\n";

static const char content_style[] =
	"main{padding:48px clamp(32px,6vw,84px) 25vh;min-width:0}\n"
	"section+section{margin-top:80px}\n"
	"section,article{scroll-margin:32px}\n"
	"h2{font-size:clamp(34px,4vw,48px);letter-spacing:-.055em}\n"
	"h2 span{display:block;color:var(--sub);font:14px/1.5 var(--mono);letter-spacing:0;margin-bottom:8px}\n"
	"p{color:var(--text);margin:16px 0 0;max-width:72ch}\n"
	"header{padding-bottom:36px}\n"
	"article{padding:32px 0 36px;border-top:1px solid var(--rule)}\n"
	"h3{display:flex;align-items:baseline;gap:.55em;font:600 22px/1.35 var(--mono)}\n"
	"h3 span{color:var(--accent);font-weight:500;flex:none}\n"
	"small{font:13px system-ui,sans-serif;letter-spacing:0;color:var(--sub);margin-left:auto;white-space:nowrap}\n"
	"pre{white-space:pre-wrap;padding:17px 20px;background:var(--panel);border-radius:8px;\n"
	"color:var(--ink);margin:16px 0 0;font:14px/1.7 var(--mono);tab-size:4}\n"
	".ref{color:var(--accent);text-decoration:underline;text-underline-offset:3px}\n"
	".availability{display:inline-block;margin-top:12px;padding:2px 8px;border-radius:5px;\n"
	"background:var(--wash);color:var(--accent);font-size:13px}\n"
	"code{font:inherit}\n"
	"header pre{background:#192640;color:#e5edff;margin:24px 0;padding:22px 24px}\n"
	"header pre:last-child{margin-bottom:0}\n"
	"dl{margin:22px 0 0;display:grid;grid-template-columns:fit-content(35%) 1fr;gap:10px 24px}\n"
	"dt{font:600 14px/1.8 var(--mono)}\n"
	"dd,dd p:first-child{margin:0}\n"
	"@media(max-width:760px){\n"
	"body{display:block}\n"
	"aside{height:auto;position:static;z-index:1;background:var(--paper);border:0;\n"
	"border-bottom:1px solid var(--rule);padding:14px 20px}\n"
	"button:not([hidden]){display:block;margin-left:auto;border:1px solid var(--rule);background:var(--paper);\n"
	"font:500 14px system-ui;color:var(--accent);padding:8px 12px;border-radius:7px;cursor:pointer}\n"
	"aside.interactive{position:sticky}aside.closed>:not(h1){display:none}\n"
	"label{margin:16px 0 8px}\n"
	"input{font-size:16px}\n"
	"kbd{display:none}\n"
	"nav{max-height:45vh}\n"
	"main{padding:28px 20px 15vh}\n"
	"section,article{scroll-margin:84px}\n"
	"h3{font-size:18px}\n"
	"pre,header pre{font-size:13px;padding:14px}\n"
	"article{padding:24px 0}\n"
	"}\n"
	"@media print{body{display:block}aside{display:none}main{padding:0}article{break-inside:avoid}\n"
	"header pre{background:none;color:inherit}}\n";

/* The whole reference and index work without scripting. Search only
 * filters the index, so following a link never hides nearby declarations. */
static const char search[] =
	"<script>\n"
	"const q=document.querySelector('input'),groups=[...document.querySelectorAll('details')];\n"
	"const side=document.querySelector('aside'),btn=side.querySelector('button');\n"
	"function menu(open){side.classList.toggle('closed',!open);btn.setAttribute('aria-expanded',String(open));"
	"btn.textContent=open?'Close':'Index'}\n"
	"side.classList.add('interactive');btn.hidden=q.parentElement.hidden=false;menu(false);\n"
	"btn.onclick=()=>menu(side.classList.contains('closed'));\n"
	"side.querySelector('nav').onclick=e=>{if(e.target.closest('a'))menu(false)};\n"
	"q.oninput=()=>{const term=q.value.trim().toLowerCase();let any=false;\n"
	" for(const g of groups){let found=false;const all=g.firstElementChild.textContent.toLowerCase().includes(term);\n"
	"  for(const a of g.querySelectorAll('a')){a.hidden=!all&&!(g.dataset.module+'.'+a.textContent).toLowerCase().includes(term);"
	"found ||= !a.hidden}\n"
	"  g.hidden=!found;g.open=term?found:g===groups[0];any ||= found}\n"
	" document.querySelector('aside p').hidden=any};\n"
	"document.addEventListener('keydown',e=>{if(e.key==='/'&&!e.metaKey&&!e.ctrlKey&&document.activeElement!==q)"
	"{e.preventDefault();menu(true);q.focus()}else if(e.key==='Escape'){q.value='';q.oninput();q.blur();menu(false)}});\n"
	"function mark(){for(const a of document.querySelectorAll('nav a')){const on=a.hash===(location.hash||'#f1');"
	"a.classList.toggle('active',on);if(on)a.parentElement.open=true}}\n"
	"window.addEventListener('hashchange',mark);mark();\n"
	"</script>\n";

static void file_label(FILE *out, const char *path)
{
	const char *base = strrchr(path, '/');
	if (base) {
		fputs("<span>", out);
		escape_n(out, path, (size_t)(base - path + 1));
		fputs("</span>", out);
	}
	escape(out, base ? base + 1 : path);
}

static void html(FILE *out, const struct docs *d)
{
	fputs("<!doctype html>\n<html lang=\"en\"><head><meta charset=\"utf-8\">\n"
	      "<meta name=\"viewport\" content=\"width=device-width, initial-scale=1\">\n<title>", out);
	if (d->first) {
		escape(out, d->first->path);
		fputs(" · ", out);
	}
	fputs("Gyr API reference</title>\n<style>\n", out);
	fputs(style, out);
	fputs(content_style, out);
	fputs("</style></head>\n<body><aside><h1>"
	      "<svg width=\"28\" height=\"28\" viewBox=\"0 0 28 28\" aria-hidden=\"true\">"
	      "<path fill=\"currentColor\" d=\"M9 2h19l-3 6H6zm-4 9h10l-3 6H2zm12 0h7l-7 15H0l3-6h10z\"/>"
	      "</svg>Gyr <span>API reference</span><button hidden aria-controls=\"index\">Index</button></h1>\n"
	      "<label hidden><svg width=\"17\" height=\"17\" viewBox=\"0 0 20 20\" fill=\"none\" "
	      "stroke=\"currentColor\" stroke-width=\"1.7\" aria-hidden=\"true\"><circle cx=\"8\" cy=\"8\" r=\"6\"/>"
	      "<path d=\"M13 13l5 5\"/></svg><input type=\"search\" aria-label=\"Search files and symbols\" "
	      "placeholder=\"Search symbols\"><kbd aria-hidden=\"true\">/</kbd></label>\n"
	      "<p hidden role=\"status\">No matches</p><nav id=\"index\" aria-label=\"Files and symbols\">\n", out);
	for (const struct page *p = d->first; p; p = p->next) {
		fprintf(out, "<details%s data-module=\"", p == d->first ? " open" : "");
		for (const char *s = p->module; *s; s++)
			if (isalnum((unsigned char)*s) || *s == '_' || *s == '.')
				fputc(*s, out);
		fputs("\">", out);
		fputs("<summary><strong>", out);
		file_label(out, p->path);
		fputs("</strong></summary>\n", out);
		fprintf(out, "<a href=\"#f%u\">Overview</a>\n", p->id);
		for (uint32_t i = 0; i < p->n; i++)
			fprintf(out, "<a href=\"#f%u-%u\">%s</a>\n", p->id, i, p->items[i].name);
		fputs("</details>\n", out);
	}
	fputs("</nav></aside>\n<main>\n", out);
	if (!d->first)
		prose(out, empty, 0);
	for (const struct page *p = d->first; p; p = p->next) {
		fprintf(out, "<section id=\"f%u\"><header><h2>", p->id);
		file_label(out, p->path);
		fputs("</h2>\n", out);
		badges(out, p, 0);
		prose(out, p->intro, 0);
		fputs("</header>\n", out);
		for (uint32_t i = 0; i < p->n; i++) {
			const struct item *it = &p->items[i];
			fprintf(out, "<article id=\"f%u-%u\"><h3><span>%s</span><a href=\"#f%u-%u\">%s</a>"
				"<small>Line %u</small></h3>\n<pre><code>",
				p->id, i, it->kind, p->id, i, it->name, it->line);
			linked(out, d, p, i);
			fputs("</code></pre>\n", out);
			prose(out, it->comment, 0);
			if (it->nmembers) {
				fputs("<dl>\n", out);
				for (uint32_t j = 0; j < it->nmembers; j++) {
					fprintf(out, "<dt>%s</dt><dd>", it->members[j].name);
					prose(out, it->members[j].comment, 0);
					fputs("</dd>\n", out);
				}
				fputs("</dl>\n", out);
			}
			fputs("</article>\n", out);
		}
		fputs("</section>\n", out);
	}
	fputs("</main>\n", out);
	if (d->first)
		fputs(search, out);
	fputs("</body></html>\n", out);
}

static void read_path(struct docs *d, const char *path)
{
	struct stat st;
	const char *base = strrchr(path, '/');
	d->strip = *path == '/' ? (size_t)(base + 1 - path) : 0;
	d->package = d->root = d->availability = NULL;
	d->pk = NULL;
	d->tier = -1;
	if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
		read_source(path, d);
		return;
	}
	size_t n = strlen(path);
	while (n > 1 && path[n - 1] == '/')
		n--;
	const char *dir = arena_strndup(&d->a, path, n);
	d->root = dir;
	const char *toml = lib_join(&d->a, dir, "gyr.toml");
	if (d->standard)
		d->package = "std";
	else if (!lib_exists(toml)) {
		const char *leaf = strrchr(dir, '/');
		leaf = leaf ? leaf + 1 : dir;
		if (strcmp(leaf, ".") && strcmp(leaf, "src") && strspn(leaf,
		    "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ_0123456789") == strlen(leaf))
			d->package = leaf;
	} else {
		struct ct_package *pk = arena_alloc(&d->a, sizeof *pk);
		if (ct_package_load(toml, pk))
			d->failed = 1;
		d->pk = pk;
		d->package = pk->name;
		d->tier = pk->tier;
		d->availability = availability(&d->a, pk);
		const char *src = lib_join(&d->a, dir, "src");
		if (!stat(src, &st) && S_ISDIR(st.st_mode))
			dir = src;
	}
	if (d->test) {
		const char *readme = lib_join(&d->a, d->root, "README.md");
		if (lib_exists(readme)) {
			int id = diag_load_file(readme);
			if (id >= 0)
				examples(d, readme, diag_file((uint32_t)id)->text);
		}
	}
	d->strip = d->prefix || *path == '/' || !strcmp(path, ".") ? n + 1 : 0;
	if (driver_each_source(dir, "doc", read_source, d) != 0)
		d->failed = 1;
}

static void read_all(struct docs *d, const char *std, const char *lib)
{
	if (std) {
		d->prefix = "std";
		d->standard = 1;
		read_path(d, std);
		d->standard = 0;
	}
	if (lib)
		for (struct lib_dir *p = lib_dirs(&d->a, lib); p; p = p->next) {
			if (!lib_exists(lib_join(&d->a, p->path, "gyr.toml")))
				continue;
			d->prefix = lib_join(&d->a, "lib", p->name);
			read_path(d, p->path);
		}
	d->prefix = NULL;
}

static void free_docs(struct docs *d)
{
	intern_free(&d->names);
	arena_free(&d->a);
}

void doc_modules(const char *dir, struct jw *w, int human)
{
	struct docs d = {0};
	intern_init(&d.names);
	read_path(&d, dir);
	for (struct page *p = d.first; p; p = p->next) {
		struct page *q = d.first;
		while (q != p && strcmp(q->module, p->module))
			q = q->next;
		if (q == p) {
			jw_str(w, p->module);
			if (human)
				printf(" %s", p->module);
		}
	}
	free_docs(&d);
}

static void snapshot(FILE *out, const struct docs *d)
{
	struct jw w = {0};
	jw_obj(&w);
	jw_key(&w, "symbols");
	jw_arr(&w);
	for (const struct page *p = d->first; p; p = p->next)
		for (uint32_t i = 0; i < p->n; i++) {
			const struct item *it = &p->items[i];
			jw_obj(&w);
			lib_string(&w, "module", p->module);
			lib_string(&w, "name", it->name);
			lib_string(&w, "kind", it->kind);
			lib_string(&w, "signature", it->signature);
			lib_string(&w, "file", p->path);
			jw_key(&w, "line");
			jw_int(&w, it->line);
			if (p->tier >= 0) {
				jw_key(&w, "tier");
				jw_int(&w, p->tier);
			}
			if (p->availability)
				lib_string(&w, "availability", p->availability);
			jw_end(&w);
		}
	jw_end(&w);
	jw_end(&w);
	fprintf(out, "%s\n", w.buf);
	jw_free(&w);
}

static int check_docs(struct docs *d, int json)
{
	struct jw w = {0};
	jw_obj(&w);
	jw_key(&w, "missing");
	jw_arr(&w);
	size_t missing = 0, total = 0;
	for (struct page *p = d->first; p; p = p->next)
		for (uint32_t i = 0; i < p->n; i++) {
			const struct item *it = &p->items[i];
			for (uint32_t k = 0; k <= it->nmembers; k++) {
				const struct member *m = k ? &it->members[k - 1] : NULL;
				const char *text = m ? m->comment : it->comment;
				total++;
				if (text[strspn(text, " \t\r\n")])
					continue;
				missing++;
				const char *name = m ? qualified(&d->a, it->name, m->name) : it->name;
				uint32_t line = m ? m->line : it->line;
				if (!json)
					printf("%s:%u: missing documentation for %s %s\n", p->path,
					       line, m ? "member" : it->kind, name);
				jw_obj(&w);
				lib_string(&w, "file", p->path);
				lib_string(&w, "name", name);
				jw_key(&w, "line");
				jw_int(&w, line);
				jw_end(&w);
			}
		}
	jw_end(&w);
	jw_end(&w);
	if (json)
		puts(w.buf);
	else
		printf("%zu of %zu declarations missing documentation\n", missing, total);
	jw_free(&w);
	return missing ? EXIT_ERRORS : 0;
}

static int write_doc(const struct docs *d, const char *path, int md, int json)
{
	FILE *out = stdout;
	if (strcmp(path, "-")) {
		struct stat dst, src;
		if (stat(path, &dst) == 0) {
			for (uint32_t i = 0; i < diag_file_count(); i++) {
#ifdef _WIN32
				(void)src;   /* the UCRT's st_ino is 0 for every file */
				if (gyr_same_file(diag_file(i)->name, path)) {
#else
				if (stat(diag_file(i)->name, &src) == 0 && dst.st_dev == src.st_dev &&
				    dst.st_ino == src.st_ino) {
#endif
					error_plain("doc: output '%s' is an input file", path);
					return EXIT_USAGE;
				}
			}
		}
		out = fopen(path, "w");
		if (!out) {
			error_plain("doc: cannot open '%s' for writing", path);
			return EXIT_USAGE;
		}
	}
	if (json)
		snapshot(out, d);
	else if (md)
		markdown(out, d);
	else
		html(out, d);
	int failed = ferror(out);
	if ((out == stdout ? fflush(out) : fclose(out)) != 0 || failed) {
		error_plain("doc: cannot write '%s'", path);
		return EXIT_ERRORS;
	}
	return EXIT_OK;
}

int cmd_doc(const struct opts *o)
{
	const char *path = o->output;
	const char *ext = path ? strrchr(path, '.') : NULL;
	const char *fmt = o->doc_format;
	int json = o->json || (fmt ? !strcmp(fmt, "json") : ext && !strcmp(ext, ".json"));
	int md = fmt ? !strcmp(fmt, "md") || !strcmp(fmt, "markdown") :
		ext && (!strcmp(ext, ".md") || !strcmp(ext, ".markdown"));
	if (fmt && !md && strcmp(fmt, "json") && strcmp(fmt, "html")) {
		error_plain("doc: unknown format '%s' (use html, md or json)", fmt);
		return EXIT_USAGE;
	}
	if ((o->doc_test && o->fmt_check) || (o->doc_all && o->ninputs)) {
		error_plain("doc: use --test and --check separately, and --all without paths");
		return EXIT_USAGE;
	}
	if (!path)
		path = json ? "-" : md ? "doc.md" : "doc.html";
	struct docs d = {.private = o->doc_private, .check = o->fmt_check, .test = o->doc_test ? o : NULL};
	intern_init(&d.names);
	if (o->doc_all) {
		char lib[4096];
		const char *std = driver_std_dir(o);
		if (!std || deps_lib_dir(std, lib, sizeof lib))
			error_plain("doc: cannot locate std and lib");
		else
			read_all(&d, std, lib);
	} else if (!o->ninputs)
		read_path(&d, ".");
	for (int k = 0; k < o->ninputs; k++)
		read_path(&d, o->inputs[k]);
	if (!d.failed && !d.sources && !o->doc_test) {
		error_plain("doc: no .gyr files found");
		d.failed = 1;
	}
	int rc = d.failed ? EXIT_USAGE : diag_error_count() ? EXIT_ERRORS : 0;
	if (o->doc_test) {
		printf(o->json ? "{\"passed\":%u,\"failed\":%u}\n" : "%u passed, %u failed\n",
		       d.passed, d.failed_examples);
	} else if (!rc && o->fmt_check)
		rc = check_docs(&d, json);
	else if (!rc) {
		index_docs(&d);
		rc = write_doc(&d, path, md, json);
	}
	free_docs(&d);
	diag_summary();
	return rc;
}

/* Accept a snapshot as well as a Git revision. Use the same keys for
 * both, so a file move within one module is not a removal. */
static int api_read(struct docs *d, const char *ref)
{
	intern_init(&d->names);
	struct stat st;
	if (!stat(ref, &st) && S_ISREG(st.st_mode)) {
		int id = diag_load_file(ref);
		if (id < 0)
			return -1;
		const struct source_file *f = diag_file((uint32_t)id);
		char err[256] = "";
		struct json *root = json_parse(&d->a, f->text, f->len, err, sizeof err);
		const struct json *items = root ? json_get(root, "symbols") : NULL;
		if (!items || items->kind != JSON_ARRAY) {
			error_plain("api: invalid snapshot '%s' %s", ref, err);
			return -1;
		}
		d->count = items->n;
		d->symbols = arena_alloc(&d->a, (d->count + 1) * sizeof *d->symbols);
		for (uint32_t i = 0; i < items->n; i++) {
			const struct json *it = items->v[i];
			const char *module = json_get_str(it, "module"), *name = json_get_str(it, "name");
			const char *sig = json_get_str(it, "signature"), *file = json_get_str(it, "file");
			if (!module || !name || !sig || !file) {
				error_plain("api: invalid symbol %u in '%s'", i, ref);
				return -1;
			}
			d->symbols[i] = (struct symbol){qualified(&d->a, module, name), sig, file, 0, 0};
		}
		qsort(d->symbols, d->count, sizeof *d->symbols, by_symbol);
		return 0;
	}
	struct revision rev = {0};
	if (revision_open(&rev, ref))
		return -1;
	const char *std = lib_join(&d->a, rev.dir, "std"), *lib = lib_join(&d->a, rev.dir, "lib");
	if (!lib_exists(lib_join(&d->a, rev.dir, "gyr.toml")) && (lib_exists(std) || lib_exists(lib)))
		read_all(d, lib_exists(std) ? std : NULL, lib_exists(lib) ? lib : NULL);
	else
		read_path(d, rev.dir);
	revision_close(&rev);
	index_docs(d);
	return d->failed || diag_error_count() ? -1 : 0;
}

int cmd_api(const struct opts *o)
{
	if (o->ninputs && !strcmp(o->inputs[0], "snapshot")) {
		struct opts d = *o;
		d.json = 1;
		d.ninputs--;
		for (int i = 0; i < d.ninputs; i++)
			d.inputs[i] = o->inputs[i + 1];
		if (!d.ninputs && !lib_exists("gyr.toml") && lib_exists("std") && lib_exists("lib"))
			d.doc_all = 1;
		return cmd_doc(&d);
	}
	if (o->ninputs != 3 || strcmp(o->inputs[0], "diff")) {
		error_plain("expected gyr api snapshot [PATH...] or gyr api diff OLD NEW");
		return EXIT_USAGE;
	}
	struct docs a = {0}, b = {0};
	int rc = EXIT_ERRORS;
	if (api_read(&a, o->inputs[1]) || api_read(&b, o->inputs[2]))
		goto done;
	struct jw w = {0};
	jw_obj(&w);
	jw_key(&w, "changes");
	jw_arr(&w);
	size_t breaking = 0, added = 0;
	for (size_t i = 0, j = 0; i < a.count || j < b.count; ) {
		const struct symbol *x = i < a.count ? &a.symbols[i] : NULL;
		const struct symbol *y = j < b.count ? &b.symbols[j] : NULL;
		int c = !x ? 1 : !y ? -1 : strcmp(x->key, y->key);
		i += c <= 0;
		j += c >= 0;
		if (!c && !strcmp(x->signature, y->signature))
			continue;
		const char *action = c < 0 ? "removed" : c > 0 ? "added" : "changed";
		const char *key = c > 0 ? y->key : x->key;
		breaking += c <= 0;
		added += c > 0;
		jw_obj(&w);
		lib_string(&w, "change", action);
		lib_string(&w, "symbol", key);
		if (c <= 0)
			lib_string(&w, "before", x->signature);
		if (c >= 0)
			lib_string(&w, "after", y->signature);
		jw_end(&w);
		if (!o->json) {
			printf("%s %s\n", action, key);
			if (c <= 0)
				printf("- %s\n", x->signature);
			if (c >= 0)
				printf("+ %s\n", y->signature);
		}
	}
	jw_end(&w);
	jw_key(&w, "breaking");
	jw_int(&w, (int64_t)breaking);
	jw_end(&w);
	if (o->json)
		puts(w.buf);
	else
		printf("%zu potentially breaking, %zu added\n", breaking, added);
	jw_free(&w);
	rc = breaking ? EXIT_ERRORS : 0;
done:
	free_docs(&a);
	free_docs(&b);
	return rc;
}
