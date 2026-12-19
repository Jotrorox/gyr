# Link WebAssembly instances

Keep interacting module instances in one `wasm.VM`. The VM acts as a
WebAssembly store. Each instance has its own exports, functions, globals,
memories, tables and segments. An import names an existing object in the
store. Mutations through any alias are immediately visible, including
during nested calls and after a trap. Unrelated stores are isolated.

## Call an imported function

For example, the producer might export `increment(i32) -> i32` and the
consumer might import it as `math.next` and export `run(i32) -> i32`.

```gyr
use wasm

fn deny(cb: &mut wasm.Callback) -> Result<wasm.Value, wasm.Error> {
    Err(wasm.Error.Host)
}

fn job(producer: &[u8], consumer: &[u8]) -> Result<wasm.Value, wasm.Error> {
    var vm = wasm.create()
    wasm.init(&mut vm, producer, &wasm.DEFAULT_LIMITS)?
    let links = [wasm.Link {
        module: "math", name: "next", instance: 0, field: "increment"
    }]
    let host: [wasm.MultiImport; ..1] = []
    let child = wasm.instantiate(&mut vm, consumer, &wasm.DEFAULT_LIMITS,
        &links, &host, deny)?
    let output = wasm.call(&mut vm, "run", &[wasm.i32_value(7)])?
    let increment = wasm.instance_function(&vm, 0, "increment")?
    let values = wasm.call_ref(&mut vm, increment, &[output])?
    Ok(values.values[0])
}
```

* `init`, `init_with`, `init_multi` or `instantiate` can create instance zero.
  Each successful `instantiate` selects the new exports and returns a stable
  instance index. Use the same `Limits` for all instances. A new instance
  can link exports from any number of earlier instances.
* Each `Link` maps an import's module and field to a source instance's
  exported field. Re-exporting the object does not change its identity.
  Link each distinct import name once, even if a module repeats it.
  `MultiImport` grants additional host functions. The initialization
  handler serves the start function. Supply a handler again on calls
  through `call_with`, `call_many_with` or `call_ref_with`. Give different
  host capabilities distinct IDs throughout the store.
* `select_instance(&mut vm, child)` changes which exports are found by
  `call`, `global`, `table_get`, `memory_index` and other name-based
  operations. Selection does not affect a compiled instruction. A function
  always uses the memories, globals and tables of its defining instance.
* Validation, import and active segment checks precede changes to existing
  instances. A trapping start hides the failed instance's exports and
  preserves writes and any functions already placed into shared tables.
  Those functions retain their code and state until the store is dropped.

## Share objects

`instance_function(&vm, id, name)` obtains a function reference without
changing the selected instance. `call_ref` accepts this value or a function
reference returned by a guest, global or table. It returns a `Results` tuple
for every arity. Guest code can make direct, indirect, reference and tail
calls across instances. Reference types are matched by signature, including
recursive references, independently of local type indices. Null references
and tokens from another store cannot be called. Keep tokens opaque.

[Tables](REFS.md) and [memories](MEMORY.md) can be linked by export name.
Imports must satisfy the required minimum and maximum. Shared aliases count
once against capacity and observe the same growth. `instance_memory` returns
the store index of a named memory for `read_at` and `write_at`. Plain `read`
and `write` always address store memory zero. A callback sees memory zero
of the instance that originally imported the host function, or an empty
slice when it had no memory.

Linked globals can hold function references from any instance in the
store. If a mutable global also participates in an external
[`GlobalStore`](GLOBALS.md), supply that store immediately after the VM
to `instantiate_globals` and `call_ref_globals`. The latter also takes a
host handler. Ordinary global calls use `call_globals` or
`call_globals_with`.

## Join two running VMs

Use `join_vms` when you have already initialized two VMs independently.
This example keeps the first VM's `handlers` table. It replaces the peer's
`dispatch` table and all its aliases with that same live table. A function
saved before the join can then be installed in the table.

```gyr
var a = wasm.create()
var b = wasm.create()
wasm.init(&mut a, producer, &wasm.DEFAULT_LIMITS)?
wasm.init(&mut b, consumer, &wasm.DEFAULT_LIMITS)?
let saved = wasm.function_ref(&b, "handler")?
let shares = [wasm.TableShare {
    instance: 0, field: "handlers", peer_instance: 0, peer_field: "dispatch"
}]
let joined = wasm.join_vms(&mut a, wasm.peer(&mut b), &shares)?
let handler = wasm.joined_function(&joined, saved)?
wasm.table_set_in(&mut a, 0, "handlers", 0, handler)?
assert(wasm.table_get_in(&a, joined.first, "dispatch", 0)? == handler)
```

Pass the `peer` borrow directly to `join_vms`. On success, use the first
VM for both sets of instances. The peer is retired. Its instance number
`i` becomes `joined.first + i`, and the previously selected peer instance
becomes the current selection. The first VM's instance numbers and function
references stay valid. Translate earlier peer references with
`joined_function`. References in guest state are translated automatically.
No start functions run again. Memories, globals, unshared tables and the
state of passive segments follow their instances.

Both VMs must be idle and use the same execution limits. Neither may be
attached to a thread team or depend on an external mutable global store.
Each retained table must have the same element type, at least as many
current slots and no larger maximum than the table it replaces. Bind each
peer table once. Its old contents are discarded. Pass an empty list to
keep every table private. On error both VMs remain usable and unchanged.

## Limits and testing

A store supports 1,024 instances sharing the VM's page, table, instruction,
expanded local, branch and indexed reference type limits. Aggregate limits
are 65,792 functions and 65,536 each of signatures, globals, exports,
element segments and data segments. Guest calls across instances share
the same fuel and stack budgets. Each host invocation or start begins
a new budget.

Run `build/gyr test --locked --until 60s lib/wasm/test_link/tests` and
`build/gyr test --locked lib/wasm/test_tables/tests`. Regenerate the
fixtures from their adjacent sources with `wasm-tools parse input.wat -o
input.wasm` and refresh the test lockfile by running the first command
without `--locked`.
