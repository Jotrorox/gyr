# Lua in Gyr

A pure Gyr interpreter for a subset of Lua 5.5. It parses a complete text
chunk before running it, then evaluates the syntax tree with an explicit stack of frames. The library uses the
Gyr standard library and has no external runtime dependencies.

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
Incremental mode batches object sweeping. Marking, cell reclamation and
string compaction still run in a single pause. Generational mode rescans
older objects on minor collections. `collectgarbage("count")` estimates
reachable heap payload in KiB, excluding interpreter and frame storage.
Collection is deferred inside synchronous library callbacks.

Full Lua 5.5 compatibility remains open. Missing features include binary
chunks (`string.dump` and bytecode loading), native C modules, and an
interactive CLI REPL.
Yielding through synchronous library callbacks is restricted. Global
declarations, diagnostics, finalization and metamethods have some remaining
edge-case gaps.

## Storage and limits

Tables store dense positive integer keys in an array and other keys in a
hash table. Lookup takes constant time on average. Length searches for a
border in logarithmic time. For tables with holes, the border and the order
of traversal by `pairs` can change after a resize. Short strings (up to 40
bytes) use a hash index. `table.sort` uses in-place heapsort with O(n log n)
comparisons and constant extra space.

Storage grows on demand in per-chunk arenas. The collector reuses freed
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
| `steps` | 10,000,000 | 2?? ? 1 |

Requests above a ceiling are clamped. Sentinels and built-ins consume
slots. Very small limits can fail during initialization. `entries` counts
allocated array and hash slots across all tables, including unused capacity.
`bindings` covers locals, captured variables and saved coroutine values.
`nodes` includes syntax from chunks loaded during execution.

Fixed bounds remain for execution frames (4,096), function prototypes
(512), upvalue descriptors (2,048), threads (256), and the value stack
(16,384). Parsing and nested native calls have a nesting bound of 128.
Printed output is checked against 1 MiB. These limits do not provide a
security sandbox.

## Tests

```sh
./test/run.sh lua
```

The runner executes Gyr regression tests and builds the CLI in a temporary
directory for the Lua scripts. The scripts come from the
[official Lua 5.5.1 test suite](https://www.lua.org/tests/lua-5.5.1-tests.tar.gz)
(SHA-256 `da07b543872dc0bb2ff12aabd0c248578d78df3eb6b67efdc537a46d455c7f31`).
See [Lua's license](../../test/lua/official/LICENSE).

- `vararg.lua`, `utf8.lua`, `bitwise.lua`, `closure.lua`, `tpack.lua`, and
  `pm.lua` run in full.
  The bitwise test loads the unchanged `bwcoercion.lua` helper through `require`.
- `attrib`, `calls`, `constructs`, `coroutine`, `db`, `events`, `files`, `gc`,
  `gengc`, `goto`, `hooks_db`, `io`, `locals`, `math`, `math_ops`, `math_rand`,
  `modules`, `nextvar`, `process`, `sort`, `strings`, `time`, and `trace_db`
  contain selected upstream sections. Comments record their source line ranges.
  The shell harness creates temporary files for the module and file tests.
  Latin-1 bytes in the string tests are represented by decimal escapes.
- The upstream `all.lua` driver and C-only internal tests are outside this run.
