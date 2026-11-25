# The hardware gate — the board behind its bootloader, and the programs that measure it

This file is the spec of what task 21 adds for real parts: what the
micronucleus 1.x bootloader of a Digispark does to an image and leaves
behind when it starts it, what the toolchain does about it (`src/avr.c`,
`src/avr_rt.c`, `src/stack.c`, `src/flash.c`), the simulator's model of
that bootloader (`src/sim_avr.c`, docs/sim.md §12), and the hardware
programs and scripts under `test/hw/` (`check_heartbeat.sh`,
`usb_period.sh`, `test/hw.sh`). §11 and §13 are Phase 2's: blink by copy
on the Picos, and the gate of task 29 (blink and the UART echo, measured
and checked: `test/hw/echo`, `echo_host.c`, `check_echo.sh`, `echo.sh`,
`pico.sh`, `test/hw_pico.sh`, `bench/gates.txt`, `bench/sizes.md`); §14
is the Phase 2 gate itself, task 42's WS2812 on two cores (`ws2812.sh`,
`check_ws2812.sh`, the simulator's evidence); §15 the self-tests a Pico
runs with nothing but its USB cable (`test/hw/selftest/`,
`test/hw/selftest.sh`, `selftest_wait.c`). The code follows this file; when they
disagree, the code is wrong or this file is changed first, in the same
commit.

The plan (task 21): "Run the two Phase 1 acceptance programs on the real
part: blink at ≤ 120 bytes, and the heartbeat + debounced button at ≤ 220
B / ≤ 8 B. Measure, do not eyeball: the heartbeat program logs each toggle
through the deferred logger, and a script under test/hw/ reads ten minutes
of --monitor output, checks the heartbeat period against the expected
value with a tolerance for the internal RC oscillator, and checks that ten
physical button presses produced exactly ten toggles. … Any difference
between simulator and board goes into the simulator as a bug, not into the
program as a workaround." §9 is the Uno's bootloader, optiboot, as far as
the toolchain needs it, and §10 the Uno's programs: the second part is
its manifest, a HAL file (`hal.usart`) and nothing in src/.

## 1. The board

