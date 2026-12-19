# References, calls and tables

Use `wasm.externref(token)` to pass an opaque host identifier. Zero
represents null. The host owns the object registry and decides which
operations the guest may request with each identifier. Prefer a registry
index over a native address. No guest instruction dereferences the token.

Use `wasm.null_func()` for a null function and
`wasm.function_ref(&vm, "name")` for an exported function. Function
references carry a process-local VM identity and a function index. Treat
the bits as opaque. An otherwise identical module loaded into a new VM
has a different identity. Passing a function from one VM to another
returns `Error.Signature`. To call another VM, expose a host import and
dispatch it explicitly in the embedding application.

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
  the other. Different VMs own independent copies. The API does not
  provide live table sharing across module instances.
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

A module can have 64 tables, 1,048,576 combined table slots, 1,048,576
passive element entries and 96 distinct indexed function reference
types. These limits are independent of linear memory. Tables have i32
indices. Abstract reference types can hold null and opaque tokens.
GC allocation, declared subtype hierarchies, exception handling and
table64 are outside this profile.

Run `build/gyr test --locked lib/wasm/test_refs/tests` for the
reference, tail-call and table regressions.
