# Stack and timing — the specification of `src/stack.c`

This file is the spec of the worst-case stack and cycle analysis (Phase
1, task 17): `mote stack`, `mote timing`, the checks they make on every
build (recursion without a bound, a stack that does not fit, an ISR over
its budget), and what `mote sim` checks against them when it runs a
program it built. The code follows this file; when they disagree, the
code is wrong or this file is changed first, in the same commit.

doc.pdf: "mote stack — worst-case call-stack depth per entry point
(main, each ISR, …) and the path that reaches it"; "mote timing fn —
cycle estimate on the target core; exact on AVR"; "Recursion is
forbidden unless annotated `#[recursive(max_depth = N)]` …, so
worst-case depth stays exact"; "`budget` is checked by the cycle
estimator where exact timing holds: on AVR …"; "The compiler warns when
an ISR body exceeds its cycle budget"; "Interrupt priorities and nesting
(… AVR's single level) … are counted in the worst-case stack analysis".

The analysis reads only the backend's records (docs/avr.md §8) and the
image's bytes: frames, calls and their stack arguments, blocks, loops and
their trip counts, decoded again with the simulator's `avr_decode` and
timed with `avr_cycles` (docs/sim.md §10), the one cycle table of the
tree. It re-derives nothing the backend decided.

## 1. When it runs

`avr_build` runs it after the image is laid out (`stack_analyse`, in
`avr_link`, before the side table, which takes its stack pointers from
it: docs/avr.md §9), then makes the checks of §3 and §5. So every command that
builds — `mote build`, `size`, `sim FILE.mt`, `stack`, `timing` — makes
the same checks and refuses the same programs. Like `build` and `size`,
`stack` and `timing` build the part's image, which refuses a `fn main`
that returns (docs/avr.md §3); `--sim` analyses the simulator's image,
where it may (the cases of `test/stack/` that time a returning `main`
pass it). The result
(`struct stack_info`, `stack.h`) hangs off the image (`img->stack`), in
its arena.

## 2. The call graph

The **parts** are the image's `avr_fn`s (docs/avr.md §2). A part's
edges are its calls (`avr_fn.calls`: every `rcall` to the start of a
part, runtime helpers and trap stubs included) and, for the timing only,
its **tail transfers**: an `rjmp` to the start of another part (a trap
stub's `rjmp __trap`) or falling off its end into the next part (the
startup into `fn main() -> never`). Its strongly connected components
are found with an iterative Tarjan walk (an explicit stack, no
recursion: AGENTS.md), callees before callers; both analyses go through
the components in that order.

A component is **recursive** when it has more than one part or a part
that calls itself. Each function in it must carry
`#[recursive(max_depth = N)]` (N ≥ 1): at most N activations of that
function are on the stack at once. A function without it is an error at
its name, naming the cycle:

    error: recursion without a bound: fib calls fib; #[recursive(max_depth = N)] tells mote stack how deep it goes

(`a calls b, which calls a` for a longer cycle). The image is not made.

The front end refuses the same cycles first, with the same words, where
it can see them (docs/calls.md §3): every cycle of direct calls and
method calls among functions a runtime entry point reaches, so `mote
check` refuses `test/calls/err_recursion.mt` and this pass never sees
those programs (`err_recursive.mt` and `err_mutual.mt` stop there now).
What only this pass sees is a cycle the front end cannot follow: one
that closes through a trait bound's method (static dispatch resolves it
at instantiation, task 12) or through code the compiler generates.

## 3. `mote stack`

Depths are bytes below the **stack top**, `RAMEND − reserved` (`0x025D`
on the ATtiny85), or `RAMEND` when the program keeps no reserved bytes
(no trap handler, no boot record, docs/avr.md §2): the address the
simulator's watermark is measured from (docs/sim.md §9.5).

The **frame** of a part is what its records say it puts on the stack:
`ret_addr + pushed + locals` (docs/avr.md §5, §8): the return address its
callers' `rcall` (or the interrupt entry) pushes, the bytes its prologue
pushes (saved registers, `Y`; for an ISR what it saves of `r1`, `r0`
and `SREG`, exactly what the backend's ISR prologue pushes; for a helper every
`push` it makes), and its locals. `main`'s frame is its locals, placed
by the startup, and the 2 bytes of the startup's `rcall main` when main
returns. A call that passes stack arguments has `args` bytes on the
stack below the caller's frame while the callee runs.

