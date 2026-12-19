/* What a standard-library module needs of the part (docs/dma.md §7).
 *
 * A module of the standard library that exists only where the part has
 * some capability states it: a top-level `pub const REQUIRES: Str =
 * "NAME"`, NAME a flag of hal.device's Caps (`dma`). hal.dma has its code
 * in dma.arm.gyr and, for every other family, a dma.gyr that holds nothing
 * but that constant. Before names are resolved, the front end looks for
 * it in every loaded module and reads the part's CAPS from its manifest's
 * tree (as driver.c reads EXEC and datastacks); a flag the part does not
 * set is one error at the `use` that brings the module in, and nothing
 * is resolved, so the program gets that error and no cascade of names a
 * missing file would leave undefined. Without a device nothing is
 * checked. A module not written for a host's operating system yet holds,
 * in its file for that OS, `pub const PENDING: Str = "WHY"` instead
 * (docs/os.md §7): its use is one error giving WHY. */

#include "modreq.h"

#include "ast.h"
#include "comptime.h"
#include "diag.h"
#include "resolve.h"

#include <stdlib.h>
#include <string.h>

/* The `use` of module m, in the root module first. */
static const struct node *use_of(const struct node *t, const struct module *m, int depth)
{
	if (!t || depth > 64)
		return NULL;
	for (uint32_t i = 0; i < t->n; i++)
		if (t->list[i]->decl == &m->self)
			return t->list[i];
	for (uint32_t i = 0; t->a && i < t->a->n; i++) {
		const struct node *u = use_of(t->a->list[i], m, depth + 1);
		if (u)
			return u;
	}
	return NULL;
}

static const struct node *use_site(const struct program *p, const struct module *m)
{
	for (int pass = 0; pass < 2; pass++)
		for (uint32_t i = 0; i < p->nmods; i++) {
			const struct module *mm = p->mods[i];
			if ((pass == 0) != !strcmp(mm->name, "main"))
				continue;
			for (uint32_t f = 0; f < mm->nfiles; f++) {
				const struct node *root = mm->files[f].root;
				for (uint32_t k = 0; root && k < root->n; k++) {
					const struct node *u = root->list[k]->kind == N_USE
						? use_of(root->list[k]->a, m, 0) : NULL;
					if (u)
						return u;
				}
			}
		}
	return NULL;
}

/* The top-level binding NAME of module m (its initialiser), or NULL. */
static const struct node *binding(const struct module *m, const char *name)
{
	for (uint32_t f = 0; f < m->nfiles; f++) {
		const struct node *root = m->files[f].root;
		for (uint32_t k = 0; root && k < root->n; k++) {
			const struct node *x = root->list[k];
			if (x->kind == N_BINDING && x->a && x->a->name && !strcmp(x->a->name, name))
				return x->c;
		}
	}
	return NULL;
}

/* A string literal's text without its quotes, into buf. */
static int literal_text(const struct node *x, char *buf, size_t n)
{
	if (!x || x->kind != N_STRING)
		return 0;
	const struct source_file *sf = diag_file(x->sp.file);
	uint32_t a = x->sp.start + 1, b = x->sp.end ? x->sp.end - 1 : 0;
	if (b <= a || b > sf->len || b - a >= n)
		return 0;
	memcpy(buf, sf->text + a, b - a);
	buf[b - a] = '\0';
	return 1;
}

/* A module behind a feature (docs/tls.md §1): a top-level `pub const
 * FEATURE: Str = "MOD.NAME"` in one of its files, and the project must
 * name it in gyr.toml, `[std] features = { MOD = ["NAME"] }`; otherwise
 * its use is one error, whatever the part. */
static int modules_features(struct program *p)
{
	int errors = 0, read = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		const struct module *m = p->mods[i];
		char need[32];
		if (!m->std || !literal_text(binding(m, "FEATURE"), need, sizeof need))
			continue;
		if (!read) {
			ct_toml_features(p, &p->cfg);
			read = 1;
		}
		int has = 0;
		for (uint32_t k = 0; k < p->cfg.nstd_features && !has; k++)
			has = !strcmp(p->cfg.std_features[k], need);
		if (has)
			continue;
		const char *dot = strchr(need, '.');
		int ml = dot ? (int)(dot - need) : (int)strlen(need);
		const char *name = dot ? dot + 1 : need;
		const struct node *u = use_site(p, m);
		if (u)
			error_at(u->sp, "%s is behind a feature: name it in gyr.toml, [std] features = "
				 "{ %.*s = [\"%s\"] } (docs/stdlib.md)", m->name, ml, need, name);
		else
			error_plain("%s is behind a feature: name it in gyr.toml, [std] features = "
				    "{ %.*s = [\"%s\"] } (docs/stdlib.md)", m->name, ml, need, name);
		errors++;
	}
	return errors;
}

