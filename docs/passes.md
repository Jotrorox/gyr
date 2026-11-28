# Whole-program passes — the specification of `src/opt.c`

This file is the spec of the whole-program passes (Phase 1, task 12):
reachability, monomorphisation, manifest constant propagation, check
elimination and `#[checkfree]`, plus the two reports built on them,
`mote size --why` and `mote size --checks`; and of the last middle-end
stage, inlining and the clean-up after it (task 16, §9, `src/inline.c`).
The code follows this file; when they disagree, the code is wrong or this
file is changed first, in the same commit.

The passes run on the IR (docs/ir.md) after lowering; all but `inline`
before async lowering (task 13, docs/async.md), `inline` after it, and the
backend (task 15) consumes what `inline` leaves. Each is a function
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
| `events` | `pass_events` | refuses two tasks that can wait for one event at once (docs/exec.md §14.6, `src/events.c`) |
| `flatten` | `pass_flatten` | inlining before async lowering (§9.1) |
| `async` | `pass_async` | turns async functions into state machines (docs/async.md, `src/async.c`) |
| `inline` | `pass_inline` | inlines calls, replaces slots by registers, folds again (§9, `src/inline.c`) |
| `vectorize` | `pass_vectorize` | on a host at `opt = "speed"`: counted loops in lanes, or versioned without the checks a guard before the loop proves (docs/simd.md §12, `src/vectorize.c`) |
| `simd` | `pass_simd` | rewrites SIMD vectors and operations into what each function's instruction set has: native, split, or scalar per lane (docs/simd.md §5, `src/simd.c`) |

A pass runs only when the ones before it reported no error. The stage
`async` is specified in docs/async.md and `vectorize` and `simd` in
docs/simd.md; this
file covers the others. The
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
| `exec.micro.run` | when `main` is `async fn main` and the micro executor is loaded: what the reset starts (`IRF_START`, docs/exec.md §1) |
| `#[isr(V)]` | every interrupt handler of the root module, and a library's handler when the program uses the library (below); it binds vector `V` |
| `#[trap]` | the trap handler's hook, `fn on_trap(t: Trap)` (at most one, docs/exec.md §6) |
| `#[c_callback]` | a callback the walk meets as a `fnaddr` (a program handing it to C), and one the linked C objects call by its name: the program's link (docs/cabi.md §5) is made, the callbacks its objects reference are rooted, and the walk and the link run again until none is new; a core block's program that reaches the C boundary is an error; on an AVR part a program on the boundary is refused (docs/cabi.md §9) |
| `clock_init` | on a Cortex-M part (a manifest with `CORTEX`), the device module's `fn clock_init()`, the start-up hook the startup calls before main (`IRF_INIT`, printed `init`; docs/thumb.md §3) |
| `#[thread]` | every thread function of every loaded module (the concept's rule); on a host with `CAPS.threads` each is instead the one root of a thread program of its own (docs/threads.md §2), and main's program does not root it |
| `core` blocks | none in Phase 1: the parser keeps a `core` block opaque and the IR cannot lower it (docs/ir.md §8), so it contributes no entry point until it can |

**Library mode.** A root module without `fn main` is not a program that can
be built, but it is still worth looking at with `mote ir`: then every
function of the root module that gets an IR function of its own
(docs/ir.md §5: not generic, with a body, no `fn` parameter, not a type
function) is an entry point too, in declaration order, and `-v` says
`library mode`. `mote build` (task 15) will require `main`.

Entry points are listed in that order: `main` (and the executor's
`run`), then the root module's functions in library mode, then interrupt
handlers, thread functions and the `#[trap]` hook in module order and
declaration order, then the libraries' handlers as they are bound.
`ir_program.entries` keeps the list.

**An accelerated trait's call** (task 65, docs/accel.md §2): when the
walk meets a call of an `#[accel]` function of a trait module whose trait
resolved to an engine (`accel_target`), the call is made a call of the
engine's function of that name, lowered on demand with the callee
instance's address spaces (`ir_lower_like`), and the walk goes on
from there; the software function is kept only if something else calls
it. `-v` adds a line per trait: `reach: accel: sha256 is
hal.accel.rp2350_sha256 (hardware)`.

**A library's handler** — an `#[isr]` function of a module other than the
root module — is bound when the program uses the library: when a kept
function that is not a handler belongs to its module. After the walk,
each such handler becomes an entry point and the walk runs again, until
none is added. A library exists to serve its functions, and its handler
feeds what they read (the micro executor's tick in `hal.timer.tick`, the
pin changes of `hal.gpio.edge`), so a program that loads `hal.timer`
for `delay` binds no `TIMER0_OVF`, and may bind it itself. Two bound
handlers of one vector from different modules are an error at the
program's (`vector V has two handlers: A, and B, which the program binds
by using module M`); two in one module are the manifest pass's
(docs/manifest.md §6). A standard-library handler of a vector the part
does not have (docs/manifest.md §6) is an error when it would be bound
here, naming the module that binds it.

A wait on a pin change binds `hal.gpio.edge`'s handler for its vector V
but does not turn V on. When that handler is bound and no kept function
that is not async carries `#[sense(_, V)]` (`pcint.enable`; `edge`
itself carries one for its edge argument, and is a wait), each kept call
or `future` of `hal.gpio`'s `edge` is an error: `this wait on a pin
change never ends: nothing in the program turns V on; call hal.pcint's
pcint.enable(P) first`, where P is the call's pin (the receiver of
`btn.edge()`, or the first argument of `gpio.edge(btn)`). One error per
call site (docs/exec.md §5).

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

What only an instance reaches can use a library: a generic driver's
async method awaiting a program's FIFO calls the engine's `wantedN()`
(docs/program.md §14.2), whose module holds the block's interrupt
handler (the ws2812 driver's `send<count>`, docs/drivers.md §9). So
`pass_mono` binds library handlers as `pass_reach` does (§2, the same
rule and refusals), walking again after each, then makes
`ir_program.vectors` again and checks two handlers of one vector; `-v`
says `mono: bound H, which only an instance's callees use`. A
`hal.cpu.bound(v)` that `pass_reach` already folded is not revisited: a
handler bound only here does not change it.

