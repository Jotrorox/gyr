# Gyr

Gyr is a systems programming language for bare-metal microcontrollers and desktop hosts. Source files use the `.gyr` extension and project manifests use `gyr.toml`. The compiler is written in C11 with no dependencies beyond libc. It builds to a single 4.2 MB binary and includes five native code generators for AVR, Thumb-2, RV32, AArch64, and x86-64.

Gyr has no heap allocator, no garbage collector, no exceptions, and no runtime. The compiler places growing arrays on data stacks. Hosted programs can also own [memory regions and resizable buffers](docs/stdlib.md#stdmem-and-stdmemregion) backed by OS mappings. The compiler sees the whole program and the target manifest at once. It eliminates dead code, infers reference roots, checks pin and peripheral ownership, and reports exact static RAM and call-stack depth.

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

## Documentation

- [Language concept](docs/concept.md) describes the language design, memory model, hardware model, concurrency, shaders, examples, and current project status.
- [Toolchain guide](docs/toolchain.md) documents building Gyr, `gyr.toml` configuration, and the `gyr` command-line subcommands.
- [Standard library and drivers](docs/stdlib.md) covers `std/`, the hardware abstraction layer, drivers, executors, networking, and host modules.
- [Targets, backends, and simulators](docs/targets.md) lists supported microcontrollers, host platforms, code generators, simulators, flashing workflows, and GPU backends.

## License

Gyr is licensed under the MIT License. See [LICENSE](LICENSE).
