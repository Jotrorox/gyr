# Lua in Gyr

A pure Gyr interpreter for a subset of Lua 5.5. It compiles a complete text
chunk to register bytecode, drops the syntax tree and runs the code with an
explicit stack of frames. The library uses the Gyr standard library and has
no external runtime dependencies.

## WebAssembly

The [Wasm targets](../../docs/wasm.md) support the interpreter and its embedding API. All VMs in one single-threaded instance share a handle identity sequence. File operations need WASI directory grants. Process creation and pipes are unavailable. The test project budgets 64 MB for its data stacks.

## Run

From the repository root with a built Gyr compiler:

```sh
build/gyr build examples/lua_cli -o build/lua
build/lua -e 'local t = {3, 1, 2} table.sort(t) print(table.concat(t, ", "))'
build/lua test/lua/official/vararg.lua
printf '%s\n' 'print("hello", ...)' | build/lua - world
```

With no file or with `-`, the CLI reads a chunk from standard input. It
writes printed output to stdout and errors with line numbers to stderr.
A failed chunk exits with status 1.

## Embed

Add `lua = { lib = "lua" }` (or `lua = { path = "path/to/lib/lua" }`, relative
to the project) under `[deps]` in a host project's `gyr.toml`.

```gyr
use lua
use os.stdio

fn main() {
    var output: [u8; >..] = []
    lua.run("print(6 * 7)", &mut output).unwrap()
    stdio.out(&output)
}
```

Each call starts with fresh globals and appends to the output buffer.
`run_with_args(source, script, argv, &mut output)` sets `arg[0]` to the
script name and exposes NUL-terminated arguments through `arg` and `...`.
Errors have a one-based `line` and up to 256 bytes of `message`. Output
from before a runtime error remains available.

### Persistent VM

A host can keep globals, closures, modules and suspended coroutines across
calls. Declare the VM in a local variable so Gyr can assign its growing
arrays to data stacks. Call `init` once with the desired limits. The
persistent API uses in-memory libraries, with file and process access off.

```gyr
use lua
use os.stdio

fn main() {
    var vm = lua.create()
    var output: [u8; >..] = []
    lua.init(&mut vm, &lua.DEFAULT_LIMITS).unwrap()
    lua.set_global(&mut vm, "score", lua.Scalar.Integer(42)).unwrap()
    lua.register(&mut vm, "spawn_enemy", 1).unwrap()
    var enemies: i64 = 0
    fn handle(c: &mut lua.Callback) {
        if c.id == 1 && c.count == 1 {
            if let lua.Scalar.Integer(n) = lua.arg(c, 0).unwrap() {
                enemies += n
                lua.reply(c, lua.Scalar.Integer(enemies))
                return
            }
        }
        lua.raise(c, "expected an enemy count")
    }
    lua.exec(&mut vm, "function update(dt) score=score+dt; return spawn_enemy(2),score end", &mut output).unwrap()
    let args = [lua.Scalar.Number(0.016)]
    let count = lua.call_with(&mut vm, "update", &args, &mut output, handle).unwrap()
    assert(count == 2 && enemies == 2)
    if let lua.Scalar.Integer(total) = lua.read_result(&vm, 0).unwrap() {
        assert(total == enemies)
    }
    if let lua.Scalar.Number(score) = lua.get_global(&vm, "score").unwrap() {
        assert(score > 42.0)
    }
    lua.close(&mut vm, &mut output).unwrap()
    stdio.out(&output)
}
```

- `exec` compiles and executes a text chunk. `call` invokes a named global.
  Both return the result count. Read zero-based results before the next
  execution. `get_global` and `set_global` access the raw globals table.
- `Scalar` copies nil, booleans, integers, floats and binary strings of up
  to 1,024 bytes. Use `lua.bytes(s)` for a checked string conversion.
  For larger strings, tables, functions and userdata, use the live values
  API below.
- `register` binds a name to a numeric ID. Supply a dispatcher to
  `exec_with` or `call_with` whenever Lua may call the host. Arguments
  can fill the available Lua stack. A scalar callback can reply up to 32
  times. `raise` reports a catchable Lua error.