The callbacks the linked C objects call by name (docs/cabi.md §6) are
rooted the same way: `pass_reach` links and roots what the program's
extern calls pull in, but an extern call only an instance makes (a
driver's start reached through a function over flash and RAM slices,
the Wi-Fi gate's `join(&SSID, &PSK)`, docs/wifi.md §10) is seen here
first, so `pass_mono` runs the link and the rooting again (`c_entries`);
`-v` says `mono: rooted F, which C calls once an instance's extern calls
link it`. `test/hw/esp32c3/web/web.mt` is the golden.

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

Async functions never merge (task 13 gives each its own state machine),
except as follows.

**Flash and RAM, one code.** On a part that reads flash with the loads it
reads RAM with (a Cortex-M or a RISC-V part, `manifest_bus_part`: a
manifest with `CORTEX` or `RISCV`), a reference to flash and one to RAM
have the same representation (`ir_same_rep_mapped`) and `load.flash` is
`load.ram`'s code, so a function's instances for flash and RAM
arguments (`net.write[ram,flash]` and `net.write`) merge, its all-ram
instance among them (which is no instance elsewhere), and so do async
ones that are no task (a spawned function and a `#[pool]` keep their
own). The all-ram instance survives where there is one. The AVR, whose
flash is another address space (`lpm`), keeps both. A survivor that
absorbed an instance with a flash parameter is marked `IRF_FLASHREF`, and
so are its poll and cancel functions after async lowering: it may read
any flash constant, and `mote stack`'s and `mote timing`'s XIP lines
count all of them for it (docs/stack.md §10.2), as for an instance in
flash; a caller that passes the reference on was an instance in flash
too, and merged the same way, so the mark follows the reference
(`test/accel/sha256.mt` under `--profile --xip`: `same`, given a digest
from flash through `vector`). The verifier accepts the flash reference
where the survivor takes a ram one, and the other way round (docs/ir.md
§6); stage inline copies such a call's callee with a register of the
parameter's type set by a `copy` from the argument, and the folding of a
constant slice's `elem` does not look through that copy. The web-server
gate's std.http, std.net and std.wpa instances for flash and RAM: about
2.3 KB (docs/wifi.md §8).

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

Each kept instance's size is recorded in `ir_func.size`: here an
**estimate, the number of IR instructions** of the instance after merging
(what `-v` prints as `mono: sizes (IR instructions)`); when the AVR
backend runs (`mote build`, `mote size`, `mote sim FILE.mt`) it replaces
the estimate with the instance's **bytes** (docs/avr.md §8).

The concept's budget: "the compiler warns when one expansion passes a
configurable number of bytes". The number is the `mono_budget` key of the
`[build]` table of `mote.toml`, a positive integer, 256 by default
(`OPT_MONO_BUDGET`), and it is compared with the bytes, so the warning
comes from the backend, after the code exists (`mote ir`, which runs no
backend, does not warn). An instance over it gets a warning, not an
error, at its function's name, naming the instance:

```
budget.mt:9:4: warning: the instance 'big<u16>' has 78 bytes, more than the monomorphisation budget of 12 ([build] mono_budget in mote.toml)
```

Only instances are measured (type arguments or a non-ram space); a plain
function is not an expansion. An instance that §9 copied into its
callers has no bytes of its own and is not measured (its bytes count in
its callers). `test/opt/budget` is the golden (it sets `opt = "debug"`,
so its instances stay functions).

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
- a **unit of a constant**, `intrinsic unit.M(c)` (`n.ns()`, `n.us()`,
  … on a value that is a constant only here, such as a parameter every
  call passes the same): `c` times the unit's scale (`ir_unit_scale`: 1
  for `ns`, 1000 for `us`, …), so a delay computed from it is an immediate
  and the exact counted loop of docs/avr.md §6.8 (`test/opt/mconst_unit.mt`);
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
`ovf_*` that stays, whose operand's type would be lost with it; the
operand of `intrinsic spin` is always a `Duration`, so it does become an
immediate, which is how `timer.delay(500.ms())` turns into an exact
counted loop, docs/avr.md §6.8; those of `intrinsic uart_tx`, whose
types are fixed, become immediates too, so a constant pin's mask reaches
the backend, docs/avr.md §6.9); an instruction without side effects whose
result is a constant becomes `copy` of it; a `cbr` on a constant becomes
`br`; a check whose operands are all immediates and that cannot fail is
deleted (64-bit unsigned ones included, decided exactly; one that always
fails stays, for §5 to report); blocks no longer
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
at each point gives every integer register (and every unit quantity) an
interval `[lo, hi]` in its type's values, and two symbolic facts about
slices: *equals the length of slice `p`* and *is below the length of slice
`p`* (`p` a register holding a `&[T]`, whose length cannot change). On a
64-bit target (a host) each slice's length is an interval of the state
too (task 87): a register that equals it narrowed by a check or a branch
narrows it, a `len` of the slice starts from it, and a write of the slice
register makes it unknown again; so a check `V.load` makes of a length in
an outer loop proves the same check in the inner one (the FIR filter's
`len ≥ 16`). Those intervals are added only while the function's states
stay within `OPT_RANGE_MAX_CELLS`. Bounds
are 64-bit signed: a 64-bit register's bound at or past 2^62 (`IV_BIG`)
is its type's end, which then means *unbounded* on that side (a `u64` or
a host's `usize` may be above INT64_MAX, the end the interval gives it);
no rule derives a bound from an unbounded side (it is unknown there,
its slice facts kept), an immediate of an unsigned 64-bit operation that
int64 holds as negative is unknown, and the edges' narrowing saturates.
Until task 77 wider integers were always their full range, so on a 64-bit
host no `usize` index was proven and `#[checkfree]` kernels did not build
(`std.crypto.sha256.compress`).

