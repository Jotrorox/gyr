# The front end's call graph — the specification of `src/calls.c`

This file is the spec of the last front-end pass: the call graph of the
typed program, and the three rules of doc.pdf it checks over the whole
program, ISR safety (§2), recursion (§3), `return e from f` (§5,
Phase 2 task 32) and the executor levels (§6, task 35). The code follows this file;
when they disagree, the code is wrong or this file is changed first, in
the same commit.

The pass, `calls_check(p)`, runs after the manifest pass (docs/manifest.md)
when nothing before it reported an error, so `gyr check` and every
command that builds refuse the same programs. It changes nothing; it
reports errors and returns their number.

## 1. The graph

Every function with a body in every loaded module (top-level functions
and a trait's default methods) is a node, in module and declaration
order. One walk over each body, bounded by the AST like every walk of
the front end, records the body's **sites**:

| site | what it is |
|---|---|
| call | a call whose callee the checker resolved to a function: `f(…)`, `m.f(…)`, `f<T>(…)`, and `x.f(…)` where `f` is the method of `x`'s struct or enum type (found as the checker finds it: in the type's module, then the caller's) |
| value | a function named as a value (an argument of a `fn` parameter, …) |
| static | a `static var` whose type is not `Atomic<T>` or `Critical<T>`, or a static `Pool` (`static` or `static var`) |
| indirect | a call through a local, parameter, static or constant of `fn` type |
| bound | `x.f(…)` where `x`'s type is a generic parameter: the method of its trait bound |
| return-from | `return e from f` (§5): f, which is not a value here |

A call site remembers its call (and whether a `spawn` runs it); a value
site the call it is an argument of. The walk skips what the program does not run: a `comptime` expression,
the initialiser of a local `const` or `static`, and type expressions.
Built-in methods (an `Atomic`'s, a `Critical`'s, `Option`'s, an array's,
`d.spin()`, …), enum variants, struct literals and `Some`/`Ok`/`Err` are
not sites: they call no function of the program.

## 2. ISR safety

doc.pdf, "Interrupts and signals": "An ISR cannot call anything not
marked `#[isr_safe]` … and cannot touch a plain static var. Shared data
must be Atomic<T>, a Critical<T> cell, or a lock-free Queue<T, N>."

On a host an `#[isr]` function is a signal's handler (`#[isr(SIGINT)]`,
docs/host.md §16), and the rule is the same: a signal interrupts the
program anywhere, as an interrupt does (test/os/err_signal_unsafe.gyr,
err_signal_static.gyr).

For each `#[isr]` function, in order, a breadth-first walk follows the
calls into the `#[isr_safe]` functions it reaches. Every function the
walk reaches (the ISR and each `#[isr_safe]` function under it) is held
to the rule; a function reached by several ISRs is checked once, under
the first. At each of its sites:

- a **call** or a **value** of a function without `#[isr_safe]` is an
  error, with a note at that function;
- a **static** site is an error, once per static and function; reading
  counts as touching;
- an **indirect** or **bound** site is an error: the front end cannot
  tell which function runs, so it cannot check that one for
  `#[isr_safe]`.

| error | at |
|---|---|
| `ISR 'I' calls 'f', which is not #[isr_safe] (I -> g -> f)` | the call; note at `f`: `#[isr_safe] on 'f' would say it touches no static var and calls only #[isr_safe] functions` |
| `ISR 'I' uses 'f', which is not #[isr_safe] (I -> f)` | the name |
| `ISR 'I' touches static var 's' (I -> g -> s); data an ISR shares must be an Atomic<T> or a Critical<T>` | the first use of `s` in that function |
| `ISR 'I' touches the Pool 'p' (I -> p); data an ISR shares must be …` | the same, for a static `Pool` |
| `ISR 'I' calls through a function value, which cannot be checked for #[isr_safe] (I -> g)` | the call |
| `ISR 'I' calls 'm' through the bound of 'S', which cannot be checked for #[isr_safe] (I -> g)` | the call |

The parenthesis is the path from the ISR to the offending call or
static, through the `#[isr_safe]` functions the walk took (the shortest,
breadth first).

