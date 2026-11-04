# Whole-program passes — the specification of `src/opt.c`

This file is the spec of the whole-program passes (Phase 1, task 12):
reachability, monomorphisation, manifest constant propagation, check
elimination and `#[checkfree]`, plus the two reports built on them,
`mote size --why` and `mote size --checks`. The code follows this file;
when they disagree, the code is wrong or this file is changed first, in
the same commit.

The passes run on the IR (docs/ir.md) after lowering and before async
lowering (task 13, docs/async.md) and the backend (task 15). Each is a function
`int pass_x(struct ir_program *)` that returns the number of errors it
reported, leaves an IR the verifier accepts (docs/ir.md §6), and can be
dumped on its own with `mote ir --after x`. They run in this order:

| stage | function | what it does |
|---|---|---|
| `lower` | `ir_lower` / `ir_lower_start` | the typed AST to IR (docs/ir.md) |
| `reach` | `pass_reach` | lowers what the entry points reach, drops the rest (§2) |
| `mono` | `pass_mono` | instantiates generic functions, merges identical instances, sizes them (§3) |
| `mconst` | `pass_mconst` | folds constants, manifest facts and constant parameters into immediates (§4) |
| `checks` | `pass_checks` | deletes the checks a range analysis proves, records the rest (§5) |
| `checkfree` | `pass_checkfree` | refuses a `#[checkfree]` function that still has a check (§6) |
| `async` | `pass_async` | turns async functions into state machines (docs/async.md, `src/async.c`) |

A pass runs only when the ones before it reported no error. The last
stage, `async`, is specified in docs/async.md; this file covers the
others. The
verifier runs after every stage in `MOTE_DEBUG` builds and with
`mote ir --verify`; a verifier failure is a compiler bug.

## 1. Lowering on demand

`mote ir --after lower` lowers the whole program eagerly, as task 11
specified: every function of every loaded module, and every construct the
Phase 1 IR does not support is reported, used or not.

Every later stage starts from `ir_lower_start(p)` instead: an empty IR
program whose functions are lowered **when a pass reaches them**
(`ir_lower_entry` makes an entry point's signature, `ir_lower_body` lowers
one function's body; a call in a body makes its callee's signature,
nothing more). So a construct the IR cannot lower is reported only when it
is in a function some entry point reaches: an unused function in the
standard library, or in the program, that uses `f32` does not stop
`mote ir`. Statics are made on first use the same way, and string
literals with the function that contains them.

Lowering errors are reported by `pass_reach` and `pass_mono`, the two
passes that lower.

## 2. `pass_reach`: reachability

### Entry points

