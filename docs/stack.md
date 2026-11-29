# Stack and timing — the specification of `src/stack.c`

This file is the spec of the worst-case stack and cycle analysis (Phase
1, task 17): `gyr stack`, `gyr timing`, the checks they make on every
build (recursion without a bound, a stack that does not fit, an ISR over
its budget), and what `gyr sim` checks against them when it runs a
program it built. The code follows this file; when they disagree, the
code is wrong or this file is changed first, in the same commit.

doc.pdf: "gyr stack — worst-case call-stack depth per entry point
(main, each ISR, …) and the path that reaches it"; "gyr timing fn —
cycle estimate on the target core; exact on AVR"; "Recursion is
forbidden unless annotated `#[recursive(max_depth = N)]` …, so
worst-case depth stays exact"; "`budget` is checked by the cycle
estimator where exact timing holds: on AVR …"; "The compiler warns when
an ISR body exceeds its cycle budget"; "Interrupt priorities and nesting
(… AVR's single level) … are counted in the worst-case stack analysis".

The analysis reads only the backend's records (docs/avr.md §8,
docs/thumb.md §8) and the image's bytes: frames, calls and their stack
arguments, blocks, loops and their trip counts, decoded again with the
simulator's decoder and timed with its cycle table (`avr_decode` and
`avr_cycles`, docs/sim.md §10; `cm_decode` and `cm_cycles`, docs/sim_cm.md
§3), the one cycle table of each instruction set. It re-derives nothing
the backend decided. Each backend's records are first copied into one
neutral form (`struct stack_image` in `stack.h`: per part its kind,
address, size, frame — what its entry puts on the stack, what it pushes,
its locals —, calls, blocks, loop records and the data inside its bytes),
which everything below reads; §10 says what is the Thumb backend's own.

## 1. When it runs

`avr_build` runs it after the image is laid out (`stack_analyse`, in
`avr_link`, before the side table, which takes its stack pointers from
it: docs/avr.md §9), then makes the checks of §3 and §5. So every command that
builds — `gyr build`, `size`, `sim FILE.gyr`, `stack`, `timing` — makes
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

    error: recursion without a bound: fib calls fib; #[recursive(max_depth = N)] tells gyr stack how deep it goes

(`a calls b, which calls a` for a longer cycle). The image is not made.

The front end refuses the same cycles first, with the same words, where
it can see them (docs/calls.md §3): every cycle of direct calls and
method calls among functions a runtime entry point reaches, so `gyr
check` refuses `test/calls/err_recursion.gyr` and this pass never sees
those programs (`err_recursive.gyr` and `err_mutual.gyr` stop there now).
What only this pass sees is a cycle the front end cannot follow: one
that closes through a trait bound's method (static dispatch resolves it
at instantiation, task 12) or through code the compiler generates.

## 3. `gyr stack`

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
returns. An `icall` (only the cpu engine's `run_code` makes one, docs/avr.md
§6.10) counts 22 bytes below the part's frame while the routine runs: its
return address and the most the routine pushes (r2–r17 and Y); on Thumb a
`blx` counts the routine's 36 (r4–r11 and lr, §10), and so does the
`blx` of hal.cpu's `rom_call` (docs/thumb.md §6.14), whose boot ROM
function's own stack is not known to the analysis. A call that passes stack arguments has `args` bytes on the
stack below the caller's frame while the callee runs.

The **depth** of a part is the most stack it and everything it calls
can use, its own frame included:

    depth(f) = frame(f) + max(maxargs(f), max over calls c of f (args(c) + depth(callee(c))),
                              max over tail transfers t of f depth(target(t)))

(`maxargs`: the largest `args` of its calls; an interrupt can land
between the pushes and the `rcall`; a tail transfer, an `rjmp` out of the
part, runs the part it jumps to on this frame: a trap stub's jump to
`__trap`, which calls the `#[trap]` hook, docs/avr.md §7; but an `rjmp`
to address 0, `__reboot`'s jump into the bootloader, ends the path,
docs/hw.md §5). On an avr5 part `call` and `jmp` (docs/avr.md §6.3) are
calls and tail transfers as `rcall` and `rjmp` are, and the vector
table's `jmp`s name the interrupt entries. For a recursive component `S` the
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

Behind micronucleus (docs/hw.md §3) the PCINT0 handler (vector 2) is
reached through the bootloader's forwarder, which pushes `r28` and
`SREG` beside the return address and pops them before it jumps on: that
entry's depth is at least 4, and the report says so (`4  micronucleus's
PCINT0 forwarder: return address, r28 and SREG`). `gyr timing`'s line
for that ISR adds `micronucleus's forwarder: 21 more` to the 6 cycles of
the interrupt response.

