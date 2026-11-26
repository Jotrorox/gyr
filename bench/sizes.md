# Flash sizes

Written by `UPDATE=1 bench/size.sh` with `bench/sizes.txt`; not edited by hand. CI runs
`bench/size.sh`, which fails when a number here grows without this file being
rewritten in the same commit, or when a gate program passes its line. Bytes of
flash as `mote size` counts them: the whole image (vector table, IMAGE_DEF block,
startup, clock set-up, code, flash data; on the RP2040 the 256-byte second stage
too, in the gate's rows).

## The Phase 2 gate

The concept's table of sizes ("size and speed targets the project commits to"),
its RP2350 (Cortex-M33) column: the line each program stays under. The lines are
in `bench/gates.txt`, the one place of the numbers: `test/rp2350/run.sh` and
`test/exec/full/run.sh` enforce them in the suite, and this script measures each
program here. The RP2350 is the reference part; the RP2040 is shown beside it.
The RISC-V column is the same programs on the RP2350's Hazard3 cores (Phase 3 task
50, `--target rp2350-riscv`, docs/hw.md §17), against the RISC-V lines of
`bench/gates.txt` (`test/rp2350_riscv/run.sh` enforces them); RV32E is the
CH32V003-shaped test part `rv32e` (16 registers, no M, one core, 16 KB), sizes
only, the blink the RP2040's (whose registers the part has).

