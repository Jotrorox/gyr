# Async lowering — the specification of `src/async.c`

This file is the spec of async lowering (Phase 1, task 13): how every
`async fn` becomes a state machine before the backend sees it, how
`spawn`, `await`, `select`, `Handle.cancel()` and `.block()` lower, what
the micro executor (task 18, `std/exec/micro.gyr`) can rely on, and the
report `gyr size --tasks`. The code follows this file; when they
disagree, the code is wrong or this file is changed first, in the same
commit.

The pass is `int pass_async(struct ir_program *)`, stage `async`: it
runs after `flatten` (docs/passes.md §9.1; before it, `checkfree`) on the
pre-lowering async form of
docs/ir.md §2 and leaves a program with no async instruction at all
(docs/ir.md §6, rule 5). `gyr ir --after async` prints its output (the
last stage, `inline`, docs/passes.md §9, inlines and folds after it;
it keeps the machines' poll and cancel functions and copies them into
nothing);
`gyr ir --after flatten` prints the form before it.

## 1. Words

- A **machine** is one async function instance (docs/ir.md §5): its
  **state struct** and its **poll function**, and its **cancel function**
  when something can cancel it (§7).
- A **suspension point** of a machine is a place where its poll function
  may return "pending": an `await_point`, a `select`, and a
  `spawn … wait` (`await spawn`, which waits for a free slot). Each ends
  a block: a `spawn … wait` ends the block it is in, and what follows it
  moves to a new block at the end of the function. Points are numbered
  from 0 in the order of the blocks they end (the passes left the blocks
  in `ir_prune`'s reverse postorder); point `p` has the **tag** `2 + p`.
- A **task** is a machine that runs on its own: every async function that
  some `spawn` names, and `async fn main`. A task has **slots**: static
  instances of its state (§6).
- A **nested** state is the state of a future that a machine awaits (or
  selects on), stored as a field of the machine's own state: an awaited
  call does not make a task.

## 2. The state struct

One per machine, named `F.state` after the function (`blink.state`,
`sum<u8>.state`). It is a struct the IR can type: a **tuple type with a
name and explicit offsets** (`type_intern` with `kind = TY_TUPLE`,
`name` and `offs` set; types.h), which `type_str` prints as its name.
Each field sits at its own byte offset (AVR has no alignment; the
fields' own types keep their layouts; on a 32-bit part, whose loads need
aligned addresses, first fit keeps each field at an offset its alignment
divides and the state is aligned as its largest field, docs/thumb.md §1), and fields that never hold a
value at the same time **share bytes** (§2.1), so the state is the
concept's tagged union: a nested state lives in the bytes another one
used before it. Its size is the end of the last byte any field uses.
Every access to it is a `field` instruction on a `&mut ram F.state`,
which `type_fields` resolves to the field's type and offset, so the
verifier type-checks it like any other struct. Fields, in this order:

| field | name in the dump | type | present when |
|---|---|---|---|
| tag | `tag` | `u8` | always, at offset 0 (§3) |
| result | `ret` | the function's result type | the result is not `()` or `never` |
| parameters | the parameter's name | its type (an aggregate parameter, `byval` in the IR, is held **by value**) | the parameter is live at the start (§4) |
| registers | the local's name, or `rN` | its type (a `Handle<T>` is `u8`, `u16` on a host, §6) | live across at least one suspension point and not rematerialisable (§4) |
| slots | the local's name, or `sN` | its type (every `Handle<T>` in it a `u8`, `u16` on a host, §6) | lives in the state (§4) |
| nested states | `futN` | `G.state` of the awaited machine | one per `future` of an async function in the body, in instruction order |
| wait flags | `flagN` | `&Atomic<bool>` | one per `Atomic<bool>.wait()` whose flag is not rematerialisable (§9) |

A field that holds a local keeps the local's name (`rN` or `sN` for a
temporary register or slot, `futN`/`flagN` numbered by the futures of
the function in instruction order); when a name repeats, the later field
gets `.K` appended, `K` its field index. The state of a machine with no
parameters, no result and no suspension point is the tag alone: 1 byte.

A machine's state includes the states of the machines it awaits, so a
chain `main → console → read_line → rx.read` is one struct with one tag
byte per level, built in place. A cycle (an async function that awaits
itself, directly or through others) has no finite state and is an
error naming the function and the call that closes the cycle.

The numbers in §11 are this layout's sizes; `gyr size --tasks` prints
them field by field.

### 2.1 Shared bytes

Two fields share bytes only when they never hold a value at the same
time. The pass builds an **interference** relation between the fields
(not the tag) and places them first fit:

- **Memory liveness.** Fields that the poll function touches in memory
  while it runs — slots, aggregate parameters, the result, nested
  states, wait flags — get a liveness of their own over the function's
  instructions: a backward dataflow (worklist over blocks, then each
  block instruction by instruction) where a field is live where it may
  be touched later before it is written whole. An instruction touches
  the fields its operands may point into (through `addr`, the
  parameters' and result's addresses, and the derivations of §4), the
  nested state or flag of each future it uses, and, at a point, the
  values its cancel glue closes. Whole writes: `future` writes its
  nested state, `intrinsic wait` its flag, `ret v` the result, and the
  whole writes of a slot listed in §4.