The report (test/stack/paths.gyr):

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
+ …` (test/stack/recursive.gyr):

         24  fact ×6         recursive: 6 × 4 bytes (each activation's frame and the stack arguments it pushes)

Recursive components that no deepest path goes through follow under
`recursion off the deepest paths`, so every bound that was multiplied
is shown.

**Checks.** The statics and the bound must fit below the stack top:
`bss end + bound ≤ stack top`, else an error (`the worst-case stack (N
bytes, gyr stack) and the statics (M bytes) do not fit the K bytes of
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

## 4. `gyr timing`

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
out), then one line per ISR (test/stack/timing.gyr, budget.gyr):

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

`gyr timing FN FILE` prints FN's line, then what its cycles are made
of (test/stack/timing_fn.gyr): the code before its first block (`entry`:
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

FN is a part's name as `gyr size` prints it (the first argument that
is not a `.gyr` file); a function the middle end inlined everywhere has
no part (`gyr size --why FN` says so) and is an error.

## 5. Budgets

`#[isr(V, budget = N.cycles())]` (also `N.ns()`, `.us()`, `.ms()`,
`.s()`: converted with the device clock, rounded down) is checked
against the ISR's worst case after every build:

    budget.gyr:11:4: warning: the isr tick (TIMER0_OVF) takes 24 cycles, over its budget of 20 cycles

at the ISR's name (`test/stack/budget.gyr`: `ticks.add(1)` on an
`Atomic<u16>` against a budget of 20 cycles); `takes up to 24 cycles`
when data-dependent; `has no bound on its cycles (…), so its budget of
… cycles cannot be checked` when unbounded. The
budget covers the ISR's code, from its first instruction to the end of
its `reti`, as `gyr timing` counts it; the 6 cycles of the interrupt
response and the vector's `rjmp` come on top and are said in the
report. doc.pdf: "the compiler warns when an ISR
body exceeds its cycle budget": a warning, so the image is still made;
`--strict-timing` makes it an error. Any other budget expression is an
error (`the budget of an #[isr] is a constant number of cycles, as in
budget = 40.cycles()`).

## 6. Against the simulator

`gyr sim FILE.gyr` (docs/avr.md §11) checks the run against the build's
analysis, so every simulated program checks it (test/sim_corpus.sh runs
every program of the suite):

- the watermark (docs/sim.md §9.5) must not pass the bound: an error
  `the stack reached N bytes, more than the bound of M bytes that gyr
  stack computed` (the main stack's: the blob OS layer's threads run on
  stacks in the `[c] blob_heap`, whose sp the simulator keeps apart,
  docs/sim_cm.md §9.5);
- with `--profile` the simulator times every call (docs/sim.md §9.9);
  each part's measured cycles must lie in its `best..worst`, and an
  exact part's must equal it: an error `NAME took LO..HI cycles in the
  simulator, outside gyr timing's BEST..WORST`. The report adds

      bound     stack 32 bytes (gyr stack)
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

`test/stack/` (its `gyr.toml` sets `opt = "debug"`, so calls stay
calls): `paths.gyr` (the path through stack arguments and a helper, an
ISR that calls a function on top of main; `paths.run.sim` runs it until
an interrupt lands at main's deepest point, and the watermark equals the
bound), `recursive.gyr` (recursion accepted with the attribute, the bound
multiplied, for a self call and a mutual cycle; `.run.sim` checks the
watermark), `err_recursive.gyr` and `err_mutual.gyr` (recursion refused
without it), `timing.gyr` (exact straight-line, counted and nested
loops, data-dependent branches, a skip and a multiply, `unbounded` for a
loop with a run-time trip count and for its caller; `timing.run.sim`:
the simulator measures every exact one equal), `timing_fn.gyr` (`gyr
timing FN`), `budget.gyr` (the warning, a budget met given as a
duration), `budget_strict.gyr` (the error with `--strict-timing`),
`err_budget.gyr`, `err_stack_fit.gyr`, `err_timing_fn.gyr`.
`test/sim/profile.sim` is the profile of an image without records.

## 9. What doc.pdf's examples need from the backend

doc.pdf's ISRs carry budgets of 40 cycles (`ticks.add(1)` on an
`Atomic<u16>`) and 12 cycles (`changed.store(true)`). They take 24 and
11 (test/exec/budgets.gyr, with `--strict-timing`): an ISR saves only what
its body uses (`SREG` only when a flag changes, `r1` only when read as
zero), an atomic on a static is `lds`/`sts`, and an atomic needs no
`cli` inside an ISR (docs/avr.md §5, §6.5). Task 15's backend took 59
and 45; test/stack/budget.gyr now shows the warning with a budget of 20.
The micro executor's own handlers (`sbi GPIOR1, b ; reti`) take 6.

