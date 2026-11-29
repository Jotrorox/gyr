# test/hw — the programs that run on real parts

docs/hw.md is the spec: what the Digispark's micronucleus bootloader does
to an image and leaves behind, what the toolchain does about it, the
simulator's model of it, and why the checkers expect what they expect.
Everything here that needs no board runs in the suite (`test/hw.sh`,
`test/hw_pico.sh`, the goldens beside each program); what needs the board is below, as commands.

## The Digispark (`attiny85/`)

An ATtiny85 at 16.5 MHz behind micronucleus 1.6 (USB 16d0:0753), the LED
on PB1, USB on PB3/PB4, RESET on PB5; PB0 and PB2 are free. Each program
is a project (`gyr.toml`: the part, the clock, `[flash] programmer =
"micronucleus"`, `bootloader = 0x1780`); `gyr flash DIR` builds it,
writes `NAME.hex` and `NAME.fmt` into the current directory and runs
avrdude, which waits up to a minute for the bootloader. The bootloader
listens only for about 5 s after a reset, so **unplug the board, start the
command, and plug it in when avrdude waits** (a program that restarts,
like the probe, also brings it back every ~66 s).

| program | proves | needs |
|---|---|---|
| `blink/` | blink at ≤ 120 B (32 B): the LED on 500 ms, off 500 ms | the board |
| `probe/` | the program's own timer against the host's clock, through USB alone: 60 s per run | the board |
| `accept/` | the acceptance program at ≤ 220 B / ≤ 8 B (218 B, 5 B): heartbeat on PB1, debounced button PB0, relay PB2 | a button from PB0 to GND |
| `heartbeat/` | the same, every toggle logged (772 B, over the gate: docs/hw.md §6) | a button from PB0 to GND, a USB-serial adapter |
| `wdt/` | a watchdog reset hangs micronucleus 1.6 (docs/hw.md §5) | the board, a replug after it |
| `std/drivers/sht40/examples/log_temp.gyr` | the SHT40 driver over the USI: plausible temperatures every 2 s (docs/drivers.md §5) | an SHT40 breakout, a USB-serial adapter |
| `std/drivers/aht20/examples/log_temp.gyr` | the same with the AHT20 driver, on an AHT20 + BMP280 breakout (docs/drivers.md §8) | that breakout, a USB-serial adapter |

### 1. The probe: run time through USB

    build/gyr flash test/hw/attiny85/probe -o "$TMPDIR/probe.hex"
    test/hw/usb_period.sh -r test/hw/attiny85/probe.board.events | tee test/hw/attiny85/probe.board.log

The probe holds D− low while it runs (the host sees the board unplugged),
blinks the LED at 1 Hz for 60 s by its own timer, then jumps into the
bootloader, which comes back on the bus as 16d0:0753 for about 5 s and starts
it again. `usb_period.sh` waits for the first disappearance, times three
absences (about 3.5 minutes), and passes when each lies within about 59.25 ..
64.25 s: 60 s ± 2 % for the RC oscillator, plus 0.5 to 3 s from the jump
to the device listed again (docs/hw.md §6). It exits 0 or 1 and prints
every edge. Commit its output as `attiny85/probe.board.log` and the
transitions `-r` recorded as `attiny85/probe.board.events`, which
`test/hw.sh` checks again with `usb_period.sh -f` on every run of the
suite. Measured on 2026-11-05: absences of 60.862, 61.071 and 60.834 s,
the bootloader on the bus 4.91–5.00 s (docs/hw.md §8).

### 2. The heartbeat and the button: ten minutes of log

Wire a button from PB0 to GND, and a USB-serial adapter's RX to PB2 and
its GND to GND (5 V logic, as the Digispark; 115 200 baud 8N1). Then

    build/gyr flash test/hw/attiny85/heartbeat --monitor --port /dev/cu.usbserial-XXXX --until 10min \
        > test/hw/attiny85/heartbeat.board.log
    test/hw/check_heartbeat.sh test/hw/attiny85/heartbeat.board.log

and press the button ten times during the ten minutes. (`--until` counts
from when the monitor opens the port, after avrdude; to log longer, use
`--until 11min`.) The checker measures the period between heartbeat
records (expected 0.500457 s ± 2 %), needs at least 600 s of them, and
needs exactly ten `button PB0 toggle` records numbered 1 to 10. Without
the adapter the program still runs (the LED toggles every 0.5 s) but
nothing can be measured. `attiny85/heartbeat.sim.log` is the simulator's
run of the same ten minutes (its first line says so); it is not a board
log. Measured on 2026-11-10 (`attiny85/heartbeat.board.log`): 652.9 s,
period 0.501081 s (+0.125 %), ten presses, ten toggles; the checker
passes (docs/hw.md §8). The board was already flashed, so the run was
the monitor alone (`build/gyr flash --monitor heartbeat.fmt --port …`, the
board plugged in after it started).

