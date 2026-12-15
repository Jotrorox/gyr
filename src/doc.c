/* gyr doc: parse each file independently, keeping just the API and its
 * comments. No target, import resolution or comptime execution required. */
#include "ast.h"
#include "driver.h"

#include <stdio.h>
#include <string.h>
#include <sys/stat.h>

struct member {
	const char *name, *comment;
};

struct item {
	const char *kind, *name, *signature, *comment;
	struct member *members;
	uint32_t line, nmembers;
};

struct page {
	struct page *next;
	const char *path, *intro;
	uint32_t n, id;
	struct item items[];
};

struct docs {
	arena a;
	intern_table names;
	struct page *first, *last;
	uint32_t files;
	int private, failed;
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
static void member_docs(arena *a, const struct source_file *f, struct item *it, const struct node *x)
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
			if (strncmp(s, "//", 2))
				continue;
			s += 2;
			s += strspn(s, " \t");
			text = arena_strndup(a, s, strcspn(s, "\r\n"));
		}
		if (!it->members)
			it->members = arena_alloc(a, x->n * sizeof *it->members);
		it->members[it->nmembers++] = (struct member){m->name, text};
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

static void collect(struct docs *d, arena *tmp, const struct node *root, uint32_t id)
{
	const struct source_file *f = diag_file(id);
	struct page *p = arena_alloc(&d->a, sizeof *p + root->n * sizeof *p->items);
	p->path = f->name + d->strip;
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
		member_docs(&d->a, f, it, x); /* after removing private fields */
	}
	if (!p->n)
		return;
	if (d->last)
		d->last->next = p;
	else
		d->first = p;
	d->last = p;
	p->id = ++d->files;
}

static void read_source(const char *path, void *ctx)
{
	struct docs *d = ctx;
	int id = diag_load_file(path);
	if (id < 0) {
		d->failed = 1;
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
	"  for(const a of g.querySelectorAll('a')){a.hidden=!all&&!a.textContent.toLowerCase().includes(term);"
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
		fputs(p == d->first ? "<details open>" : "<details>", out);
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
		prose(out, p->intro, 0);
		fputs("</header>\n", out);
		for (uint32_t i = 0; i < p->n; i++) {
			const struct item *it = &p->items[i];
			fprintf(out, "<article id=\"f%u-%u\"><h3><span>%s</span><a href=\"#f%u-%u\">%s</a>"
				"<small>Line %u</small></h3>\n<pre><code>",
				p->id, i, it->kind, p->id, i, it->name, it->line);
			escape(out, it->signature);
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
	if (stat(path, &st) != 0 || !S_ISDIR(st.st_mode)) {
		read_source(path, d);
		return;
	}
	size_t n = strlen(path);
	while (n > 1 && path[n - 1] == '/')
		n--;
	char *dir = arena_alloc(&d->a, n + sizeof "/gyr.toml");
	memcpy(dir, path, n);
	/* A project or package documents src/, excluding tests and examples. */
	strcpy(dir + n, "/gyr.toml");
	if (stat(dir, &st) == 0) {
		strcpy(dir + n, "/src");
		if (stat(dir, &st) != 0 || !S_ISDIR(st.st_mode))
			dir[n] = 0;
	} else {
		dir[n] = 0;
	}
	d->strip = *path == '/' || !strcmp(path, ".") ? n + 1 : 0;
	if (driver_each_source(dir, "doc", read_source, d) != 0)
		d->failed = 1;
}

static int write_doc(const struct docs *d, const char *path, int md)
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
	if (md)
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
	int md = ext && (!strcmp(ext, ".md") || !strcmp(ext, ".markdown"));
	if (fmt) {
		md = !strcmp(fmt, "md") || !strcmp(fmt, "markdown");
		if (!md && strcmp(fmt, "html")) {
			error_plain("doc: unknown format '%s' (use html or md)", fmt);
			return EXIT_USAGE;
		}
	}
	if (!path)
		path = md ? "doc.md" : "doc.html";
	struct docs d = {.private = o->doc_private};
	intern_init(&d.names);
	if (!o->ninputs)
		read_path(&d, ".");
	for (int k = 0; k < o->ninputs; k++)
		read_path(&d, o->inputs[k]);
	if (!d.failed && !diag_file_count()) {
		error_plain("doc: no .gyr files found");
		d.failed = 1;
	}
	int rc = d.failed ? EXIT_USAGE : diag_error_count() ? EXIT_ERRORS : write_doc(&d, path, md);
	intern_free(&d.names);
	arena_free(&d.a);
	diag_summary();
	return rc;
}
