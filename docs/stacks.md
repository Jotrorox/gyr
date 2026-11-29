# Data stacks — the specification of `src/stacks.c`

This file is the spec of static-backed data stacks (Phase 2, task 30):
where a growing array (`[T; >..]`, `[T; >..<]`) may live, the one-on-top
rule and the liveness behind it, the stack assignment, the bounds, the
region and its split, `gyr size --stacks`, and the shape the IR gives
them (docs/ir.md §4 points here). The code follows this file; when they
disagree, the code is wrong or this file is changed first, in the same
commit.

doc.pdf, "Memory model": "There is no heap allocator in Gyr on any tier.
A program has the native call stack, static data, and N data stacks,
where the compiler works out N … At most one resizable value is live per
stack and it is always on top, so growth advances a pointer, never moves
anything and never invalidates a reference into the value. Freeing a
value, however deeply nested, is one store to the stack top at scope
exit."

## 1. The pass

`stacks_check(p)` is the second half of root inference: roots.c checks
references, this pass checks data stacks. It runs at the end of the
front end, after `calls_check` (docs/calls.md), because its bounds need
the constants comptime computed, its region needs gyr.toml's `[memory]`
and the manifest's RAM, and its capability check the manifest's `CAPS`.
`gyr check` and every command that builds run it, so they refuse the
same programs. It reports errors and leaves its result on `p->stacks`
(`struct ds_info`, `src/stacks.h`) for the IR's lowering (§7) and for
`gyr size --stacks` (§6).