A Digispark: an ATtiny85 on its PLL clock (lfuse `0xE1`: CKSEL `0001`,
SUT `10`, no CKDIV8), the LED on PB1, USB D− on PB3 (a 1.5 kΩ pull-up to
5 V; low-speed USB) and D+ on PB4, both with zener diodes; PB5 is RESET
(hfuse `0xDD`, RSTDISBL unprogrammed); PB0 and PB2 are free. Its
bootloader is micronucleus, which reports version 1.6 (`avrdude -c
micronucleus -p t85 -n -v`): the firmware's `MICRONUCLEUS_VERSION_MAJOR 1`,
`MINOR 6`, release v1.06 (tag `v1.06` of github.com/micronucleus/
micronucleus, `firmware/main.c`, `firmware/bootloaderconfig.h`,
`firmware/usbconfig.h`, `firmware/libs-device/osccal.[ch]`,
`firmware/usbdrv/usbdrvasm165.inc`). Where this file gives an address, it
is from that tag's release binary, `firmware/releases/
micronucleus-1.06.hex`, disassembled with `mote sim --disasm`; the
binary and the source agree except where §2 says. The bootloader starts
at `B = 0x1780` (`BOOTLOADER_ADDRESS`), is entered at every reset (word
0 jumps to it), and calibrates OSCCAL against the USB frames so that the
part runs at 16.5 MHz (`F_CPU = 16500000`, `calibrateOscillator()` from
`USB_RESET_HOOK`, osccal.h).

## 2. What it does to an image

The host side (avrdude's `micronucleus` programmer, protocol 1) sends the
image as it is (avrdude 8.0, `src/micronucleus.c`: the reset vector is
patched on the host only for protocol 2); the firmware rewrites it while
it writes the pages (`writeWordToPageBuffer`, main.c:173–212; in the
binary 0x1b3e–0x1bac):

- **Words 0 and 2** (byte addresses 0 and 4, `RESET_VECTOR_OFFSET` 0 and
  `USBPLUS_VECTOR_OFFSET` 2, compared as `currentAddress == OFFSET * 2`)
  become `rjmp B` (`0xCBBF` at B = 0x1780): the reset and the PCINT0
  vector go to the bootloader. Their old words are kept and written
  below the bootloader, **each with the offset of an `rjmp` added**
  (`vectorTemp[0] + (8192 − B)/2 + 2`, `vectorTemp[1] + (8192 − B)/2 + 3`):
  a word that is no `rjmp` turns into garbage there.
- **The tiny vector table**, the six bytes below B: `B − 6` the OSCCAL it
  calibrated (a byte, high byte 0), `B − 4` the program's reset vector,
  `B − 2` its PCINT0 vector, both moved.

So an image for micronucleus 1.x needs `rjmp`s at words 0 **and 2** (a
vector table of at least three entries), and must end at `B − 6` = 6010
bytes: the binary's device info says 6012 (`.data` at 0x1fdc: `17 7c 40
08`, `PROGMEM_SIZE` 0x177c, which avrdude reports as "available flash";
the source's `POSTSCRIPT_SIZE 6` would say 6010), but whatever the
program has at 0x177a is overwritten with OSCCAL.

`mote flash` checks both before it runs avrdude (`micronucleus_check`,
docs/flash.md §4), and the simulator does what the firmware does (§7).

## 3. What it leaves behind

At power-on or any reset the core starts at word 0, i.e. in the
bootloader. Its startup (`__init` at 0x17c6) clears r1 and SREG, sets SP
to RAMEND (0x025f), and pushes the magic word `B0 07` (`PushMagicWord`,
main.c:304–312: RAMEND = 0xb0, RAMEND − 1 = 0x07); `main` (0x1bd0) pushes
r17, r28, r29. It calls `wdt_disable()` (main.c:400; 0x1bd6–0x1be0: `ldi
r24, 0x18 ; in r0, SREG ; cli ; out WDTCR, r24 ; out WDTCR, r1 ; out
SREG, r0`) and never writes MCUSR. It connects to USB (`usbInit`: `sbi
PCMSK, 4`, `GIMSK |= PCIE`; `usbDeviceDisconnect`: `sbi DDRB, 3`, D− low,
for 5000 × 1653 cycles = 500.9 ms at 16.5 MHz; then `cbi DDRB, 3`, `sei`),
listens until 50 000 loops of at least 100 µs pass without a USB request
(`AUTO_EXIT_MS 5000`), waits 10 ms more, and leaves through
`leaveBootloader()` (main.c:363–389; 0x1f18–0x1f50):

```
cli
out  GIMSK, r1            ; USB_INTR_ENABLE = 0
out  PCMSK, r1            ; USB_INTR_CFG = 0
sts  0x025f, r1           ; the magic word cleared
sts  0x025e, r1
OSCCAL <- the byte at B - 6, stepwise, unless it is 0x00 or 0xff
rjmp B - 4                ; the program's moved reset vector
```

The program's startup then runs with:

| what | value | why |
|---|---|---|
| SP | **0x0258** (RAMEND − 7) | the magic word, main's return address, main's three pushes; not RAMEND |
| SREG | I clear; the other flags from its last compare | `cli` |
| r1 | 0 | avr-gcc's zero register |
| other registers | the bootloader's values (Z = B − 6) | |
| RAMEND, RAMEND − 1 | 0, 0 | the magic word cleared: **the trap word is gone** (§5) |
| SRAM 0x0060–0x009b, 0x0258–0x025d | its `.data`, `.bss` and stack | |
| GIMSK, PCMSK | 0 | written at exit |
| GIFR.PCIF | 0, unless a D+ edge fell in the two cycles between `cli` and `out PCMSK, r1` | its handler clears it before each `reti` (`out GIFR`, 0x1b00) |
| DDRB, PORTB | 0 | V-USB releases both lines after each packet (`cbr USBMASK` into DDRB and PORTB, usbdrvasm165.inc), `cbi DDRB, 3` after the disconnect; nothing else writes them |
| OSCCAL | the calibration stored at the last upload | §6 |
| MCUSR | **as the reset left it**: the bootloader never clears it | (v1.11 added `MCUSR = 0`, main.c:224 of that tag) |
| WDTCR | 0 (WDE still set while MCUSR.WDRF is) | `wdt_disable()` |
| Timer0, Timer1, ADC, USI, EEPROM, MCUCR, TIMSK, GPIOR0–2, CLKPR | reset values | the binary writes none of them (it touches PCMSK, DDRB, PORTB, WDTCR, GIMSK, GIFR, OSCCAL, SPMCSR, SP and SREG only) |
| D− | released: the 1.5 kΩ pulls it high | **1.06 does not disconnect at exit** (v1.10 began to): whether and when the host notices that the device stopped answering is the host's; the probe does not rely on it (§6) |

**PCINT0.** Word 2 jumps to the bootloader's PCINT0 vector, whose
handler (0x185e, usbdrvasm165.inc:41–66, `TINY85MODE`) forwards to the
program unless the magic word is at RAMEND:

```
push r28 ; in r28, SREG ; push r28
lds  r28, RAMEND     ; cpi r28, 0xb0 ; brne app
lds  r28, RAMEND - 1 ; cpi r28, 0x07 ; breq usb
app: pop r28 ; out SREG, r28 ; pop r28 ; rjmp B - 2
```

So the program's PCINT0 handler starts **21 cycles later** than from its
own vector (the two `rjmp`s through the bootloader's table and the test:
23 cycles instead of the vector's 2), the interrupt needs **2 more bytes
of stack** for a moment (r28 and SREG beside the return address), and if
the program ever leaves `B0 07` at RAMEND/RAMEND − 1 while PCINT0 is
enabled, its pin changes go to V-USB instead.

## 4. What the toolchain does behind it

A program is built for micronucleus when its programmer is (`--programmer
micronucleus` or `[flash] programmer = "micronucleus"`, docs/flash.md §2);
the driver sets `program.micronucleus` before the backend runs, so `mote
build`, `mote size`, `mote stack`, `mote timing` and `mote sim` of the
project make and analyse the image `mote flash` writes. The backend relies
on no reset value the bootloader changes:

- **The vector table** has at least vectors 0 to 2 (docs/avr.md §4):
  unused ones `rjmp 0`. Blink: 26 bytes from reset, 32 behind
  micronucleus.
- **SP** is set whenever anything uses the stack (docs/avr.md §3), never
  left at "RAMEND, its reset value". Its high byte is RAMEND's at exit
  (0x0258, §3), so the startup writes SPL alone when SP0's high byte is
  RAMEND's (`ldi r28, lo8(SP0) ; out SPL, r28`, 4 bytes).
- **The top two bytes of SRAM** are kept (`reserved` 2) in every image,
  not only with a trap handler: the stack never writes RAMEND or
  RAMEND − 1, so the bootloader's magic word can never appear there and
  PCINT0 always reaches the program.
- **Ports.** The backend still leaves out a first store of a port's reset
  value (docs/avr.md §6.2): DDRB and PORTB are 0 at exit (§3).
- **GPIOR0–2**, whose 0 the micro executor counts on (docs/exec.md §3),
  are never written by the bootloader (§3).
- **GIFR.PCIF** may, in the rare case of §3, be set when the program
  enables PCINT0: the program's handler runs once at once. For the HAL's
  `pin.edge` that is one wake of the edge waiters, which re-read the pin
  (a debounced button reads it 20 ms later); it is documented, not
  cleared.
- **The restart** (§5): a trap, `power.reset()` and `hal.cpu.restart()`
  jump into the bootloader instead of using the watchdog.
- `mote stack` gives the PCINT0 handler at least 4 bytes (`micronucleus's
  PCINT0 forwarder: return address, r28 and SREG`), and `mote timing`
  says its 21 cycles (`(interrupt response and vector jump: 6 more;
  micronucleus's forwarder: 21 more)`; the budget of docs/stack.md §5 is
  the handler's own).

What it costs (`mote size`, the ISP image from `--programmer stk500v1`
against the project's): blink 26 → 32 bytes (≤ 120); the acceptance
program on the Digispark's pins (`test/hw/attiny85/accept`) 214 → **218
bytes, 5 bytes of RAM** (≤ 220 / ≤ 8); the logged heartbeat 766 → 772
bytes; the probe 216 bytes.

## 5. Traps and resets on the Digispark

**A watchdog reset never comes back.** After it, MCUSR.WDRF is set, and
"WDE is overridden by WDRF in MCUSR … To clear WDE, WDRF must be cleared
first" (ATtiny25/45/85 datasheet, WDTCR); the bootloader's
`wdt_disable()` does not clear MCUSR (§3), so the watchdog stays on in
reset mode, now with its 16 ms timeout (`WDTCR = 0`), while the
bootloader waits out its 500.9 ms disconnect: it resets the part again
16 ms after each start, every 80 ms with the 64 ms start-up (SUT `10`),
until a power-on reset clears WDRF. The board is off the bus and its
program never runs again until it is unplugged. (Micronucleus v1.10's
notes, PR #32: "It is now possible to enter the bootloader again by
resetting the device using the watchdog timer"; v1.11 writes `MCUSR = 0`
first.) This is **from the source and the binary, not run on the board**
(running `wdt` needs a human to unplug the board afterwards);
`test/hw/attiny85/wdt` shows the loop in the simulator, and
`test/hw/README.md` §4 says how to confirm it.

**So the restart is a jump.** Behind micronucleus, `hal.cpu.restart()`
(and `power.reset()`, which calls it) is `rjmp __reboot`, and the trap
handler ends with it instead of the watchdog (docs/avr.md §7):

```
__reboot:  cli
           out REG, r1      ; every I/O register an IR function stores to,
                            ; but SREG, SPL, SPH, OSCCAL, CLKPR, PLLCSR,
                            ; MCUSR, WDTCR: back at its reset value 0
           out PORTB, r1    ; the ports always, PORTx before DDRx
           out DDRB, r1
           rjmp 0           ; word 0: micronucleus's jump to itself
```

The bootloader then starts as after a reset (its own startup sets SP,
SREG and its RAM; it relies on the reset values of PCMSK, GIMSK, DDRB and
PORTB, which `__reboot` restores, and on no enabled interrupt, which `cli`
and the cleared enables ensure): it enumerates for about 5 s, so a
board whose program restarts can be flashed without unplugging it, and
starts the program again. r1 is 0 at every call (docs/avr.md §5), and
`mote stack` takes `rjmp 0` for the end of a path, not a call of the
startup. Without micronucleus, `restart` is the watchdog's timed sequence
(`WDTCR = 0x18 ; WDTCR = 0x08`), and the caller loops.

**What a trap looks like.** The handler writes the reason and address to
the reserved word (docs/avr.md §7), calls the `#[trap]` hook if there is
one, and jumps into the bootloader; the hook is the only code that sees
the word: the bootloader's startup pushes `B0 07` over it and its exit
clears it. On the board a trap is: the program's pins released, the
board on the bus as 16d0:0753 for about 5 s, the program from its start.
`power.wake_cause()` then reads `MCUSR`'s flags only, as the reset left
them (the bootloader does not clear them; a program that reads the boot
record clears them at its start): `None` after power-on and after every
restart, which it cannot tell apart behind micronucleus 1.x. A program
that must know why it restarted logs it from its `#[trap]` hook.

## 6. The programs and the scripts

`test/hw/attiny85/`, each a project (mote.toml: `[target] device =
"attiny85"`, `clock = "16.5MHz"`, `[flash] programmer = "micronucleus"`,
`bootloader = 0x1780`):

| project | what it proves | size |
|---|---|---|
| `blink` | doc.pdf's blink, the LED's period at 16.5 MHz | 32 B |
| `accept` | the acceptance program on the board's pins: heartbeat on PB1, button PB0 to GND (pulled up), relay PB2 | 218 B, 5 B RAM |
| `heartbeat` | the same with every toggle logged through std.fmt on PB2 at 115 200 baud; one task owns the logger, the heartbeat and the button hand their events over through two `Atomic<bool>` flags. A byte at 115 200 baud holds interrupts off 87 µs, well inside the 993 µs tick (at 9600 baud a byte takes 1.04 ms and could swallow a tick). PB2 carries the log, so the relay has no pin; a press is a record. | 772 B, 19 B RAM |
| `probe` | the heartbeat for `RUN` = 60 s by its own tick, D− (PB3) held low meanwhile, then `power.reset()` | 216 B, 6 B RAM |
| `wdt` | a watchdog reset behind micronucleus: the loop of §5 | 40 B |

The third hardware program is task 22's log_temp, the SHT40 driver's
example (`std/drivers/sht40/examples/log_temp.mt`, with the Digispark's
mote.toml beside it): its pins, its log, its period, its checker
`test/hw/check_temp.sh` and its simulator runs are docs/drivers.md §5.

The logged heartbeat is over the plan's 220 B / 8 B: the soft UART's
transmitter (58 B), the logger (28 B), a third task and its records'
sends; RAM holds that task's state (the two counts, the logger) and the
two flags. The gate is the plain build, `accept`.

**The log.** Its records (docs/fmt.md): `heartbeat: led PB1, button PB0`
at the start, `led PB1 toggle N` per heartbeat toggle (N from 1),
`button PB0 toggle N` per debounced press.

**`test/hw/check_heartbeat.sh [-p PERIOD] [-t PCT] [-n PRESSES] [-m
SECONDS] LOG`** (POSIX sh and awk) reads a log in the monitor's format
(docs/flash.md §6) and checks:

- the log holds at least `-m` (600) seconds from the first heartbeat
  record to the last;
- the period: (t_last − t_first) / (N_last − N_first), from the times and
  the toggle numbers, so a lost record does not bend it (lost ones are
  reported), within `-t` percent of `-p`; a toggle number that goes back
  is a restart and fails;
- the button records number exactly `-n` (10), counting 1, 2, … without a
  gap.

It prints what it measured and exits 0, 1 (a check failed), 2 (usage).

**The expected period.** `timer.after(500.ms())` counts 500 ms / TICK + 1
ticks (docs/exec.md §4), TICK = 16 384 cycles = 992.97 µs at 16.5 MHz:
504 ticks, so the heartbeat toggles every 504 × 16 384 / 16 500 000 =
**0.500457 s** (a wait starts right after the tick that ended the last
one, so it takes all 504).

**The tolerance, 2 %.** The board's clock is the RC oscillator, tuned by
micronucleus at each USB reset against the host's 1 ms frames (USB 2.0:
500 ppm) by a binary search and a neighbour search over OSCCAL
(osccal.c), and stored at upload in the tiny vector table; every later
start restores that byte (§3). The ATtiny25/45/85 datasheet's table
"Calibration Accuracy of Internal RC Oscillator" gives ±1 % for a user
calibration (1.8–5.5 V, 0–85 °C) and ±10 % for the factory calibration
(8.0 MHz, 3 V, 25 °C); the other 1 % is the drift from the upload's
temperature and supply to the run's. 2 % is also what a soft UART tolerates, so a log
that decodes at all was sent within it.

**`test/hw/usb_period.sh [-T SECONDS] [-t PCT] [-c COUNT] [-i INTERVAL]
[-w SECONDS] [-f FILE] [-r FILE]`** (POSIX sh and awk) is the probe's other half:
the board's only link to the host without extra hardware is USB. While
the probe runs it holds D− low, which the host sees as the device
unplugged; when it restarts, micronucleus holds D− low 500.9 ms more,
connects, and the host enumerates it (16d0:0753) for about 5 s, after
which the probe starts again. The script polls for that device every
`-i` (0.05) s (macOS: `ioreg -p IOUSB -l`, `idVendor` 5840 and
`idProduct` 1875 in one device's block; Linux: `/sys/bus/usb/devices/*/
idVendor` and `idProduct`), records each disappearance and reappearance,
and checks each of `-c` (3) absences against `-T` (60):

- at least T × (1 − t) + 0.5 s: the probe's run, then micronucleus's
  500.9 ms with D− low and the host's 100 ms before it enumerates a newly
  attached device (USB 2.0, T_ATTDB), less the poll interval at each end;
- at most T × (1 + t) + 3 s: the same plus the enumeration and the host's
  own delay in listing the device, generously (the board's runs: 0.83 to
  1.07 s in all, §8);
- each widened by the poll interval and the clock's resolution: the clock
  is `date +%s.%N`, else perl's Time::HiRes, else `date +%s` (1 s), the
  first that works (POSIX sh has none finer).

`USB_POLL` (a command printing `present`/`absent`), `USB_CLOCK` (one
printing seconds), `USB_SLEEP` (the wait) and `-f FILE` ("TIME
present|absent" lines) replace the live parts, which is how the suite
tests it. `-r FILE` writes what a run saw in that format (the first poll
and every change), so a board's run can be committed
(`test/hw/attiny85/probe.board.events`) and checked again by `test/hw.sh`
with `-f`. It exits 0, 1 (an absence outside, or too few before the input
ended or `-w` passed), 2 (usage).

The board's logs are committed as `test/hw/<part>/*.board.log`, as the
monitor or `usb_period.sh` printed them; a simulator's log is named
`*.sim.log` and says so in its first line.

## 7. The simulator's model (docs/sim.md §12)

`mote sim` runs an image for micronucleus behind a model of its 1.06
bootloader: of a project whose programmer is micronucleus, of an image
whose record says `bootloader micronucleus 0x1780` (docs/fmt.md §5), or
with `--bootloader micronucleus`; `--bootloader none` starts it from
reset instead. The model flashes the image as §2 says (and refuses one
whose word 0 or 2 is no `rjmp`, or that reaches `B − 6`), puts the
forwarder of §3 at 0x185e and the vector at `B + 4` as the binary has
them, and takes over when the core reaches `B`:

- with MCUSR.WDRF set it lets the watchdog run (§5) while it "runs", so
  the loop of resets follows;
- else it runs 5.911 s (500.9 ms of disconnect, 0.4 s of the host's
  enumeration, 5 s of listening, 10 ms; fitted to the board, §8), with
  the program stopped, the watchdog and the prescaler counting;
- then it leaves §3's state (SP 0x0258, RAMEND and RAMEND − 1 zero, its
  RAM and registers `0xa5` where the binary leaves its own values, Z =
  `B − 6`, GIMSK and PCMSK 0, SREG with only Z set) and runs its exit's
  `rjmp B − 4`.

D− (PB3) is pulled high when nothing drives it (the board's 1.5 kΩ). The
report has a `boot` line per run (when it started, after what, when the
program started or the watchdog cut it short) and the time in the
bootloader.

## 8. The simulator and the board

| difference | the simulator | the board |
|---|---|---|
| the clock | exactly the configured 16.5 MHz | the OSCCAL calibrated at the last upload: within 2 % (§6) |
| the bootloader before the program | modelled: 5.911 s, its exit state | 5.77–6.07 s on a macOS host (below); 5.511 s at least, with no host |
| power-on start-up time | none (the watchdog reset's start-up is modelled, docs/sim.md §7) | about 64 ms (SUT `10`) |
| MCUSR | kept as the reset set it: modelled | never cleared by 1.06 (not as the task's brief assumed; v1.11 clears it) |
| the trap word, RAMEND − 1 | cleared by the model's exit: modelled | cleared (§3) |
| a watchdog reset | the reset loop: modelled | the reset loop (§5): from source and binary, not run on the board |
| PCINT0 | through the forwarder, 21 cycles, 2 bytes: modelled | the same |
| D− (PB3) | pulled up when undriven: modelled | 1.5 kΩ to 5 V, a zener to 3.6 V |
| D+ (PB4) | floating | the host's 15 kΩ pull-down, a zener |
| the USB side of the bootloader | not modelled: PB3/PB4 idle in it | D− low 500.9 ms, then USB traffic |
| PB5 | a plain I/O pin (docs/sim.md §8.1) | RESET (RSTDISBL unprogrammed) |
| the host's view of USB | none | `usb_period.sh`'s window covers its latency |

The model was written from the bootloader's source and binary; the
board's measurements confirm or refute it, and a difference they show is
a bug of the model.

**What the board measured** (`test/hw/attiny85/probe.board.log`: the
probe and `usb_period.sh` on the Digispark, macOS host, 2026-11-05).
Three absences of 60.862, 61.071 and 60.834 s, each within the window;
the bootloader on the bus for 4.966, 4.912 and 5.003 s between them. So:

- **The restart works.** `__reboot`'s jump brings the bootloader back on
  the bus, it starts the probe again, and the board can be flashed while
  the probe runs on it.
- **The way back onto the bus.** An absence is the probe's run, 60.0002 s
  (990 003 278 cycles in the simulator) at the board's clock, plus the
  time from the jump to the device listed again. With an exact clock that
  is 0.83–1.07 s: micronucleus's 500.9 ms with D− low, then 0.33–0.57 s
  of the host's attach debounce, enumeration and registry. The window's
  0.5 .. 3 s holds it; the clock's error and this latency cannot be told
  apart from the absences alone, but a clock more than about 0.4 % slow
  would leave less than the 0.6 s the latency needs at the least.
- **The bootloader's run.** From the jump to the next start of the probe
  is the absence's latency plus the next presence (the host sees the
  probe's D− at once): 0.862 + 4.912 = 5.774 s and 1.071 + 5.003 =
  6.074 s. That is more than the 5.511 s the code takes with no host: the
  host's enumeration requests each restart the bootloader's 5 s count
  (`idlePolls = 0` in `usbFunctionSetup`), and they go on until the
  device is listed, 0.33–0.57 s after the disconnect ends. The model's
  first version ran 5.511 s; it now runs 5.911 s, the 5.511 s and 0.4 s
  of enumeration, within the board's 5.77–6.07 s. The presence the host
  sees, 4.91–5.00 s, is that run less the disconnect and the enumeration:
  the 5 s count and the 10 ms, less the time from the host's last request
  to its listing the device.

**The heartbeat on the board** (`test/hw/attiny85/heartbeat.board.log`:
`mote flash --monitor` on the Digispark through a USB-serial adapter at
5 V on PB2, a button from PB0 to GND, macOS host, 2026-11-10;
`check_heartbeat.sh` passes it). 652.9 s of heartbeat, 1304 records; the
period 0.501081 s against the simulator's 0.500457 s, +0.125 %: the
board's clock is about 0.12 % slow, well inside the 2 % of §6 and the
0.4 % the probe's latencies leave room for. Consecutive records lie
0.4957–0.5123 s apart: the host's timestamps (the adapter's latency
timer and the serial driver) jitter by about ±12 ms, and the period is
measured from the first and the last record. Ten presses gave exactly
ten `button PB0 toggle` records, 1 to 10, no byte was dropped and no
record was malformed. No difference from the simulator.

## 9. Behind optiboot: the Uno (the "arduino" programmer)

From the source of the Uno's bootloader, optiboot 4.4
(`ArduinoCore-avr/bootloaders/optiboot/optiboot.c`), and its build
`optiboot_atmega328.hex`, disassembled with `mote sim --disasm` after
moving it from 0x7e00 to 0 — **from source and binary, not run on a
board**. At every reset it starts at 0x7e00 (BOOTRST):

```
eor  r1, r1
in   r24, MCUSR
out  MCUSR, r1           ; MCUSR = 0
sbrs r24, EXTRF          ; not the reset pin: straight to the program
rcall appStart           ; pushes its return address at RAMEND, RAMEND - 1
...
appStart: ldi r24, 0 ; rcall watchdogConfig   ; WDTCSR = WDCE|WDE, then 0
          eor r30, r30 ; eor r31, r31 ; ijmp  ; to 0
```

After the reset pin (the open of the serial port pulls it through DTR)
it listens about 1 s for STK500v1 at 115200 baud with the watchdog at
1 s; a timeout, or `LEAVE_PROGMODE`, resets the part through the
watchdog, and that reset (not the reset pin) goes straight to the
program. So the program always starts right after a hardware reset with:

| what | value |
|---|---|
| SP | **RAMEND − 2** (0x08FD): appStart's return address stays on the stack |
| RAMEND − 1, RAMEND | 0x3F, 0x05 (that return address): **the trap word is overwritten** |
| MCUSR | **0**: optiboot cleared it, so the reset's cause is gone |
| the watchdog | off: `WDTCSR = 0` after MCUSR is cleared, so WDE really clears |
| every other register | its reset value (optiboot's own USART and LED set-up was undone by its watchdog reset) |

What the toolchain does: a program built for the `arduino` programmer is
built behind a bootloader (`program.bootloader`): SP is set whenever the
stack is used, `SPL` alone since RAMEND − 2 has RAMEND's high byte
(docs/avr.md §3, `test/avr5/isr_arduino.mt`). **A watchdog reset is fine
there**: optiboot clears MCUSR before it stops the watchdog, so a trap
or `hal.cpu.restart()` resets the part and the program starts again, a
few microseconds later (no 1 s wait: it was no reset-pin reset). But a
trap's word does not survive (optiboot's `rcall` writes over it) and
MCUSR reads 0, so the boot record (docs/avr.md §7) cannot report the
trap: as behind micronucleus, only the `#[trap]` hook sees it. The
programmer itself is docs/flash.md §3.

## 10. The Uno: the same programs on the ATmega328P

`test/hw/atmega328p/`, each a project (mote.toml: `[target] device =
"atmega328p"`, `clock = "16MHz"`, the Uno's crystal; `[flash] programmer =
"arduino"`, its optiboot at 115200 baud, docs/flash.md §3). The sources
are the Digispark's but for the pins and the log's sink: the LED on PB5
(D13), the button between PB0 (D8) and GND, pulled up, the relay on PB1
(D9), and the log on the hardware USART's TX, PD1 (D1), which the Uno's
USB-serial bridge carries to the host: `std/hal/usart` (a UartTx: UBRR0
from the clock and the baud with U2X0, docs/fmt.md §4), at 38400 baud
(UBRR0 51: 38 461.5 baud, 0.16 % fast; 115200 would be UBRR0 16, 2.1 %
fast). It waits for UDRE0 with interrupts on, so logging loses no tick.
Adding the part took its manifest (the tables of docs/manifest.md §14
and the hooks of docs/exec.md §7) and that HAL file: `git diff --stat --
src/` between the ATtiny85-only tree and this one is empty.

| project | what | size (`mote size`) |
|---|---|---|
| `blink` | doc.pdf's blink on D13 | 26 B |
| `accept` | the acceptance program (the plain gate build) | **326 B, 5 B RAM**, 4 B stack |
| `heartbeat` | the same with every toggle logged on D1 | 850 B, 19 B RAM |

**Against the 220 B / 8 B gate.** doc.pdf states it for the ATtiny85, and
the Digispark's build meets it (218 B, §4). The Uno's is a measurement
over it, for reasons of the part, each a line of the size table:

- the vector table is 68 B instead of 12: the ATmega328P's vectors are
  two words (`jmp`), and `TIMER0_OVF`, the last one bound, is vector 16
  there (5 on the ATtiny85): 17 entries of 4 bytes;
- the two handlers are 20 B each instead of 4: `GPIOR1` is at I/O 0x2A,
  out of `sbi`'s reach (0x00–0x1F), so `sbi GPIOR1, k ; reti` becomes
  `in ; ori ; out` with r26 and SREG saved;
- the executor is 202 B instead of 182: `TIMSK0`, `PCMSK0` and `PCICR`
  are extended I/O (`lds`/`sts`, 4 bytes each), as are its other
  registers' bit tests; and every call above 8 KiB is a `call` (docs/
  avr.md §6.3).

RAM is the same 5 bytes: the two tasks' states.

**In the simulator** (each `*.run.sim`, and `test/hw.sh`): blink toggles
PB5 at 5 + k × 8 000 004 cycles; the acceptance program toggles the relay
twice for two presses with a bounce and the heartbeat every 489 ticks
(0.500736 s at 16 MHz); the logged heartbeat runs ten simulated minutes
with ten bouncing presses (`heartbeat/ten_minutes.script`), its log is
`test/hw/atmega328p/heartbeat.sim.log` (simulator output: its first line
says so, and names the sink "the log UART PD1", which here is USART0) and passes
`check_heartbeat.sh -P atmega328p`. The simulator starts each from reset:
it does not model optiboot, which puts the program a few microseconds
after its watchdog reset with SP at RAMEND − 2 (§9; the programs set SP
whenever they use the stack, docs/avr.md §3).

No Uno is connected: the board logs (`test/hw/atmega328p/*.board.log`)
are for a human with one, with the commands in `test/hw/README.md`.

## 11. The Pico: blink by copy (Phase 2, task 26)

The plan (task 26): "blink lands on a real Pico by copy." The RP2040 has
no bootloader of a board's own: its boot ROM starts the image through the
second stage at the start of flash (docs/manifest.md §16.6), and in
BOOTSEL mode it is the USB drive `mote flash` copies the UF2 file to
(docs/flash.md §9). So the toolchain's part is the second stage in front
of every image built for the part (docs/thumb.md §2), the UF2 file, and
the copy; the simulator's is the boot ROM's start and XIP_SSI with the
flash (docs/sim_rp2.md §2.1, §9).

`test/hw/rp2040/blink/` is the project (`[target] device = "rp2040"`,
the default W25Q080 second stage): GPIO25, the Pico's LED, toggled every
500 ms by a counted delay at 125 MHz, without a HAL (task 25's blink with
a longer delay; 616 bytes, 256 of them the second stage). Its
`src/main.mt` is the golden of `mote flash --dry-run` against a fixture
drive. `test/hw/rp2040/blink.sh` is the hardware step: it runs `mote flash
test/hw/rp2040/blink` (build, `blink.uf2`, the drive found and checked,
the copy, the drive going), tells the person what the board must show (on
500 ms, off 500 ms), asks, and on a yes appends the image's bar and block
table and the observation to `test/hw/rp2040/blink.board.log`. A blink has
no log of its own to measure; the observation is what there is, and the
script records it as such. `test/uf2.sh` runs the script with `-y` on a
fake drive, so its steps are tested without a board; the same image boots
in the simulator through the second stage into main (`test/sim/rp2/
boot2.sim`).

No Pico is connected: `test/hw/rp2040/blink.board.log` does not exist
until a person with one runs the script (test/hw/README.md). The measured
gate for both Picos, blink and the UART echo with timestamps, is task 29:
§13.

**Through a debug probe** (task 43, docs/flash.md §10, §11, docs/debug.md
§12): `test/hw/rp2350/probe.sh` flashes and verifies the gate (task 42's
ws2812 example replaces it) through a CMSIS-DAP v1 probe on Linux and
flashes it again to read every sector back, has the other part's image
refused, runs `--monitor` over the probe's CDC UART bridge for 30 s (at
least 1000 frame logs), and has gdb stop at `main.mt:35` through `mote
debug --gdb`; each pass appends to `test/hw/rp2350/probe.board.log`. The
wiring, the probe's firmware (CMSIS-DAP v1 HID, not v2 bulk) and the udev
rule are in test/hw/README.md. Its suite stand-in is `test/dap.sh` against
the fake probe and part.

## 12. Tests

| test | what |
|---|---|
| `test/hw/attiny85/*/src/main.mt` | each program's image and bar (`mote flash --dry-run` for blink, `mote size` for the rest) |
| `blink/blink.run.sim`, `blink/reset.run.sim` | the LED's toggles at their cycles behind the model and from reset: the same, 97 531 504 cycles apart |
| `accept/accept.run.sim`, `accept/reset.run.sim` | a bouncing press and a second press: two relay toggles, three heartbeat toggles, from either state |
| `accept/isp_behind.run.sim` | the ISP image behind the model: SP unset, the write hook and the watermark catch it (why §4 sets SP) |
| `heartbeat/heartbeat.run.sim` | two seconds of the logged heartbeat and one press, decoded |
| `probe/probe.run.sim` | three runs: PB3 low for each 60.0002 s run, high in the bootloader |
| `wdt/wdt.run.sim` | the watchdog reset loop |
| `test/hw.sh` (`hw` in test/run.sh) | ten simulated minutes of the logged heartbeat with ten bouncing presses (`heartbeat/ten_minutes.script`), its log (`mote sim --log`) equal to the committed `test/hw/attiny85/heartbeat.sim.log` and passed by `check_heartbeat.sh`; the checker's refusals; `usb_period.sh` on `test/hw/fixtures/*.events`, its `-r` record read back, the board's `probe.board.events` when committed, and a fake poll and clock |
| `test/avr/vec_micronucleus.mt` | `mote size -v`: the table kept to vector 2 for micronucleus, and why |
| `test/unit/test_flash.c` | `micronucleus_check`: word 2, the 6010-byte limit |
| `test/hw/atmega328p/*/src/main.mt`, `*.run.sim` | the Uno's programs: sizes, and runs on the ATmega328P's model (§10) |
| `test/hw/attiny85/log_temp/log_temp.run.sim`, `test/hw.sh` (4.) | log_temp against the simulator's SHT40, ten readings' log `test/hw/attiny85/log_temp.sim.log` passed by `check_temp.sh`, and the checker's refusals (docs/drivers.md §5) |

What needs the board is `test/hw/README.md`.

## 13. The Picos' gate: blink and the UART echo (Phase 2, task 29)

The plan (task 29): "Blink ≤ 400 B on the RP2350 (the concept's table)
and the UART echo with ring buffer ≤ 900 B, measured by mote size,
flashed by copy, verified by a test/hw/ script reading the echo over
/dev/ttyACM0 with termios: it sends a known byte sequence and checks the
echo and the timestamps. Any difference from the simulator is a
simulator bug." The concept's rows: "Blink / hello … ≤ 400 B" and
"Soft-UART / UART echo with ring buffer … ≤ 900 B" in its RP2350
(Cortex-M33) column.

### 13.1 The programs

**Blink** is §11's `test/hw/rp2040/blink` and task 27's
`test/hw/rp2350/blink`: GPIO25, the LED of both boards, flipped every
500 ms by a counted delay, without a HAL. Two sources, because the
RP2350's pad must be taken out of isolation (`PADS_BANK0_GPIO25.iso = 0`)
where the RP2040's has no such bit. The program flashed is the program
measured: 308 bytes on the RP2350 (at most 400), 524 on the RP2040 (256
of them the second stage). (`test/rp2040/blink.mt`, the HAL's blink, is
304 bytes on the RP2350; it is Phase 1's blink ported to the simulator,
not the board's program.) In the simulator, `blink/blink.run.sim` of each
project runs it from reset for 2.1 s: five edges in windows of 0.4 ms at
1.1 + k × 500 ms, a period of 1 s within 0.04 %. The boards' crystal is
12 MHz ± 30 ppm, so the LED's period is 1 s to a few tens of
microseconds: a person sees 1 Hz, and `blink.sh` records that look
(§11). Timing the board's LED needs a logic analyser or a second board,
which the gate does not ask for.

**The UART echo** is `test/hw/echo`, one project for both parts: its
mote.toml names the RP2350 (the reference part) and the Pico's image is
`--target rp2040`. UART0 at 115200 baud 8N1, RX on GPIO1, TX on GPIO0 (the
pins of the Picos' pinout labelled UART0 RX/TX, pins 2 and 1). A task
`reader` awaits `rx.read()`, which turns on the PL011's receive and
receive-timeout interrupts and waits when the RX FIFO is empty; it puts
each byte into a 16-byte ring (`head -% tail < 16`, else the byte is
dropped) and sets the flag `READY`; `main` waits for the flag and writes
the ring out with `tx.write`, which never suspends (it waits for room in
the 32-byte TX FIFO). The ISR is the HAL's (`hal.uart.irq.received`): it
turns the interrupts off and wakes the tasks.

It runs on the parts' default executor, the full one (docs/exec.md
§14.1; its mote.toml names no `[std] exec`): **864 bytes** on the RP2350
(1076 on the RP2040), under the gate's 900; on the micro executor it is
820 (1008), and bench/sizes.md shows both. Its UART interrupt wakes only
the reader (`exec.event.fire`: an atomic swap of the waker slot, the
waker's bit, an atomic or). The full executor's echo was over 900 (948
bytes after task 29's trim below) until the Thumb clean-up of
docs/thumb.md §6.13, and the echo was pinned to the micro executor (892)
until then. Task 29 took the full executor's echo from 1020 to 948
bytes: `fire`'s shift `1 << (w - 1)` could not be proved below 32, so
every full-executor program with an event carried the shift trap
(`__trap`, 68 bytes, and 8 bytes of RAM); the waker is masked to 31 now
(there are at most 32 wakers, docs/exec.md §14.3), which proves it.

**At a burst.** The HAL turns the FIFOs on, and the PL011 interrupts when
its RX FIFO is half full (16 bytes) or 32 bit times after the last frame
with bytes in it (the receive timeout). So a lone byte comes back after
its frame, the timeout and its own frame (0.45 ms); in a burst the reader
takes 16 bytes at a time into the ring, which holds exactly that, and
main sends them while the next 16 come in: the echo trails the line by
16 frames (1.48 ms) and keeps its pace. At one baud both ways the ring
never fills, so nothing is dropped however long the burst; a byte is lost
only if the input outruns the output (a faster sender), which one serial
link at one baud cannot do. The sequence's 64- and 1024-byte parts, four
and 64 rings long, check exactly that.

### 13.2 The sequence, the timestamps, the log

**The known byte sequence** (`echo_host seq`; 1369 bytes in 9 parts, a
pause of 20 ms after each part's echo): one byte 0x55, one 0x00, one
0xff (each alone, read on the receive timeout), "Mote\n", 16 bytes (the
ring's size), 64 bytes of text (four rings, twice the RX FIFO), the 256
byte values 0x00..0xff, 1024 bytes of a linear congruential sequence
(seed 29, `x = x × 1103515245 + 12345`, the byte `x >> 16`; the part
whose pace is measured), and "\n".

**The timestamps** are the host's, and the simulator's in its place: the
echo holds the board's only UART, so the program logs nothing of its own
(a deferred log would need a second UART and a second adapter), and what
the check needs, when each byte was on the line and when it came back,
both ends have. Per byte:

- its **send** time is the earliest it can be on the line: on the board
  the moment before `write()` of its part, plus a frame (10 bit times)
  per byte before it in the part; in the simulator the start bit of the
  part's first byte on GPIO1, plus the same frames (the script's frames
  are back to back);
- its **echo** time is when the host has it: on the board when `read()`
  returned it; in the simulator the end of its stop bit on GPIO0.

The latency, echo − send, is at least 19 bit times through the program
(the PL011 takes a byte in at its stop bit's middle, 9.5 bit times, and
the echo's frame is 10 more); the board adds its USB-serial bridge's
latency both ways (a millisecond or a few).

**The log** (`test/hw/PART/echo.sim.log`, `test/hw/PART/echo.board.log`):
`#` lines (the first says whose log it is: "the simulator's log, not a
board's", or "the board's log" with the port and the date), then records
"TIME KIND …", TIME in seconds with six decimals:

| record | meaning |
|---|---|
| `TIME uart BAUD 8N1` | the line's rate |
| `TIME part P OFFSET N NAME` | part P of the sequence: N bytes from OFFSET |
| `TIME send OFFSET HEX…` | up to 16 bytes sent, TIME the first one's send time |
| `TIME echo OFFSET HEX…` | bytes echoed (a `read()` on the board, one byte in the simulator), OFFSET their place in the echo, TIME their echo time |

### 13.3 The check: `test/hw/check_echo.sh`

`test/hw/check_echo.sh [-l SECONDS] [-j SECONDS] [-n BYTES] [-m BYTES]
LOG` (POSIX sh and awk) checks a log, the board's or the simulator's,
with the same rules:

- the log is whole: the offsets run on without a gap, it sent `-n`
  (1369) bytes, and all 256 values among them;
- **byte for byte**: the echo is what was sent, in order, and nothing
  else; the first difference is named as what it is — a byte lost (the
  echo goes on with the next), changed (sent and echoed values), added,
  or the echo ending early — with its offset, its part and its place in
  the part;
- **latency**: each byte's echo within `-l` (0.05 s: the USB-serial
  bridge both ways, generously; the simulator's are under 1.5 ms) of its
  send time, and the first byte of each part no sooner than 19 bit
  times after it — sooner is no store-and-forward echo (a wire from TX to
  RX on the adapter would be one frame plus the host);
- **pace**: for each part of at least `-m` (64) bytes, the span from its
  first byte's echo to its last is the line's time for it, (N − 1)
  frames, within `-j` (0.005 s: the host's timestamps jitter by a USB
  frame or two at each end) either way: the echo keeps the line's pace,
  the ring does not stall it.

It prints a line per part (latency range, pace) and the summary, and
exits 0 (every check holds), 1 (one fails), 2 (usage). The simulator's
logs show 0.449–1.479 ms of latency and 88.802 ms for the 1024-byte part
against the line's 88.802 on both parts.

### 13.4 The host side: `test/hw/echo_host.c`

One C file, libc and POSIX only (termios, select, posix_openpt), Linux
and macOS; `test/hw/echo.sh`, `pico.sh` and `test/hw_pico.sh` build it
with `cc` (as `tools/build.sh` builds svd2mote; not part of the compiler
and not a test of `src/`). Its commands:

- `seq`: the sequence, a part per line;
- `script [-p PIN] [-t PIN] [-b BAUD] [-s START_US]`: the sequence as a
  mote sim script (`at TIME: uart GPIO1 115200 "…"` per part from 10 ms,
  each part 20 ms after the last one's frames, a `uart GPIO0 115200`
  decoder, GPIO1 driven high from 0); committed as
  `test/hw/echo/sequence.script`, which the suite compares with it;
- `run -p PORT [-o LOG] [-b BAUD] [-w S] [-g S] [-P MS] [-L LABEL]`: the
  board. Opens PORT (else `MOTE_PORT`) raw at 115200 8N1 with termios,
  writes each part in one go while reading what comes back (select, both
  ways), and goes on to the next part when the echo of everything sent so
  far is in, when nothing more came for `-g` (0.3) s after the part's
  own time on the line, or `-w` (2) s after it; waits `-P` (20) ms after
  the echo, and `-g` s at the end for bytes that come late or were never
  sent; then writes the log. It exits 0 when it got to the end (the
  checker judges the log), 1 when the port fails, 2 on usage;
- `vcd [-r PIN] [-t PIN] [-b BAUD] [-o LOG] [-L LABEL] VCD`: the
  simulator. Decodes the two wires of mote sim's VCD (any `$timescale`)
  as 8N1 lines the way mote sim's decoder does (docs/sim.md §9.7),
  requires the RX wire to carry exactly the sequence, and writes the log
  (deterministic: no date);
- `fake [-d K] [-c K] [-x K] [-l K:MS] [-q K] [-i S] [-b BAUD]`: a board
  on a pseudo-terminal, for the suite. Prints the slave's path, holds it
  open and raw, and echoes every byte at the line's pace — byte i taken
  in a frame after it arrived or after byte i − 1, and sent a frame after
  that or after byte i − 1's echo — with faults by the byte's place in
  its input: `-d` drops it, `-c` flips its lowest bit, `-x` sends it
  twice, `-l K:MS` delays it and all after it by MS, `-q` stops echoing
  from it; it exits after `-i` (3) s without input.

**The wiring** (test/hw/README.md): the board's GP0 (pin 1, UART0 TX) to
the serial adapter's RX, GP1 (pin 2, UART0 RX) to its TX, GND (pin 3) to
its GND, at 3.3 V; the adapter a Raspberry Pi Debug Probe's UART port
(its CDC bridge is `/dev/ttyACM0` on Linux, `/dev/cu.usbmodem…` on
macOS) or any 3.3 V USB-serial adapter (`/dev/ttyUSB0`).

### 13.5 The simulator's evidence

`test/hw_pico.sh`, per part: `mote sim test/hw/echo --target PART
--script test/hw/echo/sequence.script --vcd V` (309 simulated
milliseconds; UART0 receives all 1369 bytes), then `echo_host vcd -L
test/hw/PART/echo.sim.log V`: the log must equal the committed
`test/hw/PART/echo.sim.log` (UPDATE=1 rewrites it) and pass
`check_echo.sh` with its defaults. The script needs more than the 4096
events the simulator's scripts used to allow (each pin change of an `at …
uart` line is one: about 7000 here), so `SIM_MAX_EVENTS` is 16384
(docs/sim.md §9.8).

### 13.6 The procedure, the scripts, the logs

- `test/hw/pico.sh [--dry-run] [-p PORT] rp2040|rp2350`: every step for
  one board, in order — the sizes (against bench/gates.txt on the
  RP2350), blink by copy (`test/hw/PART/blink.sh`), the echo
  (`test/hw/echo.sh`), what to commit — with a prompt before each flash
  (BOOTSEL) and before the echo (the wiring). `--dry-run` runs the same
  steps without a board: a fake drive (a directory with the boot ROM's
  `INFO_UF2.TXT` and its Board-ID, taken away once a whole UF2 file is on
  it), `echo_host fake` for the port, the logs in a temporary directory,
  every question answered yes. The suite runs it for both parts.
- `test/hw/echo.sh [-P PART] [-p PORT] [-l LOG] [-n]`: builds echo_host,
  flashes `test/hw/echo` for the part (`-n`: it is there already), runs
  `echo_host run` into `test/hw/PART/echo.board.log` and checks it;
  exits with the checker's status. The log is kept when it fails: a
  difference from the simulator is a simulator bug, and that log is its
  evidence.

The board's logs are `test/hw/rp2040/echo.board.log` (the Pico) and
`test/hw/rp2350/echo.board.log` (the Pico 2), beside each part's
`echo.sim.log` and `blink.board.log` (the plan's "under test/hw/rp2350/
for both the Pico and the Pico 2" is read as the parts' directories, the
layout §6 and §11 use). They do not exist until a person with the boards
runs `pico.sh` or `echo.sh`; `test/hw_pico.sh` checks each with
`check_echo.sh` once it is committed, as `test/hw.sh` checks the
Digispark's `probe.board.events`.

### 13.7 The simulator and the board

| difference | the simulator | the board |
|---|---|---|
| the clock | exactly 125 / 150 MHz | the 12 MHz crystal through the PLL: ± 30 ppm |
| the UART's baud | the divisor's: 115 200 within 0.01 % (+0.002 % at 125 MHz, +0.006 % at 150) | the same divisor, and the crystal's 30 ppm |
| the host's serial link | none: the script's frames, the decoder | the adapter's USB both ways: a millisecond or a few each, its timestamps jittered by about a USB frame |
| the PL011's RX FIFO, its levels and the receive timeout | modelled (docs/sim_rp2.md §8) | the same |
| code in flash | the XIP cache, a miss at a fixed cost (docs/sim_cm.md §6, docs/sim_rp2.md §9) | the XIP cache and the flash's own timing |

What must be the same on both: the echoed bytes (the whole sequence, in
order: a byte the board loses or changes that the simulator does not is a
simulator bug, not a reason to change the program), the latency floor
and the pace (both are the line's, which the board's crystal holds to 30
ppm). What may differ: the latencies themselves, by the host's link —
which `-l` and `-j` allow for and the simulator's log does not need.

### 13.8 Sizes: `bench/gates.txt`, `bench/sizes.md`

`bench/gates.txt` holds the gate's lines, one per program of the concept's
table on the RP2350: blink 400 (`test/hw/rp2350/blink`), echo 900
(`test/hw/echo`), three 3072 (`test/exec/full/three/three.mt`, "3
cooperative tasks + 2 ISRs"), gate 4096 (the Phase 2 gate, task 42's
WS2812 on two cores: `std/drivers/ws2812/examples/two_cores.mt`, §14),
rehearsal 4096 (`test/rp2040/gate`, the gate's first rehearsal: one core,
the micro executor), two_cores 4096 (`test/rp2350/two_cores`, the
rehearsal on two cores, docs/cores.md §10). It is the one place of the numbers:
`test/rp2350/run.sh` (blink, echo, gate, rehearsal, two_cores),
`test/drivers/ws2812/run.sh` (gate)
and `test/exec/full/run.sh` (three) read their lines from it, and
`bench/size.sh` measures every program on both Cortex-M parts into
`bench/sizes.md`: the gate's rows (the RP2040's and the RP2350's bytes,
the line, the command that measures it, the script that enforces it; the
echo on the micro executor beside the gate's full one) and the five bench
programs against gcc on the ATtiny85, the RP2040 and the RP2350.
`UPDATE=1 bench/size.sh` writes `bench/sizes.md` with `bench/sizes.txt`;
`bench/size.sh` (CI's size job) fails when a gate program is over its
line or larger than `bench/sizes.md` says, and reports one that shrank.

Measured (RP2350 / RP2040, bytes): blink 264 / 500, echo 864 / 1076 (on
the micro executor 820 / 1008), three tasks + 2 ISRs 2188 / 2412, the
gate 2944 / 3168 (§14.1), its rehearsal 1548 / 1876 (on the full executor
1864 / 2176), the rehearsal on two cores 2840 / 3068 (docs/cores.md §10).

### 13.9 Tests

| test | what |
|---|---|
| `test/hw/echo/src/main.mt` | the echo's image for the RP2350 and its table (`mote size`) |
| `test/hw/rp2040/blink/blink.run.sim`, `test/hw/rp2350/blink/blink.run.sim` | blink from reset: five edges, 500 ms apart, in 0.4 ms windows |
| `test/hw_pico.sh` (`hw:pico` in test/run.sh) | echo_host builds with the warnings; `echo_host script` equals `sequence.script`; the echo's sequence on both parts in the simulator, the logs equal to `test/hw/PART/echo.sim.log` and passed by `check_echo.sh` (and the board's logs, once committed); the checker's refusals on edited logs (a byte lost, changed, added, the echo cut short, late, too soon, off the pace, half a sequence, no echo log, usage); `echo_host run` against `echo_host fake` on a pty, passing, and failing with a byte dropped, changed, doubled, late, the echo stopping; `pico.sh --dry-run` for both parts |
| `test/rp2350/run.sh` (`rp2350`), `test/exec/full/run.sh` | the lines of bench/gates.txt |
| `bench/size.sh` (CI) | bench/sizes.md current, every gate program within its line |

### 13.10 What waits for the boards

`pico.sh rp2040` with a Pico and `pico.sh rp2350` with a Pico 2: blink
by copy and the person's look (`blink.board.log`), the echo flashed by
copy and checked over the serial port (`echo.board.log`). Both logs of
both boards are then committed; until then the gate stands on the
simulator's logs and the sizes.

## 14. The Phase 2 gate: WS2812 on two cores (task 42)

The plan: "The gate is that example on a real Pico 2: core 1 drives 16
LEDs from a shared Spsc that core 0's animate task fills, with the
console task echoing UART, at ≤ 4 KB of flash. Verification is physical
and recorded: a photoresistor or a logic analyser is not available in CI,
so the gate's evidence is the VCD from the simulator matching the WS2812
timing, plus a test/hw/rp2350/ws2812.log from the board where the
firmware also logs each frame through the deferred logger and a script
checks the frame rate for ten minutes. Done: mote size prints ≤ 4 KB for
the example; the log is committed and the check script passes; the same
example builds for the RP2040 with the Thumb-1 backend and runs there
too."

### 14.1 The program and its size

`std/drivers/ws2812/examples/two_cores.mt` (docs/drivers.md §9.5, where
its deviations from doc.pdf's text are listed), built for the Pico 2 by
its `examples/mote.toml` and for the Pico with `--target rp2040`:

| | RP2350 | RP2040 |
|---|---:|---:|
| `mote size` (the image) | **2944** | 3168 (2912 without the second stage) |
| core 0 (main, animate, console, the full executor) | 1652 | 1700 |
| core 1 (the driver, the ring's pop, the logger) | 840 | 832 |
| shared (startup, runtime, vector table, `sync.lock` and `hal.gpio.banks_on`, which both programs call: docs/cores.md §2) | 452 | 636 |
| the line (bench/gates.txt `gate`) | 4096 | 4096 |

`test/rp2350/run.sh` and `test/drivers/ws2812/run.sh` enforce the line on
both parts; `bench/size.sh` writes the row, with the per-core numbers, to
`bench/sizes.md`.

### 14.2 What counts as evidence

**The simulator's VCD**, three ways (docs/drivers.md §9.6): the
simulators' WS2812 decoder (docs/sim.md §9.10), `vcd.awk` over the gate's
own VCD — its summary committed as `test/hw/rp2350/ws2812.vcd.txt` and
`test/hw/rp2040/ws2812.vcd.txt` and compared on every run of the suite —
and the cpu engine's timeline against PIO's. The gate's run is from its
UF2 file (through the RP2350's IMAGE_DEF, the RP2040's second stage),
both cores up, 70 ms: every high 373..380 or 873..880 ns on the RP2350
(PIO's divider of 18.75 at 150 MHz moves an edge by one 6.7 ns clock),
368..376 or 872..880 ns on the RP2040 (15.625 at 125 MHz, 8 ns), every bit
1250 ns within a clock, every frame the rainbow at hue 3k, the latch
15.5 ms; the echo on UART0.

**The frame log.** Core 1 logs `frame N` after each frame it wrote,
through the deferred logger on UART1 (GPIO4, 115200 baud); `mote flash
--monitor` stamps each record with the host's time; `check_ws2812.sh`
checks ten minutes of it (§14.3). The simulator writes the same log with
`mote sim --log` (its own time); the board's goes to
`test/hw/rp2350/ws2812.log`. **That file is the board's alone**: it does
not exist until `test/hw/ws2812.sh` has run on a Pico 2 and passed, and
nothing writes a stand-in for it. The suite passes without it and checks
it with `check_ws2812.sh` once it is committed (`test/drivers/ws2812/
run.sh`; `test/hw/rp2040/ws2812.log` likewise).

**What a log cannot show**, the person running it looks at: each LED's
colour (a rainbow, red, green and blue a third of the strip apart,
turning once round in about 1.4 s), no flicker, no white. The log shows
that core 1 kept writing frames at animate's rate for ten minutes,
that no record was lost and that the board did not restart; the VCD
shows what each frame looks like on the wire.

### 14.3 The check: `test/hw/check_ws2812.sh`

    test/hw/check_ws2812.sh [-P PART] [-p LO..HI] [-t PPM] [-m SECONDS] LOG

reads `TIME LEVEL TEXT` records (the monitor's and `mote sim --log`'s
format, docs/flash.md §6), keeps those whose text is `frame N`, and
requires:

- every number from the first to the last, once and in order: a lost
  record (`N frame numbers missing, the first K`), a restart (the numbers
  start again), a record the monitor could not decode (level `?`) fail;
- the period — (t_last − t_first) / (N_last − N_first), so a late record
  in the middle does not bend it — inside the window;
- no gap between two records longer than ten periods (a stalled strip);
- the time the frames cover — first record to last, and one period
  more, since a log of ten minutes may start up to a period before its
  first frame — at least `-m` seconds (600).

**The window.** animate waits `timer.after(16.ms())` after its work, so
a frame comes every 16 ms + w: w is the loop's work from the timer's
wake-up to the next deadline (16 pixels of the colour wheel, the
48-byte copy into the ring under its spinlock, the executor's round), at
the clock the crystal gives. In the simulator w is 12.5 µs on the RP2350
(16.0125 ms) and 15.8 µs on the RP2040 (16.0158 ms). On a board w differs
by what the simulator's model leaves out (its XIP cache is modelled,
docs/sim_rp2.md §9, but not the flash's own timing exactly); the window
takes w from 0 to 40 µs, more than twice either: **16.000 to 16.040 ms**.
It is widened by **200 ppm** each way: 100 for the crystal (the Pico 2's
12 MHz crystal: its tolerance, temperature and age, generously; the
period is counted by TIMER0 from it) and 100 for the host's timestamps
(a record is stamped when its first byte is read: USB and the scheduler
add up to some 30 ms at either end of a ten-minute log). Frames that
animate drops because core 1 is behind (it never is: a frame takes 0.48
ms and the latch 0.57 of the 16) would show as a longer period. `-p` and
`-t` override the window; `-P` names the board in the messages.

It prints the frames and their span, the period (and frames a second)
with its window, the longest gap, `ok` or a `FAIL` line per check, and
exits 0, 1 (a check failed) or 2 (usage, no log).

### 14.4 The simulator's ten minutes

`test/hw/rp2350/ws2812.sim.log` is the frame log of `mote sim` running
the example for 601 s on the RP2350 (ten minutes of frames after its
64 ms start-up, §15.4; with 600 s they covered 599.943 s), headed as
simulator output:

    sh test/hw/ws2812.sh --dry-run -T 601 -l test/hw/rp2350/ws2812.sim.log

(or `mote sim std/drivers/ws2812/examples/two_cores.mt --until 601s --log
FILE` with a script holding `ws2812 GPIO16` and `expect ws2812 GPIO16
timing`, as it was made). It passes `check_ws2812.sh` with the board's
defaults: 37 528 frames, 0 to 37 527, the first at 65.138 ms, a frame
every 16.013000 ms, the longest gap 16.014 ms, 600.936 s covered. The
600 s run before the crystal's start-up grew (37 470 frames from 1.1 ms,
600.007 s covered) had its decoder see 37 470 frames of 16 pixels on
GPIO16, every high 373..380 or 873..880 ns, every bit 1247..1253 ns,
every latch at least 15.5 ms, all within the datasheet's windows; core 0
asleep 599.495 of the 600 s, 37 469 timer alarms, 224 820 bytes of log
(the 601 s run's report was not kept; its frames are the same code's,
64 ms later). It was made again for Phase 4 task 71, whose range analysis
dropped a loop counter's overflow check in `core_launch` (docs/passes.md
§5) and so moved every record 1 µs earlier (37 528 frames, the same
counts; `check_ws2812.sh` passes): that 601 s run, 3 h 45 min of wall
time beside a loaded machine, could not write its `-l` file (a relative
path, while the simulator ran in its temporary directory; ws2812.sh makes
it absolute now), so the file is that run's records as `mote sim` printed
them on its report (the same decoder's lines, `log ` prefix removed), with
the header and the end line `--log` writes. It was made again when task 36's second half joined task
42 (two functions both programs reach merged, docs/cores.md §2: every
record 0 to 2 µs earlier, the same numbers and counts), took **170
minutes** of wall time then (213 the first time, 235 for the 601 s run,
each beside other suites; macOS on an arm64 laptop): the Cortex-M simulator runs
two cores, PIO and the peripherals at about 1/17 of real time here, core
1 spinning on the ring with no executor to sleep in. So the suite does
not make it again; it checks the committed file, and runs the example
for 200 ms of simulated time on each part (`mote sim --log`, checked
with `-m 0.15`), which takes seconds; on the RP2350 those 200 ms of
records must be the committed file's first, time for time, so a change
to the example's timing cannot leave the file stale unnoticed (make it
again with the command above). Two limits made the long run possible: a decoder keeps
up to 1 MiB of log bytes (docs/sim.md §9.8; ten minutes of frame records
are 225 KB), and the pin timeline stops recording quietly when nothing
reads it (no VCD, no `toggles` expectation) instead of failing at its
millionth change.

### 14.5 The procedure

On a Pico 2 with a strip of 16 WS2812B on GPIO16 and a 3.3 V serial
port on GPIO4 (test/hw/README.md, "The Phase 2 gate", for the wiring,
the level shifting and the power):

    MOTE_PORT=/dev/ttyUSB0 test/hw/ws2812.sh            # -P rp2040 for a Pico; -d through a probe

builds the example, flashes it (by copy; `-d`: `--programmer
cmsis-dap`), says what the strip must show, records ten minutes and ten
seconds of the frame log into `test/hw/rp2350/ws2812.log` and runs
`check_ws2812.sh` on it. On a pass: commit the log, and add `"rp2350"` to
`[hardware] tested_on` (and `"pico2"` to `boards`) in
`std/drivers/ws2812/mote.toml`, once the strip showed what it should.
`test/hw/pico.sh -w PORT rp2350` runs it as the gate's fourth step after
blink and the echo; `pico.sh --dry-run` (the suite's `hw:pico`) runs
`ws2812.sh --dry-run`: the flash to a fake drive, the simulator's 200 ms
log checked. Task 43's `test/hw/rp2350/probe.sh` flashes the same example
through a probe and reads its frame log over the probe's CDC port
(GPIO4 to the probe's UART RX), and `gdb.sh` breaks at a line of it.

### 14.6 What waits for the board

The board's run: the strip looked at and `test/hw/rp2350/ws2812.log`
recorded, checked and committed (and the Pico's, `-P rp2040`, if wanted).
Until then the gate stands on the size, the simulator's VCD evidence on
both parts, and the simulator's ten-minute log; `tested_on` stays empty
and `mote size --driver ws2812` says the driver is untested.

## 15. Self-tests over USB alone

A Pico 2 (or a Pico) on one USB cable, with no serial adapter, no probe
and nothing wired, can still say whether a program did what it should:
Mote has no USB stack, so a running program cannot talk to the host, but
it can **reboot into the boot ROM's USB boot** (BOOTSEL) and the host
sees the drive come back. A self-test checks itself on the part and
reports by when, and whether, the drive returns:

- **pass**: every check holds, and the program reboots into BOOTSEL at a
  time after its start that the test states (`selftest.pass(&c, at)`:
  the full executor's 1 µs count, the TIMER, from main's start, about
  64 ms after reset on the RP2350, the crystal's start-up, §15.4, and
  1.1 ms on the RP2040). Where a test measures time, its time is the
  measurement: the host compares it with its own clock;
- **fail**: check n does not hold; the LED on GPIO25 blinks n times
  (150 ms on, 300 ms off), then 1.5 s dark, over and over, until 20 + n s
  after the start, when the program reboots into BOOTSEL itself, so the
  host reads the failed check from the time. 15 blinks: the boot ROM has
  no reboot function (`hal.power.bootsel()` returned), and the blinking
  goes on until someone holds BOOTSEL and plugs the board in again;
- **stopped**: the program hangs, faults or traps after check n held
  (n = 0: before check 1). On the RP2350 the watchdog brings it back
  8 + n s after the start: `selftest.start()` arms the boot ROM's reboot
  into BOOTSEL for 8 s ahead and each check that holds with a new number
  arms it again for its own time, counted from the start (§15.1), so the
  last check that held is in the time whatever the program does after.
  The RP2040's boot ROM has no delayed reboot: there a stopped test stays
  in the program, as before.

### 15.1 The reboot: `hal.power.bootsel()`

`hal.power.bootsel()` (docs/exec.md §13.2) is the manifest's hook
`rom_bootsel()` (docs/manifest.md §20.3), written with hal.cpu's boot
ROM built-ins `rom_u16` and `rom_call` (docs/thumb.md §6.14), so no part
is named in src/:

| part | the function | how it is found | how it is called |
|---|---|---|---|
| RP2040 | `reset_usb_boot` (`'U' 'B'`, datasheet §2.8.3.1.5) | `rom_table_lookup(table, code)`, the halfword at 0x18, with the function table, the halfword at 0x14 | `(0, 0)`: no activity pin, both interfaces (the drive and PICOBOOT); it reboots through the watchdog and does not return |
| RP2350 | `reboot` (`'R' 'B'`, datasheet §5.4.8.24) | `rom_table_lookup(code, mask)`, the halfword at 0x16, for the Arm Secure entry (0x0004, `SWD.flags`) | `(0x0102, 10, 0, 0)`: BOOTSEL (2) with NO_RETURN_ON_SUCCESS (0x100) after 10 ms (the pico-sdk's `rom_reset_usb_boot_extra`), no activity pin, both interfaces; the TICKS block's WATCHDOG generator is started first (1 µs from clk_ref), which counts the delay |

Either returns only when the ROM's table has no such function (or the
RP2350's reboot refused its arguments).

**Armed ahead** (`hal.power.bootsel_after(ms)`, docs/exec.md §13.2): the
RP2350's `reboot` without NO_RETURN_ON_SUCCESS, `(0x0002, ms, 0, 0)`,
arms the watchdog and returns; the reboot comes ms later whatever the
program does, and a second call arms it again. LOAD has 24 bits of 1 µs
ticks, so the furthest is 16.777 s ahead, which bounds what a hang can
tell: checks up to 8 (8 + 8 s). While it is armed the watchdog's boot
vector is in its scratch registers, and the boot ROM honours that on any
reset but power-on (datasheet §5.2.4): a trap's reset would boot into
BOOTSEL at once, at a time that says nothing. So selftest has a `#[trap]`
hook that sleeps (the trap handler calls it before its reset, interrupts
masked), and the watchdog brings the part back at the time of the last
check that held; a test that means to reset by a trap (`guard`) calls
`selftest.expect_trap()` first, which disarms it (`bootsel_cancel()`: the
watchdog stopped, the vector cleared) and lets the hook return. A fault
without a handler of its own is the HardFault's `b .` (docs/thumb.md §4),
which the watchdog ends just the same. `fail(n)` disarms it too, blinks,
and calls `bootsel()` itself at 20 + n s. The simulator has no boot ROM's
code; its stand-in (docs/sim_rp2.md §2.3) has the well-known pointers, a
table with these two functions and a lookup, and ends the run at the
reboot (`stop      bootsel`, `bootsel   the boot ROM's reboot(0x102, 10,
0x0, 0x0) at T (…)`), which a script expects with `expect stop bootsel`
and `expect bootsel after T1 before T2` (docs/sim_cm.md §9.1).

### 15.2 The tests (`test/hw/selftest/`)

Each is a project for `--target rp2350` (the RP2040 too unless said)
whose `[deps]` name the package `selftest` (`test/hw/selftest/lib`: `start`,
`us`, `pass`, `fail`, `check`), with its checks numbered in its
`src/main.mt`; `tests.txt` is the table of names, times and parts the
host script and `run.sh` read:

| test | checks | reboot |
|---|---|---|
| `baseline` | nothing: the host's measure of a reboot's cost | at once |
| `timer` | a counted 200 ms delay (clk_sys, the PLL) reads 200 000 µs ± 0.1 % on the TIMER (clk_ref, the crystal); ten 100 ms alarm waits, each within 100 µs, asleep in WFI | 6 s, the host's check of the crystal and the TIMER |
| `exec` | the full executor: two producers on a Channel of four (send and try_send), 80 values in order and their sum, `with_timeout` timing out after 20 ms and not timing out, `join` of 5 ms and 8 ms ending after 8 | 3 s |
| `prio` | a `#[executor(priority = high)]` task's twenty 1 ms waits end within 100 µs of their deadlines while main spins in thread mode | 4 s |
| `cores` | core 1 launched by its core block with an executor of its own; 100 words both ways on the SIO FIFOs (Spsc), awaited asleep, answered `w * w + 3`; 50 frames on a ring Spsc in shared SRAM | 5 s |
| `pio` | a PIO program drives GPIO2 and reads it back bit by bit (an `inout` pin: the pad's input and the synchroniser), every byte 0..255; the SIO's GPIO_IN sees the pin too | 2 s |
| `dma` | a 64-word copy by DMA; UART0 in loopback fed by one channel (TX DREQ) and emptied by another (RX DREQ), 100 bytes back the same, the completion interrupt within 50 ms, 8.68 ms ± about 10 % | 3 s |
| `uart` | UART0 (the PL011) in loopback (`CR.LBE`): 64 bytes one at a time and a burst of 16 back the same, no error in `RSR`, the burst's 1385 µs within 1350..1500 | 2 s |
| `fpu` (RP2350) | f32 results compared with `==` to their literals (one bit pattern each), infinity, NaN, saturating conversions; a sum computed while a high-priority task computes its own every 100 µs (lazy stacking), both exact | 4 s |
| `atomic` | Atomics' add, or and swap from main and from a preempting high-priority task: no update lost (ldrex/strex on the RP2350, masking on the RP2040) | 3 s |
| `lang` | data stacks, a generational pool, variable-mode enums, `return e from f` | 2 s |
| `ram` | a `#[ram]` function's result, and its cycles (SysTick on the processor clock) within 10 % of mote timing's 12 013 | 3 s |
| `accel` | the accelerated traits as the part resolves them (docs/accel.md §9): sha256.hash on FIPS 180-4's four examples and against the software on 201 lengths (the RP2350's SHA-256 block), crc32.of's check value 0xCBF43926 (the DMA sniffer), 64 words of rng.next with every bit both 1 and 0 (the RP2350's TRNG), AES-128 on FIPS 197 C.1 | 3 s |
| `guard` (RP2350) | `[security] mpu = "guard"` (docs/security.md §8): core 0's stack overflowed by a lying `#[recursive]` bound on the first boot, caught by its guard (MSPLIM, the trap word, the reset through the manifest's `system_reset`, docs/manifest.md §20.4); the second boot finds code 4, kind 3, row 0 in the boot record; check 4: a first boot that finds the watchdog's SCRATCH1 marked by the dive (the trap word lost in the reset) fails rather than dive again | 2 s after the second start |
| `bootrom` (RP2350) | what the boot ROM leaves for the image, read first thing (docs/sim_rp2.md §2.3, §14.2): CPACR's CP7, the TRNG and SHA-256 out of reset, the TRNG's source stopped, SAMPLE_CNT1 0, its checks bypassed, RNG_ISR EHR_VALID alone | 2 s |
| `fpu_rom`, `fpu_arith`, `fpu_conv`, `fpu_prio` (RP2350) | `fpu` in parts: one product and the ROM's reboot; checks 1–2; check 3; f32 in main under a high-priority task without f32 | 2, 2, 2, 3 s |
| `accel_sha`, `accel_crc`, `accel_trng` | `accel` in parts: its checks 1–2 (SHA-256), 3 (the sniffer), 4 (the TRNG) | 3, 2, 2 s |
| `hang` (RP2350) | checks 1 and 2, then sleeps for ever | stopped after check 2: 10 s |
| `trap` (RP2350) | check 1, then an index out of bounds (the hook sleeps) | stopped after check 1: 9 s |
| `rcp` (RP2350) | the old fpu fault on purpose: checks 1 and 2, then CP7 cleared from CPACR; `pass`'s reboot takes the NOCP UsageFault, whose handler traps | stopped after check 2: 10 s |
| `fail` | fails check 3 on purpose | check 3 failed: blinks 3, then 23 s |

