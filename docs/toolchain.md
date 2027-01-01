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

Run the test suite or install `bin/gyr`, `share/gyr/std` and `share/gyr/lib`:

```sh
meson test -C build
meson install -C build
```

The install copies `std/` and `lib/` with `tools/install_tree.sh`: in a git checkout only the files git tracks (no `.gyr/` caches, no built examples), in a tarball every file but `.gyr/`, `*.dSYM/` and `.DS_Store`. It replaces an earlier install of the two directories whole, so a removed module does not linger; `meson uninstall` leaves them. An installed `gyr` finds `share/gyr/std` and `share/gyr/lib` beside its `bin/`.

On macOS and Linux AArch64 hosts, Meson runs a two-stage bootstrap by default. Stage 0 builds `gyr-c` from C11 with a C deferred log decoder. Stage 0 then compiles `std/fmt/decode` into a C-ABI object and links it into the final `build/gyr` binary. Pass `-Ddecoder=c` to `meson setup` to keep the C decoder. Run `build/gyr --version` to see which decoder is linked.

### Building on Windows

Gyr builds natively on Windows x86-64 with MSVC (the "Desktop development with C++" workload; tested with Visual Studio 2026, and any version with `/std:c11`, 2019 16.8 on, should do) and Meson's installer, from any shell:

```sh
meson setup build --vsenv
meson compile -C build
```

`--vsenv` finds Visual Studio without a Developer Prompt. In that build `src/win32/` gives the compiler the POSIX headers and functions the UCRT lacks (`unistd.h`, `dirent.h`, `poll.h`, `sys/wait.h`, `realpath`, `mkdtemp`, `open_memstream`, ...), and `src/win32/msvc.h`, force-included, the GCC builtins. Processes start through `CreateProcess` in place of `fork` and `exec`, so `gyr run`, `gyr test`, `gyr prof`, `[run] container` commands (under the `sh` on `PATH`) and `gyr deps`' git work, and `windows-x86_64` is the native host. Not yet on Windows: serial ports (`gyr flash` to a board over USB serial, `--monitor` of a live port; a capture file works), the CMSIS-DAP probe, the TAP network device, and `gyr debug --sim` or with a probe, which fork the simulator or the probe's server beside the debugger (run `gyr sim --gdb` or `gyr debug --gdb` and point the debugger at it). The unit tests whose fakes are pseudo-terminals, `fork` or sockets (`dap`, `esp`, `flash`, `rsp`, `sim_net`) are not built there.

Check out with Git's line-ending conversion off: the repository's `.gitattributes` keeps every file as committed, since Gyr reads its sources byte for byte and the golden tests compare bytes. Five files under `std/hal/devices/` are symbolic links, which Git for Windows creates only with `core.symlinks=true` and Developer Mode on; without them the `rv32e`, `rv32full` and `rv32noa` parts do not load. The test scripts are POSIX `sh`: run them from Git for Windows' or MSYS2's shell, on the `--vsenv` build directory, as CI's `windows-test` job does (`test/meson.sh` cannot set up MSVC by itself):

