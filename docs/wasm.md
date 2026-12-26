# WebAssembly

Gyr emits a WebAssembly core module directly from its intermediate representation. Building a module requires only the Gyr compiler. The two targets share code generation and use 32-bit addresses, little-endian data and 64 KiB memory pages.

| Target | Entry points | Typical use |
|---|---|---|
| `wasm32` | `main` when present, plus public C exports | Browser, JavaScript, or a program embedding a Wasm engine |
| `wasm32-wasi` | `_start` for commands, `main`, and public C exports | WASI Preview 1 command runner |

Both `--target` and `--host` accept these names. `wasm` and `wasm32-unknown-unknown` select `wasm32`. `wasi` and `wasm32-wasip1` select `wasm32-wasi`. Use `host` in the project's `[target]` section.

## Build and run

The [byte processing example](../examples/wasm_bytes/src/main.gyr) exports two functions and needs no imports. The [Node example](../examples/wasm_bytes/run.mjs) instantiates the result and calls both.

```sh
build/gyr build --lib --release examples/wasm_bytes -o build/bytes.wasm
node examples/wasm_bytes/run.mjs build/bytes.wasm
```

A browser can load the same file. Serve it as `application/wasm` next to the page and use this code in a module script.

```js
const {instance} = await WebAssembly.instantiateStreaming(fetch("./bytes.wasm"))
const {memory, __heap_base, uppercase_ascii} = instance.exports
const input = new TextEncoder().encode("Gyr in the browser")
const offset = __heap_base.value
const bytes = new Uint8Array(memory.buffer, offset, input.length)
bytes.set(input)
uppercase_ascii(offset, bytes.length)
console.log(new TextDecoder().decode(bytes)) // GYR IN THE BROWSER
```

For a command, use a WASI runtime. On POSIX, `gyr run`, `gyr test` and `gyr bench` look for Wasmtime and then Node.js on PATH. On Windows, the default is Node.js. Install `sh` on PATH (for example, Git Bash) to launch a runner there. The Node runner uses the built-in `node:wasi` module. These commands generate the WASI startup wrapper for either Wasm target.

```sh
build/gyr new greet --host wasm32-wasi
build/gyr run greet
build/gyr build --release greet -o build/greet.wasm
build/gyr test --host wasm32 --release test/simd/lanes.gyr
build/gyr bench --host wasm32 --runs 3 test/bench/timing.gyr
```

Gyr's own [Wasm interpreter](../lib/wasm/README.md) can also run the command. Its configured resource limits and supported WASI imports apply.

```sh
build/gyr build --locked examples/wasm_cli -o build/wasm_cli
build/wasm_cli --wasi build/greet.wasm
GYR_WASM_RUNNER='"build/wasm_cli" --wasi' build/gyr run greet
```

A project's `[run] container` overrides `GYR_WASM_RUNNER`, which overrides automatic runner selection. Gyr appends the image path and command arguments to the runner command. Use `--` before program arguments and `--until 5s` to set a wall-clock limit.

The built-in runners start with no preopened directories and an empty environment. Use `--wasi-dir PATH` to expose a directory under the same name or `--wasi-dir PATH::GUEST` to give it a guest path. Each `--wasi-env NAME=VALUE` sets one environment variable. These options work with `run`, `test`, `bench` and `lib matrix`, with up to 32 grants in total. In a mixed matrix they apply only to the Wasm targets. Programs can modify files in the exposed directories.

```sh
mkdir -p scratch
build/gyr run --host wasm32-wasi --wasi-dir scratch::. --wasi-env MODE=fast greet
```

Set `GYR_WASM_RUNNER=wasmtime` or `GYR_WASM_RUNNER=node` to select a built-in runner explicitly. For a custom runner command, give any grants directly in the command, for example `GYR_WASM_RUNNER='wasmtime run --dir .'`.

`gyr run` preserves the low eight bits of the exit status, including on runners that reserve values above 125. Standalone WASI commands pass an explicit integer status directly to `proc_exit`, so use values from 0 to 125 for portable commands. A failed check ends a standalone command with status 1.

## Optimization and inspection