int modules_require(struct program *p)
{
	int ferrors = modules_features(p);
	if (ferrors)
		return ferrors;
	const struct module *dev = NULL;
	for (uint32_t i = 0; i < p->nmods && !dev; i++) {
		if (!strncmp(p->mods[i]->name, "hal.devices.", 12) && binding(p->mods[i], "DEVICE"))
			dev = p->mods[i];
		else if (!strncmp(p->mods[i]->name, "hal.hosts.", 10) && binding(p->mods[i], "HOST"))
			dev = p->mods[i];
	}
	if (!dev)
		return 0;
	const struct node *caps = binding(dev, "CAPS");
	const char *part = strrchr(dev->name, '.') + 1;
	int errors = 0;
	for (uint32_t i = 0; i < p->nmods; i++) {
		const struct module *m = p->mods[i];
		char need[32], why[512];
		/* a module not written for this host yet (docs/os.md §7): its file
		 * for the host's OS holds only `pub const PENDING: Str = "WHY"` */
		if (m->std && literal_text(binding(m, "PENDING"), why, sizeof why)) {
			const struct node *u = use_site(p, m);
			if (u)
				error_at(u->sp, "%s cannot be used on %s yet: %s", m->name, part, why);
			else
				error_plain("%s cannot be used on %s yet: %s", m->name, part, why);
			errors++;
			continue;
		}
		if (!m->std || !literal_text(binding(m, "REQUIRES"), need, sizeof need))
			continue;
		int has = 0;
		for (uint32_t f = 0; caps && caps->kind == N_STRUCT_LIT && f < caps->n; f++) {
			const struct node *fi = caps->list[f];
			if (fi->kind == N_FIELD_INIT && fi->name && !strcmp(fi->name, need) && fi->a &&
			    fi->a->kind == N_BOOL)
				has = fi->a->op == TOK_KW_TRUE;
			/* a count (cores): more than one (docs/cores.md §4) */
			if (fi->kind == N_FIELD_INIT && fi->name && !strcmp(fi->name, need) && fi->a &&
			    fi->a->kind == N_INT)
				has = strtoul(diag_file(fi->a->sp.file)->text + fi->a->sp.start, NULL, 0) > 1;
		}
		if (has)
			continue;
		const struct node *u = use_site(p, m);
		if (u)
			error_at(u->sp, "%s cannot be used on the %s: it needs %s, and the %s does not "
				 "have %s (its CAPS, docs/toolchain.md)", m->name, part, need, part, need);
		else
			error_plain("%s cannot be used on the %s: it needs %s, and the %s does not have "
				    "%s (its CAPS, docs/toolchain.md)", m->name, part, need, part, need);
		errors++;
	}
	return errors;
}

/* [memory] net (docs/net.md §3). net.mem's CONNECTIONS, RX, TX, SOCKETS and
 * UDP are array lengths, which the type checker folds from the tree, so
 * the configured value is put into the tree: the constant's initialiser,
 * an integer literal, is made to span the number in a source text made
 * here, named after where the number came from. */
static void configure_consts(const struct module *m, const char *const *names, const uint32_t *vals,
			     uint32_t n, const char *label);

void modules_configure(struct program *p)
{
	for (uint32_t i = 0; i < p->nmods; i++) {
		const struct module *m = p->mods[i];
		if (!m->std)
			continue;
		if (!strcmp(m->name, "net.mem")) {
			ct_toml_net(p, &p->cfg);
			static const char *const names[] = {"CONNECTIONS", "RX", "TX", "SOCKETS", "UDP"};
			const uint32_t vals[] = {p->cfg.net.connections, p->cfg.net.rx, p->cfg.net.tx,
						 p->cfg.net.sockets, p->cfg.net.udp};
			configure_consts(m, names, vals, 5, "gyr.toml ([memory] net)");
		} else if (!strcmp(m->name, "tls.mem")) {
			/* [memory] tls into tls.mem (docs/tls.md §7) */
			ct_toml_tls(p, &p->cfg);
			static const char *const names[] = {"CONNECTIONS"};
			const uint32_t vals[] = {p->cfg.tls_connections};
			configure_consts(m, names, vals, 1, "gyr.toml ([memory] tls)");
		} else if (!strcmp(m->name, "thread") || !strcmp(m->name, "std.thread")) {
			/* [threads] max, workers and queue into std.thread (docs/threads.md §5.1) */
			ct_toml_threads(p, &p->cfg);
			static const char *const names[] = {"MAX", "WORKERS", "QUEUE"};
			const uint32_t vals[] = {p->cfg.threads_max, p->cfg.threads_workers,
						 p->cfg.threads_queue};
			configure_consts(m, names, vals, 3, "gyr.toml ([threads])");
		}
	}
}

/* The constants names[0..n) of module m given vals (0: the module's own
 * stays), in a source text named label. */
static void configure_consts(const struct module *m, const char *const *names, const uint32_t *vals,
			     uint32_t n, const char *label)
{
	char text[96];
	uint32_t at[5], end[5], len = 0;
	for (uint32_t k = 0; k < n && k < 5; k++) {
		at[k] = len;
		len += (uint32_t)snprintf(text + len, sizeof text - len, "%u", vals[k]);
		end[k] = len;
		text[len++] = '\n';
	}
	text[len] = '\0';
	uint32_t file = 0;
	int made = 0;
	for (uint32_t k = 0; k < n && k < 5; k++) {
		/* the tree is the program's own: binding() only reads it */
		struct node *x = (struct node *)binding(m, names[k]);
		if (!vals[k] || !x || x->kind != N_INT)
			continue;
		if (!made) {
			file = diag_add_file(label, text, len);
			made = 1;
		}
		x->sp.file = file;
		x->sp.start = at[k];
		x->sp.end = end[k];
	}
}
