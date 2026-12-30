/* The whole-program passes (docs/passes.md) on their own, where the
 * golden cases in test/opt cannot reach:
 *
 *   - pass_reach on an eagerly lowered program (ir_lower) deletes what no
 *     entry point reaches, and every later pass leaves IR the verifier
 *     accepts;
 *   - after pass_mono merges sum<i8> into sum<u8>, the call that passes an
 *     i8 slice verifies only because the callee absorbed a merged instance
 *     (docs/ir.md §6), and ir_same_rep says which types share a
 *     representation;
 *   - opt_why prints a chain, says "not kept", or returns -1;
 *   - a function whose registers and blocks pass OPT_RANGE_MAX_CELLS still
 *     builds: the range analysis keeps the checks it cannot see through and
 *     deletes the ones a block's own facts prove.
 *
 * usage: test_opt TESTDIR   (test/opt) */

#define _XOPEN_SOURCE 700

#include "comptime.h"
#include "ir.h"
#include "manifest.h"
#include "opt.h"
#include "roots.h"
#include "types_impl.h"
#include "check.h"

#include <stdlib.h>
#include <string.h>

static const char *testdir;

struct loaded {
	struct program p;
	struct ir_program *ir;
};

/* Runs the front end on TESTDIR/name; eager lowers everything
 * (ir_lower), otherwise the program starts empty for the passes. */
static int load(struct loaded *l, const char *name, int eager)
{
	char path[2048];
	const char *files[1] = {path};
	snprintf(path, sizeof path, "%s/%s", testdir, name);
	l->ir = NULL;
	if (program_load(&l->p, files, 1, NULL) != 0 || l->p.parse_errors)
		return -1;
	int before = diag_error_count();
	program_resolve(&l->p);
	struct comptime_opts co = {.no_lock = 1};
	struct manifest_opts mo = {0};
	if (diag_error_count() != before || types_check(&l->p, 0, stdout) != 0 ||
	    roots_check(&l->p, 0, stdout) != 0 || comptime_run(&l->p, &co) != 0 ||
	    manifest_check(&l->p, &mo) != 0)
		return -1;
	l->ir = eager ? ir_lower(&l->p) : ir_lower_start(&l->p);
	return diag_error_count() == before ? 0 : -1;
}

static void unload(struct loaded *l)
{
	ir_free(l->ir);
	types_reset();
	program_free(&l->p);
}

static struct ir_func *fn(struct ir_program *ir, const char *name)
{
	for (uint32_t i = 0; i < ir->nfuncs; i++)
		if (!strcmp(ir->funcs[i]->name, name))
			return ir->funcs[i];
	return NULL;
}

static int verifies(struct ir_program *ir)
{
	char msg[2048];
	int rc = ir_verify(ir, NULL, msg, sizeof msg);
	if (rc)
		fprintf(stderr, "test_opt: %s\n", msg);
	return rc == 0;
}

/* Once a caller requires a proof of check elimination, constant
 * propagation into it must run again. Both paths must leave the
 * baseline tree untouched. */
static void test_relower(void)
{
	struct loaded l;
	CHECK(load(&l, "inline.gyr", 1) == 0);
	if (l.ir && pass_reach(l.ir) == 0) {
		struct node *old = fn(l.ir, "looping")->fn;
		struct node *init = old->c->list[0]->c;
		const char *text = "fn looping(n: u8) -> u8 {\n"
			"var s: u8 = 1\nvar i: u8 = 0\n"
			"while i < n {\ns = s +% i\ni = i +% 1\n}\ns\n}";
		uint32_t file = diag_add_file("<edit>", text, strlen(text)), n;
		struct token *t = lex(&l.p.a, file, &n);
		struct node *fresh = parse_file(&l.p.a, &l.p.names, file, t, n)->list[0];
		CHECK(types_recheck_fn(&l.p, old, fresh));
		CHECK(ir_relower_fn(&l.p, old, fresh));
		CHECK(init->sp.file == old->sp.file);
		fn(l.ir, "main")->flags |= IRF_CHECKFREE;
		CHECK(pass_reach(l.ir) == 0);
		CHECK(!ir_relower_fn(&l.p, old, fresh));
		CHECK(init->sp.file == old->sp.file);
		CHECK(!diag_error_count());
	}
	unload(&l);
}

/* A store to the first field of a tuple. A sibling array prevents
 * promotion, whereas two integers can become two registers. */