The **depth** of a part is the most stack it and everything it calls
can use, its own frame included:

    depth(f) = frame(f) + max(maxargs(f), max over calls c of f (args(c) + depth(callee(c))),
                              max over tail transfers t of f depth(target(t)))

(`maxargs`: the largest `args` of its calls; an interrupt can land
between the pushes and the `rcall`; a tail transfer, an `rjmp` out of the
part, runs the part it jumps to on this frame: a trap stub's jump to
`__trap`, which calls the `#[trap]` hook, docs/avr.md §7). For a recursive component `S` the
depth of each of its parts is

    Σ over g in S of N(g) × (frame(g) + maxargs(g))  +  max over calls c from S out of S of (args(c) + depth(callee(c)))

— each of the at most `N(g)` activations of `g` with its frame and the
arguments it pushes, then the deepest exit. ("depth × the cycle's
frames"; for `fib` with `max_depth = 10` that is `10 × frame(fib)` plus
what `fib` calls.)

**Entry points**: `main`, whose depth starts from the stack top, and
every part an interrupt enters: each `#[isr]` function and, when the
program binds a vector with `opt = speed | debug`, `__bad_interrupt`
(an enabled source without a handler; its frame is the 2 bytes the
interrupt pushes). AVR has one interrupt level (an ISR runs with `I`
clear, and nothing in it sets `I` before `reti`), so the worst case is
main at its deepest plus the deepest interrupt entry:

    bound = depth(main) + max over interrupt entries i of depth(i)    (the second term 0 when no vector is bound)

The report (test/stack/paths.mt):

    stack of main: 13 bytes
          0  main            no frame
          9  wide            5 stack arguments, 2 return address, 2 pushed
          2  leaf            2 return address
          2  __mul2          2 return address
    stack of __bad_interrupt (unused vectors): 2 bytes
          2  __bad_interrupt 2 interrupt return address
    stack of isr TIMER0_OVF (vector 5): 19 bytes
         17  tick            2 interrupt return address, 15 pushed
          2  bump            2 return address
    worst case 32 bytes: main 13 + isr TIMER0_OVF 19 (one interrupt level)
    stack from 0x025d down to 0x023d; statics end at 0x0063, 474 bytes spare

