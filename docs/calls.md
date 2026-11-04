# The front end's call graph — the specification of `src/calls.c`

This file is the spec of the last front-end pass: the call graph of the
typed program, and the two rules of doc.pdf it checks over the whole
program, ISR safety (§2) and recursion (§3). The code follows this file;
when they disagree, the code is wrong or this file is changed first, in
the same commit.

The pass, `calls_check(p)`, runs after the manifest pass (docs/manifest.md)
when nothing before it reported an error, so `mote check` and every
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

The walk skips what the program does not run: a `comptime` expression,
the initialiser of a local `const` or `static`, and type expressions.
Built-in methods (an `Atomic`'s, a `Critical`'s, `Option`'s, an array's,
`d.spin()`, …), enum variants, struct literals and `Some`/`Ok`/`Err` are
not sites: they call no function of the program.

## 2. ISR safety

doc.pdf, "Interrupts and signals": "An ISR cannot call anything not
marked `#[isr_safe]` … and cannot touch a plain static var. Shared data
must be Atomic<T>, a Critical<T> cell, or a lock-free Queue<T, N>."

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

`Queue<T, N>` is not in Phase 1 (docs/exec.md §12).

doc.pdf states the call rule twice: "cannot call" in "Interrupts and
signals", and "The compiler warns when an ISR body … calls anything but
#[isr_safe] functions" in "Concurrency". Phase 1 follows the first and
makes it an error: a warning would build the program the first sentence
says an ISR cannot be (the cycle budget, which the same sentence
mentions, stays a warning unless `--strict-timing`, docs/stack.md §5).

Tests: `test/calls/ok_isr_safe.mt` (everything allowed: nested and
generic `#[isr_safe]` calls, `exec.event.wake()`, cells, constants,
flash and immutable statics, registers, a static var only main touches),
`err_isr_static.mt`, `err_isr_call.mt` (the path through two
`#[isr_safe]` functions; one function reached by two ISRs),
`err_isr_indirect.mt` (a function value, a call through one, a call
through a bound).

## 3. Recursion

doc.pdf, "Memory model": "Recursion is forbidden unless annotated
`#[recursive(max_depth = N)]`". `mote stack` checks it on the image
(docs/stack.md §2), where every call is known; this pass checks it on the
calls the front end sees, so `mote check` refuses it too.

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
argument; its value is `mote stack`'s to check) is an error at its name,
in declaration order, in `mote stack`'s words:

    error: recursion without a bound: pong calls ping, which calls pong; #[recursive(max_depth = N)] tells mote stack how deep it goes

naming the shortest cycle from that function back to it inside the
component. A cycle the front end cannot see — through a trait bound's
method or a function value — is left to `mote stack`
(`test/stack/err_recursive_bound.mt`).

Tests: `test/calls/err_recursion.mt` (a self call, a mutual cycle with
one bound, a cycle through a method call, a cycle under an ISR; not
refused: a comptime-only function, an unreached one, an async fn
spawning itself), `test/stack/err_recursive.mt` and `err_mutual.mt`
(now refused here, with the same words).

## 4. Limits

The graph grows in the pass's arena (sites double), so it has no fixed
limit; a path or cycle in a message is cut at `CALLS_PATH_TEXT` (256)
characters.
