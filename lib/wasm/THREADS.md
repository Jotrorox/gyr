# WebAssembly threads

The interpreter runs guest functions on native Gyr workers on macOS, Linux
and Windows. It implements the [WebAssembly threads instructions](https://github.com/WebAssembly/threads/blob/main/proposals/threads/Overview.md)
and the [legacy WASI Preview 1 thread-spawn ABI](https://github.com/WebAssembly/wasi-threads/blob/main/README.md).
[Component workers](#component-workers) run on the component scheduler
and share one store.

## Launch from Gyr

Use `init` for a module that defines a shared memory. Use `init_shared`
to grant a shared `env.memory` import. The VM provisions a zeroed wasm32
memory using the declared initial size and the smaller of the module and
host maximum. Shared memories require an explicit maximum.

```gyr
use wasm

fn four_workers(binary: &[u8]) -> Result<u64, wasm.Error> {
    var vm = wasm.create()
    wasm.init_shared(&mut vm, binary, &wasm.DEFAULT_LIMITS)?
    var results = [wasm.UNIT; 4]
    wasm.parallel(&mut vm, binary, "increment", &[1, 1, 1, 1], &mut results)?
    var counter: [u8; 4] = [0; 4]
    wasm.read(&vm, 0, &mut counter)?
    Ok(counter[0] as u64)
}
```

This example expects an `increment(i32) -> i32` export that atomically
adds its input to the initially zero i32 at address zero. The low byte
after four calls is 4. Each result contains the previous counter value.
The result array follows input order. Scheduling determines which input
observes each value.

`parallel` runs one fresh instance per input, sharing the VM's current
linear memory. Each instance has its own globals, table, stacks and fuel.
The worker module must declare compatible shared memory, may import
`env.memory` and must have no function imports. The named export takes
one i32 and returns zero or one value. The output slice must have the
same length as the input. All workers are joined before return, including
on errors. Memory growth and writes remain visible through the original
VM. Each instantiation applies its active data segments and runs its start
function, so use passive segments or a separate initialization step for
data that workers must initialize only once.

## Launch from Wasm

`run_threaded` takes a fresh VM, binary, limits, export name, typed
arguments and a maximum number of children. It opts into shared memory
and `wasi.thread-spawn` for this invocation. The main instance's final
memory, globals and passive segment state remain accessible afterwards.
For a Preview 1 command with WASI resources, use `wasi.run_threaded`.

| Entry point | Main export results | Additional allowed imports |
| --- | --- | --- |
| `run_threaded` | Zero or one | None |
| `run_threaded_with` | Zero or one | `Import` slice and handler |
| `run_threaded_many` | `Results` tuple | None |
| `run_threaded_many_with` | `Results` tuple | `MultiImport` slice and handler |

The `_with` functions append the import list and callback after the
child limit. Host ID `0xffffffff` and the name `wasi.thread-spawn` are
reserved. All guest functions support the VM's scalar and v128 types,
including multi-value blocks and functions. Multi-result host handlers
append ordered values to `Callback.results` and return `UNIT`.

The guest imports `wasi.thread-spawn(i32) -> i32` and exports
`wasi_thread_start(i32, i32) -> ()`. The host returns a positive thread
ID, or -1 if the child quota or available worker slots are exhausted.
A fresh instance starts with that ID and the original i32 argument.
Children can spawn more children subject to the same quota. A trap or
`proc_exit` cancels the group. Workers check cancellation between
instructions and while waiting. The caller handles host operations
serially with an exclusive borrow of memory. Handlers should bound their
own work and avoid blocking on guest activity.

## Synchronization and limits

A mutex per memory serializes atomic instructions, ordinary loads and
stores, SIMD and bulk transfers, growth, active data initialization and
host callback borrows. This gives sequential consistency, including for
mixed-width memory operations. Atomic instructions check natural alignment
both during validation and at the effective address. Out-of-bounds and
unaligned accesses trap. Atomic waits require shared memory. Notification
on private memory wakes zero waiters.

`memory.atomic.wait32` and `wait64` compare and register the waiter
under the same lock used by `memory.atomic.notify`. Waiters release that
lock while asleep. Each notification consumes at most its unsigned count
of waiters at the exact byte address. Wait results are 0 for notification,
1 for an unequal value and 2 for timeout. Negative timeouts have no guest
deadline. The sandbox charges one fuel unit per requested microsecond of
sleep rounded up, in slices of up to 100 microseconds. A wait traps with
`Error.Fuel` when its budget expires or `Error.WaitLimit` after five
seconds if the guest requested longer. Host scheduling can delay wakeup.

`MAX_THREADS` is 64. Each call to `parallel` accepts at most this many
inputs. For guest spawning the limit counts all children created over
the invocation. The main guest consumes one additional native slot.
Actual concurrency also depends on the program's Gyr thread configuration
and available host resources. Each worker pays the module's decoding and
execution costs independently. The linear memory limit applies once to
the group.

Run the tests with `build/gyr test --locked lib/wasm/test_threads/tests`.

## Component workers

The [component fixture](test_spawn/tests/spawn.wat) starts workers by
reference and by table index. Both run in the calling component store
and receive the single i32 or i64 argument declared by the worker type.
The [wide fixture](test_spawn/tests/wide.wat) checks i64 arguments and
64-bit table indices. `wasm-tools` 1.263.0 can assemble that draft form
but its validator requires the i32 form shown here.

```wat
(core type $start (shared (func (param i32))))
(core func $direct (canon thread.spawn-ref $start))
(core func $indexed (canon thread.spawn-indirect $start (core table $s "t")))
(core func $count (canon thread.available_parallelism))
```

The core module imports each intrinsic as a shared function. Direct
spawning accepts a nullable reference of the declared worker type.
Indirect spawning reads a live slot from a shared 32-bit or 64-bit
table of `(ref null (shared func))`. The table index and worker argument
have independent widths. Another instance can export the table. The
[linked fixture](test_spawn/tests/linked.wat) obtains its worker from a
typed global exported by a separate instance. A null reference, an
out-of-range slot or a signature mismatch traps.
Both forms return a positive worker ID and immediately make the
new worker runnable. Workers can spawn other workers. Traps propagate
to the enclosing component call.

The scheduler dispatches ready guests in parallel on native Gyr threads.
`thread.available_parallelism` reports the configured worker count (by
default the process CPU count), capped by the native thread slots and
the 64-job limit. A launch gate holds each batch until every started
thread has acknowledged its job. A batch can use fewer threads when
other callers occupy slots. The scheduler rotates through ready jobs
and returns `Error.Limit` if no worker can start.

Each thread has private locals, operands and control frames. Scalar and
SIMD computation, branches and direct guest calls can run concurrently.
A store mutex serializes reads, writes and atomic updates to live linear
memories, globals, tables, structs and arrays. Both sequentially consistent
and acquire-release operations use this stronger ordering. The
[object fixture](test_spawn/tests/objects.wat) exercises shared struct
and array fields, table exchange, global compare-exchange and shared
i31 values.

Each thread gets up to 8,192 units of the remaining invocation fuel. The
scheduler joins the batch before serving host calls, indirect calls,
waits, notifications, growth, bulk operations or GC allocation. This keeps
storage addresses stable while native threads borrow them. At a join the
scheduler charges the fuel used, saves the private stacks and pins their
GC roots. The calling thread can execute up to 256 register instructions on a
resumed job before it yields again. The [native batch fixture](test_lanes/tests/lanes.wat)
checks concurrent updates to memory64, arrays and packed structs alongside
SIMD, table access and tail calls.

An atomic wait parks only the waiting guest. Notification uses the
memory identity and byte address. If every guest is blocked, the
scheduler can sleep until the next finite deadline. An indefinite
wait with no possible progress returns `Error.WaitLimit`. The
[component scheduler limits](ASYNC.md#bounds-and-verification) apply
to the entire invocation, including its fuel and 64 active jobs.

For a standalone core module, `bind_shared_table` and
`bind_shared_table64` supply 32-bit and 64-bit shared table imports.
Use `SHARED_FUNCREF` with initially null slots, or `SHARED_EXTERNREF`
with shared external tokens. The [import fixture](test_spawn/tests/imports.wat)
also imports a mutable global supplied by [`define_shared_global`](GLOBALS.md).

Run the shared-everything tests with
`build/gyr test --locked --until 60s lib/wasm/test_spawn/tests lib/wasm/test_lanes/tests`.