static void test_stored_field(void)
{
	struct loaded l;
	CHECK(load(&l, "inline.gyr", 0) == 0);
	if (l.ir) {
		struct type *el[] = {t_u8, t_u8};
		struct ir_func *f = ir_func_new(l.ir, "fields");
		uint32_t b = ir_block_new(l.ir, f);
		uint32_t p = ir_reg_new(l.ir, f, t_ref(t_tuple(el, 2), 1, NULL, NULL), "p");
		uint32_t r = ir_reg_new(l.ir, f, t_ref(t_u8, 1, NULL, NULL), "r");
		f->nparams = 1;
		struct ir_opnd base = {IRO_REG, p, 0};
		struct ir_insn field = {.op = IR_FIELD, .dst = r, .a = &base, .n = 1, .sret = IR_NONE};
		ir_append(l.ir, f, b, &field);
		CHECK(!opt_stays_in_memory(f, r));
		el[1] = t_array(t_u8, ARR_FIXED, 2, NULL);
		f->regs[p].ty = t_ref(t_tuple(el, 2), 1, NULL, NULL);
		CHECK(opt_stays_in_memory(f, r));
		ir_append(l.ir, f, b, &field);
		CHECK(!opt_stays_in_memory(f, r));
	}
	unload(&l);
}

/* why.gyr lowered eagerly: unused is there until pass_reach. */
static void test_reach_eager(void)
{
	struct loaded l;
	CHECK(load(&l, "why.gyr", 1) == 0);
	if (l.ir) {
		CHECK(fn(l.ir, "unused") != NULL);
		CHECK(pass_reach(l.ir) == 0);
		CHECK(fn(l.ir, "unused") == NULL);
		CHECK(fn(l.ir, "led") && fn(l.ir, "blink") && fn(l.ir, "show"));
		CHECK(l.ir->nentries == 1 && (l.ir->entries[0]->flags & IRF_MAIN));
		CHECK(!l.ir->library && l.ir->nvectors == 0);
		CHECK(verifies(l.ir));
		CHECK(pass_mono(l.ir) == 0 && verifies(l.ir));
		CHECK(pass_mconst(l.ir) == 0 && verifies(l.ir));
		CHECK(pass_checks(l.ir) == 0 && verifies(l.ir));
		CHECK(pass_checkfree(l.ir) == 0 && verifies(l.ir));
		CHECK(l.ir->nchecks == 0);

		FILE *out = tmpfile();
		CHECK(out != NULL);
		if (out) {
			char buf[512] = "";
			CHECK(opt_why(l.ir, "led", out) == 0);
			CHECK(opt_why(l.ir, "unused", out) == 0);
			CHECK(opt_why(l.ir, "no_such_function", out) == -1);
			rewind(out);
			size_t n = fread(buf, 1, sizeof buf - 1, out);
			buf[n] = 0;
			CHECK(strstr(buf, "led is kept alive by:\n  main (entry point: fn main)\n") != NULL);
			CHECK(strstr(buf, "'unused' is not kept") != NULL);
			fclose(out);
		}
	}
	unload(&l);
}

/* merge.gyr through mono: the merged call and the representation rule. */
static void test_merge(void)
{
	struct loaded l;
	char msg[2048];
	CHECK(load(&l, "merge.gyr", 0) == 0);
	if (l.ir && pass_reach(l.ir) == 0 && pass_mono(l.ir) == 0) {
		struct ir_func *s = fn(l.ir, "sum<u8>"), *m = fn(l.ir, "main");
		CHECK(s && s->nmerged == 1 && !strcmp(s->merged[0], "sum<i8>"));
		CHECK(fn(l.ir, "sum<i8>") == NULL);
		CHECK(verifies(l.ir));
		if (s && m) {
			s->nmerged = 0;
			CHECK(ir_verify(l.ir, m, msg, sizeof msg) != 0);
			CHECK(strstr(msg, "argument 0 has type &mut ram [i8], expected &ram [u8]") != NULL);
			s->nmerged = 1;
			/* The registers say which types share a representation. */
			struct type *ru8 = s->regs[0].ty, *u8 = s->regs[1].ty;
			struct type *ri8 = NULL, *i8 = NULL;
			for (uint32_t r = 0; r < m->nregs; r++) {
				struct type *t = m->regs[r].ty;
				if (t && t->kind == TY_REF && t->a->kind == TY_ARRAY &&
				    t->a->sub == ARR_FROZEN && t->a->a->kind == TY_INT &&
				    (t->a->a->flags & INT_SIGNED)) {
					ri8 = t;
					i8 = t->a->a;
				}
			}
			CHECK(ri8 && i8);
			if (ri8 && i8) {
				CHECK(ir_same_rep(u8, i8) && ir_same_rep(ru8, ri8));
				CHECK(!ir_same_rep(u8, t_usize) && !ir_same_rep(u8, t_bool));
				CHECK(!ir_same_rep(ru8, t_ref(ru8->a, 0, "flash", NULL)));
				CHECK(ir_same_rep(t_option(u8), t_option(i8)));
				CHECK(!ir_same_rep(t_array(u8, ARR_FIXED, 3, NULL), t_array(i8, ARR_FIXED, 4, NULL)));
				struct type *pa[2] = {u8, i8}, *pb[2] = {i8, u8}, *pc[2] = {u8, t_usize};
				CHECK(ir_same_rep(t_tuple(pa, 2), t_tuple(pb, 2)));
				CHECK(!ir_same_rep(t_tuple(pa, 2), t_tuple(pc, 2)));
				CHECK(!ir_same_rep(t_unitq("Duration"), t_unitq("Frequency")));
			}
		}
	}
	unload(&l);
}

