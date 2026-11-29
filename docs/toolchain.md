# Toolchain guide

Gyr ships as one executable binary named `gyr`. The same binary compiles code, runs host programs, simulates microcontrollers, flashes hardware, checks stack depth and timing, runs tests and benchmarks, profiles programs, generates C bindings, and runs a language server.

## Building Gyr

Building Gyr requires Meson 1.1 or newer, Ninja, and a C11 compiler with libc.

Standard release build, compiled at `-O2` with assertions enabled:

```sh
meson setup build
meson compile -C build
```

Debug build with AddressSanitizer, UndefinedBehaviorSanitizer, and `GYR_DEBUG` to run the IR verifier after every compiler pass:

```sh
meson setup build-debug --buildtype=debug -Db_sanitize=address,undefined
meson compile -C build-debug
```

Run the test suite or install `bin/gyr` and `share/gyr/std`:

```sh
meson test -C build
meson install -C build
```

On macOS and Linux AArch64 hosts, Meson runs a two-stage bootstrap by default. Stage 0 builds `gyr-c` from C11 with a C deferred log decoder. Stage 0 then compiles `std/fmt/decode` into a C-ABI object and links it into the final `build/gyr` binary. Pass `-Ddecoder=c` to `meson setup` to keep the C decoder. Run `build/gyr --version` to see which decoder is linked.

## Project configuration with `gyr.toml`

A Gyr project directory contains a `gyr.toml` manifest and source files under `src/`, starting at `src/main.gyr`. Passing a directory or a `.gyr` file to `gyr` loads its project configuration automatically.

```toml
[project]
name = "sensor-node"
gyr = "0.1"

[target]
device = "rp2350"
clock = "150MHz"
opt = "size"

[memory]
data = "8 KB"
stacks = { clients = "4 KB" }

[std]
exec = "full"
features = { net = ["tls"] }

[deps]
my-sensor = { path = "../my-sensor" }
```

### Supported `gyr.toml` sections

| Section | Purpose | Common keys |
|---|---|---|
| `[project]` | Application metadata | `name`, `gyr` |
| `[package]` | Library or driver metadata | `name`, `version`, `tier`, `requires`, `features` |
| `[target]` | Default device or host target | `device`, `host`, `clock`, `opt` (`size`, `speed`, `debug`), `link` (`static`, `dynamic`), `wake` (`io_uring`, `epoll`, `kqueue`), `arch` |
| `[target.<name>]` | Per-target overrides | `clock`, `opt` |
| `[memory]` | Data-stack and subsystem budgets | `data`, `stacks`, `net`, `tls` |
| `[std]` | Standard library configuration | `exec` (`micro`, `full`), `tick`, `features` |
| `[build]` | Code generation policy | `overflow` (`trap`, `wrap`) |
| `[core.<name>]` | Multi-core configuration (`0`, `1`, `lp`) | `exec` |
| `[threads]` | Host worker thread limits | `workers`, `max` |
| `[cpu]` | Required host CPU instruction sets | `require` |
| `[program.<name>]` | Pin-sequencing engine override | `engine` (`pio`, `cpu`), `mode` (`burst`, `isr`) |
| `[shader]` | Host GPU shader engine override | `engine` (`msl`, `spirv`, `cpu_lanes`) |
| `[accel]` | Hardware accelerator override | `sha256`, `aes128`, `rng`, `crc32` (`hardware`, `software`) |
| `[security]` | Hardware protection and signing | `mpu` (`guard`), `key` |
| `[flash]` | Default programmer settings | `programmer`, `port`, `baud`, `bootloader` |
| `[debug]` | Debugger connection defaults | `target` |
| `[run]` | Container runner for cross-host runs | `container` |
| `[c]` | C interop inputs and limits | `libs`, `shared`, `headers`, `symbols`, `blobs`, `heap`, `stack_bound` |
| `[comptime]` | Compile-time I/O permissions and limits | `allow`, `budget` |
| `[bench]` | Benchmark configuration | `runs`, `tolerance` |
| `[deps]` | External path and git dependencies | `{ path = "..." }`, `{ git = "...", tag = "..." }`, `{ git = "...", rev = "..." }` |
| `[esp]`, `[partitions]` | ESP32 flash layout and partition tables | Flash mode, frequency, size, partition entries |
| `[size]`, `[examples]`, `[hardware]` | Driver size budgets and board metadata | Target size caps, example paths, `tested_on`, `boards` |

### Dependencies and lockfiles

External packages in `[deps]` resolve from local paths or git repositories cached under `$GYR_HOME/deps`, or `~/.gyr/deps` when `$GYR_HOME` is unset. A dependency with the same name as a built-in driver in `std/drivers/` overrides the built-in copy for that project.

- Run `gyr check --deps FILE` to print resolved dependency paths, git tags or commits, and cache hits.
- Pass `--locked` to any command to fail if a dependency is missing from `gyr.lock` or does not match the locked commit.

## Command reference

### Build, check, run, test, and format

| Command | Action |
|---|---|
| `gyr build FILE [--target PART \| --host HOST] [-o OUT]` | Compiles to an Intel HEX, UF2, ESP32 `.bin`, raw `.bin`, ELF64, Mach-O 64, or PE32+ executable. Prints a one-line flash, RAM, and stack bar. Writes DWARF debug info beside the image unless `--strip` is passed. |
| `gyr build --asm FILE` | Prints the generated disassembly listing instead of writing an image. |
| `gyr build --lib FILE -o LIB` | Builds a C-ABI static library (`.a`), shared library (`.so`, `.dylib`, `.dll`), and generated C header for `pub extern "C"` functions. |
| `gyr check FILE` | Type-checks the program without emitting machine code. Supports `--layout`, `--roots`, `--comptime`, `--manifest`, `--logs`, `--programs`, `--shaders`, `--cores`, and `--deps`. |
| `gyr run [--host HOST] FILE [-- ARGS...]` | Builds and executes a host program. Supports `--watch` to rebuild on file save, `--until TIME` for a timeout, `--statics` to print static byte contents on exit, and `--check-roots` for runtime root verification on AArch64 hosts. |
| `gyr test PATH [--target PART \| --host HOST]` | Runs `#[test]` functions in the simulator for bare-metal targets or natively as isolated processes for hosts. |
| `gyr fmt FILE` | Formats `.gyr` source files in place. Use `--check` to verify formatting without editing, or `-o -` to write to stdout. |
| `gyr lsp` | Starts the built-in Language Server Protocol server over standard input and output. |

