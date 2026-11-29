# The ESP32-C3's peripherals in the simulator — the specification of `src/sim_esp.c`

This file is the spec of the ESP32-C3's peripheral models (and of the
ESP32-C6's HP core's machine, §11) on the machine the Cortex-M and RV32
simulator share (Phase 3, task 56), and of how `gyr sim --target esp32c3`
builds that machine from the part's manifest. The core, its cycle table
and the interrupt matrix's core side are docs/sim_rv32.md's; the bus, the
peripheral interface, the script and the VCD are docs/sim_cm.md's; the
manifest's facts are docs/manifest.md §24-§26. The code follows this
file; when they disagree, the code is wrong or this file is changed first,
in the same commit.

Sources: the ESP32-C3 Technical Reference Manual (v1.1) for behaviour;
Espressif's SVD (the `regs.gyr` of each part, docs/manifest.md §24.7) and
ESP-IDF v5.2.1's `soc/` headers (`gpio_sig_map.h`, `io_mux_reg.h`,
`interrupts.h`, `i2c_ll.h`'s timing) for offsets, signal numbers and
reset values. Where this file picks a number the documents do not give
(the cache's miss cost, the PLL's state after the second stage), it says
so; a measurement on a board wins over it. No radio is modelled.

| file | what |
|---|---|
| `src/sim_esp.c` | the models: `espsys` (§3), `espgpio` and `espiomux` (§4), `espuart` (§5), `espi2c` (§6), `systimer` (§7), `usbjtag` (§8), `espregs` (§9); the script's `usbjtag` statements (§8) |
| `src/sim_esp_accel.c` | the SHA and AES accelerators: `espsha`, `espaes` (§13) |
| `src/sim_cm_i2c.c` | the script's I2C bus on two pins of the machine, with the AVR simulator's mock sensors (§6.2) |
| `src/sim_rv32_irq.c` | the interrupt matrix (`intmatrix`, docs/sim_rv32.md §6.2), its C6 layout and the C6's PLIC MX (`plicmx`, §11) |
| `src/sim_cm.c`, `src/sim_cm_io.c` | mirrored regions (§2.1): the machine record's `mirror`, the bus |
| `src/driver.c` | `cm_machine_from_manifest`: the machine of a bus part's manifest, a RISC-V part's among them (§2) |
| `src/sim_rom.c` | the part's mask ROM: Espressif's ELF file checked and loaded, the calls into it counted (§14) |
| `src/sim_esp_lp.c` | deep sleep and the LP side (§15): `esprtc`, `c6pmu`, `lpclkrst`, `lptimer`, `lpperi`, `lpio` |

Nothing in `src/` names a part: a model is the kind of block it
simulates, and the manifest's `BLOCKS` says which blocks a part has,
where, and with which parameters.

## 1. Words

As docs/sim_cm.md §1. **Time** is cycles of the machine's clock,
`DEVICE.clock` (160 MHz on both parts). The **core clock** is what
`espsys` makes of SYSTEM's registers (§3); a core cycle takes time /
core clock cycles of time (docs/sim_cm.md §7.1). Every register is a
32-bit word: an access of another size, or at an address that is no
multiple of 4, is a bus error (docs/sim_cm.md §6).

## 2. The machine of a manifest

`gyr sim --target P` with a part whose manifest declares `RISCV`
(docs/manifest.md §24) builds the machine from it
with the one builder every bus part has (`cm_machine_from_manifest`,
docs/manifest.md §24.5), as for a Cortex-M part (docs/sim_rp2.md §2):

- one core, an RV32 core whose flags are RISCV.isa's (`e`, no `a`, `zb`,
  docs/sim_rv32.md §2), whose interrupt controller is RISCV.irqc's
  (`c3`: the interrupt matrix, docs/sim_rv32.md §6.2) and whose cycle
  table is RISCV.timing's; a part with CORES (the C6) gets the core the
  image starts on, the first, and a core another loads (the C6's LP
  core) next, held until it is started (§15.4);
- the core starts at RISCV.boot (0x42000020: the first instruction of the
  flash-mapped code, where the application image's header points, docs/
  esp.md §2), with every register 0 — sp too: the image's startup sets it
  (§12);
- MEMORY's regions in order, each with its cost, its wait and its cache
  (`miss`, `line`), and MIRRORS (§2.1); the mask ROM's among them, empty
  until the ROM is loaded (MASK_ROM, §14);
- BLOCKS, each a peripheral of the kind its `model` names with its
  parameters, or the stand-in `absent` (every access a bus error) when
  the simulator has no model of that kind;
- the pins, and the interrupt sources' names: source n is VECTORS[1 + n],
  up to CM_MAX_IRQS sources (64);
- `irqc "c3"` needs a block of model `intmatrix`, else it is an error.

The program is an Intel HEX or raw binary image whose bytes sit at their
bus addresses (the flash window's for code: what the second stage maps,
§12). `--manifest` prints the machine.

### 2.1 Mirrors

A region of MEMORY may be another's bytes again at its own address
(MIRRORS, docs/manifest.md §24.2): the C3's flash in the cache's
instruction window (`irom`, 0x42000000) and its data window (`drom`,
0x3C000000), its SRAM on the data bus (`dram`, 0x3FC80000) and the
instruction bus (`iram`, 0x40380000). The machine record says it
`mirror NAME OF` (after both regions, of the same size, neither a mirror
already); the simulator gives the mirror the other's memory, so a store
through one is a load through the other, while the mirror keeps its own
cost and its own cache lines. `--disasm` skips mirrors.

## 3. SYSTEM and the CPU clock (`espsys`)