- On a 64-bit target (a host) a capacity array's length (`[T; ..N]`,
  every growing array's view) is such a fact too, like a slice's, while
  nothing that may change it runs (§5.1): `for i in 0..ps.len() { ps[i]
  }` keeps no check (task 87). After `set_len p, v` (v a register) v
  equals the length of p, is at most p's capacity N from there on (a
  length never passes it: round 3, so a length carried in a register keeps
  the `0..=N` its `len` gave, graph's `start` bound for pass_version), and
  p's length interval is v's: a `len` that
  docs/host.md §17's passes forward from the stored value, or a length
  they carry in a register across a loop and store on its way out, keeps
  what `len p` gave (graph's `start[u + 1]` after its push loop; round 2
  of task 87).
- On a host a value may also be *at most the length of slice `p`*:
  where two paths meet, one bringing "equals the length of p" and the
  other "is below it" (or either and "at most"), the value is at most
  it; `sub x, y` with x at most p's length, y at least 1 and x not
  below y's largest value (no wrap) is below it. So `var i = xs.len();
  while i > 0 { i -= 1; xs[i] }` keeps no check (round 4 of task 87:
  respond's digits pushed in reverse, `test/opt/speed/down.mt`); a count
  from one more keeps its check. A `check_le` of a value at most p's
  length against that length passes too.
- Parameters start at their type's range. Immediates are points.
- Transfer: `copy` copies; `add`/`sub`/`mul` give the exact interval when
  it fits the type (always, right after a `check_*` on the same operands,
  which traps otherwise) and the type's range when it may wrap; `and`
  with a non-negative side is at most that side (`i & 15` is `0..=15`);
  `rem` by a positive interval is below it (on a host an unsigned
  dividend unbounded above too, task 87, and a signed one not below 0,
  round 3: respond's `b'0' + (d % 10) as u8` inside `while d > 0`); `shr` divides (on a host an
  unsigned 64-bit value unbounded above, shifted by 2 or more, is below
  2^62); `or`/`xor` of
  non-negative values stay below the next power of two; `cast` keeps the
  interval when it fits the result type; `len` of a `[T; ..N]` is
  `0..=N`; `len` of a slice is `0..=max` and equals that slice's length,
  where on a 64-bit target (a host) `max` is 2^57 / the element's size
  (a slice spans memory, and no host gives a process more than 2^57 bytes
  of address space, five-level paging included; an element of no size or
  of variable size keeps the type's range), so an index below a length
  plus a small constant fits a `usize` (task 87);
  `not` of an unsigned 64-bit value is its type's range; everything else
  (loads, calls) is the type's range.
- A check that passes refines its operands: after `check_lt i, n`,
  `i < n` holds. On a host, what a check or a branch finds of a register
  holds of the register it was cast or copied from earlier in the block,
  when that one was not written since and the cast kept its value (the
  same machine integer, or a value the result type holds): `i as usize <
  len` bounds i too, so lru's `i + 1` after `slots[i]` keeps no check
  (task 87); and a cast that keeps its value keeps its operand's facts
  about lengths (`items[n].prev` after `items[n].next` keeps one check).
  Also on a host, `check_le a, b` (or `check_lt`) whose b is `add a, c`
  earlier in the block, c ≥ 0 (c ≥ 1), a not written since, is proven
  when that add is exact in the state before it (`&s[i..i + 8]`'s start
  against its end).
- The exact interval of an `add` or `sub` is computed while the operands'
  bounds are below 2^61 (their sum stays below `IV_BIG`), of a `mul`
  while they are below 2^40 (and the products fit int64). (Until task 87
  both were 2^40; the ESP parts' `u64` arithmetic of deep-sleep times lost
  checks with the change: `test/power/kept.mt`, and the simulator times
  of test/power and test/hw/esp32c3 moved by microseconds.)
- **Branches** refine: on each edge of a `cbr` on a comparison of two
  values (when neither was written between the comparison and the
  branch), both sides are narrowed (`i < 16` on the true edge, `i >= 16`
  on the false one); an edge whose narrowing is empty is not taken.
  `lt i, len` makes `i` below that slice's length.
- At a block with an incoming back edge (a loop head), joins **widen**: a
  bound that a back edge moves goes straight to the type's limit, so the
  analysis terminates; the branch at the loop head then narrows it again.
  A back edge (an edge to an ancestor in a depth-first walk) widens only
  what it brings beyond the join of the head's forward edges, which is
  kept apart and never widened: a register the loop does not change keeps
  the range its entry gives it, so an outer loop's counter keeps its
  bounds in an inner loop (`test/opt/checks_nested.mt`; it once widened
  at the inner head, and task 71's blur kept every check of its kernel).
  What forward edges bring changes only as often as the blocks before the
  head do, so this terminates too.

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

Under `opt = "speed"` a host's backend runs the analysis once more on
each function after its clean-up (`opt_checks_again`, docs/host.md §17's
step 5), when one value is computed once per block: it deletes what it
proves then and records nothing, so `mote size --checks` and `--traps`
list what this pass left.

The index and base of a bounds check are taken from the source text of
the indexing expression (`buf[i]`), the expression of the others from the
text of their span, with runs of white space as one space and at most 48
characters (then `...`).

The analysis keeps one state per block; a function needing more than
`OPT_RANGE_MAX_CELLS` (4 194 304) register states (blocks times
integer registers) is an error naming the limit. A check in a block the
analysis finds no path to (an edge whose narrowing is empty, or code
after a check that always fails) is deleted: it cannot run.

### 5.1 Lengths that do not change

A capacity array's length is in memory, and a push, a pop or a clear
changes it through `set_len`. What else may change it is what
`src/opt_alias.c` decides, for the range analysis above and the speed
passes of docs/host.md §17 alike. Each register has a *root*, found by
following the one write of each register through `copy`, a `cast`
between references, `field`, `elem`, `payload` and `mkslice`:

| root | of |
|---|---|
| slot k | `addr $k` |
| static s | `global @s` (not a data stack's region) |
| parameter p | a reference parameter the body never writes |
| fresh view r | r = `cast` of an element of a data stack's region to a growing array's view: a growing array's declaration (docs/stacks.md §7) |
| unknown | anything else: a loaded reference, a register written twice, a cast from an integer |

Two roots *may alias* unless they are two different slots, two
different fresh views (both alive: data stacks allocate them apart), a
slot or a fresh view and anything but unknown (a parameter points at
memory older than the call, a static is no slot), or two different
statics. Two parameters may be one array (`f(&x, &mut x)` is a program
Mote accepts), a parameter may point at a static, and unknown may be
anything. A slot or fresh view *escapes* when a register of its root is
used other than to read or write through it, to derive an address of
the same root, as an integer, in a comparison, by a check or a pure
intrinsic (`root_check`, `simd`, `fits`, `unit`, `cpu`), or by `ret`: a
call may reach it then.

An instruction may change the length of the array at register r when it
is a `set_len`, `memcpy` or `fill` into a register whose root may alias
r's — but a `memcpy` or `fill` of an object that holds no length
(scalars, and fixed arrays, structs and tuples of them) into an address
of that object's type that is no cast (an element's, a field's, a
slot's or a static's, through copies, or a reference parameter never
written) writes that object's bytes alone and changes no length (round
4 of task 87: a record's array field filled by a push in a loop); a call, a `future`, `spawn`, `cancel` or `await_take`, or an
intrinsic other than the pure ones, unless r's root is a slot or fresh
view that does not escape. Under `opt = "speed"` on a host a call does
not either when its callee is marked `IRF_NOLENW` (`opt_mark_nolenw`,
before docs/host.md §17's passes): none of its instructions may change
a length its caller can see — a `set_len`, `memcpy` or `fill` into its
own slots or fresh views only, which die with its frame, no async
instruction, no intrinsic but the pure ones — and it calls only
functions so marked, to a fixed point (a recursive tree walk: the
length its next node's bounds check reads after a call is the one before
it). A scalar store never does: no scalar a
program can address is a length. Facts about a length are kept from one
instruction to the next unless the root is a `static shared` (another
core may push to it at any moment; an ISR or a signal's handler touches
no plain static var, docs/calls.md §2, and a thread's statics are its
own, docs/threads.md §4). In the analysis, such an instruction ends the
facts "equals the length of r", "is below the length of r" and r's
length interval for each r it may change.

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
alive (the chain of the program as written, before §9 inlines anything):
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

Then the stages after `checks` run (`async` and `inline`; `checkfree`
only refuses and stays out, as above), and for each function of that name
(or merged into one, or an instance of that name) that `inline` removed
because its body was copied into every caller (§9), one line says where
its code went, so the answer stays true of the image:

```
led is kept alive by:
  main (entry point: fn main)
  -> blink, called at why.mt:17:5
  -> led, called at why.mt:9:13
