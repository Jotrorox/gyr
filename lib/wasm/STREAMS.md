# Component streams, futures and error contexts

A component can exchange typed values through canonical streams and
futures. The runtime keeps each pending buffer's offset and canonical
options. When the other side is ready it lifts the payload from the
writer's memory, then lowers it into the reader's memory. The two sides
can use different string encodings, layouts and allocators.
[The transfer example](test_streams/tests/transfer.wat) passes a pending
future of a string to another component which reads it as UTF-16.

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