- Steps and output limits reset per execution. `set_step_limit(&mut vm, n)`
  changes the step budget of later executions, so a host can give each call
  its own. During a host callback it also replaces what is left of the
  running budget. `steps_used(&vm)` tells what the last execution took. See
  [Steps](#steps) for what counts as one. Runtime errors preserve
  changes already made. A compilation failure runs no part of the chunk.
  `collect` runs a full collection while keeping the last results live.
  `close` runs finalizers once. The VM's storage leaves scope with its owner.

### Live values and host objects

`HostValue` carries nil, booleans, integers, floats, host function IDs
(`Native`) and opaque VM handles (`Ref`). Handles preserve Lua identity
and cycles. This example exposes a Gyr event as userdata, reads a nested
table passed to its method and returns the same table with a new field.

```gyr
use lua

fn main() {
    var vm = lua.create()
    var out: [u8; >..] = []
    lua.init(&mut vm, &lua.DEFAULT_LIMITS).unwrap()
    let mark = lua.value_mark(&vm)
    let methods = lua.new_table(&mut vm).unwrap()
    lua.set_field(&mut vm, methods, "__index", methods).unwrap()
    lua.set_field(&mut vm, methods, "send", lua.HostValue.Native(7)).unwrap()
    let event = lua.new_userdata(&mut vm, 42, methods).unwrap()
    lua.set_global_value(&mut vm, "event", event).unwrap()
    lua.release_values(&mut vm, mark).unwrap()

    let src = "local t={opts={}}; assert(event:send(t)==t and t.opts.sent)"
    var step = lua.exec_values(&mut vm, src, &mut out).unwrap()
    loop {
        match step {
            lua.Step.Done(n) => { assert(n == 0); break }
            lua.Step.Host(req) => {
                assert(req.id == 7 && req.count == 2)
                let receiver = lua.arg_value(&mut vm, 0).unwrap()
                assert(lua.userdata_id(&vm, receiver).unwrap() == 42)
                let t = lua.arg_value(&mut vm, 1).unwrap()
                let opts = lua.get_field(&mut vm, t, "opts").unwrap()
                lua.set_field(&mut vm, opts, "sent", lua.HostValue.Bool(true)).unwrap()
                step = lua.resume_values(&mut vm, &[t], &mut out).unwrap()
            }
        }
    }
    lua.close(&mut vm, &mut out).unwrap()
}
```

- `new_table`, `table_get` and `table_set` use raw Lua keys. `get_field`
  and `set_field` take byte-string keys. Assign `HostValue.Nil` to delete.
  Start `table_next` with `HostValue.Nil`, then pass the key from each
  `Some((key, value))` back until it returns `None`. As with Lua's `next`,
  avoid adding keys while traversing.
- `new_string` accepts binary data up to the VM's remaining string budget.
  `value_bytes` borrows the bytes. Copy them before running Lua or collecting
  again because collection can compact string storage. `value_type` returns
  the Lua type name and `same_value` uses raw equality.
- `new_userdata` creates a distinct Lua object for each call. Pass a table
  or `HostValue.Nil` for its metatable. The host manages the payload and
  maps the `u32` from `userdata_id` to its own data. Check the ID and
  argument types before using them. Lua can keep references indefinitely.
- `global_value` and `set_global_value` read and write raw globals.
  `call_value` takes a callable value and a slice of arguments. Like
  `exec_values`, it returns `Step.Done(count)` or `Step.Host(request)`.
  Read zero-based results with `result_value` and arguments with `arg_value`.
  Reply with `resume_values` or report a catchable error with `raise_values`.
  Invalid reply handles leave the request pending. Arguments and replies
  use the available Lua stack space.
- During a request, `call_value` can call back into Lua. Handle any inner
  requests first. Completion or a Lua error restores the outer request.
  Nested calls share step and output budgets. They cannot yield or close
  the calling coroutine. Synchronous library callbacks, debug hooks and GC finalizers
  cannot call the host. Finish outstanding requests before starting another
  chunk or closing the VM.
- Handles keep their values alive across calls and collections. Save a
  `value_mark` before a batch and call `release_values` with that mark to
  release all handles created since it. Each request automatically releases
  its own handles after the reply or error. To keep a callback argument,
  store it in a previously rooted table or global. Released, foreign and
  closed-VM handles return errors. A VM can hold 4,194,304 handles.

## Loading Lua source

The CLI enables file reads. Embedded callers can opt in by calling
`run_with_files(source, script, argv, &mut output)` with the same arguments
as `run_with_args`. This gives the chunk access to files readable by the
process and to standard input. Both `run` and `run_with_args` keep those
reads disabled and support preloaded modules and custom Lua searchers.

`load` accepts strings and reader functions. `loadfile` compiles a file
and accepts an optional mode and environment. `dofile` executes the file
and passes through yields and return values. Both read standard input
when called without a filename. File chunks may start with a UTF-8 BOM
and a shebang.

`require` checks `package.loaded`, then calls the entries in
`package.searchers` in order. With file reads enabled the default searchers
check `package.preload` and then Lua source files. The default path is
`./?.lua;./?/init.lua`, relative to the working directory. Set
`LUA_PATH_5_5` or `LUA_PATH` (in precedence order) to override it.
A double semicolon inserts the default path. Scripts can also change
`package.path` and call `package.searchpath` directly.

## File I/O and operating system

Choose an entry point according to the host access the script needs.
Each row includes the capabilities of the preceding row.

| Entry point | Additional capabilities |
| --- | --- |
| `run`, `run_with_args` | In-memory Lua evaluation, captured print output |
| `run_with_files` | Load source from files and standard input |
| `run_with_io` | Read, write, rename and delete files, use temporary files, inspect environment variables and clocks |
| `run_cli` | Run shell commands through `os.execute` and `io.popen`, return a status from `os.exit` |

`run_with_io` takes the same arguments as `run_with_files`. It appends
standard output to the supplied buffer and writes standard error to the
host's stderr. The standalone CLI uses `run_cli(source, script, argv)`,
which writes directly to the host streams and returns `Result<u8, Error>`.
Only run trusted scripts in the CLI. They can invoke `/bin/sh` with the
current process's permissions.

File handles support binary data, byte counts, number and line formats,
seeking, append and update modes, and iteration. Handles close explicitly,
on scope exit with `<close>`, on collection, or at VM shutdown. Iterating
with `io.lines(path)` closes the file even when the loop exits early.
`file:lines()` leaves ownership with its caller.

Regular files use positional I/O and writes are unbuffered. `setvbuf`
validates the requested mode but does not change buffering. Dates use UTC
and the C locale. Local time zones, daylight saving adjustments, other
locales and some date conversion specifiers remain unsupported. Shell
commands and pipes are blocking and can outlive the Lua step budget.

## Compatibility

The interpreter supports closures and captured locals, multiple results,
named varargs, tables, metatables, loops, labels and jumps, protected calls,
text chunks and Lua modules. It includes the base, math, string, table,
package, UTF-8, coroutine and debug libraries, plus opt-in `io` and `os`
libraries.

Math functions are `std.math`'s double-precision (`f64`) functions (within
1 ulp, C's special values, `math.log(x, 2)` and `math.log(x, 10)` through
`log2` and `log10`), exact IEEE-754 remainder/modulo, arbitrary-length hexadecimal float parsing,
`math.frexp`/`math.ldexp`, and Lua 5.5's `xoshiro256**` PRNG for
`math.random` and `math.randomseed`. The string library supports full
`string.format` flags, width, precision, floating-point specifiers (`%f`,
`%e`, `%g`, `%a`, `%q`, `%p`), binary packing (`string.pack`, `string.unpack`,
`string.packsize`), and full Lua patterns including `%bxy`, `%f[set]`
frontiers, and Lua 5.3+ empty-match semantics.

