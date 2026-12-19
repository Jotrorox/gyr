# Imported globals

A `wasm.GlobalStore` links WebAssembly globals by module and field name.
Create one store for a group of instances. Register a value from the host
or expose a global exported by another VM.

```gyr
var store = wasm.global_store()
wasm.define_global(&mut store, "host", "offset", wasm.i32_value(32), false).unwrap()

var producer = wasm.create()
wasm.init(&mut producer, first, &wasm.DEFAULT_LIMITS).unwrap()
wasm.export_global(&mut producer, &mut store, "source", "counter").unwrap()

var consumer = wasm.create()
wasm.init_globals(&mut consumer, second, &wasm.DEFAULT_LIMITS, &mut store).unwrap()
let value = wasm.call_globals(&mut consumer, &mut store, "increment", &[]).unwrap()
let counter = wasm.shared_global(&mut producer, &mut store, "counter").unwrap()
```

Here `first` exports a mutable global named `counter` and `second` imports it
as `source.counter`. The consumer can also import the immutable `host.offset`
for a global initializer or an active data or element segment offset.
`export_global_as(&mut vm, &mut store, export_name, module, field)` lets the
import name differ from the original export.

## Linking and calling

* `init_globals` accepts global imports. `init_globals_with` additionally takes
  a slice of `MultiImport` function bindings and a start-function handler.
  The store must contain each requested module and field with matching
  value type, mutability and shared attribute. Use `define_shared_global`
  for imports declared `(shared ...)`. The argument list matches
  `define_global`. Missing and mismatched imports return
  `Error.MissingImport` and `Error.Signature` respectively.
* `call_globals` returns a single value or `UNIT`. `call_many_globals` returns
  every result, and `call_globals_with` additionally takes a host function
  handler. Use these on both sides of any mutable linkage. A call without
  the required store, or with a different store, returns `Error.State`.
* `read_global` and `write_global` access a store entry by module and field.
  `shared_global` and `set_shared_global` access a VM export by name with
  the store attached. Local and immutable exports remain readable through
  `global`.
* Mutable aliases and re-exports reference one slot. The store is borrowed
  exclusively during execution. Updates are visible across calls, including
  writes made before a trap. The VM retains no addresses into the store.
  Preview 1 native workers have independent globals. In a component,
  [shared-everything workers](THREADS.md#component-workers) access the
  same shared globals and can use atomic read-modify-write instructions.

The store supports i32, i64, f32, f64, both lanes of v128, externref tokens
and null funcref. Use [linked instances](LINKING.md) to share globals
containing non-null function references. A store
holds up to `MAX_IMPORTS` names including aliases. Module and field names may
each contain up to 256 bytes. Constant expressions can use previously
defined immutable globals and wrapping integer addition, subtraction and
multiplication. Their evaluation stack holds 256 values.

Run `build/gyr test --locked lib/wasm/test_globals/tests` for the
`simd_linking` modules, aliasing, initializer, trap, store identity and
host callback tests.