Each `NAME/NAME.run.sim` expects the reboot in a 70 ms window from its time
(the RP2350's programs start 64 ms after reset, §15.4; guard's, which
starts twice, 140 ms; `fail.run.sim` also the blinks' count); they are golden cases of the
suite on the RP2350, and `run.sh` runs them on the RP2040. In
`tests.txt` a pass's time is its seconds, a test that stops after check
N on purpose is `hN`, one whose check N fails on purpose `fN`.

**What a board said** (Mote main at a1699cd, a Pico 2, 2026-11-18): every
test passed but `fpu` and `accel`, which did not come back and left the
LED dark. `fpu`: every check held, and the reboot into BOOTSEL faulted —
the startup's store of 0x00F00000 into CPACR had cleared CP7, which the
boot ROM leaves on and its `reboot` uses (docs/thumb.md §3), so the NOCP
UsageFault ended in the HardFault's `b .`. `accel`: the TRNG, which the
boot ROM leaves out of reset with its source stopped, so the engine,
which started it only when RESETS held it, waited for ever on its second
sample (docs/accel.md §4.2). The simulator now starts the part as the
boot ROM leaves it and faults that reboot (docs/sim_rp2.md §2.3, §3,
§14.2), so both goldens failed as the board did before the fixes.

The second board run (the fixes in, 2026-11-18): `fpu` and `accel`
passed; `guard` did not come back, and the run stopped there, so the
tests planned after it (then `bootrom` and the parts above) were not run
— the script now names those (`selftest: not run: …`), and `guard` comes
after them in `tests.txt`. `guard`'s trap reset the part by AIRCR's
SYSRESETREQ, which on the RP2350 resets only the core (datasheet
§3.7.5): the boot ROM and the startup ran again on a system the first
boot had configured, and that boot did not finish. The trap now resets
the whole system by the watchdog (`system_reset`, docs/manifest.md
§20.4), and the simulator's SYSRESETREQ resets the core alone (`warm`,
docs/sim_rp2.md §3), where the old `guard` stopped too, at its second
start's launch of core 1.

