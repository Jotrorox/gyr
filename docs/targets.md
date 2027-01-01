# Targets, backends, and simulators

Gyr compiles directly to native code and WebAssembly using six C11 backends. Target manifests are stored under `std/hal/devices/` and `std/hal/hosts/`.

## Code generators

| Backend | Source files | Instruction sets | Output image formats |
|---|---|---|---|
| AVR | `src/avr*.c` | AVR25 (ATtiny85), AVR5 (ATmega328P) | Intel HEX, ELF32 with DWARF |
| Thumb-2 | `src/thumb*.c` | Armv6-M (Cortex-M0+), Armv7E-M with FPv4-SP (Cortex-M4F), Armv8-M Mainline with FPU (Cortex-M33) | UF2 (with RP2040 boot2, RP2350 `IMAGE_DEF`, or for the nRF52 UF2 bootloader), Intel HEX, raw `.bin`, ELF32 with DWARF |
| RV32 | `src/rv32*.c` | RV32I/E with M, A, C, Zba, Zbb, Zbs as listed by the manifest | UF2 (RP2350 Hazard3), ESP32 `.bin`, Intel HEX, raw `.bin`, ELF32 with DWARF |
| AArch64 | `src/a64*.c` | AArch64 with NEON and dotprod | ELF64 (static or dynamic, DWARF 5), ad hoc signed Mach-O 64 (dSYM DWARF 5), `.o`/`.a`/`.so`/`.dylib` |
| x86-64 | `src/x64*.c` | x86-64 with SSE2, SSE4.2, AVX2 | ELF64 (static or dynamic, DWARF 5), PE32+ `.exe` and `.dll` (with `.pdata` and DWARF 5), `.o`/`.a`/`.so` |
| [WebAssembly](wasm.md) | `src/wasm*.c` | Wasm32, bulk memory, multi-value results, optional SIMD128 | WebAssembly core module (`.wasm`), text listing (`.wat`) |

## Embedded device targets

Run `gyr device list` to print all installed device manifests, or `gyr device list FILE.gyr` to see which parts accept a given program.

### AVR: `attiny85` and `atmega328p`

- `attiny85` is a Tier 0 target with 8 KB of flash, 512 bytes of RAM, USI for SPI and I2C, no hardware UART, and `exact-timing`.
- `atmega328p` is a Tier 1 target with 32 KB of flash, 2 KB of RAM, hardware USART, `softfloat`, `datastacks`, and `exact-timing`.
- Both parts compile to Intel HEX and support flashing through `stk500v1` (ArduinoISP or optiboot with `--programmer arduino`) or `micronucleus` through `avrdude`.

### Raspberry Pi RP2: `rp2040`, `rp2350`, and `rp2350-riscv`

- `rp2040` has dual Cortex-M0+ cores at 125 MHz, 264 KB of RAM, 2 MB of external flash, PIO, DMA, USB, and the DMA CRC32 sniffer. `gyr build` prepends the 256-byte second-stage boot block to UF2 images.
- `rp2350` has dual Cortex-M33 cores at 150 MHz, 520 KB of RAM, 4 MB of flash, hardware `fpu32`, PIO, DMA, USB, SHA-256, TRNG, CRC32 sniffer, and MPU guards (`[security] mpu = "guard"`). `gyr build` emits the required `IMAGE_DEF` block automatically.
- `rp2350-riscv` targets the RP2350's dual Hazard3 RV32 cores with PMP guards and UF2 output.
- RP2 boards flash either by copying a `.uf2` file to the mounted BOOTSEL drive (`--programmer uf2`) or over SWD through a CMSIS-DAP v1 debug probe (`--programmer cmsis-dap`).

