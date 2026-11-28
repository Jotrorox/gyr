# Threads on a host — the specification of `src/threads.c`, of thread programs in `src/opt.c`, `src/ir.c` and `src/driver.c`, of the thread runtime in `src/a64_rt.c`, and of `std/thread`

Phase 4, task 76. doc.pdf, "Cores and threads: separate programs, flat
messages": "A core N block and a #[thread] function are the same thing
at different tiers: an entry point compiled as its own program, with its
own data stacks and its own executor. Statics follow one rule: a static
belongs to the program that touches it, and a plain static reachable
from two programs is a compile error." On a host: "the number of thread
slots is fixed at startup … A slot freed by a worker that returned or
crashed can be reused, which is how a supervisor restarts one:
thread.spawn_contained(f) runs a worker whose trap or abort ends only
that worker, its message goes to whoever calls thread.wait(id, &mut why)
… A blocking C call … is wrapped by thread.blocking(fn), which runs it on
a reserved thread and awaits the result". Signals "are delivered to the
main program's thread only; the manifest sets the mask on every worker".

The plan's text: a `#[thread]` function is compiled as its own program,
which on a host means its own statics block (allocated at spawn and
addressed through the TLS base register the manifest names), its own
data-stack reservations, its own executor, and a stack sized by the
stack bound plus a guard; `thread.spawn(f)` is `clone3` with the
manifest's flags into one of the `[threads] max` slots; `qput`/`qget<T>`
are one bounded queue per flat type, futex-parked.

| piece | where | § |
|---|---|---|
| the thread fns, their form, `p->threads` | `src/threads.c` | §1 |
| how a thread fn is named; the statics rule between programs; flat queues | `src/calls.c` (`check_thread_progs`, docs/calls.md §7) | §1, §3, §6 |
| a program per thread: roots, link, names, its executor | `src/opt.c` (`pass_reach`), `src/ir.c` (`ir_link`), `src/driver.c` (`pipeline`, `has_async_main`) | §2 |
| `thread.start`, `qput`/`qget`/`qpoll`, `hal.host.end` | `src/ir_lower.c` (`thread_intrinsic`) | §2, §5, §6 |
| a thread program as main's context for the stack assignment | `src/stacks.c` (docs/stacks.md §3.3) | §7 |
| statics through the TLS base, the block, the descriptor, the runtime | `src/a64.c`, `src/a64_sel.c`, `src/a64_rt.c` | §4, §7 |
| the API, the slots, the queues' code; thread.blocking | `std/thread/thread.mt`, `os.linux.mt`, `os.macos.mt`; `std/thread/blocking/` | §5, §6 |
| `[threads]` | `src/comptime_io.c` (`toml_threads_key`, `ct_toml_threads`), `src/modreq.c` | §5.1 |
| `mote size`'s thread lines | `src/a64_out.c` | §8 |

## 1. The thread fn

    #[thread] fn worker() {
        loop {
            let job = thread.qget<Job>()
            if job.n < 0 { break }
            thread.qput(Done { n: job.n, digits: count_digits(job.n) })
        }
    }

On a host whose manifest's `CAPS.threads` is true, every `#[thread] fn`
of the program's modules is the entry of a **thread program** (§2).
`threads_check` (`src/threads.c`, after `host_check`) collects them in
module and declaration order into `p->threads` (at most
`THREADS_MAX_PROGS`, 16: `the program has more than 16 #[thread] fns
(THREADS_MAX_PROGS)`), program K being `p->threads[K - 1]`, and holds each
to its form, each an error at the function's name:

| error | when |
|---|---|
| `a #[thread] fn takes no parameters: what it works on comes through qget (docs/threads.md §1)` | parameters |
| `a #[thread] fn is not generic` | type parameters |
| `a #[thread] fn gives nothing back (its end is the thread's), or an i64 to thread.blocking; not T (docs/threads.md §1)` | a result other than nothing, `never` or `i64` |