```sh
OUT=build GYR_BUILT=1 ./test/run.sh
```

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
| `[project]` | Application metadata (`requires`: what a test project's suite needs of the part, in `[package]`'s grammar; `gyr test` skips the suite on a part without it) | `name`, `gyr`, `requires` |
| `[app]` | [Desktop](#desktop-applications), [Android](android.md) and [iPhone](ios.md) bundles and Windows GUI resources | `name`, `identifier`, `version`, `icon`, `extensions`, `schemes` |
| `[android]` | [Android deployment, permissions and packaging](android.md#configure-the-app) | `min_sdk`, `target_sdk`, `version_code`, `internet`, `permissions`, `abis`, `icon_background`, `splash_background`, `splash_icon`, `release_keystore`, `release_key_alias` |
| `[ios]` | [iOS deployment target and interface orientations](ios.md#configure-the-app) | `minimum_version`, `orientations`, `microphone_usage`, `motion_usage` |
| `[package]` | Library or driver metadata | `name`, `version`, `tier`, `requires`, `features` |
| `[target]` | Default device or host target (`host = "native"`: the machine gyr runs on; a `[project]` without `device` or `host` is native too; `device = "none"`, like a `[package]`, names no part, the ATtiny85 where a simulator needs one) | `device`, `host`, `clock`, `opt` (`size`, `speed`, `debug`), `link` (`static`, `dynamic`), `wake` (`io_uring`, `epoll`, `kqueue`), `arch` |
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
| `[c]` | C interop inputs and limits | `objects`, `archives`, `libs`, `shared`, `headers`, `symbols`, `blobs`, `heap`, `stack_bound` |
| `[c.android]` | [Android native inputs](mobile.md#isolate-platform-code) and NDK system libraries | `objects`, `archives`, `shared` |
| `[c.ios]` | [SDK frameworks and system libraries](ios.md#link-native-code-into-a-gyr-app) for both iOS targets | `objects`, `archives`, `shared` |
| `[comptime]` | Compile-time I/O permissions and limits | `allow`, `budget` |
| `[bench]` | Benchmark configuration | `runs`, `tolerance` |
| `[deps]` | Bundled, path and git dependencies | `{ lib = "..." }`, `{ path = "..." }`, `{ git = "...", tag = "..." }`, `{ git = "...", rev = "..." }` |
| `[esp]`, `[partitions]` | ESP32 flash layout and partition tables | Flash mode, frequency, size, partition entries |
| `[size]`, `[examples]`, `[hardware]` | Driver size budgets and board metadata | Target size caps, example paths, `tested_on`, `boards` |

### Dependencies and lockfiles

External packages in `[deps]` resolve from local paths or git repositories cached under `$GYR_HOME/deps`, or `~/.gyr/deps` when `$GYR_HOME` is unset. Packages kept in this repository outside `std` live under `lib/` (`lib/gfx`, docs/stdlib.md). A project names one with `gfx = { lib = "gfx" }`, which finds the `lib/` beside the standard library: the source tree's `lib/` for a gyr built in it, `share/gyr/lib` for an installed one, or the directory `$GYR_LIB` names. `gyr.lock` records it as `lib = "gfx"`, and the package's own path dependencies (`lib/gui`'s `../gfx`) resolve from there. A path dependency (`{ path = "../lib/gfx" }`) works too, from inside the source tree. A dependency with the same name as a built-in driver in `std/drivers/` overrides the built-in copy for that project.

- Run `gyr check --deps FILE` to print resolved dependency paths, git tags or commits, and cache hits.
- Pass `--locked` to any command to fail if a dependency is missing from `gyr.lock` or does not match the locked commit.

### Finding and managing bundled libraries

```sh
gyr lib list
gyr lib search database
gyr lib info postgres --json
gyr lib add gui img
gyr lib tree
gyr lib remove img
gyr lib doctor
```

All `lib` commands accept `--json`. The output is one object with `ok` and
`diagnostics`. Use `packages` for discovery, `dependencies` for a project
graph and `results` for a matrix. Search matches package names and descriptions
without regard to ASCII case. Info lists public modules, documentation and
example locations, `[c]` shared libraries by OS, minimum tier, additional
capabilities and required standard library features. Its target list checks
the installed manifests against the declared tier and requirements. Use the
matrix to check a particular workload.

Add and remove edit the nearest `gyr.toml`, including from a subdirectory.
They validate the entire request before replacing the file. Adding an existing
bundled dependency is harmless. Removal accepts direct bundled dependencies
only. A transitive dependency can still appear in the tree. Run a normal
`gyr check` or build to refresh the lockfile. Doctor resolves the graph offline,
checks requested features and checks `src/main.gyr` when present. For example,
after adding `postgres`, enable `features = { net = ["tls"] }` in `[std]`.
Outside a project, tree and doctor inspect the installed packages.

### RV32 flash optimization

Set `host = "wasm32"` in `[target]` for an embeddable [WebAssembly module](wasm.md), or `host = "wasm32-wasi"` for a WASI Preview 1 command. Both targets accept `--target` and `--host`. The command-line optimization profile takes precedence over `[target] opt`. Use `--release` (`-O2` or `-O3`) for speed, `-Os` or `-Oz` for size, and `-O0` for debug builds. `-O1` or `-O` selects the default profile even when the project specifies another one. On Wasm, `--no-simd` generates scalar code for engines without SIMD128.

Explicitly setting `opt = "size"` under `[target]` on RV32 reduces the
inlining budget for repeated calls, simplifies the IR after async lowering,
and uses shared copy and fill routines more often. Functions with multiple
returns and saved registers share one restore sequence when all jumps
can reach it. Earlier returns execute one extra forward jump. This leaves
the frame size unchanged.

On cores with compressed instructions, size mode also reuses argument
registers for temporary values when the registers are free for the full
lifetime of the temporary. It gives `s0` and `s1` to values that benefit
most from short encodings without changing which registers the function
saves. On full-register RV32 images the compiler can also place small
zero-initialized globals ahead of large buffers to improve access through
`gp`. Omit the setting for the default inlining and layout policy. Both
modes use compressed instructions when supported. Check stack bounds and
timings when changing modes.

For Thumb and RV32 images linked with C objects, `gyr size -v` reports
`module:` rows on stderr with code and flash constants attributed to the
source module, including inlined code. The `[binding]` rows sum to the
binding subtotal on the `gyr code` line. The `<other>` row includes
startup, unmapped instructions, initial data and padding. Source rows
for multi-file modules are included in their module totals. See the
[ESP32-C3 measurements](../bench/esp32c3.md).

## Command reference

### Build, check, run, test, and format

| Command | Action |
|---|---|
| `gyr new NAME [--host HOST \| --target PART]` | Creates the directory `NAME` (or fills an existing one, such as `.`) with `gyr.toml` and `src/main.gyr`, and prints the files it created. Without a target, the project is a hello world for the machine gyr runs on: its `[target]` is `host = "native"`, so `gyr build`, `gyr run` and `gyr test` all pick the native host, and the same `gyr.toml` works on another machine. `--host` or `--target` writes a `[target]` section, validated against the installed manifests; a device project gets `fn main() -> never { loop {} }`. The project name is the directory name: letters, digits, `-` and `_`, starting with a letter. It refuses, changing nothing, if `gyr.toml` or `src/main.gyr` already exists. |
| `gyr build [FILE] [--target PART \| --host HOST] [-o OUT]` | Compiles to an Intel HEX, UF2, ESP32 `.bin`, raw `.bin`, ELF64, Mach-O 64, PE32+ executable, or WebAssembly core module. The target is `--target`/`--host`, else `[target]` of `gyr.toml`, else the native host (as for `gyr run`), so `gyr build hello.gyr` on Windows writes `hello.exe`; a file that uses a part's HAL (`use hal.gpio`, anything under `hal.` but `hal.host`) and names no part is an error instead. Prints a one-line flash, RAM, and stack bar. Native debug builds support DWARF. Wasm builds with `--debug` or `-O0` include a name section. Use `--strip` to omit debug information. |
| `gyr new NAME --template desktop` | Creates a [GUI application](#desktop-applications) with a window, an event-driven counter and packaging metadata. Accepts an optional host. |
| `gyr new NAME --target android` | Creates an [Android NativeActivity app](android.md) with a Vulkan starter and `android-aarch64` as its default host. |
| `gyr new NAME --target android --template gui` | Creates a [touch-driven checklist](android.md#build-a-touch-interface) with `lib/gui`, filtering and saved activity state. |
| `gyr android doctor` | Checks the JDK, SDK, NDK, packaging tools and adb. |
| `gyr android devices` | Lists connected devices and local Android Virtual Devices with their API levels and ABIs. |
| `gyr run PROJECT --target android [--device SERIAL] [--logs]` | Builds and launches an APK on an ARM64 device. Use `--target android-x86_64` for x86-64. Can [boot an emulator](android.md#run-on-a-phone-or-emulator) automatically or by `--device avd:NAME`. Follows logs with Gyr source locations when requested. |
| `gyr build PROJECT --target android [-o NAME.apk]` | Builds a signed APK with the project's usual optimization profile. |
| `gyr package [PROJECT] --target android [--format FORMAT] [--release] [--native-symbols] [-o OUT]` | Builds an [optimized APK or Android App Bundle](android.md#package-for-distribution). The format is `apk` (default) or `aab`. Use `--native-symbols` for a symbols ZIP. `--release` includes symbols and requires a configured signing key. Android projects can omit `--target`. |
| `gyr new NAME --template mobile` | Creates a [shared shader app](mobile.md) with Vulkan on Android and Metal on iOS. Defaults to `ios-sim-aarch64`. |
| `gyr new NAME --template mobile-gui` | Creates a [shared packing list](mobile.md#choose-a-starter) with text input, touch scrolling and haptic feedback. Defaults to `ios-sim-aarch64`. |
| `gyr run PROJECT --target ios-sim-aarch64 [-- ARGS...]` | Builds, installs and launches the app on a compatible iPhone simulator. |
| `gyr run PROJECT --target ios-aarch64 [-- ARGS...]` | Builds, signs, installs and launches the app on a [configured iPhone](ios.md#run-on-an-iphone). |
| `gyr build PROJECT --target ios-aarch64 --release --bundle [-o NAME.app]` | Builds an iPhone app with Xcode. Device signing requires a team in the project's local settings or `GYR_IOS_TEAM`. |
| `gyr package [PROJECT] [--target ios-aarch64] [-o NAME.ipa]` | Builds a device IPA with the release profile by default. See [signing](ios.md#build-and-sign). |
| `gyr new NAME --template game2d` | Creates a desktop [2D game](game.md) by default. Choose `--target android` or an iOS target for the touch-controlled Rally starter. |
| `gyr build --release --bundle [PROJECT] [-o DIR]` | Selects speed optimizations and packages a [desktop application](#desktop-applications) or game and its assets in a new directory. Both options can be used independently. If a function exceeds the range analysis budget, Gyr keeps its runtime checks. Use `-v` to see which functions exceeded the budget. See [desktop releases](game.md#desktop-releases). |
| `gyr build --asm FILE` | Prints the generated listing. For Wasm, it emits WAT and can also write the binary with `-o FILE.wasm`. |
| `gyr build --lib FILE -o LIB` | Builds a C-ABI library and generated C header for `pub extern "C"` functions. The target determines supported outputs. Android supports [ELF objects and static archives](android.md#write-native-code). Both iOS targets support [Mach-O objects and static archives](ios.md#use-gyr-from-an-existing-xcode-project). On Wasm, builds a module exporting those functions. |
| `gyr check [FILE] [--target PART \| --host HOST]` | [Checks the program](#what-gyr-check-covers) without emitting machine code. Supports `--layout`, `--roots`, `--comptime`, `--manifest`, `--pins`, `--logs`, `--programs`, `--shaders`, `--cores`, and `--deps`. |
| `gyr run [--host HOST] [FILE] [-- ARGS...]` | Builds and executes a host program, by default for the native host unless `gyr.toml` names a target. Supports `--watch` to rebuild on file save, `--until TIME` for a timeout, `--statics` to print static byte contents on exit, and `--check-roots` for runtime root verification on AArch64 hosts. A trap names its source location (`gyr: trap: overflow at x.gyr:4:23`), see [Trap locations](#trap-locations). |
| `gyr test [PATH] [--affected] [--watch] [--filter NAME] [--target PART \| --host HOST]` | Runs `#[test]` functions in the simulator for bare-metal targets or as isolated processes for hosts, including through a WASI runner. The target is `--target`/`--host`, else `[target]` of `gyr.toml`, else the native host for a `[project]`, else the ATtiny85 simulator (a `[package]`'s tests, or files outside any project). A suite whose `gyr.toml` has `[project] requires` that the part lacks (`requires = ["fpu32"]` under `--target rp2040`) prints `skip` with the reason and counts neither as passed nor failed. |
| `gyr clean [DIR] [--prune]` | Empties the build cache of the project at or above `DIR` (default: the current directory), its `.gyr/cache`, or the directory `$GYR_CACHE` names, and prints what it removed. `--prune` removes only the entries the limits below do not keep. Only the cache's own files go: `.gyr/bench` and `.gyr/stacks` stay. |
| `gyr fmt FILE` | Formats `.gyr` source files in place. Use `--check` to verify formatting without editing, or `-o -` to write to stdout. |
| `gyr doc [PATH ...] [-o FILE] [--format html \| md \| json] [--private]` | Writes a [single-file API reference](#generating-api-documentation) for source files, directories or projects. |
| `gyr lsp` | Starts the built-in [language server](lsp.md) over standard input and output. |

`gyr build`, `gyr check` and `gyr run` without a path use the project in the working directory (`.` when it holds `gyr.toml` and `src/main.gyr`); `gyr test` without a path looks under `.`. `--host native`, or a bare `--host` (last, or followed by an option or by an argument with `.` or `/`, such as `gyr test --host .`), names the machine gyr runs on.

#### What `gyr check` covers

Use the same `--target` or `--host` as the build. A standalone host program
with `fn main` defaults to the native host. The language server uses the same
checks on open buffers.

| Where a restriction applies | Examples |
|---|---|
| Runtime code, including functions checked without a main program | Storing functions or futures in aggregates, returning a function, using a range as a value, comparing arrays with `==`, borrowing `()`, negative constant indices and generic calls with no concrete argument type. |
| Compile-time evaluation | Static initializers must be computable. A helper used only at compile time can keep a table of functions or compare arrays. |
| Code reachable from an entry point on a known target | Specializing generic calls, checking memory spaces and target capabilities, expanding function arguments, checking event waiters and constructing async state machines. |

When an entry point and target are available, `check` runs the build passes
through async lowering and discards the resulting IR. This can take longer
for programs with many async tasks. A standalone module can still be checked
without an entry point. Its target-dependent uses will be checked in the
calling program. Machine code generation, linking and final image size checks
still require a build.

#### Test selection and hardware inspection

`gyr test` and `gyr bench` walk directory trees in path order, skipping hidden entries. Each `tests/` or `benches/` directory with Gyr sources forms one image. Files passed explicitly form one image together. For example, `gyr test std` runs the standard library in one invocation. An explicit benchmark project with `src/main.gyr` still benchmarks its program.

Discovery uses an iterative walk with no fixed nesting depth. On POSIX it skips links back to ancestor directories. On Windows it skips directory reparse points. Suites with up to 256 cases use a one-byte selector. Larger suites use a 32-bit selector and still build one image, which must fit the target's flash and RAM. Operating system path and command-line limits still apply.

`gyr test --filter selected test/testing/filter.gyr` runs the test whose function name exactly matches `selected`. With a directory, the filter applies to each suite. No runnable matches produce an error. Each suite is still parsed and checked, including the signatures of the other tests.

Run `gyr test --watch std` to test once and keep testing on save. Watch
mode uses `--affected` from the first run, so a suite that already passed
with identical inputs can skip immediately. It watches source and manifest
files, imported modules, compile-time file reads and the directories used
to discover suites. A save during a run triggers another pass after that
run finishes. Test failures and compile errors leave the watcher running.
Press Ctrl-C to stop. Use `--filter NAME` to run a specific test on every
change or `--no-cache` to rerun all selected tests.

Use `gyr test --affected std` for one run. The first run tests each
suite. After a successful run, editing just a function body reruns the tests
that reach it. This includes editing a test itself, a method it calls or a
helper several imports away. Gyr also tracks reads of explicitly typed
constants and statics initialized with a scalar literal. For example,
changing `const STEP: u8 = 1` to `const STEP: u8 = 2` reruns the tests
that read `STEP` directly or through helpers. Unchanged cases print a
`skip` count and contribute nothing to the pass count.

Gyr discovers and checks every suite and still builds the entire image when
its inputs change. Editing a signature, a shared input such as a constant
used in another initializer, the set of tests or other text outside the
tracked bodies and initializers reruns the suite. Gyr also runs the suite in full
after a failed test or when it cannot narrow down the callers, for example on
an indirect call. An unchanged suite skips code generation and execution.
Gyr compares the loaded sources, manifests, headers, resolved
dependencies, compile-time file reads, target, compiler, build options,
runner command and time limit. Results live in the [compilation cache](#incremental-compilation-cache).
Suites without a project use `.gyr/cache` in the working directory unless
`GYR_CACHE` selects another location. A missing, invalid or disabled cache
causes a full run. Use `gyr clean` to clear the records.

Plain `gyr test` and explicit `--filter NAME` always run the selected tests
and leave the `--affected` records alone. Suites linking C files or
declaring shared libraries, and runs with WASI grants or `-v`, also run in
full. Use plain `gyr test` for changes outside the compiler inputs, such as
fixtures read at runtime, environment variables or external services.

`gyr check --target attiny85 --pins test/manifest/pins.gyr` lists each pin by port and bit. A claimed pin includes the owning binding when available, the function making the claim and the source location. Duplicate claims produce the compiler's diagnostics. Add `--manifest` to see register addresses, fields and access modes too.

#### Gyr editor commands

In `examples/code`, choose **Gyr** from the menu or the lower panel. Build (Cmd-Shift-B), Run (F5) and Test Project use the project containing the active file. Click the play marker beside a `#[test]` attribute or press Cmd-Shift-U inside a test to run just that function. The target selector applies to the compiler and Gyr language server for the session. **Project default** restores target discovery from the manifest.

The panel displays searchable output from the saved sources. **AST** uses the active file. **IR**, **Assembly** and **Memory** use the project entry point when present. **Registers & pins** runs the hardware inspection above for the chosen device. Use **Find in output** and Return to locate a symbol, register or pin. The editor displays up to 32 MiB per command. Use the integrated terminal for interactive programs. The editor sets `GYR_RUN_MANAGED=1` for Run so that Stop ends the launched process group along with `gyr run`.

#### Generating API documentation

Run `gyr doc` in a project to write **`doc.html`** in the working directory. Open it directly in a browser. The styles and search script are embedded, so the file works offline. Press `/` to search the index by file or symbol and Escape to clear it. The index and declaration links also work with JavaScript disabled.

```sh
gyr doc
gyr doc std/bytes std/str -o api.html
gyr doc lib/gfx -o gfx.md
gyr doc src/main.gyr --private --format md -o -
```

All inputs go into one file. With no paths, Gyr reads the current directory. For a directory with `gyr.toml` and `src/`, it documents `src/`. For other directories it visits `.gyr` files recursively in path order, skipping hidden entries. Each file is parsed independently without choosing a target or executing compile-time code. Syntax errors leave any existing output untouched.

A `.md` or `.markdown` output name selects Markdown. An explicit `--format html` or `--format md` takes precedence. Without `-o`, Markdown goes to `doc.md`. Use `-o -` to print either format to standard output.

By default, the reference includes `pub` declarations, re-exports and public struct fields. Pass `--private` to include internal declarations and fields. Function bodies and static initializers are omitted. Put a block of `//` or `///` comments immediately above a declaration or its attributes. For fields, variants and trait methods, a trailing comment on the same line also works. Start the file with a separate comment block for the overview. A bare `//` separates paragraphs, and four spaces after the usual comment space introduce a code example.

```gyr
// Counter utilities.
//
//     let n = increment(3)

// Returns the next counter value.
pub fn increment(n: u32) -> u32 { n + 1 }
```

#### Combined reference, examples and API checks

```sh
gyr doc --all
gyr doc --test lib/search
gyr doc --check lib/gui --json
gyr api snapshot lib/search -o before.json
gyr doc --json lib/search -o after.json
gyr api diff before.json after.json
gyr api diff v0.1.0 HEAD --json
```

`--all` indexes installed `std` and `lib` together. Search for a qualified
name such as `search.Hit`. HTML signature links follow local and qualified
names and file imports, including aliases, within the generated index.
Unresolved references remain text. The index is source-based and may contain
several target variants. Badges describe declared requirements. They do
not guarantee that the implementation builds on a particular target.

`--check` lists undocumented public declarations, fields, variants and trait methods and exits 1
when any are missing. `--test` looks for fenced `gyr` examples in line
comments and the input directory's README.md. A complete `fn main()` program
or a block with `#[test]` runs on the native host. Use a `gyr,run` fence to
run statements inside a generated main. Other fragments are skipped.
Each example gets a temporary project and a ten-second timeout by default
(`--until TIME`). Only test trusted sources. Examples run with the caller's
permissions.

`--json`, `--format json`, a `.json` output, and `api snapshot` produce
a `symbols` array with module, name, kind, canonical signature and location.
JSON defaults to stdout. Diff accepts snapshots or Git revisions. At the Gyr
root, revisions cover `std/` and `lib/`. Inside a package, they cover the
current directory at both revisions. Removed symbols and changes to a public
signature are flagged as potentially breaking (exit 1). Additions alone
pass. This is a conservative source comparison. It ignores function bodies,
comments and line numbers and cannot establish binary compatibility.

#### Trap locations

A host program's shared trap handler writes one line to stderr and exits with status 128 + the reason code: `gyr: trap: REASON at text+0xOFF`. `OFF` is the offset, in hex, of the trapping call from the start of the image's `.text` (`__text` on Mach-O), so it is the same on every run despite ASLR. The image carries no location table: the line costs about 100 bytes of handler code, and only in programs that can trap. `gyr run`, which built the image and still holds its trap sites, relays the program's stderr and rewrites a trap line's `at text+0xOFF` to the check's `FILE:LINE:COL`, such as `gyr: trap: overflow at x.gyr:4:23`. `gyr test` names the location the same way in its verdicts. When you run an image directly, find `.text + OFF` in `gyr build --asm` for the same source. A guard-page trap (`gyr: trap: stack: data stack 0 ran into its guard page at text+0xOFF`, likewise for a thread's stack and, under `--check-roots`, the main stack) also names its place. The fault handler takes the faulting instruction's address from the signal context (the `ucontext`'s pc on macOS and Linux, the exception record's `ExceptionAddress` in the Windows vectored handler), and `OFF` is that instruction's offset. Because no trap call is at that address, `gyr run` and `gyr test` map it through the line table that the compiler also uses for DWARF `.debug_line`: the closest mapped instruction at or before it in the same function, or the function's own declaration for a fault in its prologue, such as a frame that overflows the stack. A fault in C or DLL code outside the image prints `in code outside the image` instead of an offset (only images that import code carry this check). An offset in a runtime helper is left raw. Only images with guard pages pay for this, about 100 bytes of handler code. Because `gyr run` reads the program's stderr through a pipe whenever the image has trap sites or guard pages, `stderr_is_tty()` is false under `gyr run` for such programs. The root-check reports (`gyr: trap: root: ...`) describe their own sites and are passed through unchanged.

### Analysis, benchmarking, and profiling

| Command | Action |
|---|---|
| `gyr size FILE` | Prints per-function and per-static byte counts. Supports `-v` for backend details, `--why FN` for the call chain keeping a function alive, `--checks` for remaining bounds and overflow checks, `--traps` for trap sites and `.block()` calls, `--tasks` for task state sizes, `--events` for waiter analysis, `--stacks` for data-stack bounds, `--unsafe` for escape hatches, `--accel` for accelerator resolution, `--mpu` for MPU or PMP regions, `--shader NAME` for shader kernel stats, and `--driver NAME` for driver budget checks. |
| `gyr stack FILE` | Reports worst-case call-stack depth for `main`, each interrupt handler, each core, and each thread, including interrupt nesting and declared C stack bounds. |
| `gyr timing [FN] FILE` | Estimates CPU cycle counts per function and checks interrupt handler budgets. Pass `--strict-timing` to treat an over-budget ISR or cached-flash ISR budget as an error. |
| `gyr bench PATH --host HOST` | Runs `#[bench]` functions using the host cycle counter (the monotonic clock on WASI) and prints median and spread over `[bench] runs`. Rejects noisy results above `[bench] tolerance`. Supports `--runs N`, `--diff`, `--check-regression PCT`, and `--json`. |
| `gyr prof [--host HOST] FILE [-- ARGS...]` | Samples a running host program using `SIGPROF` timers (`--source timer`) or Linux `perf_event_open` (`--source perf`) and attributes samples to functions, tasks, and threads. Supports `--rate HZ`, `--until TIME`, `--flame [-o FILE]`, `--raw`, and `--samples FILE`. |
| `gyr gpu info [--shader-engine ENGINE]` | Reports the selected adapter, limits, formats and sample counts. |
| `gyr gpu inspect TRACE [--headless PNG]` | Browse a live or saved [GPU capture](graphics.md#inspect-a-frame) and its memory history, or save the view as a PNG. |
| `gyr run --gpu-debug PROJECT` | Enables [GPU validation and frame tracing](graphics.md#gpu-diagnostics). Also available on `build`. |
| `gyr check --emit-shaders DIR PROJECT` | Exports Metal or Vulkan images for [live shader editing](graphics.md#live-shader-editing). |
| `gyr prof --gpu FILE [--until 20s]` | Reads GPU timestamp queries per frame and prints frame rate, frame interval percentiles, and mean GPU time per shader stage. |

#### Library compatibility and resource use

```sh
gyr lib matrix
gyr lib matrix img --targets all --json
gyr lib matrix raft --targets native,rp2040
gyr size --lib mqtt
gyr size --lib raft --target rp2040 --compare HEAD --json
gyr bench --compare main
```

Matrix defaults to all installed hosts and devices. A comma-separated list
selects a subset. Each row describes the package's `tests/` image, including
the harness, linked dependencies and reachable code. `[package] device_test`
can select one file in that directory for devices. Raft uses `core.gyr` to
exercise the in-memory implementation. `test_fixtures` lists files required
in the working directory for execution, such as QUIC's test certificate and
key. Use the package test script when it needs to prepare these files.

A failed requirement skips compilation. A compatible manifest leads to an
actual build and, when possible, execution in the simulator, natively or
through a configured host runner. Inspect `compiled`, `ran`, `passed`,
`failed` and `reason` separately. Incompatibilities and cross-build failures
are report rows. Failed tests return a nonzero exit code.
`size --lib` defaults to the native host and only builds the test image.

Sizes are bytes. `image` is the executable size or device flash footprint,
`flash` applies to devices, `ram` counts static storage, and `stack` is
the compiler's main stack bound. `data_stack` is the data-stack region,
which can include guards and virtual address reservations on hosts. It can
overlap static RAM on devices. These columns should not be added together.
When a host test reports resident bytes, `data_stack_high_water` lists the
largest observed usage of each stack across the tests, in stack order.
Unavailable or unbounded values appear as a dash or JSON null.

`--compare REV` uses Git and tar to export a temporary copy without switching
branches. Size and matrix rebuild the same workload from the revision's
`lib/` and report signed byte deltas (current minus baseline). Bench runs
the baseline first, matches benchmark names within each root and reports
median and image changes. Supply paths relative to the working directory.
Benchmark comparisons leave the saved last run alone and work with
`--check-regression PCT`. Choose trusted revisions because benchmarks execute
code from them. Both sides use the running compiler.

#### Checking benchmark regressions

Run the reference build first, then run the candidate on the same machine
with the same benchmark paths and build settings. For example, to allow
a 5% slowdown, use these commands before and after the change.

```sh
gyr bench --host native --runs 20 timing.gyr
gyr bench --host native --runs 20 --check-regression 5 --json timing.gyr
```

A clean benchmark run saves each median in `.gyr/bench/last.txt`, keyed by
root path and function name. `--diff` compares with the previous run before
updating it. `--check-regression PCT` keeps the baseline unchanged, even on
success. Preserve that file between CI jobs. Missing or zero baselines,
failed runs and excessive spread all fail the check. The allowed slowdown
is an integer from 0 to 100 and is independent of `[bench] tolerance`.

After one discarded warm-up, the check uses at least five independent
measurements to compute a one-sided 95% lower confidence bound for the
candidate median, using the exact binomial sign test. A regression fails
the command when that bound strictly exceeds the saved median plus the
allowed percentage. The bound treats the reference median as fixed, so
use a representative reference run. With just five measurements the
bound is the minimum. More runs give the test more power.

`--json` includes the raw ticks in execution order, median absolute deviation
(`mad_ticks`), nearest-rank 95th percentile (`p95_ticks`) and lower bound
(`median_lower95_ns`, null below five measurements). The check adds
`allowed_slowdown_pct` and reports regressions with `"status":"failed"` and
`"why":"regression"`. A nonzero exit status signals failure to CI.

### Simulation, flashing, debugging, and security

| Command | Action |
|---|---|
| `gyr sim PROG [SCRIPT.sim]` | Runs a `.gyr`, `.hex`, `.bin`, or `.uf2` program on the built-in AVR, Cortex-M, or RV32 simulator. Supports `--until TIME`, `--vcd FILE` for waveform dumps, `--trace`, `--disasm`, `--profile`, `--xip`, `--log FILE`, [`--frames` and `--capture FILE`](targets.md#decoding-serial-frames), `--net fd:N\|tap:NAME`, `--gdb PORT`, and `--machine FILE`. |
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
| `gyr cparse HEADER.h` | Inspects C header declarations, constants, and struct layouts under a chosen ABI (`--abi aarch64\|darwin-aarch64\|lp64\|sysv64\|win64`, `-I DIR`, `-D NAME=VAL`, `-E`). |
| `gyr link FILE` | Inspects `.a` archives and `.o` ELF objects (`--dump`), or links C object files at fixed addresses for Thumb or RV32. |
| `gyr ir [--after STAGE] [--verify] [-v] FILE` | Prints the intermediate representation after a named pass (`lower`, `reach`, `mono`, `mconst`, `checks`, `checkfree`, `flatten`, `async`, `inline`, `vectorize`, `speed`) and runs the IR verifier. |
| `gyr lex FILE`, `gyr parse [--ast] FILE` | Prints the token stream or parsed syntax tree. |

## Desktop applications

The desktop starter uses the bundled `gui` library. Its counter is a small
`gui.app.Model` with one method that declares controls and one that reads
their events. The window follows the system appearance. The default host is
`native`. See [desktop prerequisites](desktop.md) for graphics drivers and
the Linux SDL runtime.

```sh
gyr new Counter --template desktop
cd Counter
gyr run
gyr build --release --bundle
```

Edit the generated `[app]` section to choose the display name and a unique
application ID. These values also select the GUI subsystem for ordinary
Windows builds. File handlers and icons are optional.

```toml
[app]
name = "Field Notes"
identifier = "org.example.fieldnotes"
version = "1.2.3"
icon = "assets/icon.png"
extensions = ["fieldnotes", "notes"]
schemes = ["fieldnotes"]
```

- `name` takes up to 128 UTF-8 bytes. Choose a filename valid on the build
  machine. `identifier` takes up to 128 ASCII bytes and at least two
  dot-separated components. Start each with a letter and use letters,
  digits and hyphens.
- `version` defaults to `1.0.0`. Use one to three decimal components from
  0 through 65535.
- `icon` names a square 8-bit RGBA PNG of 16, 32, 64, 128 or 256 pixels,
  at most 1 MiB. A 256-pixel image works across all targets. The compiler
  checks PNG framing and dimensions, embeds the original compressed bytes
  and records the input in `gyr.lock` like a compile-time file read.
- `extensions` and `schemes` take up to 16 strings of 32 bytes each.
  Write extensions in lowercase without a leading dot. URL schemes begin
  with a lowercase ASCII letter. Registering a handler advertises your
  application's ability to open those files or URLs. Use `win.launch_args`
  once to enqueue command-line activations. macOS also sends activations
  through the native delegate. Read each path or URL with `win.next_launch`
  and implement the opening action in your application.

`--bundle` creates a new directory. Pass `-o DIR` to choose its exact path,
including the `.app` suffix for Finder. Builds refuse existing directories.
The optional `assets/` tree follows [the game bundle copying rules](game.md#desktop-releases).
Use `os.path.asset` to resolve a bundled file relative to the installed executable.
Projects without `[app]` keep their existing game layout. Shared libraries and
graphics drivers remain system prerequisites.

| Target | Contents and launch |
|---|---|
| macOS | `NAME.app` holds `Contents/MacOS/NAME`, an Info.plist with document and URL declarations, and `Contents/Resources/` with the icon and assets. On macOS, `codesign` signs the bundle ad hoc. Cross-builds sign the Mach-O only. `--debug` writes a sibling `.app.dSYM`. |
| Windows | `NAME.dist/ID.exe` uses the Windows GUI subsystem and embeds version and optional icon resources. With extensions or schemes, run the generated `register.ps1` from the final installation directory to add per-user Open With entries and claim previously unregistered schemes. |
| Linux | Run `NAME.dist/AppRun` directly or use `sh install.sh` inside the bundle for a per-user install. The installer places the executable and assets in `$XDG_DATA_HOME/ID` (default `~/.local/share/ID`) and links the executable from `~/.local/bin`. It installs the desktop entry with an absolute launch path, plus the optional icon and MIME metadata. |

### Release archives

The installed `gyr-desktop-release` command and [tools/desktop-release.sh](../tools/desktop-release.sh)
build one target into a fresh output directory. They package macOS and
Windows apps as ZIP files and Linux apps as compressed tar archives.
ZIP packaging uses `ditto` for macOS apps built on a Mac and `zip` or
`bsdtar` elsewhere. For a source checkout, run these commands from the
repository root with a desktop project in `Counter`.

```sh
GYR=build/gyr tools/desktop-release.sh Counter linux-x86_64 out-linux
GYR=build/gyr tools/desktop-release.sh Counter windows-x86_64 out-win
GYR=build/gyr tools/desktop-release.sh Counter macos-aarch64 out-mac
```

On macOS, pass `-s` with a Developer ID signing identity for a timestamped
distribution signature with hardened runtime. To submit the signed ZIP to
Apple and staple the ticket to the app before archiving, also pass `-n`
with a configured notarytool keychain profile. Only this option submits
the archive for notarization.

```sh
gyr-desktop-release -s "Developer ID Application: Example (TEAMID)" -n "my-profile" Counter macos-aarch64 release
```

The output directory keeps Apple's submission ID in `submission.json` and
the decision in `notarization.json`. If the connection drops after upload,
use `xcrun notarytool info ID --keychain-profile my-profile` to check the
existing submission. Only an accepted app with a valid ticket, signature
and Gatekeeper assessment after extraction gets the final ZIP filename.
Verify that archive with `shasum -a 256 -c SHA256SUMS` in the output directory.

## Shipping a macOS program as an application bundle

`gyr build --host macos-aarch64` writes a Mach-O executable, which runs from a terminal. To ship a program (a `std.win` window, a `lib/game` game) as something the user double-clicks, wrap it in a macOS application bundle with `tools/macapp.sh`:

```sh
gyr build --host macos-aarch64 -o build/myapp
sh tools/macapp.sh -n "My App" -i com.example.myapp -v 1.2 -I icon.icns -R assets build/myapp
open "build/My App.app"
```

It writes `NAME.app` (default: beside the binary, named after it) with `Contents/Info.plist` (`CFBundleExecutable`, `CFBundleIdentifier`, `CFBundleName`, `CFBundleShortVersionString`, `CFBundleVersion`, `LSMinimumSystemVersion`, `NSHighResolutionCapable`, and `CFBundleIconFile` when an icon is given), the executable in `Contents/MacOS`, the icon and any `-R` directories in `Contents/Resources`, and `Contents/PkgInfo`; it lints the plist with `plutil` and signs the bundle ad hoc with `codesign` (`-N` leaves it unsigned). `-h` prints the options. AppKit reads the bundle for the app's name, its Dock icon and its high-resolution setting, which is all a Gyr program needs: `std.win` opens its windows and `lib/gui` draws them the same inside a bundle as outside. A dylib the binary links that is not a system library (a Homebrew Vulkan loader, say) is not copied: put it in a `Frameworks` directory and name it in the binary's run path, or ship it beside the bundle. `test/macapp/run.sh` holds the bundle's layout, keys, signature and refusals on a Mac.

## Incremental compilation cache

Gyr stores root inference summaries, successful lowering checks and affected-test records under `.gyr/cache` of a project (a directory with a `gyr.toml`), or in the directory `$GYR_CACHE` names for any program; `GYR_CACHE=off` turns it off. Pass `--cache` to print per-module cache hits and misses, or `--no-cache` to bypass the cache without reading or writing it.

`gyr check` still loads and checks sources, evaluates compile-time expressions
and updates the lockfile. For a program with an entry point it can skip the
IR passes through async lowering after a diagnostic-free check with the same
inputs. The key covers the compiler, target, loaded sources, manifests,
headers, compile-time reads and options. Replacing a whole-line `//`
comment in Gyr source with one of the same byte length preserves the
lowering result. `--cache` reports `lowering: hit` or
`lowering: miss` when eligible. Verification, `--pins`, `--logs`,
`--emit-shaders` and verbose checks run the passes. Debug compilers verify
hits. The [language server](lsp.md#41-project-roots) keeps separate caches
in memory.

`gyr build` also caches desktop executables. On an unchanged rebuild, Gyr parses and checks the program, evaluates compile-time expressions and writes the cached executable. It skips optimization and code generation. The cache key includes source files, headers, project manifests, compile-time reads in evaluation order, build options, the output file name and the compiler. An edit that changes the key triggers a full build unless an earlier build already matches. Use `--cache` to see the result on the `image:` line.

Builds with `--asm`, `--debug`, `--prof`, `-v` or linked `[c]` files run in full, as do builds whose optimization or code generation passes issue warnings. A compiler built with `GYR_DEBUG` rebuilds and compares every hit. `gyr run`, `gyr test`, libraries and device images skip the executable cache.

Entries are keyed by the compiler that wrote them, so a rebuilt `gyr` leaves the old ones unused; the cache keeps itself small instead of growing with them. A hit sets the entry's modification time, which makes it the entry's last use, and a compilation that wrote entries prunes the directory (at most once a minute, its `pruned` stamp file says when it last did): first the entries unused for more than `GYR_CACHE_DAYS` days (default 30), then, the least recently used first, those past `GYR_CACHE_MAX` bytes (default `64M`; a number with `K`, `M` or `G`). `0` turns either limit off. A writer's temporary files older than an hour go too. With `--cache` the report ends with `cache: pruned N entries (SIZE)` when a prune removed some. `gyr clean` empties the cache, and `gyr clean --prune` applies the limits now.

`test/run.sh`, `test/golden.sh` and `test/hw.sh` give every `gyr` they run a temporary `GYR_CACHE`, so a run of the suite leaves no `.gyr/cache` in the tree.