It looks at the functions a **runtime entry point** reaches, as
docs/calls.md §3 defines them (`main` of the root module, every
`#[isr]`, `#[trap]` and `#[thread]` function), through calls, spawns,
functions named as values and the functions a trailing block is given to.
A growing array in a function nothing reaches is not placed (the IR's
eager lowering, `gyr ir --after lower`, refuses it: "a growing array in
a function no entry point reaches"). A function only comptime runs is not
reached: comptime keeps growing arrays as values of its own
(`test/stacks/comptime.gyr`).

One walk over each body (bounded by the AST like every walk of the front
end) collects the function's growing arrays, the local references
through which it pushes, its pushes and its calls — each with the set of
its growing arrays in scope at that point — its awaits, and the shapes §2
refuses (reported only when the function is reached).

## 2. What a growing array may be

A growing array is a **local** binding (`let` or `var`) of type `[T; >..]`
or `[T; >..<]`. Its value lives on a data stack: the binding holds the
address of its length and elements there ("every member is laid out
[length][elements…] inline").

| shape | |
|---|---|
| `var xs: [T; >..] = []` | empty |
| `= [a, b, c]` | a literal: three pushes |
| `= "text"`, `= b"…"` (`[u8; …]`) | the bytes, copied from flash in one go |
| `= [v; N]` | N pushes of a scalar `v` (an aggregate `v` is refused by the IR) |
| `= f(…)` where `f` returns a growing array | built in place (below) |
| `… max = N` after the initial value | the array's bound (§4.2) |

`max = N` is a clause of the declaration, written after the initial value
(`var line: [u8; >..] = [] max = 80`), N a literal, a `const` or
`comptime`, above 0; the type checker refuses it on anything but a
growing array and on a value that is not a constant (`test/types/
ok_max_bound.gyr`, `ok_max_shrink.gyr`, `err_max_not_growing.gyr`,
`err_max_not_const.gyr`). The parser keeps it as the binding's one list
element; the formatter prints it back.

Built-in methods: `push(v)` and `extend(s)` (§8.1) on both, `pop()` (an
`Option<T>`) and `clear()` on `[T; >..<]`, `len()`, `is_empty()`, indexing
(checked against the length), slicing (`&xs[a..b]`, a `&[T]`), `for x in
xs`, `as_str()` on bytes; `&xs` is a reference to the growing array and
coerces to `&[T]`.

- **Growth never moves memory.** A reference into a growing array stays
  valid while it grows (`test/stacks/ref_1000.gyr`: a reference held
  across a thousand pushes, written through and read back). A `for` loop
  takes the length once, so pushing onto the array it walks is allowed
  and the loop sees the elements it started with (`iterate.gyr`).
- **pop and clear** change the length only; the top comes back at the
  next push or at the end of the scope. They stay truncation points for
  references (docs/roots.md §5): no reference into the array lives across
  one.
- **Parameters** take a growing array by reference: `xs: &mut [T; >..]`
  (pushed through) or `&[T; >..]`. By value is refused: "a growing array
  is passed by reference".
- **Results.** A function returning a growing array (`fn f() -> [T; >..]`)
  builds it in place in its caller's variable (doc.pdf: "a function
  returning a grow-only array by value writes its elements into the
  caller's variable"): it returns one local, declared in its outer block
  with `[]` or a literal, on every path (`return out`, or `out` as the
  body's value); that local is the caller's array, so pushing onto it is
  pushing onto the caller's. A call of such a function initialises a
  local (`var xs = f(…)`); `test/stacks/returned.gyr`.
- **Refused**, with an error naming the array: a growing `static` (it
  would hold its stack for the whole program); a copy of another array
  (`var ys = xs`); an assignment to a growing local (`xs = …`); a function
  returning a growing array any other way; a call of one whose result
  does not initialise a local (`f().len()`); an async fn returning one
  (its result would live in its task's state). `test/stacks/err_shapes.gyr`.
  An array of affine values is affine itself, so the type checker
  already holds it to being consumed (`.leak()` drops it on purpose): the
  one-store free never closes anything silently. A growing array inside a
  struct, a tuple, an enum, an `Option` or another array, and a reference
  to a growing array inside one of them, type-check (roots tests use
  them) but are refused by the IR ("a growable array (a data stack) …
  is not supported").
- **Element types** are any sized type (an unsized one, `[[u8]; >..]`, is
  an error naming the array, `err_unsized.gyr`; it once built and read
  garbage): records are built in place in
  the slot a push reserves (`records.gyr`). An element of a generic type
  is sized per instance, which the front end does not know (§4.3).

## 3. The one-on-top rule

A push writes the element after the array's last one and moves its
stack's top past it, so it is correct only when no other array is above
it on that stack. **A push onto an array that is not the topmost live
growing array of its stack is an error naming the array on top.** The
pass places arrays on stacks so that this never happens, and reports it
where two arrays must share a stack and the rule fails.

### 3.1 What a push pushes onto

The receiver of a push, and each argument a callee pushes through, is
resolved to one of the function's own growing arrays, one of its
parameters, or the array it returns:

- a growing local, a parameter of type `&mut [T; >..]`, the returned
  local;
- `&x`, `&mut x`, `(x)` as `x`;
- a local reference (`let r = &mut xs`, `var r = …`): the union of
  everything it is initialised and assigned with, flow-insensitively, up
  to 8 values and 16 references deep;
- `if c { … } else { … }`, `match`, a block: the union of their values.

A push through a struct field holding a reference, or onto an array
inside a value, is left to the IR, which refuses it (§2). Anything else —
a call's result, a reference read out of memory — is an error: "cannot
tell which growing array this push grows". A call through a function
value or a trait bound that passes `&mut` to a growing array is an error:
the pass cannot see whether it grows it.

A reference that may name two of the function's arrays **merges** them:
they go on one stack (the IR needs one stack per push), and the
one-on-top rule then decides whether that is allowed (`test/stacks/
err_on_top.gyr`, `err_on_top_var.gyr`, `test/roots/err_on_top_match.gyr`).
A reference that may name a parameter's array and another one is an
error.

### 3.2 Liveness: what is above a push

Scopes are lexical: a growing array is live from its declaration to the
end of its block, where its stack's top goes back to the mark it took.
At a push onto array A, the arrays above A are

- the function's growing arrays in scope there that were declared after
  A (in scope means its declaration dominates the push, so "declared
  after" is "above");
- when A is reached through a parameter or is the returned local: every
  growing array of the function in scope there (all of them came after
  the caller's array), and, through the caller's summary, the caller's
  arrays declared after the one it passed and in scope at the call;
- the arrays a callee keeps while it pushes onto a parameter (its
  summary, below);
- inside a trailing block: every array of the function the block is
  given to and of its callees, which may run the block at any point of
  their own.

A function's **summary** is, per parameter and for its result, whether
it pushes onto it (bits of `ds_pushed`) and the set of arrays that are
above it at some such push (its own in scope, and its callees'
summaries'), computed callee first over the components of the call graph
and iterated to a fixpoint inside a recursive one.

What this accepts, in the plan's words the programs that are "obviously
fine" (`test/stacks/siblings.gyr`, `below.gyr`, `callee.gyr`,
`test/roots/ok_on_top_shapes.gyr`):

- arrays in sibling scopes (never live at once) share a stack, and the
  stack holds the larger, not the sum;
- an array that is no longer pushed sits under another one on the same
  stack: only a push while another array is above matters, not being
  live (`below.gyr`);
- a callee's array goes above its caller's when the caller's is not
  pushed while the callee's exists;
- a push's argument is built after the push reserved its slot (docs/ir.md
  §4), so arrays the argument makes live above the slot: the push's
  scope is that of the push, not of its argument.

### 3.3 Contexts

The contexts are main (and everything main reaches, tests included),
each `#[trap]` hook and each `#[isr]`. On a host a `#[thread]` fn is the
root of a thread program (docs/threads.md §2) and of main's context:
nothing preempts a thread within its program, and each thread maps a
region of its own in the image's layout, with its own tops
(docs/threads.md §7), so a function's arrays may be on one stack in
main's program and in a thread's without meeting. In a host library
(`gyr build --lib` for a host) each `pub extern "C"` fn is a root of
main's context: a C program calls one export at a time, and the first
call reserves the region (docs/export.md §11.3). An interrupt may land between a
push's store of the top and its element, so **arrays of two contexts
never share a stack**: every pair of arrays of different contexts
interferes. A function that declares a growing array and is reached from
two contexts is an error ("runs both in main and in ISR 'tick'",
`test/stacks/err_contexts.gyr`); `isr.gyr` shows an ISR's array on its own
stack. Each priority executor (docs/exec.md §15.5) is a context too, one
for all of its level's tasks (they do not preempt each other): main's
context follows a `spawn` only into a task of thread mode, and each
level's context starts at the async fns that name it; the error then
names "the high executor's tasks" (test/exec/prio/err_stacks.gyr). The
bounds (§4) add one task poll per executor above main's.

### 3.4 Tasks and awaits

An array in scope at an `await` (or a `select`) is **held**: its stack
stays occupied while other tasks run. A held array interferes with every
array of every other function, so its stack holds that function's arrays
alone (`async_held.gyr`). The function must have one live instance:

- reached through awaits from one task root only (async `main`, or an
  async fn a `spawn` runs);
- not run by a task root with `#[pool(N)]`, N > 1 (`err_pool.gyr`);
- not reached from two arms of one `select`.

An array of an async fn that is not held lives within one poll and
shares stacks like any other. A call of an async fn that pushes through
a parameter is treated as pushing while every array of the caller is
above (its future may run later); a `spawn` that pushes through an
argument, as pushing while every array of the program is above.

### 3.5 Recursion

doc.pdf: "a recursive function cannot hold a growable value across the
recursive call, so worst-case depth stays exact." A call to a function
of the caller's own component of the call graph while one of the caller's
growing arrays is in scope is an error ("a recursive function cannot
hold a growing array across its recursive call: 'path' is in scope at
this call of 'walk'", `err_recursive.gyr`). Pushing through a parameter in
a recursive function is allowed; its count is unbounded (§4).

### 3.6 Interference, colouring, the error

Two arrays **interfere** when one is pushed while the other is above it
(§3.2), when they belong to two contexts (§3.3), or when one is held
(§3.4); merged arrays (§3.1) are one class. A push whose array is in the
same class as an array above it is the one-on-top error, reported once
per pair at the push or the call that pushes:

    error: push onto 'a' while 'b' is on top of its data stack
    note: 'b' is declared after 'a' and is still in scope; the two share a stack because one reference may point to either (docs/stacks.md §3.1)

    error: this call of 'grow' pushes onto 'old' while 'new' is on top of its data stack

The classes are coloured greedily in declaration order (functions in
module and declaration order): a class takes the lowest stack no
interfering class has, and a bounded class (§4) does not join an
unbounded one's stack or the other way round, so that the bounded stay
proven. The number of colours is the number of stacks, at most
`DS_MAX_STACKS` (16). Two arrays live and growing at once land on two
stacks (`two_live.gyr`).

## 4. Bounds

### 4.1 Counts

Each array's **count** is the most elements it can hold, or unbounded. A
second walk over each body, callee first, adds up the pushes running a
statement once makes, per array and per pushed parameter:

- a sequence adds, a branch (`if`, `match`, `select`) takes the larger;
- a `for` loop multiplies its body by its trips: a range of constants, a
  fixed or capped array (`[T; N]`, `[T; ..N]`), or a growing array of the
  function, by that array's count (the walk runs in rounds, up to 4, a
  loop over an array taking the count of the round before, unbounded in
  the first); a `while` or `loop` whose body pushes makes those counts
  unbounded;
- an array declared in a loop body is counted per iteration: its count is
  taken at the end of its block, and the loop does not multiply it (the
  scratch loop: `scratch_loop.gyr`);
- a literal initial value counts its elements, a string its bytes,
  `[v; N]` N;
- a call adds the callee's count for each parameter it pushes onto (and
  for its result, to the array it initialises); a trailing block's
  pushes are unbounded (its callee runs it as often as it likes); a
  function in a recursive component pushes onto its parameters an
  unbounded number of times;
- `pop` and `clear` do not lower a count.

Counts saturate at 2³² − 1 = unbounded.

### 4.2 `max =`

`max = N` bounds the array at N elements. When its count is at most N,
nothing more is done; otherwise each push onto it (through any
reference) compares its length with N and traps (`stack`) when it is
reached, and the array's bound is N. A function that pushes through a
parameter has one instance per stack and max it is given (§7).

### 4.3 Bytes and high-water marks

An array's part of its stack is its padding (`align − 1`: 0 on AVR, 3 on
Cortex-M, §7), its 2-byte length (4 bytes on a host, docs/host.md §13.1;
rounded up to the element's alignment)
and its bound times the element's stride; unbounded when its bound is,
or when its element type is generic (the front end does not size it).

A function's **high-water mark** on each stack is the most its growing
arrays in scope at any point plus, at a call, the callee's mark (a spawn
runs nothing in place; a trailing block runs above its callee's mark),
callee first, iterated over recursive components (32 rounds, then
unbounded). A stack's need is main's mark, plus the largest mark of a
task root other than main (one poll at a time runs above main), plus each
other context's entry's.

A stack is **proven** when every array on it has a bounded part and its
need is known: no push onto it compares with the stack's limit. It is
**checked** otherwise: each push, and each declaration (whose length
must fit too), compares the new top with the limit and traps (`stack`)
past it. On an AArch64 host a checked stack is a reservation of address
space with a guard above it, and nothing compares: the guard is the bound
(§5, docs/host.md §13.1).

## 5. The region

`[memory] data = "N B"`, `"N KB"` or `"N MB"` (KB is 1024, MB 1024 KB, GB
1024 MB; at most 65535 bytes on a part, the tops being u16 offsets, an
error at the value otherwise; on a host each checked stack's reservation,
at most 1024 GB, below) in gyr.toml declares the region
(docs/manifest.md §13). Without it, a program that has growing arrays on
a part with `CAPS.datastacks` gets a quarter of the part's RAM (512 B on
the ATmega328P; the RP2040's quarter, cut to 65535), rounded down to the
alignment. `stacks = { name = "N KB", … }` pins named stacks in the
region (§11.1); `net = { connections = N, … }` sizes std.net's statics,
which are not in the region (docs/net.md §3); other keys of `[memory]`
are errors.

A growing array on a part whose `CAPS.datastacks` is false is an error
naming the part: "'xs' needs a data stack, and the attiny85 has none
(CAPS.datastacks is false): use [T; ..N]" (`err_attiny85.gyr`). Without a
part (plain `gyr check`), the assignment and the rule run and no region
exists.

**The split.** Every proven stack gets exactly its need (rounded up to
the alignment); the checked stacks share the rest equally, in units of
the alignment, the first ones taking what does not divide. When every
stack is proven, the region is the sum of the needs, not the declared
size. Stacks are laid out in their order. Errors, at `[memory] data` (or
at the first array when the region is the default):

    error: the proven data stacks need 84 bytes and the region has 64 (stack 0 42, stack 1 42)
    error: no room for data stack 2: the proven stacks take … of the region's … bytes and 1 checked stack share the rest

A checked stack's share must hold one element of its largest array.

**On an AArch64 host** (docs/host.md §13.1, task 73) there is no split:
every checked stack **reserves** the whole of `[memory] data`, else the
manifest's `data_stack` (256 MiB), rounded up to the page, at most
`DS_HOST_RESERVE_MAX` (1024 GB); a proven stack its need and a pinned one
its size, as above. Every stack has the guards below, G the host's page
size or more (the largest element or header of the program's arrays,
rounded up to the page), and the stacks with their guards are one mapping
of address space, `MAP_NORESERVE`, committed as it is touched. Nothing
compares a top with a limit: the guard is the bound, and a store into it
is the trap `stack` naming the stack. The sum must fit in half the host's
address space, 2^(HOST.va_bits − 1) bytes, else an error at `[memory]
data` (or the first array): "the data stacks reserve N bytes of address
space with their guards, more than half of linux-aarch64's (2^39 bytes,
HOST.va_bits 39): lower [memory] data". Both host backends reserve the
stacks this way (the x86-64 one since task 69, docs/x64.md §6.2). `gyr
size --stacks` says "the host's data_stack"
for the default and names the host's pages on its guards' line.

**Guards** (`[security] mpu = "guard"`, docs/security.md §3): the region
starts on the protection unit's granule, each stack's end is rounded up to
it, the stack sits against that end, and a guard of one granule follows,
so the region holds the shares, the rounding and the guards. `gyr size
--stacks` counts only the shares on its `data` line and adds a line:
`guards   N bytes: a guard of G bytes above each stack, the stack's end on
a G-byte boundary ([security] mpu = "guard")`.

## 6. `gyr size --stacks`

The front end's result, without building (it needs no part; without one
it prints the stacks with no region). Proven stacks first, then checked
ones, each with its arrays:

```
data     28 of 1024 bytes ([memory] data), 1 stack: 1 proven (28 bytes), 0 checked (0 bytes)
proven   stack 0  at +0     28 bytes, the high-water mark
  line         main           [u8; >..]      elem 1   max 16 (checked)      max.gyr:17:9
  nums         main           [u16; >..]     elem 2   4 (max, counted)      max.gyr:20:9
```

Per array: its name, its function, its type, its element size (`?` for a
generic one), its bound — `N (counted)`, `N (max, counted)` when it also
declares a larger max, `max N (checked)` when the length is compared,
`unbounded` — `held` when it is held across an await, and where it is
declared. "a quarter of the RAM" replaces "[memory] data" for the
default region. `test/stacks/*.gyr` lock the output.

On an AArch64 host (docs/host.md §13.1) the `data` line gives the
reservation of each checked stack and the address space all of them take
with their guards against half the host's, a checked stack's line says
`N bytes reserved, its guard the bound (no compare)`, and `measured`
lines follow the guards': the high-water mark of each stack in the last
`gyr test --host` run of the same root, the resident bytes of its pages,
from `.gyr/stacks/last.txt` (or that there is no such record):

```
data     1048576 bytes reserved for each checked stack ([memory] data), 1 stack: 0 proven (0 bytes), 1 checked (1048576 bytes); 1064960 bytes of address space with the guards, at most 2^46 (half of macos-aarch64's)
checked  stack 0  at +0     1048576 bytes reserved, its guard the bound (no compare)
  bytes        fill           [u8; >..]      elem 1   unbounded             hwm.gyr:10:9
guards   16384 bytes: a guard of 16384 bytes above each stack, the stack's end on a 16384-byte boundary (the host's pages, mapped PROT_NONE)
measured stack 0  212992 of its 1048576 bytes resident at most, the last gyr test --host macos-aarch64 of hwm.gyr (.gyr/stacks/last.txt)
```

`gyr size --checks` lists the remaining data-stack checks ("data-stack
check in fn main: the top after 'xs.push(…)' is not proven within its
data stack (top …, limit 1010)", "the length at 'ys.push(x)' is not
proven below its max = 12"), and `--traps` their trap sites (`stack`).

## 7. The lowering

The front end decides; the IR only follows (docs/ir.md §4). Nothing new
reaches the backends but one trap reason.

- **The view.** In the IR a growing array is the `[T; ..65535]` it is
  laid out as — a 2-byte length, the elements after it at the element's
  alignment — so `len`, `set_len`, `elem`, `mkslice`, `for` and indexing
  are the `[T; ..N]` code the backends have. A reference to a growing
  array is a reference to that view (one register); the type mapping is
  `gview` in `src/ir_lower.c`.
- **The region** is one static `@ds.region: [u8; region]` in `.bss` (the
  startup clears it with the rest of `.bss`: one region in the RAM
  layout, so the write hook's below-the-stack region and gyr stack's
  statics count need nothing new); **stack k's top** is `@ds.top<k>:
  u16`, the offset of the stack's first free byte from the region's
  start, initialised to the stack's base (in `.data` when not 0).
  `ir->ds_region`, `ds_top[]`, `ds_base[]`, `ds_share[]` tell the
  backends. On a host the tops are `usize` offsets, the region is mapped
  by the startup rather than placed in `.bss` (on an AArch64 host a
  mapping of every stack's reservation with its guard, docs/host.md
  §13.1, and no push or declaration compares with a limit), and the view is `[T; ..N]`
  with N the most elements of T the region holds (at least 65 536), so its
  length is four bytes (docs/host.md §13.1). A capped array's length is
  one byte up to N = 255, two up to 65 535, else four (`cap_len_size`,
  src/types.c), in every backend.
- **A declaration** on stack k: the mark (`load` of the top), the
  header's offset (the mark, aligned up to 4 on Cortex-M), the top past
  the length, compared with the stack's limit on a checked stack, stored
  — before the length is written, so the write hook sees it below the
  top — then the header's address (`elem` of the region `cast` to the
  view) and `set_len 0`.
- **push(v)**: a scalar `v` is evaluated first; then the length, the max
  compare (`check_lt len, N` with reason `stack`), the element's address
  (`elem`), the new top as an offset (the address and the region's as
  `usize`, `sub`, `add` the stride), the limit compare on a checked stack
  (`check_le top, base + share`, reason `stack`), the top stored, the
  element built in place (an aggregate argument that mentions the array
  goes through a temporary), the length plus one stored. The slot is the
  array's before anything is built in it.
- **extend(s)** is §8.1's: on an AArch64 or x86-64 host one copy, else a
  loop of pushes.
- **pop, clear** are the `[T; ..N]` code: the length only.
- **Scope exits** reset: the end of a block, `break` and `continue` (the
  loops' marks), every return of the function and of an inline expansion
  (`leave`, a returned scalar, a `return … from` member's return, `?`'s
  Err), each a `store` of the outermost mark per stack. `return e from f`
  unwinds by each frame's own return, so every frame resets on the way
  (`return_from.gyr`). A trap needs nothing: the part resets.
- **Instances.** A function that pushes through a parameter (or onto the
  array it returns) is instantiated per data stack and max of each
  (`ir_func.dskey`: stack | max << 8, in parameter order, the result
  last), named `append{ds0}`, `append{ds1 max 4}`; the instance's pushes
  name that stack. A call computes the keys from its arguments' bindings;
  a local reference's binding carries the stack of what it names.
- **A growing result** is the function's `sret`: the caller allocates its
  array and passes its header; the callee's returned local is bound to
  it, and returning it copies nothing (a value delivered onto its own
  address is no copy).
- **Trap reason** `stack` (`IRT_STACK`): it shares bounds' code in the
  reserved word on both backends (docs/avr.md §7); the image's trap sites
  tell them apart.

**The write hook** (docs/sim.md §9.3, docs/avr.md §9, docs/thumb.md §9):
each build's side table has, per stack, a `tail` line over all the code
after the startup: the bytes from the stack's top (the u16 at the top's
address, from the region's start, element size 1) to the end of its
share. A store above a stack's top — into a freed array, or past the top
before it moved — is a hit. The suite runs every program of
`test/stacks` with it on, on both simulators, silently
(`test/stacks/run.sh`); `hook.run.sim` and `hook_cm.run.sim` run a build
with a deliberately misplaced tail and show it firing.

## 8. std.str

doc.pdf's "Strings": no String type; `[u8; >..]` builds, `[u8]` stores,
`[u8; ..N]` sits in a struct, views look; std.str is UTF-8 functions over
them. Phase 2 gave it its builders; Phase 4 task 78 its views and UTF-8.

### 8.1 Builders (`std/str/str.gyr`, `text.gyr`)

The builders push onto their caller's growing array, on its stack, and
declare no growing array of their own: `push_bytes`, `push_u32`,
`push_i32`, `push_u64`, `push_i64`, `push_hex`, `push_repeat`,
`push_lower`, `push_upper`, `push_replace(buf, s, old, new)`, and
`utf8.push(buf, cp)`. `push_bytes` is `buf.extend(s)`; `push_u32` and
`push_u64` write their digits from the end of a buffer and extend with
the digits written.

**`xs.extend(s)`** (Phase 4 task 87) appends the elements of the slice
`s` (a `&[T]`: a literal, `&array`, `&xs[a..b]`, another growing array)
to the growing array `xs`, in order, as `for x in s { xs.push(x) }`
would. Its elements are a scalar type (an integer, a float, `bool`, a
unit quantity): they are copied as bytes, so nothing affine is duplicated
and no reference is stored (a push records the roots of what it stores,
docs/roots.md; an extend of a reference type is refused, "extend copies
elements of a scalar type, not &u8; push each element",
`test/types/err_extend_refs.gyr`); an array of fixed length is refused
("cannot extend [u8; 4]: the length of [u8; 4] is fixed",
`err_extend_fixed.gyr`). On a **capped array** `[T; ..N]` it appends all
of `s` or nothing and gives an `Option<()>`, as its push does: Some(())
when `n ≤ N − len` (one compare), else None with the array unchanged;
the copy is the host's below, else a loop of element stores with no
further check (bench/goose/sexp.gyr copies a symbol into a node's `[u8;
..14]` so). For a growing array's stack assignment and the one-on-top rule it is a push (§3); the
count walk (§4.2) counts the length of a fixed array it is given (`&buf`,
a literal) and an unknown slice as unbounded. Roots record no store.

How it is lowered:

- **On an AArch64 or x86-64 host** (stacks are reservations, §7, docs/
  host.md §13.1), outside a `--check-roots` build: the length is loaded
  once; the max, or the view's N where the reservation holds more
  elements than it, is one compare for all of them, `check_le n, max −
  len` (reason `stack`, as a push past the max); the top past the last
  element is stored first, as a push stores it before its element; then
  the `n × size(T)` bytes are copied **upward** from the old top: 8 at a
  time (a `u64` load and store through addresses `cast` from `usize`, at
  any alignment) while more than 8 are left, then the last 8, which
  overlap what is copied; from 8 to 16 the first and the last 8, with no
  loop (round 4 of task 87: a word of a text); under 8, the first and the
  last 4, 2 or 1 the same way; then the length. Nothing compares the top with the
  reservation: every store starts at or below the end of the one before,
  so a copy that runs past the reservation stores into its guard before
  it stores a byte beyond it, and faults there, the trap naming the
  stack (`test/host/reserve/over/extend.gyr`: 4 MB onto a stack reserving
  1 MB). When the count is known at the lowering (a fixed array made a
  slice: a literal, `&buf`), the words are unrolled (up to 64 bytes) and
  no branch is left (`test/ir/extend_host.gyr`). A `--check-roots` build
  checks every store against its roots, so it takes the loop below.
- **On a part** (and under `--check-roots`): a loop over the slice, each
  element pushed with every check a push makes (the max, the stack's
  limit on a checked stack), the code `for x in s { xs.push(x) }` has
  (`test/ir/extend_part.gyr`), so a part's bytes and checks do not change.

`test/stacks/extend.gyr` appends every length from 0 to 20, literals,
through a parameter, from the array's own front, and `u16`s, on the
ATmega328P, the RP2040 and the RP2350 with the write hook, and on each
host (`test/stacks/host.sh`); `test/host/reserve/over/max.gyr` is an
extend past its max on each host.

### 8.2 Views (`std/str/str.gyr`, `text.gyr`, `eq.gyr`, `find.gyr`)

A view is a slice of the bytes it looks at, in RAM or flash: nothing
copies, and what a function returns is part of what it was given (its
root, docs/roots.md). The built-in `Str` stays opaque (a `Str` does not
say which memory its bytes are in, docs/fmt.md §9.2): std.str's views are
`&[u8]`.

| group | functions |
|---|---|
| comparison | `eq`, `cmp` (`enum Ordering { Less, Equal, Greater }`: bytes unsigned, then length), `less`, `eq_ignore_case` (ASCII letters) |
| hashing | `hash(s) -> u64`, for a table keyed by byte strings: Goose's std `hash(u8[:])` (commit 1838de45), so that a table ported from Goose probes as Goose's does (8 bytes a round of a multiply and a rotate, the last 8 overlapping, under 8 the bytes gathered into one word, the length the seed, two multiply-xorshift rounds at the end; past 24 bytes two lanes of rounds) |
| search | `starts_with`, `ends_with`, `find`, `find_from(s, b, start)` (the first b at or after start), `rfind` (a byte), `find_str`, `rfind_str` (an empty needle at 0, at the end), `contains`, `count` (a byte), `count_str` (not overlapping) |
| split | `split(s, b)`, `split_str(s, sep)`, `lines(s)`, `fields(s)`, each a `Split` whose `next()` gives the pieces one at a time (`while let Some(p) = it.next()`); `each_split(s, b) { p => … }`, split's pieces to a trailing block, the loop it looks like (a `fn` parameter is expanded at the call, docs/ir.md §4; Goose's std `each_split`); `split_once`, `rsplit_once` |
| trim | `trim`, `trim_start`, `trim_end` (space, tab, CR, LF), `trim_byte`, `strip_prefix`, `strip_suffix` |
| ASCII | `is_digit`, `is_alpha`, `is_alnum`, `is_hex`, `is_blank`, `is_ascii`, `lower`, `upper` |
| numbers | `parse_u32`, `parse_i32` (a sign in front), `parse_u64`, `parse_hex` (at most eight digits); None for anything else, and for a value that does not fit |

`split` and `split_str` give every piece between separators, empty ones
too (`"a,,b"` is `a`, ``, `b`; `""` is one empty piece); `lines` gives
each line without its `\n` or `\r\n`, and nothing after a last newline;
`fields` gives the runs between ASCII blanks, never an empty one. A
`Split` keeps the separator by value (`split_str`'s at most `SEP_MAX` =
16 bytes, packed into two `u64`s, byte k of the first at bits 8k, so
that a `Split` is a struct of scalars: once `next` is inlined its
caller's registers hold it and its mode folds, docs/passes.md §9) and
the view itself, so — like any value that holds a reference, and like a
function's result inside an `Option` — on a part whose flash is a space
of its own the view is in RAM: a string literal goes into an array first
(`let s: [u8; 7] = "a,bc,,d"`). `next` of a byte's split and of `lines`,
and `each_split`, find the end of a piece with `find_from`'s search (its
index, without the `Option`).

`eq`, `find`/`find_from` and `hash` are files of their own: on a host
(docs/manifest.md §19, a host's `NAME.host.gyr`) `eq.host.gyr`,
`find.host.gyr` and `hash.host.gyr` read words, `hal.host`'s `mem_word` (and `mem_u32`,
`mem_u8`) at `addr(s)` plus an offset (a host's loads take any
alignment; no address passes the end of a slice, so the offsets wrap,
`+%`, unchecked); a part keeps `eq.gyr`'s and `find.gyr`'s byte loops and
`hash.gyr`'s words gathered from bytes of the slice.

- `eq.host.gyr` reads no byte loop, as Goose's slice `==` (`gs_memeq`):
  from 8 to 16 bytes the first and the last word of each side, from 4 to
  7 the first and last 32 bits, under 4 the first, middle and last byte,
  their XORs ORed and compared with 0 once; past 16, two words at a time,
  the last two overlapping the ones before them, as an extend's copy does
  (§8.1) (Phase 4 task 87: bench/goose/words.gyr's probe compares a key in
  its table with each word so).
- `find.host.gyr` reads 8 bytes at a time (SWAR): of x = word ^ (b ×
  0x0101…01), `(x − 0x0101…01) & ~x & 0x8080…80` sets bit 7 of each byte
  of x that is zero, and spuriously only above one that is (the
  borrow), so its lowest set bit is the first match; `t & −t` isolates it
  (bit 8k + 7) and `(t & −t) >> 7` times `0x0001020304050607` has k in its
  top byte, with no carry (a host is little-endian: byte k is s[i + k]).
  The last word is the slice's last 8 bytes, overlapping the word before
  it, which held no b; fewer than 8 bytes from `start` are searched a
  byte at a time, since a word reaching back before `start` could hold a
  b there and a spurious bit above it (bench/goose/words.gyr and
  strlist.gyr split their text with std.str's `each_split`, where Goose
  calls its std's).
- `hash.host.gyr` is `hash.gyr`'s function with each word one `mem_word`
  (bench/goose/words.gyr hashes its keys with it, where Goose calls its
  std's `hash`).

### 8.3 UTF-8 (`std/str/utf8/utf8.gyr`, `use str.utf8`)

RFC 3629: a valid sequence is the shortest encoding of a scalar value,
not an overlong form, not a surrogate (U+D800..U+DFFF), not above
U+10FFFF.

| function | what |
|---|---|
| `len_of(lead)` | the length a lead byte starts (1 to 4), 0 for none |
| `decode(s) -> Option<(u32, usize)>` | the scalar value at the start of s and its length |
| `valid(s)`, `valid_up_to(s)` | all of s valid; the length of its valid prefix |
| `count(s) -> Option<usize>` | the scalar values of a valid s |
| `index(s, k) -> Option<usize>` | the byte index of the k-th value |
| `width(cp)`, `encode(cp, out) -> Option<usize>`, `push(buf, cp) -> bool` | a value's encoding |
| `chars(s) -> Chars`, `next()`, `offset()` | the values one at a time, U+FFFD for each byte that starts no valid sequence (skipped alone) |

### 8.4 Tests

`std/str/tests` (its gyr.toml names the RP2040: the 63 tests, 64-bit
numbers among them, are larger than the ATmega328P's flash) runs under
`gyr test std` in the simulator and natively under `gyr test --host`
(`test/str/host.sh`, both AArch64 hosts where they run): the builders,
every view function at its edges (empty inputs, separators at the ends,
both line endings, unsigned order), `find`, `find_from`, `eq`, `split`,
`each_split` and `hash` (against Goose's values) at every length from 0 to 64 and every alignment below 8 (or 16) with a
match at each position, none, a b before `start`, and every byte value
(`tests/search.gyr`, where a part's byte loops and a host's words run the
same cases), the parsers at their limits, and
RFC 3629's cases (each length's boundaries, overlong forms, surrogates,
past U+10FFFF, cut-short and stray bytes, U+FFFD in `chars`), text split
and searched in UTF-8.

## 9. Tests

`test/stacks/` (its gyr.toml: the ATmega328P at 16 MHz, `[memory] data
= "1 KB"`): the scratch loop (`scratch_loop.gyr`), a grow-shrink stack
used as a queue (`queue.gyr`: the work list of a depth-first walk, pushed
and popped at its top), two arrays live and growing at once on two stacks
(`two_live.gyr`), a reference held across a thousand pushes
(`ref_1000.gyr`), the liveness shapes (`siblings`, `below`, `callee`),
parameters and instances (`params`), results (`returned`), every scope
exit (`exits`, `return_from`), `max =` (`max`), the checks absent and
present (`checks_proven`/`checks_checked` under `--checks`,
`traps_proven`/`traps_checked` under `--traps`, `asm_proven`: the listing
with no compare and no trap stub), generics, trailing blocks, records,
pop and clear, strings, the marks through calls (`nested`), comptime, an
ISR, a held array in a task, the region's split (`small/split.gyr`) and
default (`default/quarter.gyr`), and the errors: the one-on-top rule
(`err_on_top`, `err_on_top_var`), recursion, the ATtiny85, a static, the
shapes of §2, what cannot be followed, a pooled task, two contexts, the
region too small (`small/err_region.gyr`), `[memory]` keys
(`badtoml/err_toml.gyr`). Every case with `fn main` runs on both parts
(`test/stacks/run.sh`, `stacks:sim` in test/run.sh), an `async fn
main` (`async_held.gyr`) until its executor idles, in the ATmega328P's
idle mode or the RP2040's WFI (docs/exec.md §13); `test/ir/
data_stacks.gyr` shows the lowering, `test/roots/err_on_top_match.gyr` and
`ok_on_top_shapes.gyr` the rule with root inference.

## 10. Limits

`DS_MAX_STACKS` (16) stacks, `DS_MAX_VALUES` (256) growing arrays per
program, `DS_MAX_FN_VALUES` (64) per function, 31 parameters a push can
reach through, `DS_MAX_REFS` (64) local references per function (8
values each), 64 contexts and 64 task roots, a region of at most 65535
bytes (so an array holds at most 65533 elements). Hitting one is an error
that names it.

## 11. What later tasks rely on

- **Task 31** (variable-mode enums, done: docs/enums.md §7): an array of
  `Shape..` is sequential and lives on a data stack, counted in bytes. A growing array's IR view is a length and
  sequential elements at a stride; the variable mode needs a byte-wise
  view (`[u8; ..65535]` and `next_variant`), and its bytes per push are
  the variant's size, not a stride: §4.3's bytes become a sum of variant
  sizes per push, and the count walk can carry bytes instead of elements
  for such arrays. Truncation stays the array's (docs/roots.md §5).
- **Task 34** (`#[pool(dynamic, stack = …)]`, done: §11.1): a named stack holding one
  pool for the program's life. The colouring takes classes; a pinned
  stack is a class of its own that interferes with every other, sized by
  `[memory] stacks = { name = "N KB" }` (refused today with that
  pointer), placed by the split before the checked stacks. A task held
  across an await already gets a stack of its own (§3.4); `ds_info.s[k]`
  gives base and share, `ir->ds_top[k]` the top.
- **Task 36** (`core` blocks, done: docs/cores.md §2): a split of the one
  region. A core block is a context of §3.3 (`"the program of core.1"` in
  the errors), so its arrays never share a stack with another core's;
  its program is lowered apart and linked into core 0's, where the
  region `@ds.region` and each stack's top `@ds.topK` are one static each
  (`ir_link`), every stack used by one program. `gyr size --stacks` lists
  core 1's arrays under `core.1`. A block of the item form (an executor
  of its own) is the same context, and its `#[isr]` fns contexts of their
  own; its task pools and dynamic pools are its program's, placed in the
  one region's split as any.

### 11.1 Pinned stacks (task 34)

`[memory] stacks = { clients = "1200 B", … }` (at most `CFG_MAX_PINNED`
= 8, each a size in B or KB, at most 65 535 bytes on a part, whose tops
are u16 offsets, and in B, KB or MB up to 1 GB on a host, whose pinned
stack is a reservation like every data stack there, §13 of docs/host.md:
only the instances a pool has used are resident) names stacks that each hold one
`#[pool(dynamic, stack = NAME)]` of task instances for the program's life
(doc.pdf: "holds exactly that one Pool … and nothing else, because its
slots are freed in any order"; docs/exec.md §14.9). The pass (`pinned`,
src/stacks.c) finds each `#[pool(dynamic, stack = NAME)]` async fn and
gives the stack of that name, after the arrays' stacks, a share of
exactly its size, counted with the proven stacks in the region; no array
is ever coloured onto it, so it interferes with nothing. Its top,
`@ds.top<k>`, is the end of the instances in use: a spawn moves it up by
one instance, never down, so the write hook's tail line (§7) covers the
instances never used. `gyr size --stacks` prints it:

```
pinned   stack 0  at +0     1200 bytes, 'clients': the task pool of async fn client, instances drawn from it for the program's life
```

Errors: `#[pool(dynamic)] names the stack its instances come from: …`
(no `stack =`), `no stack 'S' in gyr.toml: name it in [memory], as in
stacks = { S = "1 KB" }`, `the stack 'S' holds the pool of async fn F
already; a pinned stack holds one pool …`, `the stack 'S' holds no
#[pool(dynamic, stack = S)]: a pinned stack is a task pool's` (at
gyr.toml), on a function that is not async, and on a part without
`CAPS.datastacks` (`test/exec/full/server/err_pools.gyr`,
`test/stacks/badtoml`); a part's stack over 65 535 bytes is the toml
pass's error when gyr.toml names the part, else this pass's, `the stack
'S' is N bytes, and a part's pinned stack is at most 65535 (its tops are
u16 offsets)` (`test/stacks/pinbig`).

## 12. Known conservative rejections (by design)

- Liveness is lexical: an array in scope but no longer used still sits
  on its stack until the end of its block, and an array pushed while a
  dead one declared after it is in scope gets a stack of its own (never
  an error: only merged arrays can break the rule).
- References are resolved flow-insensitively: a `var` reference assigned
  two arrays merges them for every push through it (`err_on_top_var.gyr`
  is such a program, refused although its second push is fine).
- Counts are sums along paths: two pushes in the two arms of an `if` in
  a loop count twice the trips (`two_live.gyr`: 20 each where 10 happen).
- A held array interferes with every other function's arrays, and an
  ISR's with every other context's, whether or not they could meet.