An `async fn` may be a thread fn: its program runs the full executor of
its own (§2), as an item-form core block's does.

**How a thread fn is named.** A thread fn is never called: its program
starts it. `calls_check` refuses any use but as the argument of
`thread.spawn`, `thread.spawn_contained`, `thread.spawn_async` or
`blocking.start` (§5), at the use:

    error: worker is a #[thread] fn: its program starts it, through thread.spawn(worker) (spawn_contained, spawn_async) or blocking.start(worker), and nothing calls it or takes its value otherwise (docs/threads.md §1)

On a part, and without a target, `#[thread]` keeps its Phase 1 meaning:
the function is an entry point of the one program (docs/passes.md §2),
and nothing else.

## 2. A program per thread

`pipeline` (`src/driver.c`) runs every IR stage once for fn main's program
and once per thread program (`ir_program.thread` = K), as it does per core
block (docs/cores.md §2), then links each into main's with `ir_link`. A
thread program's only root is its thread fn (`pass_reach`); main's program
no longer roots the thread fns. So each has its own reachability, its own
instances, its own inlining and constant folding, and its own copy of
every function both programs use. A thread fn named by `thread.spawn` is
no call and no value in the spawner's program: the lowering makes it the
intrinsic `thread_start` with the program's number (§5), so nothing of the
thread program is lowered into the spawner's.

- **Names.** `ir_link` renames a thread program's functions `threadK.F`
  (`ir_func.thread` = K) and a static it adds `threadK.X` where the name
  is taken.
- **Its executor.** An async thread fn is its program's `async fn main`
  (task 0, `IRF_MAIN`) and `exec.full.run` (`IRF_START`) its entry, on the
  host's full executor, with its own task table, waker numbering, timer
  queue and wake source (its own kqueue or epoll instance: `os.wake`'s
  `SOURCE` is a static of the standard library, one per program). The
  driver loads `exec.full` when some async fn main or async thread fn
  needs it (`has_async_main`'s bit 5); each program runs an executor only
  when its own root is async, so a plain thread fn's program runs none
  (`event.executor()` folds to false there) whatever main's does, and a
  plain `fn main` beside async threads runs none either. When an async
  thread fn's task ends, or nothing can wake its tasks again, its
  **thread** ends: `hal.host.end(status)` (`std/hal/host/host.mt`) is the
  IR's `exit` in main's program and `thread_exit` in a thread program, and
  `exec.event`'s `main_end` and `exec.full`'s `idle` on a host end with
  it.
- **Statics.** Each static of a thread program is one of main's — an
  immutable static (one address both read), a shared static (the slots
  and the queues, §5, §6) — or the thread program's own, which `ir_link`
  appends with `ir_static.thread` = K (`mote ir` prints `(thread K)`): the
  standard library's mutable statics (an executor's, a wake source's), the
  async lowering's, and a thread program's own `static var`s. Those are
  its threads' blocks' (§4): every thread started from the program has its
  own copy, from the program's initial values. The data stacks' tops and
  region of a thread program are its own too (its `ds.*` statics are not
  merged by name), so each thread has its own data stacks (§7).
- **Signals.** A thread program binds no vector, `the program of thread
  NAME binds V; signals are delivered to main's program, and a thread
  program handles none (docs/threads.md §2)`: an `#[isr(SIG)]` fn is
  main's, and signals are masked on every worker (§7).
- **Entries.** `ir->thread_entry[K]` is the function the runtime calls on
  a new thread: the thread fn, or its program's `exec.full.run`.

`mote ir` prints the linked program: a thread program's functions are the
`threadK.` ones; with `-v` each program's passes report in turn, a thread
program's after `the program of thread NAME:` (test/ir/host_threads.mt).

## 3. The statics rule

`calls_check` (docs/calls.md §7) walks the call graph once per program:
main's from main, every ISR and the trap hook; thread program K's from
its thread fn. A walk enters no thread fn but its own root (a thread fn's
name only starts it, §1). A static of the program's own modules that two
programs reach is refused, at the second program's first use, unless it
is immutable:

    error: static var 'COUNT' is touched by two programs, main (main -> bump) and thread worker (worker -> bump); each thread runs a program of its own, so a static belongs to one of them: what two programs share crosses through qput and qget (docs/threads.md §3)

and for an `Atomic<T>` or `Critical<T>`: `'READY' (Atomic<bool>) is
reached by two programs, main (main) and thread worker (worker); Atomic
and Critical serve a signal handler and its program, not two threads:
what two programs share crosses through qput and qget (docs/threads.md
§3)`. The standard library's mutable statics are each program's (its
code is compiled into each), so two programs reaching one is no error,
as between cores; the standard library's `shared` statics (std.thread's
slots) are one, at one address.

