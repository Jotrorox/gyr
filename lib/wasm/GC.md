# Canonical GC adapters

The [GC ABI draft](https://github.com/WebAssembly/component-model/pull/773)
uses [core GC objects](REFS.md#garbage-collected-objects) to pass strings,
lists, records and variants between component functions. Use the `gc` option
on a lift or lower. The runtime checks the actual core function signatures,
including the element types of empty lists and the payload types of inactive
cases. The draft uses binary option `0x08` and infers the signature of a lower
from the component type. The [bridge fixture](test_gc_flat/tests/bridge.wat)
wraps a core function with a two-value result.

```wat
(type $pair (tuple u32 (list u16)))
(func $echo (param "v" $pair) (result $pair)
  (canon lift (core func $a "echo") gc))
(core func $go (canon lower (func $echo) gc))
```

Component hosts continue to supply and receive [canonical images](GRAPH.md#passing-values).
The adapter converts images to and from GC values. Only canonical bytes are
visible to the host. A [memory64 bridge](test_cm_gc/tests/mixed.wat) and
[WASI environment import](test_cm_gc/tests/host.wat) demonstrate mixed calls.

This implementation targets the [ABI](https://github.com/WebAssembly/component-model/blob/e2eac9d6c37d3bcf5b2fa597dd007ecbf3f0cb36/design/mvp/CanonicalABI.md)
and [binary encoding](https://github.com/WebAssembly/component-model/blob/e2eac9d6c37d3bcf5b2fa597dd007ecbf3f0cb36/design/mvp/Binary.md)
at revision `e2eac9d6`. The proposal is still evolving.

## Calling convention

The draft flattens records and tuples recursively in declaration order. A
synchronous call uses up to 16 core parameters and 16 core results directly.
[Wider calls](test_gc_flat/tests/spill.wat) take a single struct containing
one storage field per component parameter. A result wider than 16 values
uses its own storage type directly. A post-return function receives the
same values the core function returned.

An asynchronous lift uses the same parameter rules and either returns
an i32 callback status or has no core results for a stackful call.
`task.return` takes the flattened result as parameters, including the same
overflow rule as a synchronous result. An [asynchronous lower](test_gc_flat/tests/async.wat)
spills after four parameters. If there is a component result, the caller
also passes a mutable single-field struct to receive it. The core return
value is the packed i32 subtask status and index. See [streams and
futures](STREAMS.md) for GC buffers, events and error contexts.

## Storage

| Component value | GC field or array element |
| --- | --- |
| Boolean, s8, u8 | i8 |
| s16, u16 | i16 |
| s32, u32, char | i32 |
| s64, u64, f32, f64 | i64, f32, f64 as appropriate |
| Enum, flags | Smallest sufficient i8, i16 or i32 |
| UTF-8, UTF-16 | Reference to an array of i8 or i16 code units |
| Latin-1 + UTF-16 | Abstract array reference to an i8 or i16 array |
| List, fixed-length list | Reference to an array of the element storage type |
| Tuple, record | Reference to a struct in declaration order |
| Variant, option, result | Reference to the variant base struct |
| Own, borrow, error context | Scoped external reference, with a special case for local borrows |
| Future, stream | i32 waitable handle |

Flat arguments and results use i32 for packed integers. A [borrow](test_gc_flat/tests/borrow.wat)
passed back to the component defining its resource uses the resource's
representation directly. Resources can use i32, i64 and `(ref any)`
representations. GC resource intrinsics use prefix `0x48`.

Storage references are non-null. Ordinary arrays and structs have immutable
fields, a final type, no declared supertype and a singleton recursion group.
A [typed variant](test_gc_flat/tests/variant.wat) has its own recursion group
with an extensible base bearing an immutable discriminant and one final
subtype per case. The selected subtype and discriminant must agree. Each
case with a payload adds one immutable field.

The adapter checks string encodings, scalar ranges, fixed list lengths,
packed booleans and flag bits. For [compact strings](test_gc_flat/tests/compact.wat)
it can create a concrete storage type even when the guest only declares
`(ref array)`. A new string uses Latin-1 whenever all its characters fit.

Immutable objects retain their identity across compatible GC calls,
including [component starts](test_gc_flat/tests/starts.wat). Values
whose types contain handles require fresh storage. Values containing text
also require fresh storage when the encoding changes. Eligible children of
a rebuilt object can still be reused. Temporary roots protect objects across
conversion, suspension and return. Each image tracks up to 4,096 source
references. The guest heap holds up to 4,096 objects in 32 MiB. Type checks
use a depth limit of 32 and a budget of 16,384 nodes per signature.

## Earlier cm-gc encoding

The runtime also accepts the `wasm-tools` 1.263.0 option `0x09` with
`core-type` (`0x08`) on lowers. This profile preserves direct signatures
with one core argument per component parameter, up to 128, and one core
result per component result. The [encoding bridge](test_cm_gc/tests/bridge.wat)
uses UTF-8 in the caller and UTF-16 in the callee.

```wat
(core rec
  (type $s (array i8))
  (type $ty (func (param (ref $s)) (result (ref $s)))))
(core func $go (canon lower (func $echo) gc (core-type $ty)))
```

An opaque sum in this profile uses an empty struct. The runtime keeps a
checked private image keyed by its object identity. A fresh empty struct
has no known case and fails conversion. Each retained opaque sum uses one
heap object and its payload counts toward the 64 MiB image budget.

## Tests

Run the draft and compatibility tests together.

```sh
build/gyr test --locked --check-roots --until 60s lib/wasm/test_gc_flat/tests \
    lib/wasm/test_gc_resource/tests lib/wasm/test_gc_async/tests lib/wasm/test_cm_gc/tests
```

The [draft generator](test_gc_flat/tests/generate.sh) assembles the WAT
with `wasm-tools` 1.263.0 and replaces the GC option bytes. For the earlier
encoding, use `wasm-tools parse` followed by `wasm-tools strip -a`.