The plain acceptance program (`accept/`, the size gate) needs only the
button: the relay on PB2 (an LED with a resistor to GND shows it)
toggles once per press, the board's LED every 0.5 s.

### 3. log_temp: the SHT40 driver, the third hardware program

Wire an SHT40 breakout to the Digispark: its VIN to 5V and GND to GND
(the sensor itself is a 1.08–3.6 V part: use a breakout with a regulator
and level shifting that takes 5 V, such as Adafruit's SHT40 board, or
run the Digispark at 3.3 V), SDA to P0 (PB0) and SCL to P2 (PB2), the
USI's pins, with the pull-ups the breakout has. The log goes out on P1 (PB1, the
LED's pin: it flickers with each record) at 115 200 baud 8N1: a
USB-serial adapter's RX (5 V tolerant) to P1 and its GND to GND. Then

    build/gyr flash std/drivers/sht40/examples/log_temp.gyr --monitor --port /dev/cu.usbserial-XXXX \
        --until 2min > test/hw/attiny85/log_temp.board.log
    test/hw/check_temp.sh test/hw/attiny85/log_temp.board.log

(the board's settings are `std/drivers/sht40/examples/gyr.toml`; plug
the board in when avrdude waits). The monitor prints
`log_temp: SHT40 at 0x44 on SDA PB0, SCL PB2`, then `reading N: T C`
every 2.01 s. The checker needs at least ten readings, every one a
temperature between 5 and 45 °C (`-l`, `-h` for another room), no
`does not answer` or `CRC error` record, and the period 2.010 s ± 2 %
(docs/drivers.md §5). When it passes, commit the log and add
`"attiny85"` to `[hardware] tested_on` (and `"digispark"` to `boards`)
in `std/drivers/sht40/gyr.toml`: the driver then has its hardware test
(doc.pdf: without one it belongs in drivers/contrib/). Without the
sensor every reading logs `reading N: the SHT40 does not answer`.
`attiny85/log_temp.sim.log` is the simulator's run of ten readings (its
first line says so); it is not a board log.

### 3b. log_temp on an AHT20 + BMP280 breakout

Without an SHT40, the AHT20 driver runs the same program on the common
AHT20 + BMP280 breakouts (one I2C bus: the AHT20 at 0x38, the BMP280 at
0x76 or 0x77, which is left alone). It proves the USI's I2C, a driver
package and the log on the board; it does not test the SHT40 driver
(docs/drivers.md §8). Wiring, the same pins as the SHT40's:

| breakout | Digispark |
|---|---|
| VIN (or VCC) | 5V |
| GND | GND |
| SDA | P0 (PB0) |
| SCL | P2 (PB2) |

and the adapter's RX to P1 (PB1), its GND to GND, at 5 V. Check the
breakout first: the BMP280 is a 3.6 V part. Most of these boards carry a
3.3 V regulator (a small three-pin part, often marked 662K) and take 5 V
on VIN; their pull-ups go to 3.3 V, which the ATtiny85 at 5 V reads as
high (0.6 × VCC = 3.0 V, a 0.3 V margin), and the USI only pulls the
lines low, so nothing drives 5 V into the sensors. A board without a
regulator must not get 5 V: give it 3.3 V from elsewhere, with its GND
to the Digispark's. Then

    build/gyr flash std/drivers/aht20/examples/log_temp.gyr --monitor --port /dev/cu.usbserial-XXXX \
        --until 2min | tee test/hw/attiny85/log_temp_aht20.board.log
    test/hw/check_temp.sh -p 2.082 test/hw/attiny85/log_temp_aht20.board.log

The monitor prints `log_temp: AHT20 at 0x38 on SDA PB0, SCL PB2`, then
`reading N: T C` every 2.082 s (2 s and the sensor's 80 ms; one that
finishes sooner shortens it). A `does not answer` record is the wiring
or the pull-ups; `stays busy`, a sensor that never finishes. When the
check passes, commit the log and add `"attiny85"` to `[hardware]
tested_on` (and `"digispark"` to `boards`) in
`std/drivers/aht20/gyr.toml`. `attiny85/log_temp_aht20.sim.log` is the
simulator's run of ten readings; it is not a board log.