### 15.3 The host: `test/hw/selftest.sh`

    test/hw/selftest.sh                  # the Pico 2: every test but fail
    test/hw/selftest.sh -f               # and fail, last
    test/hw/selftest.sh -P rp2040 timer dma

waits for the drive (30 s, `MOTE_SELFTEST_WAIT`), then for each test
runs `mote flash` by copy (which returns when the drive has gone: the
boot ROM took the image and started it) and times the drive's return
with `test/hw/selftest_wait.c` (built with cc: a 20 ms poll of
`DRIVE/INFO_UF2.TXT`, also `DRIVE 1`..`DRIVE 3` where macOS mounts a
volume whose old mount point lingers; milliseconds by
`CLOCK_MONOTONIC`). The baseline runs first: its time is what the copy's
end, the boot ROM's reboot, the program's 1 ms, the ROM's 10 ms delay,
USB enumeration and the host's mount cost, and it is taken off every
other test's time, which must then be the table's ± the tolerance (`-t`,
1.0 s: the mount's jitter). A time within half a second of 8 + n s is
read as a stop after check n, one within half a second of 20 + n s as a
failed check n. One line per test: `pass: X s after its start (expected
Y ± Z s)`; `FAIL: back after X s: stopped after check n (it hung, faulted
or trapped), expected Y ± Z s`; `FAIL: back after X s: check n failed
(GPIO25 blinked n), expected …`; `FAIL: took X s, expected Y ± Z s`
(read as neither; the run goes on after each); `FAIL: no reboot within T
s` (T: the baseline plus 20 + 15 + 10 s, the latest a test comes back;
the run stops, the board being stuck in that test until BOOTSEL: a hang
on the RP2040; `selftest: not run: …` names the tests it did not reach,
and the run fails); `skipped: not for the PART`. The tests that stop on
purpose (`hN`, `fN`) run only with `-f`, after the others, and pass when
they come back as their entry says: `pass: back after X s: stopped after
check 2, as it should`. `MOTE_SELFTEST_TABLE` names another table of the
same tests (`run.sh` gives one that expects `hang` and `fail` to pass, to
see them read).

A run on a board appends its lines, with a header (date, `mote
--version`), to `test/hw/PART/selftest.board.log`; nothing else writes
it. `--dry-run` puts a fake drive in a temporary directory and a fake
board behind it: the board takes each whole UF2 file copied there, runs
it on the simulator (`mote sim FILE.uf2 --target PART`), takes the drive
away and brings it back 0.2 s plus the simulated reboot time divided by
`-x` (5) later, or never; the expected times and the tolerance are
divided likewise (so `run.sh` runs the tests that stop on purpose with
`-x 2`: half a second between two codes is a quarter of a second
scaled), the simulator runs each image up to 40 s, and nothing is logged
unless `-l` names a log.

### 15.4 What the simulator does not show

**The crystal's start-up** (2026-11-18, a Pico 2): `clock_init` hung about
half the time with `XOSC_STARTUP.delay` 0x2f, the pico-sdk's old 1 ms, and
passed 6 times in 6 with 0xbc0 (× 64) and 10 in 10 with 0x3fff; the RISC-V
blink runs at 1 Hz with × 64 (the Arm images had passed by timing luck).
× 6, the pico-sdk's default, was not tried on that board.
`STATUS_STABLE` is the delay's timer, not the crystal's, and the
datasheet's 1 ms (§8.2.4) is too short for this board's crystal. The
RP2350's manifest now waits 64 ms, the pico-sdk's
`PICO_XOSC_STARTUP_DELAY_MULTIPLIER` 64 of the board headers of
slow-starting crystals (its own default is 6, and `pico2.h` sets none), so
every RP2350 program starts about 64 ms after reset (the self-tests'
windows are 70 ms wide, guard's 140). The simulator states the crystal's
start-up as 3 ms (`settle`, docs/sim_rp2.md §4) and refuses a shorter
delay. The RP2040 keeps 1 ms until a Pico shows the same (its manifest
says why). With the manifest's 64 ms (2026-11-19, the same Pico 2) the
self-tests passed 21 in 21 and the four of `-f` came back at their times
(`test/hw/rp2350/selftest.board.log`), and the RISC-V blink blinked at
1 Hz (`test/hw/rp2350-riscv/blink.board.log`).

The stand-in and the models take these on trust; a board that does not
come back, or blinks, is diagnosed against them:

- the ROM ABI: the RP2350's lookup at 0x16 with `(code, mask)` and the
  Arm Secure flag 0x0004 (the pico-sdk 2.x's `BOOTROM_TABLE_LOOKUP_OFFSET`
  with two-byte well-known pointers, the A2 boot ROM and later); the
  RP2040's at 0x18 with `(table, code)` and the table at 0x14; that the
  ROM's halfwords already carry the Thumb bit (it is or'ed in anyway);
  `reboot`'s flags (BOOTSEL 2, NO_RETURN_ON_SUCCESS 0x100) and p0/p1 0,
  and its asynchronous form's watchdog and boot vector as the ROM's
  source writes them (§15.1; a first board run of `hang`, `trap` and
  `rcp` confirms them);
  that it may be called from code running in flash (the pico-sdk keeps
  its caller in SRAM) and needs the WATCHDOG tick for its delay; that the
  ROM's own stack use fits main's stack (mote stack counts a `blx` as
  36 bytes);
- the pads: the RP2350's pads start isolated (`ISO`), cleared by
  hal.gpio and the PIO engine's load for the pins they use; GPIO2's pad
  input enabled for the PIO read-back;
- the PL011's loopback: what TXD drives while `LBE` is set is not
  modelled beyond the frame (the simulator drives the TX pin as without
  it); RX DMA with the FIFO level and timeout interrupts;
- clocks to peripherals: clk_peri for the UART, clk_sys for the PIO and
  the DMA; the blocks out of RESETS (each HAL releases what it uses);
- the M33's and the M0+'s cycles from SRAM (`ram`'s check allows 10 %),
  the FPU's lazy stacking against the real core;
- the host's side: macOS's mount latency and its jitter, and the volume
  name it mounts the drive under.

## 16. A Mote library in a C program (Phase 3, task 55)

`test/hw/export.sh` is the board step of docs/export.md §8: the Mote CRC
of `test/export/crc.mt`, built with `mote build --lib`, linked into the
C program `test/export/c/blink.c` by arm-none-eabi-gcc with its startup
`start.S` and linker script `PART.ld` (on the RP2040 Mote's own second
stage in front, `c/rp2040/boot2.bin`; on the RP2350 the IMAGE_DEF block
after the vector table), made a UF2 file of the part's family (the
script writes it, 256 bytes a block from 0x10000000) and copied to the
BOOTSEL drive by `mote flash`. What the board shows: GPIO25 (the LED)
blinks three times slowly when every value the C program read from the
library is right (once when one is not), then fast for ever: the C
program's `mote_trap`, reached through the library's checked division
by zero. A person's yes goes to `test/hw/PART/export.board.log`.

`--dry-run` builds the same file (with the committed objects and `mote
link` when there is no cross compiler), reads its block table back
with `mote flash --dry-run`, and runs it on the simulator with
`test/export/c/PART/blink.sim`'s expectations; `test/export/run.sh`
runs it for both parts. The plan names the Longan Nano (a GD32VF103,
RV32): no manifest of that part exists and the RV32 backend is a
follow-up (docs/phase3.md §2.2, docs/export.md §7), so the board step is
the Picos', and still to be run.

## 17. The Pico 2 in RISC-V mode (Phase 3 tasks 49 and 50)

The same board and programs on the RP2350's Hazard3 cores: the RISC-V
core section of the RP2350's manifest (docs/manifest.md §24.10, `--target
rp2350-riscv` or `[target] arch = "riscv"`), the RV32 backend
(docs/rv32.md, with IMAGE_DEF after the startup, core blocks and
Hazard3's hints), the UF2 family 0xE48BFF5A (docs/flash.md §9), and the
simulator's two Hazard3 cores booted through the IMAGE_DEF
(docs/sim_rp2.md §2.2).

**The programs**: `test/hw/rp2350-riscv/blink` (test/hw/rp2350/blink's
program, its mote.toml with `arch = "riscv"`; its golden is the dry run
of `mote flash`: the bar, the UF2 block table with the RISC-V family,
the copy to `test/flash/rp2350drive`; `blink.run.sim` runs it through the
boot ROM's IMAGE_DEF start with the Arm build's windows), `test/hw/echo`,
`test/exec/full/three/three.mt` and the gate,
`std/drivers/ws2812/examples/two_cores.mt`, unchanged.

**The scripts**: the Phase 2 ones take the part `rp2350-riscv` beside
`rp2350` and `rp2040`, one line of their part list each, and nothing else
changed: `test/hw/pico.sh [--dry-run] rp2350-riscv` (its sizes against
the `rv_` lines of `bench/gates.txt`), `test/hw/echo.sh -P rp2350-riscv`,
`test/hw/ws2812.sh -P rp2350-riscv`, `test/hw/check_ws2812.sh -P
rp2350-riscv`; `test/hw/rp2350-riscv/blink.sh` is test/hw/rp2350/blink.sh
for the project, appending to `test/hw/rp2350-riscv/blink.board.log`.
Their dry runs are in the suite: `test/hw_pico.sh` runs `pico.sh --dry-run
rp2350-riscv` (blink by copy to a fake drive, the echo flashed and
checked against `echo_host fake` on a pseudo-terminal, the gate's frame
log from the simulator through `check_ws2812.sh`), `test/uf2.sh` runs
`blink.sh -y` on a fake RP2350 drive and boots its UF2 file in the
simulator.

**What `test/rp2350_riscv/run.sh` measures** (in the suite): test/rp2040's
programs with their scripts on the Hazard3 cores; the four gate
programs' flash against the `rv_` lines, locked in
`test/rp2350_riscv/sizes.txt`; the gate as a UF2 file booted on two
Hazard3 cores (the echo, frame 0 decoded and every time in the WS2812
windows, the frame log, `vcd.awk`'s summary locked in
`test/hw/rp2350-riscv/ws2812.vcd.txt`, 200 ms of `--log` through
`check_ws2812.sh`), and with an executor on core 1 (its interrupts on its
own Xh3irq, asleep at least 90 %); the three tasks profiled and the idle
test asleep above 99 %; the same programs on the CH32V003-shaped `rv32e`
(sizes only, each run in the simulator; the two-core gate refused there).
`bench/size.sh` puts the numbers in `bench/sizes.md`'s RISC-V and RV32E
columns, with a line a row on why RISC-V is larger.

**The budgets** (the concept's RP2350 column): blink 400, echo 900, three
3072 and the gate 4096 are met on the Hazard3 cores (the `rv_` lines of
`bench/gates.txt`, each the measured size: the echo's 824). The backend's
size work that task 50 did to get here — the io store chain as one
indexed store, the trap entry stacking only what its handlers write and
testing few sources one by one, constant SRAM addresses at their uses, t2
kept across block starts and one-block loops, a byte's or/and as one AMO
— is docs/rv32.md §4, §6.2, §6.4, §6.5, §6.9; what brought the echo from
1004 bytes under 900 — gp as the statics' base, a copy of a static's
address made at its uses, a byte's swap of 0 at a constant address as one
AMO of a constant, the trap entry without a1 when it tests sources one by
one, an `andi` of a value already narrower left out, and the scratch
registers renamed into the compressed set where a function leaves a0–a5
free — is docs/rv32.md §4, §5, §6.1, §6.2, §6.5, §6.12.

**Open, a board away**: `test/hw/rp2350-riscv/blink.sh` (blink by copy on
a Pico 2), `test/hw/pico.sh -w PORT rp2350-riscv` (the echo log and the
ten-minute frame log), whose logs go under `test/hw/rp2350-riscv/`. As
docs/phase3.md §3 says, run them on the Arm cores first. The simulator's
part of each is in the suite; no board log is committed.
