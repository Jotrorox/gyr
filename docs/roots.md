# Roots — the specification of `src/roots.c`

This file is the spec of root inference and truncation points (Phase 1,
task 8). The code follows this file; when they disagree, the code is wrong
or this file is changed first, in the same commit.

The pass runs after the type checker reported nothing, on every function
with a body. It adds no annotations to the language and changes no types.
It either accepts the program or reports errors that name **both ends**:
the root of the reference and the place it was stored in, returned to,
or truncated by.

## 1. What a root is

Every reference (and every slice, which is a reference) has a **root**:
the variable whose lifetime bounds the memory it points to.

| root kind | written in messages as | lifetime rank |
|---|---|---|
| a `static`, a `const`, or "some static" | `static 'BUS'`, `a static` | 0 — the whole program |
| what parameter `p`'s argument points to | `the target of parameter 'p'` | 1 — the caller's |
| what references stored behind `p` point to | `data behind parameter 'p'` | 1 — the caller's |
| a local or parameter variable itself | `local 'x'`, `parameter 'p'` | 1 + scope depth |

Scope depth: parameters and the locals of a function body's outer block are
depth 1; each nested block (`{ }`, an `if` arm, a loop body, a match arm, a
trailing block) adds one. A local lives until the end of its block, and
every local of one block ends at the same moment, so two locals of the
same depth in the same block outlive each other.

A root is also marked **whole** or **interior**:

- *whole*: the reference points at the root object itself, or at a part of
  it that never moves (a field, an element of a `[T; N]` or `[T]`);