## 4. Statics through the TLS base

A thread program's own statics (§2) live in its **block**, allocated when
a thread of it starts (§7) and addressed through the thread's TLS base B:

    B + 0    the thread's slot (std.thread's Slot, §5)
    B + 8    its data stacks' mapping (0: none), B + 16 that mapping's length
    B + 24   its stack's guard, B + 32 its stack's lowest byte, B + 40 its top
    B + 48   the entry the runtime calls
    B + 56   the program's number K
    B + 64   the program's statics (A64_THREAD_HEADER = 64)

The AArch64 backend gives each static an offset in its program's block
(`place_statics`, in the order the IR lists them, each aligned as in
`.data`, a page or more on a page) and lowers the IR's `global` of it to
the base and an add, with x17 as the scratch register:

- **linux-aarch64** (`tls_reg: "tpidr_el0"`): `mrs xd, tpidr_el0; add xd,
  xd, #(64 + off)`. `clone3` sets the register (`CLONE_SETTLS`, §7); main's
  thread has it 0, as the kernel starts a process.
- **macos-aarch64** (`tls_reg: "tpidrro_el0"`): the register is the
  thread's TSD array, which user code cannot write; `_start` makes one
  pthread key (`pthread_key_create`) into `__mote_tkey`, and a thread's
  entry sets its value to B (`pthread_setspecific`), so a static is `mrs
  xd, tpidrro_el0; and xd, xd, #~7; adrp x17, __mote_tkey; add; ldr x17,
  [x17]; ldr xd, [xd, x17, lsl #3]; add xd, xd, #(64 + off)`, the TSD slot
  read as `pthread_getspecific` reads it.

A thread program's data-stack region is no static: its `global` reads
`[B + 8]`, as main's reads `__mote_ds` (docs/host.md §13.1). The initial
bytes of a program's statics, up to the last that is not zero, are its
**template**, which its descriptor carries (§7); a static whose initial
value holds a reference is refused as in `.data`. `mote size` prints each
program's block (§8); `mote run --statics` writes main's statics only (a
thread's are its block's, gone with it).

## 5. `std.thread`

    use thread

    #[thread] fn worker() { … }

    fn main() -> u8 {
        let t = thread.spawn(worker).unwrap()
        thread.join(t)
        0
    }