## 10. Thumb: the Cortex-M0+ of the RP2040 (and the M33, §10.1)

`thumb_build` runs the same analysis at the end of every Thumb build
(`stack_analyse_thumb`), so `gyr build`, `size`, `sim FILE.gyr`, `stack`,
`timing` and `test` for a Cortex-M part make the same checks, and the size
bar's stack field gives the bound (`stack 36 bytes from 0x20042000`;
before this, `n/a`). What differs from AVR:

- **Depths** are bytes below the stack top (`CORTEX.stacks[0]` less the
  reserved bytes, docs/thumb.md §7), which is the MSP the core loads from
  the vector table and the simulator's watermark is measured from
  (docs/sim_cm.md §9.5). A part's frame is `pushed + locals`: a `bl`
  leaves the return address in lr, which the prologue's push counts when
  it saves it. The stacked arguments of a call lie in the caller's
  outgoing area, part of its locals, so a call's `args` add nothing. An
  interrupt entry's frame adds the exception frame the core stacks, 32
  bytes, and the 4 bytes it may leave below it to realign it to 8 (every
  part a vector word leads to: each `#[isr]`, and `__bad_interrupt`,
  which NMI and HardFault always name): `36 exception frame (4 of them
  realignment)` in the path. A runtime part's or helper's frame is what
  its `push` puts on the stack (docs/thumb.md §8).
- **The main path** starts at the startup, `__reset` (no frame), which
  calls the start-up hook (`clock_init`) and falls into `fn main() ->
  never` (or, in an image for the simulator, calls a returning main): its
  depth is the most either can use, and the path printed follows it into
  main.
- **Interrupt levels.** Every configurable priority of an ARMv6-M part
  resets to 0, and interrupts of one priority do not preempt each other,
  so a program that sets no priority has one interrupt level, as on AVR:
  `bound = depth(main) + the deepest entry`. A program that stores to a
  priority register (`NVIC_IPR0..7`, `SHPR2`, `SHPR3` of the System
  Control Space) may nest them: at most one handler per priority level is
  active, so the bound adds the deepest entries of as many levels as the
  NVIC has (`1 << CORTEX.prio_bits`, four on the M0+): `worst case N
  bytes: main M + the 3 deepest interrupt entries K (the program sets
  priorities: up to 4 nested levels)` (test/thumb/stack/nested.gyr). The
  priorities the analysis knows, the priority executors', are §10.3's.
- **Decoding** follows docs/thumb.md: a literal pool is data, not
  decoded; a `bl` whose target is inside its own part is a far jump; `bx
  lr` and `pop {…, pc}` return; `bkpt` and `udf` end a path; a `blx`, a
  `bx` of another register, a `mov pc` or an `svc` is a transfer the
  analysis cannot follow (unbounded). A trap stub's `bl` is a call
  (docs/thumb.md §8) of a part that does not return.
- **Cycles** are the Cortex-M0+'s (docs/sim_cm.md §3): `cm_cycles` of each
  instruction, a taken conditional branch one more, from zero-wait memory
  with 2-cycle loads and stores, **as from SRAM**. Code runs from the XIP
  flash behind its cache, whose first fetch of each 8-byte line costs a
  miss (48 cycles, the manifest's `MEMORY`), so a number of `gyr timing`
  is exact as from SRAM and a lower bound from flash: §10.2 turns this
  into "exact" for code in SRAM (`#[ram]`) and "bounded (XIP miss cost
  N)" for the rest.
- **ISRs.** The cycles of a handler run from its first instruction to the
  end of the `bx lr` (or `pop {…, pc}`) that returns; the exception's
  entry (15 cycles) and return (15) come on top: `(exception entry and
  return: 30 more)`. A budget is checked against the worst case of
  §10.2 (with the XIP miss cost unless the handler runs wholly from
  SRAM); `--strict-timing` makes a miss an error, as on AVR, and refuses
  a budget on a handler that is not wholly in SRAM (§10.2).
- **Against the simulator**: `gyr sim FILE.gyr --target PART` checks the
  watermark of core 0 against the bound, and with `--profile` each part's
  measured cycles (docs/sim_cm.md §9.9: as from SRAM, the memory's extra
  cycles left out) against its best..worst, and with the cache's misses
  against its bound (§10.2); `test/thumb_corpus.sh` runs
  every program of the suite so and adds up the `timing` and `xip` lines
  (its last lines print the totals; any difference fails).

