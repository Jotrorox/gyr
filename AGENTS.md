# Working in the Gyr tree

For anyone, human or agent, writing code here. The language is described
in the concept document; the Phase 1 implementation plan says what gets
built and in what order, and what "done" means for each task. This file
is the short version of the rules both of them set.

## Commands

| what | command |
|---|---|
| build `build/gyr` (`-O2`, asserts on), the unit tests and `tools/` (meson.build; `-Ddecoder=c`: the log decoder in C) | `meson setup build && meson compile -C build` |
| debug build with ASan + UBSan (and GYR_DEBUG: the IR verifier after every stage) | `meson setup build-debug --buildtype=debug -Db_sanitize=address,undefined && meson compile -C build-debug` |
| the whole suite on a build directory meson built / install `bin/gyr` and `share/gyr/std` | `meson test -C build`, `meson install -C build` |
| the whole suite (builds into `build-sh/`) | `./test/run.sh` |
| the suite under the sanitizers | `DEBUG=1 OUT=build-sh-debug ./test/run.sh` |
| golden cases under one path | `./test/run.sh test/roots` |
| the IR of a program, verified | `build/gyr ir --verify FILE` |
| what each whole-program pass did | `build/gyr ir -v FILE` (`--after reach`, `mono`, …, `flatten`, `async`, `inline`, `vectorize`; `--after speed`: a host's `opt = "speed"` passes too) |
| why a function is kept / which checks remain / every trap site and `.block()` | `build/gyr size --why FN FILE`, `build/gyr size --checks FILE`, `build/gyr size --traps FILE` |
| the state size and slots of every task | `build/gyr size --tasks FILE` |
| each task's events, as the two-waiters check sees them | `build/gyr size --events FILE` (`--strict-events` on any command: a wait the check cannot follow is an error, not a warning) |
| pick the executor of `async fn main` (else `[std] exec` in gyr.toml, else the part's default), and of core N's block (else `[core.N] exec`, else the image's) | `--exec full\|micro`, `--exec N=full\|micro` on any command |
| the priority executors' Done lines on the RP2040 and the RP2350: a high task's cycles after each edge under a spinning task (≤ 350), none without the attribute, the three-level stack against the watermark, the cost of one high task, stack and profiles locked | `test/exec/prio/run.sh build/gyr .` (`UPDATE=1` rewrites `test/exec/prio/expected/`) |
| the full executor's Done lines on each part of its TARGETS (the RP2040 and the RP2350): 3 tasks + 2 ISRs ≤ 3 KB, idle > 99 % asleep, the storm, the server and select, profiled, with --tasks, --events, stack and timing locked | `test/exec/full/run.sh build/gyr .` (`UPDATE=1` rewrites `test/exec/full/expected/`) |
| the simulator's network device (docs/sim_net.md): std.net on the ESP32-C3 (and briefly on the RP2350's Hazard3 cores) against test/net/netclient.c over a socket pair in lockstep (its DHCP server, four pings, a TCP echo over 32 connections at once, 60 s of malformed frames with no trap and the write hook silent, a ping and a connection after), the RAM at 16 connections ≤ 30 KB / the same over a Linux TAP interface (CI's `net-tap`; skips elsewhere) / a program with a host | `sh test/net/host/run.sh build/gyr .` (`UPDATE=1` rewrites `test/net/host/expected/`), `sh test/net/host/run.sh build/gyr . tap`, `build/gyr sim PROG.gyr --target esp32c3 --net fd:N\|tap:NAME` |
| std.net, Gyr's own TCP/IP stack (docs/net.md): its tests against the mock device (ARP, IPv4, ICMP, UDP, TCP's state table and timers, DHCP) / its RAM at 16 connections ≤ 30 KB as `gyr size`'s `net` line prints it, the echo server over the loopback device and a lossy one on the executor, 5244 malformed frames with no trap and the write hook silent, the stack's code against its budget | `build/gyr test std/net`, `sh test/net/run.sh build/gyr .` (`UPDATE=1` rewrites `test/net/expected/`), `build/gyr size --driver std/net` |
| each data stack (proven or checked), its share of `[memory] data` and its growing arrays | `build/gyr size --stacks FILE` |
| every data-stack program on the ATmega328P, the RP2040 and the RP2350, write hook on | `test/stacks/run.sh build/gyr .` |
| data stacks as reserved address space on the AArch64 hosts (docs/host.md §13.1, task 73): every test/stacks program natively (linux-aarch64 in `GYR_CONTAINER`, linux-x86_64 natively or in `GYR_CONTAINER_AMD64`, task 69), plain and `--check-roots` / a stack grown to 100 MiB resident as that and no more (`VmRSS` of `/proc/self/status`, `ru_maxrss` on macOS), growth past a reservation trapped naming the stack, `gyr test --host`'s high-water mark (`.gyr/stacks/last.txt`) in `gyr size --stacks` | `sh test/stacks/host.sh build/gyr .`, `sh test/host/reserve/run.sh build/gyr .` (`UPDATE=1` rewrites `over/*.expected`, `hwm/*.expected`) |
| test/rp2040's programs on the RP2350 with their scripts, the gate built and booted through its IMAGE_DEF, and the gate's numbers (blink ≤ 400 B, echo ≤ 900 B, gate ≤ 4 KB, and ≤ 4 KB on the full executor on both parts); the corpora on the RP2350; blink on a real Pico 2 (hardware) | `sh test/rp2350/run.sh build/gyr .`, `sh test/thumb_corpus.sh build/gyr . rp2350`, `sh test/cm_corpus.sh build/gyr . rp2350`, `test/hw/rp2350/blink.sh` |
| the RP2350 in RISC-V mode (docs/hw.md §17): test/rp2040's programs on its Hazard3 cores, the gate's four programs against bench/gates.txt's `rv_` lines and the rv32e's sizes (`test/rp2350_riscv/sizes.txt`), the two-core gate booted from its UF2 file on both Hazard3 cores with its frames checked, the three tasks profiled; blink by copy on a Pico 2 in RISC-V mode (hardware) | `sh test/rp2350_riscv/run.sh build/gyr .` (`UPDATE=1` rewrites `sizes.txt` and `test/hw/rp2350-riscv/ws2812.vcd.txt`), `test/hw/rp2350-riscv/blink.sh`, `test/hw/pico.sh rp2350-riscv` |
| every variable-mode enum program (`Shape..`) on the ATmega328P, the RP2040 and the RP2350, write hook on | `test/enums/run.sh build/gyr .` |
| `[security] mpu = "guard"` (docs/security.md): the region table and the MPU's registers (the PMP's entries on a RISC-V part) / the guards' goldens on the RP2350 (overflows of the main, core-1 and data stacks, a write to flash, a jump into RAM, a C call with a lying stack bound) and on the RV32 test parts (`test/security/rv32/`, `rv32noa/`, §10) / the no-guard builds against the old compiler's hashes and the guards' bytes (`UPDATE=1` rewrites `test/security/bytes.txt`) / the board's self-test (hardware) | `build/gyr size --mpu FILE`, `./test/run.sh test/security`, `sh test/security/run.sh build/gyr .`, `test/hw/selftest.sh -P rp2350 guard` |
| the Phase 2 gate's rehearsal: an RP2040 project with a data stack, a PIO `program`, the executor and a log, built as `gate.uf2`, booted through its second stage, flashed by copy `--dry-run`, its analyses locked (`UPDATE=1` rewrites them) | `sh test/rp2040/gate.sh build/gyr .` |
| the Phase 2 gate (docs/hw.md §14): the ws2812 driver's two-core example `std/drivers/ws2812/examples/two_cores.gyr` ≤ 4 KB on both parts with a line per core, booted from its UF2 file, its frames by the decoder and `vcd.awk` (`test/hw/PART/ws2812.vcd.txt`, `UPDATE=1`), the echo, the frame log (on the RP2350 its first records those of the committed ten minutes); the same with an async core 1 (`test/drivers/ws2812/async/`: core 1 asleep ≥ 90 %); the cpu engine's and PIO's timelines compared; the IR of both builds; `check_ws2812.sh` on the committed logs / the frame log of a board (ten minutes, the strip looked at; `--dry-run`: a fake drive and the simulator's log) / a frame log checked: numbers in order, the period's window, ten minutes / the simulator's ten minutes (hours: not in the suite) | `sh test/drivers/ws2812/run.sh build/gyr .`, `test/hw/ws2812.sh [--dry-run] [-P PART] [-p PORT] [-d]`, `test/hw/check_ws2812.sh [-P PART] [-m SECONDS] LOG`, `sh test/hw/ws2812.sh --dry-run -T 601 -l test/hw/rp2350/ws2812.sim.log` |
| build an Intel HEX image and print the one-line bar of flash, RAM and stack (and with `--debug` the write hook's side table; `--sim`: an image for the simulator, whose `fn main` may return) | `build/gyr build FILE --target attiny85 [-o OUT.hex] [--debug] [--sim]` |
| the image as a listing (avr-objdump syntax, frames, loops, IR blocks) | `build/gyr build FILE --target attiny85 --asm [--debug]` |
| the per-function and per-static byte table | `build/gyr size FILE --target attiny85` (`-v`: the backend's report) |
| build a program and run it on the simulator (a script's `ws2812 PIN` decodes WS2812 frames and checks their timing, `expect ws2812 PIN frame K "RRGGBB …"`) | `build/gyr sim PROG.gyr [SCRIPT.sim] [--until 50ms] [--vcd FILE]` |
| the same for a Cortex-M part (the Thumb backend, docs/thumb.md): a UF2 file for a part flashed by copy (`NAME.uf2`; the RP2040's second stage first), Intel HEX for `-o X.hex`, a raw binary for `-o X.bin`; the listing in arm-none-eabi-objdump syntax; the table; build and run on the Cortex-M simulator | `build/gyr build FILE --target rp2040 [-o OUT.uf2\|OUT.hex\|OUT.bin] [--asm] [--debug] [--sim]`, `build/gyr size FILE --target rp2040 [-v]`, `build/gyr sim PROG.gyr --target rp2040 [SCRIPT.sim]` |
| flash an RP2040 by copy (docs/flash.md §9): build `NAME.uf2`, find the BOOTSEL drive (`/Volumes`, `/media/USER`, `/run/media/USER`, or `--drive`/`GYR_DRIVE`), check its `INFO_UF2.TXT`, copy, wait for it to go; a prebuilt `.uf2` as it is; `--dry-run` prints the UF2 block table read back / run a `.uf2` through the boot ROM's start and the second stage / blink on a real Pico (hardware) | `build/gyr flash PROG.gyr\|DIR\|PROG.uf2 [--drive PATH] [--dry-run] [--monitor]`, `build/gyr sim PROG.uf2 [SCRIPT.sim]`, `test/hw/rp2040/blink.sh` |
| the same without a board: the UF2 file read back and booted through the second stage, the copy to a fake BOOTSEL drive and its refusals, both parts' blink.sh on a fake drive / gdb at a source line of the gate on a real Pico 2 through OpenOCD or `gyr debug --gdb` (hardware) | `sh test/uf2.sh build/gyr .`, `test/hw/rp2350/gdb.sh [-p rp2040] [-t HOST:PORT]` |
| run an image on the simulator (at the clock of its record, `PROG.fmt` beside it) | `build/gyr sim PROG.hex [SCRIPT.sim] [--until 50ms] [--vcd FILE]` |
| run it behind the model of the micronucleus bootloader (the default for a micronucleus project or record) or from reset; write the decoded log as the monitor prints it | `build/gyr sim PROJECT_DIR [--bootloader none\|micronucleus] [--log FILE]` |
| write a program to the part (STK500v1 to an Arduino running ArduinoISP, to a bootloader such as the Uno's optiboot with `--programmer arduino`, or micronucleus through avrdude: `[flash]` in gyr.toml) and then decode its deferred log; `--dry-run` writes nothing | `build/gyr flash PROG.gyr\|PROJECT_DIR [--port PATH] [--programmer P] [--dry-run] [--monitor]` (port: `--port` or `GYR_PORT`; avrdude: `PATH` or `AVRDUDE`) |
| decode the deferred log from a serial port, a FIFO or a capture | `build/gyr flash --monitor PROG.fmt --port PATH [--baud N] [--until 10min]` |
| flash an RP2 part through a CMSIS-DAP v1 probe over SWD (docs/flash.md §10: the probe found in `/sys/class/hidraw` on Linux, else `--probe`/`GYR_PROBE`; the part checked, the boot ROM's flash functions called, only the sectors that differ written, read back, reset); `--dry-run` prints the plan; with nothing named, a probe is used when the BOOTSEL drive is not there | `build/gyr flash PROG.gyr\|DIR\|PROG.uf2 --programmer cmsis-dap [--probe PATH] [--dry-run] [--monitor]` (`GYR_SYSFS`, `GYR_DEV`, `GYR_DAP_TIMEOUT_MS`, `GYR_DAP_TRACE=1`: a line per command) |
| the monitor over USB CDC (docs/flash.md §11): with no `--port`, the probe's UART bridge or the only `ttyACM*`/`cu.usbmodem*`; a port that goes away is waited for and reopened | `build/gyr flash --monitor PROG.fmt [--port PATH]` (`GYR_MONITOR_WAIT_MS`) |
| gyr flash, gyr debug's probe server and the CDC monitor against the fake probe and part (docs/flash.md §10.9, §11.4): both parts, read back, the wrong part, faults, the CDC port that goes away | `test/dap.sh build/gyr . build-sh` (`build-sh` holds `test_dap` and `test_rsp`) |
| a program's log table (what `gyr build` writes beside the image as `PROG.fmt`) | `build/gyr check --logs FILE` |
| each `program` block's header and the sequence AST std.program's parser makes of its body, with cycle costs (with an engine, `--target rp2040`: its PIO words, configuration registers and place) | `build/gyr check --programs FILE [--target rp2040]` |
| each `shader` block (docs/shader.md): its bindings and their places, its gpu structs at their std430 offsets, its varyings and the typed lane AST std.shader's parser makes of each stage (with an engine, `--host`/`--target`: the Gyr source the engine makes) / the CPU-lanes engine's kernels per stage, their bytes, instructions, checks and bytes a lane moves | `build/gyr check --shaders FILE`, `build/gyr size --shader NAME FILE` |
| the CPU-lanes engine's Done lines (docs/shader.md §12): the particle step under `gyr test` with no GPU bit for bit against its scalar reference and the lowering of each part of Lane Gyr, on each host that runs here (macos-aarch64, linux-aarch64 natively or in `GYR_CONTAINER`, linux-x86_64 natively or in `GYR_CONTAINER_AMD64`), and the particle step over q<8,8> lanes on the RP2350 in the simulator (`UPDATE=1` rewrites `test/shader/expected/`) | `sh test/shader/run.sh build/gyr .` |
| the Vulkan engine's SPIR-V of a shader (docs/gpu.md §4): each stage's module as spirv-dis --raw-id writes it, its words and checksum, then the handle's source / the five test shaders' modules (and `ints.gyr`, `features.gyr`) against spirv-val's results (`test/spirv/fixtures.txt`) / those results made again with spirv-tools (not in the suite) | `build/gyr check --shaders --host macos-aarch64 --shader-engine spirv FILE` (or `--host linux-aarch64`), `sh test/spirv/run.sh build/gyr .`, `sh test/spirv/fixture.sh build/gyr .` |
| every Lane Gyr construct, intrinsic, binding, stage and handle operation at run time, off the screen (docs/gpu.md §10.9): `test/gpu/lanes` on cpu_lanes (natively, linux-aarch64 in `GYR_CONTAINER`, linux-x86_64 in `GYR_CONTAINER_AMD64`), msl and spirv (MoltenVK) held to the CPU-lanes engine's lines (exact, or the tolerance a line names); `test/gpu/draw` into textures read back on msl and spirv (every topology, blend, depth, varyings, sampling, storage textures, submit, a draw with nowhere to draw); `test/gpu/layer`, the window path with no window (a CAMetalLayer in none on msl, a headless surface on spirv: capture, present, an empty frame, a resize on msl) (`UPDATE=1` rewrites `test/gpu/expected/`) | `sh test/gpu/run.sh build/gyr .` |
| the Metal engine's MSL of a shader (docs/gpu.md §10.2): the source the OS compiles at load, its lines, bytes and checksum, then the handle's source / the five test shaders' sources (and `ints.gyr`, `features.gyr`) against the OS's compiler's results (`test/msl/fixtures.txt`), and the Metal and Vulkan images' needed libraries / those results made again on a Mac (`test/msl/mslc.m`, the system's compiler; not in the suite) | `build/gyr check --shaders --host macos-aarch64 FILE`, `sh test/msl/run.sh build/gyr .`, `sh test/msl/fixture.sh build/gyr .` |
| a host's shader engine (docs/shader.md §11.1): the first of its manifest's GPU (macOS: msl, then spirv; Linux: spirv), else gyr.toml's `[shader] engine`, else this; std.gpu's backend (`gpu.backend`) and its libraries follow it | `--shader-engine msl\|spirv\|cpu_lanes` on any command |
| an extern function bound to another C symbol (docs/cabi.md §4.1): `#[link_name("objc_msgSend")]`; structs of floats by value (HFAs) in v registers for a C call on AArch64 (§4.2) / against a C library built by the system's compiler (`test/hw/host/hfa`, in `test/hw/host/run.sh`) | `#[link_name("sym")]` on an `extern "C"` fn or block, `sh test/hw/host/run.sh build/gyr .` |
| std.gpu over Vulkan or Metal (docs/gpu.md §5, §10): a host program on the GPU through the engine's backend (Metal on the Mac by default, Vulkan through the system's loader with `[shader] engine = "spirv"`; the backend loads its own libraries), `gpu.open(&window)` (a `Surface`: Vulkan's extensions and surface, or Metal's `CAMetalLayer`) or `gpu.open_compute()`, buffers, textures, `present`/`submit` awaiting the frame's fence / each frame's GPU time per stage from its timestamp queries, the frame rate, the frame log / the particle gate (docs/gpu.md §9): the step on the GPU bit for bit against the CPU, the demo's frame drawn, `gyr prof --gpu` at 60 fps or more, on each engine of the host (a Mac: Metal, whose images load no Vulkan library and whose demo runs with the Vulkan loader hidden, and MoltenVK; `ENGINES=msl` for one), the integer rules on the GPU against plain Gyr (a window on the desktop; on Linux SDL3's offscreen driver; `UPDATE=1` rewrites `test/hw/gpu/HOST.frames.log` (Vulkan), `HOST-metal.frames.log` and their `.report.txt`, `LABEL=lavapipe` names a software driver's) | `build/gyr run DIR`, `build/gyr prof --gpu FILE\|DIR [--until 20s] [-o LOG] [-- ARGS…]`, `sh test/hw/gpu/run.sh build/gyr . [SECONDS]` |
| a program's engine and slots (and its Image as a flash constant) / the PIO dumps against `pio_disasm` | `build/gyr size FILE --target rp2040`, `build-sh/test_sim_pio test/sim/pio/pio.txt test/program/pio/*.expected` |
| a project's `[deps]` as resolved (path, git tag/rev and commit, cache hit or fetch); refuse a dependency `gyr.lock` does not record (any command that loads a project; the cache: `$GYR_HOME/deps`, default `~/.gyr`; git: `GIT` or `PATH`) | `build/gyr check --deps FILE`, `build/gyr build --locked FILE` |
| git dependencies against repositories the script makes (skipped without git) | `test/deps.sh build/gyr .` |
| check a heartbeat log (the monitor's, or the simulator's `--log`): period within the RC tolerance, ten presses, ten minutes | `test/hw/check_heartbeat.sh LOG` |
| Phase 2 task 43 on a board: flash and verify through a CMSIS-DAP v1 probe on Linux, the wrong part refused, `--monitor` over the probe's CDC port, gdb through `gyr debug --gdb` (wiring, firmware, udev: `test/hw/README.md`) | `test/hw/rp2350/probe.sh [-p rp2040] [-P /dev/hidrawN]` |
| check a log_temp log (the SHT40 driver's example; the AHT20's with `-p 2.082`): ten readings, plausible temperatures, the period | `test/hw/check_temp.sh LOG` |
| a driver's own bytes in its examples against its `[size]` budget (exit 1 over; AVR and Cortex-M parts, `[examples]` per part) | `build/gyr size --driver sht40`, `build/gyr size --driver ws2812` (or a package directory; `--target PART`) |
| time the probe on a Digispark through USB alone (the hardware steps: `test/hw/README.md`) | `test/hw/usb_period.sh [-T 60]` |
| the Picos' gate, every step for one board (sizes, blink by copy, the UART echo over a serial port, with `-w PORT` the WS2812 gate; `--dry-run`: a fake drive and a fake board on a pty) / the echo alone / check an echo log (the board's, or the simulator's from `echo_host vcd`): byte for byte, latency, pace / the same without a board, in the suite (docs/hw.md §13) | `test/hw/pico.sh [--dry-run] [-w PORT] rp2040\|rp2350`, `test/hw/echo.sh [-P PART] [-p PORT]`, `test/hw/check_echo.sh LOG`, `sh test/hw_pico.sh build/gyr .` |
| the self-tests a board runs on USB alone (docs/hw.md §15): each checks itself and reboots into BOOTSEL at its time; a failed check n blinks n on GPIO25 and comes back at 20 + n s, a hang, fault or trap after check n at 8 + n s (the watchdog, RP2350); on a board, the drive's return timed per test against the baseline and read so, `test/hw/PART/selftest.board.log` appended (`-f`: the tests that stop on purpose too, last; tests.txt also has fpu's and accel's parts and `bootrom`) / without a board: each test on the RP2040 too and `selftest.sh --dry-run` on a fake drive and the simulator | `test/hw/selftest.sh [-P rp2350\|rp2040] [-f] [-t SECONDS] [TEST…]`, `sh test/hw/selftest/run.sh build/gyr .` |
| every instruction it executes / its disassembly | `build/gyr sim PROG.hex --trace`, `build/gyr sim --disasm PROG.hex` |
| the worst-case stack of main and each ISR, and the path to it | `build/gyr stack FILE --target attiny85` (or `--target rp2040`: exception frames, priority levels) |
| the cycles of every function (exact, best..worst or unbounded), ISR budgets | `build/gyr timing [FN] FILE --target attiny85` (`--strict-timing`: over budget is an error; `--target rp2040`: exact for code in SRAM (`#[ram]`), "bounded (XIP miss cost N)" from flash, and `--strict-timing` refuses a budget on an ISR not wholly in SRAM; then each loaded cpu-engine program's cycle contract, counted again) |
| time every call in the simulator, checked against `gyr timing` and `gyr stack` | `build/gyr sim PROG.gyr --profile` (`--target rp2040` too; with the XIP cache's misses against the bound, `--xip` prints the count) |
| Phase 1's simulator cases on the Cortex-M simulator with the AVR's expectations, the AVR-specific ones counted by reason | `sh test/cm_corpus.sh build/gyr .` |
| reassemble the simulator test programs (needs avr-binutils; not in the suite) | `test/sim/assemble.sh` |
| run an image on the Cortex-M simulator (a `.machine` record: memory map, cores, NVIC, peripherals; `--trace`, `--disasm`, `--vcd`, scripts as for the AVR) / print the machine / reassemble its test programs (needs arm-none-eabi; not in the suite) | `build/gyr sim PROG.hex\|PROG.bin --machine FILE [SCRIPT.sim]`, `build/gyr sim --machine FILE --manifest`, `test/sim/cm/assemble.sh` |
| run an image on the RP2040's models, the machine from its manifest (the core starts on the ring oscillator; SIO, TIMER, UART0/1, RESETS, CLOCKS/XOSC/PLL, IO bank, pads, PIO0/1) / print that machine / reassemble its test programs (arm-none-eabi; not in the suite) | `build/gyr sim PROG.hex --target rp2040 [SCRIPT.sim]`, `build/gyr sim --target rp2040 --manifest`, `test/sim/rp2/assemble.sh` |
| run an image on RV32 cores (docs/sim_rv32.md: a `.machine` record with `arch rv32 [e] [no_a] [zb]`, `irqc none\|xh3irq\|c3`, `timing hazard3\|c3`, or `core N rv32 …` beside an Arm core; `--trace`, `--disasm` as llvm-objdump prints, `--vcd`, scripts and the write hook as for Cortex-M) / its single-instruction table and the mixed Hazard3 + Cortex-M33 test / reassemble its test programs and compare `--disasm` with llvm-objdump (Homebrew LLVM and lld; not in the suite) | `build/gyr sim PROG.hex\|PROG.bin --machine test/sim/rv32/hazard3.machine [SCRIPT.sim]`, `build-sh/test_sim_rv32 test/sim/rv32/isa.txt`, `test/sim/rv32/assemble.sh` |
| build and run for a RISC-V part (docs/rv32.md: the RV32 backend, RV32I/E with M, A, C, Zba/Zbb/Zbs as the manifest lists them; the test parts `rv32full`, `rv32noa`, `rv32e` of docs/manifest.md §24.4) / the corpus on a test part: every program built and run with the write hook, `--profile` and `--xip`, exclusions by reason, then cm_corpus / the compressed-form table / the listing against llvm-objdump (skipped without LLVM) | `build/gyr build FILE --target rv32full [--asm] [-o OUT.hex\|OUT.bin]`, `build/gyr sim PROG.gyr --target rv32full [--profile]`, `gyr stack`/`timing`/`size` likewise; `sh test/rv_corpus.sh build/gyr . full\|noa\|e`, `build-sh/test_rv32`, `sh test/rv32/objdump.sh build/gyr .` |
| run an image on the ESP32-C3's machine or the ESP32-C6's HP core's, built from the part's manifest (docs/sim_esp.md: SYSTEM's clock, the GPIO matrix and IO MUX, UART0/1, the I2C master on the script's bus, SYSTIMER through the interrupt matrix, the USB-Serial-JTAG with `at T: usbjtag "…"` and `expect usbjtag "…"`, mirrored regions) / print the machine / reassemble test/sim/esp's programs (Homebrew LLVM; not in the suite) | `build/gyr sim PROG.hex --target esp32c3\|esp32c6 [SCRIPT.sim]`, `build/gyr sim --target esp32c3 --manifest`, `test/sim/esp/assemble.sh` |
| the ESP32-C3's mask ROM in the simulator (docs/sim_esp.md §14): Espressif's ELF file, loaded for a program whose link names `[c] symbols` (from `vendor/esp32c3/rom/`) or by `--rom`, its calls in the report / the BLE controller initialised on the simulated C3 up to the stub PHY (docs/blob_osi.md §9) / the ROM's file fetched again and checked (curl; not in the suite) | `build/gyr sim PROG.gyr\|PROG.hex --target esp32c3 [--rom FILE]`, `./test/run.sh test/blob_osi/sim test/sim/esp`, `sh vendor/esp32c3/fetch.sh --check` |
| the PIO's single-instruction table / its timing over the VCD (the WS2812 widths, the FIFO-empty stall, PIO edges inside the core's stores; the PIO engine's programs loaded by Gyr code: WS2812, edges at the cost model's cycles, a UART echo, an input program) / reassemble its test programs (arm-none-eabi; not in the suite) | `build-sh/test_sim_pio test/sim/pio/pio.txt`, `test/sim/pio/timing.sh build/gyr .`, `test/sim/pio/assemble.sh` |
| the cpu engine against PIO: the WS2812 body on the ATmega328P simulator and on PART's (rp2040, default, or rp2350) on the cpu engine, VCD against PART's PIO run (bits, highs and periods within the contract's 62.5 ns, idle low between words), and an input body | `test/program/cpu/compare.sh build/gyr . [PART]` |
| the cpu engine's isr mode on PART (m328p, default, rp2040, rp2350): a 9600-baud transmitter, each bit a timer interrupt's step, decoded, every edge within tolerance, the core asleep, a task running meanwhile (and `--profile` on the m328p); a receiver and a transmitter in isr mode at once, echoing a script's UART | `test/program/cpu/isr.sh build/gyr . [PART]` |
| every device manifest with its arch, clock, tier and capability set; with a program, whether it checks on each part | `build/gyr device list [FILE.gyr]` |
| every host manifest (docs/host.md) with its arch, ABI, image format, tier and capability set; with a program, whether it checks on each host / a host's table / the host tests: the list, `--host` names, the 64-bit C ABIs, syscall2gyr | `build/gyr host list [FILE.gyr]`, `build/gyr check --manifest --host linux-aarch64\|linux-x86_64\|macos-aarch64\|windows-x86_64 FILE`, `sh test/host/run.sh build/gyr . build-sh` |
| Linux syscall tables as Gyr constants (docs/host.md §4) / a C header's layouts on a 64-bit host's C ABI | `build/syscall2gyr [--abi 64] unistd.h\|syscall_64.tbl [NAME…]`, `build/gyr cparse --abi aarch64\|lp64\|sysv64\|win64 FILE.h` |
| the host back ends' pieces alone: the AArch64 encoder (against llvm-objdump when Homebrew LLVM is there), ELF64, PE32+, DWARF 64, Mach-O with its ad hoc signature (run natively on an Apple Silicon Mac, skipped elsewhere), the IR cache | `build-sh/test_a64_enc`, `test_elf64`, `test_pe`, `test_dwarf64`, `test_macho`, `test_cache` (in `./test/run.sh`) |
| the x86-64 encoder against llvm-objdump (docs/x64.md §2, task 69): each case's bytes as LLVM's assembler made them, `x64_disasm`'s length and llvm-objdump's mnemonic, every entry point of `src/x64_enc.h` called, from the committed `test/x64/forms.objdump` (no LLVM needed) / the cases assembled and disassembled again (llvm-mc or clang, and llvm-objdump; not in the suite) | `build-sh/test_x64_enc src/x64_enc.h test/unit/test_x64_enc.c test/x64/forms.objdump` (in `./test/run.sh`; `--source`), `test/x64/objdump.sh build-sh` (`UPDATE=1` rewrites `test/x64/forms.objdump`) |
| the x86-64 backend (docs/x64.md, task 69): build, size, run, test and bench a program for Linux on x86-64, natively there, else through `[run] container` or `GYR_CONTAINER_AMD64` (an amd64 container, e.g. `podman run --rm --init --platform linux/amd64 -v {dir}:/w:ro localhost/busybox:amd64 /w/{name}` under QEMU user mode, which has no io_uring: `--wake epoll` there) | `build/gyr build\|size\|run\|test\|bench --host linux-x86_64 FILE [--check-roots] [--wake epoll]` |
| Windows on x86-64 (docs/windows.md, task 92): build `NAME.exe` (a PE32+ image, Win64 imports of kernel32, ntdll, ws2_32), its size and the image read back as dumpbin lays it out; C functions of any DLL (`[c] shared`, `#[link("NAME")]`, bindgen with the win64 ABI, §2.1), callbacks through Win64 thunks (§2.2); a DLL of Gyr code with its header (`--lib -o NAME.dll`, §3.4); `--debug`'s DWARF in the PE file (§3.5); `gyr prof`'s timer thread (§4.7, 500 Hz by default); run and test it on a Windows machine through `GYR_WINDOWS` (`test/windows/remote.sh` over ssh: `GYR_WIN_HOST`, `GYR_WIN_SSH`, `GYR_WIN_DIR`), 2.5 s a run, or 0.2 s with the fast runner up (`runner.sh start` prints `GYR_WIN_PORT`; `runner.sh stop` ends it) / hello ≤ 4 KB (`win_hello`), the read-back and llvm-readobj's view, the stack probe, the DLL's summary and the debug image's sections, and with `GYR_WINDOWS` the runs on the machine: the C imports, bindgen, the DLL from a Gyr image and from PowerShell's P/Invoke (`UPDATE=1`) / the echo server under IOCP with thousands of connections at once, driven by a Gyr client on the same machine | `build/gyr build\|size\|run\|test\|prof --host windows-x86_64 FILE [--check-roots] [--debug]`, `build/gyr build --lib --host windows-x86_64 FILE -o NAME.dll`, `build/gyr debug --dump --host windows-x86_64 FILE`, `sh test/windows/runner.sh start\|stop`, `sh test/windows/run.sh build/gyr .`, `sh test/windows/echo.sh build/gyr .`; the Windows legs of `test/os/run.sh` (sigexec, sigterm, sigbreak), `test/threads/run.sh`, `test/testing/host/run.sh`, `test/host_corpus.sh build/gyr . windows-x86_64`, `test/prof/run.sh`, `test/debug/host.sh`, `bench/goose/run.sh` |
| every instruction form of the AArch64 encoder against llvm-objdump (docs/host.md §8, task 79): each row's word as LLVM's assembler made it, `a64_disasm` as `llvm-objdump --no-print-imm-hex` prints it, every entry point of `src/a64_enc.h` called, from the committed `test/a64/forms.objdump` (no LLVM needed) / the table assembled and disassembled again by llvm-mc and llvm-objdump (not in the suite; skipped without LLVM) | `build-sh/test_a64_forms src/a64_enc.h test/a64/forms.objdump` (in `./test/run.sh`; `--source`, `--list`), `test/a64/objdump.sh build-sh` (`UPDATE=1` rewrites `test/a64/forms.objdump`) |
| the ad hoc signature of a fixed Mach-O against its fixture (docs/host.md §8, §11, task 82): the superblob byte for byte, and the codesign lines recorded in it (identifier, CodeDirectory, CDHash) checked on any machine / the fixture made again on an Apple Silicon Mac: the image run, `codesign --verify`, `-dv --verbose=4`, `-d -r-` (not in the suite) | `build-sh/test_sign test/sign/adhoc.txt` (in `./test/run.sh`; `--image PATH`, `--hex`), `test/sign/fixture.sh build-sh` (`UPDATE=1` rewrites `test/sign/adhoc.txt`) |
| build a host program (docs/host.md §10): a static ELF64 for Linux, a Mach-O signed ad hoc for macOS (`--asm`: the listing); its table and segments read back as `readelf -l`/`otool -l` | `build/gyr build --host linux-aarch64\|macos-aarch64\|linux-x86_64 FILE [-o OUT] [--asm]`, `build/gyr size --host NAME FILE` |
| build and run a host program (docs/host.md §10): natively when the host is this machine, else through `[run] container` of gyr.toml or `GYR_CONTAINER` (`{dir}`, `{name}`, `{image}`; run the image under an init, `podman run --init`); `--until`: a wall-clock limit (exit 124); `--statics`: the statics' bytes, a line each, when main returns or a trap ends it; ARGS reach the program (std.os.env, §10.1); `--watch`: built and run again whenever one of its files is saved (§10.2) / the watch on an edited copy, each host that runs here | `build/gyr run [--host NAME] FILE\|DIR [--until 2s] [--statics] [--watch] [-- ARGS…]`, `sh test/host/watch.sh build/gyr .` |
| std.simd, `#[dispatch]`, `std.cpu` (docs/simd.md): the stage vectorize's loops in lanes and versioned loops (§12: `gyr ir -v` says which and why; natively `test/testing/host/vec/`) / the stage simd's splits and scalar fallbacks of FN / the RP2350's scalar fallback (golden) / the lanes and the line counter's kernel natively, the x86-64 line counter ≤ 4096 bytes with its three bodies, the x86-64 bodies in an amd64 container (`GYR_CONTAINER_AMD64`, `{dir}`, `{name}`) / the SIMD line counter against NEON (AVX2) intrinsics C on a 1 GiB file, the images' sizes (`UPDATE=1` rewrites `bench/simd/results.md`; `x86` on an x86-64 Linux runner) | `build/gyr size --why FN FILE`, `./test/run.sh test/simd`, `sh test/simd/run.sh build/gyr .`, `sh bench/simd/run.sh build/gyr . [x86]` |
| `async fn main` on a host (docs/exec.md §16): the full executor asleep in the wake source (kqueue on macOS, io_uring on Linux; the wait-on-the-spot programs again on epoll) / std.os (docs/os.md: files, directories, maps, TCP and UDP sockets, processes, clocks, arguments, stdio, signals through `#[isr(SIG)]`, on macOS and Linux; std.net's handles over it, §12): a TCP and a UDP echo on the executor, an idle second under 20 ms of CPU (the measurement logged), the timer queue, `gyr run -- ARGS`, a file through Mmap, a pipe through a child, a SIGINT the program sends itself and one from a child while the executor sleeps, the Phase 3 web server's serve lines on a host, std.os's 32 tests through `gyr test --host`, each host that runs here (linux-x86_64 natively, or in `GYR_CONTAINER_AMD64` with `--wake epoll`: QEMU has no io_uring) (`UPDATE=1` rewrites `test/os/*.HOST.expected`, `proj.HOST.expected`) | `build/gyr run --host macos-aarch64\|linux-aarch64 PROG.gyr`, `sh test/os/run.sh build/gyr .` |
| the Linux wake source (docs/os.md §3.4): io_uring, the manifest's first, or the epoll fallback a build chooses (`--wake`, else `[target] wake`; `gyr size --host`'s last line says which) / task 75's Done lines (§3.5): the echo server test/uring/echo with 10 000 connections from netclient.c's socket mode on io_uring, on epoll and on kqueue, each ≤ 32 KB of code, ≤ 4 MB resident and 0 % CPU idle, and test/uring/ops (files by awaits, the timer queue, a read cancelled in flight), the ring probed first where the leg runs and a refused one a failure, never epoll (linux-aarch64 in `GYR_CONTAINER` with `--security-opt seccomp=unconfined --security-opt label=disable`, or `GYR_CONTAINER_URING`; the container's client by `LINUX_CC` or zig; `UPDATE=1` rewrites `test/uring/results.txt`) | `build/gyr build\|size\|run --host linux-aarch64 [--wake io_uring\|epoll] FILE`, `sh test/uring/run.sh build/gyr .` |
| `#[thread]` workers and typed queues (docs/threads.md): spawn and join, a supervisor restarting a contained worker that traps, `thread.blocking`, a thread program on its own executor and its own data stacks, the guard and a plain thread's trap, `[threads]`, on each host that runs here (linux-x86_64 natively or in `GYR_CONTAINER_AMD64`), plain and `--check-roots` (the same output); Goose's threaded Mandelbrot at its small size against Goose's lines, as many threads as CPUs (`UPDATE=1` rewrites `test/threads/*.HOST.expected`) / its timed row against Goose (bench/goose/results.md) | `sh test/threads/run.sh build/gyr .`, `GOOSE=… GOOSE_BENCH=… ONLY=mandel sh bench/goose/run.sh build/gyr . compare` |
| hal.linux, the hosted HAL (docs/hal_linux.md): the ioctl numbers and layouts against the kernel's headers (`uapi.txt`), a tty over a pty pair (io_uring, epoll, `--check-roots`), and as root on a Linux AArch64 machine that loads modules (`GYR_HAL_VM`; else `sudo -n` on Linux AArch64, else `podman machine ssh sudo`): gpio-sim's lines driven and read back through sysfs, edges from `sim_gpioN/pull`, the SHT40 driver on i2c-stub (SMBus: §4.2) plain and from tasks, against `kernel.expected` (`UPDATE=1`; `GYR_HAL_REQUIRED=1`: a skip fails, CI's `hal-linux`) / `uapi.txt` made again from the headers (LINUX_CC or zig; not in the suite) | `sh test/hal_linux/run.sh build/gyr .`, `sh test/hal_linux/uapi.sh .` |
| sign a Mach-O ad hoc again and verify it (docs/host.md §11; `gyr build` signs every Mach-O it writes) | `build/gyr sign FILE` |
| the host images end to end (docs/host.md §10, §11): hello ≤ 1 KB as a static ELF, ≤ 20 KB as a Mach-O (bench/gates.txt), `readelf -l` and `otool -l` goldens, run natively without codesign, `codesign -dv`, an unsigned copy refused and `gyr sign` making it run, `gyr run`'s status, `[run] container`; with `GYR_CONTAINER` the Linux images in a container | `sh test/host/image.sh build/gyr .` (`UPDATE=1` rewrites `test/host/expected/`; also run by `test/host/run.sh`) |
| `gyr prof`, the sampling profiler (docs/prof.md, task 84): a host program built as a profiling image and run once (natively, or through the container command), its samples (SIGPROF from `setitimer` on macOS, a perf counter's overflow on Linux: `cycles`, else `cpu-clock`) attributed to source functions through the line table, to tasks by the executor's task pointer and the state's tag, to threads by tid; the table, `--flame` the folded stacks (`-o FILE`: into FILE), `--raw` the image's sample lines, `--samples FILE` such lines attributed without a run (the goldens of `test/prof/`); `gyr build --prof` the profiling image alone / the Done lines on each source that runs here: the line counter > 95 % in count_newlines, the HTTP server's serve instances and wait call, two workers named, a run ended by `--until`, raw lines read back (linux-aarch64 in `GYR_CONTAINER`, linux-x86_64 in `GYR_CONTAINER_AMD64`; `PROF_VM`: a command that runs the image in a VM itself, e.g. `podman machine ssh {image}`) / the overhead, plain against profiled, under 3 % (`UPDATE=1` writes its line, with `MACHINE`, into `test/prof/results.md`) | `build/gyr prof [--host NAME] [--source timer\|perf] [--event cycles\|cpu-clock] [--rate HZ] [--until TIME] [--flame [-o FILE]] [--raw] [--samples FILE] [-v] FILE\|DIR [-- ARGS…]`, `build/gyr build --host NAME --prof FILE`, `sh test/prof/run.sh build/gyr .`, `sh test/prof/overhead.sh build/gyr .` |
| `#[bench]` functions (or a program whole) under a host's cycle counter (docs/tools.md §2.9): the median and spread of each over `[bench] runs`, a noisy one refused, `--diff` against `.gyr/bench/last.txt`, `--json` / the goldens with the fake counter (`GYR_BENCH_FAKE`), each AArch64 host that runs here | `build/gyr bench PATH --host macos-aarch64\|linux-aarch64 [--runs N] [--diff] [--json] [--until 60s]`, `sh test/bench/run.sh build/gyr .` (`UPDATE=1` rewrites `test/bench/*.HOST.expected`) |
| Goose's sixteen benchmarks ported to Gyr (docs/host.md §15): each port at its small size natively against Goose's lines (macOS or Linux on AArch64, Linux on x86-64) / both sides built and timed natively at `SIZE` (default large), the table and the geometric mean of bench/goose/results.md (needs Goose built from source; skipped without it) | `sh bench/goose/run.sh build/gyr .`, `GOOSE=…/build/goose GOOSE_BENCH=…/bench/goose sh bench/goose/run.sh build/gyr . compare` |
| the host speed gates (docs/host.md §20, task 87): bench/host/speed's programs (the JSON tokeniser, the FIR filter and the 2D convolution in std.simd, the order book) at their small size against their lines and their C and C++ fixtures / the whole table timed natively on this machine, never under Rosetta or QEMU (the kernels and the JSON tokeniser against clang -O2 C ≤ 1.20; the line counter, FIR and convolution against NEON or AVX2 intrinsics C ≤ 1.10; Goose's set with the threaded Mandelbrot against Goose; the ports against Goose's idiomatic C++ and the order book against its own), 20 runs a side taking turns, the medians, gyr bench's tolerance rule (`RUNS`, `TOL`, `ONLY`, `SKIP`); `UPDATE=1` writes this machine's section of bench/host/results.md | `sh bench/host/run.sh build/gyr .`, `GOOSE=…/build/goose GOOSE_BENCH=…/bench/goose sh bench/host/run.sh build/gyr . compare` |
| `#[test]` functions natively on an AArch64 host (docs/tools.md §2.8): a test image, each test a process (in `GYR_CONTAINER` for a host that is not this machine), `--until` its wall-clock limit (default 10 s), a trap named at its line / the host runner's goldens, both hosts (each skipped with a line where it cannot run) | `build/gyr test PATH --host macos-aarch64\|linux-aarch64 [--until 2s] [--check-roots]` (or `[target] host` in gyr.toml), `sh test/testing/host/run.sh build/gyr .` (`UPDATE=1` rewrites `test/testing/host/*.expected`) |
| the Phase 1-3 corpus natively (docs/host.md §12, task 79's Done line): every program built and run, every simulator case's part-independent expectations (`expect stop break`, `resets`, the trap's reason, a static's bytes through `--statics`), `gyr test` on std's test directories, exclusions by reason; macos-aarch64 on an Apple silicon Mac, linux-aarch64 natively or in `GYR_CONTAINER`, linux-x86_64 natively or in `GYR_CONTAINER_AMD64` (task 69; each skipped with a line otherwise); `CHECK_ROOTS=1` (as `./test/run.sh` runs it): every run and test directory again from a `--check-roots` build, which must end alike | `sh test/host_corpus.sh build/gyr . [macos-aarch64\|linux-aarch64\|linux-x86_64]` |
| the root checks and guard pages without a simulator (docs/host.md §13, task 72): a host's data stacks mapped with a guard page above each; `--check-roots`: each store through a reference checked against the current extent of its roots, every store against what no store may reach (a data stack above its top, the stack below sp), main on its own stack sized from the frames and C bounds with a guard below, a guard hit a trap naming the stack (AArch64 hosts; x86-64 refuses it) / the intrinsics / the bad programs against goldens: a reference kept across a pop, one past its scope, a recursion with no end, a C call with a lying `#[stack_bound]` (`--no-root-check`: root inference reports none of its rules' errors) | `build/gyr run\|build\|size\|test --host NAME --check-roots FILE`, `build/gyr ir --check-roots --host NAME FILE`, `sh test/host/roots/run.sh build/gyr .` (`UPDATE=1` rewrites `test/host/roots/*.HOST.expected`) |
| `tools/` (svd2gyr: an SVD to `reg` declarations, how `std/hal/devices/rp2040/regs.gyr` was made), built by meson beside gyr | `build/svd2gyr FILE.svd [PERIPH[=PREFIX]]...`; against a miniature SVD: `sh test/svd2gyr.sh build-sh` (`UPDATE=1`) |
| adopt new output on purpose | `UPDATE=1 ./test/run.sh` (then read the diff) |
| coverage with enforced floors | `./test/coverage.sh` |
| Gyr against avr-gcc on five programs: the blink gate (≤ 120 bytes) and ≤ 1.10 × avr-gcc -Os; the same five for the RP2040 against arm-none-eabi-gcc -Os, ≤ 1.00, and for the RP2350 against `-mcpu=cortex-m33`, ≤ 1.00; their host ports (`bench/host/`) as static ELFs for Linux on AArch64 and on x86-64 against clang -Os and ld.lld (`bench/c/host/`), recorded (tasks 79, 69) | `bench/size.sh` (`UPDATE=1` rewrites `bench/sizes.txt` and `bench/sizes.md`, with the Phase 2 gate's rows against `bench/gates.txt`; `AVR_GCC=…`, `ARM_GCC=…`, `HOST_CLANG=…`, `HOST_LLD=…`; without a compiler its C column comes from the table) |
| fuzz the lexer / parser / checker / middle end / backend / formatter / language server | `CMD=lex ./test/fuzz_lex.sh 60` (or `parse`, `check`, `ir`; `CMD=build ARGS="--target attiny85 --asm"`, or `--target rp2040`; `CMD=fmt ARGS="-o -"`; `CMD=lsp`; `CMD=cparse`, and `ARGS=-E`: the C preprocessor and declaration parser on mutated headers; `CMD=link`, and `ARGS="--isa thumb --want crc32 --want fold --want rel_entry"` or `--isa rv32 …`: the archive and ELF reader, and the linker, on mutated fixtures) |
| fuzz `from_bytes` and `Framed` inside the simulator, a new seed per run | `./test/fuzz_bytes.sh 60` (`SEED=a,b,c` for one seed) |
| run the `#[test]` functions of every `tests/` directory under a path (or of the files given), in the simulator | `build/gyr test std` (`--until 10ms`: each test's cycle limit; `--target`, `--target rp2040` on the Cortex-M simulator); `build/gyr test std/drivers/sht40` for one driver |
| std.http's reader against the corpus of 40 raw requests (`test/http/corpus/*.http`, read into flash at comptime), whole, a byte a read and seven a read, against `test/http/corpus.txt`; the keep-alive server's size (≤ 16 KB with executor and pipe) / its tests alone / the keep-alive loop and its timeout on the full executor | `sh test/http/run.sh build/gyr . [rp2350]`, `build/gyr test std/http`, `./test/run.sh test/http/keepalive` |
| std.tls, TLS 1.3 behind `[std] features = { net = ["tls"] }` (docs/tls.md): ChaCha20-Poly1305, HMAC, HKDF, SHA-512 and the key schedule against RFC 8439, 4231, 5869, FIPS 180-4 and RFC 8448 in the simulator / X25519, Ed25519 and P-256 against RFC 7748, 8032, 6979 and Wycheproof natively, server and client over `std.test.pipe.wire`, the credentials files made again, the Phase 3 web server with tls serving curl (`CURL`), the client against `openssl s_server` (`OPENSSL`), the record layer's fuzz, the RAM per connection on the C3 (≤ 24 KB) and the host / the fuzz alone, a new seed per run / a credentials file from a key's and certificates' DER | `build/gyr test std/tls`, `sh test/tls/run.sh build/gyr .` (`FUZZ_SECS`, default 5), `sh test/tls/fuzz.sh build/gyr . [SECS]` (`SEED=N`, `ROOTS=1`: --check-roots), `build/gyr run --host H test/tls/mkcred/mkcred.gyr -- KEY.der OUT.bin CERT.der…` |
| std.collections (docs/collections.md): Ring and BitSet on the ATtiny85, the vector functions, the heap and the map on the RP2040 (in `gyr test std`) / any of them natively, plain and `--check-roots` (in `test/host_corpus.sh`) | `build/gyr test std/collections`, `build/gyr test std/collections/map/tests --host macos-aarch64 [--check-roots]` |
| the buffer formatter's flash cost: `fmt.write` with every 32-bit conversion ≤ 1024 bytes on the RP2040 and the RP2350, the ATmega328P's recorded (`UPDATE=1` rewrites `test/fmt/write/size.txt`) / its tests | `sh test/fmt/write/size.sh build/gyr .`, `build/gyr test std/fmt` |
| affine DMA's Done lines on both parts: UART over DMA with the core asleep (over the VCD), RX, a copy, a cancelled wait, a PIO stream fed by DMA, the model's registers, the profile, the write hook; the cache hooks recorded | `test/dma/run.sh build/gyr .`, `test/dma/hooks.sh build/gyr . rp2350` |
| the deferred log's decoder written in Gyr (docs/fmt.md §10): which decoder gyr links (meson.build's bootstrap: stage 0 builds std/fmt/decode as an object for this machine, the final gyr links it; x86-64, `-Ddecoder=c` and coverage builds keep the C one) / `--monitor` byte-identical with both decoders on the committed captures, the Phase 1-3 logs' programs (`FULL=1`: their whole length, `FULL=2` with the ws2812 log's hours) and gen.c's streams (`$OUT/gyr-c` is stage 0) / a run's log bytes as a capture | `build/gyr --version`, `meson setup -Ddecoder=c build-c`, `sh test/fmt/decoder/run.sh build/gyr . [GYR_C]`, `build/gyr sim PROG.gyr --capture FILE` |
| a program's exports as a relocatable object for an AArch64 host's C toolchain (docs/export.md §10: a Mach-O MH_OBJECT, an ELF64 ET_REL) / crc.gyr for both hosts against goldens, linked by `$CC` and run natively (`UPDATE=1` rewrites `test/export/expected/*-aarch64.lib.txt`) | `build/gyr build --lib --host macos-aarch64\|linux-aarch64 FILE [-o NAME.o] [--asm]`, `sh test/export/host.sh build/gyr .` |
| shared libraries both ways on the hosts (docs/host.md §19, docs/export.md §11): a program that imports through `[c] shared` (and bindgen), a dynamic ELF (PT_INTERP, DT_NEEDED, GLOB_DAT into a GOT, no PLT) or a Mach-O with more LC_LOAD_DYLIBs, `gyr size`'s needed and imports lines and the loader's view read back / a Gyr library as a .so or a signed .dylib with its header, its data stacks reserved by the first call / the tests: libm's hypot and zlib's crc32 natively and in `GYR_CONTAINER_DYNAMIC` (a glibc image: `localhost/debian:arm64`), the CRC from C (clang; `zig cc -target aarch64-linux-gnu` for the .so) and from Python's ctypes (in `GYR_CONTAINER_PYTHON` for Linux), each half skipped with a line where it cannot run (`UPDATE=1` rewrites `test/hw/host/expected/`) | `build/gyr build\|size\|run --host NAME PROJECT` (`[run] container_dynamic`, `GYR_CONTAINER_DYNAMIC`), `build/gyr build --lib --host macos-aarch64\|linux-aarch64 FILE -o libNAME.dylib\|libNAME.so`, `sh test/hw/host/run.sh build/gyr .`, `./test/run.sh test/host/shared` |
| floats as the shortest text that reads back (docs/fmt.md §11: fmt.ryu on bit patterns, `fmt.write` of f32/f64, `fmt.sink.print` to any sink and stdout) / against 10 000 doubles and 10 000 floats natively, print.gyr's output, the tables made again by this libc / the multipliers made again / std.str's tests natively | `sh test/fmt/ryu/run.sh build/gyr .`, `build/ryu_tables > std/fmt/ryu/tables.gyr`, `sh test/str/host.sh build/gyr .` |
| std.encoding (docs/encoding.md): JSON (RFC 8259, a tape of the caller's nodes; `parse_with(…, json.RELAXED)`: comments and trailing commas) and TOML 1.0.0 (a tree of the caller's nodes) read with views and lookups, written by their writers, decimals to binary64 by Eisel-Lemire with an exact fallback (encoding.num) / their tests in the simulator (in `gyr test std`) / natively, with 10 000 decimals against this libc's strtod and the table made again / the powers of five made again / the throughput of a whole parse, best of `RUNS` (`UPDATE=1` writes this machine's section of `bench/encoding/results.md`) | `build/gyr test std/encoding/json` (`num`, `toml`), `sh test/encoding/run.sh build/gyr .`, `build/pow5_tables > std/encoding/num/tables.gyr`, `sh bench/encoding/run.sh build/gyr .` |
| type-check without code generation, and its speed against doc.pdf's 300 ms | `build/gyr check FILE`, `bench/check.sh` (`UPDATE=1` rewrites `bench/check.txt`) |
| the cache under `.gyr/cache/` (docs/cache.md: on for a project, the root pass's summaries per module, keyed by its root CFGs and its callees' interfaces): what it gave each module / without it (`GYR_CACHE=DIR` for any program, `GYR_CACHE=off`) / a sample of the tree's programs cold, warm and without it byte for byte, an entry poisoned by hand, stale keys, a root error / the build-time gates on the synthetic 100 000-line project: a clean build ≤ 8 s, a one-file edit ≤ 2 s, gyr check ≤ 300 ms (`UPDATE=1` rewrites this machine's section of `bench/cache/results.md`) / the project alone | `build/gyr check\|build\|size FILE --cache`, `--no-cache`, `sh test/cache/run.sh build/gyr .`, `sh bench/cache/run.sh [GYR]`, `sh bench/cache/gen.sh DIR [NMODS] [NFNS]` |
| each core's program and the statics it reaches (core blocks) | `build/gyr check --cores FILE` (`gyr size`, `gyr stack`: a line per core) |
| core blocks on both parts: frames through a ring at four speed pairs, the SIO FIFO and a ring awaited asleep on core 0, size and stack per core locked, the write hook | `sh test/cores/run.sh build/gyr .` (`UPDATE=1` rewrites `test/cores/expected/`) |
| `return e from f` against the same parser with `?` on the ATtiny85 (within 8 bytes) / `Pool(T, N, gen)` against `Pool(T, N)`: one byte per slot and per link, nothing without gen | `sh test/return_from/size.sh build/gyr .`, `sh test/pools/size.sh build/gyr .` |
| core blocks with executors of their own on both parts: two executors on their own alarms, pin waits and handlers per core (the dispatch stub), a UART core 1 owns, priority executors per core, Spsc both ways asleep on both cores, the shared Channel at five speeds and Watch at four, core 1's pool on a pinned stack, the cost of an executor on core 1, sizes and stacks locked | `test/cores/exec/run.sh build/gyr .` (`UPDATE=1` rewrites `test/cores/exec/expected/`) |
| the language server on stdin/stdout (diagnostics as you type, hover, definition); its scripted sessions; its speed: 100 edits of a 2 000-line file, ≤ 50 ms per check | `build/gyr lsp [--target PART] [--profile]`, `test/lsp.sh build/gyr . [test/lsp/X.lsp]` (`UPDATE=1`), `bench/lsp.sh` (`UPDATE=1` rewrites `bench/lsp.txt`) |
| debug a program in gdb or lldb (the ELF file `gyr build` writes beside every image as `PROG.elf` unless `--strip`, an init script, the manifest's register helper); `--sim`: on the simulator's GDB server; `--dry-run` prints what it would run | `build/gyr debug PROG.gyr\|PROJECT_DIR\|PROG.elf [--debugger gdb\|lldb\|PATH] [--connect HOST:PORT] [--sim] [--dry-run]` (`[debug] target`, `debugger` in gyr.toml; `GYR_GDB`, `GYR_LLDB`) |
| a gdb server in front of a CMSIS-DAP probe (docs/debug.md §12; `gyr debug PROG` starts one itself when a probe is there) | `build/gyr debug --gdb PORT [--probe PATH]` |
| a host program in gdb or lldb (docs/debug.md §14, task 85): built with `--debug` (its DWARF in the ELF64 file, or in `PROG.dSYM` beside a Mach-O), the printers `PROG.gyr.gdb`/`.lldb` (a string view, an fd, a pool's link; no Python) and an init script, the debugger run natively, else only one named (`--debugger`, `GYR_GDB`) / its DWARF decoded by gyr's own reader with its checks / the verifier, the dumps, readelf, and gdb and lldb stopped in serve printing `req.path` and `conn` and a `bits` register by field (gdb for linux-aarch64 in `GYR_CONTAINER_GDB`: `podman run --rm -i --pull=never --security-opt seccomp=unconfined --security-opt label=disable -v {dir}:{dir} -v {root}:{root}:ro -w {dir} localhost/debian-gdb:arm64`; `UPDATE=1` rewrites `test/debug/host/expected/`) | `build/gyr debug --host NAME FILE\|DIR [--debugger gdb\|lldb\|PATH] [--dry-run]`, `build/gyr build --host NAME --debug FILE`, `build/gyr debug --dump --host NAME FILE`, `sh test/debug/host.sh build/gyr .` |
| an ELF file (or a program's) decoded by gyr's own reader, with the line table's checks; one line's addresses; a register value by field; the register helper | `build/gyr debug --dump FILE.elf\|PROG.gyr [--line FILE:LINE]`, `build/gyr debug --decode --target PART REG=VALUE…`, `build/gyr debug --regs gdb\|lldb --target PART [REG…]` |
| serve the GDB remote protocol on localhost in front of the Cortex-M simulator | `build/gyr sim PROG.gyr --target rp2350 --gdb PORT` (0: a free port, printed on stderr) |
| readelf's line tables of gyr's ELF files against goldens, objdump -d -l (skipped without readelf); a debugger stopping at a source line of the gate through `gyr sim --gdb`; both with nothing skipped (CI's debuggers job) | `test/dwarf.sh build/gyr .` (`UPDATE=1`), `test/debug.sh build/gyr . build-sh`, `test/debuggers.sh` |
| SHA-256 of files / an RSA key's public half with Secure Boot V2's R, M′ and key digest / an RSASSA-PSS signature (SHA-256, salt 32) made and verified / the 1216-byte Secure Boot V2 signature block of an image, made, and read back from a block or a signed image (docs/crypto.md §8) | `build/gyr crypto sha256 FILE…`, `build/gyr crypto key KEY.pem`, `build/gyr crypto sign --key KEY.pem [--salt HEX] [-o SIG] FILE`, `build/gyr crypto verify --key KEY.pem SIG FILE`, `build/gyr crypto block --key KEY.pem [--salt HEX] [-o OUT] FILE`, `build/gyr crypto dump-block FILE` |
| gyr crypto's files and refusals (`UPDATE=1` rewrites `test/crypto/expected/`) / gyr's RSA-PSS against OpenSSL's, each way, with the test key and keys made on the spot (skipped without openssl) / the vector table `test/crypto/pss.txt` from NIST's and Wycheproof's files (not in the suite) | `sh test/crypto/run.sh build/gyr .`, `sh test/crypto/openssl.sh build/gyr .`, `test/crypto/extract.sh SIGGEN SIGVER WYCHEPROOF` |
| an ESP32-C3's eFuse (docs/esp.md §14): the manifest's table / its blocks read through the ROM loader and decoded by it (`-o`: the raw dump; `--from`: a dump, no board) / exactly what a burn would change, refused when impossible (a key's digest: `secure_boot_digestN --key`); nothing burns an eFuse, step three is deferred (§14.6) / the decoder's unit test, the fixtures and the fake ROM loader's eFuse (`UPDATE=1` rewrites `test/fuse/expected/`) / the table and the fixtures against esptool's espefuse (skipped without esptool; not in the suite) | `build/gyr fuse --table --target esp32c3`, `build/gyr fuse --read [--port P \| --from DUMP] [-o DUMP] --target esp32c3`, `build/gyr fuse NAME[=VALUE]… --dry-run [--from DUMP]`, `build-sh/test_fuse std`, `sh test/fuse.sh build/gyr . build-sh`, `sh test/esp/espefuse.sh build/gyr .` |
| what each accelerated trait resolved to (hardware or software), why, and its bytes / the engines against the software in the simulator (FIPS 180-4, the CRC check value, the TRNG's seeded sequence), the force-to-software project, the claim collisions, `hw.has` and `requires` both ways / the traits' software under `gyr test` / the same on the ESP32-C3's SHA, AES and RNG engines (FIPS 197, SP 800-38A too) / the C3's board self-test (hardware; `--dry-run`: the simulator) | `build/gyr size --accel FILE`, `./test/run.sh test/accel`, `build/gyr test std/crypto std/math` (docs/accel.md), `build/gyr test std/crypto std/math/crc32 --target esp32c3`, `test/hw/esp32c3/accel.sh [-p PORT] [-s SERIAL] [--dry-run]` |
| C headers read by the bundled preprocessor and declaration parser (docs/cparse.md): declarations, layouts on the target's C ABI, macro constants, the skipped list (`-E`: the preprocessed tokens; `--skipped`; `--deps`: the files read; `--asserts`: the layouts as `_Static_assert` lines; `-v`: the bundled headers' too; search path: `-I`, then `[c] headers` of gyr.toml, then the bundled headers) | `build/gyr cparse FILE.h… [--target PART \| --abi ilp32\|avr\|arm\|rv32] [-I DIR]… [-D NAME[=V]]…` |
| a C header as a Gyr module (docs/bindgen.md): extern "C" functions, `c` structs, enums, aliases and constants with the header's names, the unsupported as comments; `-o`: the module to a file and the report on stdout / `use c.NAME` makes it at compile time from `[c] headers`, hashed into gyr.lock (`--locked`: a changed header refused) / the golden modules of esp_err.h and hardware/gpio.h, the cases, the lock and the committed form / the round trip into the fixture archives | `build/gyr bindgen FILE.h… [-o OUT.gyr] [--report] [--target PART \| --abi NAME] [-I DIR]… [-D NAME[=V]]…`, `use c.NAME` in a project, `sh test/bindgen/run.sh build/gyr .` (`UPDATE=1`), `build/gyr test test/bindgen/rp2040 test/bindgen/rp2350` |
| an archive's or object's members, sections, symbols and relocations / C objects linked at given addresses: the link map, raw regions or Intel HEX (docs/link.md §8) | `build/gyr link --dump FILE.a\|FILE.o…`, `build/gyr link --isa thumb\|thumb2\|rv32\|rv32e [--flash A] [--data A] [--bss A] [--want SYM]… [--define SYM=ADDR]… [--map] [--flash-out F] [--data-out F] [-o OUT.hex [--word ADDR=SYM]…] FILE…` |
| the linker against arm-none-eabi-ld and ld.lld on the committed fixtures of both ISAs (four variants), the RV32 crc32 run on the RV32 simulator through a hand-written caller, gyr link's dumps, map, unresolved listing and refusals (`UPDATE=1` rewrites `test/link/expected/`) / the fixtures built again (arm-none-eabi-gcc, Homebrew LLVM; not in the suite) | `sh test/link/run.sh build/gyr .`, `test/link/fixtures/build.sh` |
| the blob OS layer and the ESP32-C3's BLE controller (docs/blob_osi.md): the controller's unresolved lists (its archives, with the ROM's symbol files, with the layer's C half), its link, the C half on the RV32 simulator, symbol files and `[c] blob_heap` (`UPDATE=1` rewrites `test/blob_osi/expected/`) / the layer's objects and drivers.ble's Advertiser under `gyr test` / the board run, a phone's scanner sees gyr-temp (hardware; `--dry-run`: the example checked and linked) / the C half and the stub PHY built again (LLVM; not in the suite) / the blobs fetched again and checked (curl; not in the suite) | `sh test/blob_osi/run.sh build/gyr .`, `build/gyr test std/hal/arch/riscv/esp_osi std/drivers/ble`, `test/hw/esp32c3/ble.sh [--dry-run] [-p PORT]`, `std/hal/arch/riscv/esp_osi/c/build.sh`, `sh vendor/esp32c3/fetch.sh [--check]` |
| the ESP32-C3's Wi-Fi on the blob OS layer (docs/wifi.md): the driver's unresolved lists (its archives, with the ROM's symbol files, with the layer's C halves), its link, the headers' MD5s in the archives, the layouts the C half asserts (`UPDATE=1` rewrites `test/wifi/expected/`) / std.wpa's primitives against their standards' vectors and the handshakes against a mock AP, the station's link logic against a mock driver / the web-server gate: 64 connections for ten minutes from the test client, every response checked, into `test/hw/esp32c3/http.log` (hardware; `--dry-run`: the same serve lines and page, the server alone on the C3's simulator on its network device with `netclient -H`'s 64 connections, the client against its stand-in, each log checked) / a gate log checked: no failure, keep-alive, both paths, the page, the readings, the span, the 10-second timeout / the C half built again (LLVM; not in the suite) | `sh test/wifi/run.sh build/gyr .`, `build/gyr test std/wpa std/hal/arch/riscv/esp_wifi`, `test/hw/esp32c3/http.sh [--dry-run] [-p PORT] [-T SECONDS] [-n CONNS]` (`GYR_WIFI_SSID`, `GYR_WIFI_PSK`), `test/hw/check_http.sh [-n CONNS] [-m SECONDS] [-w LO..HI] LOG`, `std/hal/arch/riscv/esp_wifi/c/build.sh` |
| the BLE beacon gate on the ESP32-C3 (docs/beacon.md) and its deep-sleep variant (`--sleep`: a frame per wake, seq in rtc_sram, five wakes on the simulator's deep-sleep model): its size beside the blob (`gyr size`'s `gyr code` line, docs/link.md §8.1) against bench/gates.txt's `c3_beacon`, its flash plan, the simulator's frames checked against the committed ten-minute log, the checker's refusals / the board run: flash, ten minutes of `--monitor --frames`, checked (hardware) / a beacon log checked: sequence numbers, plausible temperatures, the period, ten minutes (`-s`: the deep-sleep log and its hand-measured current) / the console's bytes as std.bytes frames (docs/fmt.md §6.1) | `sh test/hw/esp32c3/beacon.sh [--sleep] --dry-run` (`-T 600 -l test/hw/esp32c3/beacon.sim.log`, or `--sleep … beacon_sleep.sim.log`, rewrites the committed log), `test/hw/esp32c3/beacon.sh [--sleep [-c CURRENT]] [-p PORT]`, `test/hw/esp32c3/check_beacon.sh [-m S] [-p S] [-t LO:HI] [-s] LOG`, `build/gyr sim PROG.gyr --frames [--log FILE]`, `build/gyr flash --monitor PROG.fmt --frames` |
| a mask ROM's symbols and a blob heap in a link (docs/link.md §11, §12): `[c] symbols`, `[c] blob_heap` of gyr.toml; on the command line | `build/gyr link --isa rv32 --symbols ROM.ld --heap N …` |
| C called from Gyr and Gyr from C in the simulator (docs/cabi.md §10): crc32 from a `.a` (0xCBF43926), callbacks by pointer and by name, `c` structs by value, on the RP2040 and the RP2350, and on the RV32 test parts (docs/rv32.md §14) / every escape hatch of a program: extern declarations, callbacks, pointers that cross, linked objects; plain `gyr size`'s line per linked object | `build/gyr test test/link/rp2040 test/link/rp2350`, `build/gyr test test/link/rv32full test/link/rv32noa test/link/rv32e`, `build/gyr size --unsafe FILE` |
| a program's exports (`pub extern "C" fn`) as an `ar` archive of a relocatable ELF object and a C header, for a C toolchain (docs/export.md); its tests: the dumps, the relink, Gyr calling it, the C program linked by gyr link and by arm-none-eabi-gcc on the simulator, readelf, the refusals, and the same for rv32full and rv32e with clang, ld.lld and llvm-readelf (docs/export.md §7; `UPDATE=1` rewrites `test/export/expected/`) / the C side built again (arm-none-eabi-gcc, LLVM; not in the suite) / on a Pico or Pico 2 (hardware; `--dry-run`: a UF2 file on the simulator) | `build/gyr build --lib FILE --target rp2040\|rp2350\|rv32full [-o libNAME.a\|NAME.o] [--asm]`, `sh test/export/run.sh build/gyr .`, `test/export/c/build.sh`, `test/hw/export.sh [--dry-run] [-P PART]` |
| its golden headers (`test/cparse/**/*.h`, at least 80) and the vendor headers (ESP-IDF's `esp_wifi.h`, `esp_bt.h`, `esp_err.h`, `esp_log.h` for the ESP32-C3, the pico-sdk's `hardware/*.h` for both Picos: no error, skipped lists golden) / the vendor run alone / its layouts and constants checked by the targets' C compilers (arm-none-eabi-gcc, clang; not in the suite) / the vendor subset copied again from the tags (git; not in the suite) | `sh test/cparse/run.sh build/gyr .` (`UPDATE=1`), `sh test/cparse/vendor/run.sh build/gyr`, `sh test/cparse/abi_check.sh build/gyr .`, `sh test/cparse/vendor/fetch.sh build/gyr` |
| an ESP32-C3/-C6 application image from a description, written, read back and dumped (docs/esp.md §2, §3); the dump of an image on disk, of a partition table, and the flash plan of a project (its declared blobs against `gyr.lock`, bootloader at 0x0, table at 0x8000, application at 0x10000) | `build/gyr build X.espimg [-o OUT.bin\|-]`, `build/gyr flash --dry-run IMAGE.bin`, `build/gyr flash --dry-run PROJECT_DIR [--locked]` |
| flash an ESP part through its ROM loader (docs/esp.md §8, §9: SLIP, the USB-Serial-JTAG's reset sequence, the chip checked by name, the watchdogs, FLASH_BEGIN/DATA uncompressed, SPI_FLASH_MD5, the reset into the application: RTS, or on a C3 strapped into download mode by its BOOT button esptool's RTC-watchdog reset, §8.3); a project's three images, an application image alone, or files at offsets; then the monitor on the same port | `build/gyr flash PROJECT_DIR\|IMAGE.bin [--port PATH] [--monitor]`, `build/gyr flash --programmer esp --target esp32c3 0x0=BOOT.bin 0x8000=PT.bin 0x10000=APP.bin` (`GYR_ESP_TIMEOUT_MS`, `GYR_ESP_TRACE=1`: a line per command and line state, `GYR_ESP_LINES=FILE`) |
| compiled programs on the ESP32-C3 and the C6's HP core (docs/rv32.md §2.1, §4.1, docs/manifest.md §24.9): the interrupt matrix routed by the startup, drom/iram placement, `RESET`; the application image beside the HEX file (`-o X.bin`: alone, its dump after the bar), booted in the simulator as the second stage leaves it; a project with `src/main.gyr` flashed with its bootloader and partition table; the goldens (blink on both parts, the echo and the SHT40 on both, the console log, edges, restart, 3 tasks + 2 ISRs) / the corpus on the C3 / the C3's column of `bench/sizes.md` / the compiled blink on a SuperMini (hardware; `--hand`: the hand-assembled image; `--dry-run`: the fake) | `build/gyr build FILE --target esp32c3 [-o X.hex\|X.bin]`, `build/gyr sim APP.bin --target esp32c3`, `build/gyr flash [--dry-run] test/hw/esp32c3/gyr_blink`, `./test/run.sh test/esp/sim test/esp/backend`, `sh test/rv_corpus.sh build/gyr . c3`, `bench/size.sh`, `test/hw/esp32c3/blink.sh [-p PORT] [--hand] [--dry-run]` |
| the ESP image, partition table, MD5, SLIP and packets against bytes from Espressif's documentation, and Espressif's bootloader read back / gyr flash's esp programmer, declared blobs and the dumps against the fake ROM loader (`test_esp --serve`), goldens in `test/esp/expected/` (`UPDATE=1`) / the same images through esptool's `image_info` (skipped without esptool; not in the suite) / blink on a real ESP32-C3 SuperMini (hardware; `--dry-run`: the fake) / reassemble its image (LLVM; not in the suite) | `build-sh/test_esp .`, `sh test/esp.sh build/gyr . build-sh`, `sh test/esp/esptool.sh build/gyr .`, `test/hw/esp32c3/blink.sh [-p PORT] [--dry-run]`, `test/hw/esp32c3/assemble.sh` |
| sign an ESP image for Secure Boot V2 (docs/esp.md §13: an application padded to 64 KB by a padding segment, a bootloader with 0xFF to 4 KB, then the signature sector; a signed image gets its next block, up to three; the key: RSA-3072, PEM, not accessible to group or others, never copied) / flash a project with its bootloader and application signed (the key: `--key`, else `[secure] key` of gyr.toml) / the verify command: every block parsed and verified, the key digest step three would burn, the plan (a signed image alone: no key needed). No command burns an eFuse | `build/gyr build --secure --key KEY.pem [--salt HEX] X.espimg\|IMAGE.bin [-o OUT.bin\|-]`, `build/gyr flash --secure [--key KEY.pem] PROJECT_DIR\|IMAGE.bin`, `build/gyr flash --secure --key KEY.pem --dry-run PROJECT_DIR`, `build/gyr flash --dry-run SIGNED.bin` |
| signed ESP images without a board: the padding by hand, the sector made, extended and read back, each field changed in turn, the key file's rules / the dumps, the sector against `gyr crypto` and the system's sha256, a signed three-image flash read back from the fake ROM loader, the limits, the refusals (in `test/esp.sh`, goldens `test/esp/expected/secure_*.txt`) / gyr's signing against `espsecure.py` each way and esptool's secure padding (skipped without esptool; not in the suite) / a signed blink on an unfused ESP32-C3 SuperMini (hardware; `--dry-run`: the fake) | `build-sh/test_esp_secure .`, `sh test/esp.sh build/gyr . build-sh`, `sh test/esp/espsecure.sh build/gyr .` (`ESPSECURE=…/espsecure.py`), `test/hw/esp32c3/secure.sh [-p PORT] [-k KEY.pem] [--dry-run]` |
| reset-on-wake sleep and the C6's LP core (docs/power.md, docs/cores.md §11): the LP-core beacon in the simulator with its VCD checked / the C3's wake counter for ten deep sleeps in the simulator and its checker's refusals / the same on a C3 SuperMini over `--monitor` (hardware) / a wake log checked: a cold boot, wakes 1..N in order, the period | `sh test/esp/lp/run.sh build/gyr .`, `sh test/power/run.sh build/gyr .`, `test/hw/esp32c3/wake.sh [-p PORT] [--dry-run]`, `test/hw/check_wake.sh [-n WAKES] [-p PERIOD] LOG` |
| format files in place / say which are not formatted / print one | `build/gyr fmt PATH…`, `build/gyr fmt --check PATH…`, `build/gyr fmt FILE -o -` |
| the whole tree formatted (lex, parse and fmt golden inputs left out) | `test/fmt.sh` (`FIX=1` formats it) |

The build is meson's (`meson.build`, `meson.options`); the scripts that
build gyr themselves (`test/run.sh`, the bench and fuzz scripts) set a
build directory up through `test/meson.sh`, which maps `DEBUG=1`,
`COVERAGE=1`, `CC`, `CFLAGS` and `GYR_C_DECODER=1` onto meson's options.
CI (`.github/workflows/ci.yml`) runs meson and those same scripts and
nothing else, one per job. `ci-finished` is the only required check.

## Ground rules

- **libc only.** No third-party code, no dependency beyond a C11 compiler
  and POSIX, and meson (≥ 1.1) with ninja to build. (That is the compiler's own code: `vendor/` holds declared
  blobs, each with its source, licence and hash beside it and its hash in
  the `gyr.lock` of the project that names it, never linked into `gyr`:
  docs/esp.md §6.) The build must stay clean with `-Werror` under gcc and clang,
  in both the normal and the sanitizer (`DEBUG=1`) build.
- **One arena per compilation.** Passes allocate from an arena
  (`src/arena.h`) and never pair `malloc` and `free`: a pass's own tables
  live in an arena it frees when it ends, a list that grows doubles in
  its arena, and a table that cannot grow has a limit. Only the
  infrastructure under the passes uses the C library's allocator: the
  arena itself, the string table (`intern.c`), and file and directory I/O
  (`diag.c`, `module.c`, `comptime_io.c`, `driver.c`; `lsp.c` and `json.c`:
  the language server's documents and messages).
- **Bounded recursion.** Recursion goes no deeper than the AST, and the
  parser bounds the AST: every nesting level, and every link of a postfix
  or operator chain, counts against `MAX_DEPTH` in `src/parse.c`. A
  construct the parser builds in a loop still has to count its depth.
- **Fixed limits, clear errors.** Tables have explicit limits (`*_MAX*`
  defines), and hitting one is an error that names the limit.
- **Every pass dumps text.** A pass takes an input, produces an output, and
  can print that output (`gyr lex`, `gyr parse --ast`, `gyr check
  --layout/--roots/--comptime/--manifest/--programs`, `gyr ir [--after STAGE]`,
  with `-v` each whole-program pass's report, `gyr size
  --why/--checks/--traps/--tasks/--events`, `gyr sim` with its report, `--trace`,
  `--vcd -` and `--disasm`, `gyr build --asm [--debug]` (the backend's
  listing and side table), plain `gyr size`, `gyr size -v`, `gyr size
  --driver`, `gyr size --accel`, `gyr stack`, `gyr timing [FN]`, `gyr sim --profile`, `gyr check --logs`, `gyr check --deps`,
  `gyr flash --dry-run --monitor` on a capture, `gyr flash --dry-run` of a
UF2 part or file (its block table read back), `gyr test`'s report,
  `gyr fmt FILE -o -`, `gyr lsp`'s messages, `gyr debug --dump` (an
  ELF file's sections, symbols, DWARF units, line tables and frames),
  `gyr debug --dry-run`, `--regs` and `--decode`, `gyr crypto key`,
  `sign`, `block` and `dump-block`, `gyr cparse` with
  `-E`, `--skipped`, `--deps` and `--asserts`, `gyr bindgen` (the module and its
  report), `gyr link --dump` and the link
  map, `gyr size --unsafe`, `gyr prof`'s table, `--flame` and `--raw`,
  `gyr size --host` of a dynamic image or a
  host library (its loader's view read back: dynamic section, relocations,
  dynamic symbols; dylibs, binds, exports), `gyr build X.espimg` and `gyr flash
  --dry-run` of an ESP image or project: the image's and the partition
  table's dumps and the flash plan).
  The golden tests diff those dumps.
- **`assert` stays on in release builds.** Never define `NDEBUG`.
- **Errors are collected, not fatal** (`error_at`, `note_at` in
  `src/diag.h`, capped at 20). Each pass decides whether to go on. A
  `warning_at` is printed the same way and does not count as an error.

## Specs come first

`docs/roots.md`, `docs/comptime.md` and `docs/manifest.md` are the specs of
`src/roots.c`, `src/comptime.c` and `src/manifest.c`; `docs/calls.md` is the
spec of `src/calls.c` (the front end's call graph: ISR safety,
recursion, and the static check of `return e from f`, its chains and
boundaries, §5); `docs/ir.md` is the
spec of `src/ir.c` and `src/ir_lower.c` (with `return … from` lowered
to `?`'s shape, §2); `docs/passes.md` is the spec of
`src/opt.c` (the whole-program passes and `gyr size --why/--checks/--traps`;
§5.1: `src/opt_alias.c`, the roots of arrays and what changes a length)
and of `src/inline.c` (stages `flatten` and `inline`: inlining, the
awaited leaf waits copied into their tasks, slots to registers, the
clean-up, §9);
`docs/stacks.md` is the spec of `src/stacks.c` (data stacks: what a
growing array may be, the one-on-top rule and its liveness, the stack
assignment, the bounds, `[memory] data` and the split, `gyr size
--stacks`, their lowering, the write hook's tails, `std.str`);
`docs/collections.md` is the spec of std.collections (`std/collections/`:
`Ring` and `BitSet`, fixed and on every tier; the vector functions, the
heap and the hash map over the caller's growing array) and of the
language support it rests on: `#[empty]` and `T.new()` (`src/resolve.c`,
`src/check.c`, `src/ir_lower.c`), a generic struct's literal and its
arguments (`struct_lit_infer` in `src/check.c`, `Name<…> {` in
`src/parse.c`), compound assignment through `&mut`, a grow-shrink array
as a grow-only one (`assignable`), the map's `Key` bound (`bound_met`) and
its built-ins (`key_str`, `key_bits`, `key_bytes` in `src/ir_lower.c`);
`docs/enums.md` is the spec of variable-mode enums, `E..`, wherever their
code is (`src/types.c`: the type, its packed layout, `--layout`;
`src/check.c`: sequential arrays, payload names in `match`; `src/roots.c`,
`src/stacks.c`: roots and bytes; `src/ir_lower.c`: their lowering,
`next_variant` and `ir_select_variants`, the `from_bytes` walk);
`docs/async.md` is the spec of `src/async.c` (async lowering and `gyr
size --tasks`); `docs/exec.md` §14 is the spec of the full executor
(`std/exec/full`, `exec.event`'s wakers and timer queue, the sync
primitives, `with_timeout`, `join`, dynamic pools, `[std] exec`) and of
`src/events.c` (the two-waiters check, stage `events`, `gyr size
--events`), and §15 of the priority executors (`#[executor(priority =
…)]`, `exec.full`'s `prio.gyr`, the executor instances async lowering
makes, the manifest's EXECUTORS in docs/manifest.md §21, the NVIC
priorities of `gyr stack` in docs/stack.md §10.3, the executor levels of
`calls_check` in docs/calls.md §6); `docs/sim.md` is the spec of `src/sim_avr.c` (the AVR
decoder and its cycle table, the ATtiny85 simulator with its USI, the
ATmega328P's Timer1, `gyr sim` and its file formats, the WS2812 decoder
of §9.10 in `src/sim_common.c`) and of `src/sim_i2c.c` (the I2C bus and its
mock devices: the SHT40 and the AHT20), and with `docs/sim_cm.md` of
`src/sim_common.c` (what both simulators share: text files, Intel HEX,
the `.sim` script, the write hook's regions, the timeline and its VCD);
`docs/sim_cm.md` is the spec of `src/sim_cm.c`, `src/sim_cm_dec.c`,
`src/sim_cm_io.c`, `src/sim_cm_testio.c`, `src/sim_cm_prof.c`,
`src/sim_cm_v8.c` and `src/sim_cm_fp.c` (the Cortex-M
simulator: the Thumb decoder and its Cortex-M0+ cycle table, the ARMv6-M
cores, and ARMv8-M Main's Thumb-2, IT, exclusives, typed faults, stack
limits and the FPv5 single-precision FPU with lazy stacking, the M33's
cycle table, over one bus with per-region access costs, exceptions and
tail-chaining, the NVIC, SysTick, the peripheral interface, the
`.machine` record, `gyr sim --machine`, `--profile`); `docs/sim_rp2.md` is the spec of `src/sim_rp2.c` (the RP2 family's
peripheral models: RESETS, the clocks, TIMER, the IO bank and pads, the
SIO with its FIFOs, the held core's bootrom, spinlocks and divider, the
PL011, XIP_SSI with the QSPI flash behind it and the boot ROM's start
through the second stage) and of `gyr sim --target` building the machine
from a Cortex-M manifest; `docs/sim_rv32.md` is the spec of `src/sim_rv32.c`, `src/sim_rv32_dec.c`,
`src/sim_rv32_irq.c` and `src/sim_rv32_pmp.c` (the RV32 cores of the Cortex-M simulator's
machine: the RV32IMAC decoder with every compressed encoding expanded to
its base form, Zba/Zbb/Zbs/Zbkb, Zicsr and the machine-mode CSRs, traps,
`mret`, `wfi`, the flags `e`, `no_a` and `zb`, Hazard3's cycle table and
Xh3irq, the ESP32-C3's interrupt matrix and its core's cycles, an RV32
core beside an Arm core, and the machine record's `arch rv32`, `core`,
`irqc`, `timing`, `irqs` and `entry`; the PMP and `mtval`, `pmp` and `mtval` of the record); docs/rv32.md §2.1 and §4.1 are the spec of the RV32 backend on the ESP
parts (the data window and SRAM's instruction window, the interrupt
matrix's trap entry and routing, Phase 3 task 56), with docs/esp.md §12
(the application image of a compiled program, `esp_cmd_app_image` in
`src/esp_cmd.c`, `gyr flash` of a compiled project in `src/driver.c`);
`docs/sim_esp.md` is the spec of `src/sim_esp.c` (the ESP32-C3's
peripheral models: SYSTEM and the CPU clock, the GPIO matrix and IO MUX,
the UARTs, the I2C master, SYSTIMER, the USB-Serial-JTAG, register
files; §13: the SHA and AES accelerators of `src/sim_esp_accel.c` and the
random number register), of `src/sim_cm_i2c.c` (the script's I2C bus and mock sensors on
the Cortex-M and RV32 machine), of mirrored regions and of the machine
`gyr sim --target` builds from a RISC-V part's manifest, with the
ESP32-C6's HP core (§11), and its §14 of `src/sim_rom.c` (a part's mask
ROM: the ELF file `MASK_ROM`, docs/manifest.md §30, names, loaded when a
program calls into it or by `--rom`, its calls in the report, the
machine record's `maskrom`); docs/manifest.md §24-§26 are the spec of a
RISC-V part's manifest facts (`RISCV`, `MIRRORS`, `IRQ_MATRIX`,
`IRQ_ENABLES`, `RESET`, `CONSOLE`, regs.gyr from Espressif's SVD, the ESP
family's HAL files, what the RV32 backend builds for the ESP parts, §24.9;
one reader in `src/manifest.c`, one machine builder in `src/driver.c`),
of `CORES` (cores that differ, named core blocks, a core's executor from
its section) and of `POWER` (what a sleep keeps, reset on wake), and
§19 of a family a manifest states (`FAMILY`) and the ESP family's
fallback on the Arm files;
`docs/sim_pio.md` is the spec of `src/sim_pio.c` (the RP2040's PIO:
four state machines, every instruction, side-set, delay, the FIFOs with
their DMA request lines, the IRQ flags, the clock dividers on clk_sys, the
input synchroniser, pin priority; exact model steps on the Cortex-M
simulator; the RP2350's PIO v1 registers); `docs/dma.md` is the spec of
affine DMA: `hal.dma` (`std/hal/dma/`: channels claimed like pins,
buffers as claimed statics behind `hal.traits.DmaBuf`, start/done/abort,
`hal.dma.irq`'s waker slots, `hal.dma.mem`), `hal.traits`' `Dma`,
`DmaTarget`, the cache hooks, the claims of channels and statics in
`src/manifest.c`, "moved into" in `src/affine.c`, `addr_of`, and
`REQUIRES` in `src/modreq.c`; docs/sim_rp2.md §13 is the spec of
`src/sim_dma.c` (the DMA model: channels and aliases, chaining, pacing,
interrupts, abort, transfers on clk_sys through `cms_bus_access`, the
PL011's and PIO's DREQs); `docs/manifest.md` §16-§18 and
§20 (the RP2350: `ArmV8mMain`, `IMAGE_DEF`, the HAL's hooks) are the spec of the Cortex-M facts of
a manifest, the capability set `CAPS` and the tier computed from it, `gyr device list`
and `tools/svd2gyr.c`; `docs/avr.md` is the spec of `src/avr.c`, `src/avr_ra.c`,
`src/avr_rt.c` and `src/avr_out.c` (the AVR backend: instruction
selection, register allocation, the runtime, the image and its records,
the side table, `gyr build` and plain `gyr size`); `docs/thumb.md` is the spec of
`src/thumb.c`, `src/thumb_sel.c`, `src/thumb_ra.c`, `src/thumb_peep.c`, `src/thumb_rt.c` and
`src/thumb_out.c` (the Thumb backend for ARMv6-M, and ARMv8-M Main's
Thumb-2, exclusives, f32 on the FPU and the IMAGE_DEF block: the AAPCS convention,
selection, allocation, the clean-up after selection (§6.13), literal pools, branch relaxation, the startup with
the manifest's `clock_init`, the vector table, the image, records and side
table, the second stage in front of the image and its comptime
assembler `std/hal/thumb` with `std/hal/devices/rp2040/boot2.gyr` (§14),
`#[ram]`'s `.ramtext`, its startup copy and far calls (§15),
and `gyr build`/`size`/`sim` for a Cortex-M part); `docs/stack.md` is
the spec of `src/stack.c` (the worst-case stack and cycle analysis:
`gyr stack`, `gyr timing`, ISR budgets, recursion bounds, and what
`gyr sim` checks against them, for AVR and, §10, for Thumb; §10.2: code
in SRAM, the XIP bound and the ISR rule); `docs/exec.md` is the spec of the micro
executor, `std/exec/micro`, and the HAL it needs (`hal.timer`,
`hal.gpio`'s `edge`, `hal.pcint`, `hal.power`, `hal.cpu`; §13: the same on
the RP2040, the HAL's Arm files and `hal.uart`'s PL011), with the
compiler support each piece has in the specs above (`#[intrinsic]`,
defaults, borrowed arguments, unit ratios, `#[sense]`, the boot record,
`#[trap]`); `docs/fmt.md` is the spec of `src/fmt.c` (the log table and
the one decoder `gyr sim` and the monitor share) and of deferred logging:
`std.fmt`, `hal.uart`'s soft UART transmitter, `hal.usart` (the ATmega328P's USART0), `hal.uart1` (the RP2 parts' UART1 transmitter), `hal.traits.UartTx`, and
what the type checker makes of a log call; `docs/flash.md` is the spec of
`src/flash.c`, `src/flash_stk500.c`, `src/uf2.c` and `src/flash_uf2.c`
(`gyr flash`: STK500v1, the micronucleus path through avrdude, `[flash]`,
the serial port and `--monitor`, UF2 files and flashing by copy, §9) and of
`src/dap.c`, `src/flash_dap.c` and `src/flash_cdc.c` (CMSIS-DAP v1 over hidraw
and the sysfs scan, SWD and ADIv5/ADIv6, Cortex-M debug, the RP2 flash algorithm
through the boot ROM, the wrong-part check, the fake probe of `test/unit/fake_dap.h`, §10;
the monitor over USB CDC, §11);
docs/manifest.md §16.6 is the spec of a manifest's `BOOT2` and `UF2`, §16.7 of its `SWD`; the clock gyr.toml configures (`[target] device`, `clock`)
is docs/manifest.md §13, and what the backend, the micro executor and the
simulator find in a manifest by what it does (SYSTEM, TIMER0,
PIN_CHANGES, USARTS, USI, FLAGS, the hooks: no part is named in src/) is
docs/manifest.md §14; `docs/hw.md` is the spec of the hardware gate:
what the micronucleus bootloader does to an image and leaves behind, what
the backend does about it (`program.micronucleus`, `__reboot`,
`hal.cpu.restart`), the simulator's model of it (docs/sim.md §12), and
the programs and scripts of `test/hw/` (`check_heartbeat.sh`,
`usb_period.sh`, `test/hw.sh`), and in its §13 the Picos' gate (blink and
the UART echo `test/hw/echo`, `echo_host.c`, `check_echo.sh`, `echo.sh`,
`pico.sh`, `test/hw_pico.sh`, `bench/gates.txt`, `bench/sizes.md`), and in its §15 the
self-tests over USB alone (`test/hw/selftest/`, `test/hw/selftest.sh`,
`selftest_wait.c`, `hal.power.bootsel()`); `docs/drivers.md` is the spec of driver
packages (their gyr.toml, `use NAME` and `use drivers.NAME` reaching
`src/` in `src/module.c`, `ct_package_load`, `[examples]`), of `hal.usi` (the ATtiny85's
I2C master), of the ws2812 driver (`std/drivers/ws2812`: one API over
the program on PIO or the cpu engine, its two-core example, §9) and the
Phase 2 gate's evidence (docs/hw.md §14: `ws2812.sh`, `check_ws2812.sh`,
`test/drivers/ws2812/`), of the SHT40 driver (`std/drivers/sht40`) and the AHT20 driver (`std/drivers/aht20`, its stand-in on an AHT20 + BMP280 breakout), of `gyr size
--driver` and of log_temp, the third hardware program, with
`test/hw/check_temp.sh`; `docs/bytes.md` is the spec of `std.bytes`
(`std/bytes/bytes.gyr`: `to_bytes`, `from_bytes`, varint coding, COBS +
CRC-8 framing, `hal.traits.UartRx`) and of the compiler support it rests
on (`q<I,F>`, the varint value, relative links, `Pool(T, N)` and the generational
`Pool(T, N, gen)` with its `stale` trap, value generics, calls
through a trait bound, the verifier `from_bytes` is made from), with the
IR's part in `docs/ir.md`; `docs/program.md` is the spec of the
`program` construct: its header lines and body tokens in `src/parse.c`,
its handle in `src/check.c`, `src/program.c` (each body handed to
std.program at comptime and to its engine's lower and assign, engine
selection, `[program.NAME]`, `gyr check --programs`), `std/program/`
(the sequence grammar, the AST, cycle costs, `balanced`), the engine
interface and the PIO engine `std/hal/engines/pio/` (lowering, side-set
and delays, budgeting, pioasm, the handle's runtime), the cpu engine
`std/hal/engines/cpu/` (the body as cycle-counted AVR or Thumb code, the
cycle contract, too slow, the runtime; run as a burst or, by a rule or
`[program.NAME] mode`, in isr mode from a timer's compare interrupt, one
step between two waits, with its step table, the timer hooks of the
manifests and the `loadedN()` hook in `src/ir_lower.c`), the contract's check `src/contract.c`
with `stack_code_path` in `src/stack.c`, the intrinsic `run_code` in the
backends, the IR lowering of
handle calls in `src/ir_lower.c` and load's pin claims in
`src/manifest.c`, with `#[comptime]` and the comptime built-ins in
`docs/comptime.md` §7;
`docs/tools.md` is the spec of `gyr test`
(its harness, the test block, `assert`, `std/test` and its `MockI2c`,
`hal.traits.I2cBus`), of `gyr bench` (§2.9: `#[bench]`, the bench image's
counter reads in `src/a64_rt.c`, `[bench]`, `--diff`, `--json`, the fake
counter, `test/bench/`), of what `gyr check` runs and how fast, and of
`gyr fmt` (`ast_format` in `src/print.c`: the style, the comments, the
checks before writing, the rule that leaves golden inputs out);
`docs/cores.md` is the spec of `src/cores.c` and of core blocks as
separate programs: the block and its item form (an executor of its own,
`async fn main` and `#[isr]` fns inside), a program per core (`pass_reach`
per program, each program's executor `cores_exec`, `ir_link` and
`ir_merge_copies` in `src/ir.c`), interrupts on another core
(`CORE_VECTORS`, `hal.cpu.core_number()`, the dispatch stub), the statics
rule (`src/calls.c` §7), shared statics and flatness, `std/sync` (`Spsc`
on the SIO FIFO or a ring, the shared `Channel` and `Watch`, `sync.wake`),
the start method and the entry parts, and what `gyr size`, `gyr stack`,
`--tasks`, `--events`, the side table, `gyr sim` and `gyr sim --gdb`
show per core;
`docs/lsp.md` is the spec of `src/lsp.c` and `src/json.c` (`gyr lsp`: the
protocol, the bounded JSON reader and writer, UTF-16 positions, checks on
the open buffers through `diag.h`'s overlay and sink, the roots of a
check, publishing, hover and definition, `test/lsp/`, `bench/lsp.sh`);
`docs/net.md` is the spec of std.net (`std/net/`: the core's `input`,
`output` and `poll`, the task `run`, ARP, IPv4, ICMP echo, UDP, TCP's
state table and timers, the DHCP client, the handles `TcpListener`,
`TcpStream` and `Udp`), of `hal.traits.NetDevice`, of the mock devices
`std/test/net` and `std/test/loopback`, of `[memory] net` (`toml_net` and
`ct_toml_net` in `src/comptime_io.c`, `modules_configure` in
`src/modreq.c`) and of the `net` line of `gyr size` (`print_net`,
`src/thumb_out.c`), with `test/net/`;
`docs/sim_net.md` is the spec of `src/sim_net.c` (the simulator's network
device `netdev`: its registers, receive FIFO and interrupt; its hosts,
`gyr sim --net fd:N` in lockstep with the machine's time and `--net
tap:NAME` on Linux paced to the wall clock), of `SIM_BLOCKS` (docs/
manifest.md §31), of the RP2350's `simnet.gyr` and `hal.netdev`, and of
`test/net/netclient.c` and `test/net/host/` with the CI job `net-tap`;
`docs/deps.md` is the spec of `src/deps.c` (`[deps]`: path and git
dependencies, `use drivers.x` reaching them first, the git cache, the
`[[dep]]` entries of `gyr.lock`, `--locked`, `gyr check --deps`, and
the one spec of a package's `requires` and `tier`: their grammar, the
tier presets, and the check against a manifest's `CAPS`, docs/manifest.md §17), and
docs/manifest.md §15 of `#[reset(V)]`;
docs/manifest.md §24.10 is the spec of a part's second core section (the
`NAME.riscv.gyr` files `[target] arch` and `--target PART-riscv` select in
`src/module.c` and `src/driver.c`, `LAUNCH`, the RP2350's Hazard3 cores),
and docs/hw.md §17 of the Pico 2 in RISC-V mode (`test/rp2350_riscv/`,
`test/hw/rp2350-riscv/`);
`docs/fmt.md` §9 is the spec of the Tier 1 buffer formatter
(`std/fmt/write.gyr`: `fmt.write`, `fmt.text`, the Writer's conversions;
format calls, `format_call` in `src/check.c` and `fmt_piece` in
`src/fmt.c`; the capability rule that refuses it on a part without
datastacks, in `src/manifest.c`; `test/fmt/write/size.sh`);
docs/fmt.md §10 is the spec of the decoder in Gyr (`std/fmt/decode/`,
the bridge under `GYR_DECODER` in `src/fmt.c`, `fmt_table_bytes`) and of
meson.build's bootstrap, §11 of floats (`std/fmt/ryu/`, `std/fmt/float/`,
`tools/ryu_tables.c`, `format_arg`'s f32 and f64 and `float_call`) and of `fmt.sink`, with
`test/fmt/decoder/` and `test/fmt/ryu/`; docs/export.md §11 is the spec of shared libraries on the hosts
(`.so`, `.dylib`, the lazy start `__gyr_lib_start`), and docs/host.md
§19 of the imports that make an image dynamic (`[c] shared`, `LIBS`,
`elf64_print_dynamic`, `macho_print_dynamic`); docs/export.md §10 is the spec of
the AArch64 backend's library mode (`src/a64_lib.c`, `export_write_host`,
`build_host_lib`);
`docs/http.md` is the spec of `std.http` (`std/http/http.gyr`: the request
reader and its views over the task's buffer, keep-alive, the response
writers, chunked responses, the client), of `std.stream` (the transport
trait `std.net`'s TcpStream implements) and `std.test.pipe` (a stream in
memory), of the corpus and scripts of `test/http/`, and of a constant
that names a variant as a pattern (`pat` in `src/ir_lower.c`), with a
`[T]` constant's length in docs/comptime.md §4;
`docs/encoding.md` is the spec of std.encoding (`std/encoding/`:
`encoding.num`'s integers and decimals to binary64, Eisel-Lemire over
`tables.gyr` with `slow.gyr`'s exact path, the f64 and its bits;
`encoding.json`'s parser, tape, values and options, `encoding.json.scan`'s
eight-byte string scan, `encoding.json.write`; `encoding.toml`'s parser,
tree, rules, values and datetimes, `encoding.toml.write`), of
`tools/pow5_tables.c`, and of `test/encoding/` and `bench/encoding/`;
`docs/tls.md` is the spec of std.tls (`std/tls/`: TLS 1.3 as server and
client over any `std.stream.Stream`, the record layer, the key schedule,
the handshakes, the X.509 parser, the primitives with the new
constant-time P-256 and what is and is not constant-time, keys and
certificates as wire structs, `tls.mem` and `[memory] tls`), of the
feature flag it is behind (`[std] features`' table form, a module's
`FEATURE` in `src/modreq.c`, `ct_toml_features` and `ct_toml_tls` in
`src/comptime_io.c`), of the `tls` line of `gyr size` (`print_tls` in
`src/thumb_out.c`, `src/a64_out.c`), of `std.test.pipe.wire`, os.sys's
`random`, and of `std/tls/tests/` and `test/tls/`;
`docs/debug.md` is the spec of `src/elf.c`, `src/dwarf.c`, `src/elf_read.c`,
`src/debug.c`, `src/gdbstub.c` and `src/dap_gdb.c` (the ELF file beside every image and
its DWARF 5 lines, ranges and Arm frames, the line records the backends
keep per instruction, `gyr debug` with its init script, register helper,
`--decode`, `--dump` and its checks, `gyr sim --gdb`, and the gdb server in front of a
CMSIS-DAP probe, §12; and §14, Phase 4 task 85, of `src/host_dbg.c` and `src/dwarf64_read.c`: the host images' DWARF (every Gyr type, variables where the allocator put them, async state structs and the await chain as inlined subroutines), in the ELF64 file or a dSYM beside a Mach-O, gyr debug's printers, `gyr debug` and `--dump` of a host program, `test/debug/host.sh`);
`docs/crypto.md` is the spec of `src/sha256.c`, `src/rsa.c` and `src/crypto.c` (the
host's cryptography: SHA-256, the fixed-limit bignum and its Montgomery
exponentiation with what is constant-time and what is not, RSA keys from
PEM, RSASSA-PSS, the signature block of Espressif's Secure Boot V2, and
`gyr crypto`);
`docs/cparse.md` is the spec of `src/cpp.c`, `src/cparse.c`,
`src/cparse_dump.c`, `src/cparse_hdrs.c` and `src/cparse_cmd.c` (the
bundled C preprocessor and declaration parser behind `src/cparse.h`: the
directives and macro expansion, the search path with `[c] headers` and
the bundled headers, the declarations read and how the rest is skipped,
the four C ABIs and a part's from its manifest's arch, struct, union and
bit-field layout, macros as constants, `gyr cparse` and its dumps, the
limits, `test/cparse/`);
`docs/bindgen.md` is the spec of `src/bindgen.c` (`gyr bindgen`: the
C parser's declarations as a Gyr module, `c` structs, enums with their
values and the integer they cross as, aliases, constants, the
unsupported comments and the report; `use c.NAME` generating the module
of a header of `[c] headers` at compile time, `[c] defines`, the
`[[header]]` entries of gyr.lock and their refusal under `--locked`,
`test/bindgen/`);
`docs/link.md` is the spec of `src/link.c`, `src/link_reloc.c`,
`src/link_dump.c` and `src/link_cmd.c` (the archive reader and
relocation linker behind `src/link.h`: `ar` archives in both formats,
ELF32 relocatable objects, the three regions a section goes to, the
archive walk, weak, common and COMDAT symbols, the unresolved listing,
the Thumb and RV32 relocations applied or refused by name,
`R_RISCV_ALIGN`, a backend's image step, `[c] archives` and `objects`
with their hashes in gyr.lock, `gyr link`, the linked objects' lines
of `gyr size`, the fixtures and `test/link/run.sh`);
`docs/cabi.md` is the spec of the C boundary wherever its code is
(`extern "C"` blocks and raw pointers in `src/parse.c`; what crosses,
`c` layout from the C parser's ABI tables, `#[c_callback]` and
`#[stack_bound]` in `src/types.c` and `src/check.c`; the callback as a
boundary of `return … from` in `src/calls.c`; extern functions and
`fnaddr` in `src/ir_lower.c` and `src/ir.c`; callbacks as entry points
and the link to a fixed point in `src/opt.c`; `src/cabi.c`: `[c]`, a
program's link, `gyr size --unsafe`; the Thumb call stub and image in
docs/thumb.md §17; the C stack bound of `gyr stack` in docs/stack.md
§12);
`docs/export.md` is the spec of C-ABI export wherever its code is (`pub
extern "C" fn` in `src/types.c`, `src/calls.c`, `src/ir_lower.c`; the
names C sees, `cabi_names` in `src/cabi.c`; a library's roots in
`src/opt.c`), of `gyr build --lib` (`src/export.c`: the archive, the
header, the summary), of the Thumb backend's library mode (docs/thumb.md
§18, `src/thumb_lib.c`: the relocatable object) and of the object and
archive writer `src/elf_obj.c`, with `test/export/` and
`test/hw/export.sh`;
`docs/esp.md` is the spec of `src/esp_image.c` (the ESP32-C3's and -C6's
chip table, the application image's writer, reader and dump: header,
extended header, segments, the padding that keeps flash-mapped segments
congruent modulo 64 KB, checksum and appended SHA-256; the partition
table with its MD5 entry), of `src/md5.c`, of `src/blobs.c` (`[c] blobs`
of gyr.toml and the `[[blob]]` entries of `gyr.lock`, refused when the
file is not the one recorded, `--locked`), of `src/flash_esp.c` (SLIP,
the ROM loader's commands, esptool's reset sequences for the
USB-Serial-JTAG, the chip's identification and refusal, the watchdogs,
the uncompressed flash, the MD5 verify) and of `src/esp_cmd.c` (`gyr
build X.espimg`, `gyr flash` for an ESP project, an image or files at
offsets, `[esp]` and `[partitions]` of gyr.toml, the flash plan), with
the fake ROM loader of `test/unit/fake_esp.h`, `test/esp.sh` and
`test/hw/esp32c3/`; docs/esp.md §13 is the spec of `src/esp_secure.c`
(images signed for Secure Boot V2: what a signature covers, the secure
padding of an application and the 0xFF of a bootloader, the signature
sector with up to three blocks, appending, the sector read back and
verified, the signing key's file and its mode) and of `--secure` in
`src/esp_cmd.c` (`gyr build --secure`, `gyr flash --secure`, `[secure]
key`, the verify command), with what must be signed and the eFuse facts
task 67's other steps need (§13.7, §13.8), `test/esp/espsecure.sh` and
`test/hw/esp32c3/secure.sh`;
docs/esp.md §14 is the spec of `src/fuse.c` (`gyr fuse`: the eFuse
read through the ROM loader's READ_REG by `esp_read_regs`, decoded by the
manifest's `EFUSE_TABLE`, the dump, the dry run's checks and
consequences, no burn mode, `flash_esp.c`'s refusal of a write into an
eFuse controller's window, and step three's deferral, §14.6), with
`EFUSE_TABLE` in docs/manifest.md §29, the fake ROM loader's eFuse,
`test/fuse.sh` and `test/esp/espefuse.sh`;
`docs/accel.md` is the spec of accelerated traits (`src/accel.c`: the
trait modules' `ACCEL` and `#[accel]` functions, the manifest's `ACCEL`,
`[accel]` of gyr.toml, the engines `hal.accel.ENGINE` and their claims,
the redirection in `pass_reach`, `gyr size --accel`, `hw.has` and
`requires = ["accel.X"]`), of std.crypto.sha256, std.crypto.aes128,
std.crypto.rng, std.math.crc32 and std.hw, and of the engines in
`std/hal/accel/`, with docs/sim_rp2.md §13.4 (the DMA sniffer) and §14
(`src/sim_accel.c`: the RP2350's SHA-256 block and TRNG);
`docs/rv32.md` is the spec of `src/rv32.c`,
`src/rv32_sel.c`, `src/rv32_ra.c`, `src/rv32_rt.c`, `src/rv32_out.c`
and `src/rv32_lib.c` (the RV32 backend: selection with M, A or the masked read-modify-write,
Zba/Zbb/Zbs, the ILP32/ILP32E convention, the allocator over the
manifest's registers, the trap entry and Xh3irq's jump table, the
startup, the compressed forms and relaxation, the records, the listing,
the RISC-V ELF and frames in `src/elf.c` and `src/dwarf.c`), with
docs/manifest.md §24 (a RISC-V part's facts, `IRQ_ENABLES`, `RESET`, the
test parts) and docs/stack.md §12 (`gyr stack`, `gyr timing` and
`--profile` on RV32); its §14 is the spec of C objects linked into an
RV32 image (the call stub, gp and tp) and its §15 of a library's object;
`docs/wifi.md` is the spec of the ESP32-C3's Wi-Fi and the web-server
gate (`std/hal/arch/riscv/esp_wifi/`: the binding with `wifi.join` and the
`NetDevice` over the driver's raw frames, its link logic `link/`, its ISRs
`isr/`, the Wi-Fi table's C half `c/wifi.c` with `c/idf/`, the bindgen
header `include/`; the layer's additions for that table; `std/wpa/`, the
WPA2-PSK supplicant; the Wi-Fi archives of `vendor/esp32c3/`; the gate's
program `test/hw/esp32c3/web/` and its suite twin `test/http/gate/`;
`http_host.c`, `http.sh`, `test/hw/check_http.sh`; `test/wifi/`);
`docs/blob_osi.md` is the spec of the blob OS layer and the BLE binding
(`std/hal/arch/riscv/esp_osi/`: the OSI table's C half `c/` with its stack
switch and stub PHY, the `#[c_callback]` surface over the full executor,
its tables `objects/`, the controller's ISRs `isr/`;
`std/hal/devices/esp32c3/osi.gyr`; `std/hal/arch/riscv/esp_ble/` with its
`use c.esp_ble` header; `std/drivers/ble/` and `hal.traits.Hci`; the
vendored archives and ROM symbol files of `vendor/esp32c3/`;
`test/blob_osi/`, `test/hw/esp32c3/ble.sh`), with docs/link.md §11-§12
(symbol files, `[c] blob_heap`) and `#[c_leaf]` in docs/cabi.md §7;
`docs/beacon.md` is the spec of the BLE beacon gate (Phase 3 task 61:
the projects `test/hw/esp32c3/beacon/` with doc.pdf's `common` package and
`beacon_sleep/`, each with its simulator program, `test/hw/esp32c3/beacon.sh`, `check_beacon.sh` and
the committed simulator log), with `gyr size`'s `gyr code` line in
docs/link.md §8.1 (`cabi_print_gyr` in `src/cabi.c`), the decoder's
frames in docs/fmt.md §6.1 (`fmt_decoder_frames` in `src/fmt.c`,
`--frames` of `gyr sim` and `gyr flash --monitor`) and drivers.ble's
`init` and `set_payload` in docs/blob_osi.md §7;
`docs/security.md` is the spec of `src/guard.c` and of the guards
(`[security] mpu = "guard"`: the region table from the layout, its ARMv8-M
MPU encoding, `__mpu` and `__guard` in `src/thumb_rt.c`, the data stacks'
guards in `src/stacks.c`, the limits in `src/stack.c`, `gyr size --mpu`,
a guard trap in `gyr sim` and `gyr test`, and the RISC-V half, §10:
`guard_encode_pmp`, the stack guard's depth, `__pmp` and `__guard` in
`src/rv32.c` and `src/rv32_rt.c`), with `PROTECT` in docs/manifest.md §28 and the
simulator's MPU, `src/sim_cm_mpu.c`, in docs/sim_cm.md §5.1;
`docs/power.md` is the spec of `src/power.c` (a reset-on-wake sleep typed
`never`, `in R` of a static and the kept statics' addresses, the warning
for a static such a sleep forgets), of `hal.power` on the ESP parts
(`std/hal/power/power.esp.gyr`) and of the startup's kept statics with
`WAKE_RESET` (docs/manifest.md §26); docs/cores.md §11 is the spec of
`src/loaded.c` (a core another core loads: its program an image of its
own, `core.NAME`, `core.NAME.start()` and the built-in `core_load`,
`std/hal/lp/`, `std/sync/sync.esp.gyr`), with docs/rv32.md §16
(`rv32_build_view`), docs/manifest.md §25.1 (`LOADED_CORES`, `CORE_NAME`)
and docs/sim_esp.md §15 (`src/sim_esp_lp.c`: deep sleep, the C3's RTC_CNTL,
the C6's PMU, LP timer, LP pins, the LP core);
`docs/host.md` is the spec of `src/host.c` and of host manifests (Phase 4:
`hal.hosts.NAME` in `std/hal/hosts/NAME/`, which holds manifests and
nothing else, the schema `hal.host` in `std/hal/host/host.gyr`, `--host` and
`[target] host`, the host table of `gyr check --manifest`, `gyr host
list`, `host_check`'s validation, the 64-bit front end and the C ABIs
`aarch64`, `lp64`, `sysv64` and `win64` of `gyr cparse`, the Phase 4
tables of gyr.toml, `tools/syscall2gyr`, `test/host/`; the boundary's
calls lowered to `syscall`/`import` built-ins, §9; `gyr build`, `size`,
`run` (with `--until`, `--statics` and the container command) and `sign`
for a host, §10-§11, in `src/driver.c`; the native corpus
`test/host_corpus.sh`, §12; data stacks, the root checks and the guard
pages on a host, §13: the data stacks as reservations of address space
(task 73: each stack's reservation, its guard the bound, the address-space
check against `HOST.va_bits`, `gyr size --stacks`' reservations and
measured high-water marks) in `src/stacks.c`, its `usize`
tops and no compares in `src/ir_lower.c`, the sites `roots_check` keeps and
`--no-root-check`'s quiet pass in `src/roots.c` (docs/roots.md §12), the
`root_check` intrinsic, and `_start`'s `MAP_NORESERVE` mapping,
`__gyr_root_check`, `__gyr_root_where`, `__gyr_sigsegv`,
`__gyr_stacks` and the main stack's bound in `src/a64_rt.c`,
`.gyr/stacks/last.txt` in `src/driver.c`, `test/host/roots/`,
`test/host/reserve/`, `test/stacks/host.sh`), with docs/tools.md §2.8 (`gyr test` on a
host: the test image of `src/a64_rt.c`, its trap's test line, `test_host`
in `src/driver.c`, `test/testing/host/`), and of the process built-ins
and the arguments (§9.1, §10.1: `hal.host`'s `exit` (the IR's `exit`,
docs/ir.md §4), `mem_u8`, `mem_word`, `addr`, `addr_of`, `ARGS`;
`__gyr_exit` and `_start`'s argc, argv and envp in `src/a64_rt.c`),
`VARIADIC` (§9, `a64_import_fixed`), `gyr run --watch` (§10.2) and a
host's family files (§14, docs/manifest.md §19: `host_family` in
`src/driver.c`, `family_parent` in `src/module.c`), and of the Goose
benchmark (§15: `bench/goose/`, its ports, sizes, Goose's lines, `run.sh`,
`wall.c`, `results.md`), of `opt = "speed"`'s passes (§17:
`src/opt_speed.c`, its jump threading `pass_thread`, the checks again
after its CSE, `opt_checks_again`, its loop versioning `pass_version`
with `opt_ranges_build`, slices across loops, narrow values in 32 bits,
`gyr ir --after speed`) and of the host speed gates (§20:
`bench/host/run.sh`, `runner.c`, `goose_cpp.txt`, `speed/` with its C and
C++ fixtures, `results.md`); docs/exec.md §16 is
the spec of the full executor on a host (`std/exec/event/event.host.gyr`,
`clock.host.gyr`, `std/exec/full/start.host.gyr`,
`std/hal/timer/timer.host.gyr`, `std/hal/timer/tick/tick.host.gyr`, the `main_end` hook of `src/async.c`,
the executor's loading for a host in `src/driver.c`); `docs/os.md` is the
spec of `std.os` (`std/os/`: `os.sys` per OS, the wake source
`os.wake` with its `WakeSource` trait and its operations' table,
`os.wake.linux`, `os.kqueue`, `os.uring` (io_uring, §3.4), `os.epoll`,
`os.file`, `os.dir`, `os.mmap`, `os.socket`, `os.socket.tcp`,
`os.socket.udp`, `os.process`, `os.clock`, `os.env`, `os.stdio`,
`os.signal`; a module's `PENDING` reason in `src/modreq.c`; std.net's
host files, §12; `[target] wake`, `--wake` and `hal.host.wake_ring` in
`src/host.c`, `src/comptime_io.c` and `src/ir_lower.c`, §3.4; the echo
of §3.5 with netclient.c's socket mode), with `test/os/` and
`test/uring/`;
`docs/prof.md` is the spec of `gyr prof` and `gyr build --prof`
(`cmd_prof` and `prof_config` in `src/driver.c`; `src/prof.c`: the
samples read, attributed to source functions, tasks and threads, and
printed), of the profiling image's runtime (`HOST_OPT_PROF`:
`src/a64_prof.c`, `src/x64_prof.c`, called from `src/a64_rt.c`,
`src/x64_rt.c` and `src/x64_threads.c`) and of the task pointer the
async lowering stores (`e_prof_task` in `src/async.c`), with
`test/prof/`;
`docs/threads.md` is the spec of `src/threads.c` and of threads on a host
wherever their code is (a `#[thread]` fn's program: `pass_reach`,
`ir_link`, `pipeline`; the statics rule, naming and flat queues of
`check_thread_progs` in `src/calls.c`; `thread_intrinsic` in
`src/ir_lower.c`; statics through the TLS base, the descriptors and the
thread runtime in `src/a64.c`, `src/a64_sel.c` and `src/a64_rt.c`;
`std/thread/` and `std/thread/blocking/`; `[threads]`; `test/threads/`,
`bench/goose/mandel.gyr`), with docs/host.md §18;
`docs/hal_linux.md` is the spec of `hal.linux`, the hosted HAL (`std/hal/linux/`: the ioctl layer and the trait
`Ioctl` with `Spot`, `hal.linux.offload` on thread.blocking, `gpio` over the GPIO v2 ioctls, `i2c` over I2C_RDWR
and I2C_SMBUS, `spi` over SPI_IOC_MESSAGE, `tty` over termios), of the manifests' `sys_ioctl`, of
`hal.traits`' `OutputPin`, `InputPin` and `SpiBus`, of the host capability set's refusals, and of
`test/hal_linux/` with CI's `hal-linux` job;
`docs/shader.md` is the spec of the `shader` construct wherever its
code is (`parse_shader` in `src/parse.c`; the bindings, stage headers and
handle in `src/check.c`, the `gpu` layout's std430 rules `LAY_GPU` and
`Shader<S, Loaded>` in `src/types.c`; a handle's `bind` in `src/roots.c`;
`src/shader.c`: the Header and tokens handed to std.shader, the varying
contract at a draw, the bindings bound before a dispatch, the engine and
its generated source; the second pass of `front_end` in `src/driver.c`;
the handle's calls in `src/ir_lower.c`; `std/shader/`: the Lane Gyr
grammar, the lane AST and its refusals, `gyr check --shaders`; the
CPU-lanes engine `std/hal/engines/cpu_lanes/`; `gyr size --shader`;
`test/shader/`);
`docs/gpu.md` is the spec of std.gpu and the Vulkan and Metal engines (`std/gpu/`:
the device, buffers, textures, the frame, the `Surface` trait, the fence
wait thread `wait.macos.gyr`, the backend `gpu.vulkan` and the binding
`gpu.vk`; `std/hal/engines/spirv/`: the SPIR-V module writer, its
disassembler, the lane AST's lowering, the handle's generated source;
`hal.host.size_of` and `prof_gpu`; `gyr prof --gpu` in `src/driver.c`
and `src/prof_gpu.c`; `test/spirv/`, `test/hw/gpu/`), and in its §10 of
the Metal engine `std/hal/engines/msl/` (the lane AST to MSL, the
handle's source), the backend `gpu.metal` over the Objective-C binding
`gpu.objc`, the host manifest's `GPU` (`hal.host.GpuEngine`, `read_gpu`
and `host_add_gpu_libs` in `src/host.c`), the module name `gpu.backend`
(`find_module_named` in `src/module.c`, `gpu_backend_of` in
`src/driver.c`), `[shader] engine` and `--shader-engine`
(`shader_pick_engine` in `src/shader.c`, docs/shader.md §11.1), and
`test/msl/`; its §10.8 of render targets, depth, texture readback and
`submit()` on both backends, its §10.9 of the conformance tests
`test/gpu/` and the audit of every construct on every engine, its §11
of std.gpu over the CPU-lanes engine (`std/gpu/cpu/`, `hal.host.view_as`,
`os.sys.map_anon`); docs/cabi.md §4.1 is the spec of `#[link_name]` and §4.2
of the AArch64 backend's HFAs (`a64_hfa` in `src/a64.c`);
`docs/simd.md` is the spec of std.simd, `#[dispatch]` and `f64`
wherever their code is (§12: `src/vectorize.c`, the stage vectorize; `simd<T, N>`, `mask<T, N>` and type functions
used as types in `src/types.c`; the operators and methods in
`src/check.c`; `std/simd/`, `std/cpu/`; their lowering, `synth_dispatcher`
and `cpu.has` in `src/ir_lower.c`; the intrinsics `simd`, `cpu`,
`call_ptr` in `src/ir.c`; `src/simd.c`: the feature tables, the stage
`simd` with its splits and scalar fallbacks, `simd_check`; NEON in
`src/a64_simd.c`, SSE2/SSE4.2/AVX2 in `src/x64_simd.c`, `__gyr_cpu` in
`src/a64_rt.c` and `src/x64_rt.c`; `bench/simd/`, `test/simd/`);
`docs/x64.md` is the spec of the x86-64 back end, `src/x64.c`,
`src/x64_enc.c`, `src/x64_ra.c`, `src/x64_sel.c`, `src/x64_rt.c` and
`src/x64_out.c` (the table-driven encoder and disassembler, the System V
and Win64 conventions, allocation, selection, the startup, branch
relaxation and the ELF64 image), and of the Linux x86-64 host manifest
`std/hal/hosts/linux_x86_64/`; `docs/pe.md` is the spec of `src/pe.c` (the
PE32+ executable and DLL writer, its checksum, `.pdata`/`.xdata` unwind
records, reader and dump); `docs/windows.md` is the spec of the Windows
x86-64 host wherever its code is (the manifest `std/hal/hosts/windows_x86_64/`;
the Win64 boundary in `gen_host_call`, `src/x64_sel.c`, and the outgoing area
and stack probes in `src/x64.c`; `src/x64_win.c`: the runtime's primitives over
kernel32, `_start`'s Windows steps, the vectored exception handler, the
unhandled-exception filter, the console control handler and its lock, the
signal events another process sets, threads over `CreateThread` and a TLS
slot, the PE32+ image and its unwind records, a C function's Win64 call
(`x64_win_compute_abi`) and the Win64 thunk of callbacks and exports, a DLL
with its export directory, `--debug`'s DWARF sections and COFF symbols, gyr
prof's timer thread; `#[link]` in `src/types.c`, `src/ir_lower.c` and
`host_backend_flags`, `src/driver.c`, with docs/cabi.md §1.1;
std.os's Windows files `sys.windows.gyr`, `env.windows.gyr`, the IOCP wake source
`std/os/iocp/` over AFD polls, std.thread's `os.windows.gyr` and
`blocking.windows.gyr`; `GYR_WINDOWS` in `src/driver.c` and the runner
`test/windows/` with `remote.sh`, `runner.sh`, `runner.ps1`, `winrun.c`); `docs/dwarf64.md` is the spec of
`src/dwarf64.c` (the 64-bit DWARF 5 encoder of the host images, docs/debug.md §14); `docs/cache.md` is the spec of `src/cache.c` (the
content-addressed cache under `.gyr/cache/`: on and off, the store, its
keys and the compiler's tag, entries, poisoning, atomic writes, the byte
coding), of the root pass's use of it (`src/roots.c` §7: units, keys,
payloads, the replay, held messages and the run without the cache;
`diag_hold` in `src/diag.c`), of `--cache`, `--no-cache` and `GYR_CACHE`
(`open_cache` in `src/driver.c`), of the build-time gates (`bench/cache/`,
`test/cache/`) and of the speed work that met them (§8: `find_recursion`
in `src/inline.c`, `mconst_run`'s worklist in `src/opt.c`, the module memo
in `src/module.c`, keywords in `src/lex.c`, `program_find_proj` and the
one load in `src/driver.c`). When the code and its spec disagree, the code is wrong,
or the spec is changed first, in the same commit.

## Tests

- **Golden cases** are `test/**/*.gyr` and `test/**/*.sim`. The first line
  names the command, as in `// gyr: check --comptime`, or for a
  simulator script `# gyr: sim prog.hex --vcd -` (the case itself is
  passed last, so it is the script). The runner (`test/golden.sh`, POSIX
  sh, like every script in the tree) runs it from the case's directory
  and compares stdout, stderr and the exit code with `<case>.expected`.
- **Expected errors** are annotated in the source:
  `// error@+1: message` (or an absolute line). The runner requires
  exactly those errors on those lines, and no others. In a `.sim` script
  the annotation goes in a comment: `# // error@+0: message`.
- **Simulator tests** (`test/sim/`, docs/sim.md §11): `isa.txt` is the
  table of single-instruction tests `test_sim` runs, with expected values
  worked out from the instruction set manual, never copied from the
  simulator; the `.sim` cases run the `.hex` programs beside them, whose
  assembly source (`.s`) is committed too and assembled with
  `test/sim/assemble.sh`. Nothing in the suite needs avr-binutils: commit
  the `.hex`. A case that states timing should say in its comment how
  the cycles were worked out, and assert them with `expect`.
  The Cortex-M simulator's are the same in `test/sim/cm/` (docs/sim_cm.md
  §11): `isa.txt` run by `test_sim_cm`, values from the ARMv6-M ARM's
  pseudocode; programs assembled by `test/sim/cm/assemble.sh` (the GNU Arm
  toolchain), the `.hex` committed.
  The RP2040's models are tested the same way in `test/sim/rp2/`
  (docs/sim_rp2.md §10), on the machine of the RP2040's manifest.
  The RV32 cores' are the same in `test/sim/rv32/` (docs/sim_rv32.md
  §11): `isa.txt` run by `test_sim_rv32`, values from the RISC-V
  specifications and the Hazard3 documentation; programs assembled by
  `test/sim/rv32/assemble.sh` (Homebrew LLVM), the `.hex` committed.
  The PIO's in `test/sim/pio/` (docs/sim_pio.md §10): `pio.txt` run by
  `test_sim_pio`, values from the RP2040 datasheet's chapter 3; programs
  assembled by `test/sim/pio/assemble.sh`; `timing.sh` over their VCD.
- **Round trip.** Every `.gyr` file in `test/` that is not a syntax error
  case (a `lex`, `parse` or `fmt` test with error annotations) must parse, print
  and parse again to the same tree. So a semantic test must be
  syntactically valid. `gyr fmt`'s layout of it must parse to the same
  tree too.
- **Type tests** (`test/types/`) are named `ok_*` (must pass) or `err_*`
  (exactly one annotated error). Keep the two halves balanced.
- **IR tests** (`test/ir/`) are `gyr ir --verify` dumps; `test_ir` fails
  if some opcode or intrinsic appears in none of them, and
  `test/ir_corpus.sh` lowers every accepted `check` case of the suite.
- **`gyr test`** runs `#[test]` functions in the simulator
  (docs/tools.md §2). The standard library's tests are in
  `std/<module>/tests/*.gyr`; `test/run.sh` runs them all (`gyr test
  std`). Golden cases of the command are in `test/testing/`, of `gyr fmt`
  in `test/format/`.
- **Formatting.** Every `.gyr` file in the tree is formatted (`test/fmt.sh`,
  a CI job), except the golden inputs of `lex`, `parse` and `fmt`
  (docs/tools.md §4.3). Run `FIX=1 test/fmt.sh` after editing Gyr code.
- **LSP sessions** (`test/lsp/*.lsp`, docs/lsp.md §7) are scripts of
  messages for `gyr lsp` (`open`, `change`, `close`, raw JSON), run by
  `test/lsp.sh` against their `.expected`; the programs they open are
  golden `gyr check` cases too.
- **C headers** (`test/cparse/`, docs/cparse.md §9) are golden cases like
  the `.gyr` ones, with the command in a `//` comment on their first line;
  those under `inc/` are what cases include. A case of `decl/`, `layout/`
  or `const/` is valid C, so that `test/cparse/abi_check.sh` can have the
  targets' compilers check its numbers. `test/cparse/vendor/` holds
  third-party headers as test inputs, each tree with its licence, copied
  by `vendor/fetch.sh`; nothing of them is compiled into `gyr`.
- **Unit tests** are `test/unit/test_*.c`, using `test/unit/check.h`.
  meson builds every one listed in `meson.build`'s `unit_tests`; give a
  new one its name there and its arguments in `test/run.sh`.
- **No hangs, no leftovers.** A script that talks to a FIFO, a pty, a
  socket or a peer in the background sources `test/timeout.sh` and runs
  through `bounded SECS CMD` and `reap PID SECS`, so a failing `gyr`
  fails its test instead of hanging the suite; a test builds into a temp
  directory or with `-o /dev/null`: after `./test/run.sh`, `git status`
  shows no new file.
- **Coverage floors** are in `test/coverage.sh`: at least 90 % of the lines
  in `src/` as a whole and at least 70 % in every file. Raise them as the
  suite grows; never lower them.

## Done

A task is finished when a command exits 0, or a script measures a number
and commits it. "I ran it and it looked right" is not done. When you fix a
bug, add the golden case that would have caught it.