| | program | ATtiny85 | RP2040 | RP2350 | RISC-V | RV32E | line | RISC-V line | measured by | enforced by |
|---|---|---:|---:|---:|---:|---:|---:|---:|---|---|
| `blink` | Blink: the LED on GPIO25 every 500 ms, flashed by copy (`test/hw/rp2350/blink`, `test/hw/rp2040/blink`) | 26 (`bench/blink.mt`; Phase 1's line, 120) | 500 | **300** | 304 | 256 | 400 | 400 | `mote size test/hw/rp2350/blink` | `test/rp2350/run.sh` |
| `echo` | UART echo with ring buffer, on the full executor, the parts' default (`test/hw/echo`; docs/hw.md §13) | — (soft UART over USI, line 400: not built) | 1076 | **900** | 824 | 812 | 900 | 824 | `mote size test/hw/echo --target rp2350` | `test/rp2350/run.sh` |
| `echo_micro` | the same echo on the micro executor (two cooperative tasks and one interrupt: the micro executor's kind of program) | — | 1008 | 856 | 816 | 812 | — | — | `mote size test/hw/echo --target rp2350 --exec micro` | — |
| `three` | 3 cooperative tasks + 2 ISRs, on the full executor (`test/exec/full/three/three.mt`) | — (line 400, micro executor) | 2412 | **2204** | 2512 | 2752 | 3072 | 3072 | `mote size --target rp2350 three.mt` in `test/exec/full/three` | `test/exec/full/run.sh` |
| `gate` | WS2812 on 2 cores, 16 LEDs: the Phase 2 gate (task 42, docs/hw.md §14), the concept's two-core example `std/drivers/ws2812/examples/two_cores.mt`: core 1 drives the strip through the ws2812 driver (PIO) from the `Spsc` core 0's animate task fills and logs each frame, core 0's console task echoes UART0; per core on the RP2350: core 0 1680, core 1 840, shared 432; on the RP2040: core 0 1692, core 1 832, shared 636; on the Hazard3 cores: core 0 1824, core 1 1022, shared 406 | — | 3160 | **2952** | 3252 | - | 4096 | 4096 | `mote size std/drivers/ws2812/examples/two_cores.mt` | `test/rp2350/run.sh`, `test/drivers/ws2812/run.sh` |
| `rehearsal` | the gate's first rehearsal `test/rp2040/gate` (one core, the micro executor, a data stack, a log) | — | 1876 | 1564 | - | - | 4096 | - | `mote size test/rp2040/gate --target rp2350` | `test/rp2350/run.sh` |
| `rehearsal_full` | the rehearsal on the full executor | — | 2176 | 1880 | - | - | 4096 | - | `mote size test/rp2040/gate --target rp2350 --exec full` | `test/rp2350/run.sh` |
| `two_cores` | the rehearsal on two cores (`test/rp2350/two_cores`, docs/cores.md §10): core 0 an animate and a console task on the full executor, core 1 driving 16 WS2812 pixels by PIO from the `Spsc` ring core 0 fills; line per core in `mote size` | — | 3040 | **2828** | - | - | 4096 | - | `mote size test/rp2350/two_cores --target rp2350` | `test/rp2350/run.sh` |

Where the Hazard3 cores' image is larger than the M33s' (one line a row):

- `blink`: no load from a literal pool: each register's address is `lui` and an offset, 4 to 8 bytes where Thumb-2 loads it in 2 from a pool word the program shares; the IMAGE_DEF carries an ENTRY_POINT item (12 bytes), which an Arm image's vector table makes unnecessary.
- `echo`: the same constants, and the trap entry, which stacks in software the registers the Cortex-M33 stacks in hardware (32 bytes against an Arm handler's none); under the concept's 900 bytes since the backend's size work (gp as the statics' base, the scratch registers in the compressed set, docs/hw.md §17).
- `echo_micro`: as `echo`.
- `three`: as `echo`; the full executor's run loop and its atomics (`amoor.w` on the word around a byte, with its shift) are larger than Thumb-2's `ldrexb`/`strexb` and literal loads.
- `gate`: as `three`, and core 1's PIO program load and the driver's pixel loop, whose register addresses are each a `lui`.

## The five bench programs against C

`bench/*.mt` (ATtiny85), `bench/rp2040/*.mt` and `bench/rp2350/*.mt` against the
same programs in C (`bench/c/`) built with avr-gcc and arm-none-eabi-gcc -Os, as
`bench/size.sh` says; the RP2040's column leaves the second stage out on both
sides. The AArch64 column (Phase 4 task 79) is the five ported to a host
(`bench/host/`: a pin a byte on stdout or a sample from stdin, no delays) as
static ELFs for Linux on AArch64, Mote's text, rodata and data against
`bench/c/host/` by clang -Os and ld.lld (.text, .rodata, .data), both with their
`_start`; the x86-64 column (task 69) the same for Linux on x86-64 (clang
`--target=x86_64-linux-gnu`); recorded, not gated. The ratio is Mote / C. The notes on what makes
each difference are in `bench/sizes.txt`.

| program | ATtiny85 | avr-gcc | ratio | RP2040 | arm-gcc | ratio | RP2350 | m33-gcc | ratio | RV32 | rv-gcc | ratio | no C | rv-gcc | ratio | no Zb | rv-gcc | ratio | RV32E | rv-gcc | ratio | AArch64 | clang | ratio | x86-64 | clang | ratio |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| blink | 26 | 80 | 0.33 | 244 | 300 | 0.81 | 300 | 276 | 1.09 | 248 | 264 | 0.94 | 352 | 352 | 1.00 | 252 | 266 | 0.95 | 256 | 270 | 0.95 | 210 | 108 | 1.94 | 226 | 80 | 2.83 |
| counter | 30 | 80 | 0.38 | 256 | 332 | 0.77 | 300 | 296 | 1.01 | 260 | 274 | 0.95 | 384 | 376 | 1.02 | 264 | 276 | 0.96 | 268 | 280 | 0.96 | 168 | 96 | 1.75 | 175 | 67 | 2.61 |
| uart | 114 | 162 | 0.70 | 366 | 442 | 0.83 | 418 | 394 | 1.06 | 398 | 438 | 0.91 | 574 | 598 | 0.96 | 398 | 442 | 0.90 | 418 | 434 | 0.96 | 384 | 207 | 1.86 | 373 | 163 | 2.29 |
| checksum | 76 | 120 | 0.63 | 304 | 384 | 0.79 | 352 | 340 | 1.04 | 348 | 324 | 1.07 | 456 | 432 | 1.06 | 348 | 328 | 1.06 | 356 | 332 | 1.07 | 128 | 24 | 5.33 | 143 | 18 | 7.94 |
| debounce | 34 | 90 | 0.38 | 292 | 356 | 0.82 | 344 | 308 | 1.12 | 304 | 312 | 0.97 | 440 | 428 | 1.03 | 308 | 314 | 0.98 | 312 | 318 | 0.98 | 506 | 336 | 1.51 | 512 | 282 | 1.82 |

## The ESP32-C3

Phase 3 task 56: the gate's kinds of program compiled for the ESP32-C3 (RV32IMC,
its interrupt matrix, the flash data in the cache's data window), from
`test/esp/sim/`, where each runs in the simulator. Flash is `mote size`'s figure;
the application image (`mote build -o X.bin`, docs/esp.md §12) adds its headers
and the padding segment that puts the code on the 64 KB page after the data's.
The beacon (Phase 3 task 61, docs/beacon.md) is gated: its column is Mote's
bytes beside the BLE blob, `mote size`'s `mote code` line (docs/link.md §8.1),
held to `bench/gates.txt`'s `c3_beacon` line; the others are recorded.

| | program | ESP32-C3 | application image | measured by |
|---|---|---:|---:|---|
| `c3_blink` | Blink: the SuperMini's LED (GPIO8) every 500 ms on the executor | 1368 | 66976 | `mote size --target esp32c3 blink.mt` |
| `c3_echo` | UART echo with ring buffer, the receiver asleep on its interrupt | 1112 | 66720 | `mote size --target esp32c3 echo.mt` |
| `c3_sensor` | log_temp: the SHT40 driver on I2C0, the log on the USB-Serial-JTAG console | 1988 | 67600 | `mote size --target esp32c3 sht40.mt` |
| `c3_tasks` | 3 cooperative tasks + 2 ISRs on the full executor | 3433 | 69040 | `mote size --target esp32c3 --exec full three.mt` |
| `c3_beacon` | The BLE beacon (Phase 3 gate): the SHT40, a Sample advertised over Espressif's controller and COBS-framed on the console; Mote's bytes beside the blob | 12666 | 397424 | `mote size` of `test/hw/esp32c3/beacon`, its `mote code` line |

The beacon's 12666 bytes are 7266 of the program (the executor, drivers.ble,
the SHT40 driver, the I2C and console HAL, std.bytes, the startup and runtime)
and 5400 of the modules that bind the blob (the blob OS layer, the controller's
binding and its generated `c.esp_ble`); the blob itself, Espressif's archives
and the layer's C half, is on `mote size`'s `linked C objects` line, about
320 KB. doc.pdf's line for the beacon is 6 KB beside the blob: not met
(docs/beacon.md §3 says where the bytes go).

## The web-server gate

Phase 3 task 64 (docs/wifi.md §8): the concept's web server on the ESP32-C3,
`test/hw/esp32c3/web/web.mt`, joined to a WPA2-PSK network by `wifi.join` and
serving 64 connections over Mote's own TCP/IP on the Wi-Fi driver's frames. The
columns are `mote size`'s lines: the Mote code (`mote code`, the image less the
linked C objects), the stack's RAM at 64 connections (`net`), the blob's flash
(`linked C objects`: Espressif's archives and the layer's C halves) and its
heap (`blob heap`); the whole image's flash beside
them. The plan's line is 12 KB of Mote code; it is not met (docs/wifi.md §8), and
`bench/gates.txt`'s `http` line holds the number, which only tightens.