- **Per instruction:** every field an instruction touches interferes
  with every field live after it and with every other field it touches
  (so a `memcpy` never reads and writes overlapping bytes).
- **Per point:** every field held across a point interferes with every
  other one held there: the memory fields live after it, the futures it
  waits for, the values its cancel glue closes, and the fields of the
  registers and scalar parameters it stores. A register's field holds a
  value only while the task is suspended (it is stored at the point and
  reloaded on resume), so points are all it needs.
- **At START:** the parameters the caller writes and the memory fields
  live on entry interfere with each other.
- **Escapes:** a field whose address escapes (§4) interferes with every
  field: the escaped address may be used anywhere.
- **The result** of a function that returns a scalar is written once,
  by `ret`, when every other field is dead (nothing reads them after
  DONE), so it may share bytes with any of them. An aggregate result is
  written through its address wherever the body likes, so it is live
  from the start and shares bytes with nothing it might meet.
- **Placement.** The tag is alone at offset 0. The other fields, in
  field order, each take the lowest offset from 1 at which it overlaps
  no earlier field it interferes with (on a clash it moves to the end of
  the clashing field and tries again). Deterministic, and sound by
  construction: a nested state awaited after another one has finished
  takes its bytes; two arms of a `select`, a future built before another
  is awaited and awaited after it, and an escaped buffer do not share.

The dump (§7 of docs/ir.md) and `gyr size --tasks` print each field's
offset and, after a field that overlaps earlier ones,
`(shares bytes with …)`.

### 2.2 Leaf waits are no level of their own

An awaited async function whose only suspension points are leaf waits
(`Atomic<bool>.wait()`, `pending()`, §9) — no nested future, spawn,
select, cancel or `.block()`, no affine parameter or local, a scalar or
no result — is not a nested state: stage `flatten`, which runs before
this pass (docs/passes.md §9.1), copies its body into the machine that
awaits it, so its locals are that machine's (a count `left` of
`timer.after` is a field of the task) and its points are that machine's
points, with the span of the `await` (so the owned values of §7 are the
caller's there). This is how doc.pdf's micro executor has "1 state byte
and a 2-byte deadline per task": `timer.after` and `pin.edge` are written
in Gyr (docs/exec.md §4, §5) and cost no tag byte. Every other awaited
call stays a nested state with one tag byte per level, as above. With
`[target] opt = "debug"` nothing is copied (test/async runs so).

## 3. Tags

The tag is one byte at offset 0:

| value | meaning |
|---|---|
| `0x00` IDLE | no future here: a free task slot, a cancelled or joined task |
| `0x01` START | built with its arguments, not polled yet |
| `0x02 + p` | suspended at point `p` (`p` < 125) |
| `0x7f` DONE | completed; the `ret` field holds the result |
| bit `0x80` CANCEL | set by `Handle.cancel()` on a task (§7); the low 7 bits keep the state |

So a zero-filled slot is IDLE, and a machine has at most
`ASYNC_MAX_POINTS` (125) suspension points.

## 4. Liveness: what the state holds

A backward dataflow over the CFG of the function (an iterative worklist
over blocks, no recursion) gives, per block, the registers live on entry.

- **Registers across a point.** For an `await_point` the registers live
  on entry to its resume block; for a `select` the union over its arm
  blocks; for a `spawn … wait` the registers live after it. Of those, a
  register of type `Future<T>` is not held (its future is a nested state,
  or a wait), and a register is **rematerialised** instead of held when
  every write of it is `global @s` of one static or `addr $s` of one
  slot: after the point it is computed again (`global`, or `field` of
  the slot's field in the state). Every other one is a field.
- **Parameters.** The parameters live on entry to the function, and the
  affine ones, are held in the state: the caller writes them when it
  builds the future (§5), and the poll function reads them at START. A
  scalar parameter that is live across a point keeps the same field. (A
  parameter that `pass_mconst` found constant at every call site was
  folded into the body before this pass, and is not held.) An aggregate
  parameter is held by value, and its register (an address in the IR) is
  rematerialised as the address of its field; the `sret` address of an
  aggregate result is rematerialised as the address of `ret`.
- **Slots.** A slot lives in the state when (a) it is **live across**
  some suspension point: accessed on some path before the point, and
  read on some path after it before it is written whole; or (b) a value
  derived from it **escapes**; or (c) it holds an affine local that is
  owned at some point (§7). Every other slot stays in the poll
  function's frame.
  - An **access** is `addr $s`, or any use of a register derived from
    the slot: through `addr`, `field`, `elem`, `payload`, `mkslice`,
    `copy`, or any instruction with a reference (or `Str`) result one of
    whose operands is derived from it (a flow-insensitive fixpoint).
  - A **whole write** goes through a register that is always the slot's
    address (every write of it is `addr $s`): an aggregate result written
    in place (`call`, `await_take`, `intrinsic` with that `sret`, and a
    plain `spawn`'s Result), a
    `memcpy` or `fill` into it, a `store` into a scalar slot, a `set_tag`
    on an enum or `Option<()>` that is nothing but its tag.
  - "Before" is a forward may-dataflow over accesses, "after" a backward
    liveness with whole writes as kills, both at block granularity
    (every point ends a block). So a temporary that each iteration of a
    loop builds afresh (the `Option<()>` of a `push`) is not held, while a
    buffer filled before an await and read after it is.
  - A value **escapes** when it is stored to memory, passed as a
    reference argument (not a `byval` copy) of a `call`, `future` or
    `spawn`, or used by any instruction other than a plain memory access
    (`load`, `store` as its address, `memcpy`, `fill` as its destination,
    `field`, `elem`, `payload`, `len`, `set_len`, `get_tag`, `set_tag`,
    `mkslice`, `copy`, `eq`/`ne`, the atomics). (b) is what keeps
    `spawn worker(&mut x)` in `async fn main` sound when main has no
    await at all: `x` is in main's state, a static. A function whose
    slots times registers or blocks exceed 2^20 bit-words is not
    analysed: all its slots are held, which is sound.

## 5. The poll function

For machine `F`:

```
fn F.poll(%0 s: &mut ram F.state) -> bool
```

Its body is the function's own, with its blocks and instructions,
renumbered: register `%N` of the async function is `%M` of the poll
function, densely after `%0` (futures have no register any more); a
register that is reloaded after a point is written there with `copy`.
Unreachable blocks are dropped and instructions without side effects
whose result nobody reads are deleted afterwards.

It returns `true` when the future is **ready** — it completed (tag
DONE; the result is in `ret`), or it was cancelled (tag IDLE), or it was
IDLE or DONE already — and `false` when it is **pending**. A pending
poll has stored everything it needs in the state, so the next poll goes
on from there. In a program that runs on the micro executor, the poll
function of a task that nothing else polls (no future of it is awaited,
nothing blocks on it) gives nothing back: only the executor calls it,
and it does not look (docs/exec.md §3.2).

- **Entry.** The tag is loaded (on the micro executor, `async fn main`
  treats IDLE as START: its zero-filled slot starts at its first poll,
  docs/exec.md §1); a task that can be cancelled through a
  handle first tests the CANCEL bit and, if set, calls `F.cancel(s)` (or
  stores IDLE, when it has no cancel function, §7) and returns `true`. Then a chain of `cbr` on the tag dispatches: START to
  the start block, which loads the parameters held in the state and
  continues at the function's entry; `2 + p` to the resume block of point
  `p`, which reloads the registers held at `p` and polls again; any
  other tag returns `true`.
- **A suspension point** `p` becomes: poll what it waits for; if that is
  ready, continue at the resume block; if not, store the registers held
  at `p` into their fields, store tag `2 + p` and return `false`. The
  first poll happens right away, so a future that is ready at once costs
  no suspension.
  - an awaited async call: `call @G.poll(field s, futN)`;
  - an awaited handle: the slot's tag (§6): DONE is ready, IDLE (the
    task was cancelled) traps with reason `cancelled`, anything else is
    pending;
  - a wait on an `Atomic<bool>` (§9);
  - `select` (§8); `spawn … wait`: a free slot (§6).
- **`await_take`** becomes a read of the nested state's `ret` (a `load`,
  or a `memcpy` into the destination of an aggregate); of a handle's
  slot `ret`, after which that slot's tag is set IDLE (the task is
  joined and its slot free); nothing for a wait or a `()` result.