static void put(struct loaded *l, struct ir_func *f, uint32_t b, int op, uint32_t dst,
		struct ir_opnd x, struct ir_opnd y)
{
	struct ir_opnd o[2] = {x, y};
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	in.op = op;
	in.dst = dst;
	in.sret = IR_NONE;
	in.ty = t_u8;
	in.a = o;
	in.n = 2;
	in.sp = f->sp;
	if (dst == IR_NONE)
		in.aux = IRT_OVERFLOW;
	ir_append(l->ir, f, b, &in);
}

/* A function whose blocks times registers pass the limit: the last block
 * adds the two last parameters (not provable), then masks one and adds a
 * constant to it (provable in the block alone). */
static void test_range_limit(void)
{
	struct loaded l;
	CHECK(load(&l, "why.gyr", 0) == 0);
	if (l.ir) {
		enum { NREGS = 2048, NBLOCKS = (OPT_RANGE_MAX_CELLS / NREGS) + 2 };
		struct ir_func *f = ir_func_new(l.ir, "huge");
		f->ret = t_unit;
		f->flags |= IRF_LOWERED;
		f->sp = l.p.mods[0]->files[0].root->sp;
		for (uint32_t i = 0; i < NREGS; i++)
			ir_reg_new(l.ir, f, t_u8, NULL);
		f->nparams = NREGS;
		uint32_t masked = ir_reg_new(l.ir, f, t_u8, NULL), sum = ir_reg_new(l.ir, f, t_u8, NULL);
		for (uint32_t b = 0; b < NBLOCKS; b++) {
			uint32_t nb = ir_block_new(l.ir, f);
			struct ir_insn in;
			memset(&in, 0, sizeof in);
			in.dst = IR_NONE;
			in.sret = IR_NONE;
			if (b + 1 < NBLOCKS) {
				uint32_t next = nb + 1;
				in.op = IR_BR;
				in.succ = &next;
				in.nsucc = 1;
				ir_append(l.ir, f, nb, &in);
			} else {
				struct ir_opnd p = {IRO_REG, NREGS - 2, 0}, q = {IRO_REG, NREGS - 1, 0};
				struct ir_opnd m = {IRO_REG, masked, 0}, k = {IRO_IMM, 0, 15};
				put(&l, f, nb, IR_CHECK_ADD, IR_NONE, p, q);
				put(&l, f, nb, IR_AND, masked, p, k);
				put(&l, f, nb, IR_CHECK_ADD, IR_NONE, m, k);
				put(&l, f, nb, IR_ADD, sum, m, k);
				in.op = IR_RET;
				ir_append(l.ir, f, nb, &in);
			}
		}
		CHECK(verifies(l.ir));
		int before = diag_error_count();
		CHECK(pass_checks(l.ir) == 0);
		CHECK(diag_error_count() == before);
		uint32_t left = 0;
		for (uint32_t i = 0; i < l.ir->nchecks; i++)
			left += l.ir->checks[i].f == f;
		CHECK(left == 1);
		CHECK(verifies(l.ir));
	}
	unload(&l);
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: test_opt TESTDIR\n");
		return 2;
	}
	testdir = argv[1];
	test_relower();
	test_stored_field();
	test_reach_eager();
	test_merge();
	test_range_limit();
	return CHECK_DONE();
}
