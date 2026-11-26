# The AVR simulator — the specification of `src/sim_avr.c`

This file is the spec of the instruction-level simulator (Phase 1, task
14): the cycle-accurate model of the ATtiny85 core and of the
peripherals Phase 1 uses, the files it reads (Intel HEX, `.sim` scripts,
`.regions` side tables), what `mote sim` prints, and the instruction
decoder with its cycle table that the backend (task 15), `mote stack`
and `mote timing` (task 17) share with it; and of `src/sim_i2c.c`, the
I2C bus with its mock devices that the USI's model drives (§8.7–§8.10,
task 22). What the AVR simulator shares with the Cortex-M simulator
(docs/sim_cm.md) — the text files, Intel HEX, the script of §9.1–§9.2,
the write hook's regions of §9.3, the uart decoders of §9.7, the
timeline and the VCD of §9.6 — is `src/sim_common.c`, specified here.
The code follows this file;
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

The simulator models any part whose manifest gives what its models need
(the default `--target` is `attiny85`, the CLI's default part, §9); nothing in
`src/sim_avr.c` names one. The device table is built from the manifest,
loaded by the front end exactly as `mote check --target NAME` loads it
(docs/manifest.md), with no program of its own (`device_from_manifest`
in `src/driver.c`):

| fact | from the manifest | ATtiny85 | ATmega328P |
|---|---|---|---|
| clock | `DEVICE.clock` (or the project's, docs/manifest.md §13) | 1 000 000 Hz | 1 000 000 Hz |
| core | `DEVICE.arch` | avr25, 1-word vectors | avr5 (`jmp`, `call`, `mul`), 2-word vectors |
| flash | `DEVICE.flash.size` (a power of two, at most 64 KiB) | 8192 bytes (the PC wraps at 4096 words) | 32768 bytes |
| SRAM | `DEVICE.sram` (starting at most at `0x0100`) | `0x0060`, 512 bytes | `0x0100`, 2048 bytes |
| reserved | `DEVICE.reserved` | 2 bytes (§9.4) | 2 bytes |
| I/O | `DEVICE.io`; from its end to SRAM, extended I/O (`lds`/`sts`) | `0x20..0x5F` | `0x20..0x5F`, extended `0x60..0xFF` |
| ports | each port letter of the pins: `PINx`, `DDRx`, `PORTx` (§8.1) | B | B, C, D |
| models | `SYSTEM`, `TIMER0`, `TIMER1`, `PIN_CHANGES`, `USARTS`, `USI` (docs/manifest.md §14) | `MCUCR`, `WDTCR`, Timer0, `PCMSK`, the USI | `SMCR`, `WDTCSR`, Timer0 and Timer1 in extended I/O, `PCMSK0..2`, USART0 |
| interrupts | each model's vectors, with their `ENABLES` and `FLAGS` fields | `INT0` 1, `PCINT0` 2, `TIMER0_OVF` 5, … | `INT0` 1, `PCINT0..2` 3–5, `WDT` 6, … |

The facts that are the core's and not the part's are constants of the
model: `SREG` `0x5F`, `SPH` `0x5E`, `SPL` `0x5D` (the AVRe core puts
them there on every part), a stack pointer as wide as RAMEND needs (the
ATtiny85's 10 bits: `SPH` keeps bits 0–1; datasheet, "Stack Pointer"),
the bit layouts of the Timer/Counter and USART blocks (the same on every
AVR part that has them), and the timing constants of §7 (wake-up, reset
delay), which the manifest does not state. `mote sim --manifest` prints
the table the simulator uses. A manifest whose memory map the simulator
cannot model, or whose `SYSTEM` lacks a register its models need, is an
error naming it (`test/avr5/err_sim_huge.sim`). The unit tests build the
ATtiny85's table themselves (`test/unit/test_sim.c`).

Registers the manifest declares but §8 does not model (the ATtiny85's
Timer1, ADC, EEPROM, …) and I/O addresses no manifest names are plain bytes: writes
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
except the instructions the part does not have; on an avr5 part (the
manifest's `Arch.Avr5`, the ATmega328P) also `jmp` (3 cycles), `call` (4)
and the multiplier, `mul muls mulsu fmul fmuls fmulsu` (2, the product in
`r1:r0`, `C` its bit 15, `Z` when it is 0). On an avr25 part they are
refused as before. 32 registers with the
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
vector (vector k at word k, or 2k on a part with 2-word vectors),
normally an `rjmp` (2 more cycles) or a `jmp` (3), runs as any other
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

`sleep` with the sleep register's `se` set (SYSTEM.sleep: the ATtiny85's
`MCUCR`, the ATmega328P's `SMCR`) puts the core to sleep in the mode of
its `sm` field: 0 idle, 1 ADC noise reduction, 2 power-down (another
mode is a simulator error naming the register). Asleep, the core executes nothing and the executed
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

The models, by kind, with the registers the manifest names for them
(§2, docs/manifest.md §14): the ports (GPIO), the pin interrupts (each
`PIN_CHANGES` bank and its mask, `INT0` and SYSTEM's `int_sense`, each
with its vector's `ENABLES` and `FLAGS` fields), Timer0 (`TIMER0`),
the 16-bit Timer1 (`TIMER1`, §8.3.1), the watchdog (SYSTEM's `watchdog` and `reset_flags`), sleep and the pull-ups
(SYSTEM's `sleep`, `pull_ups`), the USARTs' transmitters (`USARTS`,
§8.6) and the USI (`USI`, §8.7). On the ATtiny85: `PINB DDRB PORTB`,
`GIMSK GIFR PCMSK` and `MCUCR.ISC0`, `TCCR0A TCCR0B TCNT0 OCR0A OCR0B
TIMSK TIFR GTCCR`, `WDTCR MCUSR`, `MCUCR`, `USIDR USIBR USISR USICR`. A register that holds a vector's flag is a flag
register: every bit written as 1 clears.

### 8.1 GPIO

Every port the manifest's pins name (ports of 8 pins; the ATtiny85's
port B, `PB0..PB5`; the ATmega328P's B, C and D). A pin's level is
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

A pin change bank's flag (the ATtiny85's `PCIF`, `GIFR` bit 5) is set on
every change of the logic level of a pin whose mask bit is set (bit k of
the bank's mask register is its interrupt's `INTERRUPTS` pin k), in every mode, whether the pin is an input or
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

The prescaler and the counter advance from timer clock to timer clock,
not cycle by cycle, and while the core waits (asleep, in reset, in the
bootloader's model) time runs, in normal mode, straight to the timer
clock that sets the next flag (an overflow or a compare match): the
clocks between change only `TCNT0`. Both give the same states as one
step per cycle; they make a minute of the executor's ticks a fraction of
a second.

Not modelled, each a simulator error when a write selects it: the
output compare pins (`COM0A`, `COM0B` non-zero), the external clock on
`T0` (`CS0` 6 and 7), and the reserved modes 4 and 6. `FOC0A`/`FOC0B`
only affect the output pins and do nothing here.

### 8.3.1 Timer1, the 16-bit Timer/Counter

The ATmega328P's Timer/Counter1, named by the manifest's `TIMER1` (a
`Timer16`: `control_a`, `control_b`, `count`, `compare_a`, `compare_b`
and the three vectors; docs/manifest.md §14), the timer the cpu engine's
isr mode schedules its steps on (docs/program.md §17.11). The ATtiny85's
Timer1 is another design (§8.3.2). It counts from Timer0's
prescaler (one prescaler for both: `GTCCR.PSRSYNC` resets it, `TSM`
holds it), with `TCCR1B.CS1` as `CS0` (0 stopped, 1–5 clkIO / 1, 8, 64,
256, 1024). The waveform modes (`WGM13:12` in `TCCR1B`, `WGM11:10` in
`TCCR1A`): 0 normal and 4 CTC with `OCR1A` as top.

`TCNT1`, `OCR1A` and `OCR1B` are two bytes, the low one at the
register's address, and go through the block's one `TEMP` register as on
the part (datasheet, "Accessing 16-bit Registers"): writing the high byte
stores it in `TEMP`; writing the low byte writes both bytes; reading
`TCNT1`'s low byte latches its high byte in `TEMP`, which a read of the
high byte returns; `OCR1A` and `OCR1B` are read directly. So a 16-bit
value is written high byte first and read low byte first, as the backend
does (docs/avr.md §5).

On each timer clock, as Timer0's: if `TCNT1` equals `OCR1A` (`OCR1B`),
`OCF1A` (`OCF1B`) is set, unless `TCNT1` was written since the previous
timer clock; then the counter moves up, setting `TOV1` when it wraps
from `0xFFFF`, or, in CTC, is cleared when it equals `OCR1A`. `TIFR1`
flags are cleared by writing 1; `TIMSK1.TOIE1`, `OCIE1A`, `OCIE1B`
enable `TIMER1_OVF`, `TIMER1_COMPA`, `TIMER1_COMPB`. In normal mode any
number of timer clocks is one step (which flags the counts it passes set,
in closed form), and while the core waits time runs straight to the
clock that sets the next flag, as for Timer0. Not modelled, each a
simulator error when a write selects it: the output compare pins
(`COM1A`, `COM1B` non-zero), the external clock on `T1` (`CS1` 6 and 7),
and every other waveform mode (the PWM modes and CTC on `ICR1`); input
capture (`ICR1`, `ICP1`) is not modelled (`ICR1` is a plain register).
`test/sim/m328p/`: `timer1.run.sim` (normal mode at clk/1, compare A re-armed
from its last match every 1000 cycles, compare B and the overflow once a
wrap; main reading `TCNT1` through `TEMP`), `timer1_ctc.run.sim` (CTC on
`OCR1A`, `TEMP` written and read back), `timer1_sleep.run.sim` (clk/8,
compare A waking the core from idle).

### 8.3.2 Timer1 of the ATtiny85

The ATtiny85's Timer/Counter1, named by the manifest's `TIMER1` as a
`Timer8Fast` (`control`, `count`, `compare_a`, `compare_b`, `top` and the
three vectors; docs/manifest.md §14), is the same model with the part's
differences (`sim_device.t1_small`): `TCNT1`, `OCR1A`, `OCR1B` and `OCR1C`
are one byte each, with no `TEMP`; the counter wraps from `0xFF`; it
counts from a prescaler of its own, 14 bits, which runs from reset (held
by `GTCCR.TSM` as Timer0's), `TCCR1.CS1` selecting clkIO / 2^(CS1 − 1) (0
stopped, 1 to 15: 1 to 16 384); `TCCR1.CTC1` clears the counter at the
timer clock after it equals `OCR1C` and sets `TOV1` there, and compare A
and B match at `OCR1A` and `OCR1B` in both modes, flagged in `TIFR`
(`OCF1A`, `OCF1B`, `TOV1`) and enabled in `TIMSK`. `COM1A` and `PWM1A`
(OC1A, PWM) are refused, naming the register, as is the PLL clock
(`PLLCSR.PCKE`: not modelled, its writes stored). The cpu engine's isr
mode schedules its steps on it at clk/64 (docs/program.md §17.11).
`test/sim/t85/timer1.run.sim` (normal mode at clk/8: compare A every 800
cycles, B and the overflow every 2048) and `timer1_ctc.run.sim` (CTC1
with `OCR1C` = 99 at clk/16: every 1600) time it, Mote programs built by
mote build as `m328p/timer1*.mt` are.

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

### 8.6 USART transmitters

Each serial port of `USARTS` (the ATmega328P's USART0 on PD1) has its
transmitter modelled, enough for a program's log (docs/fmt.md): with
`TXEN` (`control_b` bit 3) set it drives its TX pin, idle high, whatever
the pin's `DDR` says. A byte written to `data` goes to the shift
register at once when it is idle (its start bit begins at the end of the
store), else waits there (one byte; another write while it waits is
lost, as on the part); `UDRE` (`control_a` bit 5) reads 1 while `data`
is empty, and `TXC` (bit 6, cleared by writing 1) is set when the last
stop bit ends with nothing waiting. A frame is 8N1, least significant
bit first; a bit lasts 16 × (UBRR + 1) cycles, 8 × with `U2X`
(`control_a` bit 1), UBRR the low 12 bits of `baud`. `control_c` must
say 8N1 (`0x06`, its reset value), else a simulator error. The edges are
events in time like the script's, in time order with them, so the pin's
timeline, a script's `uart PIN BAUD` decoder (§9.7) and the log's
decoder see them as a soft UART's. The receiver is not modelled (`data`
reads 0). `test/avr5/heartbeat.run.sim` logs through USART0.

### 8.7 The USI in two-wire mode

The Universal Serial Interface of `USI` (docs/manifest.md §14: its
`data`, `buffer`, `status` and `control` registers and its `sda` and
`scl` pins; the ATtiny85's `USIDR USIBR USISR USICR`, SDA PB0, SCL PB2),
as far as an I2C master needs it (datasheet 2586, "USI – Universal
Serial Interface"). The bit layout is the block's, the same on every AVR
part that has one: `USISR` is `usisif usioif usipf usidc usicnt[3:0]`
(bit 7 down), `USICR` `usisie usioie usiwm[1:0] usics[1:0] usiclk usitc`.

- **Modes** (`usiwm`): 0 the USI leaves its pins alone; 2 two-wire mode;
  3 two-wire mode that also holds SCL low after a counter overflow, until
  `usioif` is cleared. In two-wire mode the pins are open drain: an output
  (its `DDR` bit set) pulls its line low while its `PORT` bit is 0 — SDA
  also while the output latch is 0, SCL also while the USI holds it — and
  otherwise lets it go; the part's pull-ups are off. Mode 1 (three-wire) is
  a simulator error at the write that selects it.
- **The output latch** sits between `USIDR` bit 7 and SDA: it follows bit
  7 while it is open — always with the software clock, while SCL is low
  when the external clock shifts on SCL's rising edge (`usics` 2), while
  SCL is high when it shifts on the falling edge (`usics` 3) — and holds
  its value otherwise (datasheet: the latch is "open (transparent) during
  the first half of a serial clock cycle when an external clock source is
  selected"). So data changes while SCL is low.
- **Clocks** (`usics`, `usiclk`): 0 with `usiclk` written 1, the software
  strobe: each such write shifts `USIDR` left with SDA's level in bit 0 and
  counts one; 2 or 3, the external clock: SCL's rising (2) or falling (3)
  edge shifts SDA in, and the counter counts both of SCL's edges, or, when
  `usiclk` was last written 1, each `usitc` strobe instead. `usics` 1
  (Timer0's compare match) is a simulator error. `usiclk` is latched as the
  counter's clock select when written and reads 0; so does `usitc`, whose
  write of 1 toggles SCL's `PORT` bit whatever its `DDR` says.
- **The counter** (`usicnt`, 4 bits, set by writing `USISR`) counts up;
  from 15 to 0 it sets `usioif` and copies `USIDR` to `USIBR`, which reads
  only (a write is lost).
- **The detectors**, in two-wire mode on the bus's lines (§8.8): SDA
  falling while SCL is high sets `usisif`, and the start detector then
  holds SCL low while `usisif` is set and SCL's output is on; SDA rising
  while SCL is high sets `usipf`. `usidc` reads 1 while the latch differs
  from SDA's level. The three flags are cleared by writing 1.
- **Interrupts** (`usisie`, `usioie`) are not modelled: setting either is
  a simulator error.

The start detector's hold is why hal.usi makes SCL an input while it
makes a start (docs/drivers.md §2): with SCL's output on, the hold pulls
SCL low as soon as SDA falls, and the start's hold time is 0
(`test/sim/i2c/regs.run.sim` shows the bus reporting it).

The detectors and the external clock see the lines of the script's bus
(§8.8). Without an `i2c` statement on the USI's pins, two-wire mode still
makes them open drain, but nothing pulls them up: a pin the USI lets go
floats (`z`, read as 0) unless the script drives it, and no clock edge or
condition is seen (`test/sim/i2c/nobus.run.sim`).

### 8.8 The I2C bus

doc.pdf: "Peripherals are modelled behaviourally: … an I2C bus with
attachable mock devices." `src/sim_i2c.c`, declared by the script's
`i2c SDA SCL` (§9.1) on any two pins: two open-drain lines with pull-up
resistors, so a line is low when anyone pulls it low — the part (an
output driving 0, the USI as §8.7 says, or the script driving the pin
`low`) or the addressed device — and high otherwise. The bus knows
nothing of the core: after every change of what the part drives, the
simulator gives it the two lines' drive (`sim_i2c_lines`) and gets back
the levels, with the edges and conditions that happened, which the USI
then sees; the pins' levels in the timeline, the VCD and `PINx` are the
lines'. When one change moves both lines, SDA moves before a rising SCL
and after a falling one, so a single write makes no start or stop.

The slave side follows the protocol bit by bit: a start (SDA falling
while SCL is high, also a repeated one) begins an address byte; each of
the nine clocks of a byte is sampled at SCL's rising edge; after the
eighth the addressed device acknowledges (pulls SDA low through the
ninth clock) or not; a device that sends changes SDA at SCL's falling
edges, and reads the part's acknowledge on the ninth clock (a NACK ends
its sending); a stop (SDA rising while SCL is high) ends the
transaction. An address no device has, or a byte a device refuses, is
not acknowledged, and the bus ignores the rest until the next start.
The mock devices never stretch the clock.

**Standard-mode timing** is checked at every edge of a transaction, in
cycles of the device clock against NXP UM10204's minima: `t_HD;STA` 4.0
µs (start to SCL falling), `t_LOW` 4.7 µs, `t_HIGH` 4.0 µs, `t_SU;STA`
4.7 µs (SCL rising to a repeated start), `t_SU;DAT` 250 ns (SDA changing
to SCL rising), `t_SU;STO` 4.0 µs (SCL rising to a stop), `t_BUF` 4.7 µs
(a stop to the next start) and the clock's period, 10 µs (f_SCL at most
100 kHz). The first violation of each kind is an error (`mote: error:
i2c: at cycle 15, SCL low took 7 cycles (0.424 us); standard mode needs
t_LOW >= 4.700 us`) that does not end the run; the report counts them
all (`test/sim/i2c/fast/fast.run.sim`: a bit-banged master with no waits
at 16.5 MHz violates all eight). Fast mode is not in Phase 1.

### 8.9 The SHT40

A Sensirion SHT40 humidity and temperature sensor (Sensirion,
"Datasheet SHT4x"), attached at a 7-bit address (0x44 for the SHT40-AD1B)
by `sht40 ADDR [T RH]`, measuring `T` degrees Celsius and `RH` percent
(25 and 50 when not given; `at TIME: sht40 ADDR T RH` changes them):

| command | what | busy |
|---|---|---|
| `0xFD` | measure, high repeatability | 8.3 ms |
| `0xF6` | measure, medium repeatability | 4.5 ms |
| `0xE0` | measure, low repeatability | 1.6 ms |
| `0x94` | soft reset (the measurement is gone) | 1 ms |

(the busy times are the datasheet's maxima). A write's first byte is the
command, acknowledged when it is one of these; any other, and any byte
after it, is not. A measurement takes the values the script set at the
command: `S_T = round((T + 45) × 65535 / 175)` and `S_RH = round((RH + 6)
× 65535 / 125)`, each held to 0 .. 65535, then six bytes: `S_T` high, low,
its CRC-8, `S_RH` high, low, its CRC-8 (polynomial 0x31, initial value
0xFF, no reflection: the CRC of 0xBE 0xEF is 0x92, the datasheet's
example). While busy the sensor acknowledges no header, of either
direction ("NACK while measuring", which is how a driver can wait for it
with nothing but the bus); a read header is acknowledged once a
measurement is ready, and the read gives its bytes in order: after the
sixth the measurement is read out and gone, a byte read past it is
0xFF, and a read the part ends early (a NACK, a stop, a start) loses the
rest. The report line counts its measurements, the ones read out to the
end, and the headers it did not acknowledge.

### 8.10 The AHT20

An Aosong AHT20 humidity and temperature sensor (Aosong, "AHT20 Product
Manual"), as on the common AHT20 + BMP280 breakouts, attached at a 7-bit
address (0x38) by `aht20 ADDR [T RH]`, with the SHT40's forms (`at TIME:
aht20 ADDR T RH`, `expect aht20 ADDR reads N`; a statement's kind must be
the kind of the device at its address). It comes calibrated, and it
acknowledges every header, busy or not. A write is a command:

| bytes | what | busy |
|---|---|---|
| `0xAC 0x33 0x00` | measure | 80 ms |
| `0xBE 0x08 0x00` | initialise (calibrate) | 10 ms |
| `0xBA` | soft reset (the measurement not yet read out is no longer counted) | 20 ms |
| `0x71` | the status command, which changes nothing | — |

A byte is acknowledged while it can be part of one of these; a wrong
first, second or third byte, and any byte after a command's last, is
not. A command acts on its last byte, also while busy. A measurement
takes the values the script set at the command: `S_RH = round(RH × 2²⁰ /
100)` and `S_T = round((T + 50) × 2²⁰ / 200)`, each held to 0 .. 2²⁰ − 1,
then six bytes: the status `0x18`, `S_RH` bits 19–12, 11–4, bits 3–0 of
`S_RH` with bits 19–16 of `S_T`, `S_T` bits 15–8, 7–0, and the CRC-8 of
those six (the SHT40's). A read gives the status first: `0x18` (bit 3,
calibrated; bit 4 as the parts on the breakouts read), with bit 7 set
(`0x98`) while busy; then the measurement's five bytes and its CRC, each
0xFF while busy (the model's choice: a driver must not use them), and
0xFF past them. A read is not destructive: the same bytes can be read
again; a measurement counts as read out the first time all seven bytes
of it are read after it is done. Before any measurement the five bytes
are zeros with their CRC. The report line counts its measurements, the
ones read out, and the reads that found it busy:

    aht20     0x38: 3 measurements, 3 read out, 243 reads while busy

## 9. `mote sim`

    mote sim PROG.hex [SCRIPT.sim] [--script FILE] [--until TIME]
             [--vcd FILE] [--trace] [--regions FILE] [--profile] [--target NAME]
             [--bootloader none|micronucleus] [--log FILE]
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
    i2c       SDA PB0, SCL PB2: 22 transactions, 14 not acknowledged; SCL at most 27.7 kHz (high 26.000 us, low 10.000 us at least)
    sht40     0x44: 3 measurements, 2 read out, 13 headers not acknowledged
    reset     watchdog at 16014 (16.014 ms), reserved 0x025e: 03 12
    boot      micronucleus at 2 (0.121 us), after power-on; the program from 97531504 (5.911 s)
    mem       0x0060: 01 02 03
    profile     calls       min       max  function
                   29         6         6  0x0044
    expect    3 met

`stop` is `break at PC`, `until`, `until (asleep, MODE)`, `until (in
reset)`, `until (in the bootloader)` or `error at PC`. `time` gives the
time and the executed and asleep cycles; `, N in reset (…)` is added when
there was a reset, `, N in the bootloader (…)` behind the micronucleus
model (§12), which adds a `boot` line per run of the bootloader.
`stack` is the watermark (§9.5). One `uart` line per decoder; with an
`i2c` bus (§8.8) its line — its transactions, the addresses not
acknowledged, the fastest SCL period of a transaction as a rate with the
shortest high and low phases, and the timing violations when there were
any — and one `sht40` line per SHT40 (§8.9) and one `aht20` line per
AHT20 (§8.10); one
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
  it to stdout after the report. Only then does the timeline keep the
  core's sleep signal, a change per wake and per sleep, which nothing
  else reads (a ten-minute run of the executor would fill
  `SIM_MAX_CHANGES` with it).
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
- The image's record (docs/fmt.md §5): `PROG.fmt` beside `PROG.hex`,
  when it exists, gives the clock the image was built for, which is then
  the device's clock (the configured one, docs/manifest.md §13, not the
  manifest's factory clock), and the log table (below); an image for
  another part than the one simulated is a warning.
- `--profile`: times every call (§9.9) and adds the table to the report.
- `--bootloader none|micronucleus`: runs the image behind the model of
  the micronucleus bootloader (§12), or from reset. The default is the
  image's: a project whose programmer is micronucleus, a `PROG.hex` whose
  record says `bootloader micronucleus ADDRESS`.
- `--log FILE`: writes the decoded deferred log (below) to FILE as `mote
  flash --monitor` prints it (docs/flash.md §6): a first line that says
  it is simulator output and names the image, the soft UART and the
  simulated time, the records without the `log` prefix, and the monitor's
  summary (`# 1211 records, 0 bytes dropped; end of the run`). A program
  without a log the simulator can decode is an error. test/hw.sh checks
  such a log with the board's checker (docs/hw.md §6).
- `--capture FILE`: writes the log's bytes as they came (the log UART's,
  or a Cortex-M or RV32 machine's console), nothing else: a capture that
  `mote flash --dry-run --monitor PROG.fmt --port FILE` decodes, at the
  bytes' places at the baud (docs/flash.md §6). The decoder swap's test
  (docs/fmt.md §10.4) decodes the Phase 1-3 logs' programs so. A program
  without such a log is an error, as for `--log`.
- `--disasm`: prints the static disassembly of the loaded bytes instead
  of running them, line for line what `avr-objdump -D -z -m avr25`
  prints for the same Intel HEX file (without its headers; a two-word
  instruction cut off by the end of the image prints as `.word`).
- `--manifest`: prints the device table of §2 instead of running; no
  image is needed.
- `--target NAME`: the device, any part whose manifest the simulator can
  model (§2). Without it, the image's record (`PROG.fmt`) or the
  program's device names it (`[target] device`, `use hal.devices.NAME`);
  when nothing does, `mote sim` takes `attiny85`, the CLI's default part
  (`fallback_target` in `src/driver.c`, set for `mote sim` alone: a
  default of the command line, not of the models, which name no part).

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

**The deferred log** (docs/fmt.md): when the program has log calls (its
log table, from the build, or `PROG.fmt` beside `PROG.hex`), the run
decodes the logger's soft UART: a `uart` decoder on the table's pin at
its baud — the script's, when it declares one on that pin (then its
`uart` line is reported as usual), else one the report leaves out
(`sim_log_uart`) — keeps when each byte's start bit fell, and after the
report every record prints through the table, at that simulator time:

    log       0.002195 warn  count = 1234 (4d2), delta -5, ok true

A table without a pin is a warning (`the log table names no pin for its
soft UART, so the log is not decoded`); a script `uart` line on the pin
does not help then, since nothing names which pin it is. A project's
mote.toml sets the clock (docs/manifest.md §13), so `mote sim` of a
project times everything at the configured clock.

### 9.1 Scripts

A `.sim` script is UTF-8 text, one statement per line, `#` starting a
comment to the end of the line. Pins are the manifest's pin names
(`PB0`…`PB5`). Statements:

| statement | meaning |
|---|---|
| `until TIME` | the run length, unless `--until` is given |
| `at TIME: PIN high` / `low` / `z` | from TIME on, the script drives PIN high or low, or stops driving it (`z`) |
| `at TIME: mem ADDR VALUE…` | at TIME, 1 to 16 bytes are written into data memory from ADDR: an I/O register as a store would write it (through its peripheral), SRAM as it is, by no instruction (the write hook does not see it). At time 0 they are there before the first instruction: a seed in `GPIOR0..2`, which the startup leaves alone (test/fuzz_bytes.sh, docs/bytes.md §9) |
| `at TIME: uart PIN BAUD "TEXT"` | the bytes of TEXT (escapes as `expect uart`) as 8N1 frames on PIN, the first start bit at TIME, bit k of the run at TIME + k × clock / BAUD cycles (rounded down); expanded into pin events, so the line stays high after the last stop bit and must be driven high before the first (task 24, docs/sim_rp2.md §8) |
| `uart PIN BAUD` | decode PIN as an 8N1 UART output at BAUD (§9.7) |
| `ws2812 PIN` | decode PIN as a WS2812 data line: frames, pixels, timing against the datasheet (§9.10) |
| `i2c SDA SCL` | an I2C bus on these two pins, with its pull-ups (§8.8); one per script |
| `sht40 ADDR [T RH]` | an SHT40 at the 7-bit address ADDR on the bus (declared before), measuring T degrees C (−45 to 130) and RH % (−6 to 119), each with up to three decimals; 25 and 50 when not given (§8.9) |
| `at TIME: sht40 ADDR T RH` | from TIME on, the SHT40 at ADDR measures T and RH |
| `aht20 ADDR [T RH]`, `at TIME: aht20 ADDR T RH` | the same for an AHT20 (§8.10): T and RH as the SHT40's, held to what its 20 bits hold |
| `print mem ADDR [COUNT]` | the report prints COUNT bytes (default 1) of data memory at ADDR at the end of the run |
| `expect PIN toggles N` | PIN's logic level changed exactly N times during the run |
| `expect PIN toggles at TIME…` | … exactly at these times, in order (one change per time) |
| `expect PIN high` / `low` / `z` `at TIME` | PIN's level at TIME |
| `expect uart PIN "TEXT"` | the bytes decoded on PIN are exactly TEXT (escapes `\n \r \t \\ \" \xNN`) |
| `expect ws2812 PIN frames N` / `frame K "RRGGBB …"` / `timing` | the WS2812 decoder on PIN saw exactly N frames / frame K was exactly these pixels / every high and low was inside the datasheet's windows and every frame whole pixels (§9.10) |
| `expect mem ADDR VALUE…` | the data bytes at ADDR, ADDR+1, … at the end of the run |
| `expect cycles N` | the executed cycles at the end of the run |
| `expect stop break` / `until` / `sleep` / `error` / `bootsel` | how the run ended (`sleep`: by `until` while asleep; `bootsel`: the Cortex-M simulator's boot ROM stand-in rebooted into BOOTSEL, docs/sim_rp2.md §2.3) |
| `expect resets N` | the number of watchdog resets |
| `expect sht40 ADDR reads N` | the SHT40 at ADDR had N measurements read out to the end |
| `expect aht20 ADDR reads N` | the AHT20 at ADDR had N measurements read out (§8.10) |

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

A data stack's top is such a tail (docs/stacks.md §7): its "length" is
the stack's u16 top, an offset from the region's start (ELEM0, element
size 1), so the bytes above a stack's top are refused while it moves.
`test/stacks/run.sh` runs every data-stack program with its build's
table, silently, on this simulator and the Cortex-M one.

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
1 us` and `#1200` is cycle 1200. A clock whose period is no whole
number of femtoseconds (the RP2350's 150 MHz: 6 666 666.67 fs) has
`$timescale 1 fs` and each time is cycles × 10¹⁵ / clock rounded down,
which the comment says (`times are cycles x 10^15 / 150000000 fs,
rounded down`). The file has no `$date`, so it is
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
(16384 `at` events: a statement, or one pin change of an `at … uart` line, which is up to ten a byte; a `mem` one of at most 16 bytes), `SIM_MAX_EXPECTS` (256), `SIM_MAX_PRINTS` (64),
`SIM_MAX_UARTS` (4 decoders), `SIM_MAX_UART_BYTES` (1 048 576 bytes per
decoder, room for a ten-minute frame log, docs/drivers.md §9.6; later
bytes are dropped), `SIM_MAX_WS2812` (2 WS2812 decoders),
`SIM_WS2812_FRAMES` (64: the frames whose pixels a decoder keeps for
`expect … frame K`; later ones are counted and timed, and the last one
kept), `SIM_WS2812_PIXELS` (256 pixels kept of a frame), `SIM_MAX_REGIONS` (1024),
`SIM_MAX_CHANGES` (1 000 000 pin changes in the timeline; later ones
are not recorded — an error when a VCD or a `toggles` or level
expectation reads the timeline, and silent otherwise, so a long run
without them, a ten-minute frame log, goes on), `SIM_MAX_RESETS` (64 listed), `SIM_MAX_UNMODELLED`
(64 manifest registers without a model), `SIM_MAX_PROFILE_DEPTH` (512
nested calls the profile follows; deeper ones are not timed),
`SIM_I2C_MAX_DEVICES` (8 devices on the bus). Everything is allocated from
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

### 9.10 WS2812 capture

`ws2812 PIN` decodes PIN's logic level as a WS2812 data line, in both
simulators (`sim_common.c`, beside the UART decoder: it sees the same
edges): a high of 250 to 550 ns is a 0 and one of 650 to 950 ns a 1
(Worldsemi's WS2812B: T0H 0.4 µs and T1H 0.8 µs, ±150 ns; a high outside
both is decoded by 600 ns and counted outside the windows); the low after
a 0 must be 700 to 1000 ns and after a 1 300 to 600 ns (T0L 0.85, T1L
0.45 µs ±150 ns). A low of **50 µs** or more (the datasheet's reset)
ends a frame: its bits are its pixels, 24 each, green, red, blue, most
significant first. A low shorter than its window is outside it; one
longer than its window and short of 50 µs is a **gap**: the chip waits
for the next bit (the cpu engine's burst a pixel, docs/drivers.md §9.2),
counted with the longest, no fault. Times are cycles at the part's clock
in ns, rounded to the nearest. A frame still open when the run ends is
counted when its line has been low for 50 µs by then, and said to be cut
short otherwise.

After the run the report has one line per decoder, then the first and
the last frame's pixels as `RRGGBB` (red, green, blue: the chip's order
undone):

    ws2812 GPIO16: 5 frames of 16 pixels, each latched by 15533.2 us low at least; highs 373..380 ns (0) and 873..880 ns (1), bits 1247..1253 ns; all within the datasheet's windows
    ws2812 GPIO16 frame 0: ff0000 cf3000 9f6000 6f9000 …
    ws2812 GPIO16 frame 4: db2400 ab5400 7b8400 4bb400 …

— frames and their pixels (`of 4 to 16 pixels` when they differ, `(N not
of whole pixels)`), the shortest low that ended a frame, the least and
most high of each bit value and bit period (rise to rise, lows inside the
window only), the gaps (`3 lows past the data window inside a frame, the
longest 3.1 us`), and the times outside the windows with the first
(`at 1.204 ms a high of 1200 ns (T0H 250 to 550 ns, T1H 650 to 950)`).

`expect ws2812 PIN frames N` (exactly N frames ended), `expect ws2812 PIN
frame K "RRGGBB …"` (frame K, K below `SIM_WS2812_FRAMES`, is exactly
these pixels: six hex digits each, red first, spaces between) and `expect
ws2812 PIN timing` (at least one frame, nothing outside the windows,
every frame whole pixels) need the decoder's statement for the pin; a
failure says what was decoded (`ws2812 GPIO16 frame 1 pixel 2 is 00ff00`,
`decoded 4 frames, so no frame 7`). Tests: `test/drivers/ws2812/*/
*.run.sim` (the ATmega328P, the RP2040, the RP2350, PIO and the cpu
engine), `test/sim/ws2812/` (each refusal, a high and a low outside the
windows, a frame not of whole pixels, a frame cut short).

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

- A `struct sim_device` comes from the manifest only: the driver's
  `device_from_manifest` fills it from the part's tables by peripheral
  kind (§2, docs/manifest.md §14), and `sim_device_print` dumps it.
  `sim_new(arena, device)` powers a part on with erased flash.
- `sim_load_hex`, `sim_load_script`, `sim_load_regions` take a
  source-map file (`diag_load_file`) and report errors at its lines;
  `sim_load_words` puts words in flash directly; `sim_set_micronucleus`
  (after the image) flashes it as micronucleus does and models the
  bootloader (§12).
- `sim_set_profile` turns the profile on (with the names of the entry
  addresses, or none); `sim_profile` reads one entry's calls and cycles.
- `sim_parse_time`, `sim_set_until`, `sim_set_trace`, `sim_set_vcd`
  (the timeline keeps the sleep signal for the VCD); `sim_run` runs to
  a stop, `sim_step` takes one step (an instruction, an interrupt entry,
  a wake-up, or a stretch of sleep or reset up to the next event).
- After the run: `sim_check` (the expectations), `sim_report`,
  `sim_write_vcd`, and the state: `sim_data` (the whole data space),
  `sim_pc`, `sim_cycles`, `sim_time`, `sim_asleep`, `sim_resets`,
  `sim_lowest_sp`, `sim_stopped`.
- The I2C bus (`sim_i2c.h`, §8.8): `sim_i2c_new`, `sim_i2c_add` (an
  SHT40 or an AHT20), `sim_i2c_set`, `sim_i2c_kind`, `sim_i2c_kind_name`,
  `sim_i2c_find`, `sim_i2c_lines` (the part's drive
  in, the levels and what happened out), `sim_i2c_reads`,
  `sim_i2c_report` and `sim_i2c_crc8`; the
  simulator owns one when the script declares it.
- The deferred log (§9): `sim_log_uart(s, pin, baud)` adds (or takes
  over) a `uart` decoder that keeps each byte's start time, before the
  run; `sim_uart_bytes` gives its bytes and times after it, `sim_clock`
  the clock to turn cycles into time (docs/fmt.md §6).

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
  handlers timed); `m328p/timer1*.run.sim` (§8.3.1: Mote programs that
  drive Timer1's registers directly, built by mote build, since the
  `.s` programs are the ATtiny85's); `disasm.sim` is the disassembly of
  every instruction form, identical to avr-objdump's; the `err_*.sim`
  cases are the error paths, with script errors annotated as `# //
  error@+0: message`.
- The micronucleus model (§12): `test/hw/attiny85/` (docs/hw.md §12).
- The USI, the bus, the SHT40 and the AHT20 (§8.7–§8.10), `test/sim/i2c/`:
  `bus.run.sim` (hal.usi at 1 MHz through every path of the SHT40 model:
  measurements of three repeatabilities, an address nobody has, an
  unknown command, a byte after the command, a read cut short, a soft
  reset, a read past the six bytes; within standard-mode timing),
  `nobus.run.sim` (two-wire mode with no bus), `regs.run.sim` (the
  registers: the software strobe, `USIBR`, the detectors and the start
  hold, `usidc`, `usitc`, mode 3's hold, the falling-edge clock),
  `fast/fast.run.sim` (every timing violation), `refuse_*.sim` (what is
  not modelled), `err_script.sim` (the statements' refusals);
  `test/hw/attiny85/log_temp/` and `test/hw.sh` run log_temp against the
  SHT40 (docs/drivers.md §5). The AHT20 (§8.10): `aht20.run.sim` (hal.usi
  at 1 MHz through every path of the model: the status, a measurement
  read busy and done, a read past the seven bytes, refused first, second,
  third and fourth bytes, the initialisation, 0x71, a soft reset with a
  repeated start, a measurement read twice), `err_aht20.sim` (its
  statements' refusals, a kind that is not the device's);
  `test/hw/attiny85/log_temp_aht20/` and `test/hw.sh` run the AHT20's
  log_temp (docs/drivers.md §8).

## 12. The micronucleus model

A Digispark's ATtiny85 runs its program behind the micronucleus 1.06
bootloader, which rewrites the image when it writes it and leaves the
part in a state of its own when it starts the program (docs/hw.md §2,
§3). `sim_set_micronucleus(s, B)`, called after the image is loaded
(by `mote sim` of a micronucleus project or record, docs/hw.md §7, and
`--bootloader micronucleus`):

- refuses an image whose word 0 or 2 is no `rjmp`, or that reaches
  `B − 6` (an error naming the word or the size);
- rewrites the flash as the firmware does: words 0 and 2 `rjmp B`, the
  old words at `B − 4` and `B − 2` plus an `rjmp`'s offset; and puts the
  bootloader's PCINT0 vector at `B + 4` and its forwarder where the
  release binary has it (`B + 0xde`: `push r28 ; in r28, SREG ; push r28
  ; lds r28, RAMEND ; cpi r28, 0xb0 ; brne ; lds r28, RAMEND − 1 ; cpi
  r28, 0x07 ; breq ; pop r28 ; out SREG, r28 ; pop r28 ; rjmp B − 2`):
  real instructions, so their 21 cycles and 2 bytes of stack are
  simulated, profiled past (§9.9: an ISR's entry is the first
  instruction outside the bootloader) and watermarked; its `breq` to
  the USB code (the magic word at RAMEND) is a simulator error;
- pulls PB3 (D−) up when nothing drives it.

The bootloader's own words are not the image's: `--disasm` and the
image's size leave them out. When the core reaches `B` (word 0 after
power-on, a reset, or a jump to 0), the model takes over: `WDTCR` is 0
(its `wdt_disable()`) and the core is in the bootloader (a state like
reset: no instruction runs, the prescaler and the watchdog count, which
runs on while `MCUSR.WDRF` is set, so a start after a watchdog reset is
cut short 16 ms later and the next reset follows: docs/hw.md §5). After
5.911 s (`MN_RUN_NS`: 500.9 ms of disconnect, 0.4 s of the host's
enumeration, 5 s of listening and 10 ms, fitted to the board's runs,
docs/hw.md §8) it leaves the exit state of docs/hw.md §3 (SP
0x0258; RAMEND and RAMEND − 1 zero, with main's return address and three
saved registers below; its RAM 0x0060–0x009b and r0–r29 `0xa5`; r1 0; Z
`B − 6`; GIMSK and PCMSK 0; SREG `Z` only) and runs its `rjmp B − 4`
(2 cycles). The report's `boot` lines say each run: when it began,
after what (power-on, a watchdog reset, a jump to 0), and when the
program started, or that the watchdog cut it short. Tests: docs/hw.md
§9.