| Option | Effect |
|---|---|
| Default, `-O`, `-O1` | Whole-program reachability, checks, structured control flow, local elimination and Wasm instruction selection |
| `--release`, `-O2`, `-O3` | Select the speed profile, including Gyr's speed optimizer before Wasm instruction selection |
| `-Os`, `-Oz` | Select the size profile |
| `-O0` | Select the debug profile, retain local operations and include names |
| `--debug` | Include the standard Wasm name section with functions, named locals, parameters and globals |
| `--strip` | Omit that section, even with a debug profile |
| `--no-simd`, `-mno-simd128` | Generate scalar code for engines without SIMD128 |

The command-line profile overrides `opt = "speed"`, `"size"` or `"debug"` in `[target]`. Overflow checks, slice bounds and Gyr's explicit wrapping operators keep their language semantics across profiles.

```sh
build/gyr build --lib -Os --asm examples/wasm_bytes > build/bytes.wat
build/gyr size --host wasm32 --release examples/wasm_bytes
build/gyr stack --host wasm32 --release test/wasm_backend/frames.gyr
build/gyr ir --host wasm32 --verify examples/wasm_bytes
```

`--asm` prints WebAssembly text (WAT). Supplying `-o FILE.wasm` as well writes the binary. The binary and text writers use the same selected instructions. The binary can additionally contain debug names. `size` lists function body and frame sizes, imports, statics, initial data bytes, stack reservation, initial page count and total image size. `size --shader NAME` counts WebAssembly instructions in the selected CPU kernel. `stack` shows how much linear memory the module reserves for call frames and the deepest known path from each export. `-v` reports which functions used structured branches or a dispatch loop.

The backend maps reducible control flow to blocks, loops and branches, and uses a `br_table` dispatcher for graphs with multiple loop entries. It lowers dense integer matches to `br_table` and simple choices of existing values to `select`. When each arm computes a result, a typed `if` can carry the value through the join without evaluating the other arm. It forwards values on the operand stack, reuses local slots within basic blocks, folds integer constants and address displacements, reuses checked arithmetic and emits bulk memory operations. Bit counts use `clz`, `ctz` and `popcnt`. Complementary constant shifts can become a single rotate. Optimized builds join adjacent data segments and skip long runs of zeros. Zero-initialized memory requires no data payload. Modules may use multi-value results, bulk memory, sign extension and saturating float-to-integer conversions.

Compute shaders use `cpu_lanes` on both targets. The kernel executes inside the module. Vertex and fragment stages require a separate graphics engine.

Gyr selects SIMD128 at compile time. Values wider than 128 bits split into parts, with scalar lowering for shapes or operations without a native implementation. A load followed by a matching lane broadcast can use `v128.load8_splat`, `v128.load16_splat`, `v128.load32_splat` or `v128.load64_splat`. `cpu.has(simd128)` reflects the build setting. `comptime cpu.require(simd128)` enforces it. Compile two modules if an application needs to choose at load time.

The condition `while data.len() - i >= 16` checks the subtraction and proves that a 16-lane access at `i` fits. It also proves that `i + 16` cannot overflow. The speed and size passes use these facts while the slice and index are unchanged. On the exit path, `data.len() - i` is still safe. For a loop that starts at zero and takes one step of at most 16 elements on every back edge, the subtraction in the condition itself cannot underflow. Use `gyr ir --after speed --release` to inspect the optimized checks.

## Embedding and ABI

A public `extern "C"` definition exports a function under its symbol name. `--lib` requires at least one such export and disallows a root `main`. An ordinary build can also keep exports alongside `main` or produce an export-only module. A bare `main` is an ordinary export. It can accept parameters and return multiple WebAssembly values. Instantiating the module does not run it. A command's `main` takes no arguments and returns a scalar or nothing. WASI runners invoke `_start`, which initializes arguments and environment and uses an integer result as the exit status. Read command arguments through `os.env`.

An extern declaration becomes a typed function import. The default module is `env`. Use `#[link]` for the import module and `#[link_name]` for the field name. Only reachable imports are emitted.

```gyr
#[link("js")]
extern "C" {
    #[link_name("log")]
    fn send(n: u32)
}

pub extern "C" fn announce(n: u32) { send(n) }
```