| entry point | rule |
|---|---|
| `fn main` | `main` of the root module (the module of the files on the command line) |
| `#[isr(V)]` | every interrupt handler of every loaded module; it binds vector `V` |
| `#[thread]` | every thread function of every loaded module (the concept's rule; threads are a hosted feature, and nothing in Phase 1 gives them meaning beyond being kept) |
| `core` blocks | none in Phase 1: the parser keeps a `core` block opaque and the IR cannot lower it (docs/ir.md §8), so it contributes no entry point until it can |

**Library mode.** A root module without `fn main` is not a program that can
be built, but it is still worth looking at with `mote ir`: then every
function of the root module that gets an IR function of its own
(docs/ir.md §5: not generic, with a body, no `fn` parameter, not a type
function) is an entry point too, in declaration order, and `-v` says
`library mode`. `mote build` (task 15) will require `main`.

Entry points are listed in that order: `main`, then the root module's
functions in library mode, then interrupt handlers and thread functions in
module order and declaration order. `ir_program.entries` keeps the list.

### The walk

From the entry points, breadth first in that order, over the edges of the
call graph: `call`, `future` and `spawn` name their callee. A reached
function that is not lowered yet is lowered then — unless it is an
**instance**: a function with type arguments, or a space instance
(`first[flash]`). Those keep their signature and wait for `pass_mono`,
which instantiates them (§3); their callees are not reached yet. A reached
function's `global` instructions keep their statics alive.

Everything not reached is deleted: functions (in an eagerly lowered
program, which `pass_reach` also accepts), and statics no kept function
references (string literals included). Kept functions stay in the order
they were made; kept statics in the order they were made.

### Vectors

`ir_program.vectors` records each bound vector: its name, its number in
the device's `VECTORS` (or -1 without a device), and the kept `#[isr]`
function that handles it, sorted by number. A vector no handler binds is
not listed; the backend (task 15) points it at the reset vector when
`opt = "size"`. The dump prints the table first (§8).

## 3. `pass_mono`: monomorphisation

### Instantiation on demand

`pass_mono` walks the call graph again from the entry points and lowers
every reached function whose body is not lowered yet: the instances
`pass_reach` left pending, and whatever their bodies reach in turn
(further instances, and plain functions only an instance calls). A
generic function is therefore instantiated exactly when the program
reaches it with those type arguments, and never otherwise. Then
everything not reached is deleted again, as in §2.

### Merging

Two instances of the same declaration **merge** when they would be the
same machine code. They are compared position by position: the same
blocks, instructions, operands, slots, registers and callees (a callee
compared by the function it was merged into), where

- registers, slots and the types of `memcpy` and `fill` are compared by
  **representation** (`ir_same_rep`, docs/ir.md §6): integers of the same
  width and byte order whatever their signedness, references of the same
  space to targets of the same representation, arrays of the same mode
  and length, structs and tuples with the same layout and fields of the
  same representation, `Option`/`Result` of the same size over payloads
  of the same representation; every other type only equal to itself;
- where an instruction's meaning depends on signedness or type, the type
  must be **equal**: ordering comparisons (`lt le gt ge`, by the type of
  their operands), `shr`, `div`, `rem`, `cast` (its source and its result),
  `ovf_*`, and every `check_*` (its checked type); `intrinsic` compares its
  suffix (`fits.u8`) as text;
- immediates are compared by their bits at the width of the instruction's
  type, so `255` in a `u8` instance equals `-1` in an `i8` one;
- spans and register names do not count.

Async functions never merge (task 13 gives each its own state machine).

Instances are hashed on that representation, compared within a bucket,
and merged into the first of them in program order; merging repeats until
nothing changes, since a merge can make two callers equal. Every `call`
of a merged instance is redirected to the survivor, the merged instance
is deleted, and the survivor lists it (`ir_func.merged`), which the dump
prints as a comment line above the survivor (§8). Because a caller of the
merged instance passes its own types, the verifier accepts arguments and
a result of the same representation in a call of a function that
absorbed others.

So `sum<u8>` and `sum<i8>` merge when `sum` adds with `+%`, and do not when
it adds with `+`, whose `check_add` traps at different bounds for `u8` and
`i8`.

### Size and the budget

Each kept instance's size is recorded in `ir_func.size`. Until the AVR
backend exists the size is an **estimate: the number of IR instructions**
of the instance after merging; task 15 replaces it with bytes.

The concept's budget: "the compiler warns when one expansion passes a
configurable number of bytes". The number is the `mono_budget` key of the
`[build]` table of `mote.toml`, a positive integer, 256 by default
(`OPT_MONO_BUDGET`); until the backend exists it is compared with the
estimate above. An instance over it gets a warning, not an error, at its
function's name, naming the instance:

```
big.mt:3:4: warning: the instance 'sum<u8>' has 300 IR instructions, more than the monomorphisation budget of 256 ([build] mono_budget in mote.toml)
```

Only instances are measured (type arguments or a non-ram space); a plain
function is not an expansion.

## 4. `pass_mconst`: constant propagation

The pass is a conditional constant propagation over the whole program:
optimistic, over the lattice *unknown yet* / *one constant* / *varying*,
per register and flow-insensitive within a function (a register that the
IR writes several times is a constant only when every executable write
gives the same value), with **executable blocks** (a `cbr` on a constant
makes only one successor executable) and **interprocedural** parameters
and results: a scalar parameter is a constant when every executable call
site passes that constant, and a call's result is a constant when every
executable `ret` of the callee returns it. Entry points' parameters (in
library mode) vary. It iterates until nothing changes; every value only
moves down the lattice, so it terminates.

