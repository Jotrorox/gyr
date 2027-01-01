# Gyr

Gyr is a systems programming language for bare-metal microcontrollers, desktop hosts, Android, iOS, and WebAssembly. Source files use the `.gyr` extension and project manifests use `gyr.toml`. The compiler is written in C11 with no dependencies beyond libc. One compiler binary generates AVR, Thumb-2, RV32, AArch64, x86-64, and WebAssembly code.

Gyr has no heap allocator, no garbage collector, no exceptions, and no runtime. The compiler places growing arrays on data stacks. Hosted programs can also own [memory regions and resizable buffers](docs/stdlib.md#stdmem-and-stdmemregion) backed by OS mappings or WebAssembly linear memory. The compiler sees the whole program and the target manifest at once. It eliminates dead code, infers reference roots, checks pin and peripheral ownership, and reports exact static RAM and call-stack depth.

## Measured binary sizes

| Program | Target | Gyr | Reference |
|---|---|---:|---:|
| Blink LED | ATtiny85 | 26 B | 80 B (`avr-gcc -Os`) |
| Blink LED | RP2350 (Cortex-M33) | 268 B | 276 B (`arm-none-eabi-gcc -Os`) |
| UART echo with ring buffer | RP2350 (Cortex-M33) | 864 B | 900 B target |
| Two-core WS2812 plus UART console | RP2350 (Cortex-M33) | 2948 B | 4096 B target |
| Hello world (static ELF) | Linux x86-64 | 336 B | 1024 B target |
| Hello world (static ELF) | Linux AArch64 | 349 B | 1024 B target |
| Hello world (signed Mach-O) | macOS AArch64 | 16768 B | 20480 B target |

## Quick start

Building Gyr requires Meson, Ninja, and a C11 compiler.

```sh
meson setup build
meson compile -C build
```

Run the test suite on the built compiler.

```sh
meson test -C build
```

Inspect supported embedded devices and host platforms.

```sh
build/gyr device list
build/gyr host list
```

Compile and run a host program, or simulate an embedded program.

```sh
build/gyr run bench/host/hello.gyr
build/gyr sim bench/blink.gyr --target attiny85 --until 2s
build/gyr size std/drivers/ws2812/examples/two_cores.gyr --target rp2350
```

## WebAssembly

Compile an import-free module and call its exports from JavaScript.

```sh
build/gyr build --lib --release examples/wasm_bytes -o build/bytes.wasm
node examples/wasm_bytes/run.mjs build/bytes.wasm
```

Use `--target wasm32` to embed a module or `--target wasm32-wasi` to build a WASI command. The [WebAssembly guide](docs/wasm.md) covers optimization profiles, SIMD128, the calling convention, and running tests.

## Desktop applications

Create a windowed application for the current host and build its release bundle.

```sh
build/gyr new myapp --template desktop
build/gyr run myapp
build/gyr build --release --bundle myapp
```

See [desktop setup and testing](docs/desktop.md) for runtime requirements and
[application packaging](docs/toolchain.md#desktop-applications) for icons,
file associations, signing and distribution.

## Shared mobile projects

Create a touch-driven packing list and run the same source on both
platforms. Android builds use the SDK and NDK. The iPhone simulator
requires an Apple silicon Mac with Xcode.

```sh
build/gyr new Checklist --template mobile-gui
build/gyr run Checklist --target android
build/gyr run Checklist --target ios-sim-aarch64
build/gyr package Checklist --target android
build/gyr package Checklist --target ios-aarch64
```

See [one project for Android and iOS](docs/mobile.md) for the shader,
GUI and game starters, shared assets, native libraries and signing.

## Android applications

With a JDK, the Android SDK and NDK, and `zip` installed on macOS or Linux,
build the interactive Vulkan starter and its signed ARM64 APK.

```sh
build/gyr android doctor
build/gyr new Orbit --target android
build/gyr run Orbit --logs
build/gyr package Orbit
```

`run` picks a compatible device or boots an installed ARM64 emulator.
Press Ctrl-C to stop following logs. `package` writes `Orbit.apk` using
the Android debug key by default. With bundletool installed, use
`build/gyr package Orbit --format aab` for an Android App Bundle.
The [distribution guide](docs/android.md#package-for-distribution) covers
adding x86-64 alongside ARM64, keeping native debug symbols and configuring
your own signing key for `--release`.

For a touch-driven app with text input, scrolling and an adaptive layout,
try [`build/gyr new DayHike --target android --template gui`](docs/android.md#build-a-touch-interface).

## iPhone applications

On an Apple silicon Mac with Xcode and an iOS Simulator runtime, try a
scrollable packing list or a touch-controlled paddle game.

```sh
build/gyr new checklist --template mobile-gui
build/gyr run checklist
build/gyr new rally --template game2d --target ios-sim-aarch64
build/gyr run rally
```

For a Metal shader example, use the mobile starter. Drag the sun to
change the lighting.

```sh
build/gyr new myapp --template mobile
build/gyr run myapp --target ios-sim-aarch64
build/gyr build myapp --target ios-aarch64 --release --bundle
build/gyr package myapp --target ios-aarch64
```

To [run on an iPhone](docs/ios.md#run-on-an-iphone), set the team and device
for that project outside the repository and run `build/gyr run myapp --target ios-aarch64`.
Device bundles and IPAs are unsigned until you select a signing team.
The [iOS guide](docs/ios.md) covers signing, UIKit events,
[device information and motion](docs/ios.md#device-information-and-motion),
[haptics](docs/ios.md#haptic-feedback), audio, sandbox paths and building
native ARM64 objects and archives without Xcode.

## Documentation

- [Language concept](docs/concept.md) describes the language design, memory model, hardware model, concurrency, shaders, examples, and current project status.
- [Toolchain guide](docs/toolchain.md) documents building Gyr, `gyr.toml` configuration, and the `gyr` command-line subcommands.
- [Standard library and drivers](docs/stdlib.md) covers `std/`, the hardware abstraction layer, drivers, executors, networking, and host modules.
- [Targets, backends, and simulators](docs/targets.md) lists supported microcontrollers, host platforms, code generators, simulators, flashing workflows, and GPU backends.

## License

Gyr is licensed under the MIT License. See [LICENSE](LICENSE).