- **`future @G(args)`** builds `G`'s state in place, in its nested field
  (or, in a function that is not async, in a new slot of the frame,
  which `.block()` polls): each argument whose parameter is held is
  stored into its field (an aggregate one copied with `memcpy`), then
  the nested tag is set to START. The future register disappears; so do
  `copy`s of it.
- **`ret v`** stores `v` into `ret` (an aggregate result was already
  written there through the rematerialised `sret`), stores tag DONE and
  returns `true`.

The poll function is a plain function of the IR: the backend needs
nothing new for it, and the worst-case stack of a task is the deepest
single poll (task 17).

## 6. Spawn, slots and tasks

### Sites and slots

Each `spawn @G(...) site N` is a **spawn site**. A site is **in a loop**
when its block lies on a cycle of the CFG of the function that contains
it.

- `G` without `#[pool(N)]`: each site gets **one static slot** of its
  own. A site in a loop is an error at the spawn that names the fix:
  `#[pool(N)]` on `async fn G`.
- `G` with `#[pool(N)]`: `G` has **N slots**, shared by all its sites.
  More sites than slots is an error naming the fix (raise `N`).
- `async fn main` is a task with one slot of its own (slot 0 of
  `@main.slots`), before the slots of any site that spawns `main`.

The slots of a task are one static per task, `static var
@G.slots: [G.state; S] in ram`, zero-filled (every slot IDLE).

**The micro executor and pools.** Phase 1 has only the micro executor
(Tier 0: at most 8 tasks). The concept says the micro executor has "no
pools" and also that `#[pool(N)]` "reserves N static instances". Both
hold here: `#[pool(N)]` reserves N **static** slots, fixed at compile
time and counted against the 8-task limit; what the micro executor does
not have is a dynamic pool or any table that grows. So the total over
all tasks — `async fn main`'s slot, one per site of each function
without a pool, N per pooled function — is at most `ASYNC_MAX_TASKS`
(8); more is an error naming the limit.

**The full executor** (docs/exec.md §14) lifts the 8-slot limit to
`EXEC_MAX_WAKERS` (32) wakers, and adds `#[pool(dynamic, stack = …)]`:
the task's instances come from its pinned data stack, one waker for all
of them (docs/exec.md §14.9). Every static slot's waker is its global
index; the dynamic pools' wakers follow the static slots, and their
tasks come last in the table.