What is a constant:

- immediates, and the results of `copy`, arithmetic, bitwise operations,
  shifts by less than the width, comparisons, `neg`, `not`, `cast` and
  `ovf_*` on constants, computed exactly as the backend would (wrapping
  in the result's width; signed or unsigned by type). Division and
  remainder by zero, and signed `MIN / -1`, are left alone; integers with a
  byte order (`u16be`) are not folded;
- **loads from constants**: `global` of a static that cannot change (a
  `const`, a flash static, a `static` that is neither `var`, `shared` nor
  an `Atomic`) gives a known address; `field`, `elem` with a constant
  index and `payload` follow it into the static's initial value; `load`
  and `get_tag` through a known address are constants. This folds
  manifest facts: `PB0.bit`, `DEVICE.clock` (the F_CPU every divisor and
  prescaler is computed from), a `Pin` constant's fields;
- **constant aggregates passed by value**: a `byval` parameter whose
  every call site passes a slot just filled by `memcpy` from the same
  constant (nothing between the copy and the call writes memory), and
  that the callee only reads through (never stores to, copies into,
  passes on or returns an address derived from it), is a known address
  in the callee. So a `Pin` handed to a `#[claim]` function folds there.

Register addresses are already immediates in the lowered IR
(`load.io PORTB@0x38`).

Then each function is rewritten: a register operand known to be a
constant becomes an immediate (except in a `cast`, an `intrinsic` or an
`ovf_*` that stays, whose operand's type would be lost with it); an instruction without side effects whose
result is a constant becomes `copy` of it; a `cbr` on a constant becomes
`br`; a check whose operands are all immediates and that cannot fail is
deleted (one that always fails stays, for §5 to report); blocks no longer
reached are dropped; instructions without side effects whose result
nobody reads are deleted (`load.io` and calls are kept); statics nobody
references any more are dropped.

**Register writes.** Last, in each block: `%a = load.io R`, `%b = or %a, C`,
`store.io R, %b` (or `and %a, ~C`) where `C` is one run of bits of an
8-bit register of the device, `%a` and `%b` are read nowhere else, only
instructions without side effects stand between the load and the store,
and every bit outside `C` is plain read-write or reserved (no `w1c` or
`w1t` bit, whose value written back would act), becomes one
`field_rmw.io R, v, mask C, …, keep K` with `v` all ones (for `or`) or 0
(for `and`) and `K` the register's other read-write bits — the same
instruction `R.f = v` lowers to. This is what makes `PORTB |= 1 << p.bit`
with a constant pin one `sbi`.

What it does not do: it does not delete calls (a call of a function whose
result is known is kept for what it does), does not remove parameters,
and does not track a register that is written with different constants
on different paths.

## 5. `pass_checks`: check elimination

A forward value-range analysis per function over the CFG: an iterative
worklist over blocks (lowest block number first), no recursion. The state
at each point gives every integer register of at most 32 bits (and every
unit quantity of at most 4 bytes) an interval `[lo, hi]` in its type's
values, and two symbolic facts about slices: *equals the length of slice `p`* and *is
below the length of slice `p`* (`p` a register holding a `&[T]`, whose
length cannot change). Wider integers are always their full range.

- Parameters start at their type's range. Immediates are points.
- Transfer: `copy` copies; `add`/`sub`/`mul` give the exact interval when
  it fits the type (always, right after a `check_*` on the same operands,
  which traps otherwise) and the type's range when it may wrap; `and`
  with a non-negative side is at most that side (`i & 15` is `0..=15`);
  `rem` by a positive interval is below it; `shr` divides; `or`/`xor` of
  non-negative values stay below the next power of two; `cast` keeps the
  interval when it fits the result type; `len` of a `[T; ..N]` is
  `0..=N`; `len` of a slice is `0..=max` and equals that slice's length;
  everything else (loads, calls) is the type's range.
- A check that passes refines its operands: after `check_lt i, n`,
  `i < n` holds.
- **Branches** refine: on each edge of a `cbr` on a comparison of two
  values (when neither was written between the comparison and the
  branch), both sides are narrowed (`i < 16` on the true edge, `i >= 16`
  on the false one); an edge whose narrowing is empty is not taken.
  `lt i, len` makes `i` below that slice's length.
- At a block with an incoming back edge (a loop head), joins **widen**: a
  bound that moves after the first visit goes straight to the type's
  limit, so the analysis terminates; the branch at the loop head then
  narrows it again.

A check is deleted when the state before it proves it cannot fail:

| check | proved when |
|---|---|
| `check_lt i, n` | `i.hi < n.lo`, or `i` is below the length of the slice `n` is the length of |
| `check_le a, b` | `a.hi <= b.lo`, or both are the length of one slice, or `a` is below the length of the slice `b` is the length of |
| `check_add/sub/mul a, b : T` | the exact interval of the result fits `T` |
| `check_div a, b : T` | `b` excludes 0, and for a signed `T`, `a` excludes `MIN` or `b` excludes -1 |
| `check_neg a : T` | `a.lo > MIN` |
| `check_shift n : T` | `0 <= n.lo` and `n.hi < width(T)` |

So `for i in 0..16 { a[i] }` over a `[u8; 16]` keeps no check, nor do
`if i < 16 { a[i] }`, `a[i & 15]`, `a[b as usize]` for a `[T; 256]` and a
`u8` `b`, or `xs[i]` inside `if i < xs.len`. What it does not prove: a
value outside one interval (`b != 0` narrows `b` only when 0 is an end of
its range, so it proves `a / b` for an unsigned `b` but not for a signed
one), a relation between two registers other than "below a slice's
length" (`i <= j`), induction that needs more than a bound and a branch
(`while i != xs.len { xs[i]; i += 1 }`), facts about memory (a value
loaded from a static or a field is its type's range), and anything
through a call.

Every check that remains is recorded in `ir_program.checks` with its
function, trap reason, span and a reason text that names the expression
and the intervals the analysis found. The kind word (used by `--checks`
and §6) follows the trap reason: `bounds`, `overflow`, `division`
(`div_zero`), `shift`.

| kind | reason |
|---|---|
| bounds (`check_lt`) | `index 'i' of 'buf' is not proven in bounds (index 0..=255, length 16)` |
| bounds (`check_le`, start against end) | `the start of slice 'xs[a..b]' is not proven to be at most its end (start 0..=65535, end 0..=65535)` |
| bounds (`check_le`, end against length) | `the end of slice 'xs[a..b]' is not proven to be within the length (end 0..=65535, length 0..=65535)` |
| overflow (`check_add/sub/mul`) | `'a + b' is not proven to fit u8 (operands 0..=255 and 0..=255)` |
| overflow (`check_neg`) | `'-x' is not proven to fit i8 (operand -128..=127)` |
| division (`check_div`) | `'a / b' is not proven free of a zero divisor (divisor 0..=255)`, or `… free of overflow (MIN / -1)` |
| shift (`check_shift`) | `'1 << n' is not proven to shift by less than 8 (amount 0..=255)` |

After deleting checks the pass deletes what only they read (a `len`, a
`cast` of the index), as in §4.

The index and base of a bounds check are taken from the source text of
the indexing expression (`buf[i]`), the expression of the others from the
text of their span, with runs of white space as one space and at most 48
characters (then `...`).

The analysis keeps one state per block; a function needing more than
`OPT_RANGE_MAX_CELLS` (4 194 304) register states (blocks times
integer registers) is an error naming the limit. A check in a block the
analysis finds no path to (an edge whose narrowing is empty, or code
after a check that always fails) is deleted: it cannot run.

## 6. `pass_checkfree`

A kept `#[checkfree]` function that still has a check after §5 is an
error at the check's span, for each remaining check, as
`#[checkfree] fn NAME still has a KIND check: REASON` (§5's kind word and
reason text):

```
k.mt:4:5: error: #[checkfree] fn kernel still has a bounds check: index 'i' of 'buf' is not proven in bounds (index 0..=255, length 16)
```

The rule covers the function's own body, inline expansions included
(functions with `fn` parameters and trailing blocks, docs/ir.md §4), and
not the functions it calls, which can be marked themselves. Each instance
of a generic `#[checkfree]` function is checked.

## 7. Reports

### `-v`

With `-v`, every pass that runs prints what it did to **stderr**, one or
more lines starting with its stage name, in a fixed order, so a golden
case can lock it (`mote ir` prints the IR on stdout):

```
reach: entry points: main, tick (isr TIMER0_OVF)
reach: kept 3 functions (2 instances pending) and 1 static
reach: not reached: unused
reach: vectors: TIMER0_OVF -> tick
mono: instantiated sum<u8>, sum<i8>
mono: merged sum<i8> into sum<u8>
mono: 1 instance kept, 1 merged
mono: sizes (IR instructions): sum<u8> 14
mconst: folded 2 loads of constants, 4 operations, 1 branch, 1 parameter and 0 results; deleted 1 check on constants; 1 register write became field_rmw; dropped 0 functions and 1 static
checks: removed 2 of 3 checks; 1 remains
checkfree: 1 #[checkfree] function, 0 refused
```

An entry point is annotated with how it is one when it is not `main` or a
root-module function in library mode (`(isr V)`, `(thread)`). The
`library mode`, `not reached`, `vectors`, `instantiated`, `merged` and
`sizes` lines appear only when they have something to say; the others
always. "Not reached" lists the functions with a body that would get an
IR function of their own, in every loaded module, that no kept function
comes from, in module and declaration order. "Dropped" counts what
became unreachable during the pass (a call in a branch folded away, a
static whose loads all folded).

### `mote size --why FN FILE…`

Runs the passes through `checks` (not `checkfree`, so a refused kernel
does not hide the answer) and prints the call chain that keeps `FN`
alive:
a breadth-first walk of the final call graph from the entry points, in
their order, visiting each function's calls in block and instruction
order, so the chain is a shortest one and ties go to the earlier entry
point and the earlier call:

```
sum<u8> is kept alive by:
  main (entry point: fn main)
  -> blink, called at why.mt:12:5
  -> sum<u8>, called at why.mt:7:9
```

`FN` is an IR function name (`sum<u8>`, `crc16.compute`); a name that
matches no kept function but is the name of kept instances (`sum`)
prints the chain of each. A merged instance says what it was merged into
and prints the survivor's chain. A function that exists in the program
but is not kept prints `'FN' is not kept: no entry point reaches it`.
All of these exit 0; a name that is no function of the program is an
error (exit 1).

### `mote size --checks FILE…`

Runs the passes through `checks` (not §6, so a refused kernel is still
listed) and prints every remaining check, sorted by file, position and
function, then a total:

```
k.mt:4:5: bounds check in fn kernel: index 'i' of 'buf' is not proven in bounds (index 0..=255, length 16)
1 check remains
```

or `0 checks remain`.

### Substitutions while the backend does not exist

- Task 12's done criterion says an unused function is "absent from the
  `.hex`". There is no `.hex` before task 15; the golden case checks that
  it is absent from the final `mote ir` dump and that
  `mote size --why` says it is not kept.
- An instance's size is its IR instruction count (§3), and `mono_budget`
  is compared with it, until task 15 records bytes.
- Plain `mote size` (the per-function and per-static byte table) needs
  the backend: it says so and exits 3 (`EXIT_NOTYET`).

## 8. The dump after the passes

The dump of docs/ir.md §7, plus:

- after `reach`, the vector table first, one line per bound vector:
  `vector 5 TIMER0_OVF -> @tick` (`vector - NAME` without a device);
- a function that is reached but not instantiated yet (after `reach`):
  its header and the body `  // pending: instantiated by pass mono`;
- above a function that absorbed merged instances, a comment line
  `// merged: sum<i8>` listing them.

## 9. Limits

| limit | value | where |
|---|---|---|
| `OPT_MONO_BUDGET` | 256 | default of `[build] mono_budget` (a warning, not a limit) |
| `OPT_RANGE_MAX_CELLS` | 4 194 304 | register states of one function in §5 |

The program's own limits (`IR_MAX_FUNCS` and the others in docs/ir.md §10)
apply to what the passes lower.
