# Composing WebAssembly components

A component can combine core modules, component definitions and instances.
The linker resolves each alias in the scope where it was declared. An
outer alias in a nested definition sees the surrounding definitions at
the point where that component was defined. Instantiating that definition
twice creates independent core state and [resource identities](RESOURCES.md).

## Supplying a component from Gyr

The [consumer](test_graph/tests/consumer.wat) imports an instance named
`math` and calls its `twice` function twice. The
[provider](test_graph/tests/provider.wat) implements that function. Both
accept a WIT `u32` and return a WIT `u32`. To call the consumer's exported
`ops.apply` from Gyr, pass the compiled component binaries to this function.

```gyr
use wasm
use wasm.wasi
use str

fn example(consumer: &[u8], provider: &[u8]) -> Result<(), wasm.Error> {
    var c = wasi.create()
    let deps = [wasi.Component { name: "math", binary: provider }]
    var out: [u8; >..] = []
    wasi.call_component(&mut c, consumer, &wasm.DEFAULT_LIMITS, &deps,
        "ops", "apply", "\x0a\0\0\0", &mut out)?
    assert(str.eq(&out, "\x28\0\0\0"))
    Ok(())
}
```

Arguments here are the little-endian bytes of 10. The returned bytes
encode 40. Use an empty interface name for a direct function export. Pass
dependencies in the order they can be instantiated. A dependency can
import an earlier one. Register the name used by the importing component.
The provider can export the requested functions directly or group them
under an instance with that name.

## Passing values

`call_component` reads the parameter tuple at offset zero of `args` and
appends the result to `out` on success. Use a fresh output buffer for
each result. Both buffers use wasm32 canonical memory layout, including
alignment padding. A string is a pair of little-endian u32 values giving
the byte offset and byte count of its UTF-8 data within the same buffer.
A list uses an element count. For example, one string parameter containing
`abc` has the bytes `"\x08\0\0\0\x03\0\0\0abc"`. A function with no
parameters takes `""`. A function with no result appends no bytes.

The runtime converts between this representation and the guest's core
signature. It handles indirect parameters and results, variants, records,
lists, tuples, flags, options, results and guest resource handles. Strings
can cross components using UTF-8, UTF-16 or compact UTF-16. The
[echo example](test_abi/tests/echo.wat) grows one guest's memory during
allocation and overwrites the original buffer during post-return cleanup.
The caller receives its own copy.

## Reusing an instance

`with_component` creates one graph for a series of calls. Its callback
receives an empty slice initially and the previous result on each later
call. Return `Some(ComponentCall { ... })` for another invocation or
`None` to finish. The next call can borrow the previous result for its
arguments. Copy any bytes you need to keep beyond the callback.

```gyr
var remaining: usize = 2
fn next(last: &[u8]) -> Result<Option<wasi.ComponentCall>, wasm.Error> {
    if remaining == 0 { return Ok(None) }
    let input = if remaining == 2 { "\x0a\0\0\0" } else { last }
    remaining -= 1
    Ok(Some(wasi.ComponentCall { iface: "ops", name: "apply", args: input }))
}
wasi.with_component(&mut c, consumer, &wasm.DEFAULT_LIMITS, &deps, next)?
```

All calls in a session share global state, tables, memory and resources.
Each top-level call has its own fuel budget. Nested guest calls, allocators
and post-return functions consume that call's fuel. A trap ends the session.
The host callback controls how many calls to request.

## Instantiating components within a binary

* [Nested command](test_graph/tests/nested.wat) instantiates a counter
  twice and passes the two instances to a third component. Its exported
  `wasi:cli/run` verifies that the counters advance independently. Run
  this binary with `wasi.run_preview2` or `wasm_cli --wasi2`.
* [Module parameter](test_graph/tests/module.wat) passes an uninstantiated
  core module into a component. The component instantiates the module
  and supplies its exports to another core module as a namespace. An
  imported mutable global and an imported function observe the same state.
* [Component parameter](test_graph/tests/start.wat) takes a component
  definition as an argument and runs its zero-argument component start
  on instantiation. Core module starts are handled separately.
* [Resource import](test_graph/tests/resource.wat) passes an instance
  with a resource and a constructor to a consumer. The constructor's
  result must be the same resource type the consumer imported.

## Bounds and tests

The runtime limits active instantiation, canonical call and value conversion
depth to 32 each. The parser limits nested type
declarations to 24. A plan allows 16,384 sections and declarations,
counting nested instantiations and argument bindings. The cumulative
component decoding budget is 64 MiB, counting repeated instantiations.
The [core instance limits](LINKING.md) also apply. The parser targets
synchronous wasm32 components. Component starts with value arguments or
results and asynchronous canonical operations are unsupported. The
runtime resolves concrete imports as it instantiates modules. It is not
a standalone validator for unused definitions.

Run `build/gyr test --locked lib/wasm/test_graph/tests` to exercise these
fixtures. To regenerate one, use the following commands in the tests
directory, replacing `nested` with the fixture name. The component start
fixture requires `wasm-tools validate --features cm-values start.wasm`.

```sh
wasm-tools parse nested.wat | wasm-tools strip -a -o nested.wasm
wasm-tools validate nested.wasm
```
