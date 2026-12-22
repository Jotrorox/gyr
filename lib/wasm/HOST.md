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

`link` checks every import before any guest code runs. To check the other
direction too, use `link_world` with two extra arguments, the guest interface
name and a slice of required export names. It checks each export against
the same WIT and reports a missing function as `Error.MissingExport`.

The types the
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
runs, and other work can go on. If you grant
[dynamic HTTP](HTTP.md#answer-a-live-request), handle `Step.Http(id)`
as well. A function without a result still needs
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

## Rift plugins

`use wasm.rift` for the [Rift 0.3.0 bindings](src/rift/rift.gyr).
Supply a trusted copy of the server's WIT. The host chooses each permitted
operation before linking. For example, a logging-only component gets
`rift.grant(rift.LOG_LOG)`. Combine grants with bitwise OR. A plugin that
imports any other operation is rejected, even if it never calls it.

```gyr
var code = wasi.linked()
let grants = rift.grant(rift.LOG_LOG) | rift.grant(rift.META_NAME)
rift.link(&mut code, binary, wit, grants)?
```

All 62 host functions have named IDs. `rift.HOST[id as usize]` gives the
interface and function name. The host must implement the services it
grants through `Step.Host(id)`, using `wasi.args`, `wasi.begin_reply` and
the typed value API. No external player registry, permission database or
other service is opened by linking. The example grants eight operations
to the hello plugin. `rift.ALL` is suitable for the conformance test or a
host that provides all services. Linking also validates all 24 exports.

1. In a function borrowing the linked code, make `let app = wasi.app(code)`,
   `var p = rift.create()` and a writer for that app. Give each instance its
   own [file grants](PREVIEW2_FILES.md#host-file-snapshots) on
   `p.instance.ctx` and [HTTP grants](HTTP.md#answer-a-live-request) on
   `p.instance`.
2. Run `rift.start(&mut p, &app, &rift.DEFAULT)?`. Handle imports until
   `Step.Done`. Always resume through `rift.resume(&mut p, &app, &w)` or
   `rift.http_resume` so the lifecycle and budgets advance. Read values
   with the underlying `&p.instance`.
3. Prepare the configuration using `rift.begin(&mut p, &mut w, "init")?`
   and set the first argument to a JSON string. Run
   `rift.call(&mut p, &app, &w)?` and handle imports again. The returned
   registration is available through `wasi.returned` until the next call.
   A rejected initialization enters `Phase.Failed`.
4. Check `rift.enabled(&p, hook)` before delivering events. An empty
   registration subscribes to ordinary events. Chat and kick require
   explicit registration. Dialog, menu and job completion notifications
   go to their owner. A successful `reload` increments `rift.generation`.
   An error result leaves the previous generation active. The plugin
   owns any rollback of its internal state.
5. Deliver `shutdown` with a reason before dropping the plugin. To discard
   pending work without calling the guest, use `rift.stop`. A trap or
   exhausted budget marks this instance failed. Restart with a fresh
   instance of the linked code.

For each worker, create a separate instance and pass `worker = true` to
`rift.start`. It accepts `work-init` once and then `work` jobs. The host
schedules jobs and delivers results to the main instance via `job-done`.

Override `rift.DEFAULT` with a `rift.Policy` to bound guest fuel, memory
pages, call depth, stack slots, cumulative WASI storage, per-call I/O and
callbacks. The optional `timeout_ns` uses the monotonic clock at each
suspension, resumption and return, including the time spent waiting for
a host reply. Zero disables it. Guest code between these boundaries is
bounded by fuel. The host must cancel its own overdue I/O.

## Test fixtures

`test_host/tests` has a [guest](test_host/tests/plugin.wat) that uses each
kind of value and tries to misuse the host, with its
[WIT](test_host/tests/host.wit).

The [Rift fixture](test_rift/tests/rift.wat) calls all 62 imports at
initialization. Its [WIT](test_rift/tests/rift.wit) contains the core
world from Rift 0.3.0. To rebuild with wasm-tools from the repository root

```sh
cd lib/wasm/test_rift/tests
tmp=$(mktemp -d)
wasm-tools component embed rift.wit rift.wat -w core -o "$tmp/core.wasm"
wasm-tools component new "$tmp/core.wasm" | wasm-tools strip -a -o rift.wasm
rm -rf "$tmp"
../../../../build/gyr test .
```