One block per entry point (main, then the interrupt entries in vector
order), with the path that reaches its depth: at each step the call with
the deepest `args + depth` (the first in address order on a tie), and
what each part adds: `N stack arguments` (pushed by its caller), `2
return address`, `P pushed`, `L locals`, or `no frame`; a part whose
deepest point is the arguments it pushes for a call says so. A recursive
component is one line, each function with `×N`, and the sum `N × bytes
+ …` (test/stack/recursive.mt):

         24  fact ×6         recursive: 6 × 4 bytes (each activation's frame and the stack arguments it pushes)

Recursive components that no deepest path goes through follow under
`recursion off the deepest paths`, so every bound that was multiplied
is shown.

**Checks.** The statics and the bound must fit below the stack top:
`bss end + bound ≤ stack top`, else an error (`the worst-case stack (N
bytes, mote stack) and the statics (M bytes) do not fit the K bytes of
SRAM below the reserved bytes`).

**The startup agrees.** The startup sets `SP` only when something uses
the stack (docs/avr.md §3). That decision and the bound say the same
thing: the startup sets `SP` exactly when `bound > locals(main)`, i.e.
when anything beyond main's own frame can be on the stack; the build
asserts it (a disagreement is a compiler bug).

**For the side table** (docs/avr.md §9) each part gets the deepest depth
of its body over every way it is reached — from main, and from an
interrupt landing at main's deepest point — `body(f) = max over callers
(body(caller) + args) + frame(f)`, walked callers first, and whether
every way reaches it at that one depth (`fixed`: the slots of its frame
are then at static addresses). A part in or below a recursive component
has no static depth (`STACK_NONE`); when main reaches one, no interrupt
entry has one either.

## 4. `mote timing`

The cycles of a part are the executed cycles from its first instruction
to the end of its `ret` (`reti`), everything it calls included: what the
simulator measures from the instruction after the `rcall` (for an ISR:
after the vector's `rjmp`) to the end of the return (§6). An ISR's
cycles leave out the 4 cycles of the interrupt response and the 2 of the
vector's `rjmp` (docs/sim.md §4); the report says them once.

The analysis, per part, callees first:

1. **Decode** the part's bytes into instructions and give each its
   successors, with the cycles of that way through it (`avr_cycles`):
   the next one; a branch's target (+1 cycle when taken); a skip's next
   (1 cycle) or the one after it (2, or 3 over a two-word instruction);
   an `rjmp`'s target (a tail transfer when outside the part); a `ret` or
   `reti` leaves the part (4). An `rcall` costs 3 plus the callee's
   cycles and continues after it — unless the callee **does not return**
   (no path in it reaches a return: the trap stubs, `-> never`
   functions), where the path ends. `break` ends a path too.
2. **Loops.** Back edges come from a depth-first walk; the natural
   loops (all back edges into one head form one loop) are summarised
   innermost first: a longest and a shortest path through the loop body
   (back edges removed, inner loops already summaries) give the cycles of
   one pass and of each way out. The pass count `B` (how often the back
   edges are taken) comes from the loop's record with the same head
   address (docs/avr.md §8): an IR loop's `trips` is how often its body
   runs, its header test once more, so `B = trips`; the backend's own
   loops test at the bottom, so `B = trips − 1`. A loop is **counted**
   when its record has a constant count and every way out is the count's
   test (an IR loop: an instruction of the header block; a backend loop:
   the backward branch); then leaving it costs `B × pass + exit`, in the
   best and the worst case. With an upper bound only (a record marked
   *at most*, or a counted loop with another way out, such as a `break`),
   the worst case is `B × longest pass + exit` and the best case leaves
   without a pass. With no count (`trips unknown`, or no record) the worst
   case is **unbounded** and the best case leaves without a pass.
3. **Paths.** The part's body, with its loops as summaries, is acyclic:
   the longest and the shortest path from the entry to a return are its
   **worst** and **best** cycles. A part whose graph has a cycle that is
   no natural loop (irreducible) is unbounded.
4. A recursive component is unbounded (and returns).

A part is **exact** when its best and worst cycles are equal: every way
through it takes the same time — straight-line code, counted loops,
branches that cost the same both ways, calls to exact parts. Otherwise
it is **data-dependent** (`best..worst`), **unbounded** (with the
reason: the first loop without a count, a call of an unbounded part, or
recursion), or **does not return**.

The report, one line per part in image order (the vector table left
out), then one line per ISR (test/stack/timing.mt, budget.mt):

    cycles on the attiny85 at 1000000 Hz, from a function's first instruction to its return
         best   worst  function
            -       -  __init               does not return
          691       -  main                 unbounded: calls twice, which is unbounded
            9       9  straight             exact
          130     130  counted              exact
            9      15  pick                 data-dependent
           10       -  spin                 unbounded: the loop at 0x01cc (bb1) has no constant trip count
    isr TIMER0_OVF tick: 59 cycles, exact; budget 40 cycles, not met (interrupt response and vector jump: 6 more)

`-` is unbounded (worst) or "does not return" (both). The reason of an
unbounded part is the first of its causes in address order.

`mote timing FN FILE` prints FN's line, then what its cycles are made
of (test/stack/timing_fn.mt): the code before its first block (`entry`:
the prologue), each block (`bbN`, byte range, the sum of its
instructions' base cycles), its loops (range, head block, the record's
trip count, the cycles of one pass and whether the loop is counted, at
most or unknown) and its calls (address, callee, `3 + ` the callee's
cycles):

    cycles on the attiny85 at 1000000 Hz, from a function's first instruction to its return
         best   worst  function
          174     174  scale                exact
      entry  0x0062..0x0070  13 cycles
      bb0    0x0070..0x0078  4 cycles
      bb1    0x0078..0x0080  4 cycles
      bb2    0x0080..0x0096  14 cycles
      bb3    0x0096..0x00a6  17 cycles
      loop  0x0078..0x0096 (bb1): 5 trips, 27 cycles a pass (counted)
      call  0x0086 halve: 3 + 9 cycles

FN is a part's name as `mote size` prints it (the first argument that
is not a `.mt` file); a function the middle end inlined everywhere has
no part (`mote size --why FN` says so) and is an error.

## 5. Budgets

`#[isr(V, budget = N.cycles())]` (also `N.ns()`, `.us()`, `.ms()`,
`.s()`: converted with the device clock, rounded down) is checked
against the ISR's worst case after every build:

    budget.mt:11:4: warning: the isr tick (TIMER0_OVF) takes 24 cycles, over its budget of 20 cycles