led has no code of its own: pass inline copied it into main
```

(`ir_program.inlined` records the removed functions and the kept
functions their bodies went into.)

Then the stage `simd` runs and prints what it did to FN: the vectors it
split or made scalar and the operations that fell back to scalar code,
in FN, in FN's `#[dispatch]` bodies and in the functions FN was copied
into, a line each (docs/simd.md §5.5).

A `#[dispatch]` body (docs/simd.md §8) is reached through the `fnaddr`
of its dispatcher like a `#[c_callback]` fn; `pass_mconst` enters it as
it enters an entry point (its parameters are anything), and `pass_mono`
never merges two functions of different features (`ir_func.feats`), so
the bodies stay apart however alike their IR is.

### `mote size --checks FILE…`

Runs the passes through `checks` (not §6, so a refused kernel is still
listed) and prints every remaining check, sorted by file, position and
function, then a total:

```
k.mt:4:5: bounds check in fn kernel: index 'i' of 'buf' is not proven in bounds (index 0..=255, length 16)
1 check remains
```

or `0 checks remain`.

A data stack's checks (docs/stacks.md §7) are listed as `data-stack
check`: the top after a push or a declaration "is not proven within its
data stack (top …, limit …)", the length at a push "is not proven below
its max = N". The front end already left out every one it proved
(docs/stacks.md §4), so they remain here (`test/stacks/checks_*.mt`).

### `mote size --traps FILE…`

doc.pdf lists `mote size --traps` ("every trap site") and says `.block()`
"is reported by mote size". `--traps` runs the passes through `flatten`,
records every `intrinsic block` (each `.block()` the program keeps),
runs async lowering, and prints every trap site of the IR then: each
remaining check instruction and each `trap` (unwrap, unreachable,
cancelled, …), as `FILE:LINE:COL: REASON trap in fn F` with the reason's
IR name (docs/ir.md §7, the codes of docs/avr.md §7), and each block as
`FILE:LINE:COL: .block() in fn F: spins on the spot`, sorted by file,
position and function, then the totals:

```
traps.mt:14:13: bounds trap in fn main
traps.mt:17:10: unwrap trap in fn main
traps.mt:22:5: .block() in fn main: spins on the spot
2 trap sites: 1 bounds, 1 unwrap; 1 .block() site
```

A site is a source position in one function before `inline` copies
bodies, so a site the backend emits twice (an inlined body) is listed
once. `test/opt/traps.mt`.

doc.pdf's other two `mote size` flags are not in Phase 1: `--diff`
(against the last build: nothing keeps a last build) and `--unsafe`
(every escape hatch; of doc.pdf's list Phase 1 has `.block()`, which
`--traps` lists, `.leak()` and `undefined`).

### Plain `mote size`

`mote size FILE… --target NAME` (no report flag) runs the whole pipeline
and the AVR backend and prints the per-function and per-static byte
table of the image (docs/avr.md §11). The three substitutions task 12
made while the backend did not exist are closed:

- an unused function is absent from the `.hex`: `test/avr/reach.mt`
  checks the image's table (`test/opt/reach.mt` and `why_unused.mt` keep
  showing the same at the IR);
- an instance's size and `mono_budget` count bytes (§3,
  `test/opt/budget`);
- plain `mote size` prints the table (it used to exit 3).

## 8. The dump after the passes

The dump of docs/ir.md §7, plus:

- after `reach`, the vector table first, one line per bound vector:
  `vector 5 TIMER0_OVF -> @tick` (`vector - NAME` without a device);
- a function that is reached but not instantiated yet (after `reach`):
  its header and the body `  // pending: instantiated by pass mono`;