A register file (§9) whose CPU_PER_CONF (0x08) and SYSCLK_CONF (0x58)
set the core clock, as the TRM's clock chapter says: soc_clk_sel
(SYSCLK_CONF bits 10..11) 0 is the crystal (`xtal`, 40 MHz) divided by
pre_div_cnt + 1 (bits 0..9), 2 the 17.5 MHz RC oscillator divided the
same way, 1 the PLL, where cpuperiod_sel (CPU_PER_CONF bits 0..1) 0 is 80
MHz and 1 is 160 MHz. A setting the model does not have (3, the PLL's
cpuperiod_sel 2, or a clock above the machine's) stops the run.

At reset the registers hold what the second-stage bootloader leaves, not
their own reset values (0xC and 0x1, the crystal divided by two): the
CPU on the 480 MHz PLL at 80 MHz (CPU_PER_CONF 0xC, SYSCLK_CONF 0x401).
That is this file's reading of ESP-IDF's `bootloader_clock_configure`,
not yet checked on a board. So a hand-assembled program runs at 80 MHz,
two cycles of time a core cycle, until it sets 160 MHz as the manifest's
`clock_init` does. The APB clock is 80 MHz while the CPU runs from the
PLL, else the CPU's. The report line is `SYSTEM cpu HZ, apb HZ`.

## 4. The pins (`espgpio`, `espiomux`)

`espgpio` (parameters `pins`, 22 on the C3; `irq`, its source, 16;
`insel`, the width of FUNCn_IN_SEL_CFG's in_sel, 5, or the C6's 6) is the
GPIO block: GPIO_OUT and GPIO_ENABLE with their W1TS and W1TC registers,
GPIO_IN (0x3C, the inputs now), GPIO_STATUS with W1TS and W1TC,
PCPU_INT (0x5C), the per-pin GPIO_PINn (0x74 + 4 n: pad_driver bit 2,
int_type bits 7..9, int_ena bits 13..17), the GPIO matrix's
FUNCn_IN_SEL_CFG (0x154 + 4 n, a signal's input: in_sel, in_inv_sel,
sel) and FUNCn_OUT_SEL_CFG (0x554 + 4 n, a pin's output: out_sel bits
0..7, inv_sel bit 8, oen_sel bit 9, oen_inv_sel bit 10), CLOCK_GATE and
DATE (0x02006130).

`espiomux` (parameters `gpio0`, the pins whose function 0 is the GPIO
matrix; `txd`, `rxd`, UART0's pins on function 0; `reset`, a pin
register's reset value, the C3's 0xB00: function 0, the input on, pulled
up; UART0's `rxd` pin has its input on and its pull-up whatever `reset`
says, as the boot ROM leaves it on both parts) has a register a pin, IO_MUX_GPIOn at 4 + 4 n: mcu_sel (bits 12..14)
the function, fun_ie bit 9 the input, fun_wpu bit 8 and fun_wpd bit 7 the
pulls.

**What drives a pin.** By its IO MUX function: through the matrix
(function 1, or 0 where `gpio0` says), the signal its FUNCn_OUT_SEL_CFG
names — 128 the GPIO's own output, GPIO_OUT's bit with GPIO_ENABLE's
bit as its enable, any other the peripheral's signal and the
peripheral's enable (GPIO_ENABLE's with oen_sel); function 0 of UART0's
TXD pin drives UART0's TXD directly; any other function drives nothing.
An open-drain pad (pad_driver) lets a 1 go. **What a peripheral reads.**
A signal whose FUNCn_IN_SEL_CFG has sel set reads the pin in_sel names
(0x1E is a constant 1, 0x1F 0; on the C6 0x38 and 0x3C), inverted by
in_inv_sel; without sel it reads its own pin through the IO MUX (UART0's
RXD on function 0) or its idle level. A pin's input is its level, a
pull's when nobody drives it, 0 with fun_ie clear.

GPIO_STATUS gets a pin's bit by its int_type: 1 a rising edge, 2 falling,
3 either, 4 low, 5 high. The block's source is high while a pin with
int_ena's CPU bit (bit 13) has its status bit set. The report line is
`GPIO out …, enable …, in …`.

## 5. UART (`espuart`)

Parameters `irq` (its source: UART0 21), `unit`, `signal` (its TXD
output and RXD input signal in the matrix: 6 for UART0, 9 for UART1), and
for the C6's UART (§11): `sclk`, the source clock PCR selects (the model
takes it as given, CLK_CONF's selection and divider then unused),
`update`, the offset of REG_UPDATE (a write is taken at once and the bit
reads 0), `rxrst`, the bit of CONF0's rxfifo_rst (17 on the C3, 22 on the
C6; txfifo_rst the next). The
registers: FIFO (0x00: a write queues a byte, a read takes one), INT_RAW,
INT_ST, INT_ENA, INT_CLR, CLKDIV (0x14: clkdiv bits 0..11, frag bits
20..23), STATUS (0x1C: rxfifo_cnt, rxd bit 15, txfifo_cnt bits 16..25,
txd bit 31), CONF0 (bit_num, parity_en, parity, stop_bit_num, loopback
bit 14), CONF1 (the RX full and TX empty thresholds), CLK_CONF (0x78:
sclk_div_num bits 12..19, sclk_sel bits 20..21: 1 APB, 2 the RC
oscillator, 3 the crystal). Reset values: CLKDIV 0x2B6, CONF0
0x1000001C, CONF1 0xC060, CLK_CONF 0x03701000.

A bit is (sclk_div_num + 1) × (clkdiv + frag / 16) cycles of the clock
sclk_sel picks; the model counts in half bits of the time base. The
transmitter sends the 128-byte TX FIFO's bytes as frames (a start bit,
5 to 8 data bits LSB first, the parity bit when on, one stop bit or two
for 1.5 and 2), sets tx_done (bit 14) when the FIFO has run dry after the
last stop bit; the receiver starts on a falling edge of its RXD signal,
samples each bit at its middle, sets frm_err (bit 3) for a low stop bit,
and rxfifo_ovf (bit 4) when the 128-byte RX FIFO is full (the frame is
lost). rxfifo_full (bit 0) and txfifo_empty (bit 1) follow CONF1's
thresholds. The source is high while INT_RAW & INT_ENA is not 0. The
UART is an exact model (docs/sim_cm.md §8) while a frame is on the line.
The report line is `UART0 tx "…" (N bytes), rx N bytes`; the script's
`uart PIN BAUD` decodes the pin as on any machine.

## 6. The I2C master (`espi2c`) and the script's bus

### 6.1 The master