### The task table

`ir_program.tasks` lists the tasks: `async fn main` first, then the
spawned functions in program order. Each entry names the machine (its
state type and size, its poll and cancel functions), its slot count,
its static, the global index of its first slot (slots are numbered
0, 1, … over the whole table), whether it is `main`, and its executor
(`ir_task.exec`: 0 thread mode, 1 high, 2 mid, docs/exec.md §15). This is
what `gyr size --tasks` prints and what task 18's executor iterates.

**Executor instances** (docs/exec.md §15.3). With priority executors the
full executor's statics are made per instance: each task's wakers belong
to the instance of its async fn's `#[executor(priority = …)]`, and each
instance with wakers gets its ready mask (`@exec.ready`,
`@exec.ready.high`, `@exec.ready.mid`, each as wide as its highest
waker). The waker numbering, the timer queue and `CURRENT` stay one per
program. The built-ins that touch a ready mask take the instance as an
immediate operand (`take_level(e)`, `poll_level(e, m)`, expanded at
their call), `wake_bits(m)` routes each instance's bits to its mask and
pends a priority instance's vector, and `exec.full.poll(j)` in thread
mode's loop polls only thread mode's wakers.

**The task pointer** (docs/prof.md §5). In a profiling image
(`program.prof`), the expansion of `exec.full.poll(j)` in main's program
stores the polled instance's state address into the static `prof.task`
(`ir_program.prof_task`, a `usize`) before each poll call, a static
slot's or each instance's of a dynamic pool, and 0 after it
(`e_prof_task`); gyr prof's handler reads it. Nothing else changes, and
no other build has the static.

### Lowering a spawn

As the concept has it, `spawn G(args)` returns `Result<Handle<T>,
Busy<G>>`, and `await spawn G(args)` a `Handle<T>`. `Busy<G>` (types.h)
is a tuple of `G`'s parameter types whose fields are named after the
parameters, printed `Busy<G>`: the arguments, handed back, so
`spawn client(sock).or_else { it.sock.close() }` can close an affine
socket the pool had no room for.

A free slot is one whose state is IDLE or DONE (a completed task's
result is dropped when its slot is reused; spawning a function whose
result is affine is not supported, so nothing affine is dropped). The
spawn looks for one among its candidate slots (its own slot, or the N
slots of a pool, lowest index first).