### 4. Blink

    build/gyr flash test/hw/attiny85/blink

About 6 s after the board is plugged in (the bootloader), the LED blinks:
on 500 ms, off 500 ms (1.000 000 5 s at 16.5 MHz; ± 2 % on the RC
oscillator).

### 5. Optional: the watchdog reset

    build/gyr flash test/hw/attiny85/wdt

The LED is on for 1 s after the bootloader's ~6 s, then goes off, and
the board stays off the bus (`ioreg -p IOUSB -l | grep -c 5840` on macOS
finds no 16d0) until it is unplugged: micronucleus 1.6 cannot stop the
watchdog after a watchdog reset. Plug it in again to flash something else
(a power-on clears the watchdog's flag; the bootloader then listens as
usual).

## Logs

A board's logs go here as `<part>/<program>.board.log`, exactly as the
monitor or `usb_period.sh` printed them, with the checker that passes
them; a simulator's log is `<program>.sim.log` and says so in its first
line. None is a board log until a board wrote it.

## The Uno (`atmega328p/`)

An Arduino Uno: an ATmega328P with a 16 MHz crystal, the LED on PB5
(D13), its USB-serial bridge on PD0/PD1 (D0/D1), and its own bootloader,
optiboot, which speaks STK500v1 at 115200 baud on that port. Each
program is a project (`[flash] programmer = "arduino"`, docs/flash.md
§3): `gyr flash DIR --port PORT` opens the port (which resets the Uno
through DTR), waits 50 ms and writes the image through optiboot,
verifying every page. No replug: the reset is the open. The port is
`/dev/cu.usbmodem…` on macOS, `/dev/ttyACM0` on Linux (or `GYR_PORT`).

| program | proves | needs |
|---|---|---|
| `blink/` | blink on a second part (26 B): the LED on 500 ms, off 500 ms | the Uno |
| `accept/` | the acceptance program on a second part (326 B, 5 B: docs/hw.md §10 says why over 220 B) | a button from D8 to GND; an LED with a resistor on D9 shows the relay |
| `heartbeat/` | every toggle logged on D1, through the Uno's own USB-serial port | a button from D8 to GND |

### 1. Blink

    build/gyr flash test/hw/atmega328p/blink --port /dev/cu.usbmodemXXXX

The LED on D13 blinks: on 500 ms, off 500 ms (1.000 000 5 s; the crystal
is far within any tolerance here).

### 2. The heartbeat and the button: ten minutes of log

Wire a button from D8 to GND. Then

    build/gyr flash test/hw/atmega328p/heartbeat --port /dev/cu.usbmodemXXXX \
        --monitor --until 11min > test/hw/atmega328p/heartbeat.board.log
    test/hw/check_heartbeat.sh -P atmega328p test/hw/atmega328p/heartbeat.board.log

and press the button ten times during the ten minutes. The log comes on
the same port at 38400 baud (USART0 on D1; the image's record names it,
so `--monitor` needs no `--baud`). Opening the port for the monitor
resets the Uno again, so the program starts once more after the flash:
the log begins at that start. The checker expects the Uno's period,
0.500736 s (489 ticks of 1.024 ms) ± 2 %, at least 600 s of heartbeat and
exactly ten `button PB0 toggle` records. `atmega328p/heartbeat.sim.log` is
the simulator's run of the same ten minutes (its first line says so); it
is not a board log.

### 3. The acceptance program

    build/gyr flash test/hw/atmega328p/accept --port /dev/cu.usbmodemXXXX

The LED on D13 toggles every 0.5 s; each press of the button on D8
toggles D9 once.