Parameters `irq` (29), `scl` and `sda` (its signals in the matrix: 53,
54), `hz` (its source clock, the 40 MHz crystal). The registers:
SCL_LOW_PERIOD, CTR (0x04: ms_mode bit 4, trans_start bit 5 and fsm_rst
bit 10 strobes, conf_upgate bit 11 a strobe the model ignores), SR (0x08:
resp_rec, bus_busy bit 4, rxfifo_cnt bits 8..13, txfifo_cnt bits
18..23), FIFO_CONF (rx_fifo_rst bit 12, tx_fifo_rst bit 13), DATA (0x1C:
a write queues a byte for the TX FIFO, a read takes one of the RX FIFO),
INT_RAW, INT_CLR, INT_ENA, INT_ST, SDA_HOLD, SDA_SAMPLE, SCL_HIGH_PERIOD
(high_period bits 0..8, wait_high_period bits 9..15), SCL_START_HOLD,
SCL_RSTART_SETUP, SCL_STOP_HOLD, SCL_STOP_SETUP, CLK_CONF (sclk_div_num
bits 0..7), COMD0..COMD7 (0x58 + 4 k: byte_num bits 0..7, ack_check_en
bit 8, ack_exp bit 9, ack_value bit 10, op_code bits 11..13, command_done
bit 31), DATE. Both FIFOs are 32 bytes.

trans_start with ms_mode runs the command list from COMD0: RSTART (6) a
start, or a repeated start from SCL low; WRITE (1) byte_num bytes from
the TX FIFO, each with its acknowledge clock, checked against ack_exp
when ack_check_en is set; READ (3) byte_num bytes into the RX FIFO, the
master acknowledging each with 0 but the last, which gets ack_value;
STOP (2); END (4), which sets end_detect (bit 3) and holds SCL low until
the next trans_start, whose list goes on from there. A WRITE with an
empty TX FIFO sets txfifo_udf (bit 6) and ends the transaction. An
acknowledge that is not the expected one sets nack (bit 10), and the
master sends a stop at once. The stop's end sets trans_complete (bit 7).
Each byte done sets byte_trans_done (bit 4). Another op code stops the
run (the model is the master only).

The wave's times are ESP-IDF's (`i2c_ll_set_bus_timing`), in cycles of
`hz` / (sclk_div_num + 1): SCL low SCL_LOW_PERIOD + 1, high high_period +
wait_high_period, SDA changed SDA_HOLD + 1 after SCL falls and sampled
SDA_SAMPLE + 1 after it rises, and the start's and stop's holds and
setups their field + 1. The master is an exact model while it runs. The
report line is `I2C0 master: N bytes written, N read, N not
acknowledged`.

### 6.2 The bus (`sim_cm_i2c.c`)

The script's `i2c SDA SCL` puts the bus of `src/sim_i2c.c` (docs/sim.md
§8.8) on two pins of the machine: two open-drain lines with pull-ups, low
while the part, the script or a device pulls them low. `sht40 ADDR [T
RH]` and `aht20 ADDR [T RH]` put a mock sensor on it, `at TIME: sht40
ADDR T RH` changes its values, `expect sht40 ADDR reads N` counts its
read-outs, and the bus checks standard-mode timing at every edge and
reports what it saw (`i2c SDA GPIO5, SCL GPIO6: …`), all as on the AVR
simulator (docs/sim.md §9.1). They work on every machine of the Cortex-M
and RV32 simulator.

## 7. SYSTIMER (`systimer`)