The `debug` library supports `getinfo`, `traceback`, `getlocal`, `setlocal`,
`getupvalue`, `setupvalue`, `upvalueid`, `upvaluejoin`, `sethook`, `gethook`
(call, tail-call, return, line, and count hooks), `getregistry`,
`getmetatable`, `setmetatable` (including per-type metatables for non-table
values), `getuservalue`, and `setuservalue`.

Lua calls use resumable frames and support tail calls. The coroutine
library supports creating, wrapping, resuming, yielding and closing threads.
Suspended threads keep their local variables and pending operations across
collections. Scope exits run `__close` handlers for to-be-closed locals and
generic iterators.

A tracing collector reclaims unreachable cycles, captured bindings, threads
and strings. It supports weak tables, ephemerons and table finalizers.
Incremental mode batches object and binding reclamation. Marking, weak
table processing and compaction still run in a single pause. Minor
collections can skip unchanged plain tables that only reference promoted
objects and immediate values. A write makes the collector scan the table
again. `collectgarbage("count")` estimates allocated heap payload in KiB,
including code metadata and uncollected garbage. It excludes activation
frames, binding storage and spare arena capacity.
Collection is deferred inside synchronous library callbacks.

Full Lua 5.5 compatibility remains open. Missing features include binary
chunks (`string.dump` and bytecode loading), native C modules, and an
interactive CLI REPL.
Yielding through synchronous library callbacks is restricted. Some diagnostic text and debug
line events differ from Lua's bytecode interpreter. The test notes below
track the remaining gaps.