Without a programmer of its own, `gyr flash` needs the Uno's optiboot;
`[flash] programmer = "stk500v1"` (an Arduino running ArduinoISP at 19200
baud, wired to the Uno's ICSP header) writes it too, erasing optiboot.

## The Pico (`rp2040/`)

A Raspberry Pi Pico: an RP2040 with a 12 MHz crystal and a W25Q16JV
flash, the LED on GPIO25. It has no programmer to speak to: held in
BOOTSEL, its boot ROM shows a USB drive named `RPI-RP2`, and `gyr flash`
copies the UF2 file to it (docs/flash.md §9), the second stage for its
flash in front of the image (docs/thumb.md §2). The drive is found under
`/Volumes/` (macOS), `/media/USER/` or `/run/media/USER/` (Linux), or
named with `--drive PATH` / `GYR_DRIVE`; `gyr flash` checks its
`INFO_UF2.TXT` (`Board-ID: RPI-RP2`), copies, and waits for the drive to
go when the boot ROM reboots into the program.

| program | proves | needs |
|---|---|---|
| `blink/` | blink lands on a real Pico by copy (Phase 2 task 26): the LED on 500 ms, off 500 ms | the Pico, a USB cable |
| `../echo/` (`--target rp2040`) | the UART echo with its ring buffer, checked byte for byte with timestamps over a serial port (Phase 2 task 29) | the Pico, a 3.3 V USB-serial adapter or a Debug Probe's UART, three wires |

### 1. Blink by copy

Hold the BOOTSEL button while plugging the Pico in (the drive `RPI-RP2`
appears; on Linux let the desktop mount it, or `udisksctl mount -b
/dev/sdX1`). Then

    test/hw/rp2040/blink.sh

builds `test/hw/rp2040/blink`, copies `blink.uf2` to the drive, waits for
the drive to go, and asks whether the green LED beside the USB socket
blinks on 500 ms, off 500 ms; a yes appends the image's bar, its block
table and the observation to `test/hw/rp2040/blink.board.log`. The same
by hand: `build/gyr flash test/hw/rp2040/blink` (or `--drive
/media/$USER/RPI-RP2`). The first boot of a fresh flash takes ~10 ms
longer: the second stage sets the flash's quad-enable bit once
(`test/sim/rp2/boot2.sim` shows the same in the simulator).

### 2. The UART echo

As the Pico 2's (below), with `rp2040` for the part: `test/hw/pico.sh
rp2040` does blink and the echo in order, or `test/hw/echo.sh -P rp2040
-p PORT` the echo alone. The log is `test/hw/rp2040/echo.board.log`.

## The Pico 2 (`rp2350/`)

A Raspberry Pi Pico 2: an RP2350 (two Cortex-M33 cores, ARMv8-M Main
with the single-precision FPU) with a 12 MHz crystal and 4 MB of flash,
the LED on GPIO25. As with the Pico, `gyr flash` copies the UF2 file to
the boot ROM's drive, here named `RP2350` (`Board-ID: RP2350` in its
`INFO_UF2.TXT`; UF2 family 0xe48bff59). There is no second stage: the
RP2350's boot ROM scans the first 4 KB of flash for the IMAGE_DEF block
gyr puts right after the vector table and enters the image through it
(docs/thumb.md §2.1). An RP2040 image copied to it is refused, naming
both parts.

**The crystal needs 64 ms to start.** With the pico-sdk's old 1 ms
(`XOSC_STARTUP.delay` 0x2f) the startup's `clock_init` hung about half
the time on this Pico 2, somewhere around PLL_SYS's bring-up and the
switch of clk_sys (from SRAM too: not the flash, not an interrupt); the
image had booted, so nothing showed but a dark LED (the RISC-V blink
never blinked; the Arm images passed by luck of timing). 0xbc0 (× 64)
passed 6 times in 6 and 0x3fff 10 in 10, and the manifest now waits 64 ms
(docs/hw.md §15.4), so every program starts about 64 ms after reset. A
board that hangs at random before main, with the LED dark and no fault,
is the sign of a crystal that has not started yet.

| program | proves | needs |
|---|---|---|
| `blink/` | blink lands on a real Pico 2 by copy (Phase 2 task 27): the LED on 500 ms, off 500 ms | the Pico 2, a USB cable |
| `../echo/` | the UART echo with its ring buffer, 864 bytes of the gate's 900 (the full executor), checked byte for byte with timestamps over a serial port (Phase 2 task 29) | the Pico 2, a 3.3 V USB-serial adapter or a Debug Probe's UART, three wires |
| `std/drivers/ws2812/examples/two_cores.gyr` | the Phase 2 gate (task 42): WS2812 on two cores, 2944 bytes of the 4 KB line, ten minutes of frame log checked by `check_ws2812.sh` (§5) | the Pico 2, a strip of 16 WS2812B LEDs, a 3.3 V USB-serial adapter, 330 Ω, 1000 µF |

### 1. Blink by copy

Hold the BOOTSEL button while plugging the Pico 2 in (the drive `RP2350`
appears). Then

    test/hw/rp2350/blink.sh

builds `test/hw/rp2350/blink`, copies `blink.uf2` to the drive, waits
for the drive to go, and asks whether the green LED blinks on 500 ms,
off 500 ms; a yes appends the image's bar, its block table and the
observation to `test/hw/rp2350/blink.board.log`. The same by hand:
`build/gyr flash test/hw/rp2350/blink` (or `--drive /media/$USER/RP2350`).
`test/uf2.sh` runs the script against a fake drive; until it has been
run on a board, the log does not exist and nothing claims the blink.

### 2. gdb at a source line, through a debug probe

Phase 2 task 45's Done line asks for gdb stopping at a source line of the
ws2812 example on a breakpoint set by file and line. `test/debug.sh`
does it against `gyr sim --gdb` (docs/debug.md §9); on the board it
needs a gdb server for the probe: gyr's own (`gyr debug --gdb`, task 43;
step 4 of §3 below), or OpenOCD, which `gdb.sh` drives, with a Raspberry Pi Debug Probe (or a
second Pico running debugprobe) wired to the Pico 2's SWD pins (SWCLK,
GND, SWDIO):

    openocd -f interface/cmsis-dap.cfg -f target/rp2350.cfg -c "adapter speed 5000"
    test/hw/rp2350/gdb.sh                 # -p rp2040 for a Pico, -t HOST:PORT for another server

builds the gate, the ws2812 example (`std/drivers/ws2812/examples/
two_cores.gyr`: `GATE` and `LINE` in the script), loads it through gdb,
breaks at `two_cores.gyr:58` (core 0's animate task) by name, continues,
and checks that gdb reports the core stopped at the address `gyr debug
--dump --line` gives for that line; a pass appends gdb's transcript to
`test/hw/rp2350/gdb.board.log`. `gyr debug
std/drivers/ws2812/examples/two_cores.gyr --connect localhost:3333` is the
same session, interactive. Until it has
been run on a board, the log does not exist and nothing claims it.

### 3. The UART echo

`test/hw/echo` (docs/hw.md §13) echoes UART0 at 115200 baud 8N1 through a
16-byte ring: RX on GP1, TX on GP0. Wire it to a 3.3 V serial adapter
(never 5 V):

| Pico 2 (or Pico) | adapter |
|---|---|
| GP0, pin 1 (UART0 TX) | RX |
| GP1, pin 2 (UART0 RX) | TX |
| GND, pin 3 | GND |

A Raspberry Pi Debug Probe's UART cable (orange TX, yellow RX, black
GND) works the same way, and its CDC bridge is the port: `/dev/ttyACM0`
on Linux, `/dev/cu.usbmodem…` on macOS (`ls /dev/cu.*`); an FTDI or
CP2102 adapter is `/dev/ttyUSB0` or `/dev/cu.usbserial-…`. On Linux the
user needs the `dialout` (or `uucp`) group for the port. Then, holding
BOOTSEL while plugging the board in,

    GYR_PORT=/dev/ttyACM0 test/hw/echo.sh -P rp2350

builds `test/hw/echo_host` with cc, flashes `test/hw/echo` by copy,
sends the known byte sequence (1369 bytes in nine parts: single bytes,
"Gyr!\n", the ring's 16 bytes, 64 bytes, all 256 byte values, 1024 bytes
whose pace is measured, a last byte; 20 ms between parts), timestamps
the echo, writes `test/hw/rp2350/echo.board.log` and checks it with
`test/hw/check_echo.sh`: every byte back in order and equal, each within
50 ms of its place on the line, and the 1024 bytes at the line's pace
within 5 ms. `-n` skips the flash when the echo is on the board already.
It takes about two seconds. A failing log is kept: compare it with
`test/hw/rp2350/echo.sim.log`; a difference from the simulator is a
simulator bug (docs/hw.md §13.7).

### 4. Through a debug probe: flash, verify, the wrong part, the CDC monitor, gdb

Phase 2 task 43's Done line: "flash and verify of the ws2812 example
through a debugprobe on Linux, asserted by reading the image back and
comparing; a wrong-part signature refused; --monitor printing frame logs
from the board over CDC". `test/dap.sh` does all of it against a fake
probe and part (docs/flash.md §10.9); on the board:

    test/hw/rp2350/probe.sh               # -p rp2040 for a Pico, -P /dev/hidrawN, -s 12 for steps 1 and 2

**Wiring.** A Raspberry Pi Debug Probe (or a Pico running debugprobe) to
the Pico 2: its SWD cable to the Pico 2's three-pin debug header (SWCLK,
GND, SWDIO); for step 3 its UART cable's RX to the Pico 2's GPIO4 (UART1
TX, the gate's frame log at 115200 baud) and GND. The Pico 2 powered from
its own USB.

**Probe firmware: CMSIS-DAP v1 (HID).** gyr speaks CMSIS-DAP over HID
reports on `/dev/hidraw*` (open, read, write: libc only). Current
debugprobe releases speak CMSIS-DAP v2 (bulk endpoints) by default, which
needs libusb and which gyr does not speak in Phase 2; gyr recognises
such a probe and says so (`… speaks CMSIS-DAP v2 over bulk endpoints
only …`). Load a debugprobe build that keeps the CMSIS-DAP v1 HID
interface (older picoprobe releases have only that one; debugprobe's
build options keep it), then check: `ls /sys/class/hidraw/` lists a node
whose `device/uevent` has `HID_NAME=… (CMSIS-DAP)`. `GYR_DAP_TRACE=1`
prints a line per command.

**Permissions.** The hidraw node is root's by default. A udev rule gives
it (and the probe's ttyACM) to the plugdev group:

    # /etc/udev/rules.d/60-gyr-probe.rules
    SUBSYSTEM=="hidraw", ATTRS{idVendor}=="2e8a", ATTRS{idProduct}=="000c", MODE="0660", GROUP="plugdev"
    SUBSYSTEM=="tty", ATTRS{idVendor}=="2e8a", ATTRS{idProduct}=="000c", MODE="0660", GROUP="plugdev"

then `sudo udevadm control --reload-rules && sudo udevadm trigger`, and
your user in `plugdev` (a picoprobe build may have another product ID:
`lsusb`).

**The steps** (each prints what you should see; a pass appends the output
to `test/hw/rp2350/probe.board.log`):

1. `gyr flash std/drivers/ws2812/examples/two_cores.gyr --programmer cmsis-dap`:
   the probe and the part named, reset and halted at the reset vector,
   the boot ROM's functions found, the sectors that differ erased and
   programmed, `verified N bytes … by reading them back`, reset and run;
   then the same again, which reads every sector back first and must find
   `0 differ from the image` — the image read back from the board's flash
   and compared, independently of the first run's verify.
2. The gate built for the RP2040, flashed to the Pico 2: `the probe finds
   the rp2350 (DPIDR …, TARGETID …), but the image is for the rp2040
   (…); nothing was written`, exit 1.
3. Flash, then `--monitor --until 30s` with no `--port`: the probe's own
   CDC port is found through sysfs (docs/flash.md §11.1); a frame log
   every 16 ms, at least 1500 in 30 s.
4. `gyr debug --gdb 0` in front of the probe and gdb (gdb-multiarch):
   `break two_cores.gyr:58`, `continue`, and gdb reports the line's
   address from the ELF file's line table. Interactive: `gyr debug
   std/drivers/ws2812/examples/two_cores.gyr` finds the probe and starts
   the same server itself.

Until it has been run on a board, `probe.board.log` does not exist and
nothing claims these steps. They check what could not be checked here:
the RP2350's SWD identity and boot ROM table as its manifest states them
(docs/flash.md §10.5 lists the assumptions).

### 5. The Phase 2 gate: WS2812 on two cores, ten minutes of frame log

Phase 2 task 42's Done line: the ws2812 driver's two-core example,
`std/drivers/ws2812/examples/two_cores.gyr` (docs/hw.md §14), on the
Pico 2: core 1 drives 16 LEDs from the `Spsc` core 0's animate task fills,
core 0's console task echoes UART0, and core 1 logs each frame it wrote;
the log of ten minutes checked by `test/hw/check_ws2812.sh` and committed
as `test/hw/rp2350/ws2812.log`. The same example runs on a Pico (`-P
rp2040`).

**What is needed.** A strip (or ring) of 16 WS2812B LEDs ("NeoPixels";
WS2812, WS2813 and SK6812 take the same timing), a 330 Ω resistor, a
1000 µF capacitor, a 3.3 V USB-serial adapter or the Debug Probe's UART
cable, wires.

**Wiring.**

| Pico 2 (or Pico) | to |
|---|---|
| GPIO16, pin 21 | the strip's DIN, through 330 Ω close to the strip |
| VBUS, pin 40 (5 V from USB) | the strip's 5 V, with 1000 µF across 5 V and GND at the strip |
| GND, pin 38 | the strip's GND |
| GPIO4, pin 6 (UART1 TX: the frame log, 115200 baud) | the adapter's RX |
| GND, pin 8 | the adapter's GND |
| GPIO0 / GPIO1, pins 1 / 2 (UART0: the console's echo) | optional: a second adapter, as for `echo.sh` |

*Levels.* The strip runs at 5 V and wants a high of at least 0.7 × VDD
= 3.5 V on DIN; the Pico 2's 3.3 V is below that, and works with most
strips over a short wire but not by the datasheet. A 74AHCT125 (or
74HCT245) between GPIO16 and DIN, powered at 5 V, makes it correct; so
does feeding the strip from VBUS through a diode (about 4.3 V, so 3.0 V
suffices), at the cost of a little brightness.

*Power.* A WS2812B draws up to 60 mA at full white; the rainbow lights
each LED at about a third of that: 16 LEDs take some 320 mA, which VBUS
gives from a USB port. A longer strip, or white, needs its own 5 V supply
(GND common with the Pico's). Never power the strip from the 3V3 pin.

**The run.** Holding BOOTSEL while plugging the board in,

    GYR_PORT=/dev/ttyUSB0 test/hw/ws2812.sh          # -P rp2040 for a Pico, -d through a probe

builds the example (2944 bytes on the RP2350: `gyr size` prints a line
per core), flashes it, says what the strip shows — a rainbow turning once
round the colour wheel in about 1.4 s — records the frame log for ten
minutes (`gyr flash --monitor two_cores.fmt --port PORT --until 610s`)
into `test/hw/rp2350/ws2812.log` and checks it: every frame number once
and in order, the frame period between 16 ms and 16.040 ms widened by 200
ppm, no stall, ten minutes (docs/hw.md §14.3). Look at the strip while it
records: a pixel stuck, flickering or white is a fault the log cannot
show. A pass says to commit the log and to add `"rp2350"` to `[hardware]
tested_on` in `std/drivers/ws2812/gyr.toml`; `test/drivers/ws2812/run.sh`
checks the log from then on. The simulator's ten minutes are
`test/hw/rp2350/ws2812.sim.log` (compare a failing board log with it: a
difference is a simulator bug).

## The ESP32-C3 SuperMini (`esp32c3/`)

Phase 3, tasks 57 and 58 (docs/esp.md §11). Nothing is wired: the board's
USB-C socket is the chip's USB-Serial-JTAG port, which shows up as
`/dev/ttyACM*` (Linux) or `/dev/cu.usbmodem*` (macOS) and through which
`gyr flash` resets the chip into its ROM loader, with no button and no
DTR/RTS circuit. If the reset sequence does not bring the loader up,
hold BOOT (GPIO9) while plugging the board in.

### 1. Blink through the ROM loader

    test/hw/esp32c3/blink.sh [-p PORT]

flashes `test/hw/esp32c3/blink`: Espressif's second-stage bootloader
(`vendor/esp32c3/bootloader.bin`, a declared blob whose hash is in the
project's `gyr.lock`) at 0x0, the partition table at 0x8000, and at
0x10000 a blink for the LED on GPIO8 assembled by hand
(`blink/blink.S`, `assemble.sh`), since Gyr has no backend for the part
yet. Each image is verified by the ROM's MD5 of the flash; the board is
then reset. A yes to "does the LED blink" is appended to
`esp32c3/blink.board.log`.

**Not run on a board yet.** `blink.sh --dry-run` runs the same command
against the fake ROM loader (`test_esp --serve`), which `test/esp.sh`
does in the suite; what a board would add is the evidence that the reset
sequences, the watchdog writes, the bootloader blob and the blink image
do on silicon what the sources of docs/esp.md §0 say. `--monitor` from a
board waits for a Gyr program for the part (task 56).

### 2. The web-server gate: 64 connections for ten minutes

    GYR_WIFI_SSID=… GYR_WIFI_PSK=… test/hw/esp32c3/http.sh [-p PORT]

Phase 3, task 64 (docs/wifi.md §9). Wire an SHT40 to SDA GPIO5, SCL
GPIO6, 3V3 and GND; have a WPA2-PSK access point the host also reaches
(the host and the board on one network, the host able to open 64 TCP
connections to the board). The script copies `esp32c3/web/` with the
network's name and passphrase in its `wifi/` (they never go into the
tree), flashes it, reads the console until the server logs `up
A.B.C.D`, runs the test client (`esp32c3/http_host.c`, built with `cc`)
for ten minutes against that address and writes `esp32c3/http.log`,
which `check_http.sh` checks. Commit the log.

**Not run on a board yet**: no board was attached. `http.sh --dry-run`
(in the suite) runs the same server on the C3's simulator on its network
device with 64 connections from `test/net/netclient.c -H`, and the
client against its own stand-in, each log checked by `check_http.sh`.

## Self-tests over USB alone (`selftest.sh`)

A Pico 2 (or a Pico, `-P rp2040`) on its USB cable and nothing else: no
serial adapter, no probe, nothing wired. Each program of
`test/hw/selftest/` checks itself on the part (the timer and the clocks,
the full and the priority executors, both cores, PIO, DMA, the UART in
loopback, the FPU, atomics, the language, SRAM code, the accelerators,
the guards, what the boot ROM leaves; docs/hw.md §15.2) and reports by
rebooting into BOOTSEL a known time after its start. A test that does
not pass comes back too, at a time that says how far it got: a failed
check n blinks n on GPIO25 (n short blinks, 1.5 s dark, again) and
reboots itself 20 + n s after its start; on the Pico 2 a hang, a fault or
a trap after check n held is brought back by the watchdog 8 + n s after
the start. Hold BOOTSEL while plugging the board in (the drive `RP2350`
appears), then

    test/hw/selftest.sh              # every test, the baseline first
    test/hw/selftest.sh -f           # and the ones that stop on purpose, last
    test/hw/selftest.sh timer dma    # some of them (the baseline always runs)
    test/hw/selftest.sh bootrom fpu_rom fpu_arith fpu_conv fpu_prio fpu accel_sha accel_crc accel_trng accel

prints one line per test (`pass: 6.014 s after its start (expected 6 ± 1
s)`, `FAIL: back after 12.003 s: stopped after check 4 (it hung, faulted
or trapped), …`, `FAIL: back after 24.010 s: check 4 failed (GPIO25
blinked 4), …`, `FAIL: took …`, `FAIL: no reboot within …`) and appends
them to `test/hw/rp2350/selftest.board.log` (`test/hw/rp2040/…` with `-P
rp2040`). The baseline reboots at once: its time is the copy's, USB's and
the mount's, taken off every other test's. The checks are numbered in
each test's `src/main.gyr`. The run goes on after a test that comes back
in any of these ways, and stops only at one that does not come back at
all (on the Pico, whose boot ROM cannot reboot later, a hang; on either,
15 blinks: the boot ROM had no reboot function), and the last line before
the summary names the tests it did not reach (`selftest: not run: …`):
the board is then in that test; hold BOOTSEL and plug it in again before
the next run. With
`-f` the tests that stop on purpose run last (`hang`, `trap`, `rcp`: back
after 10, 9 and 10 s; `fail`: 3 blinks, back after 23 s) and pass when
they come back as they should. `-t` sets the tolerance (1.0 s); `-d` the
drive's mount point. Commit the log after a run on a board;
`test/hw/selftest/run.sh` runs the whole loop against a fake drive and
the simulator (`selftest.sh --dry-run`), so nothing claims a board's pass
until the log exists.

## The Picos' gate in one go (`pico.sh`)

    test/hw/pico.sh rp2350          # the Pico 2; rp2040 for the Pico
    test/hw/pico.sh -p /dev/cu.usbmodem1102 -w /dev/cu.usbserial-1 rp2040

runs every step of the gate for one board, in order: the sizes (`gyr
size`, against the lines of `bench/gates.txt` on the RP2350), blink by
copy (`blink.sh`: hold BOOTSEL, look at the LED, answer), the echo
(`echo.sh`: hold BOOTSEL again, wire it as above, press Enter), with `-w
PORT` the WS2812 gate (`ws2812.sh`, §5: the frame log from PORT), and says
which logs to commit. `test/hw/pico.sh --dry-run rp2350` does the same
without a board (a fake drive, a fake board on a pseudo-terminal, the logs
thrown away); the suite runs it (`test/hw_pico.sh`).

Then commit both boards' logs:

    git add test/hw/rp2040/blink.board.log test/hw/rp2040/echo.board.log \
            test/hw/rp2350/blink.board.log test/hw/rp2350/echo.board.log

`test/hw_pico.sh` checks each `echo.board.log` with `check_echo.sh` from
then on. The simulator's logs of the same sequence are
`test/hw/rp2040/echo.sim.log` and `test/hw/rp2350/echo.sim.log`
(regenerated and compared by the suite; `UPDATE=1` rewrites them).