- above a function that absorbed merged instances, a comment line
  `// merged: sum<i8>` listing them.

`mote ir --after speed` is a stage after the last: the program after a
host backend's `opt = "speed"` passes (docs/host.md §17), which the
backend runs first (it needs a host and `[target] opt = "speed"`; an
error says so otherwise).

## 9. `pass_inline`: inlining and the clean-up after it

### 9.1 Stage `flatten`: the same, before async lowering

In a program with an async function, the inlining of this section runs
once more before async lowering, as stage `flatten` (`pass_flatten`,
`mote ir --after flatten`; `-v` says `flatten:`), so that what a task
holds across an await is what it needs: a pin built by `gpio.pin(PB0)
.output()` in a task folds to immediates instead of three bytes of state.
It differs from the inlining after async lowering in three ways:

- a callee called from an async function is small up to
  `OPT_INLINE_FLAT` (24) instead of 5: a value held across an await
  costs RAM in the task's state, and copying a HAL function lets its
  constant arguments fold. A plain function holds nothing across an
  await, so its callees are small up to 5, as after async lowering (a
  program with one async function, such as hal.uart's `write`, does not
  have every 24-instruction helper copied into every plain caller). A
  call that came into the async function with the body of a large plain
  callee (cost over `OPT_INLINE_ONCE_BIG`, 300) is still that plain
  function's call: its body's budget is the plain 5 (the stage marks the
  calls it copies in with such a body), while a call its constant
  arguments make small at the call keeps the 24, so a HAL pin still
  folds. Otherwise a large plain function called once from a task,
  std.net's `output` in its task's `drain`, would have every
  24-instruction helper it calls copied at every call, where called from
  the plain function each stays one function: about 4 KB of the
  web-server gate (docs/wifi.md §8). A small plain function (a HAL
  wrapper such as `hal.dma.start`) brings no mark: what its calls give is
  often held across the task's await (`hal.traits.addr`'s address, 24
  bytes of `test/dma/uart_tx.mt`'s state);