| | program | Mote code | line | stack's RAM | blob | blob heap | flash | measured by |
|---|---|---:|---:|---:|---:|---:|---:|---|
| `http` | the web server: 64 connections, / from flash, /temp the SHT40 as JSON, keep-alive, the 10 s timeout | 68098 | 12288 (not met) | 79137 | 378126 | 98304 | 453580 | `mote size web.mt` in `test/hw/esp32c3/web` |

## The hosts

Phase 4 (docs/host.md §10): `bench/host/hello.mt`, hello, world through the
manifest's `sys_write`, as each host's executable. The image is `mote size`'s
figure, the file `wc -c` of what `mote build` writes; they agree. The lines are
`bench/gates.txt`'s: a static ELF at most 1 KB (task 70: one `PT_LOAD` and
`PT_GNU_STACK`, no section headers), a Mach-O at most 20 KB (task 81: the floor
of 16 KB pages, `__TEXT` one page, `__LINKEDIT` with the binds and the ad hoc
signature of task 82).

| | program | image | file | line | measured by |
|---|---|---:|---:|---:|---|
| `host_linux_aarch64` | hello as a static ELF for Linux on AArch64 | 381 | 381 | 1024 | `mote size --host linux-aarch64 bench/host/hello.mt` |
| `host_linux_x86_64` | hello as a static ELF for Linux on x86-64 | 384 | 384 | 1024 | `mote size --host linux-x86_64 bench/host/hello.mt` |
| `host_macos_aarch64` | hello as a Mach-O for macOS on Apple silicon, signed ad hoc | 16768 | 16768 | 20480 | `mote size --host macos-aarch64 bench/host/hello.mt` |

The bridge (Phase 4 task 80, docs/hal_linux.md §7): the SHT40 driver,
unchanged, over the hosted HAL's I2C (`hal.linux.i2c`), as a static ELF for
Linux on AArch64. `test/hal_linux/run.sh` runs it against i2c-stub, the
kernel's simulated SMBus device, in the podman machine's VM (or on an arm64
runner that loads modules). Deferred until a board arrives: the line that
reads a real SHT40 on a Raspberry Pi 5's I2C (`/dev/i2c-1`, through
I2C_RDWR, which i2c-stub cannot take), after which `raspberrypi5` joins
`tested_on` in `std/drivers/sht40/mote.toml`.

| | program | image | tested on | deferred | measured by |
|---|---|---:|---|---|---|
| `host_bridge` | the SHT40 driver over `hal.linux.i2c` (`test/hal_linux/sht40.mt`) | 12288 | i2c-stub (Linux 7.2, aarch64, VM) | a real SHT40 on a Raspberry Pi 5; `raspberrypi5` in `tested_on` | `mote size --host linux-aarch64 test/hal_linux/sht40.mt` |