| item | what |
|---|---|
| `spawn(f: fn()) -> Result<Thread, Full>` | starts a thread of f's program in a free slot; `Err(Full)` when every slot is taken (`errno` 0) or the OS refuses (its errno) |
| `spawn_contained(f: fn()) -> Result<Thread, Full>` | the same, and a trap in that thread ends only the thread: its reason goes to its slot (§7) |
| `spawn_async(f: async fn()) -> Result<Thread, Full>` | a thread of an async thread fn's program, on its own executor (§2) |
| `join(t: Thread)` | waits until t's thread has ended, frees its slot and its memory |
| `wait(t: Thread, why: &mut Why) -> bool` | the same, and says how it ended: true when f returned; false when it trapped, `why.trapped` true and `why.reason` the trap's reason, `thread.name(&why)` its name (`bounds`, `unwrap`, `overflow`, `stack`, …, as `mote: trap:` names it) |
| `cores() -> u32` | the CPUs the process may run on (Linux: `sched_getaffinity`'s mask; macOS: `hw.activecpu`) |
| `workers() -> u32` | `[threads] workers`, or `cores()` when it is `"cores"` or not given |
| `MAX`, `QUEUE` | `[threads] max` and `queue` (§5.1) |
| `qput<T>(v: T)`, `qget<T>() -> T`, `qpoll<T>(out: &mut T) -> bool` | the typed queues (§6) |

`Thread { slot, gen }` names a slot and the generation of its thread; a
`join` or `wait` of a slot that is free again traps (reason `unwrap`).
`std.thread` declares `REQUIRES: Str = "threads"` (a part has no
threads); on Windows its OS file is `os.windows.mt` (task 92: WaitOnAddress, a
join by the thread's handle; docs/windows.md §4.6, §5.7).
`spawn` is a keyword: the parser takes `fn spawn` as a function's name
(std.thread's, called only as a member, `thread.spawn(worker)`), and
`async fn(…)` is the type of an async fn's value (`spawn_async`'s
parameter); both print back as written.

**The slots** are one shared static of the standard library, `static
SLOTS: shared Slots`, which every program reaches at one address; `MAX`
slots. A slot (a `#[sync]` struct, written through any reference by
std.thread's functions alone) is laid out as the runtime reads it:

| offset | field | written by |
|---|---|---|
| 0 | `state: Atomic<u32>`: 0 free, 1 running, 2 returned, 3 trapped | claim (1), the thread's end (2, 3, with release), join (0) |
| 4 | `tid: Atomic<u32>` | Linux: the kernel, set at `clone3` (`CLONE_PARENT_SETTID`), cleared and futex-woken when the thread is gone (`CLONE_CHILD_CLEARTID`); macOS: 1 while the pthread is joinable |
| 8 | `reason` | a contained thread's trap |
| 12 | `flags` (bit 0: contained) | claim |
| 16 | `notify` (a descriptor + 1, 0: none) | claim (thread.blocking) |
| 20 | `gen` | claim |
| 24 | `result: u64` | the thread's end: what its fn gave (x0) |
| 32, 40 | `map`, `map_len` | spawn: the thread's mapping |
| 48, 56 | `ds`, `ds_len` | spawn: its data stacks' mapping |
| 64 | `handle` | spawn on macOS: the `pthread_t` |

`spawn` claims a free slot under the slots' lock (taken by `swap`, as
the queues' lock is, §6), then calls `thread.start(f, slot)`, an
`#[intrinsic]` whose `f` names a thread fn (through spawn's expansion,
which binds its fn parameter to the function): the IR's `intrinsic
thread_start.NAME(slot)`, its `k` the program K, which the backend
expands to `__mote_thread_spawn(K, slot)` (§7). `join` and `wait` wait
for the thread's end — on Linux a futex wait on `tid` until the kernel
clears it (a shared futex: the kernel's wake at a thread's end is
`FUTEX_WAKE`, not `_PRIVATE`), after which the thread can no longer touch
its stack; on macOS `pthread_join` — then `thread.reap(slot)` (`intrinsic
thread_reap`: the thread's mappings unmapped) and the slot is free.

### 5.1 `[threads]`

    [threads]
    max = 64           # the slots, 1 to 1024 (THREADS_MAX_SLOTS)
    workers = "cores"  # what thread.workers() gives: a number, or "cores"
    queue = 256        # the values each type's queue holds, 1 to 65536 (THREADS_MAX_QUEUE)

`modules_configure` (`src/modreq.c`) reads them before anything is
resolved (`ct_toml_threads`) and writes them into `thread.MAX`,
`thread.WORKERS` (0 for `"cores"`) and `thread.QUEUE`, as it writes
`[memory] net` (docs/net.md §3); the full reader refuses anything else:
`[threads] max is at most 1024 (THREADS_MAX_SLOTS)`, `[threads] workers
must be a positive integer or "cores", not "X"`, `unknown key 'K' in
[threads]; expected max, workers or queue`. test/threads/proj: three
slots, a fourth spawn `Err(Full)`, ten values through a queue of four.

### 5.2 `thread.blocking`

    use thread.blocking

    #[thread] fn query() -> i64 { … a C call that blocks … }

    async fn main() {
        let rows = await blocking.finish(blocking.start(query).unwrap())
    }

A module of its own (it waits in the executor's wake source, `os.wake`,
which std.thread itself does not need, so a program that only spawns
pulls in no part of std.os). `blocking.start(f)` makes a pipe
(`os.sys.pipe`), claims a slot whose `notify` is the pipe's write end and
starts f's program on it (`intrinsic thread_start`, the fn giving an
`i64`), giving an affine `Blocking`; `await blocking.finish(b)` awaits the
read end (`os.wake.ready`: the executor sleeps in its wake source while f
runs, its other tasks running on) until the slot is no longer running,
then joins the thread, frees the slot, closes the pipe and gives what f
gave. The thread's end stores its result and state first and writes the
byte after, so the reader never sees the byte without the state. Each
call takes a slot, counted against `max`. A trap in f ends the program,
as a plain spawn's does. (An async fn with a fn parameter cannot be
awaited — it is expanded at its call — so the start and the await are two
calls.)

## 6. The typed queues

`qput(v)` sends a flat value to the one queue of its type; `qget<T>()`
takes the oldest value of T's queue, waiting while it is empty;
`qpoll<T>(&mut out)` takes one if there is one. Every program reaches the
same queue: a value one thread puts, any other takes, main included (so a
program that sends jobs and results of one type takes its own jobs back:
give each direction a type of its own). What crosses must be flat, as
between cores (docs/cores.md §4, `cores_not_flat`): `calls_check` refuses
a type with a reference at any depth, a growing array, an affine value,
at the call:

    error: qput's T crosses threads, and what crosses must be flat, with no reference at any depth: Job.name is a reference (a string) (docs/threads.md §6)

**The queue of T** is two shared statics the lowering makes on first use
in each program (`thread_queue`), without a declaration, merged by name
when the programs are linked (`(shared)` in `mote ir`): `thread.q.T`
(std.thread's `QHead`: the lock, the head, the length, two sequence words
and the waiting counts) and `thread.q.T.buf`, `[T; QUEUE]`. `qput<T>(v)`
lowers to

    %i = call @thread.put_begin(%head)     // waits while full; the lock held
    %e = elem %buf, %i
    store v -> %e                          // memcpy for an aggregate
    call @thread.put_end(%head)            // length + 1, unlock, wake a getter

and `qget<T>()` to `get_begin`, a load of `buf[i]` into the destination,
`get_end`; `qpoll` to `poll_begin` (no wait: `QUEUE` when empty, the lock
not held) and the same. The lock is a futex mutex taken by exchange alone
(0 free, 1 held, 2 held with waiters: Drepper's, the AArch64 backend's
`swap` being `ldaxr`/`stlxr`, acquire and release, so the copy inside it
is ordered); a full or empty queue waits on its sequence word
(`FUTEX_WAIT_PRIVATE` on Linux, `__ulock_wait` with `UL_COMPARE_AND_WAIT`
on macOS, both through the manifests' `sys_futex` and `sys_ulock_*`) and
is woken by the other side's end when a waiter is counted. A value is
copied once in and once out.

**The exclusive loop** (`gen_atomic`, `src/a64_sel.c`) keeps its four
registers apart: the old value in x16, the address where it is (x17 when
it needs a scratch register), the operand, and `stlxr`'s status, which
the architecture forbids to be the stored value or the address. An add,
sub, or or and loads an operand that needs a scratch register again at
the top of each attempt, so its register is the status once the new value
is made; a swap whose address and operand both hold scratch registers
saves x30 on the stack around the loop and uses it for the status. Until
task 76 a swap there gave the status (0) for the old value, and an add
stored the status register as its value: harmless while no two threads
shared a word, but a lock that excluded nobody once they did (about one
run in thirty of the threaded Mandelbrot, built for speed, hung; test/
threads/contend, with `opt = "speed"`, hangs every time on such a
compiler).

## 7. The runtime

The AArch64 backend emits, for an image with thread programs:

- **The descriptor** of each program K (rodata, `a64_thread_descs`;
  `finish_threads` patches the first word after the helpers): +0 its
  stack (the bound of what its entry calls, docs/host.md §13.2's
  `fn_depth`, plus `A64_STACK_MARGIN` and `A64_THREAD_RT_STACK`, 1088
  bytes, the entry helper's frame and its import stubs, a page multiple;
  `A64_STACK_DEFAULT` when unbounded), +8 its block's bytes (a page
  multiple), +16 its template's length, +24 its data stacks' mapping
  (`[memory] data`'s region, a page multiple; 0 when the program uses no
  data stack), +32 K, then the template.
- **`__mote_thread_spawn`** (x0 K, x1 the slot): maps `[altstack 64
  KB][guard 64 KB][stack S][block]` in one anonymous mapping, the guard
  `PROT_NONE`; copies the template into the block after its header and
  writes the header; maps the program's data stacks (`MAP_NORESERVE`,
  their guards `PROT_NONE`, the layout `_start` gives main's, docs/host.md
  §13.1) when it has any; writes `map`, `map_len`, `ds`, `ds_len` into the
  slot; blocks every signal but the synchronous ones (SIGILL, SIGTRAP,
  SIGBUS, SIGFPE, SIGSEGV) around the creation, so the new thread starts,
  and stays, with them blocked: signals land on main's thread; and creates
  the thread:
  - **Linux** (`ThreadModel.Clone3`): `clone3` with `CLONE_VM | CLONE_FS |
    CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM |
    CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_CLEARTID`, both tid
    words the slot's `tid`, the stack `[stack S]`, tls B; the child, on its
    new stack (sp = B) with fp and lr 0, branches to `__mote_thread_entry`
    with B.
  - **macOS** (`ThreadModel.Pthread`): `pthread_create` with an attribute
    whose stack is `[stack S]` (`pthread_attr_setstack`), the start routine
    `__mote_thread_entry` and B its argument; the `pthread_t` into
    `handle`, `tid` 1.
  It gives 0, or −errno with the mappings unmapped again (−ENOMEM when a
  mapping fails, −EINVAL for no such program).
- **`__mote_thread_entry`** (x0 = B): on macOS sets the key's value to B;
  installs the thread's alternate signal stack (the mapping's first 64
  KB); in a profiling image calls `__mote_prof_thread` (SIGPROF let
  through, the perf source's counter: docs/prof.md §2); calls the entry (`[B + 48]`); and ends the thread with state 2 and
  what the entry gave.
- **`__mote_thread_exit`** (x0 the state, x1 the result): the result,
  then the state into the slot (`stlr`), one byte to `notify − 1` when
  set, then `exit` (Linux: the thread alone; the kernel clears `tid` and
  wakes the joiner once the thread is gone) or `pthread_exit` (macOS). On
  main's thread (no block) the process ends instead.
- **Traps.** `__mote_trap` first calls `__mote_thread_trapped` (x0 the
  reason): on a contained thread it stores the reason and ends the thread
  with state 3, writing nothing; anywhere else it returns, and the trap is
  the process's as before (its line, `--statics`, exit 128 + reason: a
  trap in a thread spawned plainly ends the program). A guard-page hit and
  a failed root check write their line and then ask the same
  (`emit_trap_end`).
- **The guard handler and the root check on a thread.** The image
  installs the guard handler whenever it has thread programs. On a thread
  (its TLS base set) `__mote_sigsegv` checks the thread's stack guard and
  data stacks' guards from its block — `mote: trap: stack: the stack of
  thread NAME ran into its guard page`, `… data stack K of a thread ran
  into its guard page` — and `__mote_root_where` names the thread's stack
  (a live frame, below sp, its guard) and its data stacks against its
  program's tops in its block; main's otherwise, as docs/host.md §13
  says.
- **`__mote_thread_reap`** (x0 the slot): `munmap` of `map` and `ds`.

**Data stacks on a thread.** stacks.c (docs/stacks.md §3.3) assigns a
thread program's growing arrays as main's context: nothing preempts a
thread within its program, and each thread maps a whole region of its own
in the image's layout, with its own tops, so one function's arrays may be
on stack K in main's program and in a thread's without meeting.

## 8. `mote size`

A host image with thread programs prints one line per program after the
table:

    thread worker: stack 4096 bytes (the frames' bound 112 and 1344 more, a page multiple), a guard of 65536 bytes below; 4096 bytes of block (64 of header, 4 of statics, 1 initialised)

## 9. What stays out

- **x86-64** runs them since task 69: `clone3` with the block as
  `fs_base` (docs/x64.md §6.4); test/threads/run.sh's linux-x86_64 leg.
- **Windows** (`ThreadModel.CreateThread`) since task 92: `CreateThread`, the
  block in a TLS slot (docs/windows.md §4.6); test/threads/run.sh's
  windows-x86_64 leg through MOTE_WINDOWS.
- **io_uring per thread** is task 75's: each thread program's wake source
  is already its own (§2), which is where a ring slots in.
- No thread scheduler, no locks between programs, no shared memory
  beyond the shared statics of the standard library (the slots and the
  queues).

## 10. Tests

`test/threads/run.sh MOTE ROOT` (./test/run.sh's `threads`) builds every
program of `test/threads/` for each AArch64 host that runs here (natively,
or linux-aarch64 in `MOTE_CONTAINER`), plain and with `--check-roots`
(which stays silent: the same output), and compares its output with
`NAME.HOST.expected`: `spawn.mt` (four workers, jobs and results through
the queues, each thread's statics its own, the slots used again),
`supervisor.mt` (a contained worker trapping three ways, restarted by a
supervisor until it returns; `wait`'s reasons; `qpoll`), `blocking.mt`
(two `thread.blocking` calls awaited while the executor ticks),
`async.mt` (a thread program on its own executor, twice), `stacks.mt`
(three workers on their own data stacks at once), `proj/` (`[threads]`),
`contend/` (eight workers and 40 000 jobs through two queues, built for
speed: the case of the exclusive loop's registers, §6);
`guard.mt` plain only (a contained worker into its stack's guard, then a
plain worker's trap ending the program with 128 + bounds). It also runs
Goose's threaded Mandelbrot (`bench/goose/mandel.mt`) at its small size,
plain and with `--check-roots`, its lines against Goose's
(`bench/goose/expected/mandel.small`), with as many threads as the host's
CPUs (10 natively here, 5 in the container). The refusals are golden
`mote check` cases: `err_static.mt` (a plain static and an Atomic of main
and a worker), `err_call.mt` (a thread fn called and taken as a value),
`err_flat.mt` (queues of types with references), `err_form.mt`. `test/ir/host_threads.mt` shows the intrinsics and the
linked programs.

**The threaded Mandelbrot** (`bench/goose/mandel.mt`, Goose's
`samples/23_mandelbrot_threads.goose` at 1838de45; `bench/goose/threads.txt`
its sizes): one job per row through `qput`/`qget`, `thread.workers()`
workers, the rows checked against a serial render. `bench/goose/run.sh`
runs it at its small size against Goose's lines in check mode, and in
compare mode as a row of its own after the sixteen's geometric mean; its
number is in bench/goose/results.md.
