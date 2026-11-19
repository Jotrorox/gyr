# The RP2040's peripherals in the simulator — the specification of `src/sim_rp2.c`

This file is the spec of the RP2 family's peripheral models on the
Cortex-M simulator (Phase 2, task 24) and of how `mote sim` builds the
simulator's machine from a Cortex-M part's manifest. The core, the bus,
the NVIC and the peripheral interface are docs/sim_cm.md's; the manifest's
facts are docs/manifest.md §16's. The code follows this file; when they
disagree, the code is wrong or this file is changed first, in the same
commit. Sources: the RP2040 datasheet (build-date 2024-07) for every
register and its reset value; ARM's PL011 Technical Reference Manual
(DDI 0183) for the UART. Where this file picks a number the documents do
not give (a PLL's lock time, the XIP miss cost, an APB wait state), it says
so; a measurement on the board (task 29) wins over it.

| file | what |
|---|---|
| `src/sim_rp2.c` | the models: RESETS, XOSC, PLL, the watchdog's tick, CLOCKS, TIMER, PADS, SIO, PL011, IO bank, XIP_SSI with the QSPI flash and the QSPI pads (§9), and the stand-in `absent` |
| `src/sim_cm.c` | the boot ROM's start (§2.1) and the cache-miss hook XIP_SSI serves (§9) |
| `src/sim_pio.c` | the PIO blocks (`pio`): docs/sim_pio.md |
| `src/sim_dma.c` | the DMA (`dma`, task 37): §13 |
| `src/driver.c` | `cm_machine_from_manifest`, and `mote sim --target` choosing the Cortex-M simulator by the manifest's architecture (§2) |

Nothing in `src/` names a part: a model is the kind of block it simulates,
and the manifest's `BLOCKS` says which blocks a part has, where, and with
which interrupts and reset bits.

## 1. Words

As docs/sim_cm.md §1. **Time** is cycles of the machine's clock, which for
a manifest's machine is `DEVICE.clock` (125 MHz on the RP2040, or the
configured `[target] clock`); the **core clock** is clk_sys, which the
program sets (§4), and a core cycle takes clock / clk_sys cycles of time
(docs/sim_cm.md §7.1).

## 2. The machine from a manifest

`mote sim PROG.hex --target rp2040` (or `[target] device` in mote.toml)
loads the manifest through the front end, as `mote check --target` does;
a manifest whose `DEVICE.arch` is an Arm architecture selects the
Cortex-M simulator, `cm_machine_from_manifest` fills its `struct
cm_machine`:

| machine | from |
|---|---|
| name, clock | `DEVICE.name`, `DEVICE.clock` |
| core clock at reset | `DEVICE.osc` when a `clocks` block exists (the part starts on its ring oscillator), else the clock |
| arch | `ArmV6m`; another architecture is refused until the M33 (task 27) |
| cores | `CAPS.cores` |
| NVIC | `CORTEX.irqs`, `CORTEX.prio_bits` |
| boot | `CORTEX.vectors`: the vector table a program without a second stage starts from (VTOR's reset value) |
| stage2 | the manifest's `BOOT2` (docs/manifest.md §16.6): its size, `DEVICE.flash.start`, its load address and whether its CRC is checked; the boot ROM's start (§2.1) runs it when the image holds it |
| UF2 family | `UF2.family`, which `mote sim PROG.uf2` checks the file's against |
| CPUID, SysTick's reference | `CORTEX.cpuid`; every clock / `CORTEX.systick_ref` cycles |
| memory regions | `MEMORY`: `w` RAM, else read-only; `x`, cost, wait, miss and line as docs/sim_cm.md §6. The boot ROM is not in `MEMORY` and the simulator does not have its contents: with `SWD` (its magic and table), a 16 KB region `bootrom` at 0 holds the stand-in of §2.3, read-only and executable, cost 2; without, an access there is a HardFault |
| peripherals | `BLOCKS`: each block a peripheral region of its base and size, cost and wait, with the model its `model` names and its parameters (`reset`, `irq`, `unit`, `hz`); the `clocks` model also gets `rosc`, `DEVICE.osc` |
| pins | the manifest's pins, in order (GPIO0..GPIO29) |
| interrupt names | `VECTORS[15 + n]` for interrupt n |

A block whose model the simulator has not got becomes the stand-in
`absent`: every access to it is a simulator error naming the block (the
RP2040's `DMA` was one until task 37; both parts' manifests now name
only modelled blocks, and `test/sim/rp2/err_absent.sim`'s load from the
DMA is the DMA model's refusal of a block held in reset). `mote sim --target rp2040 --manifest`
prints the machine (`test/sim/rp2/manifest.sim`). A program's `.mt` files
are built by the Thumb backend and run on this machine (docs/thumb.md §11).

### 2.1 The boot ROM's start

The simulator does not have the boot ROM's contents; it models what the
boot ROM does to start a program from flash (datasheet §2.8.1):

- **An image with a second stage** — any byte of the `stage2` range
  (256 bytes from 0x10000000) put there by the image: an image `mote
  build` made for the part, from a `.uf2`, a `.hex` or a raw `.bin` (a
  `.bin` loads at the start of flash when its first 256 bytes pass the
  CRC check, else at `boot`: a `--sim` image has no second stage). The
  reset (and every system reset after it, `SYSRESETREQ` included) checks
  the CRC-32 of the first 252 bytes against the last four, as the boot
  ROM does; a mismatch refuses the image (`the boot ROM refuses the
  image: the CRC-32 of the 252 bytes at 0x10000000 is …, and the second
  stage's last four bytes hold …; the rp2040 would come up as a USB drive
  instead (BOOTSEL)`, exit 1; `boot2_crc.sim`). Else it copies the 256
  bytes to 0x20041F00 and starts core 0 there in Thumb state with `lr` 0
  (enter the program when done), `VTOR` 0 (the boot ROM's own table, so
  the second stage must set it) and the MSP at the load address (the
  boot ROM's own stack pointer is not documented; the model's is just
  below the copy). The second stage then runs on the models like any
  code: it sets XIP_SSI up (§9), writes VTOR and enters the program
  through its vector table. The report says so (`boot      the boot ROM's
  start: the second stage's CRC-32 0x7a4eb274 checked, 256 bytes copied
  to 0x20041f00 and called with lr 0`). `boot2.sim` boots the Pico's
  blink from its `.uf2` into main.
- **An image without one** (`mote sim FILE.mt`, whose image is
  `--sim`'s, and the hand-written programs of this directory) starts at
  the vector table at `boot`, as a debugger's load and reset would: core
  0's MSP and PC from it, `VTOR` = `boot`. XIP_SSI is then as the boot ROM
  leaves it before it calls a second stage (§9).

### 2.2 The RP2350's boot ROM: the IMAGE_DEF

A machine whose record has `imagedef` (from a manifest with `IMAGE_DEF`,
docs/manifest.md §20.2; the RP2350) starts as the RP2350's boot ROM
does from flash (datasheet §5.9): it scans `imagedef_scan` (4096) bytes
from the start of flash, word by word, for a block from the start marker
0xffffded3 through its items (one-byte or two-byte sizes in words) to
the LAST item and the end marker 0xab123579, and takes the first block
whose IMAGE_TYPE item says an executable for Arm on the RP2350. Its
VECTOR_TABLE item, when present, gives the vector table (else the start
of the image), its ENTRY_POINT item the PC and MSP (else the table's);
core 0 starts there with `VTOR` the table's address. No block, or none
of an Arm executable, refuses the image (`the boot ROM refuses the image:
no IMAGE_DEF block of an Arm executable for the rp2350 in the first 4096
bytes of flash; the rp2350 would come up as a USB drive instead
(BOOTSEL)`, exit 1). The report says so (`boot      the boot ROM's start:
the IMAGE_DEF at 0x10000010, entered through the vector table at
0x10000000`). An image `mote sim FILE.mt` builds has the block too, so
every program on the RP2350 starts this way; there is no second stage.

**The Hazard3 cores** (task 49, docs/manifest.md §24.10): on a machine
whose cores are RV32 (`--target rp2350-riscv`) the boot ROM takes the
first block whose IMAGE_TYPE says an executable for RISC-V (EXE_CPU 1,
bits 8..10) on the RP2350, and core 0 starts at its ENTRY_POINT's PC with
its sp, else at the image's start (`boot`) with the sp untouched; none
refuses the image as above (`… no IMAGE_DEF block of a RISC-V executable
…`). The report: `boot      the boot ROM's start: the IMAGE_DEF at 0x…
of a RISC-V image, entered at 0x…`. The model runs the arch of its
machine: an Arm image on the Hazard3 machine, or the other way round, is
refused as having no block for its cores, where the chip's boot ROM would
switch the cores (datasheet §5.9.5, not modelled).

### 2.3 The boot ROM's stand-in: its table and the reboot into BOOTSEL

A program finds the boot ROM's functions through the ROM's well-known
pointers and table (docs/manifest.md §20.3), so the machine of a manifest
with `SWD` (docs/manifest.md §16.7) has a stand-in in the region
`bootrom` (`CM_ROM_SIZE`, 16 KB at 0; zeros elsewhere), built by
`rom_fill` from `SWD`:

- `SWD.rom_magic` at `SWD.rom_at` (`'M' 'u' 1` at 0x10 on the RP2040, `'M'
  'u' 2` on the RP2350);
- the well-known halfwords from `SWD.table` (0x14) on: the function
  table's address (0x110); without `SWD.flags` (the RP2040) the data
  table's (0x130, empty) at 0x16 and the lookup's at 0x18; with them (the
  RP2350) the lookup's at 0x16;
- the function table: one entry, the reboot into BOOTSEL: `'U' 'B'` and
  its address without flags; `'R' 'B'`, the flags `SWD.flags` and its
  address once per flag with them; a zero code ends it;
- two functions, each `bkpt #n ; bx lr` (0x100: the lookup, n 1; 0x104:
  the reboot, n 2), their addresses with the Thumb bit.

A `bkpt` executed in the stand-in is its function (`rom_service`), not a
break: the lookup (`rom_table_lookup(table, code)` without flags,
`rom_table_lookup(code, mask)` with them: the entry of that code, with a
flag of the mask, the address of the lowest such flag) leaves the address
or 0 in r0 and goes on to the `bx lr` (one cycle; a table outside the
stand-in is a simulator error); the reboot stops the run (`CMS_STOP_BOOTSEL`)
with its time and r0–r3. With flags it is `reboot(flags, delay_ms, p0,
p1)`, and a type other than BOOTSEL (`flags & 0xf` = 2) is a simulator
error (`the boot ROM's reboot(0x…, ...) is of type N; the simulator models
only BOOTSEL (2)`); without, `reset_usb_boot(mask, disable)`. The report
says `stop      bootsel` and

    bootsel   the boot ROM's reboot(0x102, 10, 0x0, 0x0) at 900170772 (6.001 s): the rp2350 reboots into BOOTSEL, its USB drive, after 10 ms
    bootsel   the boot ROM's reset_usb_boot(0x0, 0x0) at 146328 (1.170 ms): the rp2040 reboots into BOOTSEL, its USB drive

(the time is the call's; the delay is the part's).

**The reboot that returns.** Without `NO_RETURN_ON_SUCCESS` (0x100) the
RP2350's `reboot` is asynchronous: "the method will return and the
reboot will happen this many milliseconds later" (datasheet §5.4.8.24).
The stand-in does what the ROM does to the watchdog (pico-bootrom-rp2350
`src/main/arm/varm_apis.c`, `s_varm_hx_reboot`; `rp2_watchdog_reboot`):
the timer stopped, p0 and p1 into `SCRATCH2` and `SCRATCH3`, the BOOTSEL
boot vector into `SCRATCH4..7` (the magic 0xb007c0d3, the entry XORed
with its negation, sp 2, the entry 0xb007c0d3: datasheet §5.2.4.1),
`LOAD` delay_ms × 1000, the TICKS block's WATCHDOG generator started at
12 cycles when it is not running, `ENABLE`; then r0 = 0 (BOOTROM_OK) and
the `bx lr`. A second call arms it again from its own time. The run then
stops in BOOTSEL when the watchdog's count runs out (§7.1), or at once at
a reset of the part while the vector is there (a trap's SYSRESETREQ, the
watchdog's `TRIGGER`): the boot ROM honours it on any reset but power-on
(datasheet §5.2.4). The report says what took it there, after the last
arming call:

    bootsel   the boot ROM's reboot(0x2, 10000, 0x0, 0x0) armed the watchdog (3 calls); the watchdog's timer at 1500170055 (10.001 s): the rp2350 reboots into BOOTSEL by the watchdog's boot vector, its USB drive

and `expect bootsel` reads that time. A program disarms it by clearing
`ENABLE` and `SCRATCH4` (hal.power.bootsel_cancel, docs/exec.md §13.2).

**The RCP.** The boot ROM's start enables coprocessor 7, the redundancy
coprocessor, in each core's CPACR and leaves it so for the image
(pico-bootrom-rp2350 `src/main/arm/arm8_bootrom_rt0.S`: `CPACR =
M33_CPACR_CP7_BITS`), and its functions run RCP instructions from their
first (`canary_entry`, then `rcp_iequal_nodelay` in `s_varm_hx_reboot`).
`SWD.rom_cpacr` says so (docs/manifest.md §16.7): each core of a v8-M
machine with the stand-in starts with CPACR = `rom_cpacr`, those bits are
writable beside CP10 and CP11, and a call of the reboot with any of them
clear takes the NOCP UsageFault at the stand-in's `bkpt` (`the boot ROM's
reboot runs RCP instructions, and CPACR 0x00f00000 lacks 0x0000c000`), as
the M33 does at the ROM's first RCP instruction (datasheet §3.7.4.8.1). The
model has no RCP otherwise: a program's own coprocessor instructions are
not modelled. A script expects it
with `expect stop bootsel` and `expect bootsel after T1 before T2`
(docs/sim_cm.md §9.1). The other functions of the boot ROM (the flash
functions, the RP2040's `memcpy`, …) are not in the stand-in: a lookup of
one gives 0. `test/hw/selftest/` (docs/hw.md §15) is its use and its
tests: every self-test's script expects the reboot at its time, on both
parts.

`mote sim PROG.uf2` reads the file as `mote flash` writes it
(docs/flash.md §9.1: every field checked), refuses another family than
`UF2.family`, and loads each block at its address. Without `--target` it
runs on the part the image's record beside it names (`PROG.fmt`'s
`part`), so `mote sim blink.uf2` after `mote build` needs no option; the
AVR simulator refuses a `.uf2`.

**Bus conventions** shared by the APB models (every model but the SIO):
a block's 16 KB holds four 4 KB windows, the registers at +0x0000 and
their atomic aliases at +0x1000 (xor), +0x2000 (set) and +0x3000 (clear),
as `ATOMIC` says (datasheet §2.1.2). A write through an alias is handed
to the model as "these bits become this", so a write-1-to-clear register
written through the set alias clears the bits written, as on the part;
a read of an alias reads the register. A byte or halfword store is
replicated across the word (datasheet §2.1.4); a narrow load takes its
lane. A register a model does not implement is a simulator error naming
the block, the address and the register when known, never a silent zero.

## 3. RESETS

`RESET` (rw), `RESET_DONE` (ro, the complement of `RESET`); `WDSEL` is
not modelled. The state a program finds is the bootrom's: every block
held in reset but `IO_QSPI` and `PADS_QSPI`, which it releases to reach
the flash (`RESET` reads 0x01FFFDBF); the `boot` parameter gives another
part's (the RP2350's 0x1DDDFB7F: also TRNG, SHA256 and SYSINFO, which its
boot ROM cycles out of reset for the per-boot random and leaves so,
pico-bootrom-rp2350 `src/main/arm/varm_boot_path.c`,
`trng_sha_reset_mask`; datasheet §12.12.4.1). A block with a `reset` parameter
whose bit is set **does not respond**: an access is a simulator error
(`... which is held in reset (RESETS_RESET bit 22): clear the bit and
wait for RESET_DONE first`, `err_held.sim`). `RESET_DONE` follows `RESET`
at once. Setting a bit puts the block back to its reset state (its model's
`reset`: the IO bank, the pads, the PLLs, the UARTs, the timers, the
TRNG and the SHA-256 block), and a block in reset drives no pin.

**SYSRESETREQ that resets the core alone** (`warm`, the RP2350's
0x02A206C0): on the RP2350 AIRCR's SYSRESETREQ "resets only the core on
which SYSRESETREQ is asserted, and not the wider system" (datasheet
§3.7.5), and the boot ROM then runs again on core 0. With `warm` the model
restarts the cores as at reset (the boot ROM forces core 1 off and on
again, pico-bootrom-rp2350 `varm_boot_path.c`, `psm_frce_off`: it waits
in the ROM for the launch sequence afresh, §6), keeps every block, clock
and the core clock as they were, and resets only the blocks the boot ROM
resets on every boot, `warm`'s bits: TIMER0, IO_BANK0, PADS_BANK0,
IO_QSPI and PADS_QSPI (`varm_boot_path.c`'s `rst_mask`), and TRNG,
SHA256 and SYSINFO (its per-boot random; the TRNG as it leaves it,
§14.2). The report's line is still `reset     SYSRESETREQ at T`. Without
`warm` (the RP2040) SYSRESETREQ resets the machine whole.

## 4. The clocks: XOSC, the PLLs, CLOCKS

**XOSC** (`hz` its crystal): `CTRL` (`freq_range`, `enable`: 0xFAB starts
it, 0xD1E stops it, anything else sets `STATUS.badwrite`), `STATUS`
(`enabled`, `badwrite` w1c, `stable`), `STARTUP` (`delay`, `x4`), `COUNT`
(counts down at the crystal's rate), `DORMANT` (writing the dormant key
is an error: dormant is not modelled). `STATUS.stable` sets `delay × 256`
(× 4 with `x4`) crystal cycles after the enable. With `settle` (µs, the
RP2350's 3000: the crystal's own start-up, "of the order of a few
milliseconds", datasheet §8.2.3) an enable whose delay expires sooner is a
simulator error (`XOSC_CTRL: enabled with STARTUP.delay 0x2f (1002 us),
shorter than the crystal's start-up …`): `STATUS.stable` is the timer's,
and a part that proceeds on it may run from a crystal not yet oscillating,
as a Pico 2 did with the old 1 ms (docs/hw.md §15.4,
`test/manifest/rp2350/xosc_settle.mt`). The 3 ms is the model's reading of
"a few", not a measurement: the board showed only that 1 ms is too short
and 64 ms enough.

**PLL** (`PLL_SYS`, `PLL_USB`; reset bits 12 and 13): `CS` (`refdiv`,
`bypass`, `lock` ro), `PWR` (`pd`, `dsmpd`, `postdivpd`, `vcopd`; resets to
0x2D), `FBDIV_INT`, `PRIM` (`postdiv1`, `postdiv2`). The reference is the
XOSC. With `pd` and `vcopd` clear, `refdiv` ≥ 1, `fbdiv` 16..320 and the
VCO (ref / refdiv × fbdiv) within 400..1600 MHz, `lock` sets **20 µs**
later (`PLL_LOCK_US`, the model's figure); changing `refdiv`, `fbdiv`, `pd`
or `vcopd` starts the lock again, `postdivpd` and `PRIM` do not. The
output is VCO / (postdiv1 × postdiv2), the reference with `bypass`, and
nothing while unlocked or powered down.

**CLOCKS**: the register file of the block, with what the clocks need
computed from it:
- clk_ref: `CLK_REF_CTRL.src` 0 the ring oscillator (`rosc`), 2 the XOSC,
  1 its aux (`auxsrc` 0, PLL_USB); divided by `CLK_REF_DIV.int` (0: 4).
  `CLK_REF_SELECTED` reads `1 << src` at once (the glitchless mux).
- clk_sys: `CLK_SYS_CTRL.src` 0 clk_ref, 1 its aux (`auxsrc` 0 PLL_SYS, 1
  PLL_USB, 2 the ring oscillator, 3 the XOSC); divided by `CLK_SYS_DIV`
  (24.8, `int` 0: 2^24). `CLK_SYS_SELECTED` reads `1 << src`.
- clk_peri (the UARTs' clock): `CLK_PERI_CTRL.enable` and `auxsrc` (0
  clk_sys, 1 PLL_SYS, 2 PLL_USB, 3 the ring oscillator, 4 the XOSC).
- The other clocks' registers are kept and read back; their `SELECTED`
  read 1; `ENABLED0/1` read what `WAKE_EN0/1` enable; the resus status
  and interrupt read 0, forcing a resus is an error; the frequency counter
  (`FC0_*`) is not modelled.

Every change recomputes them: **clk_sys becomes the core clock**
(`cms_set_core_clock`), so after the startup's switch to the PLL a core
cycle is a cycle of time; clk_ref feeds the watchdog's tick (§7). A
clk_sys of nothing (its source off or unlocked) stops the core: a
simulator error naming the two control registers (`err_clksys.sim`).
`clocks.sim` runs `clock_init()`'s sequence (docs/manifest.md §16.3).

## 5. The IO bank and the pads

**IO_BANK0** (reset bit 5, `irq` IO_IRQ_BANK0): `GPIOn_STATUS` (ro),
`GPIOn_CTRL` (`funcsel`, `outover`, `oeover`, `inover`, `irqover`; reset
0x1F, no function), `INTR0..3`, `PROCk_INTE/INTF/INTS0..3` for both
cores, `DORMANT_WAKE_INTE/INTF/INTS`. The IO bank **drives the pins**: a
pin is driven by the function its `funcsel` selects — 5 the SIO (§6), 2
a UART by the bank's function map (pin p belongs to UART `((p + 4) >> 3) &
1`, `p % 4` 0 its TX, 1 its RX: GPIO0/1 UART0, GPIO4/5 UART1, GPIO12/13
UART0, …), 6 and 7 the first and second `pio` block (PIO0, PIO1;
docs/sim_pio.md §7), 31 nothing — then `outover` (invert, low, high) and
`oeover` (invert, off, on), then the pad's `od`. Another function is a
simulator error until its model exists (`err_funcsel.sim`: PWM).

A pin's **input** to the peripherals is its level, or its pad's pull when
nothing drives it (`pue` up, else low), 0 without `ie`, then `inover`.
For each pin the bank keeps `level_low` and `level_high` (following the
input) and latches `edge_low` and `edge_high` (w1c) in `INTRn`; core k's
IO_IRQ_BANK0 line is high while `(INTR | PROCk_INTF) & PROCk_INTE` is not
0, a line to that core's NVIC only (`cms_irq_level_core`). `STATUS`
reports the function's output and enable, what reaches the pad, the
input, and (bits 24, 26) whether an enabled interrupt of the pin is
pending for core 0. The bank takes its inputs again whenever one can change: at
every change of a pin's level, `z` included (docs/sim_cm.md §9.4: a
pulled-up pin the script lets go rises), and at every write of a pad
(a pull or the input enable changed), so an edge is latched however it
comes (test/rp2040/heartbeat.run.sim's button).

**PADS_BANK0** (reset bit 8): `VOLTAGE_SELECT`, `GPIO0..29` (reset 0x56:
`ie`, 4 mA, `pde`, `schmitt`), `SWCLK`, `SWD`. `od`, `ie`, `pue` and `pde`
act as above; drive strength, slew and Schmitt are kept and do nothing.
`iobank.sim` and `regs.sim` cover the overrides, the pulls and `od`.

## 6. The SIO

Single-cycle (`BLOCKS` cost 1), word accesses only (another size is an
error), no atomic aliases; `irq` is SIO_IRQ_PROC0, `irq + 1` PROC1.

- `CPUID`: the number of the core that reads it.
- `GPIO_OUT`, `GPIO_OE` with their `_SET`, `_CLR`, `_XOR` (30 bits);
  `GPIO_IN`: every pin's input (§5); the `GPIO_HI_*` registers are kept,
  `GPIO_HI_IN` reads 0 (the QSPI pins are not modelled).
- **The FIFOs**: two of 8 words, core 0 → core 1 and back. `FIFO_WR`
  pushes to the other core's, or sets this core's `wof` when it is full;
  `FIFO_RD` pops this core's, or reads 0 and sets `roe`. `FIFO_ST`: `vld`
  (this core's has a word), `rdy` (the other's has room), `wof`, `roe`
  (w1c). Core k's SIO_IRQ_PROCk is high, on its own NVIC only, while
  `vld | wof | roe`.
- **The held core's bootrom** (datasheet §2.8.2): while core 1 is held,
  the words core 0 writes go to the bootrom's wait loop instead: each is
  echoed into core 0's FIFO at once, and the sequence 0, 0, 1, vector
  table, stack pointer, entry starts core 1 there (`cms_core_start`, then
  `VTOR`, or `mtvec` on a Hazard3 core, datasheet §5.3); a 0 starts the sequence over, any other unexpected word resets
  it. The report says when (`sio  core 1 launched at T by the bootrom's
  handshake (…)`). The echo's latency is the model's: none. A core started
  by a test (`cms_core_start`) uses the FIFO as a program would. A warm
  reset (§3), after which the boot ROM holds core 1 again, starts its wait
  over: the next launch is a fresh handshake.
  `fifo.sim` launches core 1 the pico-sdk's way and exchanges words.
- **Spinlocks** `SPINLOCK0..31`: a read claims a free lock and returns `1
  << n`, else 0; a write releases it; `SPINLOCK_ST` shows them.
- **The divider**, one per core: writing a dividend or divisor (`U` or
  `S`) starts a division whose `DIV_QUOTIENT` and `DIV_REMAINDER` are
  ready 8 core cycles later (`DIV_CSR.ready`; `dirty` until the quotient
  is read). Reading a result before then is a simulator error (the part
  returns a partial result; `err_divider.sim`). Division by 0 gives the
  quotient 0xFFFFFFFF (signed: −1, or 1 for a negative dividend) and the
  dividend as remainder; writing a result register sets it, ready.
- The interpolators (`INTERP0/1_*`) are not modelled.

`sio.sim` covers the divider and the spinlocks.

## 7. The watchdog's tick and TIMER

**WATCHDOG**: `TICK` (`cycles`, `enable`; `running` reads 1 while it
ticks; resets to 0x200, enabled with 0 cycles, which gives no ticks),
`SCRATCH0..7` (kept through every reset the machine models: "Information
persists through soft reset of the chip"; only a chip-level reset or the
RUN pin clears them, datasheet §12.9.5), `REASON` (0), `LOAD`, `CTRL` (setting `TRIGGER` resets
the machine at once, as an Arm core's SYSRESETREQ does: every core and
block as at reset, the memories kept, the report's line `reset watchdog
at T`; which blocks the part's PSM would leave alone is not modelled.
A RISC-V part's trap handler and `hal.cpu.restart` reset through it,
docs/rv32.md §7. Setting `ENABLE` on the RP2040 is an error: its
watchdog's timer is not modelled; the RP2350's is, §7.1). The tick
comes every `cycles` cycles of clk_ref; the count is kept in closed form
and rebased when `TICK` or clk_ref changes.

### 7.1 The RP2350's watchdog timer

On the RP2350 (layout 2) the watchdog counts the TICKS block's WATCHDOG
ticks (datasheet §12.9.2; 1 µs once clock_init or the boot ROM's reboot
sets it, §2.3). `LOAD` (24 bits) loads the count (§12.9.3); while
`CTRL.ENABLE` is set it counts down a tick at a time (the RP2040's
double decrement, erratum RP2040-E1, is gone: the pico-sdk's
`WATCHDOG_XFACTOR` is 1 for the RP2350); clearing `ENABLE` holds it;
`CTRL.TIME` reads what is left. At 0 the watchdog fires: with the boot
ROM's BOOTSEL vector in `SCRATCH4..7` (§2.3) the run stops in BOOTSEL
(`the watchdog's timer at T`), any other valid vector is a simulator error
(only the BOOTSEL boot is modelled), and without one it resets the
machine as `TRIGGER` does (`reset watchdog timer at T`). `REASON` still
reads 0, and which blocks its PSM sequence would leave alone is not
modelled. The same vector check is made before a reset of the part, by
SYSRESETREQ or `TRIGGER` (`rp2_boot_vector`): the boot ROM honours the
vector on any reset but power-on (datasheet §5.2.4), so such a reset
stops the run in BOOTSEL too (`a reset (SYSRESETREQ) at T`).

### 7.2 PSM (`psm`)

The power-on state machine at 0x40018000: `WDSEL` (0x8, 25 bits, which
stages a watchdog reset runs again; kept and read back) and `DONE` (0xC,
every stage done); `FRCE_ON` and `FRCE_OFF` stop the run. The watchdog's
reset (`TRIGGER`, or its timer without a boot vector) resets the machine
whole whatever `WDSEL` holds: the datasheet has the PSM restart "from a
point selected by the PSM WDSEL register" (§7.4.1), so a trigger with
`WDSEL` 0 may reset nothing on silicon; the boot ROM's reboot and the
pico-sdk's both set it first, as the RP2350's `system_reset` does
(docs/manifest.md §20.4). The RISC-V core section's `RESET` writes only
`TRIGGER`: whether that resets the part is open until a board shows it.

**TIMER** (reset bit 21, `irq` its first alarm's interrupt): the 64-bit
microsecond count is the ticks plus an offset. A reset of the watchdog,
whose ticks it counts, starts the count again from 0 with them (a
SYSRESETREQ resets both). `TIMEHW` then `TIMELW` set
it; reading `TIMELR` latches the high word into `TIMEHR`; `TIMERAWH/L`
read without the latch. `ALARM0..3` arm on a write; an armed alarm matches
on the tick at which the count's low word equals it — a full wrap ahead
if it equals it when written, as on the part — then disarms and sets its
`INTR` bit. `ARMED` (w1c disarms), `INTR` (w1c), `INTE`, `INTF`, `INTS`;
alarm k's line is `irq + k`, high while its `INTS` bit is. `PAUSE` holds
the count; `DBGPAUSE` is kept (no debugger halts it). `timer.sim` wakes
the core every 100 µs.

## 8. The PL011 UARTs

`pl011` (`reset`, `irq`, `unit`: which UART the IO bank's function map
gives it): `DR`, `RSR`, `FR`, `ILPR`, `IBRD`, `FBRD`, `LCR_H`, `CR` (reset
0x300), `IFLS` (reset 0x12), `IMSC`, `RIS`, `MIS`, `ICR`, `DMACR`, and the
identification registers. A bit lasts 16 × (`IBRD` + `FBRD` / 64) cycles of
clk_peri, taken when a frame starts (the PL011's latch of the divisors on
an `LCR_H` write is not modelled).

- **Transmit**: `DR` writes go to the TX FIFO (32 deep with `LCR_H.fen`,
  else one); with `CR.uarten` and `txe` the transmitter sends each as a
  frame — a start bit, 5 to 8 data bits (`wlen`), the parity bit with
  `pen` (even with `eps`, stick with `sps`), one or two stop bits (`stp2`)
  — on its line, which drives the pin its function selects (§5), so the
  script's `uart` decoder and the VCD see it. The line idles high.
  **On time.** The model is exact (docs/sim_cm.md §8, `cms_exact`): each
  bit's edge is a step of its own at its cycle, t0 + k × the bit rounded
  down, whatever instruction a core is in (one that misses the XIP cache
  lasts about fifty cycles, more than a bit above 2.5 Mbaud and near half
  of one at 1 Mbaud; stamped at the instruction's end, such an edge would
  reach the decoder's sample). A frame a store to `DR` starts is counted
  from its start bit **on the pin**, which falls at the end of the storing
  instruction (docs/sim_cm.md §7): until then the frame waits (`tx_edge`),
  and t0 is that cycle, so the start bit is as long as every other; the
  next frame of a FIFO that is not empty starts at the cycle the stop bit
  ends. With no pin selecting the line, t0 is the store's time. So is the
  receiver exact: its samples are steps at the middle of each bit, taken
  before a script's edge at a later cycle
  (`test/rp2040/baud_*.run.sim`: 115200, 1 000 000, 1 234 567 and
  3 000 000 baud under cache misses, on both parts).
- **Receive**: with `uarten` and `rxe`, a falling edge on its RX pin
  starts a frame, sampled in the middle of each bit; the byte goes to the
  RX FIFO, or a framing error (stop bit low) sets `RIS.fe` and `DR`'s bit
  8, a full FIFO loses it and sets `oe`. `at TIME: uart PIN BAUD "TEXT"`
  (docs/sim.md §9.1) is the scripted source.
- `FR`: `txfe`, `rxff`, `txff`, `rxfe`, `busy` (a frame on the line or a
  byte waiting). `RIS`: `tx` while the TX FIFO is at or below its `IFLS`
  level (empty without the FIFO), `rx` while the RX FIFO is at or above
  its level (any byte without it), `rt` after 32 bit periods without a
  frame while the RX FIFO holds data, and the error bits; `ICR` clears
  `rt` and the errors (the levels follow the FIFOs). The line `irq` is
  high while `RIS & IMSC` is not 0.
- **DMA requests** (task 37, §13): with `DMACR.TXDMAE` the TX line (the
  block's `dreq` parameter) is high while the TX FIFO has room; with
  `RXDMAE` the RX line (`dreq` + 1) while the RX FIFO holds a byte (the
  PL011's single requests; the burst requests and `DMAONERR` are not
  modelled, and setting `DMAONERR` is an error). They change wherever the
  FIFOs or `DMACR` do, and the DMA model hears each change at its time.
- **Loopback** (`CR.lbe`): the receiver hears the transmitter's line
  instead of its RX pin, each level at the time the transmitter drives
  it (the bit edges and the receiver's samples are taken in their order,
  `uart_advance`; a frame that waits for its start bit on the pin takes
  the receiver's frame with it); the TX pin is driven as without loopback. IrDA and the
  modem lines are not modelled.

The report line gives what was sent and how many bytes came in
(`UART0  tx "Mote\n" (5 bytes), rx 5 bytes`). `uart.sim` echoes through
the receive interrupt; `regs.sim` sends 8E2 frames with the FIFOs.

## 9. XIP_SSI, the QSPI flash and the QSPI pads

**XIP_SSI** (`ssi`: the Synopsys DW_apb_ssi of datasheet §4.10, word
accesses only, no atomic aliases): `CTRLR0`, `CTRLR1`, `SSIENR`, `MWCR`,
`SER`, `BAUDR`, `TXFTLR`, `RXFTLR`, `IMR`, `DMACR`, `DMATDLR`,
`DMARDLR`, `RX_SAMPLE_DLY`, `SPI_CTRLR0`, `TXD_DRIVE_EDGE` kept and read
back; `TXFLR`, `RXFLR`, `SR` (`busy`, `tfnf`, `tfe`, `rfne`, `rff`) from
the FIFOs; `ISR`, `RISR` and the clearing reads (`TXOICR` … `ICR`) 0;
`IDR` 0x51535049 and `SSI_VERSION_ID` 0x3430312A (the reset values). As
the hardware, every register but `SSIENR`, `SER`, `IMR`, `DMACR` and
`MWCR` may be written only while `SSIENR` is 0; a write while it is 1 is
a simulator error (the DW block ignores it; `err_ssi_enabled.sim`).
Clearing `SSIENR` empties both 16-word FIFOs and ends a transfer. The
state a program finds is the boot ROM's before it calls a second stage
(its `flash_enter_cmd_xip`): enabled, slave 0 selected, `CTRLR0`
0x001F0300 and `SPI_CTRLR0` 0x03000218 (the serial 0x03 read), `BAUDR`
6 (the model's: the datasheet does not give the boot ROM's divisor).

Two kinds of transfer are modelled, each a chip-select of the flash:

- **Transmit and receive** (`tmod` 0, standard frames of 8 bits): a word
  written to `DR0` goes to the TX FIFO; the shifter takes one at a time,
  8 SCK cycles of `BAUDR` core cycles each (SCK = clk_sys / `BAUDR`, taken
  at the core clock of the moment), and puts the flash's answer to it in
  the RX FIFO; the transfer lasts while the TX FIFO refills before the
  shifter runs dry, and ends (chip select released) when it does. Reading
  `DR0` with the RX FIFO empty, or a 17th TX word, is a simulator error.
- **The enhanced EEPROM read** (`tmod` 3, dual or quad `spi_frf`): it
  starts once the TX FIFO holds the command (when `inst_l` is not 0) and
  the address word; the flash takes them as `SPI_CTRLR0` says and the
  read lasts the command, address, `wait_cycles` and `CTRLR1.ndf + 1`
  32-bit data clocks; its data words (0xFFFFFFFF: what is read is not
  modelled) go to the RX FIFO. The flash must answer that read (below).
  Other modes (transmit only, receive only, a standard EEPROM read) are
  simulator errors.

**The flash** is the W25Q family's command set, which the Pico's
W25Q16JV and most QSPI NOR flash share: status registers SR1 (`BUSY`,
`WEL`, the protection bits) and SR2 (`QE` bit 1 and its other writable
bits, non-volatile: they survive a reset; at power-on 0, a fresh chip).
Single-line commands: `0x05` and `0x35` read SR1 and SR2 on every byte
after the command; `0x06` / `0x04` set / clear `WEL` when chip select is
released; `0x01` writes SR1 and, with a second byte, SR2, if `WEL`, when
chip select is released, then is busy for **10 ms** (`FLASH_TW_US`, the
family's typical tW; the datasheet maximum is 15 ms) and clears `WEL`; a
busy flash answers only the status reads; `0x9F` gives the JEDEC ID EF
40 15. Any other command is a simulator error naming it. The quad read
`0xEB` takes 24 address bits and 8 mode bits on four lines (`addr_l` 8,
`trans_type` 1C2A, then 4 dummy clocks): it needs `QE` (without it the
flash ignores the read: no data, counted in the report), and mode bits
whose M5–4 are `10` (0xA0) leave the flash in **continuous-read mode**,
where the next read is sent without a command (`inst_l` 0, `trans_type`
2C2A) and the mode bits decide again. A single-line command while the
flash is in that mode is a simulator error (the flash would take it for
address bits); the system reset's model leaves the mode (the boot ROM
sends the exit sequence).

**XIP.** A cache miss in the XIP region (any memory region with a cache,
docs/sim_cm.md §6) is a read through the SSI: XIP_SSI registers itself
with `cms_set_miss_hook` and checks, at every miss, that the read it would
make is one the flash answers: the SSI enabled and idle, `CTRLR0` 32-bit
frames in EEPROM-read mode, an even `BAUDR` of 2 or more, and with
`inst_l` 0 the continuous quad read (`spi_frf` quad, 2C2A, `addr_l` 8,
`wait_cycles` 4, `QE`, the flash in continuous-read mode; `XIP_CMD`'s mode
bits decide whether it stays), with `inst_l` 8 bits the serial `0x03`
(`addr_l` 6, no wait) or `0x0B` (8 wait cycles) with the flash not in
continuous-read mode. Anything else is a simulator error at the fetch or
load that missed (`an XIP read at 0x10000200 misses the cache, and XIP_SSI
cannot serve it: XIP_SSI is disabled (SSIENR 0) …`; `err_xip.sim`,
`err_xip_quad.sim`). What the data is never depends on the SSI: flash
reads return the image's bytes (`MEMORY`'s region) whatever the set-up,
before and after the second stage; a hit costs nothing of the SSI, a miss
the region's fixed `miss` cycles (docs/sim_cm.md §6), not the SSI's
clocks. So a program that runs from flash while it turns XIP off works
until its next miss, as on the part.

The report has two lines once a program touched XIP_SSI (none
otherwise): the flash's commands in runs (`35 06 01 05 x845 eb`, at most
24 runs), SR1, SR2, the status writes and when QE was set, ignored quad
reads, and whether it is in continuous-read mode; then the XIP set-up
(`XIP quad I/O 0xEB, no command, mode 0xa0` or `XIP command 0x03`),
`CTRLR0`, `SPI_CTRLR0`, `BAUDR`, `RX_SAMPLE_DLY` and the misses served.
`ssi.sim` reads the JEDEC ID from SRAM and sets XIP up again; `boot2.sim`
shows the W25Q080 second stage's whole sequence.

**PADS_QSPI** (`qspipads`, `reset` 9: released by the boot ROM, §3):
`VOLTAGE_SELECT` and the six pads `GPIO_QSPI_SCLK`, `SD0`..`SD3`, `SS`
(reset 0x56, 0x52 × 4, 0x5A), kept through the atomic aliases and read
back; they drive nothing the model sees (the second stage's drive and
Schmitt settings).

## 10. Tests

`test/sim/rp2/*.sim` run the programs beside them (`*.hex`, assembled
from the `*.s` with `test/sim/rp2/assemble.sh`, which needs the GNU Arm
toolchain and is not part of the suite; the vector table at 0x10000100,
`rp2.inc` and `rp2end.inc` shared) on the machine of the RP2040's
manifest: `gpio.sim` (Phase 2 task 24's case: `SIO.GPIO_OUT_SET` drives
GPIO25 in the VCD, its times derived), `clocks.sim` (the startup's clock
sequence, the core clock changing), `timer.sim` (an alarm every 100 µs),
`uart.sim` (an echo), `fifo.sim` (core 1 launched by the bootrom's
handshake, words both ways), `sio.sim` (divider, spinlocks), `iobank.sim`
(function select, pads, edge interrupts), `regs.sim` (a register tour),
`manifest.sim`, and the refusals `err_held.sim`, `err_unmodelled.sim`,
`err_absent.sim`, `err_divider.sim`, `err_clksys.sim`, `err_funcsel.sim`.
The ones that state timing derive it in their comment. Task 26's: `ssi.sim`
(`ssi.s`: the JEDEC ID, XIP set up again from SRAM, a miss served),
`err_xip.sim`, `err_ssi_enabled.sim`, `err_xip_quad.sim` (§9's refusals),
`boot2.sim` (`boot2.uf2`, test/thumb/blink/blink.mt built for the part:
the boot ROM's start, the W25Q080 sequence, main's LED) and `boot2_crc.sim`
(the same file with a byte of its second stage changed: refused).
`test/uf2.sh` builds blink afresh and boots its `.uf2`, `.bin` and `.hex`.

## 11. Limits

docs/sim_cm.md §9.8's; the FIFOs are 8 words (`FIFO_DEPTH`), the UART's
32 (`UART_FIFO`), and its report keeps the first 256 bytes sent
(`UART_LOG`); XIP_SSI's FIFOs are 16 words (`SSI_FIFO`), its report lists
24 runs of flash commands (`FLASH_CMDS`).

## 12. The RP2350 (task 27)

The RP2350's manifest (docs/manifest.md §20) names the same kinds of
block at its own addresses, with a block parameter `layout 2` where the
RP2350 moved registers; each model translates a layout-2 offset to the
RP2040's and is otherwise the model above (datasheet: RP2350, build
2024-08):

| model | what layout 2 changes |
|---|---|
| `io_bank` | 48 GPIOs (`NBANKGPIO`), `INTR`/`INTE`/`INTF`/`INTS` banks of six words after the 48 control pairs, function 8 PIO2 |
| `pads` | 48 pads; each pad's `ISO` bit (8), set at reset (0x116): an isolated pad drives nothing and reads nothing until cleared, which hal.gpio does (the manifest's `PAD_ISO`) |
| `sio` | the GPIO registers interleaved with their high bank (`GPIO_OUT` 0x10, `GPIO_HI_OUT` 0x14, `OUT_SET` 0x18 …), no divider; its FIFO interrupt on IRQ+0 for both cores |
| `timer` | `LOCKED` and `SOURCE` (0x34, 0x38: the tick source, the TICKS block's `TIMERn` generator), the interrupt registers 8 bytes up; two of them, `TIMER0` and `TIMER1`, each its own report line |
| `xosc` | `COUNT` at 0x10 |
| `clocks` | the dividers' fields: `INT` at [23:16] for clk_ref, 16.16 for clk_sys, [17:16] for clk_peri; the registers after 0x78 renumbered |
| `watchdog` | no `TICK` register: its tick is the TICKS block's `WATCHDOG` generator |
| `resets` | parameters `all` (the mask of the block's bits, 29 here) and `boot` (what the boot ROM leaves held: every block but the QSPI pads and IO) |
| `pio` | the PIO v1's registers (docs/sim_pio.md §11) |

**TICKS** (`ticks`, new): six tick generators (`PROC0`, `PROC1`,
`TIMER0`, `TIMER1`, `RISCV`, `WATCHDOG`), each `CTRL` (enable, running),
`CYCLES` (the divisor of clk_ref) and `COUNT`; a generator ticks every
`CYCLES` clk_ref cycles while enabled, which is what TIMER0/1 count (1
µs when clk_ref is 12 MHz and `CYCLES` 12, as clock_init sets) and the
watchdog's tick. SysTick's external reference is not modelled.

The ARMv8-M Main core with its FPU is docs/sim_cm.md §3.1–§4.1. Every
program of test/rp2040 but hook.mt runs on the RP2350 with its own script
(`test/rp2350/run.sh`), the gate's PIO and log included.

## 13. The DMA (task 37, `src/sim_dma.c`)

`dma` (parameters `reset`, `irq`: the first of its interrupt lines,
`channels`: 12 or 16, `layout 2` on the RP2350: four lines and its
`CTRL` field places; datasheets: RP2040 §2.5, RP2350 §12.6):

- **Per channel**, at 0x40 × n: `READ_ADDR`, `WRITE_ADDR`, `TRANS_COUNT`
  (a write sets the reload value, a read gives the transfers left),
  `CTRL_TRIG`, and the aliases `AL1_CTRL`, `AL1_READ_ADDR`,
  `AL1_WRITE_ADDR`, `AL1_TRANS_COUNT_TRIG`, `AL2_CTRL`, `AL2_TRANS_COUNT`,
  `AL2_READ_ADDR`, `AL2_WRITE_ADDR_TRIG`, `AL3_CTRL`, `AL3_WRITE_ADDR`,
  `AL3_TRANS_COUNT`, `AL3_READ_ADDR_TRIG`. A write to a `_TRIG` register
  of a non-zero value triggers the channel, if `CTRL.EN` is set and it is
  not busy: the count reloads and it is busy (`CTRL.BUSY`); a count of 0
  completes at once. A zero written to a trigger register is a null
  trigger: nothing starts, and with `IRQ_QUIET` the channel's interrupt is
  raised.
- **`CTRL`**: `EN`, `HIGH_PRIORITY` (served first), `DATA_SIZE` (3 is
  reserved: an error), `INCR_READ`, `INCR_WRITE` (and the RP2350's
  `INCR_READ_REV`, `INCR_WRITE_REV`: decrementing), `RING_SIZE` with
  `RING_SEL` (the read, or the write, address wraps within 2^RING_SIZE
  bytes), `CHAIN_TO` (a channel that completes triggers that one, unless
  it is itself), `TREQ_SEL` (a DREQ number below 64; 0x3B..0x3E the
  pacing timers; 0x3F unpaced; the rest reserved: an error), `IRQ_QUIET`,
  `BSWAP` (the bytes of a halfword or word reversed), `BUSY` (read only),
  `WRITE_ERROR`, `READ_ERROR` (write 1 to clear) and `AHB_ERROR`.
  `SNIFF_EN`: the sniffer sees the channel's data (§13.4).
- **Interrupts**: `INTR` (a channel's bit is raised when it completes,
  unless `IRQ_QUIET`; write 1 to clear), and per line k at 0x400 + 0x10 k
  `INTRk` (the same `INTR`), `INTEk`, `INTFk` (forced), `INTSk` (`INTR &
  INTEk | INTFk`; write 1 to clear `INTR`'s bits); line k is level
  interrupt `irq + k`, high while `INTSk` is not 0.
- After the lines (0x420 on the RP2040, 0x440 on the RP2350): `TIMER0..3`
  (`X` [31:16], `Y` [15:0]: a timer-paced channel makes its j-th transfer
  in the first clk_sys cycle c, counted from its trigger, with (c + 1) X /
  Y ≥ j; X = 0 or X > Y never), `MULTI_CHAN_TRIGGER` (triggers each
  channel of its bits), `CHAN_ABORT` (each busy channel of its bits stops:
  at once, or after the write it has in flight lands; it reads the
  channels still stopping; no interrupt), `N_CHANNELS`, `SNIFF_CTRL`
  and `SNIFF_DATA` (§13.4). `FIFO_LEVELS`, the debug registers at 0x800
  and the RP2350's security registers are not modelled: an access is an
  error.
  The RP2350's `TRANS_COUNT` modes other than 0 are an error. The atomic
  aliases at +0x1000, +0x2000, +0x3000 work as on every block.

**Moving data.** The DMA runs on clk_sys (cycles counted as the PIO's,
docs/sim_pio.md §6). Each cycle, the writes due land first, then at most
one channel reads: high-priority channels before the others, round robin
within each. A channel may read when it is busy, has no write in flight
and its TREQ allows it: unpaced always; a DREQ while that line is high; a
timer as above. Its read is in that cycle and its write in the next, each
of `DATA_SIZE` bytes through the bus (`cms_bus_access`, docs/sim_cm.md
§8: memory, or the peripheral's read or write hook, exactly as a core's
load or store reaches it; not the System Control Space); the addresses
step after each, the count goes down at each write, and the last write
completes the channel. So an unpaced channel moves one element a cycle,
and a paced one samples its DREQ only after its last write landed, so it
never overruns the FIFO that asked (the DREQ handshake's counter is not
modelled: this is the behaviour it guarantees). Bus contention with the
cores is not modelled: neither slows the other. A channel whose read or
write faults (no region, a read-only region, a refusing block, a
misaligned address) halts with its error flags and the run stops naming
the channel and the address.

**Requests.** The DREQ lines are the PIO blocks' (docs/sim_pio.md §8,
numbered from each block's `dreq` parameter) and the PL011s' (§8: the
block's `dreq` parameter, TX, and the next, RX), subscribed to at the
DMA's reset; nothing else drives one, so a channel paced by another DREQ
waits for ever.

**On time.** While a channel is busy the model is exact (docs/sim_cm.md
§8): each of its cycles is a step of its own, between the cores'
instructions and while they sleep, and a sleeping core's time moves to
the DMA's next cycle; a paced channel waiting for its DREQ has no next
event until a request line rises. With no channel busy the model is not
advanced at all.

**The write hook.** A DMA write to RAM is checked against the side table
(docs/sim.md §9.3) as if core 0's current instruction stored it (its PC,
which is the WFI's while the core sleeps): a DMA writing into memory the
table marks as freed at that point is a hit (`test/dma/run.sh`: a table
marking uart_rx.mt's buffer freed gets the DMA's writes as hits; the
build's own table is silent).

The report line lists each channel that moved data: `DMA       ch0 79
transfers; ch1 8 transfers (busy)`. `--trace` shows each trigger,
completion and abort.

Tests: `test/dma/model/regs.mt` (mote test, register level, on both
parts: an unpaced copy, `CHAIN_TO`, an abort of a timer-paced channel, the
trigger aliases, interrupts with a null trigger, `IRQ_QUIET` and `INTF0`,
`MULTI_CHAN_TRIGGER` and `N_CHANNELS`, halfwords with `BSWAP`, bytes into
a write ring), `test/dma/model/err_size.mt`, `err_fault.mt`,
`err_calc.mt`, `err_mode.mt` (the refusals), `test/dma/model/sniff.mt`
(§13.4), and the programs of docs/dma.md §9, which move data to and from
UART0 and a PIO machine.

### 13.4 The sniffer (task 65)

`SNIFF_CTRL` (after the lines + 0x14: 0x434 on the RP2040, 0x454 on the
RP2350; the pico-sdk's `hardware/regs/dma.h`) holds `EN` (0), `DMACH`
(4:1), `CALC` (8:5), `BSWAP` (9), `OUT_REV` (10) and `OUT_INV` (11); a
read gives what was written. `SNIFF_DATA` (+ 0x18) is the checksum's
register: a write sets it (through an alias, the alias of its raw value),
a read gives it bit-reversed with `OUT_REV` and inverted with `OUT_INV`,
the register itself unchanged.

When the sniffer is on and `DMACH` names a channel whose `CTRL.SNIFF_EN`
is set, each element that channel reads (after the channel's own
`BSWAP`) goes through the checksum in the cycle of its read: with
`SNIFF_CTRL.BSWAP` its bytes reversed first; then by `CALC`:

| CALC | the checksum |
|---|---|
| 0 | CRC-32, polynomial 0x04C11DB7, the element's most significant bit first |
| 1 | the same over the element bit-reversed (a byte transfer: its least significant bit first) |
| 2 | CRC-16-CCITT, polynomial 0x1021, in the register's low half, most significant bit first |
| 3 | the same over the element bit-reversed |
| 0xE | the parity of every bit, xored into bit 0 |
| 0xF | the element added to the register |

A channel triggered with `SNIFF_EN` while the sniffer names it with a
reserved `CALC` (4..13) stops the run (`err_calc.mt`). So CRC-32 as zip
computes it is `CALC` 1 from 0xFFFFFFFF with `OUT_REV` and `OUT_INV`, by
byte transfers (hal.accel.rp2_sniffer, docs/accel.md §4.3). The test
`sniff.mt` checks each mode over "123456789" against the check values of
the CRC catalogue's algorithms each computes (CRC-32/MPEG-2, /BZIP2, zip's
CRC-32, CRC-16/IBM-3740 and /XMODEM) and the sum and parity worked out by
hand; what the RP2040 datasheet leaves open (CALC 1 over a halfword or a
word reverses the whole element) is the model's reading.

## 14. The RP2350's SHA-256 block and TRNG (task 65, `src/sim_accel.c`)

Both are behavioural: the registers a program sees and when they change,
not the logic behind them. The manifest places them (`sha256` and `trng`
blocks, docs/manifest.md §20); `test/accel/regs.mt` tests them at their
registers, `test/accel/*.run.sim` through the engines of docs/accel.md §4.

### 14.1 SHA-256 (`sha256`: parameters `reset` 17, `dreq` 54)

Registers as the pico-sdk's `hardware/regs/sha256.h` gives them (datasheet
§12.13): `CSR` at 0 (`START` 0, `WDATA_RDY` 1, `SUM_VLD` 2,
`ERR_WDATA_NOT_RDY` 4, `DMA_SIZE` 9:8, `BSWAP` 12), `WDATA` at 4,
`SUM0..7` at 8..0x24; the atomic aliases on `CSR`. Reset: `DMA_SIZE` 2,
`BSWAP` 1, the sum the initial hash value, `WDATA_RDY` and `SUM_VLD` set.

- `START` (self-clearing) sets the sum back to FIPS 180-4's initial value,
  empties the block and sets `WDATA_RDY` and `SUM_VLD`.
- A store to `WDATA` of 1, 2 or 4 bytes adds its bytes to the block, the
  first lowest, as the bus interface assembles words; with `BSWAP` byte k
  of the stream is byte k of the message, without it the bytes of each
  word are the message's from the most significant. The first store clears
  `SUM_VLD`.
- At 64 bytes the block runs: `WDATA_RDY` and the DREQ go low for 57
  clk_sys cycles ("after writing 16 words, this flag will go low for 57
  cycles", the header's `CSR_WDATA_RDY`), and then the sum is FIPS 180-4's
  compression of the block into it (`sha256_compress`, src/sha256.c, the
  host's own), `SUM_VLD` and `WDATA_RDY` are set and the DREQ is high.
- A store to `WDATA` while the block runs is lost and sets
  `ERR_WDATA_NOT_RDY`; writing it 1 clears it.
- The DREQ is high while `WDATA_RDY` is; the hardware's request of a
  whole block at a time (by `DMA_SIZE`) is not modelled: a channel paced
  by it moves one element a cycle until the block is full, which is what
  that request lets it do. `DMA_SIZE` is kept and read back.

The model is exact while the block runs (its next event is the end of the
57 cycles). The report line: `SHA256    903 blocks` (with
`, ERR_WDATA_NOT_RDY` when that is set).

### 14.2 The TRNG (`trng`: parameters `reset` 25, `irq` 39, `boot`)

The offsets, checked against the pico-sdk's `hardware/regs/trng.h`
(2.x, the RP2350's): `RNG_IMR` 0x100 (reset 0xF: all masked),
`RNG_ISR` 0x104, `RNG_ICR` 0x108 (write 1 to clear an `RNG_ISR` bit),
`TRNG_CONFIG` 0x10C, `TRNG_VALID` 0x110, `EHR_DATA0..5` 0x114..0x128,
`RND_SOURCE_ENABLE` 0x12C, `SAMPLE_CNT1` 0x130 (reset 0xFFFF),
`TRNG_DEBUG_CONTROL` 0x138 (bits 3..1, the bypasses of the
autocorrelation test, the CRNGT and the von Neumann decorrelator: kept
and read back, the model having none of them to bypass),
`TRNG_SW_RESET` 0x140, `TRNG_BUSY` 0x1B8, `RNG_VERSION` 0x1C0 (reads 0).
Any other register, and the set, clear and xor aliases, stop the run.

**As the boot ROM leaves it** (`boot` 1, the RP2350's manifest): the
boot ROM samples the TRNG into the SHA-256 block for its per-boot random
before the image runs (pico-bootrom-rp2350 `src/main/arm/varm_boot_path.c`;
datasheet §12.12.4.1, which shows the A1 ROM's version), and a part reset
with the block not held by RESETS (§3) finds what that code leaves:
`SAMPLE_CNT1` 0, `TRNG_DEBUG_CONTROL` every bypass set (the ROM writes
0xff), its last sample whole in `EHR_DATA0..5` with `TRNG_VALID` and
`RNG_ISR`'s `EHR_VALID` set (the ROM asserts `RNG_ISR == EHR_VALID`
after the loop), `TRNG_CONFIG` 0 and `RND_SOURCE_ENABLE` 0: the source
stopped, so no sample follows that one until a program starts it. That
sample's words are splitmix64's (below) from a seed of its own,
0x626F6F74 ("boot"), so the run's sequence is not used up. A reset
through RESETS puts the block back to its reset values.

- With `RND_SOURCE_ENABLE` set and no sample waiting, a sample is
  collected: 192 bits, each after `SAMPLE_CNT1` cycles (counted on
  clk_sys), so after 192 × `SAMPLE_CNT1` cycles `EHR_DATA0..5` hold six
  new words, `TRNG_VALID` and `RNG_ISR` bit 0 (`EHR_VALID`) are set and,
  where `RNG_IMR` does not mask it, the interrupt line is high.
  `TRNG_BUSY` reads 1 meanwhile.
- `EHR_DATA` reads 0 without a valid sample; reading `EHR_DATA5` of one
  clears `EHR_VALID` and starts the next.
- `TRNG_SW_RESET` 1 puts every register back to its reset value.
- **The words**: the model has no entropy. Its words are the high halves
  of splitmix64's outputs (state += 0x9E3779B97F4A7C15; z = (z ^ z >> 30)
  × 0xBF58476D1CE4E5B9; z = (z ^ z >> 27) × 0x94D049BB133111EB; z ^ z >>
  31), from the seed 0x4D6F7465 ("Mote"), or the seed a script's
  `trng SEED` sets (the run's sequence starts again from it; a machine
  without a TRNG refuses the statement). `EHR_DATA0..5` of a sample are
  the sequence's next six words in that order.

The report line: `TRNG      12 words read`.