- an **awaited leaf wait** is copied too: a `future @G(args)` whose block
  ends in `await_point` of it, whose resume block starts with its
  `await_take` (or nothing, for `()`), where nothing else uses the future
  and `G` has only leaf waits (docs/async.md §2.2). The future and the
  await go; `G`'s parameters are set from the arguments, its body is
  copied (its points keep the await's span), and its `ret v` gives the
  await_take's value and goes on after the await. Await points are
  numbered again from 0;
- a callee whose own slots hold more than `OPT_FLAT_FRAME` (64) bytes
  is not copied into an async function, even from its one call site:
  copied in, its slots would be the task's state, RAM for as long as the
  task lives (and two such calls two sets of it); called, they are its
  frame on the stack while it runs. std.crypto.aes128's key schedule
  (176 bytes) is the case (docs/accel.md §5);
- a slot of affine type in an async function stays a slot when the
  program has a `cancel` instruction (the cancel glue closes it through
  its slot, docs/async.md §7).

Function references count futures and spawns as well as calls, so an
async function goes when nothing refers to it any more. With `[target]
opt = "debug"` the stage does nothing; without an async function it says
`flatten: no async fn`.

The last middle-end stage (task 16: the size gate), after async
lowering, so that it sees the machines' poll functions as ordinary code.
What doc.pdf asks of it: "Every feature must be explainable in terms of
the instructions it emits", and a blinking LED under 120 bytes; the HAL
is plain Mote functions over pins as values (docs/avr.md §14), and only
copying their bodies into the caller lets a pin that is a constant there
become the immediate of an `sbi`. It runs in four steps. With
`[target] opt = "debug"` in `mote.toml` (doc.pdf: `size | speed | debug`)
it does nothing: every call stays a call, as written (and `-v` says
`inline: off ([target] opt = "debug")`); `size` and `speed` both inline.

**1. Inlining.** Functions are visited callees first (a postorder of the
call graph); in each, every call whose callee qualifies is replaced by a
copy of the callee's body, repeatedly, until none qualifies. A callee
qualifies when it

- has a body, is not `#[noinline]` (a shader's kernel, which `mote size
  --shader` counts as a function of its own, docs/shader.md §15), is not
  an entry point (main, an `#[isr]`, a thread, a
  library-mode root function), not a machine's poll or cancel function
  (they are entered from the task table, docs/async.md; on the micro
  executor `exec.micro.run` calls the polls, and a poll called once is
  copied into the executor's loop like any function called once,
  docs/exec.md §3), and not on a cycle of the call graph; and
- has **one call** in the whole program, unless its body and its
  caller's both cost more than `OPT_INLINE_ONCE_BIG` (300): the call
  it would save is a few bytes, and the larger function's cost is more
  (its frame holds the slots of every body copied in side by side, and
  its registers and the constants its arguments bring spread over more
  code). The executor's loop keeps the small polls it calls (the echo's,
  `three`'s) and calls the large ones (the web-server gate's serve, the
  stack's task: the web-server gate's `exec.full.run` went from 39 KB to
  7.8 KB, its frame from 1664 bytes to 192); or is **small**: its body has
  no loop (no edge to an earlier block) and costs at most
  `OPT_INLINE_SMALL` (5; with `[target] opt = "speed"`, after async
  lowering, `OPT_INLINE_SPEED`, 64, task 77) plus 2 per aggregate it
  takes by value (the copy
  each caller makes for it). The cost counts each instruction as 1,
  except `br`, `ret`, `copy`, `field`, `payload`, `addr` and `global` (0:
  they fold away or are part of a load), a shift by a register (4: a
  loop), and `mul`, `div`, `rem`, `memcpy`, `fill` (2: a helper call or a
  loop); or is **small at the call**: the call passes a constant for a
  parameter the body never writes, and what is left of the body from its
  entry when each branch on a comparison of such a parameter with a
  constant goes the one way it can (copies and casts of known values
  followed) has no loop and costs no more (with `opt = "speed"` an `elem`
  at a known index, an offset of its access as a field is, and a check of
  known values, which folds, cost nothing there). A match on a pin number
  (hal.gpio's `function` on the RP2040, docs/exec.md §13) is one store at
  a call with a constant pin.

After the clean-up (step 3), when a call now passes a constant that makes
its callee small at the call (a pin loaded from a manifest's constant
before the folding), or calls a callee whose own body the round made
small (`hal.engines.pio`'s `pin` in test/program/pio/ws2812_load.mt),
stage `inline` runs once more, at most twice more in all; `-v` prints a
line per round.

A call is not inlined when its operands do not have the callee's types (a
call of an instance that absorbed merged ones, §3; a mutable reference
where a shared one is taken is accepted), when the caller would pass
`IR_MAX_REGS` registers or `IR_MAX_BLOCKS` blocks, or when it would grow
by more than `OPT_INLINE_MAX_INSNS` (65 536) instructions; these limits
make it skip the call, not fail.

The copy: the callee's registers, slots and blocks are renumbered into
the caller (keeping their names and spans); the call's block is split, the
part after the call becoming a continuation block. A parameter the body
never writes, passed a register of exactly its type, is that register itself (the sret parameter is the
call's destination address, a `byval` parameter the address of the copy
the caller made); any other parameter gets a register set by `copy` from
the argument. `ret v` becomes `copy v` into the call's result register
and a `br` to the continuation; `ret` alone the `br`. Checks keep their
spans, so a trap still points at the callee's source. Then `ir_prune`
joins and renumbers the blocks.

**1b. A recursive function's own calls, once** (with `[target] opt =
"speed"` on a host, in the first round of stage `inline` only): a
function on a cycle of the call graph that calls itself directly at 1 to
`OPT_UNROLL_SITES` (8) places and whose body costs at most
`OPT_UNROLL_COST` (96), not an entry point, gets at each of those calls a
copy of its body as it was before the first (`unroll_self`, the copy as
above, from a snapshot of the body); the copies' own calls of it stay
calls. A tree walk then handles a node's children in the node's frame:
the leaves, half the calls of a binary tree's walk, are no calls any
more, as clang's inlining does to Goose's C, where the leaf case is a
function of its own (interp's eval, bintrees' make and check, tree's
build and sum_tree). The call graph keeps its cycle, so the recursion's
bound (docs/calls.md) and `mote stack`'s frames hold as before: the
frame grows and the depth the bound allows is reached by half as many
frames. `-v` adds `; N recursive calls got the body once` to the first
line when it copied any (`test/opt/speed/unroll.mt`).

**1c. A recursive function's base case at its own calls** (with
`[target] opt = "speed"` on a host, right after 1b, round 3 of task 87):
when f's entry block, as it was before 1b, only reads and checks (loads
and tags of RAM or flash, arithmetic, comparisons, casts, addresses,
lengths, checks: what may run twice, at the call and again in the callee,
to the same effect) and ends in a `cbr` one of whose successors B returns
and calls nothing (no slot's address, no intrinsic, nothing async) in at
most `OPT_BASE_COST` (24) instructions, each call of f in f (after 1b,
at most `OPT_BASE_SITES`, 16) gets a copy of a function of three blocks:
that entry, B, and a call of f with f's parameters whose result it
returns (`base_func`), the copy as in step 1. The call then runs only
where the callee would not return at once, and the copy's own call stays
a call. Goose's compiler does this to bintrees' make (the leaf pushed in
its parent's frame, Goose's C `if (depth - 1 == 0) … else make(…)`):
with step 1b, a call of Mote's make is never made for a leaf (with 1b
alone, a tree of even depth made a call for every leaf). Not f with an
aggregate result or a byval parameter. `-v` adds `; N recursive calls got
the base case` (`test/opt/speed/base.mt`).

A function that has no call left and is not an entry point or a poll or
cancel function is removed, and recorded in `ir_program.inlined` with
the kept functions its body went into (for `--why`, §7).

**2. Slots to registers.** A slot is replaced by one register per scalar
(a `var` named after the slot and the field path, `led.pin.bit`) when

- its type is a scalar (integer, `bool`, unit quantity, a reference —
  a slice's too —, or an enum without payloads, whose register holds its
  tag) or a struct or tuple of such, field by field, where a field of no
  bytes (`()`, a struct of them: a DMA channel's `z: ()`) has no scalar
  and nothing to move (not a state struct of docs/async.md; at most
  `OPT_SROA_MAX_LEAVES` (32) scalars), and
- every register that holds an address in it is written once, by `addr`
  or by `field` or `copy` of such an address, and is used only by `field`
  and `copy` (making another), `load.ram`/`store.ram` of a whole scalar
  (an enum's: `get_tag.ram`/`set_tag`; a reference loaded or stored as
  the same reference with `ram` named or not), and `memcpy` of a whole
  part of it (as destination, or as a ram source; a part with an enum
  between a replaced slot and memory keeps the slot, its register holding
  the tag and not the value).
  Passing it to a call, storing it, comparing it, indexing it: the slot
  stays.

Then a load (an enum's `get_tag`) is a `copy` from the scalar's
register, a store (a `set_tag`) a `copy` into it, and a `memcpy` part by part: register to register between two
replaced slots, `field` chains and `load.S` from any other source (a
flash constant among them, which the folding of step 4 then reads), and
`field` chains and `store.ram` into any other destination. A scalar that
some path may read before any write (a forward must-analysis over the
blocks, docs/ir.md §6 rule 2) gets `copy 0` at the entry.

**3. Local clean-up**, per function:

- *constant slices*: `len` of `%s = mkslice %p, lo, hi` with immediate
  bounds (s written once, p written once, p a fixed array; s reached
  through copies of registers written once, as a slice that step 2 took
  out of a struct is) is `hi − lo`;
  `elem %s, i` is `elem %p, lo + i` (with an immediate i, or lo = 0);
- *constants through a `var`*, within a block: a register written more
  than once (`var c = 1 | …; if f { c |= 16 }` once its branches fold) is
  no constant to the folding, but between two of its writes its value is
  known, so an `and`/`or`/`xor`/`add`/`sub`/`shl`/`shr` of an unsigned
  integer whose operands are then known becomes a `copy` of the result,
  and a `copy`'s or a `store`'s operand the known value (a DMA
  channel's control word folds to one immediate); after the folding of
  step 4;
- *addresses computed twice*: in one block, a later `global @s` or
  `addr $k` (written only there) is replaced by an earlier one's register
  of the same type;
- *stored tags*: in one block, `get_tag p` after `set_tag p, k` with
  nothing between that writes the same slot (a store, copy or fill into
  another slot of the frame does not) is `k`: a fieldless enum passed by
  value (`input(pullup)`, `Mode.Idle as u8`) folds; it runs again in step
  4, before the unread slots;
- *copies*, within a block: **forwarding** — `%d = copy %s` where d is
  written only there and read only later in the same block, with s not
  written before the last read: the reads read s and the copy goes;
  **folding** — `%t = OP …; …; %n = copy %t` where t is written and read
  only there and nothing between reads or writes n: OP writes n and the
  copy goes (this is how `x = x + 1` becomes one `add` in place).

**4. Folding again.** The constant folding of §4 runs over the whole
program once more (`opt_fold`), with the machines' poll and cancel
functions as entry points and without dropping functions: constants that
reached a callee through its parameters now sit in the caller, so a pin's
mask becomes an immediate, `PORTB & ~mask` a `field_rmw` (§4, register
writes) and the backend's `cbi`. The statics nobody references any more
are dropped. Then, per function, the copies of step 3 again, the deletion
of instructions nobody reads (§4), and:

- *casts of constants*: a `cast` whose operand is a constant is that
  constant, even when its result register is written elsewhere too (a
  count's start);
- *unread slots*: a slot whose every use (through addresses derived by
  `copy`, `field`, `elem`, `payload`) writes through it (`store`,
  `set_tag`, `memcpy` or `fill` into it, `set_len`), never reads, passes
  or stores it, loses those writes and goes (a `push`'s unused
  `Option<()>` result);
- *loop counters to bytes*: an unsigned register wider than a byte,
  written only by `copy K` (0 ≤ K ≤ 255) and by exactly one `add r, D`
  (1 ≤ D ≤ 255), read only by comparisons with immediates 0..255, by that
  add, as an `elem` index and by casts, where the block ending in
  `cbr (lt r, B)` (B immediate, the comparison read only there) is the
  only way to the add — the entry cannot reach the add without the
  guard's true successor T (whose only predecessor is the guard), the
  false successor cannot reach it without passing the guard, nor can the
  add reach itself — and max(B − 1, K) + D ≤ 255: its values never pass
  255, so it becomes a `u8`; each `elem` index gets a `cast` to `usize`
  (which the backend folds into the address, docs/avr.md §6.2). `for i in
  0..8` and `for x in DATA` over a short array count in a byte.

**5. The checks once more** (`opt = "speed"` only, task 77): after the
rounds of stage `inline`, `pass_checks` (§5) runs again over the whole
program: inlining has put the callers' constants and loop bounds before
the callees' checks (std.tls's `cc_put_le32` in its loop of sixteen keeps
none). `-v` prints its `checks:` line twice, and `mote size --checks` lists
what is left after it.

Then a function nothing calls any more goes (stage `inline` only), and
with it the callees only it called: the folding may have found the
branch that held its last call dead, on a constant only async lowering
knew (exec.full's `slots()`, docs/exec.md §14.4; `cpu.bound()`'s branch
in a callee), which step 1 could not see. Entry points, handlers, the
start, the trap handler, a Cortex-M manifest's `clock_init`, the
machines' poll and cancel functions and functions without a body stay;
the count joins `-v`'s "removed N functions" (the gate's rehearsal,
`test/rp2040/gate`, loses `hal.engines.pio.pin` and the multiply helpers
only it called: 120 bytes).

Registers nothing writes or reads any more lose their name, so the dump
does not list them. A constant the unread slots copied from flash is then
unused, and the statics are swept again.

With the micro executor, the machines' poll functions are no entry points
of this folding: `exec.micro.run` calls them, and their calls say what
their parameters are (docs/exec.md §1).

`-v` reports two lines (doc.pdf's blink, `test/opt/inline_blink.mt`):

```
inline: inlined 5 calls of 5 functions: hal.gpio.pin, hal.gpio.output, hal.gpio.toggle, hal.timer.delay, hal.gpio.mask_of; removed 5 functions
inline: 5 slots became 11 registers, 0 unread slots went; 11 copies went; folded 2 loads of constants and 3 operations; 2 register writes became field_rmw; dropped 1 static
```

## 10. Limits

| limit | value | where |
|---|---|---|
| `OPT_MONO_BUDGET` | 256 | default of `[build] mono_budget` (a warning, not a limit) |
| `OPT_RANGE_MAX_CELLS` | 4 194 304 | register states of one function in §5 |
| `OPT_INLINE_SMALL` | 5 | the cost of a function inlined at every call (§9) |
| `OPT_INLINE_FLAT` | 24 | the same, in stage flatten (§9.1) |
| `OPT_INLINE_SPEED` | 64 | the same with `opt = "speed"`, in stage inline (§9) |
| `OPT_INLINE_ONCE_BIG` | 300 | the cost above which a callee called once from a caller as large stays a call (§9) |
| `OPT_FLAT_FRAME` | 64 | slot bytes above which a callee stays a call from an async function in stage flatten (§9.1) |
| `OPT_BASE_SITES` | 16 | a recursive fn's own calls that get its base case (§9, 1c) |
| `OPT_BASE_COST` | 24 | instructions of a base case copied so (§9, 1c) |
| `OPT_INLINE_MAX_INSNS` | 65 536 | instructions a function may grow by through inlining (§9; a call past it stays) |
| `OPT_SROA_MAX_LEAVES` | 32 | scalars of one slot replaced by registers (§9; a larger slot stays) |

The program's own limits (`IR_MAX_FUNCS` and the others in docs/ir.md §10)
apply to what the passes lower.

## Programs (task 36)

Every stage runs once per program (docs/cores.md §2): `pass_reach` roots
core N's program at its block (`IRF_CORE`; the item form's block is its
async fn main, `IRF_MAIN`, and the executor's run `IRF_START | IRF_CORE`)
and its `#[isr]` fns, and core 0's at fn main as before, with the
manifest's `core_launch` (`IRF_LAUNCH`, docs/cores.md §6) when there are
core blocks; in library mode a core block is no entry point. A block of
statements binds no library handler (an error at the block); an executor
core binds its own, at its own line of `CORE_VECTORS`, and
`hal.cpu.bound(V)` asks for that line (`vector_bound`). While core N's
stages run, the program's executor facts are its own (`cores_exec`:
`exec_full`, `exec_levels`, `has_exec`), so its constant folding and async
lowering see its executor or none; `-v` reports each program's passes in turn (`the program of
core N:`). The programs are linked after the last stage (docs/ir.md §11),
and then the identical copies merged (`ir_merge_copies`, docs/cores.md §2).