**What is allowed**, and why:

- `#[isr_safe]` functions: the attribute is the programmer's promise,
  and this pass holds the function to it whenever an ISR reaches it.
  An `#[isr_safe]` function no ISR reaches is not checked.
- Built-in operations: the methods of `Atomic` and `Critical` (made for
  this, docs/exec.md §12), `Option`/`Result`/array methods, unit
  quantities, `d.spin()`. They are not calls.
- Registers (`GPIOR1.b2 = 1`, `TIFR.tov0 = 1`): hardware, not statics;
  doc.pdf's rule is about statics.
- Constants, flash statics and statics without `var`: they cannot
  change, so there is nothing to share. A `static` without `var` is
  immutable unless its type is a cell; doc.pdf forbids "a plain static
  var", and an immutable static is not one.
- `static` and `static var` of type `Atomic<T>` or `Critical<T>`: the
  shared data doc.pdf names (a `var` binding of a cell is still a cell).
  A `Pool` is not one of them: it grows through `push` with no lock.
- `#[intrinsic]` functions of the standard library are functions like
  any other: callable from an ISR only when marked `#[isr_safe]`
  (`cpu.sei()` in an ISR would allow nesting, which AVR's one interrupt
  level forbids).
- The standard library marks what an ISR may call: `exec.event.wake()`
  (one `sbi`, the "set a Signal and wake" hand-off of doc.pdf's
  concurrency chapter). Its own handlers, `hal.timer.tick`'s and
  `hal.gpio.edge`'s, only write `GPIOR1` bits, so they pass with nothing
  marked.
- The calls the compiler adds after the front end — async lowering's
  `exec.event.wake()` after a store into a flag some task waits on, in an
  ISR or anywhere (docs/async.md §9) — are not checked here (the pass has
  run); `wake` is `#[isr_safe]` anyway.

`Queue<T, N>` is not in Phase 1 (docs/exec.md §12). The full executor's
sync primitives (docs/exec.md §14.7) are immutable statics of `#[sync]`
structs: an ISR may name them and call their `#[isr_safe]` functions
(`try_send`, `signal`, `set`, `publish`), which mask their few stores
with `hal.cpu.mask`/`unmask` (both `#[isr_safe]`); a `Mutex`'s `lock` is
not `#[isr_safe]`, so an ISR that locks one is refused here.

doc.pdf states the call rule twice: "cannot call" in "Interrupts and
signals", and "The compiler warns when an ISR body … calls anything but
#[isr_safe] functions" in "Concurrency". Phase 1 follows the first and
makes it an error: a warning would build the program the first sentence
says an ISR cannot be (the cycle budget, which the same sentence
mentions, stays a warning unless `--strict-timing`, docs/stack.md §5).

Tests: `test/calls/ok_isr_safe.gyr` (everything allowed: nested and
generic `#[isr_safe]` calls, `exec.event.wake()`, cells, constants,
flash and immutable statics, registers, a static var only main touches),
`err_isr_static.gyr`, `err_isr_call.gyr` (the path through two
`#[isr_safe]` functions; one function reached by two ISRs),
`err_isr_indirect.gyr` (a function value, a call through one, a call
through a bound).

## 3. Recursion

doc.pdf, "Memory model": "Recursion is forbidden unless annotated
`#[recursive(max_depth = N)]`". `gyr stack` checks it on the image
(docs/stack.md §2), where every call is known; this pass checks it on the
calls the front end sees, so `gyr check` refuses it too.

The functions a **runtime entry point** reaches through call and value
sites are the candidates: `main` of the root module, every `#[isr]`,
`#[thread]` and `#[trap]` function (docs/passes.md §2; the executor's
`run` is std code and is not recursive). A function only `comptime` runs
is not one (comptime bounds its own depth, docs/comptime.md), nor is one
nothing reaches, which no build would contain.