`gyr new` and `gyr doc` appear in `gyr --help` but are not implemented yet.

### Analysis, benchmarking, and profiling

| Command | Action |
|---|---|
| `gyr size FILE` | Prints per-function and per-static byte counts. Supports `-v` for backend details, `--why FN` for the call chain keeping a function alive, `--checks` for remaining bounds and overflow checks, `--traps` for trap sites and `.block()` calls, `--tasks` for task state sizes, `--events` for waiter analysis, `--stacks` for data-stack bounds, `--unsafe` for escape hatches, `--accel` for accelerator resolution, `--mpu` for MPU or PMP regions, `--shader NAME` for shader kernel stats, and `--driver NAME` for driver budget checks. |
| `gyr stack FILE` | Reports worst-case call-stack depth for `main`, each interrupt handler, each core, and each thread, including interrupt nesting and declared C stack bounds. |
| `gyr timing [FN] FILE` | Estimates CPU cycle counts per function and checks interrupt handler budgets. Pass `--strict-timing` to treat an over-budget ISR or cached-flash ISR budget as an error. |
| `gyr bench PATH --host HOST` | Runs `#[bench]` functions using the host cycle counter and prints median and spread over `[bench] runs`. Rejects noisy results above `[bench] tolerance`. Supports `--runs N`, `--diff`, and `--json`. |
| `gyr prof [--host HOST] FILE [-- ARGS...]` | Samples a running host program using `SIGPROF` timers (`--source timer`) or Linux `perf_event_open` (`--source perf`) and attributes samples to functions, tasks, and threads. Supports `--rate HZ`, `--until TIME`, `--flame [-o FILE]`, `--raw`, and `--samples FILE`. |
| `gyr prof --gpu FILE [--until 20s]` | Reads GPU timestamp queries per frame and prints frame rate, frame interval percentiles, and mean GPU time per shader stage. |

### Simulation, flashing, debugging, and security

| Command | Action |
|---|---|
| `gyr sim PROG [SCRIPT.sim]` | Runs a `.gyr`, `.hex`, `.bin`, or `.uf2` program on the built-in AVR, Cortex-M, or RV32 simulator. Supports `--until TIME`, `--vcd FILE` for waveform dumps, `--trace`, `--disasm`, `--profile`, `--xip`, `--log FILE`, `--frames`, `--net fd:N\|tap:NAME`, `--gdb PORT`, and `--machine FILE`. |
| `gyr flash PROG [--programmer P]` | Programs a connected board via `stk500v1`, `micronucleus`, `uf2`, `cmsis-dap`, or `esp`. Supports `--port PATH`, `--drive PATH`, `--probe PATH`, `--dry-run`, `--secure`, and `--monitor` to decode deferred logs or COBS frames after flashing. |
| `gyr debug PROG` | Wraps GDB or LLDB with awareness of Gyr registers, ISRs, and tasks. Supports `--connect HOST:PORT`, `--sim`, `--probe PATH`, `--dump`, `--decode REG=VAL`, and `--regs gdb\|lldb`. |
| `gyr sign FILE` | Applies and verifies an ad hoc code signature on a macOS Mach-O executable (`gyr build` signs automatically). |
| `gyr crypto SUBCMD` | Computes `sha256`, inspects PEM RSA keys (`key`), signs and verifies RSA-PSS payloads (`sign`, `verify`), and builds or dumps ESP32 Secure Boot V2 blocks (`block`, `dump-block`). |
| `gyr fuse [--read \| --table \| --from DUMP \| --dry-run]` | Reads and decodes ESP32 eFuse tables or previews changes without burning any bits. |
| `gyr device list [FILE]` | Lists available embedded device manifests and optionally checks which targets accept `FILE`. |
| `gyr host list [FILE]` | Lists available host manifests and optionally checks which hosts accept `FILE`. |

### C interop and compiler internals

| Command | Action |
|---|---|
| `gyr bindgen HEADER.h` | Parses a C header with Gyr's bundled preprocessor and declaration parser and emits `extern "C"` declarations. |
| `gyr cparse HEADER.h` | Inspects C header declarations, constants, and struct layouts under a chosen ABI (`--abi aarch64\|lp64\|sysv64\|win64`, `-I DIR`, `-D NAME=VAL`, `-E`). |
| `gyr link FILE` | Inspects `.a` archives and `.o` ELF objects (`--dump`), or links C object files at fixed addresses for Thumb or RV32. |
| `gyr ir [--after STAGE] [--verify] [-v] FILE` | Prints the intermediate representation after a named pass (`lower`, `reach`, `mono`, `mconst`, `checks`, `checkfree`, `flatten`, `async`, `inline`, `vectorize`, `speed`) and runs the IR verifier. |
| `gyr lex FILE`, `gyr parse [--ast] FILE` | Prints the token stream or parsed syntax tree. |

## Incremental compilation cache

Gyr stores module analysis and IR cache entries under `.gyr/cache`. Pass `--cache` to print per-module cache hits and misses, or `--no-cache` to bypass the cache without reading or writing it.