The [header import example](../test/wasm_backend/bind/src/main.gyr) uses `use c.math_api` with `[c] headers`. Gyr reads the header with an ILP32 ABI, including 32-bit pointers, `long` and `size_t`, and 64-bit `double`. Both targets define `__wasm__` and `__wasm32__`. The WASI target also defines `__wasi__`. The `__wasm_simd128__` macro follows the SIMD setting. You can inspect the same bindings with `gyr bindgen --host wasm32 FILE.h`.

Instantiate the `announce` module with an import object such as `{js: {log: console.log}}`. Programs using stream I/O, clocks, files or other WASI services also need the corresponding `wasi_snapshot_preview1` functions. Pure code built for `wasm32` has no runtime imports. An export-only library on either target reports failed checks with a Wasm trap. It needs no WASI imports unless it calls a WASI service.

| Gyr value | Wasm boundary |
|---|---|
| Boolean, integers through 32 bits, `usize`, `isize`, pointers and thin references | One `i32`. Narrow parameters are normalized at entry. |
| 64-bit integer | One `i64`. JavaScript callers use `BigInt`. |
| `f32`, `f64` | A Wasm value of the same type |
| Slice | Two `i32` values, address then element count. A slice result appears as a two-element array in JavaScript. |
| Record by value | Pointer to the value in linear memory. Gyr copies the record on entry. |
| Record result | Caller-provided destination address as the first argument |
| Address of a callback | Index into the exported `__indirect_function_table`. Slot zero is null. |

The module exports `memory` and an immutable `__heap_base` global. Place input and output buffers at or above that byte offset and keep them within the allocated pages. Recreate JavaScript typed-array views after memory growth. Pass valid pointers, element counts and aligned record addresses. The C spelling specifies the Gyr foreign-function boundary. Gyr does not link native or relocatable Wasm object files into a module.

After a trap or an exception thrown by a host import, discard the instance and instantiate the module again with fresh memory. A failed call can leave a partial update to a static or an active frame on the linear-memory stack.

### Memory for an embedder

By default, the module defines a memory with enough pages for its initial layout. Use `--initial-pages N` to request a specific initial size and `--max-pages N` to cap growth. Both counts are in 64 KiB pages, from 1 through 65536. The compiler rejects settings below the program's requirements. These flags work with `build`, `size`, `run`, `test` and `bench`. Without a maximum, the engine and the wasm32 address space determine the growth limit.

Use `--import-memory` with `build` or `size` for a module that takes its memory from `env.memory` and exports the same object. Supply a fresh, zero-initialized, unshared memory per instance with compatible limits. The compiler omits zero-initialized data from the module. A buffer reused across instances could contain stale static values.

```sh
build/gyr build --lib -Os --import-memory --initial-pages 2 --max-pages 16 \
    examples/wasm_bytes -o build/bytes.wasm
```

```js
import {readFile} from "node:fs/promises"

const bytes = await readFile("build/bytes.wasm")
const memory = new WebAssembly.Memory({initial: 2, maximum: 16})
const {instance} = await WebAssembly.instantiate(bytes, {env: {memory}})
const offset = instance.exports.__heap_base.value
new Uint8Array(memory.buffer, offset, 3).set([97, 98, 97])
console.log(instance.exports.count_byte(offset, 3, 97)) // 2
```

## Memory and services

Statics start at byte 1024. Optimized builds omit long zero runs. Large repeated initializers use a core start function that runs once at instantiation. It fills uniform bytes with `memory.fill` or expands one relocated element with `memory.copy`. This reduces the file size while preserving the linear memory layout. It calls no user code and is independent of the WASI `_start` export.

Growable arrays use a separate data stack with a default budget of 4 MiB, configurable with `[memory] data`. A Wasm instance has no guard pages, so the compiler emits explicit capacity checks. The optional `gyr run --statics` dump supports up to 511 KiB of mutable static storage.

Only addressable locals and copies of by-value arguments need call frames in linear memory. The compiler sums the frames on the deepest path through the call graph and allows additional space for a trap hook. In an optimized bare module without function imports, recursion, indirect calls or hooks, frames can use fixed addresses. Sibling calls reuse space. Debug builds, `--check-roots`, commands and modules with function imports use a checked stack pointer. Recursion, indirect calls or potentially reentrant imports add 1 MiB to the direct path estimate when frames are needed. The engine limits its own call depth separately.

