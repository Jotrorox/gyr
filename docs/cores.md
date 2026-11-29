# Core blocks as separate programs — the specification of `src/cores.c`, of the statics rule in `src/calls.c` (§7 there), of `ir_link`, and of `std/sync`

Phase 2, task 36. doc.pdf, "Cores and threads: separate programs, flat
messages": "A core N block and a #[thread] function are the same thing
at different tiers: an entry point compiled as its own program, with its
own data stacks and its own executor. Statics follow one rule: a static
belongs to the program that touches it, and a plain static reachable
from two programs is a compile error. The one exception is the family of
shared sync types — Spsc, Channel and Watch — which may be static and
reachable from several programs … A shared static lives in a region
every program that touches it can reach, named with in lp_ram or chosen
by the compiler from the manifest, and the build is refused when no such
region exists. Everything else crosses through those queues, and what
crosses must be flat: no references at any depth, which the compiler
checks."

| piece | where | what |
|---|---|---|
| the blocks (the item form: `src/parse.c`, `src/print.c`), shared statics, flatness, the FIFOs' users, `--cores`, each program's executor (`cores_exec`) | `src/cores.c` | §1, §2, §3, §4, §5, §7 |
| the statics rule | `src/calls.c` (docs/calls.md §7) | §3 |
| a program per core, its executor and interrupts | `src/opt.c` (`pass_reach`), `src/driver.c` (`pipeline`), `ir_link` and `ir_merge_copies` in `src/ir.c`, `hal.cpu.core_number()` in `src/ir_lower.c` | §2 |
| startup, launch, entry parts, dispatch stubs | `src/thumb_rt.c`, `src/thumb.c` (docs/thumb.md §16) | §2, §6 |
| per-core stack, size, side table, tasks, events | `src/stack.c`, `src/thumb_out.c`, `src/driver.c`, `src/async.c`, `src/events.c` | §8 |
| `Spsc<T, N>`, `Channel<T, N>`, `Watch<T>` | `std/sync/sync.arm.gyr`, `std/sync/wake/wake.arm.gyr` | §4, §4a, §5 |
| the start method, the FIFO's interrupt, `CORE_VECTORS`, `CORE_NUMBER`, the per-core hooks | the RP2040's and RP2350's manifests | §2, §6, docs/manifest.md §22, §23 |
| a thread per core | `src/gdbstub.c` | §8, docs/debug.md §9.1 |
| a core another core loads: its image, `core.NAME`, `core.NAME.start()` | `src/loaded.c`, `src/resolve.c`, `src/ir_lower.c`, `rv32_build_view` | §11 |

## 1. The block

    core 1 {
        let strip = ws2812.load(data = GPIO16).start()
        loop { strip.tx.push(frames.pop().block()).block() }
    }

`core NAME { statements }` at the top level of the root module is core
NAME's program: the statements are its entry, run from the top when the
core starts, as a function body (locals, `const`, local `static`s, which
are its own). The parser makes it an `N_FN` with `op` `TOK_KW_CORE`, `aux`
the name token and the name `core.NAME` (no identifier can name it); the
printer and `gyr fmt` print it back as written. It has no parameters and
gives nothing back: should the statements end, the core sleeps (§6). It
calls the functions of the program like any code; what it reaches is its
program (§2).

**The item form: a core with an executor of its own.** doc.pdf's ESP32-C6
example puts `async fn main()` inside `core lp { … }`: a core that runs an
executor of its own. A block whose first token is an item keyword holds
items, and they are its program's `async fn main()` and the `#[isr]` fns
its core takes:

    core 1 {
        #[isr(IO_IRQ_BANK0)]
        fn edge1() { … }

        async fn main() -> never {
            let led = gpio.pin(GPIO2).output()
            loop {
                led.toggle()
                await timer.after(100.us())
            }
        }
    }

