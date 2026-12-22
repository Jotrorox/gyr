# Implementing a component's imports

A component can import interfaces of your own next to WASI's. You describe
them in WIT, say which functions you implement, and answer each call the
guest makes. The instance lives as long as you keep it, so an event loop
can call its exports whenever something happens. This is how to host
plugins.

The [plugin host example](../../examples/wasm_plugin/src/main.gyr) runs a
real plugin this way: a component written in Rust, with its hooks, timers
and a store.

## Link once

```wit
package demo:host@0.3.0;

interface store {
  record thing { name: string, count: u32 }
  get: func(key: string) -> option<thing>;
}
```

```gyr
const GET: u32 = 1
const FUNCS: [wasi.HostFunc; 1] = [
    wasi.HostFunc { iface: "demo:host/store@0.3.0", name: "get", id: GET },
]

var code = wasi.linked()
let deps: [wasi.Component; ..1] = []
if let Err(e) = wasi.link(&mut code, binary, &deps, wit, &FUNCS) {
    fmt.eprintln("{:?}: {}", e, wasi.problem(&code))
}
```

`link` checks every import before any guest code runs. The types the
component declares must equal those of your WIT text: a record needs the
same fields in the same order, a variant the same cases. Parameter names
of functions may differ. An import that nothing provides is
`Error.MissingImport`, one with another type is `Error.Signature`, and
`problem` names it:

```text
demo:host/store@0.3.2: the host does not implement get
demo:host/store@0.3.2: the host has version 0.4.0 of this interface
demo:host/store@0.3.2: the component's type of get differs from the host's WIT
```

Versions match within one release line: the same major version, or below
1.0 the same minor version. A guest built for `@0.3.2` runs on a host of
`@0.3.0`. Pre-releases and versions below 0.1 need the exact version. An
interface name without a version in a `HostFunc` takes any version the
WIT has.

An import is looked up in the components of `deps`, then among your
functions, then in WASI. The WIT text holds one package or several nested
ones, with `use` between interfaces, and may declare more than you
implement. Worlds are skipped. Resources, streams and futures cannot
cross to your functions: such an import is `Error.Unsupported`.

## Step an instance

```gyr
fn play(code: &wasi.Linked) -> Result<(), wasm.Error> {
    let app = wasi.app(code)
    var p = wasi.instance()
    var buffer: [u8; >..<] = []
    var w = wasi.writer(&mut buffer, &app)
    var step = wasi.start(&mut p, &app, &wasm.DEFAULT_LIMITS)?
    // answer the imports of start functions, as below

    let s = wasi.begin_call(&mut w, "demo:app/hooks@0.3.0", "look")?
    wasi.set_text(&mut w, wasi.at_field(&w, s, "key")?, "answer")?
    step = wasi.call(&mut p, &w)?
    while let wasi.Step.Host(id) = step {
        assert(id == GET)
        let key = wasi.text(wasi.field(wasi.args(&p, &app)?, "key")?)?
        let reply = wasi.begin_reply(&mut w, &p)?
        if str.eq(key, "answer") {
            let thing = wasi.set_case(&mut w, reply, "some")?
            wasi.set_unsigned(&mut w, wasi.at_field(&w, thing, "count")?, 42)?
        }
        step = wasi.resume(&mut p, &w)?
    }
    let result = wasi.returned(&p, &app)?
    Ok(())
}
```

`start` and `call` run until the guest is done or needs you.
`Step.Host(id)` is an import with the id you gave it. Read its arguments,
write the answer and `resume`. You can take your time in between: nothing
runs, and other work can go on. A function without a result still needs
`begin_reply` and `resume`. One instance runs one call at a time.

Link in one function and step the instance in another that borrows the
`Linked`, as above. Both own many growing arrays, and a program has 64
data stacks. For several plugins at a time, give each a `#[thread]` of
its own.

`set_fuel` sets the instructions each later call may run, including what
the host's answers cost, and `fuel_left` reads what the last one left.
The instance's `ctx` is its [WASI context](PREVIEW2.md): arguments,
directories and captured output. `set_clock` moves the guest's clocks
forward and `clear_output` forgets what it has printed.

An error from `start`, `call` or `resume` that comes from the guest is a
trap. The guest's memory may be half-changed, so the instance is dead,
`alive` is false and every later call is `Error.State`. Make a new
instance from the same `Linked`. Mistakes of the host, such as a wrong
export name or an answer begun for another function, are errors that leave
the instance as it was.

## Values

Reading starts at `args` or `returned`. Writing starts at the slot
`begin_call` or `begin_reply` gives. A slot starts as zero, false, an
empty string or list, or the first case (`none` for an option, `ok` for a
result), so write only what differs.

| WIT | Read | Write |
| --- | --- | --- |
| `bool`, `char` | `boolean`, `character` | `set_bool`, `set_char` |
| `u8` to `u64` | `unsigned` | `set_unsigned` |
| `s8` to `s64` | `signed` | `set_signed` |
| `f32`, `f64` | `float` | `set_float` |
| `string` | `text` | `set_text` |
| `list<u8>` | `blob_bytes` | `set_bytes` |
| `list<T>` | `count`, `item` | `set_list`, then `at_item` |
| record, arguments | `field`, or `item` and `label` | `at_field`, `at_item` |
| tuple | `item` | `at_item` |
| variant, enum, option, result | `case`, `payload` | `set_case`, which gives the payload's slot |
| flags | `flag` | `set_flag` |

`kind` says what a value is, to print or convert any of them.

Every function checks the type, the index and the bounds, and returns an
error instead of trapping. Strings that arrive are valid UTF-8 and cases
exist: a guest that passes a bad pointer, length, case or string fails at
the call that does so, before you see any of it. Text and bytes borrow
the instance, so copy what you keep past the next `resume` or `call`. One
call moves at most 64 MiB.

## Test fixtures

`test_host/tests` has a [guest](test_host/tests/plugin.wat) that uses each
kind of value and tries to misuse the host, with its
[WIT](test_host/tests/host.wit).
