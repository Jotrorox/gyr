# Canonical GC adapters

A component function can pass strings, lists and records as typed
[core GC objects](REFS.md#garbage-collected-objects). Add `gc` to the
lift. A lower also needs a `core-type` that names the exact function
signature expected by the importing module. This [example](test_cm_gc/tests/bridge.wat)
uses UTF-8 in the caller and UTF-16 in the callee.

```wat
(core rec
  (type $s (array i8))
  (type $ty (func (param (ref $s)) (result (ref $s)))))
(core func $go (canon lower (func $echo) gc (core-type $ty)))
```

The host still passes and receives [canonical images](GRAPH.md#passing-values).
An adapter validates the concrete input and output types, including
children of empty lists. Conversions construct objects in the receiving
store. Neither an object token nor a guest pointer crosses through a
host image. See the [memory64 bridge](test_cm_gc/tests/mixed.wat) and
[WASI environment import](test_cm_gc/tests/host.wat).

## Representation

The primary profile follows the `cm-gc` binary options and direct function
signatures in `wasm-tools` 1.263.0. Each component parameter occupies one
core argument, up to 128. A component result occupies one core result.

| Component value | Core representation |
| --- | --- |
| Boolean, small integers, char, enum, flags | i32 argument, with boolean and 8-bit or 16-bit integers packed in fields |
| 64-bit integer, f32, f64 | i64, f32, f64 |
| UTF-8, UTF-16 | Array of i8 or i16 code units |
| List | Array of the element storage type |
| Tuple, record | Struct in declaration order |
| Variant, option, result | Reference to the sum's base struct |
| Handle, future, stream, error context | External reference |

A nullable declaration still requires a real object for a string, list
or record. Invalid UTF-8, unpaired UTF-16 surrogates, invalid scalar
values and mismatched field types fail the call. The adapter checks
types to a depth of 32 and a budget of 16,384 nodes per signature.
The guest heap holds up to 4,096 objects in 32 MiB. Temporary canonical
roots cover conversion, suspension and return. The host can copy packed
numeric arrays with `gc_new_numeric` and inspect their little-endian bytes
with `gc_numeric`. Reference arrays always use checked field access.

## Draft compatibility

GC conventions are evolving. The empty struct accepted by version 1.263.0
for a sum has no discriminant or payload fields. The runtime associates
its object identity with a checked private image for the session. A guest
can pass such a value through. A fresh empty struct has no known case and
fails conversion. Each retained opaque sum uses one heap object and its
payload counts toward the 64 MiB image budget.

The runtime also supports the following forms from the
[proposed GC ABI](https://github.com/WebAssembly/component-model/pull/773).

* [Typed variants](test_cm_gc/tests/variants.wat) use an immutable
  discriminant in the base and one successive subtype for each case.
  The selected subtype and the discriminant must agree. A case with a
  payload adds a second field.
* [Compact strings](test_cm_gc/tests/compact.wat) use an abstract array
  reference. The module declares packed i8 and i16 arrays. Latin-1 text
  uses the first, other text uses UTF-16. A concrete i8 declaration
  uses the byte-string encoding accepted by version 1.263.0.
* A [stackful call](test_cm_gc/tests/async.wat) can yield and pass its
  result to a GC `task.return` function. Explicit [direct signatures](test_cm_gc/tests/direct.wat)
  also support async component functions.

These three additional fixtures use forms the 1.263.0 validator rejects.
They exercise selected draft conventions, without claiming conformance
to every revision of the proposal. The [invalid element](test_cm_gc/tests/invalid.wat)
and [incompatible recursive group](test_cm_gc/tests/groups.wat) fixtures
are negative tests. Regenerate the binaries with `wasm-tools parse`
followed by `wasm-tools strip -a`. Run the tests with
`build/gyr test --locked lib/wasm/test_cm_gc/tests`.
