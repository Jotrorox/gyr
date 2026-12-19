# References, calls and tables

Use `wasm.externref(token)` to pass an opaque host identifier. Zero
represents null. The host owns the object registry and decides which
operations the guest may request with each identifier. Prefer a registry
index over a native address. No guest instruction dereferences the token.

Use `wasm.null_func()` for a null function and
`wasm.function_ref(&vm, "name")` for an exported function. Function
references carry a process-local store identity and a function index.
Treat the bits as opaque. Link instances in one VM to pass references
between them. An unrelated VM rejects a foreign token even if it has
loaded the same binary. To share tables between previously independent
VMs, [join them](LINKING.md#join-two-running-vms) and translate any saved
peer references with `joined_function`.

## Share a live table between instances

A VM owns the code, tables, globals and memories of every linked
instance. `init` loads instance zero. `instantiate` adds a new instance,
checks the requested imports and selects its exports for subsequent
calls. The same table can have a different name in each instance.

```gyr
use wasm

fn deny(cb: &mut wasm.Callback) -> Result<wasm.Value, wasm.Error> {
    Err(wasm.Error.Host)
}

fn share(vm: &mut wasm.VM, owner: &[u8], guest: &[u8]) -> Result<wasm.Value, wasm.Error> {
    wasm.init(vm, owner, &wasm.DEFAULT_LIMITS)?
    let links = [wasm.Link {
        module: "env", name: "dispatch", instance: 0, field: "handlers"
    }]
    let imports: [wasm.MultiImport; ..1] = []
    let id = wasm.instantiate(vm, guest, &wasm.DEFAULT_LIMITS, &links, &imports, deny)?
    let f = wasm.instance_function(vm, id, "handler")?
    wasm.table_set_in(vm, 0, "handlers", 0, f)?
    wasm.table_get_in(vm, id, "dispatch", 0)
}
```

This example expects an empty VM and an owner module exporting a function
table with at least one entry. The guest imports that table as
`env.dispatch`, reexports it as `dispatch`, and exports a compatible
`handler`. Both instances now see that guest function at index zero.
The host can call the returned reference with `call_ref` while the VM is
alive. Use `call_ref_with` for a function that needs host imports.
Each function sees its own instance's globals and memories, even on a
nested indirect call to another instance.

* `table_size_in`, `table_get_in`, `table_set_in` and `table_grow_in`
  take the instance index before the export name. They leave the current
  selection unchanged. Use `select_instance` to change it.
* Shared tables have one element type, size and maximum. Types must match,
  including nullability and the structural signature of a typed function
  table. The current size must satisfy the import minimum. The owner's
  maximum cannot exceed the import maximum.
* Changes are visible immediately, even during calls between instances.
  Overlapping active segments apply in declaration order. Validation and
  bounds failures leave the original tables intact. A trap in the start
  function preserves preceding writes, including newly stored functions.
* The host growth methods take a count and initial reference. They return
  the old size or `Error.Limit`. Guest `table.grow` returns the old size
  or `-1` in the table's index type. Aliases use the same allocation and
  count once against the store's slot budget.

## Tables from Gyr

```gyr
use wasm

fn install(binary: &[u8]) -> Result<wasm.Value, wasm.Error> {
    var vm = wasm.create()
    let ids = [wasm.externref(17), wasm.externref(0)]
    wasm.bind_table(&mut vm, "env", "ids", wasm.EXTERNREF, &ids, 16)?
    wasm.init(&mut vm, binary, &wasm.DEFAULT_LIMITS)?
    let handler = wasm.function_ref(&vm, "handler")?
    wasm.table_set(&mut vm, "handlers", 0, handler)?
    wasm.table_get(&vm, "handlers", 0)
}
```

This example expects an imported `env.ids` table compatible with two
externref entries and a maximum of 16. The module exports a function
named `handler` and a compatible function table named `handlers`.

* Call `bind_table` before initialization. The VM copies the provided
  entries. A funcref binding must start with null entries. The guest may
  populate it with active segments during instantiation.
* Repeated imports of the same module and field in one VM alias the
  same table. Changes and growth through either index are visible to
  the other. To share the resulting table with a second instance, export
  it and link the export with `instantiate`.
* After initialization, `table_size`, `table_get` and `table_set`
  resolve an exported table by name. Invalid indices return
  `Error.Bounds`. Setters check reference type, nullability and
  function signature before modifying a slot.
* Host import signatures can use `FUNCREF`, `EXTERNREF`, `STRUCTREF`,
  `ARRAYREF` and abstract heap types. A typed
  function reference appears as `FUNCREF` in a host callback.
  The interpreter checks the declared guest type when values return.

## Guest instructions

Functions, block parameters, results, typed selects, globals, locals,
tables and element expressions accept nullable and non-null references.
The validator checks that non-defaultable locals have been assigned
before use. It recognizes recursive groups of function, struct and array types
and allows forward references within a group. An indexed type retains
its position within the group. Declared supertypes must precede their
subtypes. Immutable fields are covariant and mutable fields invariant.

The interpreter implements `ref.null`, `ref.is_null`, `ref.func`,
`ref.as_non_null`, `ref.eq`, `br_on_null`, `br_on_non_null`, direct,
indirect and reference calls, and all three tail-call variants.
Tail calls replace the current frame. The interpreter checks an indirect
callee's signature and traps on a null or mismatched target.

Table instructions include `get`, `set`, `size`, `grow`, `fill`,
`copy`, `init` and `elem.drop`. All eight element segment encodings
are supported, including passive and declarative segments. Range checks
precede writes. Overlapping copies preserve the source entries. Bulk
operations charge fuel per slot, including existing slots moved during
growth.

Use `bind_table64` for i64-indexed imports and `bind_table` for i32.
`table_address_type(&vm, instance, name)` reports the index type of an
exported table. Links and VM joins must match index types. Table64 uses
i64 indices for active element offsets, table instructions and indirect
calls. The source and length of `table.init` remain i32. A mixed-width
`table.copy` takes each table's own index type and an i32 length.

Workers keep independent tables. At the end of a threaded run the main
instance retains its changes, growth, function identity and dropped
element state.

## Garbage-collected objects

The guest can allocate structs and arrays in functions and constant
expressions. It can read and write mutable fields, sign-extend or
zero-extend packed fields, fill and copy arrays, and initialize arrays
from passive data and element segments. The interpreter supports
`ref.i31`, both i31 extraction modes, `ref.test`, `ref.cast`, both
cast branches and conversion between internal and external references.
A failed cast or null dereference traps with `Error.IndirectCall`.
Array bounds failures return `Error.Bounds`.

A host can construct values for a specific guest signature. For example,
this helper builds an array of two i32 values for the first parameter of
an exported function. The caller owns the returned root.

```gyr
use wasm

fn pair(vm: &mut wasm.VM, name: &[u8]) -> Result<wasm.Value, wasm.Error> {
    let f = wasm.canonical_index(vm, name)?
    let kind = wasm.gc_param(vm, f, 0)?
    return wasm.gc_new(vm, kind, &[wasm.i32_value(7), wasm.i32_value(9)])
}
```

* `gc_param` and `gc_result` return the declared kind at a zero-based
  index. For a suspended import use `gc_import(vm, wire)` to resolve its
  function index. `gc_wire` looks up a host function by ID from a chosen
  starting index. `gc_arity` returns the parameter and result counts.
  Kind codes and object tokens belong to one store.
* `gc_shape(vm, kind)` returns a form and field count. Structs have
  form `0x5f`. Arrays have form `0x5e` and a single element declaration.
  `gc_field` returns the storage type. Packed i8 and i16 have codes
  `0x78` and `0x77`. Pass i32 values to initialize either packed type.
* `gc_new` checks the field count and each value against the concrete
  type. `gc_len` reports the number of fields or array elements.
  `gc_get` reads one by index and zero-extends packed integers.
  `gc_dynamic` returns the concrete non-null object kind. `gc_is`
  checks whether a value matches a requested reference type.
* `gc_new_numeric` constructs a numeric array from whole elements in
  little-endian byte order. `gc_numeric` borrows the raw bytes of such an
  array. Both reject reference elements.
* Canonical adapters use `gc_case` for a variant subtype declared
  immediately after its base and earlier cases. `gc_array_type` looks
  up a packed array for compact strings, using i16 when `wide` is true.
* Ordinary host calls retain returned objects and host callback arguments.
  Use `gc_unpin` when the host no longer needs them. Use `gc_pin` to
  retain a value read from a table, global or field before the guest can
  overwrite that location. Pins are idempotent. During a canonical call,
  construction and conversion create temporary roots. `canonical_close`
  releases them, leaving explicit pins intact.
* Collection traces the guest stack, globals, tables, element data,
  parked canonical tasks and host roots. Stack scanning is conservative.
  An object reachable through another live object survives collection.
  Retaining a token after releasing its last root is invalid.

## Profile and limits

A store can have 64 tables, 1,048,576 combined table slots, 1,048,576
passive element entries and 96 indexed heap reference codes. A struct
has at most 128 fields. The object directory holds 4,096 entries with a
32 MiB payload budget. The collector reuses free extents. A request
that cannot fit returns `Error.Limit`. Guest allocation, collection
and bulk operations consume fuel. These limits are independent of linear
memory. Exception handling is outside this profile.

Run `build/gyr test --locked lib/wasm/test_gc/tests` for object,
type, collection and cross-instance regressions.

Run `build/gyr test --locked lib/wasm/test_refs/tests` for the
reference, tail-call and table regressions.

Run `build/gyr test --locked lib/wasm/test_tables/tests` for live
table aliases, foreign function references, growth and link failures.