Tests: `test/thumb/stack/` (its `gyr.toml`: the RP2040, `opt =
"debug"`): `paths.gyr` (a stacked argument in main's outgoing area, an
ISR's exception frame, one level; `paths.run.sim` with `--profile`),
`recursive.gyr` (the bound multiplied; `.run.sim` checks the watermark),
`timing.gyr` (exact, counted, data-dependent and unbounded functions;
`timing.run.sim` measures every exact one equal), `timing_fn.gyr` (`gyr
timing FN` with its XIP lines), `budget.gyr` (a handler in flash over its
budget by its bound, one in SRAM within it), `budget_strict.gyr` (both in
SRAM, one over: the error), `nested.gyr` (priorities: the levels added up).

### 10.1 ARMv8-M Main: the Cortex-M33 of the RP2350

The same analysis runs for an ARMv8-M Main image (task 27), with these
differences:

- **Decoding** follows the Thumb-2 forms of docs/thumb.md §6.10: `cbz`,
  `cbnz` and `b<c>.w` are conditional branches (taken: one cycle more,
  docs/sim_cm.md §3.2), `b.w` a jump; `tbb`/`tbh` and a load of the pc
  (`ldr.w pc`, `ldm` with pc) are transfers the analysis cannot follow
  (the backend emits none). An instruction an IT block covers takes 1
  cycle when its condition fails and its own cycles when it holds, so its
  edge is the range `1..cycles`; a branch inside one is conditional.
- **Cycles** are the M33's table (docs/sim_cm.md §3.2). `sdiv`/`udiv`
  are data-dependent: `cm_cycles` gives the least (2) and `cm_cycles_max`
  the most (11), the edge their range, so a function that divides is
  "best..worst" and `gyr sim --profile` checks the run within it. A
  load or store the backend made at an address that may be unaligned (a
  `wire` struct's field, docs/thumb.md §6.2; the image's
  `thumb_fn.unal`, ascending) takes one cycle more when it is (the
  simulator's byte-by-byte access, docs/sim_cm.md §3.1): its edge is
  `cycles..cycles + 1`.
- **ISRs**: the exception's entry (12 cycles) and return (10) are the
  M33's, `(exception entry and return: 22 more)`; in an image that uses
  the FPU the lazy save of an interrupted FP context, 17 cycles, may come
  at the handler's first FP instruction: `; the lazy save of an FP
  context: 17 more`.
- **Depths**: in an image that uses the FPU an interrupt's exception
  frame is the extended one, 104 bytes (`108 exception frame (4 of them
  realignment)` in the path), which the core reserves on every entry
  that interrupts an FP context, lazily or not (docs/thumb.md §4).

`test/thumb_corpus.sh GYR ROOT rp2350` runs the suite's programs on the
RP2350 with `--profile`: 274 exact functions measured equal to `gyr
timing`, 900 data-dependent ones within their range, none outside.

### 10.2 Code in SRAM and the XIP cache (task 28)

The plan: "gyr timing reports "exact" for SRAM-resident code and
"bounded (XIP miss cost N)" otherwise, and --strict-timing refuses an ISR
with a budget that is not in RAM." The cache of the region the code runs
from is the manifest's (`MEMORY`: `miss` M cycles for the first access
to each `line` of L bytes since reset, 48 and 8 on both RP2 parts;
docs/sim_cm.md §6); a part whose code region has no miss cost has none of
this, and its report is §10's.

**Lines.** Each part counts the L-byte lines of XIP flash it reads:
those its bytes span when it is in flash (0 in SRAM, docs/thumb.md §15),
and those of the flash data its literal pools name (`stack_fn.data_lines`):
each flash constant (and the `.data` and `.ramtext` images, which only the
startup reads) an address in its pools falls in, once. An instance with a
reference into flash (`total[flash]`, a space-generic parameter in flash,
or on a part that reads flash with RAM's loads an instance that absorbed
one in flash, `IRF_FLASHREF`, docs/passes.md §3)
may read any flash constant through it: it counts the lines of all of
them. `stack_part.lines` adds up the lines of the part and of every part
it calls or goes on in, each once along the walk (a callee shared by two
callers counts in both: an upper bound), leaving out the parts that do
not return (a trap stub: the path ends there, none of its cycles count).
The model's cache never drops a line, so `lines` bounds the misses one
run of the part can take.

**Classes.** A part whose `lines` is 0 is **resident** (`stack_part.
resident`): it and everything it calls run from SRAM and read no flash
constant, so its cycles as from SRAM are what it takes: "exact", or
"data-dependent" (best..worst), as in §4. Any other part with a bound is
**bounded**: its XIP miss cost N = lines × M (`stack_part.xip`); its best
case is its best as from SRAM (every line cached), its worst case
`worst + N`. The report:

    cycles on the rp2040 at 125000000 Hz, from a function's first instruction to its return
    code in SRAM (#[ram]) takes these cycles; from XIP flash each 8-byte line it reads costs a miss of 48 cycles the first time, so its worst case is bounded (gyr timing FN: how many lines)
         best   worst  function
          156     156  checksum             exact
          309     341  share                data-dependent
           64     256  mixed                bounded (XIP miss cost 192: 4 lines; it calls plain, which runs from XIP flash)
           10      58  lookup               bounded (XIP miss cost 48: 1 line; it reads the flash constant TABLE)
           48     240  plain                bounded (XIP miss cost 192: 4 lines)

A part in SRAM that is not resident says why (`stack_part.xip_why`): the
flash constant it reads, or its first call or tail transfer to a part
that is not resident (`it calls F, which runs from XIP flash` / `which is
bounded`). Unbounded and "does not return" are §4's. `gyr timing FN`
ends with `sram  it and all it calls run from SRAM and read no flash
constant: exact as computed, no XIP misses`, or with the `xip` line
(`L lines of 8 bytes with what it calls[ and the flash constants it
reads]: up to N more cycles from XIP flash, a miss of 48 each[; why]`);
a far call's line is `call  0x… F: far, 2 + …` (its `blx`; the 7 cycles
that load ip are the caller's). The analysis follows a far call (a `blx`
at an address the records list as a call) and a trap stub copy's far
jump (`ldr rN, =target+1 ; bx rN`: a jump to target) between flash and
SRAM.

**The ISR rule.** `#[ram]` alone places code in SRAM: an ISR with a
budget is not moved there by the compiler, because SRAM is the scarcer
of the two and the concept shows the attribute written (`#[ram] //
placed in SRAM, so the budget is exact even on an XIP part`; "On an
XIP-with-cache part without #[ram] the estimate is a bound and the
compiler says so"). So the plan's "every ISR with a budget is placed in
a .ramtext section" holds under `--strict-timing`, which requires it:

- the budget is checked against the worst case of the class: exact or
  data-dependent for a resident handler, `worst + N` for a bounded one
  (`warning: the isr alarm (TIMER_IRQ_0) takes up to 261 cycles with the
  misses of XIP flash, over its budget of 10 cycles`), and the ISR line
  says which (`isr TIMER_IRQ_0 alarm: up to 261 cycles, bounded (XIP miss
  cost 240: 5 lines); budget 10 cycles, not met`);
- with `--strict-timing` an ISR with a budget that is not resident is an
  error, whatever its bound, at its name:

      error: the isr alarm (TIMER_IRQ_0) has a budget of 40 cycles, but it runs from XIP flash, so its cycles are only bounded (up to 318 with the misses of XIP flash); mark it #[ram] to place it in SRAM, where its cycles are exact

  (`but it calls F, which runs from XIP flash` / `but it reads the flash
  constant T`, then `with --strict-timing what it runs must be in SRAM, as
  #[ram] places it`, for a `#[ram]` handler that is not resident); over
  its budget stays the error of §5.

The peripheral blocks' wait states (docs/sim_rp2.md: an APB register
costs one more) are in neither number: "exact" is exact for the code and
SRAM, and a store to a register costs what its block says on top, as
before.

**Against the simulator.** The profile also takes each call's misses
(docs/sim_cm.md §9.9), and `gyr sim FILE.gyr --profile` checks them: a
bounded part's most cycles with its misses must not pass `worst + N`
(`error: F took up to C cycles with the XIP misses in the simulator, more
than gyr timing's bound of B`), a resident part must take no miss
(`error: F took M cycles of XIP misses in the simulator, but gyr timing
has it wholly in SRAM`). With `--xip` it prints the count:

    xip       4 bounded within worst + XIP miss cost, 0 over; 4 in SRAM without a miss, 0 with one

`test/thumb_corpus.sh` runs every program with `--profile --xip`, the
cache on: 599 functions in flash within their bound and 13 resident
without a miss on the RP2040, 557 and 12 on the RP2350, none over.

Tests (`test/thumb/ram/`): `exact.gyr` (exact, data-dependent and
bounded parts, the reasons) and `exact.run.sim` (with `--profile --xip`:
the resident ones measured equal, `checksum` 156 cycles with eight calls
of `fold`, 8 each; the bounded ones within their bound), `exact_rp2350.gyr`
and `exact_rp2350.run.sim` (the Cortex-M33: 148 and 7); `flashref.gyr`
and its run (a reference into flash: all flash constants counted, and
the run takes TABLE's misses within the bound); `budget.gyr` and
`budget_rp2350.gyr` (a `#[ram]` handler with a budget under
`--strict-timing`: exact, met) with their runs (each interrupt measured
equal, no miss); `err_budget_xip.gyr` (the refusal); test/thumb/stack's
`budget.gyr` and `budget_strict.gyr`; `test/rp2040/tier0.gyr` (doc.pdf's
Tier 0 handler, now `#[ram]`).

### 10.3 NVIC priorities: the priority executors (task 35)

doc.pdf: "each level's stack adds to the worst-case analysis because
they nest". A program with priority executors (docs/exec.md §15) has
interrupt entries at priorities the analysis knows: every device
interrupt and `__bad_interrupt` at the reset's 0, and each executor's
handler (`run_high`, `run_mid`: `ir_func.exec`) at the priority the
manifest's EXECUTORS gives it (docs/manifest.md §21; `stack_fn.prio`).
Entries of one priority do not preempt each other, and an entry is
preempted only by entries of a higher priority (a lower number), at most
one per priority, so the worst case per entry point is its own depth plus
the deepest entry of every priority above it, and the bound is main's
plus the deepest entry of each priority:

    bound = depth(main) + Σ over priorities p of max over entries i at p of depth(i)

An executor's handler is an entry like an ISR: its depth is its
exception frame (36, or 108 in an FPU image), its own frame and the
deepest task poll of its level, which is the executor's poll frame. The
words the startup writes for the executors (`SHPR3`, `NVIC_IPRn`, the
exact address and value `levels_start` stores) are not priority writes
of the program; any other store to `NVIC_IPR0..123`, `SHPR2` or `SHPR3`
makes the analysis fall back to the sum of §10 over all entries, as
before. Without executors nothing changes (one level). `gyr stack`
prints one block per entry (an executor's as `stack of executor high
(PENDSV, vector 13)`), then the priorities, the most urgent first, each
with its deepest entry and what it has on top of it
(test/exec/prio/nest/nest.gyr):

    priorities (NVIC), the most urgent first: an entry is preempted only by those above it
      0x00    isr TIMER_IRQ_3                      52 bytes,   52 with those above
      0x40    executor high (PENDSV)               88 bytes,  140 with those above
      0x80    executor mid (SPARE_IRQ_0)          132 bytes,  272 with those above
      thread  main                                104 bytes,  376 with those above
    worst case 376 bytes: main 104 + executor mid (SPARE_IRQ_0) 132 + executor high (PENDSV) 88 + isr TIMER_IRQ_3 52 (3 priorities nested)

Against the simulator: nest.gyr makes the worst nesting itself (each
level, at its deepest point, wakes the next: thread mode the mid task,
the mid task the high one, the high task pends TIMER_IRQ_3), and the
watermark, 368 bytes on the RP2040 and the RP2350, lies 8 bytes below
the bound — the realignment the analysis counts for each frame and the
run did not need (test/exec/prio/run.sh asserts at most 8 below);
`test/thumb_corpus.sh` compares every priority program's watermark with
its bound. In an FPU image `__bad_interrupt`'s frame is the extended one
too (108).

**Timing.** A loop entered in its middle (a task's poll resumes into its
loop) is no natural loop: a body that would hold the part's entry under
another head makes the part "unbounded: its control flow has a cycle
that is not a loop" instead of a best case that skips the paths around
the loop (nest.gyr's polls under opt = "debug" found it: an IDLE slot's
poll took 18 cycles, under the 40 the summary claimed).

### 10.4 Core blocks (task 36)

With core blocks (docs/cores.md §8) each core has a stack of its own:
core N's from `CORTEX.stacks[N]`, entered at its entry part `__coreN`
(`stack_image.core_part`, `core_top`), whose body starts at depth 0 of
that stack. The analysis gives each core its worst case
(`stack_info.core_depth[N]`, the entry part's depth; core 0's is `bound`)
and its floor (`core_floor`: the next core's top below it, else the end of
the statics). `gyr stack` prints, after main's paths and the interrupt
entries, `stack of core N: D bytes` with its deepest path, and then one
line per core in place of the `stack from … spare` line:

    core 0: 100 bytes, stack from 0x20041ff8 down to 0x20041f94; the next core's stack at 0x20041000, 3988 bytes spare
    core 1: 240 bytes, stack from 0x20041000 down to 0x20040f10; statics end at 0x2000003c, 265920 bytes spare

A worst case below its floor is an error (`the worst-case stack of core 0
(N bytes, gyr stack) does not fit its B bytes from T down to the next
core's stack at F`; for core N above the statics, `… does not fit above
the statics, which end at E`).

**Each core's interrupts.** An interrupt entry is the program's whose
handler it is (`ir_func.core`): the NVIC analysis of §10 and §10.3 runs
once per core over its own entries (`isr_sum`), core 0's on top of main,
core N's on top of its entry part, so `core_depth[N]` adds core N's
(`core_isr[N]`, `core_isr_levels[N]`). A part of no program
(`__bad_interrupt`) counts for core 0, and for core N when it takes
interrupts of its own. A vector word that leads to a dispatch stub
(docs/thumb.md §16.2) gives the handlers the stub jumps to, each an entry
of its core. The report tags another core's entries (`stack of isr
IO_IRQ_BANK0 (vector 36, core 1): 52 bytes`, `stack of executor high
(PENDSV, vector 13, core 1)`) and adds a line after core N's path when it
has any:

    worst case of core 1 52 bytes: core 1 0 + its interrupt entries 52 (1 level)
`gyr sim PROG.gyr` compares each core's watermark with its bound
(docs/cores.md §8). Tests: test/cores/stack.gyr, test/cores/run.sh.

### 10.5 Guards (Phase 3, task 66)

With `[security] mpu = "guard"` (docs/security.md §5) each core's floor
is its **limit**, the end of the guard under its stack
(`stack_image.limit[N]`, from the image's region table): the lines say
`its guard ends at L` in place of `statics end at` or `the next core's
stack at`, and a worst case below it is an error (`the worst-case stack
(N bytes, gyr stack) does not fit the B bytes from T down to its guard
at L`; with core blocks `… down to its guard at L`). `__mpu` is a leaf of
the startup, `__guard` an exception entry like `__bad_interrupt` (its
frame, 36 bytes, and the `#[trap]` hook it calls, counted on top of the
worst case). Test: test/security/stack.gyr.

## 11. The cpu engine's contract (`stack_code_path`)

The cpu engine's routine is data of a flash constant, not a part, and
the call that runs it is opaque to the timing of §4. Its timing is its
**contract** (docs/program.md §17.3), which `src/contract.c` checks after
the engine lowers a body with `stack_code_path`: the cycles of a list of
halfword ranges run in order through the routine, decoded and timed with
the instruction set's own table (`avr_decode`/`avr_cycles`,
`cm_decode`/`cm_cycles`, the one table of each instruction set, §4). A
range's last instruction is a branch taken when the next range starts
elsewhere, or when the path says so (a loop pass's jump back); a skip is
counted not taken (the engine only skips one-cycle, one-word
instructions, so both ways take 2); the engine's delay loops (`ldi rX, k
; dec rX ; brne .-4`, `movs rX, #k ; subs rX, #1 ; bne .-2`) count 3k
cycles; on Thumb a load or store through r1 (the SIO, the engine's
convention) costs the SIO block's cost (BLOCKS, 1 on both RP2 parts) and
every other the table's 2 (SRAM). The contract names the core (its `isa`:
1 the Cortex-M0+, 2 the Cortex-M33, from the manifest's arch): the
routine is decoded and timed as that core's, and an instruction only
ARMv8-M Main has, or none, is refused on the M0+ (`test/program/cpu/
rp2350/timing.gyr` counts the RP2350's at 150 MHz). Each event's and pass's count must equal the
contract's: a difference is an error at the statement. `gyr timing`
(without FN) prints each loaded program's contract after its table, the
contract's cycles and the counted ones (`test/program/cpu/m328p/
timing.gyr`). Then the mode and why (`a burst: shortest gap …` or `isr mode:
…`), and for a program in isr mode its jitter: the longest interrupt of
the image other than the engine's own handlers, which delays a step by
its length, against the allowance in the isr minimum
(`test/program/cpu/isr/timing.gyr`, docs/program.md §17.11.4).

Against the simulator, the call that runs the routine is followed like
any call (docs/sim_cm.md §9.9, docs/sim.md §9.9): its cycles are its
caller's too, and the caller, opaque to §4 here, is "unbounded", so
`gyr sim --profile` checks it against its best case only; on Thumb the
routine's own line (`(code in data: the cpu engine's routine)`) has no
analysis to meet, its steps being the contract's. `test/program/cpu/isr.sh`
runs the profile on the ATmega328P, the RP2040 and the RP2350.

## 12. RV32 (Phase 3 task 48)

`rv32_build` runs the same analysis (`stack_analyse_thumb`, which reads
the image record's `rv` and makes `stack_image.isa` `STACK_RV32`), so
`gyr build`, `size`, `sim FILE.gyr`, `stack`, `timing` and `test` for a
RISC-V part make the same checks as for Thumb (§10). What differs:

- **Decoding**: the simulator's `rv_decode` and its cycle table
  (`rv_cycles`, `rv_cycles_max`, `RISCV.timing`, docs/sim_rv32.md §3.3).
  `jal ra` to another part is a call, to a place in its own part a far
  jump; `jal zero` a jump; `jalr zero, ra, 0` and `mret` a return; a
  recorded `auipc ra ; jalr ra` (a far call, docs/rv32.md §6.3) a call;
  any other `jalr` is opaque ("an indirect call (jalr)": the trap entry's
  jump table); `ebreak`, `ecall` stop the path; a divide costs from its
  least to its most cycles.
- **Hazard3's dynamic costs** are ranges, so that every count the
  simulator can measure lies inside: a forward branch costs 1 not taken
  and 2 taken (it is never predicted taken); a backward branch 1..2 either
  way (the predictor remembers the last taken backward branch); a jump or
  a taken branch to a 32-bit instruction at 4n + 2 one more; a return or
  `mret` 2..3 (its target's alignment is the caller's). The load-use
  bubble and the bubble between two exclusive accesses are costs of the
  way from the load to the next instruction in the part, which is the only
  way the bubble can follow it. A function with a return is therefore
  "data-dependent within its range", not exact, on Hazard3; the C3's
  table has no predictor and no bubbles (a taken branch 2 more).
- **Interrupts**: there is no vector table part; each `#[isr]` function is
  an entry (called from the trap entry's jump table), its frame the bytes
  `__irq` stacks (80, or 48 on RV32E: `N trap entry frame` in the path).
  Handlers run with interrupts masked, so the bound adds the deepest one
  to main's. The trap entry itself (`__irq`) is unbounded in time: its
  jump through the table is opaque. A budget's line adds the trap's entry
  (`rv_trap_cycles`: 3 on Hazard3, 4 on the C3).
- **The XIP bound** (§10.2): the flash constants a part reads are found
  from each `auipc` and the `addi` or load after it.
- **An `lr.w`/`sc.w` loop** (docs/rv32.md §6.5) is counted as one pass:
  `sc.w` fails only when a trap came between the two (`mret` drops the
  reservation) on these single-core parts, and then the pass runs again,
  which the bound does not cover.
- **Against the simulator** (§6, docs/sim_rv32.md §9.9): `--profile` on an
  RV32 core times every `jal`/`jalr` that links to the `jalr zero` that
  returns to it, and a trap to its `mret`, with the regions' wait states
  and cache misses left out, as on Thumb.

## 13. C calls (task 52)

A call of an extern "C" function goes through its call stub (`THF_CCALL`,
docs/thumb.md §17), a part of kind `STK_CCALL` whose `blx` is the C code.
The analysis does not decode C (it is not Gyr's, and need not be
decodable), so it assumes the C code uses at most the stub's `c_bound`
bytes of stack: the extern function's `#[stack_bound(N)]`, else `[c]
stack_bound`, else 2 KB on a part (docs/cabi.md §7). And the C code may
call any `#[c_callback]` fn of the program on top of its own frames: the
stub has a call to each callback, with the bound as the bytes below it,
so its depth is its frame + the bound + the deepest callback's depth (a
callback that makes the C call again is recursion, and needs
`#[recursive]` as any: every part of the cycle, the stub included, which
takes the bound of its extern declaration's `#[recursive(max_depth = N)]`,
docs/cabi.md §7). An exported function (`pub extern "C" fn`,
docs/export.md §1) counts as a callback in an image; in a library
(`gyr build --lib`) it does not: there the exports are C's entry
points, and C calling one back from inside a C call is beyond the bound
(docs/thumb.md §18). `gyr stack` prints the bound as a line of its
own in the path, `(C)`, then the callback the deepest path takes:

```
     20  crc32           16 pushed, 4 locals
   1024  (C)             the C function's stack bound (#[stack_bound] or [c] stack_bound)
     12  mix             12 pushed
```

For `gyr timing` the `blx` is opaque: the stub and every function that
calls it are unbounded (`a C function at ADDR, which the analysis cannot
follow`). `test/link/size/stack.gyr` is the golden.

On RV32 the stub is a tail jump (docs/rv32.md §14): no frame, and its
`jalr zero, 0(t0)` is what pushes the bound and is opaque; being the
part's last instruction, the walk ends there (an opaque instruction at a
part's end goes nowhere further, rather than into the next part). An
`auipc rX ; addi rX, rX, lo ; jalr zero, 0(rX)` elsewhere (a library's
`__trap_hook`, docs/rv32.md §15) is a tail jump to its target, which the
analysis follows. `test/link/rv32size/stack.gyr` is the golden.
