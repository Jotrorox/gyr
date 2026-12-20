/* The IR verifier rejects broken IR and names the instruction, and the
 * golden IR dumps cover every instruction kind:
 *
 *   - test/ir/verify.gyr is lowered, verified (it must pass), then broken
 *     on purpose one way at a time: a use before definition on one path,
 *     a block without a terminator, a type mismatch, a call with a wrong
 *     argument count, a non-bool branch condition, a ret in an #[isr];
 *     each must be rejected with the instruction's dump text in the
 *     message;
 *   - small functions built with the builder break the other rules of
 *     docs/ir.md §6, one each;
 *   - every opcode and every intrinsic appears in some golden dump in test/ir,
 *     so the coverage of instructions is measured, not eyeballed.
 *
 * usage: test_ir TESTDIR   (test/ir) */

#define _XOPEN_SOURCE 700

#include "comptime.h"
#include "ir.h"
#include "manifest.h"
#include "roots.h"
#include "types_impl.h"
#include "check.h"

#include <dirent.h>
#include <stdlib.h>
#include <string.h>

static const char *testdir;

struct loaded {
	struct program p;
	struct ir_program *ir;
};

/* Runs the front end on TESTDIR/verify.gyr and lowers it. */
static int load(struct loaded *l)
{
	char path[2048];
	const char *files[1] = {path};
	snprintf(path, sizeof path, "%s/verify.gyr", testdir);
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
	l->ir = ir_lower(&l->p);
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

static void remove_insn(struct ir_block *b, uint32_t i)
{
	memmove(&b->ins[i], &b->ins[i + 1], (b->n - i - 1) * sizeof *b->ins);
	b->n--;
}

/* Verifies f and requires a failure whose message holds every given
 * fragment (the instruction's text, what is wrong). */
static void rejects(struct ir_program *ir, struct ir_func *f, const char *a, const char *b,
		    int line)
{
	char msg[2048];
	int rc = ir_verify(ir, f, msg, sizeof msg);
	if (rc == 0 || (a && !strstr(msg, a)) || (b && !strstr(msg, b))) {
		fprintf(stderr, "test_ir.c:%d: expected a rejection naming '%s' and '%s', got %s: %s\n",
			line, a ? a : "", b ? b : "", rc ? "rejected" : "accepted", msg);
		check_failures++;
	}
}

#define REJECTS(ir, f, a, b) rejects(ir, f, a, b, __LINE__)

/* The lowered program, then one breakage at a time on a fresh copy. */
static void test_breakages(void)
{
	struct loaded l;
	char msg[2048];
	CHECK(load(&l) == 0);
	if (!l.ir) {
		unload(&l);
		return;
	}
	CHECK(ir_verify(l.ir, NULL, msg, sizeof msg) == 0);
	struct ir_func *pick = fn(l.ir, "pick");
	CHECK(pick && pick->nblocks == 4);
	unload(&l);

	/* A register defined on one path only: the copy in the then-arm goes,
	 * and the ret after the join reads %2 that path never wrote. */
	if (load(&l) == 0 && (pick = fn(l.ir, "pick")) && pick->nblocks == 4) {
		CHECK(pick->blocks[1].ins[0].op == IR_COPY);
		remove_insn(&pick->blocks[1], 0);
		REJECTS(l.ir, pick, "bb3, instruction 0 'ret %2'", "used before it is defined");
	}
	unload(&l);

	/* A block whose last instruction is not a terminator. */
	if (load(&l) == 0 && (pick = fn(l.ir, "pick"))) {
		remove_insn(&pick->blocks[1], 1);
		REJECTS(l.ir, pick, "'%2: u8 = copy %0'", "does not end in a terminator");
	}
	unload(&l);

	/* A terminator in the middle of a block. */
	if (load(&l) == 0 && (pick = fn(l.ir, "pick"))) {
		struct ir_block *b = &pick->blocks[1];
		struct ir_insn t = b->ins[1];
		ir_append(l.ir, pick, 1, &t);
		b->ins[0] = t;
		REJECTS(l.ir, pick, "'br bb3'", "a terminator in the middle");
	}
	unload(&l);

	/* A type mismatch: the add gives a u16 from two u8 operands. */
	if (load(&l) == 0 && (pick = fn(l.ir, "pick"))) {
		struct ir_insn *add = &pick->blocks[2].ins[0];
		CHECK(add->op == IR_ADD);
		struct type k = {.kind = TY_INT, .bits = 16, .name = intern_cstr(&l.p.names, "u16")};
		add->dst = ir_reg_new(l.ir, pick, type_intern(&k), NULL);
		REJECTS(l.ir, pick, "'%5: u16 = add %1, 1'", "has type u8, expected u16");
	}
	unload(&l);

	/* A call with one argument too few. */
	if (load(&l) == 0) {
		struct ir_func *twice = fn(l.ir, "twice");
		if (twice) {
			twice->blocks[0].ins[0].n = 1;
			REJECTS(l.ir, twice, "'%1: u8 = call @pick(%0)'", "@pick takes 2 arguments, 1 given");
			CHECK(ir_verify(l.ir, NULL, msg, sizeof msg) != 0);
		}
	}
	unload(&l);

	/* A branch on a u8. */
	if (load(&l) == 0 && (pick = fn(l.ir, "pick"))) {
		pick->blocks[0].ins[1].a[0].reg = 0;
		REJECTS(l.ir, pick, "'cbr %0, bb1, bb2'", "a branch condition is a bool, not u8");
	}
	unload(&l);

	/* ret in an #[isr] function, and a successor that is no block. */
	if (load(&l) == 0 && (pick = fn(l.ir, "pick"))) {
		pick->flags |= IRF_ISR;
		REJECTS(l.ir, pick, "'ret %2'", "leaves with isr_exit");
		pick->flags &= ~(uint32_t)IRF_ISR;
		pick->blocks[1].ins[1].succ[0] = 9;
		REJECTS(l.ir, pick, "'br bb9'", "is not a block of the function");
	}
	unload(&l);

	/* On demand: the instance of a non-generic function is the one
	 * ir_lower made. */
	if (load(&l) == 0) {
		struct decl *d = symtab_get(&l.p.mods[0]->items, intern_cstr(&l.p.names, "pick"));
		CHECK(d && ir_lower_fn(l.ir, d, NULL, 0) == fn(l.ir, "pick"));
		CHECK(ir_lower_fn(l.ir, NULL, NULL, 0) == NULL);
	}
	unload(&l);
}

/* ---- functions built by hand, one broken rule each ------------------------ */

struct kit {
	struct loaded l;
	struct type *u8, *u16, *b, *usize, *ru8, *fu8, *opt, *arr, *slice;
};

static struct ir_func *mkfn(struct kit *k, const char *name, uint32_t nregs, struct type **types)
{
	struct ir_func *f = ir_func_new(k->l.ir, name);
	f->ret = t_unit;
	f->flags |= IRF_LOWERED;
	for (uint32_t i = 0; i < nregs; i++)
		ir_reg_new(k->l.ir, f, types[i], NULL);
	f->nparams = nregs;
	ir_block_new(k->l.ir, f);
	return f;
}

static struct ir_insn insn(int op, uint32_t dst, struct ir_opnd *a, uint32_t n)
{
	struct ir_insn in;
	memset(&in, 0, sizeof in);
	in.op = (uint16_t)op;
	in.dst = dst;
	in.sret = IR_NONE;
	in.a = a;
	in.n = n;
	return in;
}

static void put(struct kit *k, struct ir_func *f, struct ir_insn in)
{
	ir_append(k->l.ir, f, f->nblocks - 1, &in);
}

static void ret(struct kit *k, struct ir_func *f)
{
	put(k, f, insn(IR_RET, IR_NONE, NULL, 0));
}

#define R(x) ((struct ir_opnd){IRO_REG, (x), 0})
#define I(x) ((struct ir_opnd){IRO_IMM, 0, (x)})

/* One instruction (with its operands) in a function whose registers have
 * the given types, then ret; it must be rejected with what. */
static void one(struct kit *k, struct type **types, uint32_t nregs, struct ir_insn in,
		const char *what, int line)
{
	struct ir_func *f = mkfn(k, "t", nregs, types);
	put(k, f, in);
	ret(k, f);
	rejects(k->l.ir, f, what, NULL, line);
}

#define ONE(types, in, what) one(&k, types, sizeof types / sizeof *types, in, what, __LINE__)

static void test_rules(void)
{
	struct kit k;
	if (load(&k.l) != 0) {
		CHECK(0);
		unload(&k.l);
		return;
	}
	struct ir_func *pick = fn(k.l.ir, "pick");
	k.u8 = pick->regs[0].ty;
	k.b = t_bool;
	k.usize = t_usize;
	struct type key = {.kind = TY_INT, .bits = 16, .name = intern_cstr(&k.l.p.names, "u16")};
	k.u16 = type_intern(&key);
	const char *ram = intern_cstr(&k.l.p.names, "ram"), *flash = intern_cstr(&k.l.p.names, "flash");
	k.ru8 = t_ref(k.u8, 1, ram, NULL);
	k.fu8 = t_ref(k.u8, 0, flash, NULL);
	k.opt = t_ref(t_option(k.u8), 1, ram, NULL);
	k.arr = t_ref(t_array(k.u8, ARR_FIXED, 4, NULL), 1, ram, NULL);
	k.slice = t_ref(t_array(k.u8, ARR_FROZEN, 0, NULL), 1, ram, NULL);
	struct ir_opnd o2[3];

	struct type *t_u8u8[] = {k.u8, k.u8}, *t_u8b[] = {k.u8, k.b}, *t_b[] = {k.b};
	struct type *t_ref8[] = {k.ru8, k.u8}, *t_fl[] = {k.fu8, k.u8}, *t_opt[] = {k.opt, k.u8};
	struct type *t_arr[] = {k.arr, k.u8, k.ru8}, *t_sl[] = {k.slice, k.u8, k.usize};

	o2[0] = R(0); o2[1] = I(300);
	ONE(t_u8u8, insn(IR_ADD, 1, o2, 2), "the immediate 300 does not fit u8");
	o2[0] = R(0); o2[1] = R(1);
	ONE(t_u8b, insn(IR_LT, 0, o2, 2), "a comparison gives bool, not u8");
	ONE(t_u8b, insn(IR_EQ, 1, o2, 2), "the right operand has type bool, expected u8");
	o2[0] = R(0);
	ONE(t_b, insn(IR_NEG, 0, o2, 1), "'neg' needs an integer, not bool");
	ONE(t_b, insn(IR_CAST, 0, o2, 1), "cast gives an integer, not bool");
	ONE(t_u8b, insn(IR_COPY, 0, NULL, 0), "copy takes one operand");
	o2[0] = R(5);
	ONE(t_u8b, insn(IR_COPY, 0, o2, 1), "operand 0 is not a register of the function");
	ONE(t_u8b, insn(IR_ADD, 7, o2, 1), "the destination is not a register");
	o2[0] = R(0);
	ONE(t_ref8, insn(IR_LOAD, 1, o2, 1), NULL);  /* accepted shape, see below */
	{
		struct ir_insn ld = insn(IR_LOAD, 1, o2, 1);
		ld.space = IRS_FLASH;
		ONE(t_ref8, ld, "the address is a ram reference but the load reads flash");
		struct ir_insn st = insn(IR_STORE, IR_NONE, (struct ir_opnd[]){R(0), R(1)}, 2);
		st.space = IRS_FLASH;
		ONE(t_fl, st, "a store cannot write flash");
		struct ir_insn ok = insn(IR_LOAD, 1, o2, 1);
		ok.space = IRS_RAM;
		struct ir_func *f = mkfn(&k, "load_ok", 2, t_ref8);
		put(&k, f, ok);
		ret(&k, f);
		char msg[512];
		CHECK(ir_verify(k.l.ir, f, msg, sizeof msg) == 0);
	}
	{
		struct ir_insn gt = insn(IR_GET_TAG, 1, (struct ir_opnd[]){R(1)}, 1);
		ONE(t_opt, gt, "the value must be a reference register, found u8");
		struct ir_insn st = insn(IR_SET_TAG, IR_NONE, (struct ir_opnd[]){R(0)}, 1);
		ONE(t_ref8, st, "u8 has no tag");
		const char *mapped = intern_cstr(&k.l.p.names, "mapped");
		struct type *readonly[] = {t_ref(t_option(k.u8), 0, mapped, NULL)};
		struct type *rom[] = {t_ref(t_option(k.u8), 0, flash, NULL)};
		ONE(readonly, st, "set_tag writes ram or writable mapped memory");
		ONE(rom, st, "set_tag writes ram or writable mapped memory");
		struct ir_insn el = insn(IR_ELEM, 2, (struct ir_opnd[]){R(0), R(1)}, 2);
		ONE(t_arr, el, "an index is a usize, not u8");
		struct ir_insn ln = insn(IR_LEN, 1, (struct ir_opnd[]){R(0)}, 1);
		ONE(t_sl, ln, "len gives usize, not u8");
		struct ir_insn ms = insn(IR_MKSLICE, 1, (struct ir_opnd[]){R(0), I(0), I(1)}, 3);
		ONE(t_arr, ms, "the slice has type u8");
		struct ir_insn sl = insn(IR_SET_LEN, IR_NONE, (struct ir_opnd[]){R(0), I(1)}, 2);
		ONE(t_arr, sl, "set_len writes a [T; ..N]");
		struct ir_insn fd = insn(IR_FIELD, 2, (struct ir_opnd[]){R(0)}, 1);
		ONE(t_arr, fd, "has no field 0");
		struct ir_insn pl = insn(IR_PAYLOAD, 1, (struct ir_opnd[]){R(0)}, 1);
		pl.k = 0;
		ONE(t_opt, pl, "has no payload field 0 in variant 0");
		struct ir_insn ad = insn(IR_ADDR, 0, NULL, 0);
		ad.k = 3;
		ONE(t_ref8, ad, "$3 is not a slot of the function");
		struct ir_insn mc = insn(IR_MEMCPY, IR_NONE, (struct ir_opnd[]){R(0), R(0)}, 2);
		mc.ty = k.u16;
		mc.space = IRS_RAM;
		ONE(t_arr, mc, "memcpy of u16");
		struct ir_insn fl = insn(IR_FILL, IR_NONE, (struct ir_opnd[]){R(0), R(1)}, 2);
		fl.ty = t_array(k.u8, ARR_FIXED, 8, NULL);
		ONE(t_arr, fl, "fill writes a fixed array");
	}
	{
		struct ir_insn ck = insn(IR_CHECK_NEG, IR_NONE, (struct ir_opnd[]){R(0)}, 1);
		ck.ty = k.u8;
		ONE(t_u8u8, ck, "check_neg is for signed integers");
		struct ir_insn cl = insn(IR_CHECK_LT, IR_NONE, (struct ir_opnd[]){R(0), I(4)}, 2);
		ONE(t_u8u8, cl, "a bounds check compares usize, not u8");
		struct ir_insn cs = insn(IR_CHECK_SHIFT, IR_NONE, (struct ir_opnd[]){R(1)}, 1);
		cs.ty = k.u8;
		ONE(t_u8b, cs, "a shift amount is an integer, not bool");
		struct ir_insn rm = insn(IR_FIELD_RMW, IR_NONE, (struct ir_opnd[]){I(0x38), R(0)}, 2);
		rm.space = IRS_IO;
		rm.mask = 0x03;
		rm.k = 0;
		rm.j = 1;
		ONE(t_u8u8, rm, "mask, shift, width and keep do not agree");
		struct ir_insn ie = insn(IR_ISR_ENTER, IR_NONE, NULL, 0);
		ONE(t_u8u8, ie, "isr_enter outside an #[isr] function");
		struct ir_insn ix = insn(IR_ISR_EXIT, IR_NONE, NULL, 0);
		struct ir_func *f = mkfn(&k, "t", 1, t_b);
		put(&k, f, ix);
		REJECTS(k.l.ir, f, "isr_exit outside an #[isr] function", NULL);
		struct ir_insn ap = insn(IR_AWAIT_POINT, IR_NONE, (struct ir_opnd[]){R(0)}, 1);
		uint32_t s0 = 0;
		ap.succ = &s0;
		ap.nsucc = 1;
		f = mkfn(&k, "t", 1, t_b);
		put(&k, f, ap);
		REJECTS(k.l.ir, f, "an await point outside an async function", NULL);
		f = mkfn(&k, "t", 1, t_b);
		REJECTS(k.l.ir, f, "the block is empty", NULL);
		struct ir_insn tr = insn(IR_TRAP, IR_NONE, NULL, 0);
		tr.aux = IRT__COUNT;
		f = mkfn(&k, "t", 1, t_b);
		put(&k, f, tr);
		REJECTS(k.l.ir, f, "unknown trap reason", NULL);
		struct ir_insn in = insn(IR_INTRINSIC, 1, (struct ir_opnd[]){R(0)}, 1);
		in.aux = IRI_FITS;
		ONE(t_u8u8, in, "fits takes an integer and gives bool");
		struct ir_insn ca = insn(IR_CANCEL, IR_NONE, (struct ir_opnd[]){R(0)}, 1);
		ONE(t_u8u8, ca, "cancel takes a future or handle");
		struct ir_insn sh = insn(IR_SHL, 0, (struct ir_opnd[]){R(0), R(1)}, 2);
		ONE(t_u8b, sh, "a shift amount is an integer, not bool");
		struct ir_insn ov = insn(IR_OVF_ADD, 0, (struct ir_opnd[]){R(0), R(1)}, 2);
		ONE(t_u8u8, ov, "'ovf_add' gives bool, not u8");
		struct ir_insn wt = insn(IR_INTRINSIC, 1, (struct ir_opnd[]){R(0)}, 1);
		wt.aux = IRI_WAIT;
		ONE(t_ref8, wt, "wait needs an Atomic<bool>, not u8");
	}
	{
		/* Rule 5: after async lowering, no async instruction, no future or
		 * handle register, no async function. */
		struct type *fut = t_wrap(TY_FUTURE, t_unit);
		struct type *t_fut[] = {fut}, *t_byte[] = {k.u8};
		k.l.ir->async_lowered = 1;
		struct ir_func *f = mkfn(&k, "t", 1, t_fut);
		ret(&k, f);
		REJECTS(k.l.ir, f, "register %0 has type Future<()> after async lowering", NULL);
		f = mkfn(&k, "t", 1, t_byte);
		put(&k, f, insn(IR_CANCEL, IR_NONE, (struct ir_opnd[]){R(0)}, 1));
		ret(&k, f);
		REJECTS(k.l.ir, f, "'cancel %0'", "an async instruction after async lowering");
		f = mkfn(&k, "t", 1, t_byte);
		f->flags |= IRF_ASYNC;
		ret(&k, f);
		REJECTS(k.l.ir, f, "fn t is still async after async lowering", NULL);
		k.l.ir->async_lowered = 0;
	}
	unload(&k.l);
}

/* ---- every instruction in some golden dump -------------------------------- */

static void test_coverage(void)
{
	int seen[IR__COUNT] = {0}, iseen[IRI__COUNT] = {0};
	DIR *d = opendir(testdir);
	CHECK(d != NULL);
	if (!d)
		return;
	struct dirent *e;
	int files = 0;
	while ((e = readdir(d))) {
		size_t n = strlen(e->d_name);
		if (n < 9 || strcmp(e->d_name + n - 9, ".expected"))
			continue;
		char path[2048], line[4096];
		snprintf(path, sizeof path, "%s/%s", testdir, e->d_name);
		FILE *f = fopen(path, "r");
		if (!f)
			continue;
		files++;
		while (fgets(line, sizeof line, f)) {
			if (line[0] != ' ' || line[1] != ' ')
				continue;
			char *s = line + 2;
			char *eq = strstr(s, " = ");
			if (s[0] == '%' && eq)
				s = eq + 3;
			size_t len = strcspn(s, " .\n");
			for (int op = 0; op < IR__COUNT; op++)
				if (strlen(ir_op_name(op)) == len && !strncmp(s, ir_op_name(op), len))
					seen[op] = 1;
			if (!strncmp(s, "intrinsic ", 10))
				for (int i = 0; i < IRI__COUNT; i++) {
					size_t il = strlen(ir_intrinsic_name(i));
					if (!strncmp(s + 10, ir_intrinsic_name(i), il) &&
					    (s[10 + il] == '(' || s[10 + il] == '.'))
						iseen[i] = 1;
				}
		}
		fclose(f);
	}
	closedir(d);
	CHECK(files >= 20);
	for (int op = 0; op < IR__COUNT; op++)
		if (!seen[op]) {
			fprintf(stderr, "test_ir: no golden dump in %s shows the instruction '%s'\n", testdir,
				ir_op_name(op));
			check_failures++;
		}
	for (int i = 0; i < IRI__COUNT; i++)
		if (!iseen[i]) {
			fprintf(stderr, "test_ir: no golden dump in %s shows the intrinsic '%s'\n", testdir,
				ir_intrinsic_name(i));
			check_failures++;
		}
}

int main(int argc, char **argv)
{
	if (argc != 2) {
		fprintf(stderr, "usage: test_ir TESTDIR\n");
		return 2;
	}
	testdir = argv[1];
	test_breakages();
	test_rules();
	test_coverage();
	return CHECK_DONE();
}