- `hal.wasm.memory_size()` returns the page count. `memory_grow(n)` returns the previous count or `GROW_FAILED`. `heap_base()` returns the exported base address. `memory_fill(dst, byte)` and `memory_copy(dst, src)` operate on byte slices. Copy permits overlap and traps on a short destination.
- `std.mem` and `std.mem.region` acquire new pages, split free spans and reuse released storage. Memory growth preserves existing addresses. Wasm cannot shrink the instance's memory.
- WASI Preview 1 supplies streams, arguments, environment, filesystem access under preopened directories, clocks, random bytes and `poll_oneoff` for async waits. Timer-only waits require no descriptor table. The executor grows the table as it arms more descriptors. Argument and environment vectors, including their strings, each have a 1 MiB budget. The runner supplies a fixed set of preopened directories. Changing the working directory, changing permission bits and taking advisory file locks are unavailable. Private file maps read a snapshot into linear memory. Writes to that snapshot stay private. A runner can supply a certificate bundle to `os.roots.system_roots` by setting `SSL_CERT_FILE` to a guest path under a preopened directory.
- A Gyr check failure traps in a bare module. A command reports its reason and site. `gyr run` resolves that site to the original source location. A `#[trap]` hook receives `hal.power.Trap` before termination, except when the frame stack is exhausted. `hal.power.site` gives the low twelve bits of the site number.
- Gyr limits the combined layout of statics, runtime scratch space and stacks to 32,767 pages. An instance can reserve more pages for the embedder or grow up to the configured maximum. An individual function can have up to 50,000 parameters and locals combined, subject to Gyr's separate argument limit, and an encoded body of up to 7 MiB.
- The targets are single-threaded. Native threads, process creation, signals, sockets, desktop windows, GPU drivers, sampling profiles, dynamic linking and WASI Preview 2 component output are outside this backend. Use explicit host imports for additional services.

## Libraries

The in-memory search, archive, image and PDF libraries can run on WebAssembly. Their package requirements include host services and floating point. They can run without an MMU or native threads. The CPU portions of `gfx` support font parsing, shaping and rasterization. To supply fonts for `gfx.sysfont`, preopen a directory at `/usr/share/fonts` or under the guest’s `XDG_DATA_HOME/fonts`. The built-in test faces provide limited coverage when the guest has no fonts. The windowed GPU renderer requires a desktop host. Raft supports in-memory storage, and its disk store reports `Error.Unsupported` because Preview 1 lacks advisory locks.

Large inputs can need a larger data-stack budget. In particular, the JPEG XL encoder and decoder tests use `[memory] data = "512 MB"` across their checked stacks. Each instance needs an engine that permits that many pages. For a smaller example, run `build/gyr test --host wasm32-wasi --release lib/search/tests`.

Lua supports in-memory scripting and file I/O under preopened directories. Child processes are unavailable. Reticulum can process frames delivered by the embedder. Its socket helpers need a native host. WASI cannot set file modes, so `os.file.CAN_SET_MODE` is false and `write_atomic_mode` returns an error before creating a temporary file. This also applies to Reticulum storage that requires private permissions.

To run the compatible library suites, give the filesystem tests a disposable directory. This example removes it afterward.

```sh
(
    scratch=$(mktemp -d) || exit 1
    trap 'rm -rf "$scratch"' EXIT
    build/gyr lib matrix --targets wasm32 --release --verify \
        --wasi-dir "$scratch::/tmp" --wasi-env TMPDIR=/tmp
)
```

## Verification

Run `./test/run.sh test/wasm_backend wasm_backend` for the golden listings, diagnostics and execution tests. The test group uses Gyr's interpreter and additionally runs Node.js, Wasmtime and `wasm-tools` checks when available. Run `CHECK_ROOTS=1 sh test/host_corpus.sh build/gyr . wasm32` with a WASI runner for the portable programs, simulator expectations and standard library tests. The corpus also builds parameterized entry points as bare exports.
