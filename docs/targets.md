# Targets, backends, and simulators

Gyr compiles directly to machine code and executable images using five native C11 backends. Target manifests are stored under `std/hal/devices/` and `std/hal/hosts/`.

## Native code generators

| Backend | Source files | Instruction sets | Output image formats |
|---|---|---|---|
| AVR | `src/avr*.c` | AVR25 (ATtiny85), AVR5 (ATmega328P) | Intel HEX, ELF32 with DWARF |
| Thumb-2 | `src/thumb*.c` | Armv6-M (Cortex-M0+), Armv8-M Mainline with FPU (Cortex-M33) | UF2 (with RP2040 boot2 or RP2350 `IMAGE_DEF`), Intel HEX, raw `.bin`, ELF32 with DWARF |
| RV32 | `src/rv32*.c` | RV32I/E with M, A, C, Zba, Zbb, Zbs as listed by the manifest | UF2 (RP2350 Hazard3), ESP32 `.bin`, Intel HEX, raw `.bin`, ELF32 with DWARF |
| AArch64 | `src/a64*.c` | AArch64 with NEON and dotprod | ELF64 (static or dynamic, DWARF 5), ad hoc signed Mach-O 64 (dSYM DWARF 5), `.o`/`.a`/`.so`/`.dylib` |
| x86-64 | `src/x64*.c` | x86-64 with SSE2, SSE4.2, AVX2 | ELF64 (static or dynamic, DWARF 5), PE32+ `.exe` and `.dll` (with `.pdata` and DWARF 5), `.o`/`.a`/`.so` |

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
| `macos-aarch64` | Ad hoc signed Mach-O 64 | `libSystem` | `kqueue` | `msl` (Metal; optional `spirv` via MoltenVK) |
| `windows-x86_64` | PE32+ with `.pdata` | `kernel32`, `ntdll`, `ws2_32` | IOCP | `cpu_lanes` |

### Cross-host execution and containers

When `--host` matches the current machine, `gyr run`, `gyr test`, `gyr bench`, and `gyr prof` execute binaries directly. For other hosts, configure `[run] container` in `gyr.toml` or set `GYR_CONTAINER` (for Linux AArch64) or `GYR_CONTAINER_AMD64` (for Linux x86-64). Pass `--wake epoll` when running Linux x86-64 binaries under QEMU user-mode emulation, which does not expose `io_uring`.

### GPU backends

Select a host shader engine with `--shader-engine msl|spirv|cpu_lanes` or `[shader] engine` in `gyr.toml`.

- On macOS, `msl` emits Metal Shading Language source, compiles it through Apple's Metal framework at `load`, and requires no Vulkan loader.
- On Linux (and macOS via MoltenVK), `spirv` emits binary SPIR-V directly in `comptime` and runs through the system Vulkan loader.
- On any Tier 1, 2, or 3 target without a GPU, `cpu_lanes` lowers `compute` stages to `std.simd` or fixed-point loops so compute kernels run under `gyr test`.

## Built-in simulators

`gyr sim` includes instruction and peripheral models so embedded programs and tests run without attached hardware:

- **AVR simulator (`src/sim_avr.c`).** Cycle-accurate core with timers, GPIO, PCINT, USI, USART, sleep modes, and a micronucleus bootloader model (`--bootloader micronucleus`).
- **Cortex-M simulator (`src/sim_cm*.c`).** Armv6-M and Armv8-M Mainline cores with FPU, NVIC, MPU, XIP cache accounting (`--xip`), and RP2040/RP2350 peripherals including dual cores, SIO, TIMER, UART0/1, RESETS, CLOCKS, and a cycle-accurate PIO engine (`src/sim_pio.c`).
- **RV32 and ESP32 simulator (`src/sim_rv32*.c`, `src/sim_esp*.c`).** RV32I/E/M/A/C/Zb cores, PMP, Hazard3 and ESP32 interrupt controllers, ESP32-C3/C6 GPIO matrix, UART, I2C, SYSTIMER, USB-Serial-JTAG, LP core, mask ROM loading (`--rom`), and a virtual Ethernet device (`--net fd:N` or `--net tap:NAME`).

Simulator scripts (`.sim` files) drive pins, I2C devices, UART traffic, and WS2812 frame decoding, and assert outputs and cycle counts. Pass `--vcd FILE` to write pin timelines for GTKWave or PulseView, `--profile` to check runtime cycles against `gyr timing` and `gyr stack`, or `--gdb PORT` to attach GDB.

## Hardware flashing and debugging

### Flashing

```sh
# Copy UF2 to a mounted RP2040 or RP2350 BOOTSEL volume
gyr flash test/hw/rp2350/blink

# Flash an RP2 board through a CMSIS-DAP v1 probe over SWD
gyr flash test/hw/rp2350/blink --programmer cmsis-dap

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
