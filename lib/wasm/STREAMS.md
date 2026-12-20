# Component streams, futures and error contexts

A component can exchange typed values through canonical streams and
futures. The runtime keeps each pending buffer's offset and canonical
options. When the other side is ready it lifts the payload from the
writer's memory, then lowers it into the reader's memory. The two sides
can use different string encodings, layouts and allocators.
[The transfer example](test_streams/tests/transfer.wat) passes a pending
future of a string to another component which reads it as UTF-16.

## GC buffers

The [draft GC ABI](GC.md) also accepts guest objects as buffers. A reader
using GC can receive values from a writer using linear memory and vice
versa. In [the mixed example](test_gc_async/tests/mixed.wat) a producer
writes an immutable UTF-8 array. One consumer reads into linear memory
and another into a GC result cell, both in UTF-16.

* GC stream reads and writes take the handle, a non-null array reference,
  an element offset and an element count. A read needs mutable elements
  and a write needs immutable elements. Reference elements are nullable
  for reads and non-null for writes. For an empty payload, pass only the
  handle and count.
* A GC future write takes the handle and the unpacked value. A GC future
  read takes the handle and a non-null reference to a one-field mutable
  struct. A reference field must be nullable. Only a successful read
  updates the cell. Empty futures require just the handle.
* GC wait and poll return three i32 values in order, the event code,
  handle and completion value. An empty poll returns three zeros.
* GC error contexts use non-null external references. Creation takes an
  encoded string array and the debug message operation returns a new
  array in the requested encoding.

Pending operations keep their buffers reachable across guest calls.
The [buffer fixture](test_gc_async/tests/buffers.wat) demonstrates how to
pass slices and consume events.

The [array constructors](test_gc_async/tests/arrays.wat) copy slices of
arrays, memory or tables into a fresh array of the declared core type.
Memory offsets are byte addresses. Array and table offsets count
elements. The offset uses the source memory or table address width,
and the element count is always i32.

## Ownership and progress

* `stream.new` and `future.new` return an i64 containing the readable
  handle in the low word and the writable handle in the high word.
  A component interface transfers ownership of the readable end. The
  sender's old handle becomes invalid. A readable end must be idle and
  detached from any waitable set before it can move.
* An async read or write returns `-1` when it needs to wait. Leave the
  buffer available until an event or cancellation returns ownership.
  A synchronous operation suspends the calling task so another task can
  supply a buffer. [The parked reader](test_streams/tests/park.wat)
  shows this pattern with a child task.
* For streams, the high 28 bits of a completion value give the number
  of elements copied. The low four bits indicate completion (0), a
  dropped peer (1) or cancellation (2). Cancellation can report partial
  progress. For futures, a successful operation always copies exactly
  one element and only the status is returned.
* `waitable-set.wait` and `waitable-set.poll` deliver stream read and
  write events as 2 and 3. Future read and write events use 4 and 5.
  The two event words are the handle and completion value.
* `forward` consumes a readable and writable end of the same type and
  connects their peers. Any outstanding buffers on those peers can
  exchange values immediately. A writable future must have completed
  or observed a dropped reader before it can be dropped.

A stream or future without a payload still counts elements. Its pointer
is ignored. For a typed payload the runtime checks alignment and bounds,
including for zero-length readiness probes. A component can rendezvous
with itself only for empty or numeric payloads. Types containing borrowed
handles cannot be sent through a stream or future.

## Error contexts

`error-context.new` stores a debug message. `error-context.debug-message`
writes it using the recipient's allocator and encoding. Each transfer
makes a separate handle to the immutable message. Dropping one handle
leaves the others valid.

A graph admits up to 1,024 records for stream and future ends, transfers
and error-context handles combined. The cumulative UTF-8 message limit
is 256 KiB. Released indices stay retired for the lifetime of the graph.
The normal graph, memory and I/O limits apply too.

Run `build/gyr test --locked lib/wasm/test_streams/tests` to check the
fixtures. To regenerate one, replace `streams` with its base name and run
the following commands in the tests directory.

```sh
wasm-tools parse streams.wat | wasm-tools strip -a -o streams.wasm
wasm-tools validate --features all streams.wasm
```

Run `build/gyr test --locked lib/wasm/test_gc_async/tests` for the GC
fixtures. Regenerate them with `sh lib/wasm/test_gc_async/tests/generate.sh`.
The script replaces placeholder instructions and the older GC option in
the output of wasm-tools 1.263 with their draft encodings.