- *interior*: the reference points into the elements of an array whose
  length can go down — `[T; >..<]`, `[T; ..N]`, a `Pool` — reached by
  indexing (`&a[i]`, `&a[i..j]`, `for x in a`, a slice pattern's rest).

Only interior references can be invalidated by a truncation point (§5).
A reference to a whole array survives `pop`; a reference into it does not.

For a parameter symbol, "whole" means "as the caller gave it": the mark
is taken from the argument at each call site.

### What carries roots

The pass is **field-insensitive**: a value's roots are the roots of all
references it contains, at any depth. A struct with two reference fields
has the union of both roots. Types without references (integers, bools,
units, bit fields, function values) carry none, whatever they were
computed from. Types the checker could not model yet (`TY_ERROR`, a
generic parameter, a `Pool` until `std.collections` types it) are
**unknown**: they may carry references or links.

**Relative links** (`&<u8 in pool> T`, `&<u16> T`) are references like any
other for root inference (and reading an in-array link field gives the
reference it stands for, typed so: `n.next` is a `?&Node`, docs/bytes.md
§5; a pool link, which names its static pool in its type, is rooted at
that static wherever it is read from, a local `Option` included): a link is an interior reference rooted at the
pool its type names (for `&<u16> T`, the array that holds it), and
`pool.push` returns one. What is special about a link is only this:

- reading a link (a value whose type holds links and no references) after a
  truncation is **not** an error, because a stale link reads a valid value
  of the right type (or `None` with a generation byte), never freed memory;
- a reference made from a link (`cur = n` for `cur: &mut Node`) is checked
  by T1 like any reference rooted at the pool;
- storing links does not count as keeping a reference for T4, and neither
  does storing an unknown-typed value into the static it points into
  (a pool's own links, while `Pool` is unknown to the checker).

A value read out of a static is rooted at "a static". A link or an
unknown-typed value read out of a shrinkable static (a pool) is also
rooted, interior, at that static: pools link to themselves.

## 2. How roots flow (within a function)

The abstract state at each program point maps every tracked storage
location (a local, a parameter variable, the caller memory behind each
parameter) to the set of roots of the references it holds. Values flow:

- `&place`, `&mut place` → the root of `place`: the base variable's, or,
  if the place goes through a reference, that reference's roots. Indexing a
  shrinkable array (or a `Pool`) makes the result interior.
- reading a variable → the roots it holds; reading `r.f` or `r[i]` through
  a reference `r` → the roots held by the storage `r` points to.
- `x = v` on a local: **strong update** — `x` now holds exactly `v`'s
  roots. A store to a field, an element, or through a reference is a
  **weak update**: the destination's roots are joined with `v`'s.
- `if`, `match`, `select`, `&&`/`||`: the states of the branches are
  joined (set union). Loops iterate to a fixpoint.
- struct, tuple, array literals, `Some`, `Ok`, `Err`, enum variants: the
  union of their parts.
- `spawn f(args)`: its `Result<Handle<T>, Busy<f>>` holds the union of the
  arguments' roots (the `Busy` hands them back when no slot is free), so a
  reference read back out of it (`b.r`, `it.r`) is rooted where the
  argument was.
- `r.or_else { e => body }` on a `Result`: a branch that runs the block
  (at most once, one scope deeper) with `e` holding `r`'s roots, joined
  with the path that skips it; the value holds `r`'s roots.
- calls: §4.

## 3. The store, return and escape rules

**Outlives.** Root `r` outlives destination root `d` when they are the
same, when `r` is static, when both are locals and `r`'s depth ≤ `d`'s,
when `r` belongs to the caller and `d` is a local, or when `r` is the data
behind `p` and `d` is the target of the same `p` (whatever `p`'s target
holds was stored under this rule by someone, so it outlives the target).

**S1 (store).** Storing a value into a location is an error if some root
of the value does not outlive some root of the location:

```
var r: &u8 = &x
{ let y: u8 = 1
  r = &y }          // error: cannot store a reference to local 'y' in local 'r', which outlives it
```

When both ends belong to the caller (two different parameters' targets,
or a parameter's target and a static), the answer depends on the call
site: the store is recorded in the function's summary as a **constraint**
and checked at every call (§4).

**S2 (return).** A returned value (`return e`, the tail of the body, the
error of `?`) may hold only roots that belong to the caller or are static.
A local root is an error naming the local and the function.

**S3 (scope escape).** The value of a block, and a `break` value, may not
hold a root declared inside the block (or loop body) it leaves.

**S4 (spawn).** The arguments of `spawn` must be rooted at statics, or at
the outer locals of `async fn main` (whose frame lives as long as the
program on a part, and is cancelled last on a host). A parameter's target
passed to `spawn` becomes a constraint "must be static" on the caller.
The rule holds whatever the spawn returns: the arguments a `Busy` hands
back keep their roots (§2), and S1–S3 apply to them like to any value.

## 4. Calls: summaries and specialisation

Each function has a **summary** stated in terms of its parameter symbols
(`p`: the target of `p`; `p.*`: the data behind `p`) and statics:

- `returns`: the symbols the result may hold;
- `stores`: pairs `src -> dst` (a reference rooted at `src` is stored where
  `dst` keeps it); `dst` is another parameter symbol or a static;
- `truncates`: symbols whose arrays the function (or its callees) may
  truncate — including statics, so a caller holding `&S[0]` across a call
  that pops `S` is caught;
- `alias`: pairs `t ~ x`: the function truncates `t` while a reference
  rooted at `x` is still in use. Harmless unless the caller passes
  overlapping roots for `t` and `x` (Gyr has no exclusivity rules, so
  `f(&mut a, &a[0])` is legal to write).

At a call the summary is **specialised** for the root pattern of the
arguments: every parameter symbol is replaced by the caller's roots for
it (the argument's roots for `p`; the closure of what the caller's state
says those roots hold, for `p.*`), and then:

1. the result holds the image of `returns`;
2. each `stores` pair is checked with S1 in the caller's terms (an error
   at the call naming both caller roots, with a note at the store inside
   the callee) and then applied as a weak update to the caller's state;
3. each `truncates` symbol is a truncation point (§5) at the call;
4. each `alias` pair is an error if the images overlap on an interior root.

Whatever is still in terms of the caller's own parameters becomes part of
the caller's summary, so the check composes along any chain of calls.

The flow of roots through a body does not depend on which roots its
parameters have; only the final comparisons do. So a summary is computed
once per function, and a specialisation is the summary applied to one
pattern. Each distinct pattern of a callee is memoised as an **instance**
(pattern: for each parameter, its argument's roots classified as static
`S`, caller-owned `P`, or local `L<rank><id>` with `*` for interior). The
instances are what the IR will monomorphise; their number per function is
the start of the monomorphisation budget (`ROOTS_MAX_INSTANCES`, 32),
and going over it is an error at the call that would add one.

Summaries are computed for all functions together and iterated until none
changes, so mutual recursion needs no special case. Summaries only grow
and are built from a finite set of symbols, so this terminates (§6).

A **call through a function value** is a call of every function the
program uses as a value (names other than as a callee: `let k = keep`,
`apply(keep, ...)`, a static table of handlers) whose type is the type of
the value. The program is whole and Gyr has no closures, so that set is
complete; the call gets the union of their results and the stores and
truncations of each, so a function value reached through a parameter
puts its candidates' effects into that function's summary. A candidate
without a summary (no body, a type function) counts as an unknown callee,
and so does a value whose type no used function has.

Calls the pass cannot see into — a function without a body, a trait
method through a generic, a built-in method it does not know — are
assumed to return anything reachable from their arguments and statics,
and to store and truncate nothing. (`extern "C"` is Phase 2; the
simulator's write hook is the check on this assumption.)

Built-in methods it does know:

| call | effect |
|---|---|
| `a.push(v)` on an array or `Pool` | weak store of `v` into `a` |
| `a.pop()`, `a.clear()` | truncation point of `a`; `pop` returns an element |
| `pool.free(link)` | truncation point of `pool` |
| `pool.push(v)` | weak store; returns a link (no root) |
| `a.len()`, `a.is_empty()`, `is_some`, ... | nothing |
| `o.unwrap_or(v)`, `o.unwrap()`, `r.expect(m)`, `o.ok()`, `f.block()`, ... | union of receiver and arguments |

A method call auto-borrows its receiver when the parameter is a
reference: `d.read()` for `fn read(d: &mut Driver)` passes the root of `d`.

An assignment to a local whose type holds no reference (`t = t.with_lane(0,
x)` of a `simd` local) stores nothing behind a reference and gives the
local no root location: only a local that is borrowed or holds references
counts against `ROOTS_MAX` (128 a function). The CPU-lanes engine's kernels
assign hundreds of such locals (docs/shader.md §12;
`test/roots/ok_value_locals.gyr`).

## 5. Truncation points

`pop()` and `clear()` on `[T; >..<]` and `[T; ..N]`, and `free()` (and
`clear()`) on a `Pool`, give memory back before the end of the scope.
Each is a **truncation point** of the root of the array it is called on.

**T1.** A reference with an interior root `R` may not be used after a
truncation point of `R` — conservatively, whatever its index, and whatever
array inside `R` was truncated. The state marks every location holding an
interior reference rooted at `R` as truncated; any later read of it is an
error at the read naming the reference, its root, and (in a note) the
truncation point. Assigning a whole new value to the variable clears it.

```
let top = &stack[0]
stack.pop()
let v = top.x       // error: 'top' is used after 'stack' was truncated ...
```

A sequential array of a variable-mode enum is one root for all its
elements (docs/enums.md §6): `for s in a` gives each `s` an interior
reference rooted at `a`, a name `match` binds to a payload field holds
the reference it was matched through, and `clear()` ends them all. That
is the shrink-and-regrow case doc.pdf names (`test/roots/
err_varmode_regrow.gyr`, `err_varmode_payload.gyr`, `err_varmode_loop.gyr`,
`ok_varmode_grow.gyr`).

**A move is a truncation point.** Moving an affine local or parameter —
passing it by value to a function (a call, or a method whose receiver is
taken by value), binding it to another name (`let n = m`), assigning it,
or putting it in a struct literal's field — is a truncation point of its
root: the interior references rooted at it end there, and a later read
of one is the T1 error, worded for the move (`'b' is used after local
'm' was moved on line N, which ends the references into it`, the note
`local 'm' is moved here`). A move gives what the value owns to someone
else, who may free it where the pass does not look. What makes a
reference interior to an affine value is `hal.host.view` and
`view_mut` (docs/os.md §9): their result is rooted at what their first
argument points to, interior, so that an `Mmap`'s slice ends when the
`Mmap` is moved — into `unmap`, which unmaps it — and a read of memory no
longer mapped is an error at compile time (`test/os/err_mmap_unmapped.gyr`,
`err_mmap_moved.gyr`). A whole reference (`&m.field`) is not ended by a
move: the local's storage lives to the end of its scope.

**T2.** A loop `for x in a` over a shrinkable `a` holds an interior
reference for the whole loop: truncating `a` in the body is an error at
the loop.

**T3.** A temporary may not hold an interior reference across a truncation
inside the same expression (`f(&a[0], a.pop())`).

**T4.** A static that is truncated anywhere may not have an interior
reference to it stored in a static (or handed to a spawned task) anywhere
(links exempt, §1).
This is checked over the whole program after the functions, because the
contents of statics are not tracked per function: any reference read out
of a static is rooted at "a static".

Through parameters a truncation is a summary entry (§4), and two different
parameter symbols may name the same caller memory, which the `alias`
entries handle.

## 6. Termination

Each function is lowered once to a control-flow graph of basic blocks with
simple operations (borrow, load, store, truncate, call, return). The state
is a finite map to finite sets: one bitset per tracked location over at
most `ROOTS_MAX` roots (×2 for the whole/interior mark), plus a truncated
mark per location. Joins are unions; every transfer function is monotone;
so the worklist over the blocks reaches its fixpoint after at most
(height of the lattice × number of blocks) visits. Errors are reported in
one final pass over the fixpoint, so each is reported once.

Across functions, the summaries are iterated in callee-first order (a
post-order over the call graph) until no summary changes. A round that
changes anything adds at least one summary entry, and there are at most
4 × `ROOTS_MAX_SUMMARY` entries per function, so the iteration ends
without a round limit; an acyclic call graph of any depth settles in one
round plus the confirming one.

With the cache (docs/cache.md §3) the same fixpoint is reached unit by
unit: a module, or the modules of a cycle of calls between modules, callee
units first, each iterated as above on its own functions; a unit whose
key (its functions' CFGs and its callees' interfaces) is in the cache
takes its summaries from there, and the reporting round replays its
events and specialisations. A pass that reports anything runs again
without the cache, so the messages are this section's.

Temporaries (the values of subexpressions) are single-assignment and are
kept flow-insensitively, joined at their definitions; a temporary used in
another block than the one that defined it also gets a slot in the state,
so T1 applies to it.

## 7. Limits

`ROOTS_MAX` (128) tracked roots and locations per function,
`ROOTS_MAX_BLOCKS` (4096) blocks, `ROOTS_MAX_TEMPS` (16384) temporaries,
`ROOTS_MAX_SUMMARY` (64) entries per summary list, `ROOTS_MAX_INSTANCES`
(32) instances per function, `ROOTS_MAX_TEV` (64) truncations in one basic
block, `ROOTS_MAX_FNVALS` (256) functions used as values. Hitting one is an
error that names it.

## 8. Known conservative rejections (by design)

- Field-insensitivity: a reference to one field of a local is treated as a
  reference to the local; truncating any shrinkable array inside a root
  invalidates every interior reference rooted there, even into a sibling
  array (`&s.a[0]` across `s.b.pop()`, when `a` is shrinkable too).
- A local is outlived only by outer locals: `r = &y` for `y` declared in a
  block nested inside `r`'s is rejected even if `r` is dead afterwards.
- Stores are applied before truncations when specialising a call, so a
  callee that truncates `a` and then stores `&a[0]` makes the caller's
  copy count as truncated.
- A reference into a shrinkable array that sits inside an element of
  another shrinkable array (`&mut outer[0]`, then `inner.pop()` through it)
  counts as interior to the outer root, so the callee's `pop` of the inner
  array ends it.

Where unknown types are involved (`Pool` today), the pass is conservative
in both directions it can be: an unknown value is assumed to hold
references, and it is exempt from T4 only for the pool self-link idiom.
The simulator's write hook (task 15) is the check on both.

## 9. `gyr check --roots`

Prints every function's summary and its instances, for golden tests:

```
fn longest(a, b)
  returns a, b
  instance (a: L0a, b: L1b)
  instance (a: L0a, b: L0a)
```

The header lists the parameters that can hold references. Symbols: `p`
is the target of `p`, `p.*` the data behind it, a static by name, `static`
for "a static"; a `[]` suffix marks an interior root. Instance labels: `S`
static, `P` caller-owned, `L<rank><id>` a caller local (rank 0 is the
outermost scope among the arguments, the letter tells roots apart), `*`
interior, `-` no root.

## 10. What gyr lsp reads

`roots_observe()` gives gyr lsp's hover (docs/lsp.md §6) the root sets
this pass computes and otherwise drops: in the reporting round, for every
binding of a local whose type carries references (an `O_DEF`) and every
strong store into one (an assignment, `O_STORE` to a local), the local
and its roots there, named as the messages of §3 name them. It changes
nothing the pass decides.

## 11. Data stacks: the one-on-top rule

The second half of root inference is in `src/stacks.c`, whose spec is
docs/stacks.md: which growing array each push grows (its §3.1), what is
above it there (§3.2: lexical scopes, the arrays a callee keeps, sibling
scopes and arrays no longer pushed sharing a stack), contexts, tasks and
recursion (§3.3–3.5), and the one-on-top error, which names the array on
top (§3.6). It runs at the end of the front end, after comptime, because
its bounds need constants (`test/roots/err_on_top_match.gyr`,
`ok_on_top_shapes.gyr`). Root inference itself is unchanged: growth never
moves memory, so a push is no truncation point, and `pop` and `clear` on
a growing array are (§5).


## 12. The sites `--check-roots` checks

The reporting round also keeps, for every store through a reference — an
assignment (`=` or a compound one) whose place is a field or element of
what a reference or slice points to (`through_ref`), or `r = v` that
stores through `r` — the roots of the place's locations at that point
(an op `O_SITE` after the assignment's place, read without the T1 check
its loads already made): `p->root_sites`, sorted by the assignment node,
`roots_site()` (`src/roots.h`). Each root is a static or a local (with
its whole/interior mark), up to `ROOTS_SITE_MAX` (4); any other root (a
parameter's target, data behind one, "a static", a temporary), or more,
marks the site `other`. The names are those of messages, joined by ", ".
It changes nothing the pass decides. A `--check-roots` build for a host
lowers each site to a range check against the current extent of its
roots (docs/host.md §13.3).

`roots_check_quiet()` runs the same pass with its rules' errors (S1–S4,
T1–T4, the call constraints) computed and not reported, its limits'
errors still reported: the test flag `--no-root-check`, so that a program
the pass refuses can be built to show the check trapping
(`test/host/roots/`).
