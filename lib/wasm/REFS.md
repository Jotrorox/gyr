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
  or `0xffffffff`. Aliases use the same allocation and count once against
  the store's slot budget.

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
* Host import signatures use `FUNCREF` and `EXTERNREF`. A typed
  function reference appears as `FUNCREF` in a host callback.
  The interpreter checks the declared guest type when values return.

## Guest instructions

Functions, block parameters, results, typed selects, globals, locals,
tables and element expressions accept nullable and non-null references.
The validator checks that non-defaultable locals have been assigned
before use. It recognizes function signatures in recursive groups and
allows forward references within a group.

The interpreter implements `ref.null`, `ref.is_null`, `ref.func`,
`ref.as_non_null`, `ref.eq`, `br_on_null`, `br_on_non_null`, direct,
indirect and reference calls, and all three tail-call variants.
Tail calls replace the current frame. The interpreter checks an indirect
callee's signature and traps on a null or mismatched target.

Table instructions include `get`, `set`, `size`, `grow`, `fill`,
`copy`, `init` and `elem.drop`. All eight element segment encodings
are supported, including passive and declarative segments. Range checks
precede writes. Overlapping copies preserve the source entries. Growth
above a declared or runtime limit returns the Wasm failure value
`0xffffffff`. Bulk operations charge fuel per slot, including existing
slots moved during growth.

Workers keep independent tables. At the end of a threaded run the main
instance retains its changes, growth, function identity and dropped
element state.

## Profile and limits

A store can have 64 tables, 1,048,576 combined table slots, 1,048,576
passive element entries and 96 distinct indexed function reference
types. These limits are independent of linear memory. Tables have i32
indices. Abstract reference types can hold null and opaque tokens.
GC allocation, declared subtype hierarchies, exception handling and
table64 are outside this profile.

Run `build/gyr test --locked lib/wasm/test_refs/tests` for the
reference, tail-call and table regressions.

Run `build/gyr test --locked lib/wasm/test_tables/tests` for live
table aliases, foreign function references, growth and link failures.