## Storage and limits

Tables store dense positive integer keys in an array and other keys in a
hash table. Lookup takes constant time on average. Length searches for a
border in logarithmic time. For tables with holes, the border and the order
of traversal by `pairs` can change after a resize. Short strings (up to 40
bytes) use a hash index. `table.sort` uses in-place heapsort with O(n log n)
comparisons and constant extra space.

Storage grows on demand in per-VM arenas. The collector reuses freed
slots and compacts string and table data. The CLI and standard entry points
use `lua.DEFAULT_LIMITS`. To change the budget for a single call, copy the
defaults and pass them to `run_limited`:

```gyr
var limits = lua.DEFAULT_LIMITS
limits.steps = 500000
limits.string_bytes = 1048576
var output: [u8; >..] = []
lua.run_limited("print(42)", "", "", false, false, &limits, &mut output).unwrap()
```

The two flags enable file loading and host I/O, respectively. Host I/O
includes file loading. Only the CLI enables shell commands and process exit.

| Field | Default | Hard ceiling (`lua.MAX_LIMITS`) |
| --- | ---: | ---: |
| `objects` | 1,048,576 | 4,194,304 |
| `strings` | 1,048,576 | 4,194,304 |
| `string_bytes` | 64 MiB | 128 MiB |
| `entries` | 2,097,152 | 4,194,304 |
| `bindings` | 1,048,576 | 4,194,304 |
| `nodes` | 1,048,576 | 2,097,152 |
| `prototypes` | 65,536 | 1,048,576 |
| `upvalues` | 262,144 | 4,194,304 |
| `steps` | 200,000,000 | 18,446,744,073,709,551,615 |

Requests above a ceiling are clamped. Sentinels and built-ins consume
slots. Very small limits can fail during initialization. `entries` counts
allocated array and hash slots across all tables, including unused capacity,
the upvalue slots of functions and the saved stacks of coroutines.
`bindings` covers local variables that an inner function captures, and
variables waiting to be closed. Other locals live in registers and cost
nothing. `nodes` bounds the syntax tree of one chunk while it compiles, and
separately the bytecode instructions of all live chunks. `prototypes` and
`upvalues` cover function descriptions and upvalue names respectively. A
live function retains the code of its whole chunk. Once no function in the
chunk is reachable, collection recycles its prototypes and compacts the
remaining code. A failed compilation releases its code immediately.

### Steps

One step is one bytecode instruction. A library function that loops also
counts one step per element: `table.sort` per comparison, `table.concat`,
`table.move` and `table.unpack` per element, `table.insert` and
`table.remove` per element shifted, `load` per piece from a reader. Lua
functions called back by a library run their own instructions. A simple statement takes one to four instructions, a call three
to five plus the body, and one round of an empty numeric `for` takes one.
Compiling, collecting garbage, matching patterns and copying strings cost
no steps, so the budget bounds instructions and not time. At the measured
speeds below, 1,000,000 steps take roughly 5 to 10 ms.