- On the micro executor a spawn that starts a task calls
  `exec.event.ready(k)` with the slot's index in the whole table, `k`
  (docs/exec.md §3.1). A site of `async fn main` (which nothing spawns)
  that is the only spawn instruction of its site number runs at most once
  (main runs once, the site is outside any loop), and only it spawns into
  its fixed slot: that slot is free, so the search is left out and the
  spawn is always `Ok`. Nothing spawns `async fn main` (doc.pdf: "An
  async fn main is the first task"): `spawn main()` is a type error,
  `async fn main is the program's first task; it cannot be spawned`.
- **Auto-started tasks.** On the micro executor, a task with one slot, no
  parameter and the result `never`, spawned by one spawn of `async fn
  main` (which nothing spawns) that every path of main from its entry
  passes before any suspension point or return, in a program with no
  `cancel`, and polled by nothing but the executor, is started by its
  first poll: main is slot 0 and polled first in the first round, where
  every slot is ready, so the task's slot is polled right after the spawn.
  Its poll treats IDLE as START (as main's does) and the spawn builds
  nothing and calls no `ready` (docs/exec.md §3.1).
- `spawn` (no wait) writes its Result in place, through the `sret`
  address of the instruction (docs/ir.md §2). If it finds a free slot,
  it builds `G`'s state there with the arguments exactly as `future`
  does (§5), stores tag START — which is what makes the executor poll
  it — and writes `Ok(index)`: `set_tag` 0 and the slot index into the
  `Ok` payload. If every candidate is busy, it writes `Err(Busy)`:
  `set_tag` 1, and each argument into its field of the `Busy` payload,
  in parameter order (a scalar with `store`, an aggregate passed `byval`
  with `memcpy`). The arguments are moved into the Busy instead of a
  state, and nothing traps. The type checker makes the Result, which
  holds the arguments, an affine value when an argument is, to be
  consumed on every path (`or_else`, `match`), so an affine argument is
  never lost; a Result with nothing affine in it may be dropped
  (`spawn blink()`). So may the Result of a spawn that is always `Ok`,
  whatever its arguments: doc.pdf, "A spawn site that runs once gets a
  static slot and needs no annotation", writes `spawn
  blink(gpio.pin(GP25).output())` as a statement of `async fn main`. The
  affine check (`affine.c`, `always_ok`) accepts the drop exactly where
  the lowering above leaves the search out: a spawn written in the root
  module's `async fn main`, in no `loop`, `while` or `for` (a branch, a
  match arm or an `or_else` block runs at most once), of a function
  without `#[pool(N)]`. Anywhere else dropping it is the error `the
  result of this spawn is dropped, but its error Busy<G> holds the affine
  arguments when no slot is free; …` (`test/types/ok_spawn_once*.gyr`,
  `err_spawn_once_*.gyr`, `err_spawn_busy_leak.gyr`, `err_spawn_main.gyr`;
  `test/exec/conc.gyr` builds doc.pdf's `main`).
- `await spawn` is a suspension point: pending while no candidate slot
  is free; then it builds the state in the slot it found, and its
  result is the slot index. It never fails.

"In a loop" is decided on the CFG of the function that contains the
site. A site outside any loop can still run twice when its function
does (a plain function called from two places, an async fn awaited in a
loop): the second spawn finds the slot free only once the first task has
completed or been joined, and otherwise returns `Err(Busy)` (`spawn`) or
waits (`await spawn`). The type checker's root rule already limits what
such a task may borrow (docs/roots.md, S4).

### Handles

A `Handle<T>` is the **index of the slot** in its task's `@G.slots` (or
of the instance of its dynamic pool, docs/exec.md §14.9), a `u8`, one
byte in memory as well: after the pass every `Handle<T>` in a type — of a
register, a slot, a state field, a `memcpy` — is `u8`, with the same
layout, so a `Result<Handle<T>, Busy<G>>` keeps its bytes as a
`Result<u8, Busy<G>>`. On a host (a 64-bit target) it is a `u16`, two
bytes (`type_layout`, the AArch64 and x86-64 backends' scalar sizes), so
that a dynamic pool may have up to 65 535 instances there — the 10 000
connections of a server, docs/os.md §3.5 — where a part's stays at 255;
`ctx.hidx` is the type, and a static task's handle (at most 32 slots) is
cut to `u8` where it names its waker.

Each handle must come from the spawns of one function, in the function
that uses it: from a `spawn … wait`, directly or through `copy`, or
through the function's own memory. For that the pass follows, per slot,
the task whose handles the slot holds — written there by a spawn's
Result, by a `memcpy` from such a slot (a `match` or `if let` copies the
Result), or by a `store` of a handle (the `Option<Handle<T>>` that
`or_else` gives) — and a handle `load`ed from it (the `Ok` payload) is
one of that task. A handle that is passed to a call, stored anywhere but
the function's own slots, read from memory no spawn of the function
wrote, returned, taken as a parameter or held in a static is not
supported by the Phase 1 async lowering. A handle does not carry a
generation: after its task is joined or cancelled and the slot reused,
the handle names the new task.

- `await h`: pending until the slot is DONE, then its result; IDLE traps
  `cancelled`.
- `h.cancel()`: when the slot's state is neither IDLE nor DONE, sets its
  CANCEL bit; the task's next poll runs its cancel function (§7) and
  leaves it IDLE — "stops it at its next await point". On the micro
  executor it then calls `exec.event.wake()`, as a task's `ret` does
  (DONE), so the next round polls who waits (docs/exec.md §3.1).

## 7. Cancellation

### The cancel function

```
fn F.cancel(%0 s: &mut ram F.state)
```

It runs the glue of the state the tag names and leaves the tag IDLE. A
machine **can be cancelled** when it is a task some `cancel` names
(its poll then tests the CANCEL bit on entry), a machine whose future
is cancelled in the arm of a `select` that lost, or a machine nested in
a cancellable one at a point where its future is live. A cancellable
machine gets a cancel function only when it has **glue**: an affine
value to close in some state, or a nested machine with glue. Without
glue a cancelled state is simply dead: nothing is called, and a task's
poll that finds the CANCEL bit just stores IDLE and returns `true`. A
machine nothing can cancel gets no cancel function and no CANCEL test.

The glue for each state (a chain of `cbr` on the tag, without the CANCEL
bit):

- **START**: close the affine parameters held in the state.
- **point `p`**: first cancel every nested future live at `p` — the
  ones `p` waits for, then the others in order — by calling its
  machine's cancel function when it has one (innermost first, since that
  one cancels its own nested states before it closes its locals); a
  future that was built but not awaited yet is live too, and its START
  glue closes the arguments it holds. Then close every affine local
  owned at `p`; at a `spawn … wait` point, also the affine arguments the
  waiting spawn holds (in their temporaries, which then live in the
  state).
- IDLE and DONE: nothing.

**Owned at `p`** comes from the type checker's affine analysis
(`affine.c`, `affine_suspensions`), run again over the function: at
every `await` (after its operand, whose arguments it consumed) and every
`select` (after all its arms' futures) it reports the locals and
parameters that are OWNED there. It follows values whose type is affine
and, for generic functions, values whose type mentions a generic
parameter; the pass keeps those whose type in the instance is affine. It
matches them to the IR's points by span (an `await spawn` by the span of
the spawned call) and to the IR's slots by declaration
(`ir_slot.decl`), parameters by position. These are exactly the values
that would otherwise leak, without any destructor.

### Closing a value

Closing a value of affine type `T`:

- a struct declared `affine`: call its **closer**, the function of
  `T`'s declaring module named `close`, else `release`, that takes
  exactly one parameter, of type `T` by value (the concept's
  `File.close()` and `led.release()`; the type checker already accepts
  it as a method). Its result is discarded: what a closer hands back
  (`release` returns the raw `Pin`) is not affine, or is left as it is.
  The value is passed by the address of its field in the state (the
  closer's `byval` copy is the state itself, dead from here on).
- a tuple: close each affine element in order; `Option<T>`: close the
  payload when the tag is `Some`; `Result<T, E>`: close the payload of
  the variant the tag names. So a spawn's Result, or a `Busy<G>` (a
  tuple), owned at a point closes the arguments it holds, field by
  field. The type checker tracks a Busy's affine fields one by one
  (`it.sock` consumes that field) and refuses a Busy that is partly
  consumed at an `await` or a `select` (affine.c), so the glue never
  closes a field twice.
- anything else (an array of affine values) is not supported by the
  Phase 1 async lowering.

A struct with no closer that is owned at a point of a cancellable
machine is an error naming the type, the local and the point (one per
value: the first point, else the start): there is no sound way to drop
it (`.leak()` is the program's decision, not the compiler's).

A generic struct's closer is generic too (`fn release<T>(g: Guard<T>)`,
`fn close<T, n: u8>(t: Transfer<T, n>)`): its one parameter is the
struct with the function's generic parameters, and the closer of a value
of type `S<A, B>` is the instance whose type arguments unify that
parameter with `S<A, B>` (`ir_lower_closer`, src/ir_lower.c); one whose
type arguments the value's type does not tell (`release<T, U>(b:
Box<T>)`) is no closer (`test/async/err_closer_generic.gyr`). A closer
that is not lowered yet (nothing reached it) is lowered by the pass,
generic instances included, with the functions it calls; the
whole-program passes have run already, so their checks stay as lowering
made them (`test/async/glue_closer_generic.gyr`). A closer that reaches
async code is not supported.

## 8. select

On the micro executor a `select` has at most `ASYNC_MAX_SELECT` (2)
arms; more is an error naming the limit (and the full executor's). On
the full executor (docs/exec.md §14.8) it has up to `EXEC_MAX_SELECT`
(16); the lowering is the same for any number: the arms are polled in
order, the first ready one wins (arm order is the priority), the others
are cancelled in its arm block. Each arm's future (a call of an
async function, a wait, or a handle) has its nested state (or slot) like
any awaited future. The point polls the arms in order and continues at
the arm block of the **first** that is ready, without polling the rest;
in the arm block the other arm's future is cancelled by calling its
cancel function (a wait needs nothing; a handle is not cancelled). If no
arm is ready, it is pending.

**join** (exec.full's `join(a, b, …)`, docs/exec.md §14.8) is an
`await_point` on several futures (docs/ir.md §2): the point polls every
one of them each time — one that is done answers at once — and is ready
when all are; the `await_take`s follow. `with_timeout(d, f)` is lowered
to a `select` of `f` and `exec.full.timeout_wait(d)` before this pass
sees it. A flag's `wait()` cannot be joined (it is ready once).

## 9. The leaf waits: `Atomic<bool>.wait()` and `pending()`

The micro executor waits on `timer.after`, `pin.edge` and an
`Atomic<bool>` flag; the first two are written in Gyr (docs/exec.md §4,
§5) on top of the second leaf, `pending()` below, because a flag that one
waiter clears cannot tell every task about a tick.
`flag.wait()` on an `Atomic<bool>` (through any reference to it, usually
a `static`) is a `Future<()>`:

- it is ready when the flag is true, and then **clears** it
  (test-and-clear: an interrupt sets the flag, one waiter wakes); it is
  pending while the flag is false;
- the type checker accepts it on `Atomic<bool>` only (`err_async_wait`);
  lowering gives `%f: Future<()> = intrinsic wait(p)` (docs/ir.md §4);
- in a state machine it needs no tag: the point loads the flag with
  `intrinsic atomic_load`, and when true stores false with
  `intrinsic atomic_store`. The flag's address is held in a `flagN`
  field unless it is rematerialisable (a static's `global`, the usual
  case), so `await TICK.wait()` adds nothing to the state;
- `.block()` on it spins until the flag is true, then clears it.

A Tier 0 `UartRx.read()` "completes immediately or waits on a flag":
it is an async fn whose body awaits `RX_READY.wait()`.

**`pending()`** (`exec.event`, an `#[intrinsic] async fn`, docs/exec.md
§2) is the other leaf: `%f: Future<()> = intrinsic pending()`, pending at
its first poll and ready when it is polled again. At its point the poll
stores the tag and returns pending; the resume block goes straight on
after the point. It holds nothing. The waits written in Gyr suspend on
it in a loop that tests their condition each time the task is polled:
`loop { await event.pending(); if event.ticked() { … } }` (docs/exec.md
§4, §5). As an arm of a `select` it would be ready at once (the arms are
polled from the point); `.block()` on it returns at once.

**Wakes.** On the micro executor a store of anything but an immediate
`false` into an `Atomic<bool>` that some machine waits on (a static
named by a `wait()`, or any `Atomic<bool>` when one waits on a flag that
is no static) is followed by a call of `exec.event.wake()`, wherever it
is (an ISR, a task, a plain function): the executor has no wakers, and
this is how a hand-off reaches the task (docs/exec.md §3.1).

## 10. `.block()`

**A call that never suspends.** doc.pdf: "a Tier 0 implementation
completes immediately or waits on a flag … Code without an executor …
call rx.read().block()". First (`plain_calls`), a `block(%f)` right after
`%f = future @G(args)`, where nothing else uses `%f` and `G` never
suspends — after monomorphisation its body has no await, select, spawn,
cancel, nested future, wait, pending or block, and its result is none, a
scalar, or an aggregate it returns through its sret parameter (a
`Result`, as every `hal.traits.I2cBus` method's) — is the plain call: the
two instructions become `%r = call @G(args)` (the block's result; for an
aggregate `call @G(args) -> [%d]`, the block's destination, whose `addr`
moves before the future when it stands between them), with no state slot
and no poll. This is
done only when every future of `G` in the program is such a block; then
`G` is no machine at all and becomes a plain function (its `async` flag
is dropped), which pass inline may copy like any other. So
`tx.write(b).block()` on hal.uart's soft UART costs what the call of its
transmitter costs (docs/fmt.md §2, `test/async/block_plain.gyr`). A
function whose only blocks were such calls never suspends once they are
calls, so the pass runs again until no block changes: the SHT40 driver's
`read_celsius`, whose bus calls stage flatten copied in as blocks, is a
plain call too (`test/async/block_plain_result.gyr`,
`test/exec/block_rounds.gyr`; docs/drivers.md §3). `gyr
size --traps` reads the IR before this pass, so it still lists each such
`.block()` (doc.pdf: "reported by gyr size"); `-v` says how many became
calls (`async: N .block() of a call that never suspends made the call`).

Otherwise, outside async code, `intrinsic block(%f)` on the future of an
async call becomes a loop that calls `G.poll` on the future's state (a
slot of the frame, built by the `future` instruction) until it returns
true, then reads `ret`: it spins on the spot. On a wait it spins on the
flag.

When `G`'s machine suspends on `pending()` (itself, or a machine it
nests: `timer.after`, `pin.edge`), the loop does what the executor's
round would (docs/exec.md §3.3): it calls `exec.event.spin()` before each
poll, and, when the program binds `hal.timer.tick`'s handler, the
manifest's `tick_start()` once before the loop. Both are hooks like
`ready` and `wake` (§13), lowered by this pass when a block needs them
and dropped when nothing calls them. In a program that runs the micro
executor such a block is an error: doc.pdf, ".block() is allowed only
outside an executor". In a core block's program of statements (docs/cores.md §5), which runs
no executor and no tick, the loop calls neither hook: each turn tests the
wait's condition again; a block that would reach the executor's round
(`exec.event`'s `round`, `ticked`, `changed`) is an error there, since no
tick or event ever comes.

### 10.1 A future nobody takes

Calling an async function builds its future; nothing runs until
something polls it. A statement whose value is a future that nothing
takes — a call of an async fn, or of an async trait method through a
bound (`t.write(b)`), that is not awaited, not `.block()`ed, not
spawned, not bound to a name and not passed on — would never run, so the
type checker refuses it at the call: `the future of NAME is dropped:
await it, call .block() on it, or spawn it`. A value is discarded where
it is a statement of a block, the last statement of the body of a
function that gives `()` or never returns, of a loop's body, or of the
`then` of an `if` without `else` (`dropped_future`, src/check.c;
`test/types/err_dropped_future.gyr`, `test/async/err_dropped.gyr`).

The opt-out is `_ = f()`: an assignment to `_` evaluates its right side
and drops the value, on purpose (doc.pdf spells a value nobody wants
`_`, as in its select arms `_ = timer.after(1.h()) => …`). It takes any
value but an affine one (`H is affine and cannot be dropped with '_ =';
pass it on, close it or call .leak()`); lowering evaluates the right
side for what it does and keeps nothing (`test/types/ok_dropped_future.gyr`).

## 11. `gyr size --tasks`

`gyr size --tasks FILE…` runs the passes through `async` and prints the
task table: per task, its state size, slots and RAM, and its state
field by field with byte offsets, nested states indented under the
field that holds them:

```
task main: 2 bytes x 1 slot = 2 bytes (@main.slots, poll main.poll)
  0   1  tag: u8
  1   1  h: u8
task worker: 6 bytes x 1 slot = 6 bytes (@worker.slots, poll worker.poll)
  0   1  tag: u8
  1   2  ret: u16
  1   1  n: u8  (shares bytes with ret)
  2   2  total: u16  (shares bytes with ret)
  4   1  i: u8
  5   1  fut0: step.state
           5   1  tag: u8
2 tasks, 2 of 8 slots, 8 bytes
```

On the full executor the last line counts wakers instead (`4 tasks, 4
slots, 4 of 32 wakers (the full executor), 27 bytes`), and a dynamic
pool's line gives its instances (`task client: 24 bytes, up to 50
instances of 24 bytes in data stack 0 (#[pool(dynamic)], waker 1, poll
client.poll)`, docs/exec.md §14.9). With priority executors each task
line ends in its executor (`, executor high`) and the last line names
the executors (`3 tasks, 3 slots, 3 of 32 wakers, 22 bytes; executors:
low in thread mode, high in PENDSV (priority 0x40)`, docs/exec.md §15.7).

The columns are the offset in the task's state (`%3u`), the size in
bytes (`%3u`), and the field with its type, followed by
`(shares bytes with …)` naming the earlier fields of the same state
whose bytes it overlaps (§2.1); a nested state's fields follow its
field, indented by nine more spaces, with offsets in the task's state. The last line counts the tasks, the slots against the
limit, and the RAM of all slots. A program without tasks prints
`no tasks`. Errors of the passes are reported as by `gyr ir` (exit 1).

## 12. `-v`

With `-v`, the pass reports on stderr, per machine in program order:

```
async: worker: state 8 bytes, 1 point; cancel function
async:   point 0 (tag 2) at glue.gyr:30:5: holds -; affine maybe, pair
async: tasks: main 1 slot, worker 1 slot; 2 of 8 slots, 12 bytes
```

A point lists the registers it stores when it is pending (`holds -`
when none; slots in the state need no store) and the affine values owned
there, which its cancel glue closes when the machine has a cancel
function (omitted when none). The last line appears only when
the program has tasks.

## 13. What the micro executor relies on

The executor is `exec.micro.run` (docs/exec.md); this pass gives it:

- For every slot `j` of every task in `ir_program.tasks`, its state is
  `@G.slots[j]`, its tag the byte at offset 0. Slots start IDLE (the
  statics are zero-filled).
- `exec.micro.slots()` becomes the number of slots, an immediate;
  `exec.micro.poll(j)` becomes the call of the poll function of slot `j`
  with the slot's address (with a constant `j` a direct call; else a chain
  of tests), `false` when there is no slot `j` (docs/exec.md §2).
- A slot whose low 7 tag bits are START or a suspension is **live**:
  polling it runs it to its next point; the poll of a slot that is not
  live returns at once. Polling never blocks and never allocates; a
  pending poll has saved everything in the state. A waiting task can be
  polled any number of times (round robin); a wait on a flag, a count or
  a pin is re-tested on each poll.
- `async fn main` is task 0, slot 0, started by its first poll (§5, the
  entry); tasks that `main` spawns become START in their slots when
  `spawn` runs, which calls `exec.event.ready(k)` (§6).
- Where something a task may wait for happens — a flag some task waits on
  is set, a task finishes, a task is cancelled — this pass adds a call of
  `exec.event.wake()` (§6, §9). Cancellation is handled inside `poll`
  (the CANCEL bit).
- Where `async fn main`'s task finishes, after that `wake()`, a call of
  `exec.event.main_end()` when the program's `exec.event` declares one:
  only a host's does (its process ends, docs/exec.md §16); on a part
  nothing changes.
- The hooks the pass did not call are dropped after it.

## 14. Errors

| error | at |
|---|---|
| `the spawn of G is inside a loop, so it needs more than one slot; add #[pool(N)] to async fn G to reserve N slots` | the spawn |
| `async fn G has K spawn sites but #[pool(N)] reserves only N slots; raise N in #[pool(N)]` | each site after the first N |
| `the program needs K task slots, more than the micro executor's ASYNC_MAX_TASKS (8)` | the first site of the task that passes the limit (its function, for main) |
| `a select with K arms; the micro executor polls at most ASYNC_MAX_SELECT (2)` | the select |
| `async fn G has more than ASYNC_MAX_POINTS (125) suspension points` | the function |
| `the state of async fn G needs more than ASYNC_MAX_FIELDS (256) fields` | the function |
| `async fn G awaits itself; a recursive async fn has no finite state`, or `… awaits itself (through F); …` | the future that closes the cycle |
| `async states nest deeper than ASYNC_MAX_NEST (32) levels` | the function |
| `the state of async fn G has no fixed size …` | the function |
| `cancelling G at point P would drop 'x' of affine type T, which has no close or release function in its module` (or `before its first poll`) | the point (the function); for a machine of the standard library, the future of the program that makes it cancellable (the first, walking out through the machines that cancel it, made in a module of the program), with a note at the point |
| `async lowering names a function or static 'N', which the program already has` | the function |
| `.block() on G, a wait on the micro executor's events, is allowed only outside an executor, …` | the block (§10, docs/exec.md §3.3) |
| `a handle in a static is not supported by the Phase 1 async lowering` | the static |
| `a handle stored outside the function's own memory is not supported …` | the store |
| `a handle read from memory that no spawn of this function wrote is not supported …` | the load |
| `… is not supported by the Phase 1 async lowering` | the instruction |

What is not supported by the Phase 1 async lowering: a future or a
handle as a parameter or a result, used as a value (passed, stored,
returned), read from memory, or coming from more than one call (a
future) or from the spawns of more than one function (a handle) — but a
handle may be stored into, and read back from, the slots of the
function whose spawns made it (§6); a handle in a static;
`.block()` on a handle; spawning a function whose result is affine;
closing an array of affine values; a closer that needs a generic
instance or reaches async code; a state with no fixed size.

## 15. Limits

| limit | value | where |
|---|---|---|
| `ASYNC_MAX_TASKS` | 8 | task slots in a program (the micro executor) |
| `ASYNC_MAX_SELECT` | 2 | arms of one `select` (the micro executor) |
| `EXEC_MAX_SELECT` | 16 | arms of one `select` (the full executor, docs/exec.md §14.8) |
| `EXEC_MAX_WAKERS` | 32 | wakers: static task slots plus dynamic pools (the full executor, docs/exec.md §14.3) |
| `ASYNC_MAX_POINTS` | 125 | suspension points of one async function (the tag's range) |
| `ASYNC_MAX_FIELDS` | 256 | fields of one state struct (`type_fields`) |
| `ASYNC_MAX_NEST` | 32 | nested states inside one another |