Both RP2 parts support [100 kHz I2C masters](stdlib.md#i2c-masters-and-the-aht20) on I2C0 and I2C1. The pin pair selects the controller. FIFO interrupts serve normal transfers, with optional DREQ-paced DMA for bulk data.

### Nordic nRF52: `nrf52840`

- `nrf52840` is a Cortex-M4F (Armv7E-M, FPv4-SP single-precision FPU) at 64 MHz with 256 KB of RAM and 1 MB of flash. It is a Tier 2 target with hardware `fpu32`. [TWIM0](stdlib.md#i2c-masters-and-the-aht20) uses its own EasyDMA for I2C. The general DMA channel API, radio and USB remain unavailable, so `CAPS` declares `dma`, `radio` and `usb` false.
- The manifest (`std/hal/devices/nrf52840/`) targets boards shipping Adafruit's nRF52 UF2 bootloader with the S140 SoftDevice, such as the Seeed XIAO nRF52840 and XIAO nRF52840 Sense. Images link at `0x27000`, between the SoftDevice and the bootloader at `0xF4000` (820 KB), and RAM starts at `0x20000008` above the MBR's 8 bytes. The SoftDevice is never enabled.
- Before `main`, `clock_init` points VTOR at the image's vector table, turns on the NVMC instruction cache, and starts the 32 MHz crystal (HFXO).
- The `nrf` HAL family (`NAME.nrf.gyr`, falling back on the Arm family's files) provides `hal.gpio` on P0 and P1 (`P0_00`..`P0_31`, `P1_00`..`P1_15`), `hal.uart` on UART0 with any pin as TXD or RXD, and the micro and full executors' clock on TIMER1 (a 1 µs count, compare 0 as the tick or alarm).
- For pin interrupts, call `pcint.enable(btn, edge = falling)` before `await btn.edge(falling)`. Rising, falling and either-edge detection each use one of eight GPIOTE channels. Enabling a ninth pin fails an assertion. Call `pcint.disable(btn)` to free its channel. Low-level detection uses SENSE and the PORT event and can keep interrupting while the pin stays low.
- `hal.i2c` drives TWIM0 at 100 kHz with EasyDMA. Choose any two available pins in SDA, SCL order. On the XIAO, `i2c.i2c(P0_04, P0_05)` selects D4 and D5. Use external pull-ups for the bus.
- `hal.power.bootsel()` reboots into the UF2 bootloader (GPREGRET `0x57`), so a program can hand the board back for the next image without a double-tap of reset.
- On the XIAO, the RGB LED is P0.26 (red), P0.30 (green), and P0.06 (blue), each lit when driven low; D6 (P1.11) and D7 (P1.12) are the UART pins.

### Espressif ESP32: `esp32c3` and `esp32c6`

- `esp32c3` is a single-core RV32IMC part at 160 MHz with 384 KB of RAM, 4 MB of flash, Wi-Fi, BLE, RMT, SHA-256, AES-128, and RNG. Radio stacks link Espressif's prebuilt `.a` archives through Gyr's built-in relocation linker and `std/hal/arch/riscv/esp_osi`.
- `esp32c6` is a dual-core RV32IMAC part with a 160 MHz Tier 2 HP core (512 KB HP SRAM) and a 20 MHz Tier 0 LP core (16 KB LP SRAM). The compiler embeds `core lp` images inside the HP flash image and loads them through the PMU.
- ESP32 targets emit ESP application images (`.bin`) and flash over serial through the chip's ROM loader (`--programmer esp`). Passing `--secure` signs images for Secure Boot V2 using `gyr crypto`.

### RISC-V test parts: `rv32full`, `rv32noa`, `rv32e`

These manifests combine RP2040 peripherals with RV32IMAC+Zb (`rv32full`), RV32IMC without atomics (`rv32noa`), and 16-register RV32EC (`rv32e`) to test code generation and PMP guards across RISC-V profiles.

## Host targets

Run `gyr host list` to print all installed host manifests.

| Host | Executable format | System boundary | Async wake source | Default shader engine |
|---|---|---|---|---|
| `linux-aarch64` | Static or dynamic ELF64 | Raw Linux syscalls | `io_uring` (fallback: `epoll`) | `spirv` (Vulkan) |
| `linux-x86_64` | Static or dynamic ELF64 | Raw Linux syscalls | `io_uring` (fallback: `epoll`) | `spirv` (Vulkan) |
| `macos-aarch64` | Ad hoc signed Mach-O 64 | `libSystem` | `kqueue` (AppKit's run loop with `std.win`) | `msl` (Metal; optional `spirv` via MoltenVK) |
| `android-aarch64` | ARM64 ELF object, static archive, signed APK or AAB | Linux syscalls and Android NDK | `epoll` and Choreographer | `spirv` (Vulkan) |
| `android-x86_64` | x86-64 ELF object, static archive, signed APK or AAB | Linux syscalls and Android NDK | `epoll` and Choreographer | `spirv` (Vulkan) |
| `ios-aarch64` | ARM64 Mach-O object or archive, Xcode device app | `libSystem` | `kqueue` and UIKit display link | `msl` (Metal) |
| `ios-sim-aarch64` | ARM64 Mach-O object or archive, Xcode simulator app | `libSystem` | `kqueue` and UIKit display link | `msl` (Metal) |
| `windows-x86_64` | PE32+ with `.pdata` | `kernel32`, `ntdll`, `ws2_32` | IOCP (the thread's message queue with `std.win`) | `spirv` (Vulkan, `vulkan-1.dll`) |
| `wasm32` | WebAssembly core module | Explicit imports, default module `env` | WASI `poll_oneoff` when used | `cpu_lanes` |
| `wasm32-wasi` | WebAssembly command | WASI Preview 1 | `poll_oneoff` | `cpu_lanes` |

Use `--target android` as shorthand for `android-aarch64` (AAPCS64 with
`x18` reserved), or select `--target android-x86_64` (System V AMD64).
Object and archive builds need no SDK. On macOS or Linux the NDK links
each object into a native activity library. You can [package both
architectures](android.md#choose-the-architectures) in a single APK or AAB.

Use `--target ios-aarch64` for iPhones and `--target ios-sim-aarch64` for
Simulator on Apple silicon. The two targets share the Darwin ABI and
use different Mach-O platform identifiers. Cross-compile with `build --lib`
or use Xcode for the app link. See the [iOS guide](ios.md).

For each file name in a module directory, Gyr loads the first matching
implementation. Share an implementation between Android and iOS in
`view.mobile.gyr`, or between macOS and iOS in `view.darwin.gyr`.

| Target | Search order |
|---|---|
| Android | `view.android.gyr`, `view.mobile.gyr`, `view.host.gyr`, `view.gyr` |
| Both iOS targets | `view.ios.gyr`, `view.mobile.gyr`, `view.darwin.gyr`, `view.host.gyr`, `view.gyr` |
| macOS | `view.macos.gyr`, `view.darwin.gyr`, `view.host.gyr`, `view.gyr` |

Linux and Windows skip the mobile and Darwin files.

Both Wasm targets use 32-bit addresses and a single thread. See the [WebAssembly guide](wasm.md) for exports, memory layout, SIMD, and WASI services.

Both Linux hosts use SDL 3.2+ for desktop windows and audio. Install `libSDL3.so.0` for these applications and a Vulkan loader and driver for GPU rendering. See [desktop backends](desktop.md) for Wayland and X11 setup.

On Windows, main and each worker reserve the program's data stack layout. As arrays and async task pools grow, the runtime commits pages up to the next 64 KiB boundary or the end of the stack, whichever comes first. Each thread reuses those pages until it exits. Unused stacks and guard pages stay reserved.

On both Linux targets, dynamically linked executables start and join `#[thread]` workers with `pthread_create` and `pthread_join`. The loader manages the thread pointer and reserves a thread-local word for Gyr. Workers keep their guarded Gyr stacks and can call libraries that use their own thread-local storage. Static executables use Linux `clone3` or `clone` directly.

A host manifest's `MODULE_LIBS` names the libraries an image loads only when it keeps code of a module: on macOS, `std.win` brings in `objc`, Foundation, CoreFoundation, QuartzCore, and AppKit, and `os.runloop` the same without QuartzCore, as std.gpu's engine brings in its own. `hal.host.app_loop()` is a build-time constant that is true for desktop programs using `std.win`. The executor integrates AppKit’s run loop on macOS and the thread’s message queue on Windows. Windows uses `MsgWaitForMultipleObjectsEx` on the IOCP handle, which is signalled while the port holds a packet. On Linux a task awaiting a window enables an [SDL event wait alongside epoll or io_uring](desktop-os.md#displays-and-preferences). On Windows a std module's `extern` functions bind to the DLL its `#[link]` names (through `LIBS`), and std.gpu's to its engine's library.

### Cross-host execution and containers

For [Android](android.md#run-on-a-phone-or-emulator), `gyr run PROJECT --target android` selects a compatible device or boots an installed ARM64 emulator, then launches the app with `adb`. Use `gyr android devices` to see the choices and `gyr package PROJECT --target android` to keep the APK.

On a Mac, `gyr run PROJECT --target ios-sim-aarch64` uses `xcrun simctl` to install and launch a UIKit app. With [local signing and device settings](ios.md#run-on-an-iphone), `gyr run PROJECT --target ios-aarch64` uses `xcrun devicectl` to run it on a paired iPhone. Use `gyr package` for a device IPA.

For WebAssembly, `gyr run`, `gyr test`, and `gyr bench` generate a WASI entry point. On POSIX, the driver selects Wasmtime or Node.js, or you can set `GYR_WASM_RUNNER` to a [runner command](wasm.md#build-and-run).

When `--host` matches the current machine, `gyr run`, `gyr test`, `gyr bench`, and `gyr prof` execute binaries directly. For other hosts, configure `[run] container` in `gyr.toml` or set `GYR_CONTAINER` (for Linux AArch64) or `GYR_CONTAINER_AMD64` (for Linux x86-64). Pass `--wake epoll` when running Linux x86-64 binaries under QEMU user-mode emulation, which does not expose `io_uring`.

### GPU backends

Select a host shader engine with `--shader-engine msl|spirv|cpu_lanes` or `[shader] engine` in `gyr.toml`.

- On macOS and iOS, `msl` emits Metal Shading Language source, compiles it through Apple's Metal framework at `load`, and requires no Vulkan loader.
- On Android, Linux and Windows (and macOS via MoltenVK), `spirv` emits binary SPIR-V directly in `comptime` and runs through the system Vulkan loader.
- On any Tier 1, 2, or 3 target without a GPU, `cpu_lanes` lowers `compute` stages to `std.simd` or fixed-point loops so compute kernels run under `gyr test`.

## Built-in simulators

`gyr sim` includes instruction and peripheral models so embedded programs and tests run without attached hardware:

- **AVR simulator (`src/sim_avr.c`).** Cycle-accurate core with timers, GPIO, PCINT, USI, USART, sleep modes, and a micronucleus bootloader model (`--bootloader micronucleus`).
- **Cortex-M simulator (`src/sim_cm*.c`).** Armv6-M, Armv7E-M, and Armv8-M Mainline cores with FPU, NVIC, MPU, XIP cache accounting (`--xip`), and RP2040/RP2350 peripherals including dual cores, SIO, TIMER, UART0/1, I2C0/1 with FIFO interrupts and DMA, RESETS, CLOCKS, and a cycle-accurate PIO engine (`src/sim_pio.c`). An instruction the core's architecture lacks (an FPv5 `vsel` or a load-acquire on the Cortex-M4F) is UNDEFINED.
- **nRF52 models (`src/sim_nrf.c`, `src/sim_i2c_master.c`).** CLOCK and POWER (the HFXO start, GPREGRET), the NVMC (cache configuration, flash page erase and programming), TIMER, TWIM0 with EasyDMA, UART0 without EasyDMA (bit-timed on its pins, so the deferred log decodes), the GPIO ports with SENSE, LATCH, and DETECT, and GPIOTE's events (channels and PORT). A reset with GPREGRET `0x57` stops the run in the UF2 bootloader, as an RP2 part's reboot stops in BOOTSEL. A register or mode a model does not implement (GPIOTE's task mode, counter mode, the UARTE, System OFF) is an error naming it; `test/sim/nrf/` holds assembly cases for each register and refusal (`assemble.sh` rebuilds their `.hex`).
- **RV32 and ESP32 simulator (`src/sim_rv32*.c`, `src/sim_esp*.c`).** RV32I/E/M/A/C/Zb cores, PMP, Hazard3 and ESP32 interrupt controllers, ESP32-C3/C6 GPIO matrix, UART, I2C, SYSTIMER, USB-Serial-JTAG, LP core, mask ROM loading (`--rom`), and a virtual Ethernet device (`--net fd:N` or `--net tap:NAME`).

Simulator scripts (`.sim` files) drive pins, I2C devices, UART traffic, and WS2812 frame decoding, and assert outputs and cycle counts. Pass `--vcd FILE` to write pin timelines for GTKWave or PulseView, `--profile` to check runtime cycles against `gyr timing` and `gyr stack`, or `--gdb PORT` to attach GDB.

### Decoding serial frames

`gyr sim --frames` decodes the COBS and CRC-8 frames sent by `std.bytes.frame` on AVR, Cortex-M and RV32. It reads the USB-Serial-JTAG console when present, then falls back to the UART in the image's `.fmt` record. For a program without log calls, the compiler records the pin and baud when it finds exactly one UART transmitter. The flash monitor also uses this baud unless you pass `--baud`.

If the image has no UART pin, declare one decoder in the `.sim` script, for example `uart PB2 9600`. This also works for a raw image without a `.fmt` file. With multiple scripted UARTs and no pin in the image, the simulator reports an error.

Run the ATtiny85 sample for two complete frames and replay the captured bytes through the monitor.

```sh
gyr build --target attiny85 test/fmt/frames.gyr -o samples.hex
gyr sim --target attiny85 --until 38ms --frames --log samples.log --capture samples.raw samples.hex
gyr flash --dry-run --monitor --frames --port samples.raw samples.fmt
```

`--log` saves decoded lines with simulator timestamps. `--capture` saves only the bytes, so replay derives timestamps from the baud and omits pauses between writes.

## Hardware flashing and debugging

### Flashing

```sh
# Copy UF2 to a mounted RP2040 or RP2350 BOOTSEL volume
gyr flash test/hw/rp2350/blink

# Flash an RP2 board through a CMSIS-DAP v1 probe over SWD
gyr flash test/hw/rp2350/blink --programmer cmsis-dap

# Copy UF2 to a XIAO nRF52840's bootloader drive (press reset twice: XIAO-SENSE)
gyr flash test/hw/nrf52840/blink

# XIAO nRF52840 with a 128×64 SSD1306-compatible OLED at 0x3C.
# Connect SDA to D4 and SCL to D5. Double-tap RESET to mount the drive.
# A border around GYR checks all four edges, then the timer counts from 00:00:00.
gyr flash std/drivers/ssd1306/examples/xiao.gyr

# Leave D0 and D1 unconnected and double-tap reset. Both XIAO nRF52840
# variants can mount as XIAO-SENSE. Pick the command for your hardware.
# Both check pin interrupts and an I2C address NACK followed by STOP.
# The board reboots so the script can read the record from CURRENT.UF2.

# Regular XIAO nRF52840 without an onboard IMU
test/hw/nrf52840/selftest.sh -n

# XIAO nRF52840 Sense also requires a successful read of the IMU's ID
test/hw/nrf52840/selftest.sh

# Flash an ATtiny85 or ATmega328P and open the deferred log monitor
gyr flash path/to/project --programmer stk500v1 --port /dev/cu.usbmodem101 --monitor

# Flash an ESP32-C3 application image over serial
gyr flash test/hw/esp32c3/gyr_blink --programmer esp --port /dev/cu.usbmodem101
```

Pass `--dry-run` to inspect the UF2 block table, SWD sector plan, or ESP flash plan without writing to hardware. Run `gyr flash --monitor PROG.fmt` to attach only the deferred log or COBS frame decoder (`--frames`) to a serial or USB CDC port; if a USB CDC port disappears on board reset, the monitor waits and reopens it automatically.

### Debugging

`gyr debug` launches GDB or LLDB with Gyr register decoders and task inspection:

- `gyr debug --sim PROG.gyr` starts `gyr sim --gdb` and connects the debugger automatically.
- `gyr debug --probe PATH PROG.gyr` serves the GDB remote protocol over a CMSIS-DAP probe.
- `gyr debug --connect HOST:PORT PROG.gyr` attaches to an existing GDB server such as OpenOCD.
- `gyr debug --dump PROG.elf` inspects DWARF line tables, and `gyr debug --decode REG=VAL` decodes hardware register bit fields by name.