Parameters `irq` (the source of comparator 0; comparators 1 and 2 are the
next two: 37, 38, 39 on the C3) and `hz` (the count's clock, 16 MHz).
Two 52-bit units, unit 0 counting from reset (CONF's reset value
0x46000000: timer_unit0_work_en, bit 30; unit 1's, bit 29, clear); a unit
that is started or stopped counts on from where it was; UNITn_OP
with timer_unitn_update (bit 30) takes a snapshot of the count, which
UNITn_VALUE_HI/LO then read, and value_valid (bit 29) reads 1 at once;
UNITn_LOAD_HI/LO with UNITn_LOAD loads a count. Three comparators:
TARGETn_HI/LO the count to wait for, TARGETn_CONF (period bits 0..25,
period_mode bit 30, the unit bit 31), COMPn_LOAD latches them, CONF's
targetn_work_en (bits 24 - n) enables one. COMPn_LOAD arms comparator n
with its target, or in period mode with the count then plus the period.
It fires at the first cycle at which its unit's count has reached what
it waits for (at once when that is behind the count by less than half
the count's range), sets INT_RAW's bit n, and in period mode waits for a
period more next; otherwise it is done until loaded again.
INT_ENA, INT_CLR and INT_ST as their names say; comparator n's source is
high while its INT_RAW & INT_ENA bit is. The report line is `SYSTIMER
unit 0 at COUNT, N alarms`.

The **interrupt matrix** (`intmatrix`) maps sources to the core's 31
lines and has the lines' enables, types, priorities and threshold: its
model and the core's side are docs/sim_rv32.md §6.2.

## 8. The USB-Serial-JTAG port (`usbjtag`)

Parameter `irq` (26). The serial half of the port, with a host that is
always there and always asks: EP1 (0x00: a write puts a byte in the IN
endpoint's 64-byte packet, a read takes a byte the host sent), EP1_CONF
(0x04: wr_done bit 0, a write of 1 sends the packet; serial_in_ep_data_free
bit 1, room in the packet; serial_out_ep_data_avail bit 2, a byte from
the host), INT_RAW, INT_ST, INT_ENA, INT_CLR (serial_out_recv bit 2,
serial_in_empty bit 3). A full packet goes by itself; a byte written to
a full packet is lost. Every other register keeps what is written
(CONF0 resets to 0x4200, the pads on and D+ pulled up). The host's bytes
are kept with the time each was written into the packet, the first
65 536 of them (`J_LOG`; 4096 until task 64's gate logged more, and the
report line says `the first 65536 kept` when more came).

The script: `at TIME: usbjtag "TEXT"` (1 to 16 bytes the host sends,
escapes as `expect uart`'s), `expect usbjtag "TEXT"` (the host got
exactly TEXT). The report line is `USB_DEVICE tx "…" (N bytes[, the
first 65536 kept][, N written and not flushed|taken by the host][, N
lost: the host's port closed or the part asleep]), rx N bytes`. `cms_console_bytes` gives the
host's bytes with their times to whatever decodes a deferred log from the
console (the monitor's half is a later task's).

### 8.1 The host across a sleep that resets

With the parameters `attach` and `open` (microseconds; the C3's
manifest gives 110 000 and 300 000, the C6's none, which keeps the host
that is always there), the host is modelled across a deep sleep
(§15): the port is in the digital domain, so when core 0 powers down
(the block's `power` hook) the device leaves the bus, and when it powers
up again the host sends its first SOF `attach` later (USB 2.0
§7.1.7.3 and §7.1.7.5: a 100 ms debounce, a reset of at least 10 ms) and
has its port open `open` after that (enumeration, the driver, a monitor
reopening the port: a stand-in for a host's time, not a measurement). At
power-on the host is there from time 0. While the host is on the bus it
sends an SOF every millisecond: FRAM_NUM (0x24) counts them (11 bits)
and INT_RAW's `sof_int_raw` (bit 1) is set when a frame has begun since
INT_CLR last cleared it (read; its interrupt is not raised). A packet
flushed while the device is off the bus stays in the FIFO
(`serial_in_ep_data_free` 0, so a writer waits or drops) until the host
comes, which takes it with its first IN token; a packet the host takes
before its port is open is lost, and so is what the FIFO holds when the
part powers down again. Both are counted in the report's `lost`. A
program waits for the host with hal.usbjtag's `wait_host` and for its
record to be taken with `wait_sent` (docs/power.md §2.1);
`test/power/sim_nohost.gyr` is one that does not.

## 9. Register files (`espregs`)

A block a startup writes and nothing in the simulator depends on (the
watchdogs, the RTC controller, the cache's and the bus's controls, the
C6's PCR, PMU and LP_AON) is `espregs`: 1024 words that keep what is written and
read 0 from reset. The watchdogs therefore never bite in the simulator.
With the parameters `reset` (a register's offset) and `reset_mask` (its
bits), a store with one of those bits set is the part's software reset
(its manifest's RESET, docs/manifest.md §24.4): the machine resets
(`cms_sys_reset`, the report's `reset BLOCK at …` line), memory kept,
the core at RISCV.boot, SYSTEM's clock as the second stage leaves it.

Its parameter `rng` makes one of its words the random number register
(§13.3).

## 10. Tests

`test/sim/esp/` holds hand-assembled RV32 programs (`*.s`, with
`esp32c3.inc`, the registers they use from regs.gyr), assembled by
`test/sim/esp/assemble.sh` with Homebrew's LLVM (clang's riscv32 target,
ld.lld, llvm-objcopy; not in the suite) at RISCV.boot, and the `.hex`
files committed; each `.sim` script states how its cycles were worked out
from docs/sim_rv32.md §3.3's table and this file, and asserts them:

| case | what |
|---|---|
| `manifest_c3.sim`, `manifest_c6.sim` | the machines of the two manifests (`--manifest`) |
| `blink.sim` | GPIO8 toggled through GPIO_OUT_W1TS/W1TC at the cycles worked out, in the VCD |
| `uart.sim` | "hi\n" from UART0 at 115200 baud decoded on GPIO21, a byte from the script on GPIO20 echoed |
| `systimer.sim` | comparator 0 through the interrupt matrix to a CPU line, the core asleep in wfi until it fires |
| `i2c.sim` | the I2C master reads the mock SHT40 through the matrix, the bus's timing checked |
| `usbjtag.sim` | "log\n" to the host, a byte from the host echoed |
| `c6_blink.sim` | blink on the ESP32-C6's HP core (§11) |
| `rom_call.sim`, `rom_missing.sim`, `rom_bad.sim` | the mask ROM (§14): memcpy through its jump table, a constant through both buses and its data's initial value with `--rom`; the fetch from a ROM not loaded; a file that is not the ROM |

Compiled programs (task 56) are `test/esp/sim/`: blink on both parts,
the UART echo with a sleeping receiver and the SHT40 on both, the console
log, GPIO edges, the restart, the three tasks with two ISRs (with
`--profile`), `gyr stack` and `gyr timing` on the C6; `test/esp.sh`
boots an application image against its HEX file.

The accelerators' cases (§13) are compiled programs in
`test/accel/esp32c3/` (docs/accel.md §9): `regs.gyr` (the three at their
registers, values from FIPS 180-4 and FIPS 197 by hand), `err_sha.gyr` and
`err_aes.gyr` (every refusal of §13.1 and §13.2), and the engines' runs.

## 11. The ESP32-C6's HP core

The C6's machine is its HP core's: RV32IMAC, the time base 160 MHz and
the core at 160 MHz (the C6's clock tree is not modelled: its PCR is a
register file), with the C3's cycle table and the C3's interrupt matrix
model standing in for the HP core's own (its pipeline differs; the
figures are the model's until a board measures them). The matrix keeps
the sources' map registers in INTMTX (`intmatrix` with `layout 1`: map
registers alone, source n at 4 n, past the C3's 62 sources they read 0)
and the lines' enables, types, clears, priorities and threshold in PLIC
MX at 0x20001000 (`plicmx`: ENABLE 0x00, TYPE 0x04, CLEAR 0x08, EIP 0x0C,
PRI 0x10 + 4 l, THRESH 0x90; ESP-IDF's `plic_reg.h`), which the model
forwards to the matrix's own. GPIO (31 pins, `insel 6`), the IO MUX
(reset 0x800), SYSTIMER and the USB-Serial-JTAG are the C3's models at
the C6's addresses; so are, since task 56, UART0 (`espuart` with `sclk`
80 MHz, PLL_F80M as the HAL selects it in PCR, `update` 0x98 and `rxrst`
22) and I2C0 (`espi2c` at 0x60004000, its signals 45 and 46, the crystal's
40 MHz); LP_AON is a register file with the software reset. The LP core
and its peripherals are §15's (task 59).

## 12. What the simulator starts with instead of the boot ROM and the second stage

On a board, the C3's mask ROM loads Espressif's second-stage bootloader
from flash offset 0, which reads the partition table at 0x8000, maps the
application image's flash-resident segments into the cache's windows in
64 KB pages (`.text` at irom, `.rodata` at drom), copies its RAM segments
into SRAM, sets the CPU clock (§3) and jumps to the image's entry
(docs/esp.md §2). The simulator does none of that: the HEX file's bytes
are placed at their bus addresses directly, the flash window holds what
the image put at 0x42000000.., SYSTEM's registers read as the second
stage leaves them, the watchdogs are register files, and the core starts
at RISCV.boot with every register 0. A compiled image's startup (the RV32
backend's) sets sp to RISCV.stack, mtvec to its vector table
(RISCV.vector_align), copies `.data` and clears `.bss` itself, and routes
the sources it binds (docs/rv32.md §3, §4.1).

**An application image** (task 56): `gyr sim APP.bin --target esp32c3`
(a `.bin` that begins with the image's magic 0xE9, on a part esp_image.c
knows) is read as the second stage reads it (docs/esp.md §2): the checksum
and the appended digest must hold, the chip ID must be the part's, its
entry must be RISCV.boot; each mapped segment is placed at its load
address (the windows' addresses, where the MMU would map its pages), each
loaded segment copied to its RAM address, padding skipped; then the run is
the HEX file's. Errors: `X: not an ESP application image: …`, `X: the
bootloader would refuse the image: its checksum does not hold`, `X: an
image for chip ID N, and the P is T (chip ID M)`, `X: the image's entry …
is not where the P's core starts in the simulator, RISCV.boot …`.

## 13. The accelerators (`espsha`, `espaes`, the RNG)

The C3's SHA and AES accelerators and its random number generator, as
the engines of docs/accel.md §4.4-§4.6 use them. Sources: the ESP32-C3
TRM (v1.1), chapters "SHA Accelerator", "AES Accelerator" and "Random
Number Generator", for behaviour; the SVD (`regs.gyr`) for offsets and
reset values; ESP-IDF v5.2.1's `hal/esp32c3/include/hal/sha_ll.h`,
`aes_ll.h` and `clk_gate_ll.h` (as `periph_ctrl` uses them) for the byte
order and the reset bits. These were read from what is known of those
sources, not checked against a board: the board run of docs/accel.md §9
is what confirms them. Both models are behavioural (the registers and
when they change) and serve the accelerators' **typical mode** only, in
which the core writes a block, starts the operation, polls and reads the
result. What is not modelled stops the run with a simulator error,
never a guess.

A block's parameters `clk` (its bit in SYSTEM's PERIP_CLK_EN1) and `rst`
(the bits of PERIP_RST_EN1 that hold it in reset) gate it: an access
while the clock bit is clear or a reset bit set stops the run (`SHA: an
access while the SHA accelerator is not clocked (…)`). SYSTEM's model
(§3) resets those two registers to the SVD's reset values, 0x200 and
0x1FE: every crypto block unclocked and in reset. The C3's manifest
gives AES `clk` 0x2 and `rst` 0x12 (its own reset and the digital
signature's, which holds it too), SHA `clk` 0x4 and `rst` 0x34 (its own,
the digital signature's and the HMAC's), as ESP-IDF's periph_ctrl
clears them. Every register is a word (§1); the time a block is busy is
the model's figure, in cycles of the time base, until a board measures
it (the TRM gives none).

### 13.1 SHA (`espsha`)

MODE (0x00: 1 SHA-224, 2 SHA-256; 0, SHA-1, and the reserved values stop
the run at START or CONTINUE), T_STRING, T_LENGTH and DMA_BLOCK_NUM
(kept, the SHA-512/t and DMA modes' registers), START (0x10) and CONTINUE
(0x14), write-only: a write starts the compression of M_MEM, from the
mode's initial value (FIPS 180-4 §5.3.2, §5.3.3) for START, from the
state for CONTINUE; BUSY (0x18) reads 1 for 80 cycles after; IRQ_ENA
(kept) and CLEAR_IRQ (accepted: the interrupt is the DMA mode's); DATE
(0x20200616); H_MEM0..7 (0x40) the state; M_MEM0..15 (0x80) the block.
The byte order: M_MEM's words hold the message's bytes in memory order,
the first in the low byte, as a little-endian core stores a word it
loaded from the message; H_MEM's words likewise hold the digest's bytes
in memory order (H_MEM0 read is 0xbf1678ba for a digest that starts ba
78 16 bf), and a write of H_MEM sets the state the same way, so a state
read out can be written back (a context switch). The compression is
`sha256.c`'s, run when the block's cycles are over. DMA_START and
DMA_CONTINUE (the DMA mode), a store while BUSY, a load of H_MEM while
BUSY, and an offset with no register stop the run. The report line is
`SHA       N blocks`.

regs.gyr has START's and CONTINUE's field at bits 1..31, as the SVD
(version 18) has it; the TRM has the bit that starts the block at 0, and
ESP-IDF writes 1. regs.gyr is corrected by hand for those two registers
(docs/accel.md §4.4).

### 13.2 AES (`espaes`)

KEY_0..7 (0x00), TEXT_IN_0..3 (0x20), TEXT_OUT_0..3 (0x30, read-only),
MODE (0x40: 0 AES-128 encryption, 4 its decryption; 2 and 6, AES-256, and
the reserved values stop the run at TRIGGER), ENDIAN (0x44: kept; not 0
at TRIGGER stops the run, the model has the reset's byte order only),
TRIGGER (0x48: a 1 runs the cipher or its inverse, FIPS 197 §5.1, §5.3,
over TEXT_IN under KEY_0..3), STATE (0x4C: 1 for 24 cycles after, then
0; 2, done, is the DMA mode's), the DMA modes' IV_MEM, H_MEM, J0_MEM,
T0_MEM (0x50..0x8C), BLOCK_MODE, BLOCK_NUM, INC_SEL, AAD_BLOCK_NUM and
REMAINDER_BIT_NUM (0x94..0xA4), all kept, DMA_ENABLE (kept: 1 at TRIGGER
stops the run), INT_ENA (kept), INT_CLEAR (accepted), DATE (0x20191210).
The byte order is SHA's: each register's word holds four bytes in memory
order, the first lowest, the key's as the block's (TEXT_IN_0 = 0x33221100
for a block that starts 00 11 22 33). The cipher is the model's own
AES-128, its S-box made from FIPS 197 §5.1.1's definition. CONTINUE and
DMA_EXIT (the DMA mode), a store while busy, a load of TEXT_OUT while
busy and an offset with no register stop the run. The report line is
`AES       N blocks encrypted, N decrypted`.

### 13.3 The random number register

RNG_DATA is APB_CTRL's word at 0xB0 (the SVD's APB_CTRL_RND_DATA): the
manifest gives APB_CTRL's `espregs` block the parameter `rng` 0xB0. Each
load of that word gives the next word of the simulator's sequence, the
TRNG's of docs/sim_rp2.md §14.2 (the high half of splitmix64's next
output), from the fixed seed 0x4D6F7465 or the script's: `trng SEED`
seeds the TRNG of an RP2350 and the random number register of an ESP
part alike (docs/sim_cm.md §9). A store to it stops the run. On silicon
the word is noise only while the radio or the SAR ADC's entropy source
is on (docs/accel.md §4.6); the model has no such condition. The report
line is `APB_CTRL  N random words read`.


## 14. The mask ROM (`src/sim_rom.c`)

Phase 3, task 60. The C3's mask ROM is 384 KB in two parts (the TRM's
address map): ROM0, 256 KB at 0x40000000 on the instruction bus, and
ROM1, 128 KB at 0x40040000, which the data bus sees again at 0x3FF00000.
The manifest has them as MEMORY's `rom0`, `rom1` and `drom1` (a mirror of
`rom1`, §2.1), and its `MASK_ROM` (docs/manifest.md §30) names the ROM's
contents: Espressif's ELF file of the ROM, `esp32c3_rev3_rom.elf` from the
`esp-rom-elfs` release ESP-IDF v5.4.1 names, the ROM of the chip
revisions v0.3 and v0.4, by its SHA-256 (vendor/esp32c3/README.md). A
program calls into the ROM when its link places C symbols there (`[c]
symbols`, docs/link.md §11): the BLE controller does, through the ROM's
fixed jump table and directly.

**When it is loaded.** `gyr sim` of a program whose link names a symbol
file loads the ROM on a part whose manifest has a MASK_ROM (on another
part such a program runs as before, without one), and so does `--rom
FILE` with any image (a HEX file, an application image); `--rom` on a
machine without a mask ROM is refused (`FILE: the P has no mask ROM for
the simulator to load`). The file is `--rom`'s, else MASK_ROM.file in this
tree's `vendor/PART/rom/` beside the standard library (`STD/../vendor/
esp32c3/rom/`). A program that calls into the ROM when neither has it is
refused before the run: `sim: the program calls the esp32c3's mask ROM
(its link names [c] symbols), and the simulator has not got it: no FILE
at PATH; name it with --rom FILE (vendor/esp32c3/README.md says where it
comes from)`. Without the ROM, the regions are there and empty: a fetch
or a load from them is a bus error, `instruction fetch from 0x40000358
in the mask ROM (rom0), which the simulator has not loaded`, so the core
traps as on any bus error (docs/sim_rv32.md §4) and the report's fault
line names the reason.

**What is loaded.** The file must have MASK_ROM.sha256's digest (else `X
is not the esp32c3's mask ROM, FILE: its SHA-256 is …, MASK_ROM.sha256 is
…`) and be an ELF32 executable for RISC-V, little-endian (`X: not an
ELF32 executable for RISC-V, little-endian`). Every section of type
PROGBITS that is written, allocated or executed is placed at its address,
running on from one region into the next (the code crosses from ROM0
into ROM1): in the ROM's regions (its code and constants), or in a region
of RAM (the initial values of its data: Espressif's file has them as
written sections at the top of SRAM, 0x3FCDF060 to 0x3FCE0000, above
RISCV.stack, where the ROM's startup leaves them). A byte in neither is
refused (`section S, N bytes at A, is in neither the mask ROM's regions
nor a region of RAM`). Its BSS sections are not loaded: RAM starts at 0.
The data hold their values as linked; what the ROM's own startup and the
second stage change in them later is not modelled (§12), so a value
that ESP-IDF's startup sets is the program's to set: the ROM's
`ets_delay_us` counts by `s_ticks_per_us`, the crystal's 40 as linked,
which `hal.arch.riscv.esp_osi.register()` sets to the CPU clock with the
ROM's `ets_update_cpu_frequency`, as ESP-IDF's startup does
(docs/blob_osi.md §6.1). Limits: `MASKROM_MAX_SECTIONS` = 512 section
headers, `MASKROM_MAX_SYMS` = 16 384 function symbols.

**The report.** With the ROM loaded the report has after the time line

    maskrom   esp32c3_rev3_rom.elf: 32 sections, 393802 bytes; N calls into it, M instructions executed there
      rom     memcpy                           0x40000358 (jump table) 5

a call into the ROM being an instruction outside its regions followed by
one inside them (a return into the ROM from a callback counts too), and
each named by the ROM's symbol table: a function (STT_FUNC) that holds
the address, or an entry `__call_NAME` of the fixed jump table (four
bytes each, named NAME, "(jump table)"). The functions called are listed
most called first, then by name, at most 24 (`… calls more, to N
functions not listed`); an entry at no symbol is counted on its own
line. The instructions executed there are those whose address is in the
ROM's regions.

**A machine record** says the same with `maskrom FILE SHA256 REGION...`
after the regions (read-only, not mirrors; their mirrors count too), and
`--manifest` prints `maskrom FILE, sha256 …, in REGION...`
(docs/sim_cm.md §2).

**Tests.** `test/sim/esp/rom_*.sim` (§10) on the C3 with Espressif's
file; `test/sim/rv32/maskrom*.sim` on a test machine with a small ROM of
its own (`tiny_rom.romasm`, made into `tiny_rom.elf` by
test/sim/rv32/assemble.sh): calls by function name, a constant through a
mirror, a data value, the record printed, a file that is no ELF, a bad
`maskrom` statement, `--rom` on a machine without a mask ROM; `test/blob_osi/sim/` the BLE controller initialised
up to the stub PHY (docs/blob_osi.md §6.3), and `rom_missing` of
`test/blob_osi/run.sh` the refusal; `test/rv_corpus.sh c3` runs the
corpus's projects that call the ROM.

## 15. Deep sleep and the LP core (Phase 3 task 59)

What keeps running while an ESP part's core sleeps, and the sleep that
resets (docs/power.md), in `src/sim_esp_lp.c`, with the core's side in
`src/sim_cm.c` and `src/sim_rv32.c`. Sources: the TRMs as ESP-IDF v5.2.1
drives them (`rtc_sleep_init`, `rtc_sleep_start`, `pmu_sleep_start`,
`ulp_lp_core_run`, `lp_core_interrupts.c`), each part's regs.gyr for the
offsets; what is recalled rather than read is marked in the manifests.

**A powered-down core** (`cms_power_down(s, core, by)`, `CS_OFF`): the
core resets and stops; its cycles stop (the report's `time` line gives
its time off: `…, N off (T)`), its watermark and counts are kept. The RAM
regions that are not kept (`cm_machine.kept`, from MEMORY's `kept`,
docs/manifest.md §26) are filled with 0xA5, and every block whose
configuration has no parameter `kept` is reset (the HP domain: the GPIO,
the matrix, SYSTIMER, UART0, I2C0; the USB-Serial-JTAG keeps the bytes it
sent, as its host does). `cms_power_up(s, core, by)` wakes it: the RAM
bytes the image put there are put back (`snap`, taken at the first
reset: what the second stage would copy again), and the core starts at
the boot address with every register 0, as at power-on. The VCD's
`sleepN` is high while the core is off. The report lists each sleep:
`sleep     core 0 powered down by RTC_CNTL at C (T), woken by the RTC
timer at C (T)` (at most CMS_MAX_FAULTS, then `sleep     N more`). A core
that is off is no core that runs: the others go on, and time runs to the
next event of a model, which is what wakes it. Core 0's power-down and
power-up are told to every block with a `power` hook (the
USB-Serial-JTAG's host, §8.1).

**A light sleep** (`cms_core_gate(s, core, by)`, `CS_GATED`): the core's
clock stops after the instruction that asked for it (the store
completes), and everything is kept: registers, RAM, blocks. It counts as
asleep (the VCD's `sleepN` high), no interrupt wakes it, and only its
model's `cms_core_ungate` starts it again at the next instruction. The
report's line is `sleep     core 0 clock stopped (a light sleep) by
RTC_CNTL at C (T), woken by the RTC timer at C (T)`.

### 15.1 The C3's RTC_CNTL (`esprtc`)

A register file (1 KB) that keeps what is written, with: the software
reset of §9 (`reset`, `reset_mask`: OPTIONS0's `sw_sys_rst`); the RTC
main timer, the count of RC_SLOW (`hz`, 136 000) since power-on, latched
into TIME_LOW0/TIME_HIGH0 by TIME_UPDATE's bit 31; the alarm SLP_TIMER0
and SLP_TIMER1's low 16 bits, armed by SLP_TIMER1's `main_timer_alarm_en`
(bit 16), which sets INT_RAW's `main_timer_int_raw` (bit 10) when the
count reaches it; RESET_STATE's `reset_cause_procpu` (1 at power-on, 3
after a software reset, 5 after a deep sleep's wake); SLP_WAKEUP_CAUSE
(the wake's bit); INT_RAW (0x44: `slp_wakeup` bit 0, `slp_reject` bit 1,
`main_timer` bit 10), INT_ST (under INT_ENA; no interrupt line), INT_CLR
(0x4C) clearing them; SLP_REJECT_CAUSE (0xF0). At power-on the registers
take the SVD's reset values (`rtc_resets` in `src/sim_esp_lp.c`:
OPTIONS0 0x1C00A000, TIMER1, TIMER5, ANA_CONF, RESET_STATE, WAKEUP_STATE
0x00060000, CLK_CONF, SLOW_CLK_CONF, SDIO_CONF, BIAS_CONF, DIG_PWC
0x00555010, DIG_ISO 0xAA805080), which the second-stage bootloader
leaves as they are (docs/power.md §2.1).

STATE0's `sleep_en` (bit 31) takes WAKEUP_STATE's `wakeup_ena` (bits
15..31) and sleeps:

- a **deep sleep** when DIG_PWC's `dg_wrap_pd_en` (bit 31) is set and
  its `dg_wrap_force_pu` (bit 20) clear (the force holds the digital
  domain up, `rtc_cntl_reg.h`; ESP-IDF's `rtc_init` clears it): core 0
  powers down, and the RTC timer (enable bit 3) wakes it at the alarm
  through a reset, cause 5;
- else a **light sleep**: the digital domain stays powered, core 0's
  clock stops, and at the RTC timer's alarm it goes on after the store
  with INT_RAW's `slp_wakeup` and SLP_WAKEUP_CAUSE set: no reset. This
  is what task 59's first sleep entry did on a board, with
  `dg_wrap_force_pu` at its reset value (`test/power/sim_light.gyr`);
- **rejected** when SLP_REJECT_CONF enables a rejection for the kind
  (`deep_slp_reject_en` bit 31, `light_slp_reject_en` bit 30) and a
  source of its `sleep_reject_ena` (bits 12..29) is already asking (the
  RTC timer: its alarm past, `main_timer_int_raw` not cleared): INT_RAW's
  `slp_reject` and SLP_REJECT_CAUSE set, no sleep.

The C3's manifest gives `hz` 150 000: the simulated RC_SLOW runs fast
against its nominal 136 kHz, as a board's does (a SuperMini's about 149
kHz), so a program that sets an alarm from the nominal frequency wakes
early here too (`test/power/sim_slowclk.gyr`); hal.power calibrates it
(docs/power.md §2.1, §15.1.1 here).

Errors (simulator errors, which end the run): `a deep|light sleep with
no wake source enabled`; `a deep|light sleep that the RTC timer wakes,
and its alarm is not ahead` (the part would sleep until a reset). Not
modelled: the GPIO wake (bit 2 is taken and nothing raises it), the
light sleep's clock and power settings (the core simply stops), the RTC
watchdog, the analog I2C bus's sleep voltages. The block is `kept`; it
is not reset by the digital system's reset either (its timer and
registers go on; the cause becomes 3). Its report: `RTC_CNTL  [N deep
sleeps,] [N light sleeps (the digital domain held up),] [N rejected,]
the RTC timer at C counts`.

#### 15.1.1 TIMG0's slow-clock calibration (`esptimg`)

A register file (the timer group's watchdog keeps what is written and
never bites) with the calibration of `timer_group_reg.h`: RTCCALICFG
(0x68: `start_cycling` 12, `clk_sel` 13..14, `rdy` 15, `max` 16..30,
`start` 31; reset 0x00013000, the SVD's, cycling), RTCCALICFG1 (0x6C:
`cycling_data_vld` 0, `value` 7..31), RTCCALICFG2 (0x80: `timeout` 0,
`timeout_thres` 7..31; reset 0xFFFFFF98). `start` going from 0 to 1 counts
the crystal (`xtal`, 40 MHz) in `max` cycles of the clock `clk_sel`
names (0: the esprtc block's `hz`, 1: RC_FAST / 256, 2: a 32 kHz crystal
the board has not, a timeout): `rdy` and `value` (max · xtal / hz) when
`max` slow cycles have passed, or `timeout` at once when that count is
more than `timeout_thres`. While `start_cycling` is set `rdy` reads 1;
a `timeout_thres` of 1 sets `timeout` (ESP-IDF's way to end a cycling
count). Its report: `TIMG0  N slow-clock calibrations, the last V
crystal cycles`.

### 15.2 The C6's PMU (`c6pmu`) and LP_CLKRST (`lpclkrst`)

`c6pmu`, a register file with: SLP_WAKEUP_CNTL0's `sleep_req` (bit 31),
from the HP core, a deep sleep of core 0 with the wake enables of
SLP_WAKEUP_CNTL2 (the error `a sleep with no wake source enabled` when
it is 0); SLP_WAKEUP_STATUS0 reads the bit of the last wake;
HP_LP_CPU_COMM's `hp_trigger_lp` (bit 31) starts the LP core (the
machine's loaded core, held until then) at the parameter `entry`
(0x50000080) with every register 0, and its `lp_trigger_hp` (bit 30),
the LP core's request, wakes the HP core when the enables have the bit
the parameter `lpcore` names (11); the LP timer's target 0 wakes it when
they have `lptimer`'s (4). A wake sets LP_CLKRST's reset cause to 5.
A request while the HP core runs does nothing. Its report: `PMU  N sleeps
of the HP core, the LP core started N times, N requests from it`.
`lpclkrst`, a register file whose RESET_CAUSE (0x10) reads the cause in
bits 0..4 (1 power-on, 3 software, 5 a deep sleep).

### 15.3 The LP timer (`lptimer`)

The count of RC_SLOW (`hz`) since power-on; UPDATE's `main_timer_update`
(bit 28) latches it into MAIN_BUF0_LOW/HIGH; two one-shot targets,
TAR0/TAR1 (low word, high 16 bits), each armed by its high word's
`main_timer_tar_en` (bit 31) and disarmed when it fires: target 0 sets
INT_RAW's `soc_wakeup_int` (bit 31, the HP side's, and the PMU's timer
wake), target 1 LP_INT_RAW's `main_timer_lp_int` (bit 31, the LP core's).
INT_ST and LP_INT_ST are the raw bits under INT_ENA and LP_INT_ENA; the
CLR registers clear them. The interrupt source `irq` (LP_TIMER, 7) is high
while either is. Its report: `LP_TIMER  target 0 fired N times, target 1
N; at C counts`.

### 15.4 The LP core and LPPERI (`lpperi`)

A part with a loaded core (LOADED_CORES, docs/manifest.md §25.1) gets it
as the machine's next core: an RV32 core of its section's ISA, held at
reset, at its own clock (`cm_machine.core_clock`: the LP core's 20 MHz
against the time base's 160 MHz, eight time units a cycle), with the
cycle table of the part. Its interrupts are one line (`lp_core`,
`lp_line`: mcause 30): mie's bit 30 is writable on it, mip's bit 30 is set
while any source of its status register (`lp_src[k]`, the vector of bit
k) is high on its lines, and it is taken as `LP interrupt 30` (levels:
nothing to acknowledge). `lpperi` is a register file whose word at the
parameter `status` (0x20, INTERRUPT_SOURCE) reads those bits for the LP
core. The report's `core 1` line and `stack core 1` watermark are the LP
core's.

### 15.5 The LP pins (`lpio`) and the LP I2C master

`lpio`: OUT (0x00) and ENABLE (0x0C) with their W1TS/W1TC, IN (0x24, the
pins' levels, a free pin read high), the GPIOn registers kept. A pin
0..7 is the LP side's while LP_AON_GPIO_MUX's bit (its address the
parameter `mux`, read over the bus) says so; such a pin is driven by the
LP side, by its GPIO (OUT and ENABLE), or, when its LP IO function
(GPIOn's `mcu_sel`, bits 12..14) is 1 and an I2C master has its line on
that pin, by that line, open drain. The LP I2C master is `espi2c` (§6.1)
with the parameter `pins`, (1 + SCL) << 8 | (1 + SDA): its lines are
those pins, not the matrix's signals, it samples SDA there (a free line
reads high), and it has no `ms_mode` to check. The script's `i2c GPIO6
GPIO7` and `sht40 0x44 …` put the mock sensor on them. Its FIFOs are the
model's 32 bytes, the LP controller's 16 not enforced.

### 15.6 Tests

`test/esp/lp/` (docs/cores.md §11) and `test/power/`,
`test/hw/esp32c3/wake/` (docs/power.md §7): the C3's ten deep sleeps
and wakes by the RTC timer, `rtc_sram` kept and everything else forgotten,
the cycle counter stopped, the console's host back after each wake; the
light sleep of a domain held up (`sim_light.gyr`), a rejection
(`sim_reject.gyr`), records lost to a host not yet back (`sim_nohost.gyr`); the C6's beacon (the LP core started by the
PMU, the LP timer's ticks, the SHT40 on the LP I2C, the HP core's sleeps
and the LP core's requests, `lp_sram` kept), and an LP pin in the VCD.

## 16. Where a program needs the radio (`espradio`, Phase 3 task 64)

The C3's radio is not modelled. A block of model `espradio` stands for
a radio's registers: its first load or store ends the run, a stop of its
own (`CMS_STOP_RADIO`), reported `stop      radio at PC: NAME's register
ADDR, which the simulator does not model`, and `expect stop radio` in a
script; a load reads 0, which no instruction after it sees. It is the
point where a program needs the radio, as the BLE run's stub PHY is
(docs/blob_osi.md §6.3), and the run is otherwise clean: the stop is not
an error and not a fault.

The C3's manifest has one, `WIFI_MAC` at 0x60033000 (20 KB): the Wi-Fi
MAC's registers, where libpp.a's `hal_*` functions read and write, an
address range ESP-IDF's `reg_base.h` names no other block for. And
`EFUSE` at 0x60008800 (512 bytes) is a register file (§9): a blank
eFuse, every word 0, so the MAC address the layer reads is
00:00:00:00:00:00 (a board's is what `gyr fuse --read` decodes,
docs/esp.md §14).

The PHY's and the BLE core's windows (RTC_I2C at 0x6000E000, the BT
block at 0x60031000) stay without a block: the beacon's run faults there
when it reaches Espressif's own PHY, and `test/rv_corpus.sh` counts that
as a run up to the radio (task 61, docs/beacon.md §4). Making them
`espradio` too would end those runs as this one ends; it is left to the
next change of those goldens.

`test/hw/esp32c3/web/web.run.sim` runs the web-server gate's program
until the driver first touches WIFI_MAC (the layer's threads up, the
driver's task on its stack in the blob heap, 167 calls into the mask
ROM); `test/rv_corpus.sh c3` runs it too.