at the ISR's name (`test/stack/budget.mt`: `ticks.add(1)` on an
`Atomic<u16>` against a budget of 20 cycles); `takes up to 24 cycles`
when data-dependent; `has no bound on its cycles (…), so its budget of
… cycles cannot be checked` when unbounded. The
budget covers the ISR's code, from its first instruction to the end of
its `reti`, as `mote timing` counts it; the 6 cycles of the interrupt
response and the vector's `rjmp` come on top and are said in the
report. doc.pdf: "the compiler warns when an ISR
body exceeds its cycle budget": a warning, so the image is still made;
`--strict-timing` makes it an error. Any other budget expression is an
error (`the budget of an #[isr] is a constant number of cycles, as in
budget = 40.cycles()`).

## 6. Against the simulator

`mote sim FILE.mt` (docs/avr.md §11) checks the run against the build's
analysis, so every simulated program checks it (test/sim_corpus.sh runs
every program of the suite):

- the watermark (docs/sim.md §9.5) must not pass the bound: an error
  `the stack reached N bytes, more than the bound of M bytes that mote
  stack computed`;
- with `--profile` the simulator times every call (docs/sim.md §9.9);
  each part's measured cycles must lie in its `best..worst`, and an
  exact part's must equal it: an error `NAME took LO..HI cycles in the
  simulator, outside mote timing's BEST..WORST`. The report adds

      bound     stack 32 bytes (mote stack)
      timing    2 exact as computed, 0 differ; 3 data-dependent within their range, 0 outside

`test/sim_corpus.sh` runs every program of the suite with `--profile`,
adds up the `timing` lines and fails when any function differs or lies
outside its range (its last lines print the totals).

## 7. Limits

The analysis allocates its tables in the image's arena, sized by the
part count and each part's instruction count; it has no fixed table.
Graph walks use explicit stacks and queues. Cycle sums saturate at
`STACK_INF` (shown as `-`, unbounded).

## 8. Tests

`test/stack/` (its `mote.toml` sets `opt = "debug"`, so calls stay
calls): `paths.mt` (the path through stack arguments and a helper, an
ISR that calls a function on top of main; `paths.run.sim` runs it until
an interrupt lands at main's deepest point, and the watermark equals the
bound), `recursive.mt` (recursion accepted with the attribute, the bound
multiplied, for a self call and a mutual cycle; `.run.sim` checks the
watermark), `err_recursive.mt` and `err_mutual.mt` (recursion refused
without it), `timing.mt` (exact straight-line, counted and nested
loops, data-dependent branches, a skip and a multiply, `unbounded` for a
loop with a run-time trip count and for its caller; `timing.run.sim`:
the simulator measures every exact one equal), `timing_fn.mt` (`mote
timing FN`), `budget.mt` (the warning, a budget met given as a
duration), `budget_strict.mt` (the error with `--strict-timing`),
`err_budget.mt`, `err_stack_fit.mt`, `err_timing_fn.mt`.
`test/sim/profile.sim` is the profile of an image without records.

## 9. What doc.pdf's examples need from the backend

doc.pdf's ISRs carry budgets of 40 cycles (`ticks.add(1)` on an
`Atomic<u16>`) and 12 cycles (`changed.store(true)`). They take 24 and
11 (test/exec/budgets.mt, with `--strict-timing`): an ISR saves only what
its body uses (`SREG` only when a flag changes, `r1` only when read as
zero), an atomic on a static is `lds`/`sts`, and an atomic needs no
`cli` inside an ISR (docs/avr.md §5, §6.5). Task 15's backend took 59
and 45; test/stack/budget.mt now shows the warning with a budget of 20.
The micro executor's own handlers (`sbi GPIOR1, b ; reti`) take 6.
