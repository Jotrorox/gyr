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

| | program | ATtiny85 | RP2040 | RP2350 | line | measured by | enforced by |
|---|---|---:|---:|---:|---:|---|---|
| `blink` | Blink: the LED on GPIO25 every 500 ms, flashed by copy (`test/hw/rp2350/blink`, `test/hw/rp2040/blink`) | 26 (`bench/blink.mt`; Phase 1's line, 120) | 500 | **264** | 400 | `mote size test/hw/rp2350/blink` | `test/rp2350/run.sh` |
| `echo` | UART echo with ring buffer, on the full executor, the parts' default (`test/hw/echo`; docs/hw.md §13) | — (soft UART over USI, line 400: not built) | 1076 | **864** | 900 | `mote size test/hw/echo --target rp2350` | `test/rp2350/run.sh` |
| `echo_micro` | the same echo on the micro executor (two cooperative tasks and one interrupt: the micro executor's kind of program) | — | 1008 | 820 | — | `mote size test/hw/echo --target rp2350 --exec micro` | — |
| `three` | 3 cooperative tasks + 2 ISRs, on the full executor (`test/exec/full/three/three.mt`) | — (line 400, micro executor) | 2412 | **2188** | 3072 | `mote size --target rp2350 three.mt` in `test/exec/full/three` | `test/exec/full/run.sh` |
| `gate` | WS2812 on 2 cores, 16 LEDs: the Phase 2 gate (task 42, docs/hw.md §14), the concept's two-core example `std/drivers/ws2812/examples/two_cores.mt`: core 1 drives the strip through the ws2812 driver (PIO) from the `Spsc` core 0's animate task fills and logs each frame, core 0's console task echoes UART0; per core on the RP2350: core 0 1652, core 1 840, shared 452; on the RP2040: core 0 1700, core 1 832, shared 636 | — | 3168 | **2944** | 4096 | `mote size std/drivers/ws2812/examples/two_cores.mt` | `test/rp2350/run.sh`, `test/drivers/ws2812/run.sh` |
| `rehearsal` | the gate's first rehearsal `test/rp2040/gate` (one core, the micro executor, a data stack, a log) | — | 1876 | 1548 | 4096 | `mote size test/rp2040/gate --target rp2350` | `test/rp2350/run.sh` |
| `rehearsal_full` | the rehearsal on the full executor | — | 2176 | 1864 | 4096 | `mote size test/rp2040/gate --target rp2350 --exec full` | `test/rp2350/run.sh` |
| `two_cores` | the rehearsal on two cores (`test/rp2350/two_cores`, docs/cores.md §10): core 0 an animate and a console task on the full executor, core 1 driving 16 WS2812 pixels by PIO from the `Spsc` ring core 0 fills; line per core in `mote size` | — | 3048 | **2820** | 4096 | `mote size test/rp2350/two_cores --target rp2350` | `test/rp2350/run.sh` |

## The five bench programs against C

`bench/*.mt` (ATtiny85), `bench/rp2040/*.mt` and `bench/rp2350/*.mt` against the
same programs in C (`bench/c/`) built with avr-gcc and arm-none-eabi-gcc -Os, as
`bench/size.sh` says; the RP2040's column leaves the second stage out on both
sides. The ratio is Mote / C. The notes on what makes each difference are in
`bench/sizes.txt`.

| program | ATtiny85 | avr-gcc | ratio | RP2040 | arm-gcc | ratio | RP2350 | m33-gcc | ratio | RV32 | rv-gcc | ratio | no C | rv-gcc | ratio | no Zb | rv-gcc | ratio | RV32E | rv-gcc | ratio |
|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| blink | 26 | 80 | 0.33 | 244 | 300 | 0.81 | 264 | 276 | 0.96 | 340 | 264 | 1.29 | 392 | 352 | 1.11 | 340 | 266 | 1.28 | 344 | 270 | 1.27 |
| counter | 30 | 80 | 0.38 | 256 | 332 | 0.77 | 264 | 296 | 0.89 | 360 | 274 | 1.31 | 424 | 376 | 1.13 | 360 | 276 | 1.30 | 364 | 280 | 1.30 |
| uart | 114 | 162 | 0.70 | 366 | 442 | 0.83 | 382 | 394 | 0.97 | 518 | 438 | 1.18 | 618 | 598 | 1.03 | 514 | 442 | 1.16 | 538 | 434 | 1.24 |
| checksum | 76 | 120 | 0.63 | 304 | 384 | 0.79 | 316 | 340 | 0.93 | 424 | 324 | 1.31 | 496 | 432 | 1.15 | 424 | 328 | 1.29 | 428 | 332 | 1.29 |
| debounce | 34 | 90 | 0.38 | 292 | 356 | 0.82 | 308 | 308 | 1.00 | 416 | 312 | 1.33 | 488 | 428 | 1.14 | 416 | 314 | 1.32 | 420 | 318 | 1.32 |