```gyr
lua.set_step_limit(&mut vm, 1000000) // for each call from here on
let count = lua.call(&mut vm, "on_event", &[], &mut output).unwrap()
let cost = lua.steps_used(&vm)
```

A call that runs out fails with `execution step limit`. The VM, its globals
and its handles stay usable. Lua code can catch the error with `pcall`, but
the budget stays at zero, so the next instruction fails again.

Execution frames and threads grow up to 8,192 and 1,024 respectively.
The value stack holds 16,384 slots. A function can have 200 local variables
and 255 upvalues. Parsing and nested native calls have a nesting bound of 128.
Printed output is checked against 1 MiB. These limits do not provide a
security sandbox.

## Tests

```sh
./test/run.sh lua
```

The runner executes Gyr regression tests, builds and runs an async program
that embeds a VM (`test/lua/async`), and builds the CLI in a temporary
directory for the Lua scripts. The scripts come from the
[official Lua 5.5.1 test suite](https://www.lua.org/tests/lua-5.5.1-tests.tar.gz)
(SHA-256 `da07b543872dc0bb2ff12aabd0c248578d78df3eb6b67efdc537a46d455c7f31`).
See [Lua's license](../../test/lua/official/LICENSE).

- The runner executes complete scripts for `bitwise`, `closure`, `coroutine`,
  `events`, `gc`, `gengc`, `goto`, `literals`, `locals`, `math`, `nextvar`, `pm`,
  `strings`, `tpack`, `utf8` and `vararg`. The `constructs` and `sort` scripts
  use upstream's `_soft` setting to fit the step budget. The helpers
  `bwcoercion` and `tracegc` load through `require`. The statistical part
  of `math` uses a fixed seed. Latin-1 bytes use decimal escapes.
- `calls` and `errors` run through the section before binary loading.
  The debug tests use sections of `db`. Remaining differences include
  line hooks for expressions with large gaps between tokens and debug
  visibility of temporary locals. `attrib`, module, file, process and
  time cases use selected sections and temporary fixtures. Native module
  loading, the dump-based `all.lua` driver and C-only tests are outside
  this run.
- [Differential cases](../../test/lua/differential.lua) compare stable
  results against a checked-in Lua 5.5.1 transcript on every run. Set
  `LUA_REFERENCE` for a second comparison against a live interpreter.
  Results intentionally exclude random values, addresses and table order.

```sh
LUA_REFERENCE=/path/to/lua-5.5.1/src/lua ./test/run.sh lua
build/gyr build examples/lua_cli -o build/lua
build/lua bench/lua/runtime.lua 10000
build/lua bench/lua/vm.lua
```

For a separate check of 15 unmodified upstream scripts, unpack the
linked test archive and run the following command. The script runs both
interpreters in portable short mode. It reports expected stops at
`string.dump` in `calls.lua:361`, `db.lua:55` and `errors.lua:307`. Any
other failure, including a failure earlier in those files, fails the run.

```sh
test/lua/compare.sh build/lua /path/to/lua-5.5.1/src/lua /path/to/lua-5.5.1-tests
```

## Speed

`vm.lua` times the interpreter: calls, loops, event handlers, methods,
arrays, closures, strings and sorting. An Apple silicon Mac took this much
CPU time, best of several runs, before and after the change from walking
the syntax tree to bytecode:

| Workload | Tree | Tree, `--release` | Bytecode | Bytecode, `--release` |
| --- | ---: | ---: | ---: | ---: |
| `fib(20)` | 62.5 ms | 35.9 ms | 0.9 ms | 0.7 ms |
| `for i=1,300000 do s=s+i%7 end` | 579 ms | 369 ms | 4.6 ms | 3.7 ms |
| 5,000 events (a table, two string calls) | 67.3 ms | 38.3 ms | 5.2 ms | 2.9 ms |
| `fib(27)` | | | 24 ms | 21 ms |
| 3,000,000 loop rounds | | | 50 ms | 38 ms |
| 100,000 events | | | 80 ms | 61 ms |

`runtime.lua` verifies checksums and reports CPU seconds and retained KiB
for repeated compilation and cyclic table allocation in both GC modes.