Tarjan's strongly connected components (with explicit stacks) over the
candidates and their call and value sites **to functions that are not
async**: calling an async fn makes a future and pushes no frame of its
body; an async fn that awaits itself is async lowering's error
(docs/async.md §14). A component is recursive when it has more than one
function or a function that calls itself. Each of its functions without
`#[recursive(max_depth = N)]` (the attribute with a `max_depth`
argument; its value is `gyr stack`'s to check) is an error at its name,
in declaration order, in `gyr stack`'s words:

    error: recursion without a bound: pong calls ping, which calls pong; #[recursive(max_depth = N)] tells gyr stack how deep it goes

naming the shortest cycle from that function back to it inside the
component. A cycle the front end cannot see — through a trait bound's
method or a function value — is left to `gyr stack`
(`test/stack/err_recursive_bound.gyr`).

Tests: `test/calls/err_recursion.gyr` (a self call, a mutual cycle with
one bound, a cycle through a method call, a cycle under an ISR; not
refused: a comptime-only function, an unreached one, an async fn
spawning itself), `test/stack/err_recursive.gyr` and `err_mutual.gyr`
(now refused here, with the same words).

## 4. Limits

The graph grows in the pass's arena (sites double), so it has no fixed
limit; a path or cycle in a message is cut at `CALLS_PATH_TEXT` (256)
characters.

## 5. `return e from f`

doc.pdf, "Errors": "`return e from f` returns `e` as the result of the
innermost active call of `f`, however many frames up that is. Every
function in between keeps its plain signature. It is checked statically:
every call of the returning function must lie inside an `f` call, so
nothing goes uncaught. … the chain may not cross an `extern "C"` call, a
`#[dispatch]` body, an ISR, or a spawn; the compiler refuses those with
the frame named." The type checker checks the return itself (§5.1); this
pass checks where it can run (§5.2) and hands the IR the chains (§5.3,
docs/ir.md §2 "return … from").

### 5.1 The return (`src/check.c`)

- `f` names a function with a body and no type parameters (`'return
  ... from' names the function to return from`; `cannot name the generic
  function 'f': which instance is active is not known where it returns`;
  `cannot name 'f', which has no body`). It may be the function the
  return is written in: then it is a plain return.
- `e` has `f`'s result type R. When R is `Result<T, E>`, `e` may instead
  have type E and returns `Err(e)`, which is doc.pdf's `return
  Error.BadAge from load` (`needs R or its error E, found X`); the checker
  marks such a return (`op` 1 on the N_RETURN). An Ok, an Err or a call
  giving R is the whole result: `return Ok(1) from load` ends `load`
  early with success.
- `return from f` without a value needs an f that returns `()`.
- What the return carries (E when it wraps, else R) holds no reference
  (`cannot carry X, which holds a reference: it outlives every frame it
  leaves`): every frame between it and f is gone when f returns it.
- The affine pass treats it as a return: an affine value still owned is
  dropped (`returning here while 'x' still holds an affine T`).

### 5.2 The chain

For each function f that some `return … from f` names, in the order
those returns are declared, a breadth-first walk goes back from every
function that contains one (other than f itself) through the callers.
An edge from caller C to function M is a call or a value site of M in C
(a function value is a compile-time binding, called where the function
it is passed to is expanded, in C's frame: docs/ir.md §8), and a bound
site `x.m(…)` in C to every method named `m` (a function whose first
parameter is a struct or enum, or a reference to one): the front end
cannot tell which type the bound is, so it assumes any. The walk does
not pass f: a call in f lies inside an active f. Each function M it
reaches is, in this order:

1. an `#[isr]`: refused at its name, `'return ... from f' cannot cross
   the ISR 'M' (M -> g -> h): an interrupt returns into whatever it
   interrupted`;
2. an async fn: its frame is a state machine the discriminant cannot
   cross. Each site that runs it is refused: a spawn with `'return ...
   from f' cannot cross a spawn: 'M' runs as a task of its own (M ->
   h)`, a call (an await, or a future made to be awaited) with `cannot
   cross an await: 'M' is async (M -> h)`, at M's name if nothing calls
   it;
3. an entry point, where no call of f can be active: `main` of the root
   module, a `#[thread]`, the `#[trap]` hook, a `#[test]`. Each of its
   returns to f and each of its calls into the chain is the escape, named
   at the call: `call of 'g' outside any call of 'f': 'g' can return
   from it (main -> g -> h)`, or `'return ... from f' outside any call
   of 'f': 'main' does not run inside one`;
