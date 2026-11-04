# The AVR simulator — the specification of `src/sim_avr.c`

This file is the spec of the instruction-level simulator (Phase 1, task
14): the cycle-accurate model of the ATtiny85 core and of the
peripherals Phase 1 uses, the files it reads (Intel HEX, `.sim` scripts,
`.regions` side tables), what `mote sim` prints, and the instruction
decoder with its cycle table that the backend (task 15), `mote stack`
and `mote timing` (task 17) share with it. The code follows this file;
when they disagree, the code is wrong or this file is changed first, in
the same commit.

Sources, in order of authority: the ATtiny85 datasheet (Atmel 2586,
"ATtiny25/45/85", rev. 2586Q) for the part, and the AVR Instruction Set
Manual (Atmel 0856 / Microchip DS40002198) for the AVRe core's
semantics, flags and cycles. Where the Phase 1 plan says otherwise the
hardware wins (concept, "hardware truth"); the one known case is §3.

## 1. Words

- **Data address**: an address in the AVR data space, `0x0000` up to
  RAMEND: `0x00..0x1F` the register file, `0x20..0x5F` the 64 I/O
  registers, `0x60..RAMEND` the SRAM. Every address this file, the
  manifest and the simulator print is a data address, as in the
  manifest (docs/manifest.md §2); an I/O address `A` (the operand of
  `in`, `out`, `sbi`, `cbi`, `sbic`, `sbis`) is data address `A + 0x20`.
- **PC** is a word address internally; everything printed or read from a
  file (`--trace`, `--disasm`, error messages, the `.regions` table) uses
  **byte addresses**, as avr-objdump does.
- A **cycle** is one period of the system clock (`DEVICE.clock`, 1 MHz on
  a factory-fused ATtiny85). **Time** is wall-clock time since the
  program started, counted in cycles whether the core ran or not;
  **executed cycles** count only the cycles the core's clock ran (§7).
- An instruction that starts at time `t` and takes `c` cycles **ends** at
  `t + c`; the next instruction starts there.

## 2. The device

The simulator models one part, `attiny85` (the default `--target`). Its
facts come from the device manifest `hal.devices.attiny85`, loaded by
the front end exactly as `mote check --target attiny85` loads it
(docs/manifest.md), with no program of its own:

| fact | from the manifest | ATtiny85 |
|---|---|---|
| clock | `DEVICE.clock` | 1 000 000 Hz |
| flash | `DEVICE.flash.size` | 8192 bytes (4096 words; the PC wraps at 4096) |
| SRAM | `DEVICE.sram` | `0x0060`, 512 bytes, RAMEND `0x025F` |
| reserved | `DEVICE.reserved` | the 2 bytes `0x025E..0x025F` (§9.4) |
| I/O | `DEVICE.io` | `0x20..0x5F`, `sbi`/`cbi`/`sbic`/`sbis` below `0x40` |
| registers | each `reg` by name (§8) | `PINB` `0x36`, `DDRB` `0x37`, … |
| vectors | `VECTORS` by name | `INT0` 1, `PCINT0` 2, `TIMER0_OVF` 5, … |

