# WebAssembly automations in Gyr

`wasm` interprets binary Wasm modules on the desktop hosts supported by Gyr.
It is written in Gyr and needs no external engine, JIT, JavaScript runtime
or platform SDK. The default host gives a guest private linear memory
and no imports. Hosts can opt into [WASI Preview 1](WASI.md),
[WASI Preview 2](PREVIEW2.md), [shared memory and native threads](THREADS.md),
or their own import allowlist. [SIMD](SIMD.md), [multiple memories and memory64](MEMORY.md),
[reference types](REFS.md) and multiple results work without configuration.

## Link guests

[Link core instances](LINKING.md) to share live tables, globals, memories
and function references. Each instance has its own exports. A call through
a table or reference runs with the defining instance's state. Use
[`join_vms`](LINKING.md#join-two-running-vms) for two already running VMs.

[Compose components](GRAPH.md) to connect functions and resources through
their typed interfaces. Use `wasi.call_component` for one exported function
or `wasi.with_component` for multiple calls on the same component graph.
[Guest resources](RESOURCES.md) support ownership transfer, scoped borrows
and destructors.

[Implement a component's imports](HOST.md) to host plugins: describe your
interfaces in WIT, keep an instance for as long as you like, and answer
its calls with typed values. The [Rift bindings](HOST.md#rift-plugins)
cover the 0.3.0 contract, registration, reload and background workers.
[File snapshots](PREVIEW2_FILES.md#host-file-snapshots) and
[outgoing HTTP](HTTP.md#answer-a-live-request) require an explicit grant.

## Run a module

From the repository root, build the [command-line host](../../examples/wasm_cli/src/main.gyr)
and pass the module path, exported function name and signed i32 arguments.

```sh
build/gyr build examples/wasm_cli -o build/wasm_cli
build/wasm_cli arithmetic.wasm add 17 25
```

This mode accepts modules without imports. It prints one line per result,
in declaration order. Vectors are printed as 32 hexadecimal digits after
`0x`, most significant digit first. Load errors and traps return status 1.

To run a WASI command, explicitly choose the capabilities to grant.

```sh
build/wasm_cli --wasi hello.wasm Alice
build/wasm_cli --wasi2 command.wasm Alice
printf 'input\n' | build/wasm_cli --wasi-stdin filter.wasm
build/wasm_cli --wasi-threads workers.wasm
```

`--wasi` and `--wasi-stdin` run a Preview 1 module's `_start` or a
Preview 2 component's `wasi:cli/run`. Use `--wasi2` to select Preview 2
explicitly, including for a directly linked core module. The threaded
mode runs Preview 1. All modes supply the module basename as argv[0],
pass the remaining command-line arguments and capture stdout and stderr.
They grant no host environment, filesystem directories or network sockets.
Only `--wasi-stdin` reads stdin, buffering it to EOF before execution.
Only `--wasi-threads` enables guest spawning, with up to four children.
WASI commands get 50 million fuel units per invocation per thread to
accommodate language runtime startup. The CLI returns the low eight
bits of the guest exit status. Use the library for the full status.

Run `./test/run.sh wasm` to exercise the CLI and all library suites.
The test fixtures are self-contained.

## Interpreter

Validation translates each function to register instructions. A local
or operand has a fixed slot in the frame. The interpreter can read a
local or a small constant directly from an arithmetic instruction,
and jump to a resolved target without looking up a label. Operations
such as SIMD and bulk memory still use the slots as an operand stack.
Fuel is counted in guest instructions, including those combined during
translation. The interpreter settles the count at branches, calls and
returns, and before an operation can trap or modify the store.

The [benchmark](../../bench/wasm/src/main.gyr) checks the results of
integer and floating-point loops, a byte sieve and recursive calls.
It reports the best throughput of 40 calls per export, excluding loading.

```sh
build/gyr build --release bench/wasm -o build/wasm-bench
build/wasm-bench
```

## Embed a guest

Add `wasm = { lib = "wasm" }` under `[deps]` in the host project's
`gyr.toml`. This example contains the complete binary of a two-argument
i32 addition function.

```gyr
use wasm

fn main() {
    let code = b"\0asm\x01\0\0\0\x01\x07\x01\x60\x02\x7f\x7f\x01\x7f\x03\x02\x01\0\x07\x07\x01\x03add\0\0\x0a\x09\x01\x07\0\x20\0\x20\x01\x6a\x0b"
    var vm = wasm.create()
    var limits = wasm.DEFAULT_LIMITS
    limits.fuel = 5000
    wasm.init(&mut vm, code, &limits).unwrap()
    let args = [wasm.i32_value(17), wasm.i32_value(25)]
    let v = wasm.call(&mut vm, "add", &args).unwrap()
    assert(v.kind == wasm.I32 && v.bits == 42)
}
```

Use `match` or `?` for untrusted inputs so errors propagate to the host.
Declare the VM as a local. Its growing arrays are released at scope exit.
The initial `init` is one-shot, even on failure. Use `instantiate` to add further modules. It checks all function bodies,
resolves imports and initializes data and element segments before invoking
the optional start function. The caller can discard the source bytes afterward.

A call returns `Result<wasm.Value, wasm.Error>`. The constructors
`i32_value`, `i64_value`, `f32_value` and `f64_value` preserve the scalar bit
pattern. Use `v.bits as i32`, `v.bits as i64`, `as_f32(v)` or `as_f64(v)`
after checking `v.kind`. A function without a result returns `UNIT` with
kind `VOID`. A 32-bit value must have its upper 32 bits clear. Scalars
use `hi = 0`. Use `v128_value(low, high)` for a 128-bit vector.

### Multiple results

Use `call_many` for any arity, including zero and one. For example, given
an export `split(i32) -> (i32, i64)`, read the results in declared order.

```gyr
let pair = wasm.call_many(&mut vm, "split", &[wasm.i32_value(7)]).unwrap()
assert(pair.values.len() == 2)
assert(pair.values[0].kind == wasm.I32 && pair.values[1].kind == wasm.I64)
```

`call` and `call_with` return `Error.Signature` before executing an export
with two or more results. Internally, typed blocks and conditionals consume
parameters and produce ordered result tuples. Branches to a loop carry its
parameters. Branches to other labels carry their results.

Between calls, use `write(&mut vm, offset, src)` and
`read(&vm, offset, &mut dst)` to exchange bytes. The entire range must fit
in `memory_size(&vm)` bytes. These functions use memory zero. For
[other memories](MEMORY.md), use `read_at`, `write_at` and `memory_size_at`
by index. Use `provide_memory` and [`bind_table`](REFS.md) before initialization
to grant imports. `global` reads an exported global and `set_global` updates
a mutable one of the same type. To [import globals](GLOBALS.md), populate
a `GlobalStore` and pass it to `init_globals` and `call_globals`. A trap leaves the VM
callable. Prior memory writes, global changes and host effects persist.
Use a fresh VM when different jobs must have isolated state.

## Grant a host operation

`init_with` requires an explicit list of allowed functions. Module name,
field name, parameter types and result type must match. The handler
receives the host's numeric ID and a copy of the arguments. Give different
capabilities distinct IDs and validate guest data before performing effects.

```gyr
use wasm

fn tick(c: &mut wasm.Callback) -> Result<wasm.Value, wasm.Error> {
    if c.id != 33 { return Err(wasm.Error.Host) }
    return Ok(wasm.i32_value((c.args[0].bits as i32) +% 1))
}

fn run(binary: &[u8]) -> Result<wasm.Value, wasm.Error> {
    let imports = [wasm.Import {
        module: "host", name: "tick", params: &[wasm.I32],
        result: wasm.I32, id: 33,
    }]
    var vm = wasm.create()
    wasm.init_with(&mut vm, binary, &wasm.DEFAULT_LIMITS, &imports, tick)?
    wasm.call_with(&mut vm, "run", &[wasm.i32_value(41)], tick)
}
```

For imports returning tuples, use `init_multi` with `MultiImport` records.
Each record has a `results` slice instead of a single `result`, so the same
list can declare functions of every arity. In the handler, append each value
to `c.results` and return `Ok(wasm.UNIT)`. The interpreter checks the result
count and each type before continuing. Use `call_many_with` to retrieve
the exported function's results. Handlers can also borrow `c.memory` for the
duration of the call. Check every guest-supplied offset and length before
indexing that slice.

The initialization handler is used for start only. Supply a handler on
each subsequent `call_with`. Plain `call` traps if the guest tries to use
an import. A callback can return `Err(wasm.Error.Host)` to refuse a request.
Host handlers run synchronously and must bound their own work and I/O.
The interpreter prevents same-instance reentry. It runs in the embedding
process, so an isolation policy requiring OS process separation needs a
separate worker process.

## Limits

| Field | Default | Maximum | Meaning |
| --- | ---: | ---: | --- |
| `pages` | 256 | 1,024 | 64 KiB pages summed over all distinct memories |
| `fuel` | 1,000,000 | u64 maximum | Budget per start or exported call |
| `calls` | 256 | 65,536 | Active call depth |
| `stack` | 65,536 | 1,048,576 | Slots for parameters, locals and operands across frames |

Entering a function reserves space for its largest operand stack, even
when the call takes a shorter path. Guest recursion uses explicit frames
on this stack. Each instruction, initialized local and host dispatch costs
one fuel unit. Memory growth and bulk operations charge one extra unit
per byte. `remaining_fuel(&vm)` reports the last invocation's balance.
Exhaustion returns `Error.Fuel` or `Error.Stack`. A growth request over
the page limit returns the Wasm failure value `0xffffffff`.

Decoding is bounded separately. Modules can use up to 16 MiB of input,
1,048,576 decoded instructions, 4,194,304 register instructions,
1,048,576 branch-table entries, 1,048,576
expanded locals in total, 65,536 locals including arguments per function,
128 parameters and 128 results per signature, 65,536 nested control frames
including the function, 1,048,576 validation stack entries, 1,048,576
table slots, 256 imports
and 1,024 exports with names up to 256 bytes. Other section entry counts
are capped at 65,536. These limits apply independently of linear memory.

## Binary profile

The core reader accepts version 1 Wasm binaries with i32, i64, f32, f64,
v128 and reference types. It supports multi-value functions and blocks,
loops, branches, direct, indirect, reference and tail calls, mutable tables,
active, passive and declarative elements, global imports and exports, active
and passive data, numeric conversions including saturating truncation,
sign extension, bulk memory, fixed and relaxed SIMD, shared memory and
atomics. Each store supports up to 64 memories and 64 tables, with
32-bit or 64-bit addressing. [Core GC](REFS.md#garbage-collected-objects)
provides typed structs, arrays and reference casts.

[Preview 2](PREVIEW2.md) supports command and HTTP proxy components,
[async canonical calls](ASYNC.md), [streams and futures](STREAMS.md) and
[component starts with values](GRAPH.md#component-starts-and-values).
Adapters can use the [canonical GC draft](GC.md) or either linear memory width.
[Shared-everything workers](THREADS.md#component-workers) execute guest
instructions in parallel on native threads. They share one store and fuel
budget. The scheduler joins workers before a host call, collection or
storage relocation. Exception handling remains outside
the core profile. The loader rejects unsupported instructions
even in unused functions. The tests cover the supported profile and
selected malformed inputs. They do not constitute a formal conformance
or security audit.