4. on the chain of another target already: refused at its name, `'M' is
   on the chains of both 'f1' and 'f2' (M -> h); a function can carry one
   'return ... from'`: its hidden result has one payload. Chains nest
   (`inner` on `outer`'s chain and the target of its own is fine); one
   function between two targets is what is refused;
5. otherwise a **member** of f's chain, and the walk goes on to its
   callers.

The parentheses are the path from M down to the function that returns
(the walk's, shortest first). A function nothing calls is a member
without an error: it never runs, and a program that calls it is checked
where it does. A function called both inside f and outside it is a
member, and the outside call is the error (step 3 on the caller that
has it). A trailing block is part of the function it is written in: its
calls are that function's, so a block passed to f is not inside f.

A `#[c_callback]` fn (docs/cabi.md §6) is a boundary too, refused
before step 1 at its name: `'return ... from f' cannot cross the
#[c_callback] fn 'M' (M -> h): C called it, and C's frames lie between
it and any call of 'f'`. So a callback neither writes `return … from`
itself nor calls a function that can return from beyond it
(`test/types/err_c_callback_return_from.gyr`). A `#[dispatch]` fn is
refused at the same place: `'return ... from f' cannot cross the
#[dispatch] fn 'M' (M -> h): its body is called through a pointer`
(docs/simd.md §8, `test/simd/err_dispatch_return_from.gyr`).

Recursion: the walk visits a function once per target, and the return
reaches the innermost active call of f at run time (the IR's check is in
each frame, and the first f on the way up is the innermost one; the
comptime interpreter unwinds to the innermost call too). Recursion
itself needs `#[recursive(max_depth = N)]` as everywhere (§3).

**Affine values.** A call into the chain may return early, as `?` may:
in each member and each target, every call (or bound call) that runs a
member of that chain, and every call through a function value when a
member is bound to a local there, is a point where an affine value still
owned is reported (`'g' may return from 'f' while 'x' still holds an
affine T; consume it first`). The pass runs the affine dataflow again
over those functions with these calls marked (`affine_check_unwind()`,
types.h), after the chains are known and only when they have no error.

### 5.3 What the IR gets

When the pass found no error, `p->rfrom` (calls.h, in the program's
arena) holds one entry per role: each member with its target and the
**payload** its chain carries, and each target with the payload and
whether it **wraps**. The payload is E when f's result is `Result<T, E>`
and every return to f wraps (gives an E); otherwise it is R, and a
return that gives an E puts `Err(e)` in it. `rfrom_find(p, fn,
is_target)` looks a role up. The lowering is docs/ir.md §2, "return …
from".

Tests: `test/types/ok_return_from*.gyr` and `err_return_from*.gyr` (§5.1),
`test/calls/err_rfrom_escape.gyr` (escapes from main and a test, a member
called inside and outside f, a return in main), `err_rfrom_isr.gyr`,
`err_rfrom_spawn.gyr` (a spawn and an await), `err_rfrom_two.gyr`,
`err_rfrom_affine.gyr`, `ok_rfrom_nested.gyr`, `ok_rfrom_isr.gyr` (the chain
inside an ISR), `ok_rfrom_async.gyr` (an async target),
`ok_rfrom_recursive.gyr`, `ok_rfrom_values.gyr` (a function value, a trait
bound, a generic member, a member nothing calls); the programs that run
are in `test/return_from/` (docs/ir.md §2).

## 6. Executor levels (Phase 2, task 35)

`#[executor(priority = low | mid | high)]` (docs/exec.md §15.1) is checked
here, on every function that carries it: the form (`priority = ` one of
the three names; anything else, a number or a fourth name included, is
an error), an async fn, not `async fn main`, a program on the full
executor, and a part whose manifest names the level's software interrupt
(EXECUTORS, docs/manifest.md §21). The errors are docs/exec.md §15.9's.

Then, when the program names a priority level and nothing above failed,
**what tasks of two executors share**: a higher executor preempts a lower
one anywhere, as an interrupt does, so a static site (§1: a plain `static
var`, a static `Pool`) of a module that is not the standard library's,
in a function that tasks of two levels reach, is an error, once per
static. A level is what a breadth-first walk reaches over call and value
sites from its roots — the low level from `main` of the root module, a
priority level from every async fn that names it — not following a
`spawn` of an async fn of another level (that task runs there; an async
fn awaited runs on its caller's level):

| error | at |
|---|---|
| `static var 'S' is touched by tasks of two executors, A (task T) and B (task U), through F; a higher executor preempts a lower one anywhere, so what their tasks share must be an Atomic<T>, a Critical<T> or a sync primitive (docs/exec.md §15.5)` | the use of `S` in `F` |

The task named for each level is the root its walk reached `F` from.
Test: test/exec/prio/err_static.gyr.

## 7. Programs: the statics rule (Phase 2, task 36)

With core blocks (docs/cores.md §1) the graph also gives each static the
**programs** that reach it (docs/cores.md §3). Two more site kinds are
recorded for it, ignored by §2–§6: a **cell** site (a static of a type
that holds an `Atomic`, a `Critical` or a `#[sync]` primitive at any
depth of arrays, or one declared `shared`) and a **plain** site (an
immutable static); a method call on a shared `#[sync(cores)]` static by
name also records its **end** (`push`, `try_push`, `send`, `try_send`,
`set` produce; `pop`, `try_pop`, `recv`, `try_recv`, `get`, `version`,
`changed`, `newer` consume; `push`, `pop`, `send`, `recv`, `changed`,
`newer` await). A site inside the `then` or the `else` of an `if` on
exec.event's `executor()`, `exec_full()` or `prio()` remembers which: the
lowering keeps one branch per program (docs/exec.md §14.1), each with its
own executor (`cores_exec`: a block of statements has none, so all three
are false there; a block of the item form has core 0's kind, with the
levels its own tasks name).

**Thread programs** (docs/threads.md §1, §3, §6; `check_thread_progs`,
on a host with `#[thread]` fns): program 0 is main's, from main, every
ISR and the trap hook; program K is thread fn K's, from it alone; no walk
enters a thread fn but its own root. A static of the program's modules
two programs reach is refused unless it is immutable (`static var
'COUNT' is touched by two programs, main (main -> bump) and thread worker
(worker -> bump); …`, and the Atomic/Critical form); the standard
library's statics are each program's, its `shared` ones one. A thread fn
named other than as the argument of `thread.spawn`, `spawn_contained`,
`spawn_async` or `blocking.start` is refused, and so is a `qput`,
`qget` or `qpoll` (outside the standard library) of a type that is not
flat.

`check_cores` first finds each core block's priority levels: the levels
of the async fns its program spawns (`program.core_levels`). It then
walks breadth first per program, core 0's from main of the root module
and every ISR, trap hook and thread but a core block's `#[isr]` fns, core
N's from its block (`program.cores[N]`) and those fns, over call and value sites (spawns included) whose
branch the program keeps, and records each static site it meets: the
static's programs, the first function of each program to touch it, its
producers, consumers and awaiting ends (`program.cstatics`, for
docs/cores.md §5 and the `--cores` dump). Then, for a static two programs
reach, the errors of docs/cores.md §3 at the second program's first site,
naming both programs with the path from each one's root (`core 0 (main ->
bump) and core 1 (core.1 -> bump)`), and the two-producers and
two-consumers errors at the static, by the kind of the shared type (a
Spsc one end of each, a Channel one receiver, a Watch one writer,
`cores_shared_kind`). The standard library's mutable statics two programs
reach are no error: they are each program's (ir_link keeps a copy per
program, docs/cores.md §2). Core blocks are entry points of §3 too.

Tests: test/cores/err_static.gyr, err_cells.gyr, err_ends.gyr, err_ends2.gyr.