The facts that are the core's and not the part's are constants of the
model: `SREG` `0x5F`, `SPH` `0x5E`, `SPL` `0x5D` (the AVRe core puts
them there on every part), a 10-bit stack pointer (`SPH` keeps bits 0–1,
the rest read 0; datasheet, "Stack Pointer"), one-word vectors (`rjmp`), and the
timing constants of §7 (wake-up, reset delay), which the manifest does
not state. `mote sim --manifest` prints the table the simulator uses.
A manifest without one of the registers or vectors of §8 is an error
naming it; any other device is an error ("the simulator has no model of
NAME"). The unit tests build the same table from
`sim_device_attiny85()`, whose constants are the datasheet's.

Registers the manifest declares but §8 does not model (Timer1, USI, ADC,
EEPROM, …) and I/O addresses no manifest names are plain bytes: writes
store, reads return what was stored. The first write of a non-zero value
to a register the manifest names but the simulator does not model prints
a warning naming it, once per register. The general purpose I/O
registers (`GPIOR0`..`GPIOR2`, where the micro executor keeps its state,
docs/exec.md §3) are plain bytes on the part too: they are modelled
(`mote sim --manifest` lists them as `plain`), and writing them warns of
nothing.

## 3. The core

An interpreter for the AVRe core with a 16-bit PC, the instruction set
of avr25 (ATtiny25/45/85): everything in the Instruction Set Manual
except the instructions the part does not have. 32 registers with the
pairs X (`r27:r26`), Y (`r29:r28`), Z (`r31:r30`); `SREG`
(`I T H S V N Z C`, bit 7 down to 0); the stack in SRAM, growing down,
with `push` storing then decrementing and calls pushing the return
address low byte first (so it reads high byte first from `SP+1`).

Cycles are the AVRe column of the manual (the datasheet's "Instruction
Set Summary" agrees). The table in `sim_avr.c`
(`avr_decode`/`avr_cycles`, §10) is the only place they are written:

| cycles | instructions |
|---|---|
| 1 | `add adc sub subi sbc sbci and andi or ori eor com neg inc dec cp cpc cpi mov movw ldi in out lsr ror asr swap bset bclr bst bld nop sleep wdr break` |
| 2 | `adiw sbiw rjmp ijmp sbi cbi push pop ld st ldd std lds sts` (all pointer modes) |
| 3 | `rcall icall lpm` (all three forms) |
| 4 | `ret reti` |
| 1, taken 2 | `brbs brbc` and their aliases (`breq`, `brne`, `brcs`, …) |
| 1, skip 2/3 | `cpse sbrc sbrs sbic sbis`: 1 without a skip, 2 when skipping a one-word instruction, 3 when skipping a two-word one (`lds`, `sts`) |

The plan's "two cycles of RET" is not the AVRe core: the manual and the
datasheet give `ret`/`reti` 4 cycles and `rcall`/`icall` 3 with a
two-byte PC, and the simulator follows them.

Instructions the simulator refuses, each a simulator error that names
the instruction and its PC (§6): the multiplier (`mul muls mulsu fmul
fmuls fmulsu`, avr25 has none), `jmp` and `call` (not on 8 KiB parts),
`elpm`, `eijmp`, `eicall`, `spm` (the part has it; Phase 1 does not use
self-programming), the XMEGA-only `des xch las lac lat`, every
undefined encoding, and an erased word (`0xFFFF`, a sign the program ran
off its end). The manual's undefined combinations are refused too:
`ld`/`st` with post-increment or pre-decrement whose data register is
the pointer's own (`ld r26, X+`, `st -Z, r31`, …) and `lpm r30, Z+` /
`lpm r31, Z+`.

`break` stops the simulation **before** it executes (as a debugger
would halt there): its cycle is not counted, the PC stays on it, and the
run ends with `stop break` (§9). A test program ends with `break`; a
program built for the simulator ends there when its `main` returns
(docs/avr.md §3).

Data accesses beyond RAMEND, by any instruction, are a simulator error
("unmapped data address"). A push or a call or interrupt entry that
writes below the SRAM start is a simulator error ("stack overflow"); a
pop or return that reads outside the SRAM is one too ("stack
underflow"). `sleep`
with `MCUCR.SE` clear is a one-cycle no-op. `wdr` resets the watchdog
(§8.5).

Reset state: PC 0, `SREG` 0, `SP` RAMEND, every I/O register 0 except
`MCUSR` (§8.5), all pins inputs. The register file and the SRAM read 0
at power-on (on the part they are undefined) and keep their contents
across a watchdog reset.

## 4. Interrupts

At an instruction boundary, if `SREG.I` is set and an enabled interrupt
is pending, the one with the lowest vector number is taken: 4 cycles in
which the PC of the next instruction is pushed (two bytes, low first),
`I` is cleared and the flag that caused it is cleared (`INTF0` in edge
mode, `PCIF`, `TOV0`, `OCF0A`, `OCF0B`, `WDIF`; and `WDIE` too in the
watchdog's interrupt-and-reset mode, §8.5); then the instruction at the
vector, normally an `rjmp` (2 more cycles), runs as any other
(datasheet, "Interrupt Response Time"). `reti` returns and sets `I`.

The instruction after `sei` and after `reti` always runs before an
interrupt is taken (datasheet, "Reset and Interrupt Handling": "the
instruction following SEI will be executed before any pending
interrupts"; "Interrupt Response Time" for `reti`). Setting `I` by writing
`SREG` (`out SREG`, `sts SREG`) behaves like `sei`: the next instruction
runs before an interrupt is taken. avr-gcc's prologues rely on it (`out
SPH ; out SREG, r0 ; out SPL`: the interrupt cannot land between the two
halves of `SP`), and so do the backend's (docs/avr.md §5); without it the
watermark would see a half-written `SP` (docs/stack.md §6).

Simplification: a flag that a peripheral sets during an instruction is
seen at the end of that instruction; the hardware's synchroniser can
delay the interrupt by one more instruction, which the simulator does
not model.

## 5. Sleep

`sleep` with `MCUCR.SE` set puts the core to sleep in the mode
`MCUCR.SM`: 0 idle, 1 ADC noise reduction, 2 power-down (3 is reserved:
a simulator error). Asleep, the core executes nothing and the executed
cycle counter stops; time goes on. What runs (datasheet, "Sleep Modes"):

| mode | Timer0 (clkIO) | INT0 edges | INT0 low level, PCINT, watchdog | start-up on wake |
|---|---|---|---|---|
| idle | runs | detected | detected | none |
| ADC noise reduction | stopped | not detected | detected | none |
| power-down | stopped | not detected | detected | 6 cycles |

The core wakes when an interrupt is pending, enabled and `SREG.I` is
set (with `I` clear nothing wakes it but a reset; it sleeps until the
run ends). Waking takes the mode's start-up time (power-down: 6 CK with
the factory fuses CKSEL = 0010, SUT = 10, from the datasheet's start-up
times of the calibrated internal oscillator; the simulator counts 6
system clock cycles), during which the core still counts as asleep, then
the 4 extra cycles the datasheet adds to the interrupt response from
sleep ("Interrupt Response Time"), counted as executed cycles, then the
normal 4-cycle interrupt entry of §4. After `reti` the program
continues after the `sleep`. A pending interrupt when `sleep` executes
(the `sei; sleep` idiom with a flag already set) wakes the core at once,
with the same latency.

The report gives the time asleep, start-up included (§9).

## 6. Errors

Simulator errors are diagnostics (`mote: error: …`, docs: AGENTS.md),
printed with the PC (byte address) and the cycle, as in

    mote: error: at 0x0004 (cycle 2): mul r16, r17: MUL is not an instruction of the attiny85 (avr25 has no multiplier)

A simulator error in the core or a peripheral ends the run (`stop
error`); the report is still printed. A write-hook violation (§9.3) and
a failed expectation (§9.2) are errors that do not end the run. `mote
sim` exits 1 when any error was reported, 2 for bad command lines and
unreadable files, 0 otherwise.

## 7. Time

Time starts at 0 with the first instruction at the reset vector (the
power-on reset delay is not simulated: script times count from the
program's start). Each instruction advances time and the executed
cycles by its cycles; interrupt entry by 4. Asleep, time advances and
executed cycles do not. A watchdog reset (§8.5) holds the core in reset
for the datasheet's reset delay, 14 CK + 64 ms with the factory fuses
(the same start-up table), i.e. `14 + clock × 0.064` cycles (64 014 at
1 MHz), during which time advances and executed cycles do not; the
report gives it as time in reset.

`--until TIME` (and the script's `until`) ends the run at the first
instruction boundary at or after TIME (asleep or in reset: exactly at
TIME). Times are written `N` or `N.F` followed by a unit: `ns`, `us`,
`ms`, `s` or `cycles`; a time is converted to cycles of the device clock
and rounded down. Without either, a run ends after 1 s.

Peripheral timing within an instruction that starts at `t` and takes
`c` cycles: its register reads and writes reach the peripherals first,
then their clocks advance by its `c` cycles, so a timer started (or a
watchdog enabled) by an instruction counts that instruction's cycles. A
pin it drives changes at its end, `t + c`, which is the time the
timeline records; `PINB` reads see the levels of cycle `t − 1` (§8.1);
the watchdog's 4-cycle window (§8.5) is measured between the ends of the
two writes.

## 8. Peripherals

Each peripheral is a small struct in `struct sim` with a reset, a
`step(cycles)` and a register read/write hook; the core routes every
access to an I/O register to the peripheral that owns it (`sim_avr.c`,
`periphs[]`). Writes carry a mask: `out`, `sts` and `st` write all eight
bits; `sbi` and `cbi` write only their bit (datasheet, "I/O Memory": on
this part they "only operate on the specified bit"), so `sbi PINB, n`
toggles one pin. Flags that are cleared by writing 1 (`TIFR`, `GIFR`,
`WDTCR.WDIF`) are cleared by the bits written as 1.

The modelled registers (the manifest's names, §2): `PINB DDRB PORTB`
(GPIO), `GIMSK GIFR PCMSK` and `MCUCR.ISC0` (external interrupts),
`TCCR0A TCCR0B TCNT0 OCR0A OCR0B TIMSK TIFR GTCCR` (Timer0), `WDTCR
MCUSR` (watchdog), `MCUCR` (sleep, `PUD`).

### 8.1 GPIO

Port B, pins `PB0..PB5`. A pin's level is
- the `PORTB` bit when its `DDRB` bit is set (an output);
- else the level the script drives (§9.1), if it drives one;
- else high when its `PORTB` bit is set and `MCUCR.PUD` is clear (the
  pull-up);
- else floating, `z`, which reads as 0.

Writing 1 to a `PINB` bit toggles the `PORTB` bit (datasheet, "Toggling
the Pin"); writing 0 does nothing. Reading `PINB` returns the levels
through the input synchroniser: an instruction starting at time `t`
reads the levels of the cycle before, `t − 1`, so `out PORTB` followed
directly by `in PINB` reads the old value and needs a `nop` between
them, as on the part (datasheet, "Reading the Pin Value"). Bits 6–7
read 0, as do the unused bits of `DDRB` and `PORTB`. A pin that is an output while the script drives it is
contention: the output wins and a warning names the pin and the cycle,
once per pin. `PB5` is a plain I/O pin (as with `RSTDISBL` programmed);
external reset is not modelled.

### 8.2 External interrupts

`PCIF` (`GIFR` bit 5) is set on every change of the logic level of a pin
whose `PCMSK` bit is set, in every mode, whether the pin is an input or
an output (datasheet, "External Interrupts"); `GIMSK.PCIE` enables
vector `PCINT0`. `INT0` on `PB2` (the manifest's `INTERRUPTS` pin)
follows `MCUCR.ISC0`: 0 a low level (pending while the pin is low, no
flag; a floating pin reads low, so it is pending too), 1 any change, 2 a
falling edge, 3 a rising edge (these set `INTF0`, only while the I/O
clock runs: awake or idle); `GIMSK.INT0` enables vector
`INT0`. `GIFR` flags are cleared by writing 1. Simplification: the
flags are set at the cycle of the change, without the synchroniser's
2–3 cycle delay.

### 8.3 Timer0

The 8-bit counter with its 10-bit prescaler, which runs freely from
reset whether the timer is selected or not and is reset by writing
`GTCCR.PSR0` (held in reset while `GTCCR.TSM` is set). `TCCR0B.CS0`: 0
stopped, 1–5 clkIO / 1, 8, 64, 256, 1024; a timer clock comes when the
prescaler reaches a multiple of the division, so the first one after
starting the timer can come early, as on the part (datasheet,
"Timer/Counter Prescaler"). The waveform modes `WGM0` (`TCCR0B.WGM02 : TCCR0A.WGM0`): 0 normal, 2 CTC
(top `OCR0A`), 3 and 7 fast PWM (top `0xFF` / `OCR0A`), 1 and 5 phase
correct (top `0xFF` / `OCR0A`); 4 and 6 are reserved.

On each timer clock: if `TCNT0` equals `OCR0A` (`OCR0B`), `OCF0A`
(`OCF0B`) is set, unless `TCNT0` was written since the previous timer
clock; then the counter moves: in normal mode up, setting `TOV0` when it
wraps from `0xFF` to 0; in CTC up, cleared to 0 instead when it equals
`OCR0A` (`TOV0` only when it wraps from `0xFF`); in fast PWM up, cleared
at top with `TOV0` set; in phase correct up to top and down to 0, with
`TOV0` set at 0. In the PWM modes `OCR0A`/`OCR0B` are double buffered:
the value written takes effect at top (phase correct) or when the
counter restarts from 0 (fast PWM); reads return the buffer. `TIFR`
flags are cleared by writing 1; `TIMSK.TOIE0`, `OCIE0A`, `OCIE0B` enable
vectors `TIMER0_OVF`, `TIMER0_COMPA`, `TIMER0_COMPB`.

Not modelled, each a simulator error when a write selects it: the
output compare pins (`COM0A`, `COM0B` non-zero), the external clock on
`T0` (`CS0` 6 and 7), and the reserved modes 4 and 6. `FOC0A`/`FOC0B`
only affect the output pins and do nothing here.

### 8.4 Sleep control

`MCUCR.SE` and `MCUCR.SM` select what `sleep` does (§5); `MCUCR.PUD`
disables every pull-up (§8.1). `BODS`/`BODSE` are stored and ignored.

### 8.5 Watchdog

The watchdog counts in time (it has its own 128 kHz oscillator, so it
runs asleep too): a timeout comes `2048 × 2^WDP` oscillator cycles after
it was last reset, i.e. `2048 × 2^WDP × clock / 128 000` system cycles
(16 ms for `WDP` = 0, 8 s for 9; 10–15 are reserved and a simulator
error). `wdr`, enabling it from stopped, and a timeout restart the
count. Its modes (datasheet, "Watchdog Timer", fuse `WDTON`
unprogrammed):

| `WDE` | `WDIE` | at a timeout |
|---|---|---|
| 0 | 0 | stopped |
| 0 | 1 | sets `WDIF` (vector `WDT`) |
| 1 | 0 | resets the part |
| 1 | 1 | sets `WDIF`, and the interrupt clears `WDIE` (so the next timeout resets); a timeout while `WDIF` is still set resets |

`WDTCR` writes follow the timed sequence: `WDE` can always be set; to
clear it or change `WDP`, one write sets `WDCE` and `WDE` together, and
a write within the next 4 cycles sets `WDE` and `WDP` as wanted (other
writes leave them unchanged; the datasheet: `WDCE` "must also be set
when changing the prescaler bits", so a write that enables a stopped
watchdog sets `WDE` but leaves `WDP` as it was). `WDCE` reads 1 during
those 4 cycles.
`WDIF` is cleared by writing 1; `WDIE` is free. `WDE` reads (and acts)
as 1 while `MCUSR.WDRF` is set.

A watchdog reset happens at the next instruction boundary after the
timeout: the reset state of §3 (registers and SRAM keep their
contents), `MCUSR.WDRF` set and the other reset flags kept (`MCUSR`
starts as `PORF` at power-on; writing 0 clears flags), so `WDTCR` comes
out of it with `WDE` set and `WDP` 0, as on the part; then the reset
delay of §7, during which the watchdog does not count. The report lists
each reset with its time and the reserved bytes at that moment (§9.4).

Not modelled: the clock prescaler `CLKPR` (the clock is the manifest's,
fixed; `CLKPR` is a plain byte), brown-out, external and power-on reset
after the start, and the analog peripherals.

## 9. `mote sim`

    mote sim PROG.hex [SCRIPT.sim] [--script FILE] [--until TIME]
             [--vcd FILE] [--trace] [--regions FILE] [--profile] [--target NAME]
    mote sim --disasm PROG.hex
    mote sim --manifest
    mote sim PROG.mt… [SCRIPT.sim] [options]

loads `PROG.hex` (Intel HEX: record types 00, 01, 02, 04, with 03 and 05
ignored; every checksum checked; data past the flash is an error), runs
it until `--until`, `break`, or a simulator error, checks the script's
expectations, and prints the report on stdout:

    stop      break at 0x0012
    time      1300 cycles (1.300 ms), 1234 executed, 66 asleep (66.000 us)
    stack     6 bytes (lowest SP 0x0257)
    uart PB1  "Hi\n" (3 bytes at 9600 baud)
    reset     watchdog at 16014 (16.014 ms), reserved 0x025e: 03 12
    mem       0x0060: 01 02 03
    profile     calls       min       max  function
                   29         6         6  0x0044
    expect    3 met

`stop` is `break at PC`, `until`, `until (asleep, MODE)`, `until (in
reset)` or `error at PC`. `time` gives the time and the executed and
asleep cycles; `, N in reset (…)` is added when there was a reset.
`stack` is the watermark (§9.5). One `uart` line per decoder, one
`reset` line per reset (at most `SIM_MAX_RESETS`, then a count), one
`mem` line per `print`, the profile with `--profile` (§9.9), and `expect N met` (or `expect M met, F failed`)
when the script has expectations; each failure is also an error. Times
print in the largest unit of `us`, `ms`, `s` in which they are at least
1, truncated to three decimals. Diagnostics go to stderr, the report to
stdout.

Options:
- `SCRIPT.sim` (a positional argument ending in `.sim`) or `--script
  FILE`: the script (§9.1).
- `--until TIME`: the run length (§7); wins over the script's `until`.
- `--vcd FILE`: writes the pin timeline as a VCD file (§9.6); `-` writes
  it to stdout after the report.
- `--trace`: prints every instruction as it executes, and every event
  (scripted pin, interrupt, sleep, wake, watchdog timeout, reset, break),
  before the report:

           cycle    pc  instruction                  cyc  effect
               0  0000  ldi r16, 0x05                  1  r16=05
               1  0002  out 0x17, r16                  1  DDRB=05
               2  0004  rjmp .-2 -> 0x0004             2
              17  ----  sleep (power-down)

  The columns: the cycle (time) the instruction starts, its PC, its text
  (avr-objdump's mnemonic and operands; relative jumps add `-> TARGET`),
  its cycles, and its effect: the registers that changed (`r16=05`),
  `SREG` as its set flags (`sreg=HZ`, `sreg=-` for none), `SP`
  (`sp=025d`), and stores to I/O or SRAM (the register's name or the
  address: `PORTB=01`, `[0x0060]=2a`). Events print as `cycle  ----
  event` (a scripted write: `mem 0x0031: 3 bytes (script)`).
- `--regions FILE`: the write hook's side table (§9.3). Without it,
  `PROG.regions` beside `PROG.hex` is loaded when it exists.
- `--profile`: times every call (§9.9) and adds the table to the report.
- `--disasm`: prints the static disassembly of the loaded bytes instead
  of running them, line for line what `avr-objdump -D -z -m avr25`
  prints for the same Intel HEX file (without its headers; a two-word
  instruction cut off by the end of the image prints as `.word`).
- `--manifest`: prints the device table of §2 instead of running; no
  image is needed.
- `--target NAME`: the device (default `attiny85`, the only model).

Instead of an image, the program's `.mt` files can be given: `mote sim`
builds them with the AVR backend for the target (docs/avr.md §11) and
runs the image it made, with the write hook's side table of that build
(docs/avr.md §9) unless `--regions` names another. Errors of the build
are reported as `mote build` reports them, and nothing runs (exit 1).
The build is one for the simulator (`mote build --sim`, docs/avr.md
§3): the simulator can exit, so a `fn main` that returns is accepted and
the run ends at the `break` after it (`expect stop break`), where an
image for the part refuses it (doc.pdf: "a part that cannot exit treats
a returning main as a compile error").
So a golden case can be a `.sim` script whose first line is `# mote: sim
PROG.mt` (test/avr).

### 9.1 Scripts

A `.sim` script is UTF-8 text, one statement per line, `#` starting a
comment to the end of the line. Pins are the manifest's pin names
(`PB0`…`PB5`). Statements:

| statement | meaning |
|---|---|
| `until TIME` | the run length, unless `--until` is given |
| `at TIME: PIN high` / `low` / `z` | from TIME on, the script drives PIN high or low, or stops driving it (`z`) |
| `at TIME: mem ADDR VALUE…` | at TIME, 1 to 16 bytes are written into data memory from ADDR: an I/O register as a store would write it (through its peripheral), SRAM as it is, by no instruction (the write hook does not see it). At time 0 they are there before the first instruction: a seed in `GPIOR0..2`, which the startup leaves alone (test/fuzz_bytes.sh, docs/bytes.md §9) |
| `uart PIN BAUD` | decode PIN as an 8N1 UART output at BAUD (§9.7) |
| `print mem ADDR [COUNT]` | the report prints COUNT bytes (default 1) of data memory at ADDR at the end of the run |
| `expect PIN toggles N` | PIN's logic level changed exactly N times during the run |
| `expect PIN toggles at TIME…` | … exactly at these times, in order (one change per time) |
| `expect PIN high` / `low` / `z` `at TIME` | PIN's level at TIME |
| `expect uart PIN "TEXT"` | the bytes decoded on PIN are exactly TEXT (escapes `\n \r \t \\ \" \xNN`) |
| `expect mem ADDR VALUE…` | the data bytes at ADDR, ADDR+1, … at the end of the run |
| `expect cycles N` | the executed cycles at the end of the run |
| `expect stop break` / `until` / `sleep` / `error` | how the run ended (`sleep`: by `until` while asleep) |
| `expect resets N` | the number of watchdog resets |

Numbers are decimal or `0x` hex. `at` statements may come in any order;
two at the same time apply in script order. `print mem` prints at most
256 bytes; `expect uart` needs a `uart` statement for the pin. A script error is reported
at its line (`t.sim:3:9: error: …`) and nothing runs. Each expectation
that fails is an error at its line, after the run, with what was seen.
A pin's **logic level** is what `PINB` would read: high is 1, low and
`z` are 0.

### 9.2 Expectations

Expectations are checked after the run, against the timeline, the
decoders and the final state. They make a golden test's intent explicit
(and are how tasks 18 and 22 assert pin toggles at exact cycles and a
result byte in SRAM): `expect` lines that hold print nothing but the
`expect N met` summary; one that fails is an error at its line that says
what was seen (a `toggles at` lists at most 16 of the times), so `mote
sim` exits 1.

### 9.3 The write hook

A **regions file** is the side table the compiler emits in debug builds
(task 15; the root-inference check of task 8): data regions that no
store may reach while the PC is in a range — memory the program has
freed or truncated at that program point. Format:

    # comment
    version 1
    region PC_LO PC_HI ADDR_LO ADDR_HI NAME…
    tail PC_LO PC_HI LEN_ADDR LEN_BYTES ELEM0 ELEM_SIZE ADDR_HI NAME…

`version 1` comes first. Each `region` line: the PC range `[PC_LO,
PC_HI)` in byte addresses, the data range `[ADDR_LO, ADDR_HI)`, and a
free-text name for messages (the rest of the line). A `tail` line is a
region whose start moves: the elements of an array beyond its current
length (after a `pop()` or a `push()`, docs/avr.md §9), the data range
`[ELEM0 + len × ELEM_SIZE, ADDR_HI)` where `len` is the `LEN_BYTES`-byte
(1 or 2) little-endian value at `LEN_ADDR` when the store happens (an
empty range when that passes `ADDR_HI`). Numbers are decimal or `0x` hex;
both ranges (for a tail, `[ELEM0, ADDR_HI)`) must be non-empty and within
the flash and the data space, a tail's length within the data space and
its element size not 0. A malformed line is an error at its line and
nothing runs.

Every write to the SRAM — `st`, `std`, `sts`, `push`, and the return
address stored by `rcall`, `icall` and interrupt entry — is checked: if
the storing instruction's PC is in a region's PC range and an address
written is in its data range, the simulator reports

    mote: error: at 0x0044 (cycle 120): store to 0x0061 hits region 'buf[2..4]' [0x0060, 0x0064) at PC [0x0040, 0x0058)

(for a tail, the data range printed is the one the length gave at that
store) and the run goes on (the store happens, as on the part). For
interrupt entry the PC is that of the interrupted instruction.

### 9.4 Reserved bytes

The top `DEVICE.reserved` bytes of SRAM belong to the runtime (task 18:
the trap handler writes a reason code and the faulting address there
before a watchdog reset; `power.wake_cause()` reads them at boot). The
simulator keeps them, like all SRAM, across a watchdog reset and prints
them in each `reset` line of the report; `print mem` and `expect mem`
read them at the end.

### 9.5 Stack watermark

The watermark is the lowest value of `SP` sampled after every `push`,
call and interrupt entry and after every write to `SPL` (a write to
`SPH` alone does not sample: compilers and the datasheet's examples
write `SPH` first, and the half-written pointer is not a stack depth).
The report prints it and the depth below the stack top, RAMEND minus
the reserved bytes (`0x025D` on the ATtiny85): `stack 6 bytes (lowest
SP 0x0257)`, or `stack 0 bytes` when nothing was pushed. `mote sim
FILE.mt` knows the top of the image it built (`RAMEND` itself when the
program keeps no reserved bytes, docs/avr.md §2) and measures from there
(`sim_set_stack_top`). `mote sim
FILE.mt` compares this depth with the bound `mote stack` computes for the
build and reports an error when it is passed (docs/stack.md §6).

### 9.6 VCD

`--vcd FILE` (the concept's `mote sim --vcd`) writes the timeline of the
pins (`PB0`…`PB5`, values `0`, `1`, `z`) and a `sleep` signal (1 while
asleep or in reset) as a Value Change Dump (IEEE 1364 §18) for GTKWave
or PulseView; a `$comment` line names the device, its clock and the
factor from cycles to VCD time. The timescale is
the largest of `1 s, 100 ms, …, 1 fs` that divides the clock period, and
times are cycles times the period in that unit, so at 1 MHz `$timescale
1 us` and `#1200` is cycle 1200. The file has no `$date`, so it is
deterministic. A change is stamped with the time it happens: the end of
the instruction that drove it (§7) or the scripted time.

### 9.7 UART capture

`uart PIN BAUD` decodes PIN's logic level as an asynchronous 8N1 line,
idle high, least significant bit first: a falling edge while idle starts
a frame, the start bit is sampled half a bit later (a high there is a
glitch and the decoder goes back to idle), the data bits and the stop
bit one bit time apart from there. A bit time is `clock / BAUD` cycles,
kept exact (sample `i` is at `t0 + ⌊(2i + 1) × clock / (2 × BAUD)⌋`). A
low stop bit is a framing error: the byte is kept and counted, and the
report adds `, N framing errors`. The decoded bytes print as a C string
literal.

### 9.8 Limits

Fixed tables, each an error naming its limit when full: `SIM_MAX_EVENTS`
(4096 `at` statements, a `mem` one of at most 16 bytes), `SIM_MAX_EXPECTS` (256), `SIM_MAX_PRINTS` (64),
`SIM_MAX_UARTS` (4 decoders), `SIM_MAX_UART_BYTES` (65536 bytes per
decoder; later bytes are dropped), `SIM_MAX_REGIONS` (1024),
`SIM_MAX_CHANGES` (1 000 000 pin changes in the timeline; later ones
are not recorded), `SIM_MAX_RESETS` (64 listed), `SIM_MAX_UNMODELLED`
(64 manifest registers without a model), `SIM_MAX_PROFILE_DEPTH` (512
nested calls the profile follows; deeper ones are not timed). Everything is allocated from
the arena `sim_new()` is given; files are read through the source map.

### 9.9 Profile

`--profile` times every call: a call is entered by `rcall`/`icall` (at
its target) or by an interrupt (at the target of the vector's `rjmp`,
after that `rjmp` ran), and it lasts from its first instruction to the
end of the `ret`/`reti` that pops the return address it pushed. Its
cycles are executed cycles (time asleep is not counted) without the
interrupts that landed in it (from the wake-up or the entry to the end
of their `reti`), so a function's number does not depend on when
interrupts came: it is what `mote timing` computes (docs/stack.md §4,
§6). Frames left without a return (the trap handler pops its return
address and resets) are dropped when a return finds the stack above
them, and all open calls end at a reset.

The report gives one line per entry address with its calls and their
least and most cycles, in address order; `mote sim FILE.mt` names the
functions (from the build), an image alone shows addresses only:

    profile     calls       min       max  function
                   77        82        82  0x008c tick
                   68        94       183  0x00dc wide

`mote sim FILE.mt --profile` then checks the numbers against the
build's analysis and prints `bound` and `timing` lines (docs/stack.md
§6); without `--profile` it still checks the watermark.

## 10. The API (`sim_avr.h`)

The decoder and its cycle table are exported for the backend (task 15:
size records, its own encodings checked against the decoder) and for
`mote timing` (task 17), so that a cycle count is written in one place:

- `int avr_decode(uint16_t w0, uint16_t w1, struct avr_insn *i)` decodes
  one instruction (`w1` is the following word, used by `lds`/`sts`/
  `jmp`/`call`): its kind (`enum avr_op`), length in words, operands and
  base cycles. It returns the length, or 0 for an undefined encoding
  (`i->op == AVR_UNDEF`, one word).
- `unsigned avr_cycles(const struct avr_insn *i, int taken, unsigned
  skipped)`: the cycles of one execution — the base, plus 1 for a taken
  branch, plus the skipped instruction's length in words for a skip.
- `int avr_avr25(int op)`: whether the ATtiny85 core has the
  instruction (§3).
- `void avr_text(const struct avr_insn *i, uint32_t pc, struct
  avr_text *t)`: mnemonic, operands and comment as avr-objdump prints
  them (`pc` is the byte address, for branch targets).

The simulator, for `mote sim` and for the tasks that run programs
(`mote test` reads its result byte with `sim_data()`):

- `sim_device_attiny85()` fills a `struct sim_device` with the
  datasheet's constants; `mote sim` builds the same from the manifest
  (§2). `sim_new(arena, device)` powers a part on with erased flash.
- `sim_load_hex`, `sim_load_script`, `sim_load_regions` take a
  source-map file (`diag_load_file`) and report errors at its lines;
  `sim_load_words` puts words in flash directly.
- `sim_set_profile` turns the profile on (with the names of the entry
  addresses, or none); `sim_profile` reads one entry's calls and cycles.
- `sim_parse_time`, `sim_set_until`, `sim_set_trace`; `sim_run` runs to
  a stop, `sim_step` takes one step (an instruction, an interrupt entry,
  a wake-up, or a stretch of sleep or reset up to the next event).
- After the run: `sim_check` (the expectations), `sim_report`,
  `sim_write_vcd`, and the state: `sim_data` (the whole data space),
  `sim_pc`, `sim_cycles`, `sim_time`, `sim_asleep`, `sim_resets`,
  `sim_lowest_sp`, `sim_stopped`.

## 11. Tests

- `test/sim/isa.txt`, run by `test/unit/test_sim.c`: one block per
  single-instruction test — the code (each word with the assembly it
  must disassemble to, as avr-as encoded it), the initial registers,
  flags, pointers and memory, the number of steps, and the expected
  registers, flags (all eight, exactly), memory, PC and cycles, taken by
  hand from the manual's operation and flag formulas. The file's own
  header documents the syntax.
  The table also covers flag edge cases, every pointer mode, the skip
  and branch cycle differences, the input synchroniser, interrupt entry
  and the `sei` rule, the peripherals through their registers (Timer0's
  prescaler, compare blocking and modes, the watchdog's timed sequence,
  INT0's sense modes, pull-ups, sleep), and every refused instruction.
  The words come from avr-as and the text from avr-objdump, so the
  decoder is checked against binutils on every line.
- `test/sim/*.sim`: golden cases (test/golden.sh; the first line is `#
  mote: sim …`), running the programs beside them (`*.hex`, assembled
  from the `*.s` next to them with `test/sim/assemble.sh`, which needs
  avr-binutils and is not part of the suite). The ones that state timing
  say in a comment how the cycles were worked out and assert them with
  `expect`: `toggle.sim` (a scripted toggle and its echo in the VCD on
  the right cycles), `sleep_pcint.sim` (the executed cycles stop in
  power-down until a scripted PCINT), `timer0.sim`, `ctc_int0.sim`,
  `pwm.sim`, `wdt.sim`, `wdt_int.sim`, `profile.sim` (§9.9: ctc_int0's
  handlers timed); `disasm.sim` is the disassembly of
  every instruction form, identical to avr-objdump's; the `err_*.sim`
  cases are the error paths, with script errors annotated as `# //
  error@+0: message`.
