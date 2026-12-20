# Asynchronous component calls

The component host schedules asynchronous tasks cooperatively. The calling
thread waits for a result or an error. Explicit [shared-everything
workers](THREADS.md#component-workers) can execute guest code in parallel. Inside the graph, guests can yield, run other work, wait for an
event and resume. This uses the [Component Model canonical ABI](https://github.com/WebAssembly/component-model/blob/main/design/mvp/CanonicalABI.md).
[Preview 1 native workers](THREADS.md) use a separate API.

## Invoke an async export

Use `wasi.call_component` for one call or [`wasi.with_component`](GRAPH.md)
for a sequence sharing the same state. The argument and result images use
the same layout as synchronous exports. For example, the
[callback fixture](test_async/tests/entry.wat) saves its argument in a
thread-local slot, yields, then returns the incremented value.

```gyr
use wasm
use wasm.wasi
use str

fn increment(binary: &[u8]) -> Result<(), wasm.Error> {
    var c = wasi.create()
    var out: [u8; >..] = []
    let deps: [wasi.Component; ..1] = []
    wasi.call_component(&mut c, binary, &wasm.DEFAULT_LIMITS, &deps,
        "", "plus", "\x29\0\0\0", &mut out)?
    assert(str.eq(&out, "\x2a\0\0\0"))
    Ok(())
}
```

[Component starts](GRAPH.md#component-starts-and-values) can also suspend.
The start runs before later initializers consume its return value.

## Guest execution

* A stackful lift returns through `task.return`. A suspended import saves
  the guest frames, labels, locals and operands above its call boundary.
  The scheduler restores them relative to the new caller's stack. The
  [worker example](test_async/tests/worker.wat) returns from an explicit
  thread after its implicit thread has already exited.
* A callback lift returns a packed instruction. The low four bits select
  exit (0), yield (1) or wait (2). The remaining bits identify the set
  to wait on. The callback receives the event code and two payload words.
  [This example](test_async/tests/wait.wat) waits for a subtask and reads
  its result from the caller's memory.
* An async lowering accepts up to four flat arguments. Larger tuples use
  a pointer. The caller supplies storage for nonempty results. An
  immediate return reports 2. Otherwise the low four bits are the
  starting or started status and the high bits identify the subtask.
  Keep the argument storage until the task starts and the result storage
  until it resolves.
* Backpressure postpones new async work in that instance. A caller can
  cancel queued work before it starts. Started work can handle cancellation
  in a callback. The caller receives a return or cancellation event before
  dropping the subtask. [Resource loans](RESOURCES.md) keep their owner
  alive through result delivery.
* Waitable sets collect subtasks and readable or writable
  [stream and future ends](STREAMS.md). Poll returns immediately. Wait
  suspends the caller if the set is empty. Error contexts carry a debug
  message across component boundaries.
* Component threads share the task and store. Each has two context slots.
  Thread creation through a core table, resume, suspend, yield and the
  combined resume and promote operations use the same scheduler.
* [Shared-everything workers](THREADS.md#component-workers) start with
  `thread.spawn-ref` or `thread.spawn-indirect`. A busy loop in the
  spawning guest can observe a worker's writes without an explicit yield.

## Bounds and verification

All work within a top-level invocation shares the VM fuel budget.
`wasm.Error.WaitLimit` reports a wait with no runnable work. This can
happen if an async function exits without resolving its task. A loop
that keeps yielding consumes fuel and can return `wasm.Error.Fuel`.

The scheduler supports 64 concurrent jobs, 32 nested calls, 2,048 task
records, 4,096 waitable handles and 8,192 saved stack entries across
parked jobs. Each frame, label or operand takes one entry. A session
retains issued waitable indices to reject stale handles. The
[component graph](GRAPH.md#bounds-and-tests) and [stream](STREAMS.md)
limits also apply. An adapter uses the address width of its selected
memory. This applies to stream buffers, error contexts, waitable events
and indirect results. [GC adapters](GC.md) use typed result cells for
async lowering, flattened values for `task.return` and three core results
for waitable-set events. These paths need no linear memory.

Run the regressions with the following command.

```sh
build/gyr test --locked --until 60s lib/wasm/test_async/tests \
    lib/wasm/test_async_lower/tests lib/wasm/test_tasks/tests \
    lib/wasm/test_streams/tests lib/wasm/test_values/tests lib/wasm/test_spawn/tests \
    lib/wasm/test_lanes/tests lib/wasm/test_gc_async/tests
```

Each binary fixture has a WAT source beside it. From a fixture directory,
regenerate and check a binary with `wasm-tools` 1.263.0.

```sh
wasm-tools parse wait.wat | wasm-tools strip -a -o wait.wasm
wasm-tools validate --features all wait.wasm
```