The parser makes the block the program's main: the `N_FN` `core.N` is
async, its body and result type (nothing or `never`) are main's, and
`toks` holds a copy of main's first token (where main stands among the
items, and what tells the printer the form). Each `#[isr]` fn goes to the
file after the block as an `N_FN` named `core.N.NAME`, which no
identifier can name (`cores_item_core` gives its core); the printer and
`gyr fmt` print those inside the block again, in the source's order. The
statement form, with no async in it, is what it was: no executor, and
the same image byte for byte. Errors (the parser's, at the item):

| error | when |
|---|---|
| `core 1 { … } holds its async fn main and the #[isr] fns its core takes; everything else goes at the top level, where every program reaches it (docs/cores.md §1)` | another item: a plain `fn`, a static, a struct, a `use` |
| `a core block's program starts at async fn main(), with no parameters or attributes, giving nothing or never: …` | `fn main`, parameters, a result, attributes |
| `a core block has one async fn main, where its program starts` | a second main |
| `core 1 { … } with items starts its program at async fn main(), and has none` | |
| `a core block holds at most 16 #[isr] fns` | |

Helpers, tasks (`spawn worker()` from core 1's main starts core 1's
instance of `worker`), types and statics are written at the top level:
each program compiles what it reaches (§2).

**Against the part** (`find_blocks`, run by `cores_check` after the
manifest pass), each an error at the block's name:

| error | when |
|---|---|
| `core 1 { … } needs a part with more than one core, and the atmega328p has one (CAPS.cores = 1)` | `CAPS.cores` < 2 |
| `core lp: the rp2040's cores are numbered, 0 to 1 (CAPS.cores = 2)` | a name that is no number on a part whose cores are numbered |
| `core 1: the esp32c6's cores are named, hp and lp (its manifest's CORES)` | a number, or a name that is no core's, on a part that names its cores |
| `core 0 runs the program outside every core block (fn main); a core block names another core` | `core 0` |
| `there is no core 2: the rp2040 has 2 cores (CAPS.cores), numbered 0 to 1` | N ≥ `CAPS.cores` (or ≥ 4) |
| `core 1 has two blocks; a core runs one program, its block's statements` | a second block, with a note at the first |
| `the P's manifest gives core 1 no stack (CORTEX.stacks, …)` / `… no start method (CORTEX.launch, …)` | |
| `the P's manifest has no fn core_launch(vectors: u32, sp: u32, entry: u32), the start method (sio-fifo) …` | §6 |
| `core 1 { … } is in module M; a core block is an item of the program's root module` | |
| `a core block takes no attributes and is not pub` | |
| `gyr test runs one program, core 0's: a test file has no core block …` | a test image (§9) |

The blocks found are `program.cores[N]` (`ncores`).

**A part that names its cores** (CORES, docs/manifest.md §25: the
ESP32-C6's `hp` and `lp`) has its blocks named by them: `core lp { … }`
is core 1's, the index of `lp` in CORES; `core hp`, the first core's, is
the `core 0` error with its name, and a number is refused. The driver
reads the names from the manifest's tree before anything is resolved
(`device_core_names`) and gives them to `cores_set_names`; from then on
`cores_number("lp")` is 1 wherever a block's name is read (`find_blocks`,
`cores_item_core`, `has_async_main`, gyr.toml's `[core.lp]`). The item
form's handlers are `core.lp.NAME`.

## 2. A program per core

Core 0's program is what `fn main` (and every ISR, trap hook and thread)
reaches, as before; core N's is what its block reaches. They are lowered
and optimised apart: `pipeline` in `src/driver.c` runs every IR stage
once per program (`ir_program.core` = N), `pass_reach` rooting core N's
at its block (the statement form: the function flagged `IRF_CORE`,
`ir_func.core` N) and its `#[isr]` fns, and core 0's at main as before
plus the manifest's start method (`IRF_LAUNCH`, §6) when there are
blocks. So each has its own reachability, its own monomorphic instances,
its own inlining and its own constant folding.

**Each program's executor.** What the passes read of the executor while
a program's stages run is that program's (`cores_exec`): core 0 runs one
with `async fn main`, core N with its block's item form (§1). Core 0's
is the executor `[std] exec` picks for the image (docs/exec.md §14.1);
core N's is that one too unless the project says otherwise, **core by
core**:

    [std]
    exec = "full"

    [core.1]
    exec = "micro"

`[core.N] exec = "full"` or `"micro"` in gyr.toml (N from 1 to 3), or
`--exec N=full|micro` on the command line, which wins, as `--exec` wins
over `[std] exec`. On a part that names its cores the name stands for N:
`[core.lp] exec`, `--exec lp=micro` (an error for a name the part does
not give a core, `--exec zz=…: the part names no such core …`, and for
the first core's, `--exec hp=…: that is core 0, whose executor --exec
full|micro picks`). With neither, a core whose manifest section states an
executor (`Core.exec`, docs/manifest.md §25: the C6's LP core,
`Exec.Micro`) runs that one; else the image's. So a small core beside a main one runs the micro
executor while core 0 runs the full one (doc.pdf's LP core, "Tier 0,
micro executor"), or the other way round. The driver reads the keys
early (`ct_toml_exec(p, N)`), sets `program.exec_full` and
`program.core_full[N]`, and loads the module of every executor some
program with an async main runs (`program.exec_loaded`): `exec.full`,
`exec.micro` or both. Both are one set of files over the same HAL, whose
`if event.exec_full()` folds per program, so each program gets the IR its
executor alone would give it: `pass_reach` starts `exec.micro.run` in one
and `exec.full.run` in the other, async lowering makes slots for one and
wakers for the other, and the micro one's tick and the full one's clock
are each its own core's alarm (`CORE_VECTORS`). `sync.Spsc`, `Channel`
and `Watch` between the two wake either kind (`sync.wake`, §5). Each
program has the priority levels of the tasks it spawns
(`program.core_levels`, from the call graph in calls.c). So in a program
without one, `event.exec_full()`, `prio()` and `executor()` fold to false
and `.block()` needs no executor event (§5), as before; in one with,
async lowering makes that program's executor instances (docs/async.md
§12, docs/exec.md §15.10): its own ready masks (`@exec.ready`,
`.high`, `.mid`), waker numbering, timer queue (`@exec.tq_when`,
`@exec.tq_who`), slots (`@F.slots`), and through the standard library's
statics (below) its own `CURRENT`, `QUEUED`, `FIRED`, waker slots and
`sync.wake.W`. The item form's block is flagged `IRF_MAIN` (its
program's async fn main, task 0) and the executor's `run`
`IRF_START | IRF_CORE`: core N's entry part calls it (docs/thumb.md
§16.1). The two-waiters pass (stage `events`), its errors and its
warnings run per program; `gyr size --tasks` and `--events` print core
0's tasks and then each executor core's after `the program of core N:`.
Data stacks are the one region's split (docs/stacks.md §11): core N's
async main and its ISRs are contexts of their own, its task pools and
dynamic pools as any program's.

What a program on the micro executor may not do beside one on the full
executor, both errors:

| error | when |
|---|---|
| `core 1's program runs the micro executor, which has one level, and spawns F, a task of #[executor(priority = high)]: give the core the full executor ([core.N] exec = "full") or spawn the task from a program that runs it (docs/cores.md §2)` | at the spawn (calls.c; with no full executor in the image the attribute's own error, docs/exec.md §15.9) |
| `exec.full's wait waits on a waker of the full executor, and core 1's program runs the micro executor: [core.N] exec = "full" in gyr.toml or --exec N=full (docs/exec.md §14.7)` | an awaited async fn of `exec.full` (a `Signal`'s `wait`, a `Channel`'s `recv`, a `Mutex`'s `lock`), at the call (ir_lower.c): on the micro executor `event.register` and `event.fire` do nothing, so the wait would never end. Core 0's program on the micro executor gets the same error |

and in gyr.toml: `[core.0] names no core block: [core.N] is the block of
core N, 1 to 3 (core 0's executor is [std] exec; docs/cores.md §2)` (any
name that is not 1, 2 or 3), `[core.1] exec must be "full" or "micro", as
in exec = "micro", not "X"`, `unknown key 'K' in [core.1]; expected
exec`. A `[core.N]` whose core has no block, or a block without an
executor, changes nothing.

**Interrupts on another core.** Each core's program binds its own
handlers: core N's `#[isr]` fns (§1), and every library handler its
program uses (a pin's edge, a UART's read, a PIO irq, a DMA channel's
done, the executor's alarm, `sync.wake`), bound by pass_reach in that
program, which a core block without an executor refuses: `core 1 uses
hal.timer.tick, whose interrupt handler alarm would wake an executor, and
the core's block runs none: use the .block() forms, or give the core an
executor of its own, core 1 { async fn main() { … } } (docs/cores.md
§2)`. A library handler of a line of which each core has one goes to
core N's line (the manifest's `CORE_VECTORS`, docs/manifest.md §23:
TIMER's alarm 0 → alarm 3, the RP2040's `SIO_IRQ_PROC0` →
`SIO_IRQ_PROC1`), and `hal.cpu.bound(V)` in core N's program asks for that
line. A line is enabled only in the NVIC of the core whose program
enables it: the HAL's NVIC writes run on that core, and each core's NVIC
is its own (`NVIC_ISER` is banked), as are its SysTick, PendSV and
priorities, so priority executors (docs/exec.md §15) run per core in each
core's PendSV and SPARE_IRQ_0. The HAL picks a core's own registers with
`hal.cpu.core_number()`, an `#[intrinsic]` the lowering folds to the
program's core (and `cpu.core_number() == K` / `!= K` in an `if` to the
branch it takes, `exec_full_cond`): the IO bank's `PROCn_INTEn` and
`PROCn_INTSn` (`hal.pcint`, `hal.gpio.edge`), TIMER's alarm (the
manifest's executor hooks), the FIFO's NVIC line; a program without core
blocks gets the code it got before. One vector table serves both cores
(§6); a vector both programs bind leads to a dispatch stub that asks
which core took it (`CORE_NUMBER`, docs/thumb.md §16.2) and goes on to
that core's handler. Two handlers of one vector in one program are the
error they always were (the manifest pass's within a module, now per
core's program; pass_reach's across modules); one per program is the
normal case. `gyr stack` analyses each core's interrupt entries on its
own stack (§8, docs/stack.md §10.4). A peripheral two programs would both
drive is the claims' error (§3, Peripherals and pins); a PIO block's or
DMA's IRQ line two programs bind for different state machines or
channels is dispatched like any, but each handler acknowledges what its
own enables let through (the PIO's and DMA's `INTE0` are one register for
both cores: give a core block its own block or channel set, docs/program.md
§10, docs/dma.md).

**Linking.** After every stage, `ir_link(ir0, irN)` moves core N's
program into core 0's, so the backend builds one image from one program:
core N's functions keep their bodies and are renamed `coreN.F` (its block
stays `core.N`), each with `ir_func.core` = N; its statics join core 0's
but one of a declaration core 0's program has too — immutable (in flash)
or a user's static, which by the statics rule is immutable or shared (§3),
one address either way — which is that one; the standard library's
mutable statics are each program's, as its code is (a copy named
`coreN.X`), and so are the async lowering's (an executor's masks and
queue, a task's slots: `same_by_name`); the compiler's own statics that
belong to the image rather than to a program (the data stacks' region and
tops `ds.*`, a program's Image, a sizes table) are one by name; string
literals are each program's. Its vectors join core 0's by number (a
vector both bind keeps both handlers, core 0's first). Its checks,
machines and inlined functions join the lists `gyr size --checks`,
`--tasks` and `--why` read. `gyr ir` prints the linked program: core 1's
functions are the `core1.` ones and its block `fn core.1() core(1)`; with
`-v` each program's passes report in turn, core N's after `the program of
core N:`.

**Merging identical copies.** A function both programs reach is lowered
in each. After the last link (stage `inline`), `ir_merge_copies` drops
each `coreN.F` whose body is the same as core 0's `F`, instruction by
instruction: the same types, operands and blocks, the same statics (so
none of a program's own: a copy that touches `coreN.X` differs), and
callees that are the same function or copies found the same in turn (a
fixed point that starts from every pair and drops a pair whose body
differs until none does). Entry points, handlers, the executor's `run`,
`#[ram]` code, async functions and a machine's poll and cancel are not
merged. Every call of a dropped copy calls core 0's function, flagged
`IRF_SHARED`: `gyr size` counts it in the `shared` line (`functions both
call`, its statics both programs'), the write hook's side table gives it
to no core, and it has one symbol and one set of line rows; `gyr stack`,
`gyr timing` and `--profile` see one part that both cores' paths call.
`gyr ir -v` says `link: N functions of core programs the same as core
0's, shared`. On test/rp2350/two_cores it merges `sync.lock`: 2840 → 2820
bytes on the RP2350.

## 3. The statics rule

calls.c attributes every static to the programs that reach it
(docs/calls.md §7): a breadth-first walk of the call graph per program —
core 0's from main, every ISR, trap hook and thread but a core block's;
core N's from its block and its `#[isr]` fns — over calls, function
values and spawns, skipping the branch of an `if` on `event.executor()`,
`exec_full()` or `prio()` that the program's lowering drops (each
program's own executor, §2). Each static site of a reached function adds
the program to the static (`program.cstatics`: the declaration, the
programs, its kind, and for a shared Spsc, Channel or Watch its
producers, consumers and awaiting ends). The standard library's mutable
statics are each program's: its code is compiled into each, and ir_link
keeps a copy per program (§2), so two programs reaching one (an
executor's `CURRENT`, a waker slot) is no error. Then, for a static of
the program's own modules two programs reach, at the second program's
first use:

| static | verdict |
|---|---|
| immutable (a table, a constant in RAM) | allowed: it cannot change, one copy serves both |
| `static var`, a static `Pool` | `static var 'COUNT' is touched by two programs, core 0 (main -> bump) and core 1 (core.1 -> bump); each core runs a program of its own, so a static belongs to one of them: what two cores share goes through a shared static of sync.Spsc (docs/cores.md §3)` |
| `Atomic<T>`, `Critical<T>`, a `#[sync]` primitive of the full executor | `'READY' (Atomic<bool>) is reached by two programs, …; Atomic and Critical serve an ISR and its program on one core, the executor's sync primitives the tasks of one program: between cores use a shared sync.Spsc` |
| a `#[sync(cores)]` struct not declared shared | `'q' is reached by two programs, …; a static two cores share is declared shared: static q: shared Spsc<u32, 4>` |
| a shared `#[sync(cores)]` static | allowed (§4, §4a) |

Each path is the shortest from the program's root to the function that
touches it. On a host, each `#[thread]` fn is a program of its own under
the same rule (docs/threads.md §3), its statics in its threads' blocks. doc.pdf: "Locks between programs, cross-thread atomics and
memory orderings do not exist; Atomic<T> and Critical<T> exist only for
the ISR-versus-main case inside one program" — PRIMASK masks one core.

**Shared statics** (`cores_check`, on every `static S: shared T` and
`static shared S: T` of every module, cores or not):

- T is a `#[sync(cores)]` struct of the standard library (`sync.Spsc`,
  `sync.Channel`, `sync.Watch`): `'flag' is declared shared, and
  Atomic<bool> is no sync type made for two cores: a shared static is a
  sync.Spsc, a sync.Channel or a sync.Watch`; for the full executor's
  primitives: `'ch' is declared shared, and Channel<u8, 4> is the full
  executor's, for the tasks of one program: between cores use sync.Spsc,
  sync.Channel or sync.Watch` (exec.full's Channel and Watch serve one
  program's tasks and keep their code and size; sync's are the forms two
  cores share, §4a);
- not `var`: `shared static 'q' is not var: its type's functions change it`;
- its type arguments are flat (§4: a Spsc's, a Channel's and a Watch's T);
- its region is one every core reaches: `in R` names a region of the
  manifest's MEMORY (not the memory spaces flash, ram, …, which the type
  checker leaves to this check for a shared static), else it is the
  region holding `DEVICE.sram`, where this backend's statics live; that
  region must be in the manifest's `SHARED` (docs/manifest.md §22):
  `'r' is in flash, which is no region of the rp2040's MEMORY`, `shared
  static 's' is in R, which the P's cores do not all reach (SHARED …)`,
  and a region other than the statics' own is refused (`… the statics of
  this backend live in the part's SRAM (P), so in names it`). On the
  RP2040 and the RP2350 all SRAM is shared (`SHARED = ["sram"]`).

**Peripherals and pins** are claimed per image, as before: a pin claimed
in a core block cannot be claimed by core 0 (`GPIO0 already claimed by
…`, the manifest pass's claim of docs/manifest.md §7, which walks every
function of the AST), PIO blocks, state machines and instruction slots
are placed for the whole image (docs/program.md §10), and DMA channels
are claimed per image (docs/dma.md). So two cores logging onto one UART
is the pin's error; each core may log onto its own UART (the deferred
logger keeps no static). Registers have no owner: a read-modify-write of
a register both programs write is a race the compiler does not see; the
HAL's shared registers (`RESETS`, `IO_BANK0`) are written through their
atomic set and clear aliases (docs/manifest.md §16.1), which is safe,
and a program should leave a block's other registers to the core that
set it up.

## 4. `sync.Spsc<T, N>` and flatness

    use sync.Spsc
    static frames: shared Spsc<[Rgb; 16], 2> = Spsc.new()

`std/sync/sync.arm.gyr` (the module exists for the Arm family; on a part
with one core `sync.gyr` holds `REQUIRES = "cores"` and a declaration
that lets the `use` bind while the family is found: `sync cannot be used
on the atmega328p: it needs cores, …`, src/modreq.c now taking a count
for a capability: more than one). A `#[sync(cores)]` struct, zero bytes
at start (`Spsc.new()`), with one producing program and one consuming
program:

| method | end | what |
|---|---|---|
| `q.try_push(v: T) -> bool` | producer | v copied in, or false when full (v is dropped: doc.pdf's "dropped if core 1 is behind") |
| `q.push(v: T)` (async) | producer | waits for room; `.block()` where no executor runs |
| `q.try_pop() -> Option<T>` | consumer | the oldest value, if any |
| `q.pop() -> T` (async) | consumer | waits for a value; `.block()` where no executor runs |
| `q.len() -> usize` | consumer | the values waiting (the FIFO form: whether one is) |

**Two forms, by the element.** An integer of at most 4 bytes with N at
most 8 rides the **SIO FIFO** from the producer's core to the consumer's:
one word per value (`FIFO_WR` on one side, `FIFO_RD` on the other), the
hardware's 8 words the queue, N only choosing the form; three built-ins
of the lowering make it (`word_sized<T>()`, folded like `exec_full()`,
and `word(v)`, `of_word<T>(w)`, casts). Anything else is a **ring** of N
slots in the shared SRAM: `head` (pushes so far) written by the producer
alone, `tail` (pops so far) by the consumer alone, each read by the other
under SIO spinlock 31, held for that read or write only; the element is
copied outside it, into or out of a slot the other end does not touch
until the counter says so (a ring of two `[Rgb; 16]` is 2 × 48 bytes and
the counters). The plan asks for "a shared ring with SIO spinlocks": a
single-producer single-consumer ring needs no lock for correctness, so
the lock here does what a barrier would — it orders the counters against
the slots (`hal.cpu.fence()`, a `dmb`, on each side of it, for the M33,
whose stores may be observed out of order; the M0+'s are not) — and one
spinlock serves every ring, so none is claimed per queue. Both ends
`sev` after a change, which a core waiting in `wfe` would see.

**What crosses must be flat** (`not_flat` in `cores.c`, on each type
argument of a shared static but the values): no reference at any depth.
A reference or slice (`&T`, `&[T]`, a link into a pool), a growing array,
a function value, a future, a task handle, an affine value (a resource of
one program: a pin, a DMA buffer, a program's handle), a cell or a sync
primitive are refused; integers, floats, unit quantities, bits types,
fixed and capped arrays, tuples, structs, enums (every variant's
payload), `Option` and `Result` of flat types are flat. The error names
the first field path:

    error: 'mail' crosses cores, and what crosses must be flat, with no reference at any depth: Msg.body[_].data is a reference (docs/cores.md §4)

**The ends.** A method call on a shared Spsc static by name records its
end (`push`/`try_push` produce, `pop`/`try_pop` consume, `push`/`pop`
await): two programs producing (or consuming) one is an error at the
static (`'pairs' has two producers, core 0 (main) and core 1 (core.1); a
Spsc has one producing program and one consuming program`); a Spsc passed
by reference is followed no further, so its ends are not checked there.
On the FIFO form the two ends are on two cores: `'words' runs on the SIO
FIFO (…), which carries words from one core to the other, and core 0
both pushes and pops it: its two ends are on two cores`.

## 4a. `sync.Channel<T, N>` and `sync.Watch<T>` between cores

doc.pdf names Spsc, Channel and Watch the shared sync types. The full
executor's Channel and Watch (`exec.full`, docs/exec.md §14.7) serve the
tasks of one program and keep their code and size; `std/sync` has the
forms two cores share, `#[sync(cores)]` structs, flat T checked as for
Spsc (§4), zero at start:

    use sync.{Channel, Watch}
    static items: shared Channel<u32, 4> = Channel.new()
    static latest: shared Watch<Reading> = Watch.new()

**Channel** — any number of sending programs, one receiving program
(MPSC):

| method | end | what |
|---|---|---|
| `c.try_send(v: T) -> bool` (`#[isr_safe]`) | sender | v in, or false when full (not sent: the caller counts it) |
| `c.send(v: T)` (async) | sender | waits for room |
| `c.try_recv() -> Option<T>` | receiver | the oldest value, if any |
| `c.recv() -> T` (async) | receiver | waits for a value |
| `c.queued() -> usize` | any | the values waiting |

A ring of N slots and two counters, changed only under **SIO spinlock
30** with the core's interrupts masked while it is held (an ISR of the
same core may send, and must not find the lock taken by the code it
interrupted — the pico-sdk's `spin_lock_blocking`); the value is copied in
and out inside the lock, so two cores sending at once each get a slot of
their own, and nothing is lost or written twice. The lock is held for a
copy of T and a few counter operations (on a two-core part both cores
contend only for it, never wait for each other's tasks). One spinlock
serves every channel, as 31 serves every ring (§4); both are the
standard library's, documented here rather than claimed per queue.

**Watch** — one writing program, any number of reading programs: a
seqlock. `w.set(v)` makes `seq` odd, copies v, makes `seq` even again
(`fence()` around the copy); `w.get() -> T` copies the value between two
reads of `seq` and takes it when both are the same even number, else
reads again — a reader never sees a value torn, the writer never waits;
`w.version() -> u32` is the set it came from (0 before the first, by
twos); `w.changed() -> T` (async) waits for a value set after the wait
began and gives the latest: a reader slower than the writer skips the
values in between and always ends at the latest.

**The ends** (`calls.c`, as for Spsc): `send`/`try_send`/`set` produce,
`recv`/`try_recv`/`get`/`version`/`changed` consume, `send`, `recv` and
`changed` await. Two receiving programs of a Channel are an error (`'c'
has two receivers, core 0 (main) and core 1 (core.1); a Channel shared by
cores has any number of sending programs and one receiving program`), so
are two writing programs of a Watch (`… two writers …; a Watch shared by
cores has one writing program and any number of reading programs`).

**Waking.** Each queue keeps a bit per core of who sleeps on it
(`rx_wait`, `tx_wait`: bit k, core k's program), set under the lock
before the waiter tests again; the end that changes the queue takes the
bits under the lock and wakes: this core's waiters at once (`wake.local`,
its set, §5), the other core's through the doorbell (§5). So a sender on
the receiver's own core and one on the other core both wake it, and a
Watch's readers on either core wake on every set.

## 5. Waiting, and waking the other core

**Where no executor runs** (a core block of statements): `.block()` on
an awaited end polls the future until it is ready (docs/async.md §10);
in such a program the loop latches no executor event and starts no tick,
so each turn simply tests the queue again. A wait on the executor's
events (`timer.after`, a pin's edge) would never end there and is
refused: at the block when the program would reach `exec.event`'s round,
else by the interrupt rule of §2 (`hal.timer.tick`'s handler).

**On a program's executor** (full or micro, on either core) an awaited
end sleeps and the other core wakes it through the FIFO's interrupt of
the waiting core: SIO_IRQ_PROC0 for core 0, SIO_IRQ_PROC1 for core 1 on
the RP2040 (`CORE_VECTORS`), the RP2350's SIO_IRQ_FIFO (named as the
RP2040's line of core 0 in its manifest), which each core's NVIC has for
its own FIFO. `sync.wake` handles it in each program: the handler turns
the line off at its core's NVIC (it is a level: a word waiting, or a
sticky error flag, which it clears) and wakes the program's waiters,
`wake.W` — a set of ready bits (`event.me()` of each waiting task,
`event.wake_set` on a wake, docs/exec.md §14.3), so any number of a
program's tasks may wait for the other core at once, each on its own
end, and each looks at its own end again when woken (the micro executor
polls every task). The waiting end, under `if event.executor()` (folded
per program), joins the set and turns the line on before it tests the
queue again, so a word that came meanwhile interrupts at once:

- **FIFO form**: the word itself interrupts;
- **ring, Channel, Watch**: the waiting end drains the doorbell words its
  earlier waits left, sets its bit (`rx_wait`, `tx_wait`) under the
  spinlock, and turns the line on; the other end, after it moves its
  counter (or sets the Watch), takes the bits under the spinlock and,
  for the other core's, rings: one word into the FIFO towards the
  waiting core (none when one is waiting there already); for its own
  core's, `wake.local()` wakes the set at once.

`sync.wake` binds its handler only when a program with an executor
awaits one of them: the lowering calls its plain `wanted()` before each
call of an async `sync` function in a program with an executor (as a
program's wait calls its engine's `wantedN()`, docs/program.md §14.2).
The FIFO in one direction has **one user**: a FIFO-form Spsc, or the
doorbells of awaited ends of rings, Channels and Watches (any number of
those). `cores_after` checks it from the ends of §4 and §4a: a direction
a → b is a FIFO-form Spsc pushed on a and popped on b, or a doorbell from
an end on core a to an awaiting end on core b; `'up' and 'up2' both need
the SIO FIFO from core 1 to core 0: a Spsc of elements of at most 4 bytes
(N at most 8) runs on it, and an awaited end of a ring Spsc, a Channel or
a Watch rings the other core through it; the FIFO has one such user per
direction`. The start method's handshake uses the FIFO too, and is over
before either program runs (§6).

**`hal.cpu`'s `sev()`, `wfe()` and `fence()`** (built-ins, docs/ir.md):
`sev`, `wfe` and `dmb sy` on a Cortex-M part, nothing on a part with one
core. The start method uses the first two; the ring, the Channel and the
Watch the third.

## 6. Startup and launch

Core 0's startup (docs/thumb.md §3) initialises every static of every
program (`.data`, `.bss`, `.ramtext`), the boot record and the FPU, calls
the clock hook, and then, for each core block, the manifest's **start
method**: `CORTEX.launch` names it (`"sio-fifo"`), and the manifest
implements it as `pub fn core_launch(vectors: u32, sp: u32, entry: u32)`,
which `pass_reach` keeps as an entry (`IRF_LAUNCH`) when there are core
blocks and the startup calls with the vector table, `CORTEX.stacks[N]`
and the core's entry part (bit 0 set): `ldr r0, =vectors ; ldr r1,
=stack ; ldr r2, =__coreN+1 ; bl core_launch`. On the RP2040 and the
RP2350 it is the boot ROM's handshake (datasheet §2.8.2, the pico-sdk's
`multicore_launch_core1_raw`): the words 0, 0, 1, vector table, stack
pointer, entry through the FIFO, each echoed by the waiting boot ROM; the
FIFO drained and `sev` before each 0, `sev` after each word, `wfe` while
no echo has come, and a wrong echo starts the sequence again (§6.1). Then main
runs: core N starts before core 0's main, so both programs begin
together, every static already in place. No core initialises statics
after that, so neither undoes the other's.

**The entry part** `__coreN` (a part of kind `THF_CORE`, after the
functions): `[the FPU's CPACR, when the image uses the FPU: the register
is each core's] ; bl core.N ; 1: wfi ; b 1b`, or `bl coreN.exec.full.run`
(`exec.micro.run`) for the item form (§2). The boot ROM sets the core's
VTOR to the vector table and its MSP to the stack top before it jumps
there. **One vector table** serves both cores (each core's VTOR points at
it): a vector one program binds holds its handler, which only that core's
NVIC enables; a vector both bind holds a dispatch stub that goes on to the
handler of the core that took it (§2, docs/thumb.md §16.2) — 28 bytes
where a second table would cost 4 × (16 + IRQs) bytes and its alignment. **Traps**: a check on core N goes to the one `__trap`, which
records the trap word at core 0's reserved words and resets through
AIRCR, which resets the chip, both cores.

A program without core blocks gets the image it got before (no start
method, no entry part): every size gate and golden is unchanged.

**On RISC-V cores** (Phase 3 task 49: the RP2350's Hazard3 pair,
docs/manifest.md §24.10, docs/rv32.md §10) the same: the manifest's
`LAUNCH` gives the start method and the stacks CORTEX gives a Cortex-M
part, `core_launch` runs the same FIFO handshake (its `sev` and `wfe` are
Hazard3's `h3.unblock` and `h3.block`, docs/rv32.md §6.13), its first word
is the trap entry, which the boot ROM writes to core 1's `mtvec`, and
`__coreN` turns that core's interrupts on when its program binds one. One
trap entry serves both cores; a source both bind is told apart by
`mhartid`. `std/drivers/ws2812/examples/two_cores.gyr` runs so on both
Hazard3 cores in the simulator (`test/rp2350_riscv/run.sh`).

### 6.1 The launch against the pico-sdk's

Read against `multicore_launch_core1_raw` (pico-sdk 2.x, the RP2040's and
the RP2350's alike): the sequence `{0, 0, 1, vector_table, sp, entry}`;
before each 0 `multicore_fifo_drain()` and `__sev()` (core 1 may wait for
FIFO space in `wfe`); each word by `multicore_fifo_push_blocking` (spin
while not `rdy`, write, `__sev()`) and its echo by
`multicore_fifo_pop_blocking` (`__wfe()` while not `vld`, read); a wrong
echo starts again at the first word. The manifests' `core_launch` does
exactly this. The one step it leaves out is the SDK's turning the FIFO's
interrupt off for the handshake and back as it found it: the startup
calls the start method before main, when no NVIC enable has been set
since reset, so off-and-back is the identity there (and putting it back
would be an enable of a line the program may bind no handler for, which
the backend refuses). The RP2350's differences do not touch it: its
boot ROM's core 1 waits in the same handshake (datasheet §5.3), the FIFO
interrupt is one line per core (SIO_IRQ_FIFO) rather than two, and its
FIFO status has the same `vld`, `rdy`, `wof` and `roe` bits at the same
place. The run on a board waits for the board (task 42's gate).

## 7. `gyr check --cores`

The statics rule's dump, after calls_check (with `--cores`):

    programs
      core 0   fn main and its tasks, the ISRs
      core 1   its block's statements, no executor
    statics
      down           shared  core 0, core 1; core 0 pushes, core 1 pops, a ring of 4 x [u8; 16] in sram
      NAMES          const   core 0, core 1
      up             shared  core 0, core 1; core 1 pushes, core 0 pops (awaits), the SIO FIFO
      TICKS          var     core 0

A core of the item form reads `core 1   its async fn main and its tasks, its
ISRs`. Every static a program reaches, in the order the walks found them, but
the standard library's own when one program reaches it: its kind (`var`,
`cell`, `shared`, `const`), its programs, and for a shared Spsc its ends,
its form and its region; for a shared Channel or Watch each core's ends
(`; core 0 sends; core 1 sends; core 0 receives (awaits)`, `; core 0
sets; core 1 reads (awaits)`).

## 8. Per core: stack, size, timing, the side table, the simulator

**`gyr stack`** (docs/stack.md §10.4): after main's paths and the
interrupt entries, each other core's deepest path from its entry part
(`stack of core 1: N bytes`), then one line per core against its own
stack: core 0's from its top down to the next core's top
(`CORTEX.stacks[1]`), core N's down to the statics' end:

    core 0: 100 bytes, stack from 0x20041ff8 down to 0x20041f94; the next core's stack at 0x20041000, 3988 bytes spare
    core 1: 240 bytes, stack from 0x20041000 down to 0x20040f10; statics end at 0x2000003c, 265920 bytes spare

A core's worst case that does not fit its stack is an error (`the
worst-case stack of core 0 (N bytes, gyr stack) does not fit its 4088
bytes from … down to the next core's stack at …`). The entry part's body
starts at its core's top, so the side table's bodies (docs/stack.md §3)
are each core's own. Each core's interrupt entries are its own (§2): a
handler counts on the stack of the core whose program binds it, so core
N's worst case is its entry part's path and its handlers' levels
(`worst case of core 1 52 bytes: core 1 0 + its interrupt entries 52 (1
level)`, docs/stack.md §10.4).

**`gyr size`** and `gyr build`: the first line as before, then one line
per core and one for the image's shared part:

    core 0   flash 1708 bytes, ram 56 bytes, stack 152 bytes from 0x20081ff8
    core 1   flash 736 bytes, ram 0 bytes, stack 344 bytes from 0x20081000
    shared   flash 416 bytes (startup, runtime, vectors, functions both call), ram 108 bytes (statics both use)

a program's flash its functions (and core N's entry part), the shared
flash the rest of the image (vector table, IMAGE_DEF or second stage,
startup, runtime, helpers, dispatch stubs, .data image) and the
functions both programs call (`IRF_SHARED`, §2); a static is a program's when
only its functions use it (`thumb_static.cores`), the image's when two
do. The table below lists core N's functions as `coreN.F`.

**`gyr timing`** lists every part, core N's functions and its entry
part among them; `gyr size --tasks` and `--events` print core 0's and
then, after `the program of core N:`, each executor core's; `--why`,
`--checks`, `--traps` name core N's functions `coreN.F`. The ELF file
(docs/debug.md) has a symbol and line rows for each of them; `gyr sim
--gdb` shows a thread per core that runs, every core stopping at a
breakpoint either meets (docs/debug.md §9.1).

**The write hook's side table** (`gyr build --debug`, docs/thumb.md §9)
adds, per pair of cores, a region over each core's stack (from the next
core's top, or the end of the statics or `.ramtext`, up to its own top)
while the other core's own code runs (its program's functions; the
runtime and helpers, which both call, are no one's): core 1 storing into
core 0's stack, or core 0 into core 1's, is a hit; a correct program
leaves the hook silent (test/cores/run.sh shows it firing on a wrong
table).

**The simulator** (docs/sim_cm.md §3, docs/sim_rp2.md §6) runs both
cores at instruction granularity, the earliest first (a running core
before a sleeping one at the same time), each with its cycle and asleep
counts, watermark, NVIC, SysTick and PRIMASK, the FIFOs with their
interrupts on each core's own NVIC, every peripheral line pending on each
core's NVIC and taken by the core whose NVIC enables it (a TIMER alarm per
core, the IO bank's PROCn lines), the spinlocks, `sev`/`wfe` across
cores and the held core's boot ROM. The report has a `core N` line and a
`stack core N` line per core. Pin changes are kept in time order though a
core's change at the end of a long instruction can be recorded after the
other core's at the end of a shorter one that started later (`simc_record`
inserts it in its place). A sleeping core's clock never passes another
core that runs, or that sleeps with a wake already pending (it steps
first at that time, and what it does may wake this one: `sleep_on`,
docs/sim_cm.md §7). `gyr sim PROG.gyr` checks each core's
watermark against its bound (`the stack of core 1 reached N bytes, more
than the bound of M bytes that gyr stack computed`), so every run of the
corpus scripts (test/thumb_corpus.sh) checks every core; `--profile`
prints `bound core N: stack M bytes (gyr stack)`.

## 9. What stays out

Task 36 first left out the item form and an executor per core,
interrupts on another core, Channel and Watch across cores, merging the
copies two programs compile, `gyr test` with core blocks and a thread
per core in `gyr sim --gdb`; the second part of the task did all but
`gyr test`, which stays refused by decision (docs/tools.md §2.6: a test
is one program's verdict). What is still not done:

- **A core's executor from the manifest** is done (Phase 3 task 56,
  §2): CORES states it per core. A loaded core's program compiled under
  its section's tier, as an image of its own, is done too (task 59, §11).
- **A peripheral's waits from both programs on one interrupt whose
  enables are one register for both cores** (a PIO block's `IRQ0_INTE`,
  DMA's `INTE0`, the cpu engine's TIMER alarms 1 and 2): refused at link
  (`vector PIO0_IRQ_0 has a handler in the programs of core 0 and core 1,
  hal.engines.pio.irq0.woken, whose interrupt enables are one register for
  both cores: give the waits on this peripheral to one core's program`).
  A module whose handler is right on both cores says so with `pub const
  PER_CORE: bool = true` (`hal.gpio.edge`, `sync.wake`, `exec.full`'s
  priority executors). Moving core 1's PIO and DMA waits to each block's
  second line (`IRQ1_INTE`, `INTE1`) as the TIMER alarm moved is the way
  to lift it.
- **The RP2350's doorbells** (SIO_IRQ_BELL): the FIFO wakes the other
  core on both parts, so one mechanism serves both; the doorbells would
  free the FIFO for a FIFO-form Spsc in the direction a doorbell uses.
- **The probe's gdb server** shows core 0 alone (docs/debug.md §9.1); a
  board's core 1 is debugged when its second SWD target (the RP2040's
  multidrop instance, the RP2350's AP) is selected.
- **The launch on a board** (§6.1) waits for the board (task 42).

## 10. Tests

`test/cores/` (golden cases for the RP2040, gyr.toml; `run.sh`, wired as
`cores`, on the RP2040 and the RP2350):

- `frames.gyr` + `frames.run.sim`: core 0 produces 40 frames of six words
  with a sequence number and a sum into a shared ring of two, counting
  pushed and dropped frames on GPIO1 and GPIO4; core 1 `.block()`s on
  each, checks sum and order, toggles GPIO2 (or GPIO3 high);
  `frames.vcd.sim`, the VCD of both cores' pins; `run.sh` runs it at four
  speed pairs (pushed/dropped 40/0, 40/0, 7/33, 39/1 on both parts) and
  checks pushed + dropped = 40, consumed = pushed, nothing bad;
- `fifo.gyr` + `fifo.run.sim`: a `Spsc<u32, 8>` on the FIFO, core 1
  pushing twenty words, core 0's async fn main awaiting each; `ring.gyr` +
  `ring.run.sim`, the same through a ring and its doorbell; `run.sh` runs
  both on the full and the micro executor: core 0 asleep 92–96 % of the
  time after the launch;
- `stack.gyr` (`gyr stack`), `cores.gyr` and `ring.gyr` (`--cores`);
  `run.sh` locks `gyr size` and `gyr stack` per part in `expected/`, and
  shows the write hook firing on a wrong table;
- the errors: `err_static.gyr` (the plain static from two cores),
  `err_flat.gyr` (the non-flat message), `err_blocks.gyr`, `err_one_core.gyr`,
  `err_items.gyr`, `err_shared.gyr`, `err_cells.gyr`, `err_ends.gyr`,
  `err_fifo.gyr`, `err_spsc_one_core.gyr`, `err_noexec.gyr` (a block of
  statements waiting for a pin's edge), `err_ends2.gyr` (a Channel's two
  receivers, a Watch's two writers); `test/testing/err_core.gyr`;
- named cores (Phase 3 task 56): `test/cores/named/` on the ESP32-C6
  (its gyr.toml: `[core.lp] exec = "full"`): `lp.gyr` (`--cores`, the
  full executor from gyr.toml), `lp_exec.gyr` (`--exec lp=micro`),
  `err_core_1.gyr`, `err_core_xx.gyr`, `err_core_hp.gyr`,
  `err_exec_name.gyr`; `err_named_one_core.gyr` (`core lp` on the C3);
- `pio_blocks.gyr` (`gyr size --target rp2350`): PIO blocks placed for the
  whole image, three 20-instruction programs, two loaded on core 0 and one
  on core 1, on PIO0, PIO1 and PIO2; `err_pio_blocks.gyr`, a fourth on core
  1, refused naming what each block holds;
- `test/ir/cores.gyr`: the linked IR with `launch`, `core(1)` and the
  built-ins `sev`, `wfe`, `fence`;
- `std/sync/tests/ring.gyr`, `shared.gyr`: the ring's, the shared
  Channel's and the shared Watch's contracts on one core (`gyr test`);
- **the gate's rehearsal**, `test/rp2350/two_cores/` (`gyr size` golden;
  test/rp2350/run.sh): doc.pdf's two-core example — core 1 loads the
  ws2812 program into PIO and drives 16 pixels from a shared `Spsc<[Rgb;
  16], 2>`, core 0's animate task fills it every 16 ms (dropped if core 1
  is behind) and its console task echoes UART0, on the full executor.
  Asserted at most 4096 bytes (its line in bench/gates.txt) on the RP2350
  (2820: core 0 1688, core 1 716, shared 416, with `sync.lock` merged:
  2840 before) and on the RP2040 without its second stage (2792); run
  for 60 ms on each, the echo checked and GPIO16's frames decoded from the
  VCD (`ws2812.awk`): each the rainbow at hue 3k, every high within 8 ns
  of 375 or 875 ns, every bit 1250 ns.

`test/cores/exec/` (golden cases for the RP2040, `run.sh`, wired as
`cores:exec`, on the RP2040 and the RP2350) — an executor per core:

- `blink2.gyr` (`--tasks`): both cores blink on their own timer queues
  and alarms (TIMER alarm 0 and 3); `blink2.run.sim` counts both;
- `edges.gyr` (`--events`, each program's), `isr1.gyr` (`gyr stack`), and
  their scripts: both cores wait for pin edges, through the library's
  handler of each program or a core's own `#[isr]`, on one vector and
  its dispatch stub; `uart1.gyr`: UART0 owned by core 1, echoed by its
  executor while core 0 blinks; `prio1.gyr` (`gyr stack`, `--tasks`): a
  high task in each core's PendSV answering its core's edges while a low
  task of each spins;
- `spsc2.gyr`: two rings, every end awaited, both directions;
  `fifo2.gyr`: the FIFOs both ways, each word waking the core it comes
  to; `run.sh` asserts both cores asleep at least 80 % of the time after
  the launch (RP2040 90.8 % and 94.0 %, RP2350 93.0 % and 95.3 %), and
  runs `edges.gyr` and `fifo2.gyr` on the micro executor of each core;
- `mixed/` (its gyr.toml: `[std] exec = "full"`, `[core.1] exec =
  "micro"`): `lp.gyr` (`--tasks`, and its script): core 1's micro
  executor pushes a sample every two ticks into a shared ring that core
  0's full executor awaits and hands through a `Signal` to a second
  task; `rev.gyr` with `--exec micro --exec 1=full`: core 0 on the micro
  executor, core 1 on the full one with a task of its high executor;
  `err_prio.gyr`, `err_wait.gyr`: §2's two errors; `badcore/err_core.gyr`:
  gyr.toml's four. `run.sh` runs both on both parts, `edges.gyr` and
  `fifo2.gyr` with one core on each executor, and locks `gyr size` and
  `--events` of `lp.gyr` and `gyr stack` of `rev.gyr`;
  `err_fifo_ways.gyr`: an awaited FIFO-form push rings into the other
  queue's FIFO;
- `chan.gyr`: a shared Channel, senders on both cores, the receiver on
  core 0; `run.sh` runs five speed triples: 100 of 100 items, each
  sender's in order, the sum right, every time; `watch.gyr`: a shared
  Watch set by core 0 200 times, read by core 1 (`newer`) and a task of
  core 0 (`changed`, woken on its own core); at four speed pairs both end
  at the latest value, nothing torn or back (core 1 skipping about half
  when it takes 25 µs a value);
- `two_async.gyr` (`gyr size --target rp2350`): test/rp2350/two_cores
  with core 1's block an async fn main awaiting its frames and the PIO's
  room; its frames decoded as two_cores', core 1 asleep 97.6 % (RP2040)
  and 97.8 % (RP2350) where two_cores' core 1 spins; an executor on core
  1 costs **468 bytes of flash and 188 of RAM on the RP2350** (3288
  against 2820; 488 on the RP2040), the RAM its task's state (the frame
  it holds across the PIO's waits);
- `err_pio_both.gyr`: a PIO block's interrupt awaited by both programs;
- `run.sh` locks `gyr size`, `stack`, `--tasks` and `--events` of five
  of them per part in `expected/`;
- test/debug.sh step 5: `gyr sim --gdb`'s threads on two_cores (a
  breakpoint in each core's code, its thread named, registers and step
  that core's); test/unit/test_rsp.c's `THREAD` mode.

What the rehearsal changed from doc.pdf's text: `use sync.Spsc` (doc.pdf
has no `use` for it; Gyr has no prelude of library types); the `program
ws2812` written out and `ws2812.load(data = GPIO16).start()` with
`strip.tx.push(word).block()` per pixel; `struct Rgb` and `rainbow`
written out; `_ = frames.try_push(…)`; the UART ends made with
`uart.tx(GPIO0, baud = 115200)` and `uart.rx(GPIO1, …)` and passed to
`console` by value (`var rx: uart.Rx, var tx: uart.Tx<115200>`: an
affine end borrowed by a task would outlive main, which returns).

**The gate itself** (task 42) is the ws2812 driver's example,
`std/drivers/ws2812/examples/two_cores.gyr` (docs/drivers.md §9.5,
docs/hw.md §14): the driver removes the written-out program and the
per-pixel push — core 1 is doc.pdf's `var strip = ws2812.driver(pin =
GPIO16, count = 16)` and `strip.write(&frames.pop().block())` — and
`Rgb` is the driver's. What remains of the list above: the `use` lines,
`rainbow` (and `wheel`) written out, `_ = frames.try_push(…)`, the UART
ends by value, and `GPIO16` for `GP16`; core 1 also logs each frame (the
plan's frame log, on UART1). It is 2944 bytes on the RP2350 (core 0
1652, core 1 840, shared 452, `sync.lock` and `hal.gpio.banks_on`
merged: 3000 before) and 3168 on the RP2040 (2912 without its second
stage); with an executor on core 1 (`test/drivers/ws2812/async/`, the
driver's `send` awaited) 3600 and 3592, core 1 asleep 95.5 % and 95.7 %
of the time after its launch (docs/drivers.md §9.5). The rehearsal stays
as a test of core blocks with a program loaded directly.

## 11. A core another core loads (Phase 3 task 59)

doc.pdf: "the ESP32-C6's LP core is loaded by the HP core, so its image
is a flash constant that the HP program copies into LP RAM and starts
through the PMU, a boot step the compiler emits the way it emits an
IMAGE_DEF block", and "A core <name> block … is compiled under that
core's capabilities and memory map: on the C6 that means the Tier 0
preset, the micro executor, 16 KB for code, data and stack together, and
the LP peripherals, which only that core may claim. gyr size prints each
core's image on its own line against its own budget, gyr timing and
gyr sim keep one clock per core, and power.wake(core.hp) from the LP side
pairs with wake_on = [core.lp] on the HP side."

| piece | where |
|---|---|
| the loaded core's program kept apart (`ir_program.loaded[k]`), its image built and embedded | `pipeline` in `src/driver.c`; `src/loaded.c` (`loaded_build`, `loaded_attach`) |
| the image itself: the part as the core sees it, its vector table, its one interrupt line | `rv32_build_view` in `src/rv32.c`, `src/rv32_rt.c` (docs/rv32.md §16) |
| `core.NAME` | `src/resolve.c` (the manifest's `CORE_NAME`) |
| `core.NAME.start()` | hal.device's `#[intrinsic] fn start`; `core_start_call` in `src/ir_lower.c`; the built-in `core_load` (docs/ir.md); the manifest's `core_start` |
| the shared statics' addresses | `power_place` (docs/power.md §4) |
| the LP core's HAL | the C6 manifest's hooks under `cpu.core_number() == 1`, `std/hal/lp/lp.esp.gyr` (LP I2C, LP pins), `std/sync/sync.esp.gyr` (Spsc) |
| the LP core in the simulator | docs/sim_esp.md §15 |

**Which core is loaded.** A core whose CORES section says
`boot: "loaded_by(NAME)"` (docs/manifest.md §25) and that LOADED_CORES
describes (docs/manifest.md §25.1): the C6's `lp`. Its block,
`core lp { … }` in either form (§1), is its program, lowered and
optimised as any core block's (§2: its own reachability, its executor
from its section, `Exec.Micro`, its library handlers on its lines through
CORE_VECTORS), but **not linked** into core 0's: `pipeline` keeps it as
`ir_program.loaded[k]`, and `gyr ir` prints it after core 0's program
(`the program of core lp, an image of its own:`). `ir_merge_copies` has
nothing of it to merge: it shares no code with core 0, not even the
runtime (it has its own startup, helpers and trap entry), because it runs
from its own region.

**Its image** (`loaded_build`, before core 0's backend runs): the shared
statics' addresses first (`power_place`: a shared static in the loaded
core's region, which deep sleep keeps on the C6, gets its address from
the region's top down, the same in both programs; core 0's image
initialises it, the loaded core's does not, docs/power.md §4); then the
program's functions take core 0's flags (its block, or its executor's
`run` in the item form, is its image's main) and its statics in its own
region are its own; then `rv32_build_view` builds it against the part as
the core sees it (docs/rv32.md §16): its code region as both flash and
SRAM, its vector table at `vectors`, its startup at LOADED_CORES' `entry`
(which must be `vectors + 0x80`), its statics right after its image, its
stack from the shared statics' bottom (or the region's end) down. Two
layouts: the first finds the image's size, the second puts the statics
after it (a third if the second moved the code). The image, its statics,
its worst-case stack (gyr stack's, from its own analysis) and the
shared statics must fit the region, refused by the first check that
finds they do not: `core lp's image needs N bytes from 0x50000000, more
than the 16384 bytes of its lp_sram`, `core lp's statics (N bytes) do not
fit its lp_sram between its image and its stack top 0x…`, gyr stack's
`the worst-case stack (N bytes, gyr stack) and the statics (M bytes) do
not fit the K bytes of SRAM below the reserved bytes`, and as a last
resort `core lp's program does not fit its 16384 bytes of lp_sram: its
image N bytes, its statics M, its stack K (gyr stack), the shared
statics S`. The section's tier: below tier 1 a program with a data stack
(docs/stacks.md) is refused, `core lp's program is compiled under tier 0,
which has no data stacks (datastacks), and it uses one (a growing array
…)`.

**Embedded**: the image's bytes become core 0's flash constant
`@core.lp.image`, made by the lowering of `core.lp.start()`: a word with
the image's address, a word with its length in words, then the image.
A block that no `core.lp.start()` starts warns (`core lp { … } is never
started: core.lp.start() in core hp's program copies its image into
lp_sram and starts it`) and is built anyway (its line in gyr size).

**`core.NAME`** outside a core block is the manifest's constant
`CORE_NAME` (a `Wake`, NAME in capitals; the resolver's): on the C6
`core.lp` is the LP core's request as a wake source, the PMU's (vector
14), and `core.hp` names the HP core for `power.wake(core.hp)`. So
`power.sleep(Mode.DeepSleep, wake_on = [core.lp])`,
`power.wake_cause() == Some(core.lp)` and `power.wake(core.hp)` are
doc.pdf's text. A part whose manifest has no such constant: `core.xx:
hal.devices.esp32c6 has no constant CORE_XX, so its part names no such
core (docs/cores.md §11)`. Such constants are exempt from SLEEP's rule
that a Wake is named after its vector.

**`core.NAME.start()`** is hal.device's `#[intrinsic] fn start(target:
Wake)` called as a method of `core.lp`. Its lowering checks that the
argument names a loaded core (`start() starts a core this one loads, …`),
that the calling program is its loader's (`core lp is loaded by core hp:
core.lp.start() belongs in that core's program`), that the program has
its block (`core.lp.start(): the program has no core lp { … } block, so
there is no image to start`) and that the manifest has `fn
core_start()`; then it emits the built-in `core_load.lp` of
`@core.lp.image` — which the RV32 backend expands to a copy loop: the
destination and the count from the constant's first two words, then a
word at a time (a call's clobbers; the loop's trips are the image's
words, so gyr timing bounds it) — and the call of `core_start`. The C6's
`core_start` (ESP-IDF's `ulp_lp_core_run`, as recalled): LP_AON_LPCORE's
`disable` cleared, PMU_LP_CPU_PWR1's wake enable of the HP core's trigger,
then PMU_HP_LP_CPU_COMM's `hp_trigger_lp`, which starts the LP core at its
entry.

**The LP core's HAL** chooses its own registers by `cpu.core_number() ==
1` in the manifest's hooks, as the RP2040's does per core (§2): the micro
executor's tick on the LP timer's target 1 (RC_SLOW, 136 counts a
millisecond at the default tick, each target the last plus a tick, on the
LP side's interrupt `main_timer_lp_int`), the full executor's clock on
the same target, `tick_us` from the LP timer's count; CORE_VECTORS moves
hal.timer.tick's handler from SYSTIMER_TARGET0 to LP_TIMER. `hal.lp`
(`std/hal/lp/lp.esp.gyr`) has the LP I2C master on LP_GPIO6 (SDA) and
LP_GPIO7 (SCL) behind hal.traits.I2cBus, transactions of at most 15 bytes
each way (its 16-byte FIFOs), and the LP pins as outputs (`lp.output(pin)`,
`toggle`, `set_high`, `set_low`). `power.wake(core.hp)` is the PMU's
`lp_trigger_hp`. `sync.Spsc` on the ESP family (`std/sync/sync.esp.gyr`)
is the ring alone, its two counters each written by one end, no lock and
no doorbell (the C6 has no interrupt between its cores a program's
executor could sleep on): an awaited end looks again at each wake of its
executor, `.block()` spins. Channel and Watch between the C6's cores are
not written yet.

**gyr size, gyr stack, gyr timing** print core 0's image as before,
then a line per core of the manifest's CORES (`stack_print_cores`): the
first core's (`core hp   the image above: …`), and the loaded core's
image against its region:

    core lp   image 2504 bytes at 0x50000000 (code 2504), statics 68, stack 144 from 0x50003f70, shared 128: 2860 of lp_sram's 16384 bytes; loaded by hp via PMU, 20000000 Hz, tier 0, the micro executor

(or `no program (no core lp { } block)` without one). `gyr build --asm`
prints the loaded core's listing after core 0's. In the simulator the LP
core is the machine's second core, held until the PMU starts it, at its
own clock (docs/sim_esp.md §15): the report's `core 1` line, its
`stack core 1` watermark.

**What stays out**: Channel and Watch between the C6's cores; a wait of
an executor on the other core's end (no interrupt); the LP core's
peripherals beyond the timer, the I2C master, the pins' outputs and the
PMU (LP_UART has no model, no HAL); a loaded core on another part or
backend (only the RV32 backend builds one); `gyr sim --gdb`'s thread for
the LP core; and the C6 board run, a task of its own the day a board
arrives.

**Tests**: `test/esp/lp/` — the concept's beacon as a project
(`beacon/`, `gyr size` golden; `beacon.run.sim`, the run of 125 s: six
samples, a wake, six more, the log decoded; `run.sh`, wired as `esp:lp`,
runs it with `--vcd` and checks the VCD: the HP core off between its
wakes, an SHT40 transaction on LP_GPIO6/7 every 10 s, the LP core asleep
at least 98 % of the time after its start), `stack.gyr` (`gyr stack`),
`blink.gyr` and `blink.run.sim` (an LP pin toggled on the LP timer, in the
VCD), `shared_default.gyr` (a shared static without `in`, in lp_sram),
`timer_wake.gyr` (the HP core alone, woken by the LP timer), the refusals
`err_tier.gyr`, `err_big.gyr`, `err_statics.gyr`, `err_stack.gyr` (the 16 KB),
`err_isr.gyr`, `err_start_hp.gyr`, `err_start_lp.gyr`, `err_start_noblock.gyr`,
`err_core_name.gyr`, and the PMU's `sim_lp_sleep.gyr`, `sim_nowake.gyr`;
`test/ir/core_load.gyr`; `test/esp/backend/c6_core.gyr` (a block never
started).
