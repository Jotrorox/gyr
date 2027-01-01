# Gyr language concept

Gyr is a systems programming language for microcontrollers with 512 bytes of RAM and desktop machines with 64 cores. One language, one compiler binary, and one capability model cover both environments without a runtime.

This document is the updated version of the original Mote design specification. The language was renamed from Mote to Gyr, source files use the `.gyr` extension, and project manifests use `gyr.toml`. The descriptions and measurements below reflect the implemented compiler and standard library.

## Vision and design goals

Gyr compiles an LED blink program to 26 bytes on an ATtiny85, a two-core WS2812 driver with a UART console to 2948 bytes on an RP2350, and a 10000-connection TCP echo server to a 19720-byte static ELF binary on Linux AArch64. Gyr puts the hardware description, the build configuration, the memory model, and safety checks inside the compiler. A project consists of one directory tree and builds with one command for both microcontrollers and host operating systems.

The compiler is written in C11 with no dependencies beyond libc. Meson and Ninja build a single binary containing code generators for AVR, Thumb-2, RV32, AArch64, x86-64, and [WebAssembly](wasm.md). On AArch64 hosts, Meson runs a two-stage bootstrap where stage 0 compiles Gyr's own deferred log decoder (`std/fmt/decode`) into a C-ABI object and links it into the final `gyr` binary.

The memory model builds on ideas from Goose. Gyr has no heap allocator on any target. The compiler stores dynamic data on data stacks, keeps nested data inline, supports links narrower than machine pointers, and isolates threads from mutable shared memory.

### Non-negotiables

1. **Zero runtime.** Gyr has no garbage collector, no heap allocator, no reference counting, no destructors, no exceptions, no unwinding tables, and no hidden threads. A compiled image contains only the code the program calls, plus a reset vector or `_start` entry point.
2. **Pay for what you use.** Every language construct maps to concrete instructions. Any capability that does not fit on an 8-bit AVR microcontroller belongs in the standard library behind a capability requirement.
3. **Hardware has types.** Registers, pins, peripherals, interrupts, system calls, file descriptors, and CPU instructions are typed language objects. The compiler detects claimed pins, writes to read-only register fields, interrupt handlers that exceed their cycle budgets, and unclosed file descriptors.
4. **Whole-program compilation.** Gyr compiles all Gyr modules and the target manifest together without intermediate object files. Whole-program visibility enables dead-code elimination, cross-function register allocation, root inference for references, and static memory accounting.
5. **Deterministic memory and timing.** The compiler reports static RAM usage, data-stack bounds, and worst-case call-stack depth. Cycle counts are exact when code runs from SRAM or uncached flash, and bounded when code runs from cached flash.
6. **Direct C interop.** Calling a C function emits a direct call with no wrapper overhead. Gyr exports functions with the C ABI as static or shared libraries with generated headers.
7. **One toolchain.** Flashing, serial monitoring, size analysis, cycle-accurate simulation, native execution, benchmarking, sampling profiling, and a language server ship inside the `gyr` binary.
8. **Abstraction must preserve memory semantics.** Grouping values into structs, passing them through functions, or composing generic types must preserve their allocation, lifetime, address stability, and reclamation guarantees. When the compiler cannot establish those guarantees, it rejects the program.

### Explicit non-goals

- Gyr does not target managed runtimes such as the JVM or CLR. A Gyr program owns the bare-metal chip or operating system process it runs in.
- Gyr is not a general-purpose application language. The core language has no heap-allocated string type, no garbage collector, no inheritance, no virtual method tables, and no escaping closures. The standard library contains no GUI toolkit, web framework, or ORM: `std.win` opens a native window and delivers its input events (AppKit on macOS, through the Objective-C runtime), and widgets, layout, and text rendering are left to programs. What sits above them lives in path packages under `lib/`: `lib/gfx` is a 2D engine for GUIs and 2D games with the text layer under them, `lib/canvas` wraps a window, a device and a clock into a frame, so that a shader in a window is a shader block and a loop, `lib/game` is a Raylib-style game layer on the two, and `lib/gui` is a GUI layer whose widgets are a flat bounded array of boxes and an id-keyed state table, which is what a language with no heap allocator and no dyn trait objects wants instead of a widget tree (docs/stdlib.md).
- Gyr does not copy Rust's borrow checker or lifetime annotations. Gyr prevents out-of-bounds accesses, uninitialized reads, dangling references into scoped memory, and data races between interrupts, cores, and threads through inferred roots and isolated execution contexts.

## Targets, capabilities, and tiers

The core language fits inside an ATtiny85 and scales upward to desktop machines. Each target manifest declares a set of hardware and operating system capabilities. A library's `gyr.toml` declares `requires = [...]` using those capabilities, and `tier = N` is shorthand for a preset capability set.

The compiler checks capabilities per core rather than per chip. For example, the ESP32-C6 has a Tier 2 high-performance core and a Tier 0 low-power core on the same silicon. A library builds on any target whose capabilities satisfy its requirements. When a target lacks a capability, the compiler prints the missing requirement. For example, the AHT20 sensor driver requires `hal.I2cBus` and runs unchanged on an ATtiny85, an ESP32-C3, or Linux through `/dev/i2c`. A bit-banged driver that requires `exact-timing` fails to compile for Linux userspace because Linux does not provide cycle-exact GPIO timing.

### Capabilities

| Capability | Meaning | Targets that provide it |
|---|---|---|
| `ram`, `flash` | Memory sizes from the target manifest | Every target |
| `softfloat`, `softfloat64` | Flash room for software `f32` and `f64` routines | ATmega328P and larger parts |
| `fpu32`, `fpu64` | Native floating-point instructions | RP2350 and nRF52840 (`fpu32`), WebAssembly and Tier 3 hosts (`fpu32`, `fpu64`) |
| `exact-timing` | Execution from SRAM or uncached flash with exact cycle counts | AVR parts, RV32 test parts, and `#[ram]` code on Cortex-M |
| `programs` | Pin-sequencing engine (`pio`, `rmt`) | RP2040, RP2350, ESP32-C3, ESP32-C6 |
| `dma`, `cores`, `radio`, `usb` | DMA engines, multiple cores, wireless radios, USB peripherals | Tier 2 microcontrollers |
| `datastacks` | RAM or virtual address space for `[memory] data` regions | Parts with at least 1 KB of RAM, and all hosts |
| `accel.*` | Hardware accelerators such as `accel.sha256`, `accel.aes128`, `accel.rng`, `accel.crc32` | RP2040, RP2350, ESP32-C3 |
| `os`, `simd`, `fs` | Operating system boundary, SIMD vectors, filesystem | Tier 3 hosts and WebAssembly. Wasm filesystem access requires WASI, and `--no-simd` disables SIMD128. |
| `mmu`, `threads`, `net`, `gpu` | Virtual memory, kernel threads, sockets, GPU | Tier 3 hosts |

### Tier presets

| Tier | Preset capabilities | What the tier adds |
|---|---|---|
| 0 | Less than 1 KB RAM, `exact-timing` | Interrupts, main loop, micro executor, fixed-capacity arrays, bit-banged buses. No data stacks and no `f32`. |
| 1 | 1 KB to 64 KB RAM, `softfloat`, `datastacks` | Full cooperative executor, static-backed data stacks, `f32`, ring-buffered interrupt UART. |
| 2 | At least 64 KB RAM or `dma`, plus `cores`, `programs`, `radio`, or `fpu32` | Multi-core `core` blocks, PIO programs, TCP/IP and HTTP, BLE and Wi-Fi through vendor blobs, DMA. |
| 3 | `mmu`, `os`, `threads`, `fpu32`, `fpu64`, `simd`, at least 1 MB RAM | Reserved-address-space data stacks, isolated OS threads, `f64`, SIMD dispatch, GPU shaders, completion-queue I/O, signals, dynamic libraries. |

The [WebAssembly targets](wasm.md) are Tier 2 hosts. Their manifests include `f64`, SIMD128 and WASI services. They use a single thread and bounded data stacks in linear memory.

### Implemented targets

`gyr device list` and `gyr host list` print every manifest currently shipped in `std/hal/devices/` and `std/hal/hosts/`.

Bare-metal targets implemented today:

| Target | Architecture | Flash | RAM | Clock | Tier | Notes |
|---|---|---:|---:|---:|---:|---|
| `attiny85` | AVR (`Avr25`) | 8 KB | 512 B | 1 MHz default | 0 | Reference Tier 0 part. USI for SPI and I2C, no hardware UART. |
| `atmega328p` | AVR (`Avr5`) | 32 KB | 2 KB | 1 MHz default | 1 | Arduino Uno microcontroller. Hardware USART, softfloat, data stacks. |
| `rp2040` | Thumb-2 (`ArmV6m`) | 2 MB | 264 KB | 125 MHz | 2 | Dual Cortex-M0+, PIO, DMA, USB, CRC32 sniffer. |
| `rp2350` | Thumb-2 (`ArmV8mMain`) | 4 MB | 520 KB | 150 MHz | 2 | Reference Tier 2 Arm part. Dual Cortex-M33, FPU32, PIO, SHA-256, TRNG, CRC32, MPU. |
| `rp2350-riscv` | RV32 (`Rv32`) | 4 MB | 520 KB | 150 MHz | 2 | RP2350 running on its dual Hazard3 RISC-V cores with PMP. |
| `nrf52840` | Thumb-2 (`ArmV7em`) | 820 KB (of 1 MB) | 256 KB | 64 MHz | 2 | Cortex-M4F with FPv4-SP. Images at `0x27000` for the nRF52 UF2 bootloader with the S140 SoftDevice (Seeed XIAO nRF52840). |
| `esp32c3` | RV32 (`Rv32`) | 4 MB | 384 KB | 160 MHz | 2 | Wi-Fi and BLE via ESP-IDF archives, RMT, SHA-256, AES-128, RNG, Secure Boot V2. |
| `esp32c6` | RV32 (`Rv32`) | 4 MB | 512 KB | 160 MHz | 2 | HP core (Tier 2, 160 MHz) and LP core (Tier 0, 20 MHz, 16 KB LP SRAM, loaded by HP via PMU). |
| `rv32full`, `rv32noa`, `rv32e` | RV32 (`Rv32`) | 16 KB to 2 MB | 2 KB to 264 KB | 125 MHz | 0 | RISC-V test manifests covering RV32IMAC+Zb, RV32IMC, and 16-register RV32EC. |

Host targets implemented today:

| Host | Architecture | ABI | Image format | System boundary | Wake source | GPU engines |
|---|---|---|---|---|---|---|
| `linux-aarch64` | AArch64 | AAPCS64 | ELF64 (static or dynamic) | Raw Linux syscalls | `io_uring`, `epoll` | Vulkan SPIR-V, CPU lanes |
| `linux-x86_64` | x86-64 | SysV64 | ELF64 (static or dynamic) | Raw Linux syscalls | `io_uring`, `epoll` | Vulkan SPIR-V, CPU lanes |
| `macos-aarch64` | AArch64 | AAPCS64 Darwin | Mach-O 64 (signed ad hoc) | `libSystem` | `kqueue` | Metal MSL, Vulkan SPIR-V, CPU lanes |
| `ios-aarch64` | AArch64 | AAPCS64 Darwin | Mach-O 64 object, static archive or device app | `libSystem` | UIKit display link and `kqueue` | Metal MSL, CPU lanes |
| `ios-sim-aarch64` | AArch64 | AAPCS64 Darwin | Mach-O 64 object, static archive or simulator app | `libSystem` | UIKit display link and `kqueue` | Metal MSL, CPU lanes |
| `windows-x86_64` | x86-64 | Win64 | PE32+ with `.pdata` | `kernel32`, `ntdll`, `ws2_32` | IOCP | CPU lanes |
| `wasm32` | Wasm32 | Wasm32 | Core module | Explicit imports | WASI `poll_oneoff` when used | CPU lanes |
| `wasm32-wasi` | Wasm32 | Wasm32 | Core module with command entry | WASI Preview 1 | `poll_oneoff` | CPU lanes |

Targets outside 1.0 include MSP430, Xtensa chips such as the ESP32 and ESP32-S3, 32-bit x86, host kernel-mode code, Direct3D 12, and WebGPU. Additional microcontrollers such as STM32, the rest of the nRF52 family, SAMD21, CH32V003, and tinyAVR 1-series remain planned manifest additions (the nRF52840 is supported, docs/targets.md).

## Driver and library tiers

A driver's tier depends on its RAM usage and scheduler requirements. Most sensor and bus drivers sit at Tier 0 and compile on every target that provides the required bus trait, including Linux hosts through `hal.linux`.

Every driver package has its own `gyr.toml` with a `tier`, a `requires` list, a `[size]` budget per target, and a `[hardware]` table listing tested boards. Running `gyr size --driver NAME` builds the driver's examples for each listed target and fails if the driver's own code exceeds its byte budget.

```toml
[package]
name = "ws2812"
version = "0.1.0"
tier = 0
requires = ["programs | exact-timing"]

[size]
atmega328p = "750 B"
rp2040 = "200 B"
rp2350 = "200 B"
```

Rules for standard library drivers:

- A driver imports `hal.traits`, never a specific chip or operating system. Chip-specific code belongs in `std/hal/devices/<part>/` and host code belongs in `std/hal/hosts/<host>/` or `std/hal/linux/`.
- External packages in `[deps]` use the same directory layout as built-in drivers. A `[deps]` entry with the same name as a built-in driver shadows the built-in copy for that project.
- The compiler and `std/` ship together in one repository with one version.

### Standard library structure

The `std/` tree currently holds roughly 95000 lines of Gyr across these packages:

```text
std/
├── bytes/         wire layout to_bytes/from_bytes, endian types, varint, COBS + CRC framing
├── collections/   Ring, BitSet, Pool, vectors, heaps, maps, ordered and sparse sets, union-find
├── cpu/           comptime CPU feature checks and runtime dispatch helpers
├── crc16/         CRC-16 routines and comptime table builders
├── crypto/        Sha256, Aes128, Rng traits and software implementations
├── drivers/       aht20, ble, bmp280, ws2812
├── encoding/      JSON, TOML, XML, YAML, INI, CBOR, CSV, Base64, URL, DEFLATE, decimal to f64 conversion
├── exec/          micro executor, full executor, events, timers, Watch
├── fmt/           deferred logger, buffer formatter, Ryu float formatting, Gyr log decoder
├── gpu/           device, queue, buffers, textures, Metal and Vulkan backends, CPU lanes runtime
├── hal/           traits, accel/, arch/, devices/, engines/, hosts/, ios/, linux/, gpio, i2c, uart, dma, power, timer
├── http/          HTTP/1.1 request parser, response writer, keep-alive server support
├── hw/            compile-time hardware query helpers
├── math/          fixed-point helpers, CRC-32
├── net/           Gyr TCP/IP stack (ARP, IPv4, ICMP, UDP, TCP, DHCP) and host socket bridge
├── os/            File, Dir, Mmap, Process, Socket, Env, Clock, Stdio, Signal, io_uring, epoll, kqueue, IOCP, AppKit run loop
├── program/       comptime parser and AST for program blocks
├── shader/        comptime parser and typed lane AST for shader blocks
├── simd/          Simd(T, N), masks, shuffles, reductions
├── str/           UTF-8 views, Unicode case folding, search, regular expressions
├── stream/        async sources and sinks, buffered I/O, lines and bounded copies
├── sync/          Atomic, Critical, Queue, Spsc, Signal, Channel, Mutex, Watch
├── test/          mock pipes, fault injection, loopback and network helpers for gyr test
├── thread/        worker spawning, typed queues, spawn_contained, thread.blocking
├── time/          civil dates, calendar arithmetic, timestamps, POSIX and TZif transitions
├── tls/           TLS 1.3 and 1.2, mutual authentication, X.509 issuance
├── win/           native windows: Window as a gpu.Surface, polled or awaited input events, key codes and touch input (AppKit on macOS, UIKit on iOS)
└── wpa/           WPA2-PSK handshake for Wi-Fi
```

## Core language design

Gyr combines C-like low-level control with compile-time evaluation, data-stack memory management, and a strict type system. Compile-time functions replace C macros and external code generators. Compiler-managed data stacks replace heap allocation.

### Syntax

```gyr
use hal.{gpio, timer}

const BLINK: Duration = 500.ms()

fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        led.toggle()
        timer.delay(BLINK)
    }
}
```

Key syntax rules:

- Keywords include `fn`, `async fn`, `let` for immutable bindings, `var` for mutable bindings, `const` for compile-time constants, `struct`, `enum`, `type`, `await`, `spawn`, `select`, `program`, `shader`, `core`, and `trait`. Function parameters are immutable unless marked with `var`.
- Blocks, `if`, `match`, and `loop` are expressions. A `loop` without `break` has type `never`. An `if` with an `else`, or a `match`, whose value nobody takes is a statement: its branches need not agree, and a branch that ends in a call whose result is not wanted drops that result, as a statement does. `if let`, `while let`, and `for` take the same patterns as `match`, struct and struct-variant patterns included (`if let Event.KeyDown { key: Key.Escape, .. } = e`). Newlines terminate statements without semicolons.
- Patterns joined by `|` must bind the same names with the same types. In `Level.Ok(c) | Level.Hot(c) if c > 90 => c`, the guard and body both use the value from the matching alternative. If a name refers to an in-place field of a variable-mode enum, every alternative must bind it that way.
- Gyr has no header files and no forward declarations. A module is a directory, and `pub` marks exported items. Glob imports are forbidden, so adding a public name to `std` never breaks existing code.
- Gyr performs no implicit type conversions. Widening uses `as`, such as `u8 as u16`. Narrowing uses `as` for documented truncation or `.try_into()` for a checked `Option`. Two literals take their type from context. There is no default integer type: `let x = 5` (or `const`, or a name in `let (a, b) = (1, 2)`) is a constant that each use widens, while an array, tuple or `Option` of integer literals, or an `if`, `match` or `loop` that picks one at run time, needs a written type. The counter of a `for` over a range of literals (`for i in 0..8`) also takes the type each use wants, and the compiler refuses a use whose type cannot hold every value the counter can have (`let b: u8 = i` over `0..300`), so the counter never truncates silently. `[]` is an empty array, and `"..."` is a UTF-8 byte array in flash. `b'x'` is a byte literal.
- Physical quantities use unit methods such as `500.ms()`, `4.mhz()`, `40.cycles()`, and `3.3.v()`. Passing a raw integer to `timer.delay(500)` is a type error. A unit method takes no arguments, so `5.min()` is five minutes while `a.min(b)` is the integer method below.
- Integers have built-in methods that lower to plain instructions on every target: `abs()` and `signum()` (signed types only), `min(b)`, `max(b)`, `clamp(lo, hi)`, `pow(e)` with a `u32` exponent, `gcd(b)` and `lcm(b)` (never negative), `rem_euclid(b)` and `div_euclid(b)`, `abs_diff(b)` (the unsigned type of the same width), and `count_ones()`, `leading_zeros()`, and `trailing_zeros()` (a `u32`). They follow the arithmetic rules: `pow`, `lcm`, and `abs` of the minimum value trap on overflow, and `rem_euclid` and `div_euclid` trap on division by zero. With known operands they fold to a constant and run in `comptime`. An untyped receiver takes the type its use wants or its argument's type.
- Floats (`f32`, `f64`, on targets with the FPU their type needs) have `sqrt()`, `abs()`, `floor()`, `ceil()`, `round()` (half away from zero), `trunc()`, `min(b)`, and `max(b)`. `sqrt` is one instruction on every FPU (`fsqrt`, `sqrtsd`/`sqrtss`, `vsqrt.f32`) and correctly rounded, so it gives the same bits on every target; the others lower to compares, casts, and arithmetic. `abs` of `-0.0` is `+0.0`, `trunc`, `ceil` and `round` keep a zero's sign (the ceiling of -0.3 is `-0.0`), and `min` and `max` return the other operand when one is NaN (IEEE `minNum`/`maxNum`). A decimal receiver takes the float type its use wants (`let r: f64 = 2.0.sqrt()`).
- `for x in xs` walks an array, slice, growing or sequential array, and `for i, x in xs` also binds the element's index `i: usize`. `for i in a..b` counts up; `(a..b).rev()` counts down from `b - 1`, and `(a..b).step_by(k)` takes every `k`th value from `a` (Rust's order: `(0..11).step_by(3).rev()` is 9 6 3 0, `(0..11).rev().step_by(3)` is 10 7 4 1). A stepped counter never overflows at the top of its type, a constant step of 0 is an error and a run-time one traps. There are no lazy iterator chains: these forms are written only as the iterable of a `for`.
- Trailing blocks pass compile-time function values, such as `xs.filter() { it > 0 }`, which copies the elements of a fixed or capped array `[T; N]` the block keeps into an inline `[T; ..N]`, and `o.map() { it * 2 }`, which turns an `Option<T>` into an `Option<U>` (`U` the block's type) by running the block on a `Some` and passing `None` through. A trailing block may return directly from its enclosing function.
- A struct literal may end in `..base`: `Style { w: Size.Grow(1.0), pad: 8.0, ..layout.col(gap) }` is `base` with the fields written out in place of its own. The base is a value of the same struct (a call, a constant, a name), evaluated once, before the fields written out; it comes last. An affine struct cannot be built this way (the base's fields that the literal replaces would be dropped), and a base whose every field is written out is a warning, since it is not evaluated.
- `var` before a tuple pattern makes each of its names mutable: `var (w, dev) = await gfx.open_window("demo", 800, 600)?`. A name bound to an integer literal needs the pattern's type written (`var (a, b): (u8, u8) = (0, 1)`), as a `var` of one name does.
- Local fns are compile-time function values too: `let at = fn(x: usize, y: usize) -> u8 { text[y * w + x] }` or, as a statement, `fn at(x: usize, y: usize) -> u8 { … }`. Parameter types are written; without `-> R` the result is `()`. A local fn reads and writes the locals declared before it, is expanded where it is called, and a `return` in it ends the local fn. It can be called, passed for a fn parameter (`vec.sort(&mut xs, fn(a: u8, b: u8) -> bool { a > b })`) or bound with `let`, and nothing else: returning or storing one, holding one in a `var`, or passing one to `spawn` is an error, so it never outlives what it uses. A local fn cannot be generic, call itself, or declare a growing array; it runs in `comptime` like any function. Its body cannot see its own name and is visible after its declaration, as a `let` is.

### Type system

| Category | Types | Behaviour |
|---|---|---|
| Integers | `u8`, `u16`, `u32`, `u64`, `i8`, `i16`, `i32`, `i64`, `varint`, `usize` | Exact width, except `usize` which matches the target pointer width. Arithmetic traps on overflow in every build unless written with `+%` to wrap or `+?` to return an `Option`. `u8 + u8` stays 8-bit without widening. Built-in methods such as `abs`, `min`, `pow`, `gcd`, `rem_euclid`, and `count_ones` follow the same trapping rules. |
| Endian integers | `u16be`, `u32be`, `u16le`, `u32le` | Byte order is part of the type for sensor registers and wire headers. |
| Fixed point and floats | `q<I, F>`, `f32`, `f64` | `q<I, F>` provides fixed-point arithmetic on parts without an FPU. `f32` requires `fpu32` or `softfloat`. `f64` requires `fpu64` or `softfloat64`. |
| Unit, bool, never | `bool`, `()`, `never` | `never` lets the compiler omit function epilogues for infinite loops and reset-on-wake sleep calls. |
| Arrays | `[T; N]`, `[T]`, `[T; ..N]`, `[T; >..]`, `[T; >..<]`, `&[T]` | Every array stores its length and elements inline. Grow-only (`>..`) and grow-shrink (`>..<`) arrays are stored on a data stack. Fixed and inline-capacity arrays are stored inside their owner, including flash. |
| Structs and layouts | `struct` with `c`, `wire`, `gpu`, `packed`, `bits` | Default layout stores fixed and variable-size fields inline in declaration order. `c` layout matches the target C ABI and crosses `extern "C"`. `wire` layout has alignment 1, little-endian fields, and no `usize`, so `to_bytes` and `from_bytes` produce identical bytes on every target. `gpu` layout follows std430 rules. |
| Tagged unions | `enum Shape { ... }` as `Shape` or `Shape..` | Fixed mode (`Shape`) reserves the size of the largest variant and allows indexing and overwriting. Variable mode (`Shape..`) stores each value at the exact size of its active variant, forbids changing variants in place, and allows references into payloads. |
| Bit fields | `bits(u8) { ready: 1, mode: 2, _: 5 }` | Built-in bitfield type for hardware registers and wire formats. |
| References | `&T`, `&mut T`, `?&T`, `&flash T` | Non-null by default and tagged with a memory space (`ram`, `flash`, `eeprom`, `mapped`). References are transparent with no `*` or `->` dereference operators. `&mut` grants write permission without aliasing or exclusivity rules. An untyped `let` or `var` whose value is a name, field or element that is a reference to a scalar (an integer, `bool`, float, bit field or unit quantity) binds a copy of the value: with `i: &mut usize`, `let start = i` keeps the old value while `i` changes. A reference written as one (`&x`, `&mut x`), a call's result, and a reference to an aggregate or slice (a view) stay references. |
| Relative links | `&<u16> T`, `&<u8 in pool> T`, `?&<u16> T` | Narrow offset links relative to the field or indexed into a named pool. Pool indices start at 1 so 0 represents `None`. Relative links are position independent and work in flash, EEPROM, files, and wire frames. |
| Function values | `fn(u8) -> u8`, trailing blocks, local fns (`fn(x: u8) -> u8 { x + 1 }`) | Compile-time values that inline directly. A local fn reads and writes the locals around it and never escapes them. Runtime function pointers exist only for `#[dispatch]` bodies and C callbacks marked `#[c_callback]`. |
| Generics and traits | `fn sum<T: Int>(xs: &[T]) -> T`, `trait`, `type Slot<K> = map.Slot<K, bool>` | Monomorphized with identical bodies merged and a configurable expansion size warning. Dispatch is static only, with no `dyn` and no virtual method tables. A generic type alias names its body with the use's type arguments, so it is the same type and a generic call infers through it. |

### Memory model

Gyr has no heap allocator on any tier. Every program has static storage, a native call stack and zero or more compiler-assigned data stacks. Hosted programs can also request explicit mappings from the operating system.

**Static storage.** Long-lived state uses `static` or `static var`. The compiler sums all static allocations and rejects a build that exceeds the device's RAM. A static's or constant's value may hold references to constant values, as in a table of names (`static NAMES: [&[u8]; 3] = ["alpha", "beta", "gamma"]`) or `&[2, 3, 5]`. Each value referred to is placed in flash, and its address is written into the table. On a host, the table goes in `.data`, with a Mach-O rebase or a PE base relocation for each address. AVR, a part's `--lib` and a host's relocatable object or ELF library do not take such statics yet, and the compiler reports that.

**Call stack.** Local fixed-size values are stored on the call stack. Recursion is rejected unless annotated with `#[recursive(max_depth = N)]`, and a recursive function may not hold a growable value across a recursive call. Because of this restriction, `gyr stack` computes exact worst-case call-stack depth across `main`, interrupts, cores, and threads.

**Data stacks.** A data stack is a contiguous region with a bump pointer. On Tier 1 and Tier 2 devices, the project declares one RAM budget in `gyr.toml` (`[memory] data = "4 KB"`), and the compiler splits it across the data stacks the program needs. WebAssembly uses 4 MiB by default, configurable with `[memory] data`. On Tier 3 hosts, each data stack is a virtual address space reservation (256 MiB by default) committed on demand by the operating system with a guard page at the top. At most one resizable value is active on a given data stack, and it is always on top. Growing that value advances the bump pointer without moving elements, so references into the value stay valid. Freeing a value at scope exit is a single store to the stack pointer. `gyr size --stacks` reports each data stack and whether its bound is statically proven or runtime checked. Tier 0 parts do not have data stacks and use `[T; N]` or `[T; ..N]`.

**Fallible growth.** On a mutable growing array, `xs.try_reserve(n)` checks whether another `n` elements fit in the assigned stack and the array’s length bound. It returns a boolean and leaves the array unchanged. The compiler tracks the destination through calls just as it does for a push. The fallible operations in `std.collections` use this check before writing.

**Explicit host storage.** [Regions and buffers](stdlib.md#stdmem-and-stdmemregion) use private OS mappings outside the data-stack budget. A region can be reset and released independently. A buffer owns a resizable column, and a row directory owns a variable number of such columns. Their affine handles can move between functions. Root inference ends outstanding views when the owner moves or its storage can be replaced.

**Growing fields.** A named local can own growing arrays in a default-layout struct, including nested structs. The fixed part stores one address per growing field. Each field has its own length and elements on a compiler-assigned data stack. The same scope, one-on-top rule, target capabilities and bounds apply as for separate locals. `gyr size --stacks` lists each allocation by path, such as `doc.text` or `pages[1].lines`.

```gyr
struct Document {
    text: [u8; >..<],
    lines: [u32; >..],
    modified: bool,
}

fn append(doc: &mut Document, ch: u8) {
    doc.text.push(ch)
    doc.modified = true
}

fn main() {
    var doc = Document { text: [], lines: [], modified: false }
    append(&mut doc, 65)
    doc.lines.push(0)
}
```

Initialise each owner with a literal or a constructor call. Growing fields accept `[]`, strings, byte strings and arrays of scalar literals. Use `push` or `extend` for computed values. A constructor is a function with no parameters whose body is the literal, such as `pub fn empty() -> Table { Table { names: [], count: 0 } }`. `var t = table.empty()` expands that literal in place, so a module can hand out owners whose growing fields are private. A field of another owner's literal takes a constructor call the same way, `Pair { left: table.empty(), log: [] }`. A constructor called anywhere else is a copy and is rejected. Borrow an owner or one of its fields to pass it to a function. Owners cannot be copied, reassigned, returned by value or stored in statics. Their ordinary fields remain assignable. A fixed-length array can own a separate literal for each element. A push through an index needs a compile-time constant index. Repeated owners, variable-length collections of owners and growing arrays of owners have no allocation plan.

A field such as `text: &mut [u8; >..<]` borrows an existing array and allocates no stack. The compiler follows these fields through nested records, tuples, literal fixed arrays, constructors and generic calls. Through a parameter such as `d: &mut Doc`, the fields that own arrays themselves are separate places: a call may shrink `d.left` while it reads `d.right`, as long as `Doc` stores no references of other kinds. Every push must resolve to one stack and one bound across all possible returns. If a destination is ambiguous, pass the array directly or perform the push inside each branch. Functions share generated code when the types, address spaces and stack and bound requirements of the fields they grow agree.

**Truncation points.** Operations that shrink an array before scope exit, such as `[T; >..<].pop()`, `.clear()`, and `Pool.free()`, are truncation points. The compiler rejects any reference rooted in that array that stays live across a truncation point. This rule prevents a reference into a variable-mode enum payload from reading another variant's bytes after a shrink and regrow.

**Pools.** `std.collections.Pool(T, N)` handles lifetimes that do not nest. Calling `push(v)` returns a link to a reused or appended slot, and `free(link)` returns the slot to an internal freelist without reclaiming the backing memory. A stale link reads a valid value of type `T`, never corrupt memory. `Pool(T, N, gen)` adds a 1-byte generation counter per slot so a stale link returns `None`.

**Mandatory initialization.** Uninitialized declarations such as `var x: u8` are compile errors. Writing `var x: u8 = undefined` is allowed for buffers and tracked by the compiler so reads before writes fail at compile time when provable or trap at runtime otherwise.

**Inferred roots.** Every reference and slice has a static root variable that bounds its target's lifetime. The compiler infers roots across function calls, specializes functions per root, and rejects references that escape their root or cross a truncation point. Because memory never moves and scoped frees occur only at scope exit or visible truncation points, Gyr needs no borrow annotations and no aliasing exclusivity rules.

**Guaranteed in-place construction.** Gyr constructs values directly at their final destination across calls. Writing `items.push(parse(line))` builds the parsed value inside `items` without copying a temporary on the stack.

**Traps and escape hatches.** Integer overflow, out-of-bounds indexing, data-stack overflow, reading `undefined`, and failed assertions jump to a shared trap handler. On microcontrollers, the trap handler records a reason code and faulting address in reserved RAM, calls an optional `#[trap] fn on_trap(t: Trap)`, and resets through the watchdog or halts under `gyr debug`. On hosts, a trap aborts the process or the contained worker thread started with `thread.spawn_contained`; its stderr line carries the trap's offset into the image, which `gyr run` and `gyr test` turn into `file:line:col` without any table in the binary. Gyr has no `unsafe` keyword. Instead, `gyr size --unsafe` lists every escape hatch in a program, including inline `asm {}`, `extern "C"` declarations and callbacks, `.leak()`, `undefined`, `.block()`, and raw register addresses outside a manifest.

### Values at runtime

A function can be called directly, bound with `let` or passed to a `fn`
parameter. The compiler must know which function is called. A runtime array,
tuple, `Option` or struct cannot hold one. For a runtime choice, store an
enum and `match` it to make direct calls. A table of functions used entirely
in a compile-time calculation is valid.

An async call creates a future whose state belongs to the enclosing async
function. Await it directly or bind it with `let` and await it later.
To choose between different async functions, await each within its own
branch. To keep several tasks running, spawn them and store the handles.

### Generic inference

A call can infer types from its arguments and its expected result. Given
`fn value<T>(maybe: Option<T>, alt: T) -> T` and `x: u8`, the call
`value(None, x)` supplies `Option<u8>` as the type of `None`. A generic
struct literal can use another field in the same way. Given
`fn id<T>(v: T) -> T`, the annotation in `let xs: [u8; 2] = id([1, 2])`
determines the element type. Argument evaluation order stays the same.

An integer literal alone has no width. If a call leaves a parameter
undetermined, give the result a type or supply the argument explicitly,
as in `id<u8>(1)`. When arguments disagree, a diagnostic can point to
the argument that established the conflicting type. A declaration accepts
up to 16 type and value parameters in total.

### Compile-time reflection

Ordinary generic functions are checked once against their bounds.
`#[reflect]` on a generic function asks the compiler to check its body for
each distinct set of concrete arguments. The compiler expands field and
variant loops and selects type-dependent branches before checking the
selected code. A caller that passes on an unknown type parameter needs
`#[reflect]` too. A function working with a concrete type can use
[`std.reflect`](stdlib.md#stdreflect) directly.

The compiler shares repeated instances. It limits a chain of new instances
to 64. One program can have up to 4096 instances and 16384 expanded
field or variant loop bodies. Diagnostics for unsupported types
can identify the call and the field that led to it.

### Compile-time evaluation

Any function whose arguments are known at compile time runs inside the compiler's `comptime` interpreter. Constant initializers, register addresses, lookup tables, type functions, `program` blocks, and `shader` blocks all execute in `comptime`.

```gyr
const BAUD = 115200
const UBRR: u16 = comptime (F_CPU / 16 / BAUD - 1)
const CRC_TABLE: [u16; 256] in flash = comptime crc16.build_table(0x1021)
const PAGE: [u8] in flash = comptime io.read_bytes("index.html")
```

The `comptime` interpreter enforces instruction and memory budgets so builds cannot hang. Sandboxed compile-time I/O (`io.read_bytes` and related helpers) restricts reads to the project tree and paths listed in `[comptime] allow`.

### Error handling

Gyr has no exceptions. Fallible code uses two constructs that lower to the same 1-byte discriminant:

- Functions return `Result<T, E>` and propagate errors with `?`. On Tier 0, `Result<(), E>` with a 1-byte enum fits in one register.
- Writing `return e from f` returns `e` directly from the innermost active call of `f` across intermediate frames without changing intermediate signatures. The compiler checks statically that every call path lies inside an active `f` and forbids crossing `extern "C"`, `#[dispatch]`, interrupts, or `spawn`.

## Hardware model

Each device or host manifest is Gyr source evaluated at compile time. The manifest defines memory regions, registers, pins, interrupt vectors, clock trees, power modes, cores, or operating system boundaries.

### Registers and pins

Registers come from the device manifest:

```gyr
reg PORTB  @ 0x18 : bits(u8) { pb0..pb5: 1 each, _: 2 } access rw
reg TCCR0A @ 0x2A : bits(u8) { wgm0: 2, _: 2, com0b: 2, com0a: 2 } access rw
reg TIFR   @ 0x38 : bits(u8) { tov0: 1 w1c, ocf0a: 1 w1c, _: 6 }
```

The compiler chooses the smallest legal instruction for each register write. On AVR, `PORTB.pb0 = 1` compiles to a single `sbi` instruction because `PORTB` is in bit-addressable I/O space. Access modifiers (`ro`, `wo`, `rw`, `w1c`) are enforced by the type checker.

Pins are affine resources. Claiming a pin consumes the raw pin and returns a typed mode value such as `Output` or `Input<Pullup>`. Claiming the same pin twice in a program is a compile error. Calling `.release()` returns the raw pin. The `affine` struct modifier exposes this same linear ownership check to `std.os.File`, `std.net.TcpStream`, DMA transfers, and GPU buffers so forgetting to close or release a resource fails at compile time.

### Interrupts and signals

```gyr
#[isr(TIMER0_OVF, budget = 40.cycles())]
#[ram]
fn tick() { ticks.add(1) }

#[isr(SIGINT)]
fn on_int() { stop.store(true) }
```

The compiler binds each `#[isr(...)]` function to its vector from the manifest and generates the vector table. Interrupt handlers may only call `#[isr_safe]` functions and may only access `Atomic<T>`, `Critical<T>`, or lock-free `Queue` statics. Interrupt nesting and priorities from the manifest enter `gyr stack` directly. On hosts, signals are declared with `#[isr(SIGINT)]` and delivered to the main thread.

### Clocks, power modes, and multi-core parts

Clock frequencies are compile-time constants by default (`[target] clock = "160MHz"`), so baud divisors, delay loops, and `program` timings fold to constants. Setting `[target] clock = "dynamic"` turns derived constants into runtime calculations.

Power modes come from the manifest. On parts where deep sleep loses main SRAM, the sleep mode sets `reset_on_wake`. Calling `power.sleep` in that mode returns `never`, `power.wake_cause()` inspects the wakeup source on the next boot, and only statics placed in retained regions such as `in lp_sram` survive.

Multi-core parts declare each core in their manifest with its own ISA, clock, memory map, and boot rule. A `core 1 { ... }` block on the RP2040 or RP2350, or a `core lp { ... }` block on the ESP32-C6, compiles as a separate program under that core's capabilities. On the ESP32-C6, the LP core runs Tier 0 code in 16 KB of LP SRAM and its compiled image is embedded as a flash constant inside the HP core's binary. `gyr size` prints one line per core.

### Host manifests and `hal.linux`

A host manifest describes the ABI, page size, executable format, system boundary (raw syscalls on Linux, `libSystem` imports on macOS and iOS, DLL imports on Windows, typed module imports on WebAssembly), signals, wake source, thread creation model, and CPU instruction sets. On top of the Linux manifest, `hal.linux` implements `hal.traits` over `/dev/gpiochip`, `/dev/i2c-*`, `/dev/spidev`, and TTY devices so bare-metal bus drivers such as `aht20` run unchanged on Linux boards.

## Programmable state machines

Hardware blocks such as the RP2040/RP2350 PIO and ESP32 RMT run tiny pin-timing programs beside the CPU. Gyr exposes them through one `program` construct, one restricted body language, and one `Program` handle type.

```gyr
program ws2812 {
    clock 8.mhz()
    out data: 1 pin
    in  tx: u32 shift left 24
    loop {
        let b = tx.next()
        data = 1
        wait 2
        data = b
        wait 3
        data = 0
        wait 1
    }
}
```

Every statement in a `program` body costs 1 cycle, and `wait N` costs `N` cycles. The standard library's `std.program` parses the body in `comptime`, checks path timing, and hands the AST to a target engine in `std/hal/engines/`:

- **`pio`** (implemented for RP2040 and RP2350) compiles the body into PIO instruction words, checks the 32-instruction limit per PIO block, and emits configuration registers as flash constants.
- **`cpu`** (implemented for AVR, Cortex-M, and RV32) lowers the body into cycle-checked burst loops or timer-ISR bit-bang routines, and refuses bodies whose timing contract the CPU clock cannot meet.
- **`rmt`, `ccl`, and `timer_dma`** are planned engines for ESP32 RMT, tinyAVR CCL, and timer-DMA chains.

A project may override the chosen engine in `gyr.toml` with `[program.ws2812] engine = "cpu"`. Both the PIO model and the CPU engine run cycle-accurately in `gyr sim`, and `gyr sim --vcd` dumps pin waveforms.

## Hardware accelerators and security features

### Accelerated traits

Algorithms with hardware engines use a single trait in `std` that resolves to a hardware implementation in `std/hal/accel/` when the target manifest lists the capability, or to the software routine in `std` otherwise.

Implemented hardware accelerators today:

- `std/hal/accel/rp2_sniffer.gyr` provides CRC-32 via the RP2040 and RP2350 DMA sniffer.
- `std/hal/accel/rp2350_sha256.gyr` and `rp2350_trng.gyr` provide SHA-256 and true random numbers on the RP2350.
- `std/hal/accel/esp32c3_sha.gyr`, `esp32c3_aes.gyr`, and `esp32c3_rng.gyr` provide SHA-256, AES-128, and true random numbers on the ESP32-C3.

A project may force software execution with `[accel] sha256 = "software"` in `gyr.toml`. `gyr size --accel` prints what each trait resolved to and its byte cost.

### Security features

- **MPU and PMP guards.** Setting `[security] mpu = "guard"` in `gyr.toml` generates startup code that configures the Cortex-M MPU on the RP2350 or the RISC-V PMP on RV32 parts from the compiler's static layout. Flash is marked read-only, RAM is marked no-execute, and guard regions sit beneath the main stack, core-1 stack, and data stacks. `gyr size --mpu` prints the region table and hardware register values.
- **Secure Boot V2 signing.** `gyr crypto` computes SHA-256 digests, RSA-PSS signatures, and ESP32 Secure Boot V2 signature blocks in pure C11. Passing `--secure` to `gyr build` or `gyr flash` signs ESP32 images using the key named by `--key` or `[security]`.
- **eFuse protection.** `gyr fuse` reads and decodes ESP32 eFuses (`--read`, `--table`, `--from`) and previews changes with `--dry-run`. No Gyr build or flash command burns an eFuse implicitly, and `comptime` code cannot access the fuse controller.

## GPU shaders

Gyr exposes GPU compute and graphics pipelines through a `shader` block, mirroring `program` blocks. Shaders are written in a restricted subset called Lane Gyr and type-checked directly against `gpu`-layout Gyr structs (std430 layout) shared with CPU code.

```gyr
struct Particle gpu { pos: simd<f32, 2>, vel: simd<f32, 2>, life: f32 }
struct Frame    gpu { dt: f32, gravity: simd<f32, 2>, count: u32 }

shader particles {
    uniform frame: Frame
    storage ps:    [Particle]

    compute step(id: u32) workgroup 64 {
        if id >= frame.count { return }
        var p = ps[id]
        p.vel += frame.gravity * frame.dt
        p.pos += p.vel * frame.dt
        p.life -= frame.dt
        ps[id] = p
    }

    vertex corner(id: u32, v: u32) -> Position {
        let p = ps[id]
        let offset = [simd(-1.0, -1.0), simd(1.0, -1.0), simd(-1.0, 1.0), simd(1.0, 1.0)][v]
        Position { clip: simd(p.pos + offset * 0.01, 0.0, 1.0), @color: simd(1.0, p.life, 0.0, 1.0) }
    }

    fragment shade(color: simd<f32, 4>) -> simd<f32, 4> { color }
}
```

Lane Gyr supports `let`, `var`, `if`, `match`, bounded `for` loops, arithmetic on `f32`, `i32`, `u32`, `bool`, `simd<T, 2..4>`, matrices, buffer indexing, texture sampling and storage textures, and GPU intrinsics (`dot`, `cross`, `normalize`, `mix`, `sin`, `sqrt`, `clamp`, `atomic_add`, `barrier`, and subgroup operations). Lane Gyr forbids data stacks, host references, recursion, unbounded loops, and `await`.

Three shader lowering engines ship in `std/hal/engines/` today:

| Engine | Hosts | Output | Status |
|---|---|---|---|
| `msl` | Default on `macos-aarch64`, `ios-aarch64` and `ios-sim-aarch64` | Metal Shading Language source compiled by Metal at `load` | Implemented for compute, vertex, and fragment stages |
| `spirv` | `linux-aarch64`, `linux-x86_64`, `macos-aarch64` (MoltenVK) | Binary SPIR-V emitted directly in `comptime` without `glslang` or `dxc` | Implemented for compute, vertex, and fragment stages |
| `cpu_lanes` | All Tier 1, 2, and 3 targets | Lowered `std.simd` or fixed-point loop | Implemented for compute stages; runs under `gyr test` with no GPU |

The `std.gpu` library provides one handle API (`load`, `bind`, `dispatch`, `draw`, `draw_indexed`, `submit`, `present`, `readback`) across Metal and Vulkan, with GPU buffers and textures checked as `affine` resources. A draw takes its render state by name: the blend mode (`gpu.Blend`: opaque, alpha, additive, premultiplied), the face culling (`gpu.Cull`), the depth test, the topology, and for an indexed draw the `gpu.Buffer<u32>` of indices; the device holds the viewport, the hardware scissor, the samplers' filter and wrap, and whether a pass clears or loads its target. On macOS, Metal is the default engine and links no Vulkan libraries. On Apple M5 silicon, the 10000-particle demo runs at 114.5 frames per second with 1.48 ms mean GPU time per frame as measured by `gyr prof --gpu`.

## Concurrency

Gyr provides one async execution model in two executor sizes, plus isolated multi-core and multi-thread programs.

| Level | Mechanism | Minimum tier | Binary cost |
|---|---|---:|---|
| 0 | Main loop plus interrupts sharing `Atomic`, `Critical`, or `Queue` | 0 | Zero beyond the interrupt handlers |
| 1 | Micro executor: up to 8 stackless tasks, timer, pin-edge, and flag waits | 0 | Roughly 40 to 80 bytes plus per-task state |
| 2 | Full executor: wakers, timer queue, channels, signals, `select`, `join`, task pools | 1 | Roughly 300 to 600 bytes plus per-task state |
| 3 | Priority executors inside software interrupts (up to 3 levels) | 1 | One extra executor and software IRQ vector |
| 4 | Pinned `core` blocks sharing only `shared` lock-free queues of flat values | 2 | One call stack per core |
| 5 | Fixed pool of `#[thread]` OS workers sharing only `shared` typed queues | 3 | Thread executor plus per-thread stacks sized by `gyr stack` |

### Async functions and tasks

Any `async fn` lowers at compile time into a state machine struct containing only the locals live across `await` points plus a state tag. Nested `await` calls inline the callee's state machine into the caller's struct. `gyr size --tasks` prints the exact byte size and slot count of every task.

Spawning a task with `spawn f(args)` reserves a static slot for a single spawn site. A spawn inside a loop requires `#[pool(N)]` for static slots or `#[pool(dynamic, stack = name)]` to back instances on a named data stack. `spawn` returns `Result<Handle, Busy>` so callers can close affine arguments when a pool is full. `await spawn f(args)` waits until a slot frees. Cancelling a task or arm of `select` runs compiler-generated close calls on any live affine locals at the current `await` point.

On Tier 0 parts, `std.hal.traits` keeps the same `async` signatures as higher tiers. Code without an executor calls `.block()` on a future, which `gyr size --traps` and `gyr size --unsafe` report.

The executor sleeps in hardware wait-for-interrupt (`wfi`) on microcontrollers or blocks in `io_uring`, `epoll`, `kqueue`, IOCP, or WASI `poll_oneoff` on desktop and WASI hosts whenever no task is ready. On [iOS](ios.md#write-a-uikit-driven-app), UIKit calls the executor once per active display tick. The executor checks `kqueue` with a zero timeout and returns control to UIKit after one round of ready tasks. The instances of a dynamic pool share one waker, but on a host an operation that completes polls only the instance waiting for it, so idle connections cost no time. In the 10000-connection TCP echo benchmark (`test/uring/echo` and `test/windows/echo`), an idle server uses 0% CPU across Linux `io_uring`, Linux `epoll`, macOS `kqueue`, and Windows IOCP.

### Cores and threads

A `core N` block on a multi-core microcontroller and a `#[thread]` worker on a host obey the same isolation rule. Each compiles as a separate program with its own statics, data stacks, and executor. Sharing a plain `static` across two programs is a compile error. The `shared` queue types (`Spsc`, `Channel`, `Watch`) only carry flat values with no references at any depth. Host `thread.qput` and `thread.qget` also support moving a standalone `mem.Buffer<T>` or `mem.region.Region`. The queue owns the mapping until a receiver takes it. Moving the descriptor ends all borrows on the sender and leaves the mapped bytes in place. Data stacks stay local to their program.

On hosts with threads, `[threads] max` sizes all worker tables statically at startup. `thread.spawn_contained(f)` isolates a worker so a trap ends only that worker and returns its error to a supervisor calling `thread.wait`. `thread.blocking(f)` offloads blocking C calls onto reserved threads and awaits their completion.

## What Gyr borrows from Goose

Goose (Wouter van Oortmerssen, 2026) is a memory-safe systems language with no heap allocator, no garbage collector, and no lifetime annotations. Gyr adopted Goose's memory and layout model and adapted it for 8-bit microcontrollers and native code generators.

| Goose idea | Gyr decision | How it works across tiers |
|---|---|---|
| Compiler-assigned data stacks freed at scope exit | Adopted as Gyr's only dynamic memory | Virtual address reservations on Tier 3, `[memory] data` RAM regions on Tier 1 and Tier 2, fixed arrays only on Tier 0 |
| Growth preserves references | Adopted | Enforced by keeping at most one active resizable value on top of each data stack |
| Inferred roots with no borrow annotations | Adopted | Compiler specializes functions per root and checks truncation points; `&mut` means write permission only |
| Inline nested arrays and variable-size struct fields | Adopted as `[T; N]`, `[T]`, `[T; ..N]`, `[T; >..]`, `[T; >..<]`, `varint` | Same inline representation in flash, EEPROM, RAM, and wire frames |
| Variable-sized tagged unions (`Shape..`) | Adopted as the second enum mode | Fixed mode remains default for registers and task states; variable mode packs sequential logs and tables |
| Relative offset links and verified byte images | Adopted as `&<u8> T`, `&<u16 in pool> T`, `std.bytes` | Enables 4-byte tree nodes on AVR and zero-parser `wire`-layout protocols |
| Guaranteed in-place construction | Adopted | Eliminates stack temporaries when pushing parsed records into arrays or queues |
| Multi-frame `return e from f` | Adopted alongside `Result` and `?` | Both lower to a 1-byte discriminant checked across frames |
| Isolated threads over typed flat queues | Adopted and extended downward to `core` blocks | Removes cross-thread locks and memory orderings; `Atomic` and `Critical` apply only to ISRs on one core |
| Compile-time function values and trailing blocks | Adopted | Every call is direct and inlinable |
| Proven bounds-check removal and `checkfree` | Adopted as `#[checkfree]` and `gyr size --checks` | Removes bounds checks in inner loops and reports remaining checks |
| Reusable pools with safe stale reads | Adopted as `Pool(T, N)` plus optional `Pool(T, N, gen)` | Optional 1-byte generation counter turns stale links into `None` |
| Untyped generic parameters | Declined | Gyr keeps named type parameters so monomorphization budgets report by name |
| Case functions | Declined | `match` on tagged unions lowers to the same jump table |
| Emit C and TinyCC JIT | Declined | Gyr uses five native backends for exact register instructions and cycle accounting |

Because Goose compiles through clang while Gyr uses its own native backends, Gyr ports and measures Goose's benchmark suite directly on host hardware. On Apple M5 silicon (`macos-aarch64`, `opt = "speed"`), Gyr's native AArch64 backend matches portable C (`clang -O2`) on CRC-32 (0.99 ratio), ChaCha20 (1.02 ratio), JSON tokenization (1.00 ratio), and stays within 12% on SHA-256 (1.12 ratio). On `std.simd` kernels against hand-written NEON intrinsics C, Gyr measures within 5% across line counting (1.05 ratio), 32-tap FIR filtering (1.02 ratio), and 3x3 2D convolution (1.03 ratio). Against Goose's clang-compiled benchmarks, Gyr sits within 20% on 11 of 15 benchmarks and 23% to 31% slower on 4 scalar-heavy benchmarks (`particles`, `sexp`, `lru`, `scene`).

## Compilation and binary sizes

Gyr compiles a program in one pipeline that runs lexing, parsing, name resolution, type checking, root inference, `comptime` evaluation, manifest checking, IR lowering, whole-program optimization passes (reachability, monomorphization, constant propagation, bounds-check elimination, flattening, async lowering, inlining, vectorization, and host speed passes), and native code generation directly to the final image format.

The compiler emits Intel HEX, raw binaries, RP2 UF2 files with boot blocks, ESP32 application images, static or dynamic ELF64, ad hoc signed Mach-O 64, and PE32+ executables directly. When an embedded project links prebuilt C `.a` archives (such as ESP-IDF radio blobs), Gyr's built-in archive reader and relocation linker fold the needed object files into the final image.

For [iOS and iOS Simulator](ios.md), the AArch64 backend emits a Mach-O object or a static archive. Xcode links the native code with the UIKit bridge and the selected SDK when building an iPhone app.

### How Gyr keeps binaries small

1. Whole-program reachability drops unused functions, statics, and interrupt vectors before code generation.
2. Exact-width arithmetic avoids C's integer promotion, keeping `u8` math 8-bit on AVR.
3. No allocator and no destructors eliminate teardown code.
4. Inline data and narrow relative links remove pointer chasing.
5. Monomorphization merges identical generated bodies.
6. Register field writes lower directly to instructions such as `sbi` and `cbi` on AVR.
7. Manifest values propagate as compile-time constants.
8. Overflow and bounds checks are proven away when possible, and remaining checks jump to a shared trap handler.

**Conditional library paths.** In a function body, `is_reachable(f)`
is a boolean query about a named function declaration, including an
imported function or any instance of a generic function. It creates no
call or function pointer. All queries in one core or thread program see
the same graph after monomorphization and ordinary constant folding,
before async lowering and inlining. Entry points, callbacks and calls on
runtime branches count. Functions expanded entirely during source lowering
have no separate IR body to query. Queries cannot be evaluated in a
`comptime` initializer.

For example, `if is_reachable(start) { poll_device() }` drops polling when
nothing calls `start`. Query an independent entry point. A call to
`start` inside the guarded path itself can keep the path enabled. The
compiler resolves all queries together and runs constant propagation and
reachability again. This conservative rule avoids circular decisions.
Both branches must type-check. Use `gyr ir -v --after mconst` to see the
decisions. [Device networking](networking.md#keeping-device-images-small)
uses this mechanism.

**Async storage.** An expression temporary begins a new lifetime each
time its creation executes. In a loop, the previous iteration's result
cannot make the next result live across an earlier suspension. This
matters for tuples and timeout results built one field at a time.
Escaped addresses, partly initialized values that span an await, and
affine values needed for cancellation retain their storage. Compare
`gyr size --tasks` with the stack bound in `gyr size`. Moving a temporary
into the poll function can increase stack use even as the pool shrinks.

### Measured sizes against targets

All measurements below come from `bench/sizes_gate.txt`, `bench/sizes.txt`, `test/uring/results.txt`, and `test/windows/echo.results.txt`.

| Program | Target | Engineering goal | Current measured size | Status |
|---|---|---:|---:|---|
| Blink LED | ATtiny85 | At most 120 B | 26 B (avr-gcc: 80 B) | Met |
| Blink LED | RP2350 (Cortex-M33) | At most 400 B | 268 B (arm-gcc: 276 B) | Met |
| Blink LED | RP2350 (Hazard3 RV32) | At most 400 B | 304 B | Met |
| UART echo with ring buffer | RP2350 (Cortex-M33) | At most 900 B | 864 B | Met |
| UART echo with ring buffer | RP2350 (Hazard3 RV32) | At most 900 B | 824 B | Met |
| 3 tasks plus 2 ISRs | RP2350 (Cortex-M33) | At most 3072 B | 2200 B | Met |
| 3 tasks plus 2 ISRs | RP2350 (Hazard3 RV32) | At most 3072 B | 2512 B | Met |
| Two-core WS2812 plus UART console | RP2350 (Cortex-M33) | At most 4096 B | 2948 B | Met |
| Two-core WS2812 plus UART console | RP2350 (Hazard3 RV32) | At most 4096 B | 3252 B | Met |
| BLE temperature beacon (Gyr code beside blob) | ESP32-C3 | At most 10752 B | 10613 B | 139 B under goal |
| HTTP server, 64 connections (Gyr code beside blob) | ESP32-C3 | At most 53248 B | 53162 B | 86 B under goal |
| Hello world (static ELF) | Linux x86-64 | At most 1024 B | 336 B | Met |
| Hello world (static ELF) | Linux AArch64 | At most 1024 B | 349 B | Met |
| Hello world (signed Mach-O) | macOS AArch64 | At most 20480 B | 16768 B | Met |
| Hello world (PE32+) | Windows x86-64 | At most 4096 B | Under 4096 B | Met |
| TCP echo, 10000 connections (`io_uring`) | Linux AArch64 | At most 32768 B, at most 4 MB RAM | 19720 B, 2480 KB RSS, 0% idle CPU | Met |
| TCP echo, 10000 connections (`kqueue`) | macOS AArch64 | At most 32768 B, at most 4 MB RAM | 15880 B, 3104 KB RSS, 0% idle CPU | Met |
| TCP echo, 10000 connections (IOCP) | Windows x86-64 | At most 32768 B | 28525 B, 10744 KB RSS, 0% idle CPU | Met |

The [ESP32-C3 investigation](../bench/esp32c3.md) records the original
6,144 and 12,288 byte goals, replacement budgets and unchanged radio
accounting. [Regression ceilings](../bench/gates.txt) lock today's
measured results below both engineering goals.

Build speed on a synthetic 190-module, 100516-line project:

- On Apple M5 (`macos-aarch64`), a clean build takes 656 ms (target at most 8000 ms), a one-file incremental build takes 529 ms (target at most 2000 ms), and a warm `gyr check` takes 175 ms (target at most 300 ms).
- On an Intel i9-13900HX (`linux-x86_64`), a clean build takes 1188 ms, a one-file incremental build takes 1107 ms, and a warm `gyr check` takes 261 ms.

### C interop

`extern "C"` declarations can be written by hand or generated from C headers by `gyr bindgen` using Gyr's bundled C preprocessor and declaration parser (no clang required). `#[link_name("sym")]` maps a Gyr declaration to a different C symbol, and `#[link("lib")]` names a shared library or DLL. Structs marked `c` match the target C ABI, including homogeneous floating-point aggregates on AArch64. `gyr build --lib` emits a C-ABI static or shared library together with a generated C header. Calling C code uses a declared stack bound (`[c] stack_bound`, default 64 KB) so `gyr stack` accounts for C calls.

## Tooling

One binary (`gyr`) handles compilation, simulation, flashing, analysis, formatting, binding generation, profiling, and language server support. See [Toolchain guide](toolchain.md) for the complete command reference and `gyr.toml` schema.

Implemented commands include `new`, `build`, `check`, `run`, `test`, `fmt`, `doc`, `size`, `stack`, `timing`, `bench`, `prof`, `sim`, `flash`, `debug`, `sign`, `fuse`, `crypto`, `device list`, `host list`, `bindgen`, `lsp`, `lex`, `parse`, `ir`, `cparse`, and `link`.

## Example programs

### Tier 0: ATtiny85 blink

This example (`bench/blink.gyr`) compiles to 26 bytes of flash on the ATtiny85.

```gyr
use hal.{gpio, timer}

const BLINK: Duration = 500.ms()

fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        led.toggle()
        timer.delay(BLINK)
    }
}
```

### Tier 2: RP2350 two-core WS2812 and UART console

This example (`std/drivers/ws2812/examples/two_cores.gyr`) compiles to 2948 bytes on the RP2350 (Cortex-M33) and 3252 bytes on the RP2350 Hazard3 RISC-V cores. Core 0 animates 16 pixels and echoes UART0. Core 1 pops frames from a lock-free `Spsc` queue, drives the LED strip through PIO, and logs frame numbers over UART1.

```gyr
use fmt
use hal.{timer, uart, uart1}
use sync.Spsc
use ws2812
use ws2812.Rgb

static frames: shared Spsc<[Rgb; 16], 2> = Spsc.new()

core 1 {
    var strip = ws2812.driver(pin = GPIO16, count = 16)
    var log = fmt.logger(uart1.tx(GPIO4, baud = 115200))
    var n: u32 = 0
    loop {
        strip.write(&frames.pop().block())
        log.info("frame {}", n)
        n +%= 1
    }
}

async fn animate() -> never {
    var hue: u8 = 0
    loop {
        _ = frames.try_push(rainbow(hue, 16))
        hue +%= 3
        await timer.after(16.ms())
    }
}

async fn console(var rx: uart.Rx, var tx: uart.Tx<115200>) -> never {
    loop { await tx.write(await rx.read()) }
}

async fn main() {
    let tx = uart.tx(GPIO0, baud = 115200)
    let rx = uart.rx(GPIO1, baud = 115200)
    spawn animate()
    spawn console(rx, tx)
}
```

### Tier 2: ESP32-C3 HTTP server over Wi-Fi

`test/hw/esp32c3/web/web.gyr` joins a WPA2-PSK network through the ESP-IDF Wi-Fi archives, obtains an address through Gyr's DHCP client, and serves up to 64 keep-alive HTTP/1.1 connections using `std.net` and `std.http`.

```gyr
const PAGE: [u8] = comptime io.read_bytes("index.html")

#[pool(dynamic, stack = conns)]
async fn serve(var conn: net.TcpStream) {
    var buf: [u8; ..384] = []
    while let Ok(req) = await with_timeout(10.s(), http.read_request(&mut conn, &mut buf)) {
        match (req.method, req.path) {
            (Get, "/") => await http.respond(&mut conn, 200, "text/html", &PAGE),
            (Get, "/temp") => await http.respond_fmt(&mut conn, 200, "application/json",
                "{{\"seq\": {}, \"c\": {}}}", latest.get().seq, latest.get().temp),
            (Invalid, _) => await http.refuse(&mut conn, req.error),
            _ => await http.respond(&mut conn, 404, "text/plain", "not found"),
        }
        if !req.keep_alive {
            break
        }
    }
    conn.close()
}
```

### Tier 3: Linux and macOS host hello

This example (`bench/host/hello.gyr`) builds to a 336-byte static ELF on Linux x86-64, a 349-byte static ELF on Linux AArch64, and a 16768-byte signed Mach-O on macOS AArch64.

```gyr
use hal.host.{fd_from_raw, fd_into_raw, STDOUT_RAW}

fn main() -> u8 {
    let out = fd_from_raw(STDOUT_RAW)
    let r = sys_write(&out, "hello, world\n")
    let _ = fd_into_raw(out)
    match r {
        Ok(_) => 0,
        Err(e) => e.code as u8,
    }
}
```

## Project status and roadmap

Phases 1 through 4 of the original roadmap are largely implemented in this repository.

- **Phase 1, core language and AVR.** Complete. Front end, root inference, `comptime`, IR, whole-program passes, micro executor, `std.bytes`, `std.fmt`, AVR backend, AVR simulator, and ATtiny85/ATmega328P manifests all pass CI.
- **Phase 2, Arm Cortex-M and tasks.** Complete. Thumb-2 backend, Cortex-M simulator with PIO model, full and priority executors, static data stacks, `core` blocks, affine DMA, MPU guards, UF2 and CMSIS-DAP flashing, `gyr debug`, `gyr lsp`, and the RP2040/RP2350 two-core WS2812 gate all pass.
- **Phase 3, RISC-V, C interop, and networking.** Implemented. The RV32IMAC/E backend, simulators, bundled C parser, bindgen, archive linker, ESP image tools, Secure Boot V2, C6 LP core boot and C3 radio applications run. Device networking selects transport paths and buffers from application use. The 64-client Wi-Fi server uses 53,162 bytes of Gyr flash and 243,632 bytes of static RAM. The beacon uses 10,613 and 55,024 bytes respectively. Both share radio queue and wake logic. Next measure receive frame ownership, TCP ring usage and repeated resume code against the [component budgets](../bench/esp32c3.md).
- **Phase 4, hosted platforms and GPUs.** Implemented. AArch64 and x86-64 backends, ELF64, Mach-O with ad hoc signing, and PE32+ image writers, reserved-address-space data stacks, `std.os`, `#[thread]` workers, `std.simd` and `#[dispatch]`, `hal.linux`, `gyr run`, `gyr bench`, `gyr prof`, `gyr build --lib`, `std.collections`, `std.encoding`, and `shader` blocks over Metal, Vulkan SPIR-V, and CPU lanes all run.
- **Phase 5, ecosystem and 1.0.** Remaining work before a 1.0 language freeze includes expanding `std/drivers/` and `std/hal/devices/`, shrinking the ESP32-C3 radio gate images, adding hardware-in-the-loop verification for untested drivers, and finalizing reserved keywords (`dyn`, `unsafe`, `defer`, `yield`, `impl`, `where`, `mesh`, `raygen`, `union`, `move`) before freezing the grammar.

### Settled design decisions

- **No LLVM and no C emission.** All six code generators are written in C11 inside the `gyr` binary so cross-compiling requires no external toolchains and register instructions remain predictable.
- **One memory model on all tiers.** Data stacks and inferred roots replace heap allocators everywhere. Tier 0 restricts programs to fixed and inline-capacity arrays.
- **Capabilities as the compile rule.** Tiers are shorthand presets. The compiler checks exact capabilities per core.
- **No `dyn` trait objects and no core `String` type.** Runtime polymorphism uses tagged unions with `match`. Strings use byte arrays (`[u8; >..]`, `[u8; ..N]`, `&[u8]`) and UTF-8 helpers in `std.str`.
- **Overflow traps in every build.** Production binaries and tests obey the same arithmetic semantics, with checks removed wherever the compiler proves safety.
- **Deliberately omitted.** Gyr will not include a self-hosting compiler rewrite, a standalone debugger, an RTOS, or a GUI toolkit (`std.win` stops at a window, its surface, and its events).
