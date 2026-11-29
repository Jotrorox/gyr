# Drivers — the package layout, hal.usi, the SHT40, AHT20 and ws2812 drivers, `gyr size --driver`, log_temp

This file is the spec of task 22's second part, the first driver: what a
driver package is and how `use` reaches it (`find_module_named` in
`src/module.c`, `ct_package_load` in `src/comptime_io.c`), the ATtiny85's
I2C master over its USI (`std/hal/usi/usi.gyr`, and the claim check in
`src/manifest.c`), the SHT40 driver (`std/drivers/sht40`), `gyr size
--driver` (`size_driver` in `src/driver.c`, with the backend's byte
attribution, docs/avr.md §11), and log_temp, the third hardware program,
with its checker (`test/hw/check_temp.sh`); and the AHT20 driver
(`std/drivers/aht20`, §8), log_temp's stand-in on a board with an AHT20 +
BMP280 breakout and no SHT40; and the ws2812 driver (`std/drivers/ws2812`,
§9, Phase 2 task 42) with its two-core example, the Phase 2 gate, whose
procedure and evidence are docs/hw.md §14. The simulator's USI, I2C bus,
SHT40 and AHT20 models are docs/sim.md §8.7–§8.10, its WS2812 decoder
§9.10. The code follows this file;
when they disagree, the code is wrong or this file is changed first, in
the same commit.

The plan (task 22): "The first driver is SHT40 over the ATtiny85's USI in
I2C mode: drivers/sht40/ with gyr.toml (tier = 0, requires =
["hal.I2cBus"], a size budget), src/sht40.gyr, tests/sim.gyr against the
mock, and examples/log_temp.gyr, which also becomes the third hardware
program. Done: gyr test passes in CI for the compiler's own std/ tests
and the SHT40 driver; … gyr size --driver sht40 is under its budget;
log_temp on the real board prints plausible temperatures through
--monitor." doc.pdf: the std tree's `drivers/<name>/{gyr.toml,
src/<name>.gyr, tests/sim.gyr, examples/}`; "A driver is written against
hal.traits, never against a part or a host"; "Every driver declares its
tier, its size budgets and at least one part it was tested on. A driver
with no hardware test lands in drivers/contrib/ and is marked so"; "use
drivers.x resolves to the stdlib copy"; a driver's gyr.toml with
`[package]`, `[size]` ("CI fails if a build exceeds these; `gyr size
--driver ssd1306`") and `[hardware] tested_on`; the tier table's "I2C
sensor read, deferred log over UART: ≤ 1.2 KB" on the ATtiny85; and the
beacon's `use sht40`, `sht40.new(&mut bus)`, `await
sensor.read_celsius()?` (a `q<8,8>`) and `sht40.Error`.

## 1. Packages

A **package** is a directory with a `gyr.toml` and a `src/` directory:
the standard library's drivers are packages, at `std/drivers/NAME`
(doc.pdf's `drivers/` at the stdlib root; in this tree the stdlib root is
`std/`).

```
std/drivers/sht40/
  gyr.toml          [package], [size], [hardware] (and [build] for its tests)
  src/sht40.gyr       the module
  tests/sim.gyr       gyr test, against std.test.MockI2c
  examples/          programs that use it: log_temp.gyr, and the board's gyr.toml
```

**Resolution.** Where the resolver looks for a module (the project, then
`std/`, then `std/drivers/`, and `std/` again for `use std.x`), a
candidate directory that holds a `gyr.toml` and a `src/` directory is
the module of its `src/`: `use sht40` (found in `std/drivers/`) and
`use drivers.sht40` (doc.pdf: "use drivers.x resolves to the stdlib
copy", found in `std/`) both reach `std/drivers/sht40/src`, one module
(modules are kept by their canonical directory). A project's own
package of the same name comes first, as any module of the project does;
a `[deps]` entry of that name comes before the standard library's copy
(doc.pdf's shadowing, docs/deps.md §3), and may not share its name with a
module of the project. A directory without a
`gyr.toml` is a module of its own `.gyr` files, as before
(`test/resolve/stdlib/drivers/sht40`).

The package's `gyr.toml` is also the project file of what is built
inside it that has no nearer one: `gyr test std/drivers/sht40` reads its
`[build]` (`mono_budget`). An example directory may hold a `gyr.toml` of
its own for the board it runs on: `std/drivers/sht40/examples/gyr.toml`
is a Digispark's (`[target] device = "attiny85"`, `clock = "16.5MHz"`,
`[flash] programmer = "micronucleus"`, docs/hw.md §1).

**The package keys** (`ct_package_load`; other tables are the project's
and skipped there):

| table | key | what |
|---|---|---|
| `[package]` | `name`, `version` | strings |
| | `tier` | 0, 1, 2 or 3 (doc.pdf's tiers) |
| | `requires` | strings: `"hal.I2cBus"`, alternatives `"hal.I2cBus \| hal.SpiBus"`, capabilities `"ram >= 1.2 KB"`, `"programs"`; checked with `tier` against the target's capability set, the manifest's `CAPS` (docs/deps.md §7) |
| | `features` | strings (read, not used in Phase 1) |
| `[size]` | `PART` | the budget on that part: `"500 B"`, `"1.5 KB"` (K = 1024 bytes) |
| | `ram` | the budget of the driver's statics in RAM |
| `[hardware]` | `tested_on`, `boards` | the parts and boards it ran on |
| `[examples]` | `NAME` | the parts `gyr size --driver` builds `examples/NAME.gyr` (or `examples/NAME/`) for (§4) |

Lists are on one line. A key the table does not have, a value of the
wrong kind or a size that is not one is an error at its line
(`test/drivers/bad.gyr`).

**Untested drivers.** doc.pdf puts a driver with no hardware test in
`drivers/contrib/`. The plan names `drivers/sht40/`, and the SHT40
driver has not run on a board here (no SHT40 is connected), so it stays
at the plan's path with `tested_on = []`, and the tools say what doc.pdf's
rule says: `gyr size --driver` prints `hardware  untested: [hardware]
tested_on is empty (doc.pdf: a driver with no hardware test belongs in
drivers/contrib/ until a board run is listed)`. A board run of log_temp
checked by `test/hw/check_temp.sh` (§5) adds `"attiny85"` to `tested_on`
and `"digispark"` to `boards`; `gyr doc`, which would mark it in the
documentation, is not in Phase 1.

## 2. hal.usi: the ATtiny85's I2C master

`std/hal/usi/usi.gyr` (doc.pdf: `hal/devices/attiny85` holds "gpio, usi,
timers for this part, implementing hal.traits"; as `hal.usart` is the
ATmega328P's USART, a module of its own naming its part's registers):

| item | what |
|---|---|
| `affine struct I2c` | the bus; it owns its two pins for the whole program |
| `const RATE: Frequency = 100.khz()` | standard mode, the one rate of Phase 1 |
| `#[claim(sda, scl)] i2c(sda: Pin, scl: Pin) -> I2c` | `usi.i2c(PB0, PB2)`: both lines let go (high), the USI in two-wire mode (`USICR` 0x2A: `usiwm` 2, the shift register on SCL's rising edge, the counter on `usitc`), both pins open-drain outputs, `USIDR` all ones |
| `async write(b, addr, data)`, `read(b, addr, buf)`, `write_read(b, addr, data, buf)` | `hal.traits.I2cBus`: one transaction each, `Err(I2cError.Nack)` when the address or a byte written is not acknowledged |

The call claims both pins (`#[claim(a, b)]`, docs/manifest.md §7), and
the manifest pass checks them against the manifest's `USI` table: SDA
then SCL, PB0 and PB2 on the ATtiny85 (`the USI's SDA is PB0 on the
attiny85`). doc.pdf's `hw.i2c0.configure(100.khz(), sda = GPIO6, scl =
GPIO7)` is written in the tree's style of constructors
(`uart.soft_tx(PB2, baud = 9600)`): Phase 1 has no `hw` object of
peripherals and one rate, so `usi.i2c(PB0, PB2)`, or by name
`usi.i2c(sda = PB0, scl = PB2)`.

**A transaction** is the datasheet's master (Atmel AVR310, as the
simulator models the USI, docs/sim.md §8.7):

- *start*: SCL let go and waited for, then SCL's output turned off,
  half a period, SDA low, half a period, SCL low (output on), SDA back to
  `USIDR`'s bit 7. SCL is an input while SDA falls because the USI's
  start detector holds SCL low while its output is on, which would cut
  the start's hold time to nothing;
- *a byte*: `USIDR` = the byte, then the counter run from 0 to its
  overflow (sixteen `usitc` strobes, each half a period after the last,
  the rising ones after SCL is seen high), then SDA an input and two more
  edges for the acknowledge, which `USIDR`'s bit 0 holds; a byte read is
  the same with SDA an input, then `USIDR` = 0x00 (acknowledged) or 0xFF
  (the last byte: not acknowledged) for the ninth clock;
- *stop*: SDA low, half a period, SCL let go and waited for, half a
  period, SDA let go, and half a period of bus-free time.

`write` is a start, the address with the write bit and the bytes until
one is not acknowledged, and a stop; `read` a start, the address with the
read bit, the bytes and a stop; `write_read` the write without its stop,
a repeated start and the read. A wait for SCL (a device stretching the
clock) reads the pin at most 255 times; a line nothing pulls up reads
low, and the transaction then goes on rather than hang (and fails on its
acknowledge or its CRC).

**Timing.** Every phase waits half the period at `RATE`, 5 µs, as
`5.us().spin()`: an exact counted loop of the configured clock (5 cycles
at 1 MHz, 83 at 16.5 MHz; docs/avr.md §6.8). That is at least every
standard-mode minimum (`t_LOW` 4.7 µs, `t_HIGH`, `t_HD;STA`, `t_SU;STO`
4.0 µs, `t_SU;STA`, `t_BUF` 4.7 µs, `t_SU;DAT` 250 ns), and the code
between the waits only lengthens the phases, so the bus is correct at
any clock: the simulator's bus checks every edge (docs/sim.md §8.8) and
measures, with no violation, SCL at most 27.7 kHz at the factory 1 MHz
(high 26 µs, low 10 µs; `test/sim/i2c/bus.run.sim`) and 85.9 kHz at the
Digispark's 16.5 MHz (high 6.30 µs, low 5.33 µs;
`test/hw/attiny85/log_temp/log_temp.run.sim`). The lines need pull-up
resistors (an SHT40 breakout has them): in two-wire mode the part's own
pull-ups are off.

**Never suspends.** The three methods complete before they return, so
`.block()` on them and `await` of them are plain calls (docs/async.md
§10, which this task extended to results returned through sret, as
`Result` is). Interrupts stay on: one that lands inside a transaction
only lengthens a phase.

## 3. The SHT40 driver

`std/drivers/sht40/src/sht40.gyr`, written against `hal.traits` only
(`use hal.traits.{I2cBus, I2cError}`), so on a Linux host it runs unchanged
over `hal.linux.i2c` (docs/hal_linux.md §4; tested against i2c-stub, the
Raspberry Pi's run deferred, §7):

| item | what |
|---|---|
| `const ADDR: u8 = 0x44` | the SHT40-AD1B's address |
| `enum Error { Nack, Crc }` | the sensor did not acknowledge the command (it is not there) or did not finish within `TRIES` reads; a word's CRC was wrong |
| `struct Dev<B: I2cBus> { bus: &mut B }` | the sensor on its bus, which it borrows |
| `struct Reading { celsius: q<8,8>, humidity: q<8,8> }` | both values of one measurement |
| `new(bus: &mut B) -> Dev<B>` | doc.pdf's `sht40.new(&mut bus)` |
| `async read_celsius(d) -> Result<q<8,8>, Error>` | doc.pdf's `await sensor.read_celsius()?` |
| `async read_humidity(d) -> Result<q<8,8>, Error>`, `async read(d) -> Result<Reading, Error>` | the humidity, and both |
| `crc8(a: u8, b: u8) -> u8` | the sensor's CRC-8 of a word |

doc.pdf writes the type `sht40.Dev`; Phase 1's types name their generic
arguments (no `dyn`), so it is `sht40.Dev<B>`, and `var sensor =
sht40.new(&mut bus)` infers it.

**A reading** is one measurement at high repeatability: the write of the
command 0xFD, then reads of six bytes until the sensor acknowledges one
(Sensirion, "Datasheet SHT4x": it measures for up to 8.3 ms and does not
acknowledge a read header meanwhile), at most `TRIES` = 255 reads, each a
start, nine clocks and a stop, at least 100 µs at 100 kHz: 25 ms or more,
three times the 8.3 ms. So the driver needs nothing but the bus — no
timer, no delay — and runs on any `I2cBus`. On a Tier 0 bus every
transaction completes at once, so the task that reads holds the
processor for the measurement (about 51 reads at 16.5 MHz); interrupts
stay on. Each word is checked against its CRC-8 (polynomial 0x31, initial
value 0xFF: `crc8(0xBE, 0xEF)` is 0x92), then converted:

- temperature, −45 + 175 × S / 65535 °C, as the `q<8,8>` `(175 × S + 128)
  >> 8 − 11520` (256ths of a degree; dividing by 65536 instead of 65535
  is off by less than 1/256 °C, far below the sensor's ±0.2 °C); above
  127.996 °C, the most a `q<8,8>` holds, it reads 127.996;
- humidity, −6 + 125 × S / 65535 %, as `(125 × S + 128) >> 8 − 1536`,
  held to 0 .. 100 % as the datasheet says.

**Tests** (`tests/sim.gyr`, under `gyr test`, docs/tools.md §2, against
`std.test.MockI2c` with scripts of the sensor's bytes for 23.5 °C and 45
%RH, and −10.25 °C and 80 %RH): `reads_celsius`, `reads_humidity`,
`reads_both`, `waits_while_measuring` (two NACKed reads before the
data), `crc_error` (`Err(Crc)`), `no_sensor` (the command NACKed:
`Err(Nack)`), `crc_check_value` (the datasheet's 0x92). They run in CI
with the standard library's (`gyr test std`, the suite's
`gyr_test:std`). The tests instantiate the driver once per script length,
so its gyr.toml raises `[build] mono_budget` to 512 for them.

## 4. `gyr size --driver`

    gyr size --driver NAME|DIR [FILE.gyr…] [--target PART] [--std DIR]

NAME is a package in the standard library's `drivers/`; a DIR (a path,
or a directory in the current one) is a package anywhere. For each part
of its `[size]` table (only `--target`'s, when given) it builds each of
the package's `examples/*.gyr` and each project directory in `examples/`
(one with a `gyr.toml` of its own: a board, `examples/uno/`) (or each
FILE given instead), as `gyr size --target PART` would — with the AVR
backend or, for a Cortex-M part, the Thumb backend (`thumb_bytes_of_files`,
the same attribution, a prologue's instructions their function's) — and
measures **the driver's bytes**: the flash of
the image whose source is the driver's module, `src/`. Each machine
instruction counts for the source file of the IR instruction it was
selected for, wherever the middle end copied it (the driver's functions
are mostly copied into their callers: `read_celsius`, called once, is in
log_temp's `main`), a function's prologue and epilogue for its
function's file, and each flash static for its declaration's (docs/avr.md
§11). Not counted: the bus the example passes (`hal.usi`), the
program's own code, and the backend's runtime and helpers the driver's
code calls (`__mul4`: shared, and not the driver's source). RAM is the
driver's statics in RAM (`[size] ram`). The largest over the examples is
compared with the budget. Some examples build only on some parts (one
with a core block needs a part with two cores; one names a part's pins),
so the package's `[examples]` table lists the parts an example is
built for (`two_cores = ["rp2040", "rp2350"]`, a list of strings per
example, by its name without `.gyr`); an example it does not list is built
for every part of `[size]`:

```
driver    sht40 0.1.0, tier 0, requires hal.I2cBus
hardware  untested: [hardware] tested_on is empty (doc.pdf: a driver with no hardware test belongs in drivers/contrib/ until a board run is listed)
attiny85  log_temp.gyr: the driver's code 308 bytes, 0 bytes of RAM (the image 1190 bytes)
attiny85  under budget: 308 of 600 bytes
```

Over budget is an error at the budget's line in gyr.toml (`the tiny
driver has 26 bytes on the attiny85, more than its budget of 10`,
`test/drivers/over.gyr`), and the command exits 1; 2 for a bad command
line or no package. It also checks doc.pdf's rule for drivers: each
`use` of the driver's module that reaches into the HAL must be
`hal.traits` (`a driver is written against hal.traits, never against a
part or a host (doc.pdf): it uses hal.timer`, `test/drivers/leaky.gyr`), or
`hal.device`, the types every manifest is written in and no part's facts
(the ws2812 driver's `Pin`, which it claims).
That each `hal.X` that `requires` names is a trait of `hal.traits` is
checked for every program that loads the package, with the rest of
`requires` (docs/deps.md §7). The suite runs `gyr size --driver sht40`
(`size_driver:sht40` in `test/run.sh`, so every CI job of the suite).

**The SHT40's budget**, `attiny85 = "600 B"`. doc.pdf's tier table gives
the whole of an "I2C sensor read, deferred log over UART" on the ATtiny85
1.2 KB; of log_temp's 1190 bytes, the bus (hal.usi) is about 500, the
logger and its soft UART about 90, the startup and the program's own code
the rest. The driver measured 308 bytes in log_temp, which reads the
temperature only, and 554 bytes with everything it offers used (`read`:
both words, both CRCs, both conversions; `test/drivers/sht40.gyr`). The
budget holds the larger with a little room, half the tier line.

## 5. log_temp, the third hardware program

`std/drivers/sht40/examples/log_temp.gyr`: on a Digispark, reads the
SHT40 every two seconds and logs each temperature through std.fmt:

```
log_temp: SHT40 at 0x44 on SDA PB0, SCL PB2
reading 1: 21.500 C
reading 2: 21.500 C
```

(`reading N: T C`, T the `q<8,8>` as std.fmt prints it, docs/fmt.md §6;
a failed reading logs `reading N: the SHT40 does not answer` or
`reading N: CRC error` at level `warn`).

**The pins.** The Digispark's free pins are PB0 and PB2 (PB1 is the LED,
PB3/PB4 USB, PB5 reset), and they are the USI's SDA and SCL, so the log
cannot go out on either. It goes out on **PB1**, the LED's pin (P1), at
115 200 baud (143 cycles a bit at 16.5 MHz, docs/fmt.md §2): a USB-serial
adapter's RX listens there, and the LED flickers with each record. The
board is the Digispark (examples/gyr.toml), not a bare ATtiny85, so the
same command flashes it as the other hardware programs.

**The period.** `timer.delay(2.s())` is exactly 33 000 000 cycles of the
configured clock; then the reading (the command, the reads while the
sensor measures, the six bytes) and the record: 2.009942 s in the
simulator, whose SHT40 measures for the datasheet's maximum 8.3 ms. A
real sensor measures for 6.9 ms typically, so a board's period is a
millisecond or two shorter, and the RC oscillator moves it by up to 2 %
(docs/hw.md §6). `check_temp.sh` expects 2.010 s ± 2 %.

**In the simulator** (no hardware): `test/hw/attiny85/log_temp/
log_temp.run.sim` (a golden case) runs log_temp behind the micronucleus
model against the simulator's SHT40, which reads 21.5 °C and then
−10.25 °C: the program starts at 5.911 s, and the log decoded from PB1
prints `reading 1: 21.500 C` … `reading 4: -10.250 C`; the bus report
shows 85.9 kHz and no timing violation. `test/hw.sh` runs ten readings
(`log_temp/ten_readings.script`: 21.5, 22.25, 23 °C) with `gyr sim
--log`, compares the log with the committed `test/hw/attiny85/
log_temp.sim.log` (simulator output: its first line says so) and passes
it through the checker; then the checker's refusals.

**`test/hw/check_temp.sh [-p PERIOD] [-t PCT] [-n READINGS] [-l LOW] [-h
HIGH] LOG`** (POSIX sh and awk) reads a log in the monitor's format
(docs/flash.md §6), the board's or the simulator's, and checks that the
temperatures are plausible:

- at least `-n` (10) readings, numbered up by one (a lost record is
  reported; a number that goes back is a restart and fails);
- no failed reading (a `does not answer` or `CRC error` record fails,
  naming the first);
- every temperature within `-l` .. `-h` (5 .. 45 °C: the room the board
  sits in);
- the period, (t_last − t_first) / (N_last − N_first), within `-t` (2) %
  of `-p` (2.010 s).

It prints what it measured and exits 0, 1 (a check failed) or 2 (usage).

**On the board** (not done here: no SHT40 and no USB-serial adapter are
connected; the commands are in `test/hw/README.md`): wire an SHT40
breakout that takes 5 V (the bare sensor is a 1.08–3.6 V part; a breakout
with a regulator and level shifting, or the Digispark run at 3.3 V) to
5V, GND, SDA to P0 and SCL to P2, with the breakout's pull-ups, and an
adapter's RX (5 V tolerant) to P1 and its GND to GND; then

    build/gyr flash std/drivers/sht40/examples/log_temp.gyr --monitor --port /dev/cu.usbserial-XXXX \
        --until 2min > test/hw/attiny85/log_temp.board.log
    test/hw/check_temp.sh test/hw/attiny85/log_temp.board.log

(plug the board in when avrdude waits, docs/hw.md §6). The plan's last
Done item, "log_temp on the real board prints plausible temperatures
through --monitor", is that log passing that check; until a board wrote
it there is no board log, only the simulator's.

**Against the tier table.** log_temp's image is 1190 bytes (`gyr size
std/drivers/sht40/examples/log_temp.gyr`): within doc.pdf's "I2C sensor
read, deferred log over UART ≤ 1.2 KB" on the ATtiny85.

## 6. Tests

| test | what |
|---|---|
| `std/drivers/sht40/tests/sim.gyr` | the driver under `gyr test`, against MockI2c (§3) |
| `test/resolve/package.gyr`, `package_std.gyr` | `use NAME` and `use drivers.NAME` reach a package's `src/`, one module (a stand-in in `test/resolve/stdlib/drivers/meter`, and the real SHT40) |
| `test/drivers/sht40.gyr` | `gyr size --driver sht40` on a program that uses every reading: under budget |
| `test/drivers/over.gyr`, `leaky.gyr`, `bad.gyr`, `nowhere.gyr` | over budget; a driver using hal.timer and requiring a trait that does not exist; a package gyr.toml's refusals; no package |
| `test/manifest/err_claim_usi.gyr`, `err_claim_many.gyr` | hal.usi's pins, and `#[claim(a, b)]` |
| `test/sim/i2c/` | the USI, the bus and the SHT40 models (docs/sim.md §11) |
| `test/hw/attiny85/log_temp/log_temp.run.sim`, `test/hw.sh` | log_temp in the simulator, its committed log and its checker (§5) |
| `test/fmt/fixed.gyr` | the `q<I,F>` log arguments log_temp's records carry |
| `size_driver:sht40` (`test/run.sh`) | `gyr size --driver sht40` exits 0 |
| `std/drivers/aht20/tests/sim.gyr`, `size_driver:aht20` | the AHT20 driver under `gyr test`, and under its budget (§8) |
| `test/sim/i2c/aht20.gyr`, `aht20.run.sim`, `err_aht20.sim` | the simulator's AHT20 and its statements (docs/sim.md §8.10) |
| `test/hw/attiny85/log_temp_aht20/log_temp.run.sim`, `test/hw.sh` (5) | the AHT20's log_temp in the simulator, its committed log and the checker at its period (§8) |
| `std/drivers/ws2812/tests/sim.gyr`, `size_driver:ws2812` | the ws2812 driver's pixel word under `gyr test` (on the ATtiny85, the RP2040 and the RP2350: the program is never loaded there), and its bytes under budget on the ATmega328P, the RP2040 and the RP2350 (§9.4) |
| `test/drivers/ws2812/` (golden), `run.sh` (`drivers:ws2812`) | the driver on each part and engine, its errors, the timelines compared, the gate on both parts, the IR of both builds, `check_ws2812.sh` (§9.7) |

## 7. Limits

`DRIVER_MAX_EXAMPLES` (16 examples measured per driver), `CT_MAX_PKG` (16
entries in each list of a package's gyr.toml, and 16 `[size]` budgets),
`CLAIM_MAX` (4 pins one `#[claim]` function takes), `SIM_I2C_MAX_DEVICES`
(8 devices on the simulator's bus), `CT_MAX_PKG` again for `[examples]`
(16 examples, 16 parts each). Each is an error that names it.

Not in Phase 1: I2C fast mode and any rate but 100 kHz; the USI's
interrupts (a slave, or a master that sleeps through a transaction);
an I2C bus on the ATmega328P (its TWI; the task asks for the USI only);
`gyr doc`'s marking of untested drivers. (`[deps]` packages and their
shadowing of `use drivers.x` came with Phase 2: docs/deps.md.)

## 8. The AHT20 driver: log_temp on an AHT20 + BMP280 breakout

The plan's driver is the SHT40, and its last Done item is the SHT40's
log_temp on a board. Where the bench has no SHT40 but one of the common
breakouts with an Aosong AHT20 (humidity and temperature, at 0x38) and a
Bosch BMP280 (pressure, at 0x76 or 0x77) on one I2C bus, the AHT20 driver
runs the same program on it. A pass of that log shows on silicon what
the SHT40's log would show of everything but the SHT40 driver itself:
hal.usi's transactions at 16.5 MHz against a real device and its
pull-ups, a driver package reached by `use`, written against
`hal.traits` only, and the deferred log through `--monitor`. It does not
test the SHT40 driver (its command, its NACK-while-measuring wait, its
conversions), which keeps `tested_on = []` until an SHT40 log passes.
The plan's "any driver but SHT40" is a later phase; this one is a
hardware stand-in and is marked untested the same way until its log is
committed.

`std/drivers/aht20/src/aht20.gyr` (the package as §1, `tier = 0`,
`requires = ["hal.I2cBus"]`, `[size] attiny85 = "600 B"`):

| item | what |
|---|---|
| `const ADDR: u8 = 0x38` | the sensor's address (fixed) |
| `enum Error { Nack, Busy, Crc }` | not acknowledged (not there); still busy after `TRIES` reads; the CRC wrong |
| `struct Dev<B: I2cBus>`, `struct Reading`, `new(bus)` | as the SHT40's |
| `async init(d) -> Result<(), Error>` | once, before the first reading: the status, and if its calibration bit (0x08) is clear, the initialisation `0xBE 0x08 0x00` and status reads until bit 7 (busy) is clear |
| `async read_celsius(d)`, `read_humidity(d)`, `read(d)` | one measurement each, as the SHT40's |
| `crc8(raw: &[u8; 7]) -> u8` | the CRC-8 of the first six bytes (polynomial 0x31, initial value 0xFF, the SHT40's) |

**A reading** (Aosong, "AHT20 Product Manual"): the command `0xAC 0x33
0x00`, then reads of seven bytes until the first, the status, has bit 7
clear: the status, `S_RH` in 20 bits, `S_T` in 20 bits (`S_RH` = byte 1
<< 12 | byte 2 << 4 | byte 3 >> 4, `S_T` = (byte 3 & 0x0F) << 16 | byte 4
<< 8 | byte 5), and the CRC-8 of the six. The sensor measures for 80 ms
and, unlike the SHT40, acknowledges reads meanwhile with its busy bit
set, so the driver polls with full reads: each a start, eight bytes and a
stop, about 1 ms at 16.5 MHz, at most `TRIES` = 255 of them (about 250
ms, three times the 80 ms). As with the SHT40 it needs nothing but the
bus. Then:

- temperature, −50 + 200 × S_T / 2²⁰ °C, as the `q<8,8>` `(25 × S_T +
  256) >> 9 − 12800`, held to 127.996 °C;
- humidity, 100 × S_RH / 2²⁰ %, as `(25 × S_RH + 512) >> 10`, held to
  100 %.

`init` is a function of its own because the sensors on the breakouts
come calibrated (status 0x18): it is one read, done once, and leaves
each reading two transactions plus the polls.

**Tests** (`tests/sim.gyr`, against MockI2c, with the sensor's bytes for
23.5 °C and 45 %RH, and −10.25 °C and 80 %RH, worked out from the
formulas above): `reads_celsius`, `reads_both`, `waits_while_measuring`
(one busy read before the data, through `read_humidity`),
`init_calibrated`, `init_calibrates`, `crc_error`, `no_sensor`. The test
image holds every mock with its script twice; the scripts are kept short
so that it fits the ATtiny85's SRAM. `[build] mono_budget` is 640: each
instance of `measure` with a mock's methods copied in is about 540
bytes.

**Size.** The driver's code is 528 bytes in its log_temp (`gyr size
--driver aht20`): the init path, the polling loop and a six-byte CRC
make it larger than the SHT40's 308; the image is 1508 bytes, over
doc.pdf's 1.2 KB line for an I2C sensor read (the SHT40's log_temp is
1190).

**log_temp** (`std/drivers/aht20/examples/log_temp.gyr`, the board's
settings in `examples/gyr.toml`, the Digispark's) is the SHT40's with
the AHT20: `log_temp: AHT20 at 0x38 on SDA PB0, SCL PB2`, `init` once (a
failure logs `log_temp: the AHT20 does not answer or calibrate` at
`warn`), then `reading N: T C` every 2 s plus the reading; a failed
reading logs `the AHT20 does not answer`, `the AHT20 stays busy` or `CRC
error` at `warn`. The BMP280 on the bus is not addressed. The period is
2.082019 s in the simulator (whose AHT20 measures the datasheet's 80 ms,
about 81 polls); `check_temp.sh -p 2.082` checks it. A real sensor that
finishes sooner shortens it by as much.

**In the simulator**: `test/hw/attiny85/log_temp_aht20/log_temp.run.sim`
(21.5 °C, then −10.25 °C) and `test/hw.sh`'s step 5 (ten readings of
`ten_readings.script`, the log equal to the committed
`test/hw/attiny85/log_temp_aht20.sim.log`, passed by the checker).

**On the board** (`test/hw/README.md` §3b): the breakout's VIN to 5V
(through its regulator; see the README for boards without one), GND to
GND, SDA to P0, SCL to P2, a USB-serial adapter's RX to P1; then

    build/gyr flash std/drivers/aht20/examples/log_temp.gyr --monitor --port /dev/cu.usbserial-XXXX \
        --until 2min > test/hw/attiny85/log_temp_aht20.board.log
    test/hw/check_temp.sh -p 2.082 test/hw/attiny85/log_temp_aht20.board.log

When it passes, commit the log and add `"attiny85"` to the AHT20
package's `[hardware] tested_on` (and `"digispark"` to `boards`).

## 9. The ws2812 driver (Phase 2, task 42)

The plan: "drivers/ws2812/: one API (ws2812.driver(pin, count) returning a
handle with write(&[Rgb; N])) over the program, with the engine chosen by
the compiler; gyr.toml with requires = ["programs | exact-timing"], size
budgets per part, a sim test on both simulators, and the two-core example
from the concept as examples/two_cores.gyr." doc.pdf: "A driver such as
ws2812.driver(pin = GP16, count = 16) wraps the program and the fallback
behind one API"; "the compiler picks PIO here; CPU fallback elsewhere".

```
std/drivers/ws2812/
  gyr.toml               [package] tier 0, requires; [size]; [examples]; [hardware]
  src/ws2812.gyr           the program, Rgb, Strip, driver, write, send, grb
  tests/sim.gyr            gyr test: the pixel word
  examples/gyr.toml      the Pico 2 (rp2350)
  examples/two_cores.gyr   the concept's two-core example: the Phase 2 gate (§9.5)
  examples/uno/           the driver on an Arduino Uno (its own gyr.toml: atmega328p, 16 MHz)
```

### 9.1 The API

```
use ws2812
use ws2812.Rgb
var strip = ws2812.driver(pin = GPIO16, count = 16)
strip.write(&frame)            // frame: [Rgb; 16]; plain code, or core 1 with no executor
await strip.send(&frame)       // from a task: the core sleeps while the FIFO is full
```

| item | what |
|---|---|
| `program ws2812 { … }` | the concept's body, verbatim: `clock 8.mhz()`, one pin, `in tx: u32 shift left 24`, 10 cycles a bit (3 high for a 0, 7 for a 1) |
| `pub struct Rgb { pub r: u8, pub g: u8, pub b: u8 }` | a pixel |
| `pub affine struct Strip<count: usize> { prog: Program<ws2812, Running> }` | the strip, affine (it holds the claimed pin): its length a constant of its type, the running program's handle its one field (nothing at run time: docs/program.md §4) |
| `#[claim(pin)] pub fn driver<count: usize>(pin: Pin) -> Strip<count>` | claims the pin, loads the program onto it and starts it; `count` is given by name, a constant (docs/bytes.md §6.2) |
| `pub fn write<count>(s: &mut Strip<count>, px: &[Rgb; count])` | each pixel's word pushed with `.block()` (spinning while the FIFO is full), then the latch (§9.3) |
| `pub async fn send<count>(s: &mut Strip<count>, px: &[Rgb; count])` | the same, each push awaited (the engine's FIFO interrupt wakes the task, docs/program.md §14.2), then the latch |
| `pub fn grb(p: &Rgb) -> u32` | a pixel as the program's word: green, red, blue in bits 31..8 |

**The length** is checked by the type checker: a `&[Rgb; 3]` to a
`Strip<4>` is `expected &[Rgb; 4], found &ram [Rgb; 3]` at the call
(`test/drivers/ws2812/rp2350/err_count.gyr`); no length travels at run
time.

**One strip a program.** A program runs on one state machine (one cpu
engine slot), and the driver's `load` is its one load: `driver` may be
called once. A second call is refused at it: `'ws2812.driver' loads
program 'ws2812', which runs on one state machine, so a program calls it
once`, with a note at the first (`err_twice.gyr`; docs/program.md §10.3).
Two strips want a second program, which a later driver version can
declare (`program ws2812b`, same body).

**The pin** is claimed through `driver`'s `#[claim(pin)]` parameter and
passed on to `load` (docs/manifest.md §7): the caller's constant is
checked against the manifest, held for good, and named in a second
claim's error.

**No DMA.** docs/dma.md's `dma_to` would feed the FIFO from a buffer, but
the cpu engine has no `dma_to` and refuses a call of it wherever it is in
the source, reachable or not (docs/program.md §14.4), and one driver
source serves both engines; it would also cost about 200 bytes over the
push loop on the RP2 parts. A program wanting it writes the words itself
(`grb` gives them) and loads its own program.

### 9.2 Engines and parts

The engine is the compiler's choice (docs/program.md §10.2): **PIO** on
the RP2040 and the RP2350 (`CAPS.programs = "pio"`), block 0, state
machine 0, four instruction slots; the **cpu engine** on the ATmega328P
(16 MHz: two core cycles a program cycle, a burst a pixel with interrupts
masked, docs/program.md §17) and wherever gyr.toml says
`[program.ws2812] engine = "cpu"` (the RP2350 at 150 MHz:
`test/drivers/ws2812/rp2350_cpu/`). The user's code and the driver's are
the same on every part.

`requires = ["programs | exact-timing"]` (docs/deps.md §7): a part with a
program engine, or one whose cycles can be counted for the cpu engine.
Every real part has one of them (the RP2 parts `programs`, the AVR parts
`exact-timing`); `test/drivers/ws2812/nocaps/` makes one with neither (the
ATtiny85's manifest with `exact_timing: false`, `plain`), refused at the
`use`: `package 'ws2812' cannot be used on the plain: it requires programs
| exact-timing, and the plain has none of them`.

**Too slow.** The ATtiny85 at 8 MHz (one core cycle a program cycle)
cannot meet `wait 2`: the cpu engine's error is at the driver's line,
with a note at the program's call that loads it:
`program 'ws2812' is loaded by 'ws2812.driver', called here`
(`test/drivers/ws2812/t85/err_slow.gyr`; the note is the program pass's,
docs/program.md §10.3). At the Digispark's 16.5 MHz it lowers.

**A driver the program does not call** loads nothing: its program needs
no engine and is not lowered (docs/program.md §10.3), so `use ws2812` for
`Rgb` alone, and the package's tests, build on the ATtiny85 at 1 MHz.

**Between pixels.** PIO keeps the line busy from the joined 8-word FIFO:
a frame is 24 × N bits at 1250 ns with no gap. The cpu engine runs one
burst a pixel: between two pixels the line stays low while the CPU
returns, makes the next word and calls in again — 28 µs at 16 MHz, 3 µs
at 150 MHz. The datasheet's data window for a low (T0L ≤ 1000 ns, T1L ≤
600 ns) does not cover it, but a WS2812B latches only after a low of its
reset time (50 µs; 280 µs for the WS2812B-V5 and the WS2813), so the
chip waits for the next bit; the simulator's decoder counts such a low as
a gap, not a fault (docs/sim.md §9.10). Parts that latch sooner (some
clones after 6–9 µs) need PIO, or a cpu engine that holds a frame.

### 9.3 Timing, the latch

Each bit is 10 program cycles of 125 ns: a 0 high 375 ns and low 875 ns,
a 1 high 875 ns and low 375 ns — inside the WS2812B's windows (T0H 0.4 µs,
T1H 0.8 µs, T0L 0.85 µs, T1L 0.45 µs, each ±150 ns). Pixels go out green,
red, blue, most significant bit first, the order the chip shifts in.

The latch: after a frame the line must stay low for the chip's reset
time before it shows what it got, and a next frame must not start
sooner. `write` and `send` end with `(DRAIN + LATCH).spin()`, a constant
number of core cycles: `DRAIN` = 270 µs, the most an engine still holds
when the last push returns (PIO's 8-word joined FIFO and the word in its
output shift register, 9 × 30 µs; the cpu engine's burst holds none),
then `LATCH` = 300 µs (the WS2812B-V5's 280 µs with a margin; the older
parts need 50). So when `write` returns the strip shows the frame, and
two writes are at least 300 µs of low apart: 304 µs measured after a full
FIFO (`send.run.sim`), 453 µs after four pixels by PIO, 600 µs after the
cpu engine's burst. The cost is 570 µs of spinning a frame (at 16 pixels
and 62.5 frames a second, 3.6 % of core 1's time).

### 9.4 Sizes

`gyr size --driver ws2812` (§4): the driver's own bytes — the program's
Image (PIO: its four words and configuration, 128 bytes; the cpu engine:
the routine) and the code of `driver`, `write` and the latch wherever
they were copied; the engine's runtime is the HAL's and not counted.

| part | example | driver's bytes | budget |
|---|---|---:|---:|
| atmega328p | `examples/uno/` (8 LEDs) | 702 | 750 |
| rp2040 | `examples/two_cores.gyr` | 170 | 200 |
| rp2350 | `examples/two_cores.gyr` | 172 | 200 |

On the AVR, `write<N>`'s instance holds the cpu engine's push (copied in,
docs/passes.md §9): about 330 bytes, over the default monomorphisation
budget of 256, so `examples/uno` and `test/drivers/ws2812/m328p` raise
`[build] mono_budget` to 512 (a project that drives a strip on an AVR part
sees the warning without it). There is no ATtiny85 budget: at the
factory 1 MHz, and at 8 MHz, the engine refuses the body (§9.2).

### 9.5 The example: `examples/two_cores.gyr`, the Phase 2 gate

doc.pdf's "Tier 2 — RP2350: two tasks, PIO driving WS2812 LEDs on core
1", as literally as the language allows, and the Phase 2 gate (docs/hw.md
§14): `static frames: shared Spsc<[Rgb; 16], 2>`; core 1, with no
executor, `strip.write(&frames.pop().block())` in a loop; core 0's
`animate` task builds `rainbow(hue, 16)` every 16 ms, `hue +%= 3`, and
drops the frame if core 1 is behind (`try_push`); its `console` task
echoes UART0 (TX GPIO0, RX GPIO1, 115200 baud); `async fn main` sets up
and spawns.

**The frame log.** The plan: "the firmware also logs each frame through
the deferred logger". The logger is core 1's: after each `write`, core 1
logs `frame N` (a `u32` counter) on UART1 (`hal.uart1`'s transmitter, TX
on GPIO4, 115200 baud), so each record is a frame the strip was sent and
latched, not one that was queued. A logger belongs to one program (the
statics rule, docs/cores.md §3); core 1 has the UART to itself (no
interrupts: `write` waits on the FIFO's flag), and core 0's UART0 is the
console's. The log table names GPIO4 (docs/fmt.md §4: two UARTs at one
baud are told apart by the sink's type), so `gyr sim` and `gyr flash
--monitor` decode it with no option. Frames animate drops never reach
core 1 and leave no gap in its numbers; they show as a slower rate, which
`check_ws2812.sh` catches (docs/hw.md §14.3).

**Sizes** (`gyr size`, bench/sizes.md's `gate` row, the line 4096):

| part | flash | core 0 | core 1 | shared |
|---|---:|---:|---:|---:|
| rp2350 | 2944 | 1652 | 840 | 452 |
| rp2040 | 3168 (2912 without its 256-byte second stage) | 1700 | 832 | 636 |

The two programs both reach `sync.lock` and `hal.gpio.banks_on`; the
link keeps one copy of each, in the shared line (`ir_merge_copies`,
docs/cores.md §2: 3000 → 2944 bytes on the RP2350, 2968 → 2912 on the
RP2040).

**An executor on core 1** (`test/drivers/ws2812/async/two_cores_async.gyr`,
`gyr size` locked as its golden case): the example with core 1's block
an `async fn main` that awaits `frames.pop()` and `strip.send(&f)`, so
core 1 sleeps until core 0's push rings it and while the PIO's FIFO is
full (PIO0_IRQ_0, which only core 1's program binds; core 0 binds TIMER
alarm 0 and UART0, docs/cores.md §2). 3600 bytes on the RP2350 (core 0
1652, core 1 1496, shared 452) and 3592 on the RP2040 without its second
stage (1700, 1512, 636): 656 and 680 bytes more than the example, and
188 of RAM (the task's state; core 1's executor round is 1080 bytes, its
blocking pop and spinning pushes go). Over 70 ms from its UF2 file core 1 is asleep
95.5 % (RP2350) and 95.7 % (RP2040) of the cycles after its launch, the
rest the frame's pushes and the latch, which spins (§9.3); core 0 98.2 %
and 83.7 % of all (the RP2040's 11 ms of second stage and XIP misses
included). `run.sh` asserts the line, the echo, frame 0, the frame log
and core 1 asleep at least 90 %.

**What differs from doc.pdf's text** (each forced by the language as it
is, or by the plan):

- `use hal.{timer, uart, uart1}`, `use fmt`, `use sync.Spsc`, `use
  ws2812.Rgb` for doc.pdf's `use hal.{gpio, uart}` and `use ws2812`: Gyr
  has no prelude of library types, `timer.after` needs `hal.timer`, gpio
  is not used, and the log needs `fmt` and `hal.uart1`;
- `GPIO16` for `GP16`: the manifests name the pins `GPIO0`…`GPIO29`;
- core 1 logs each frame (`var log = fmt.logger(uart1.tx(GPIO4, …))`, a
  counter, `log.info("frame {}", n)`): the plan's frame log;
- `fn wheel` and `fn rainbow` written out (doc.pdf calls `rainbow` without
  defining it);
- `_ = frames.try_push(…)`: a `bool` result is not dropped silently;
- the UART ends made by `uart.tx(GPIO0, baud = 115200)` and
  `uart.rx(GPIO1, baud = 115200)` for doc.pdf's
  `hw.uart0.configure(115200.baud(), tx = GP0, rx = GP1).split()`, and
  passed to `console` by value (`var rx: uart.Rx, var tx:
  uart.Tx<115200>`): an affine end borrowed by a task would outlive
  `main`, which returns;
- `animate` and `console` are `-> never` (their loops do not end).

The two-core rehearsal's other deviations are gone: the `program ws2812`
is the driver's, loaded by `ws2812.driver(pin = GPIO16, count = 16)`, and
each frame is one `strip.write(&frame)` (docs/cores.md §10).

**Both parts, one source.** The example builds unchanged for the RP2040
(Thumb-1, ARMv6-M) and the RP2350 (Thumb-2, ARMv8-M Main) and runs on
both in the simulator (§9.7). The plan calls that "the proof that the
M0+ and M33 paths share everything but instruction selection". What the
IR after the last stage (`gyr ir`, after `inline`) shows, function by
function with the constants taken out (`test/drivers/ws2812/ir.awk`):
core 1's program — the driver, the PIO runtime's instances, the Spsc's
pop, the logger — is the same on both parts but for constants (register
addresses and fields, the clock divider, the UART divisors) and the
RP2350's two pad-isolation stores (its manifest's `PAD_ISO`, docs/
program.md §14.1); so are the launch, the timer queue's removal, the
UART's set-up and the spinlock. Five functions of core 0's program
differ beyond constants, each by its manifest: the manifests' own
`clock_init`; the full executor's round and the UART's handler, whose
atomic swap is a `ldrex`/`strex` loop on ARMv8-M Main and the
`atomic_swap` intrinsic (interrupts masked) on ARMv6-M (docs/exec.md
§14); and the timer alarm and its handler, which name `TIMER0_*` on the
RP2350 and `TIMER_*` on the RP2040. `run.sh` asserts exactly that: core
1's program identical but for constants and `PAD_ISO` stores, and no
other function differing.

### 9.6 Evidence in the simulators

Three independent readings of the pin:

- **the simulators' WS2812 decoder** (docs/sim.md §9.10): `ws2812 PIN`
  in a script, `expect ws2812 PIN frame K "RRGGBB …"`, `frames N`,
  `timing` — the golden cases of `test/drivers/ws2812/`;
- **`test/drivers/ws2812/vcd.awk`** over a VCD: every high time with its
  count, the bit periods and lows inside a frame, the latch, each frame
  against the example's rainbow, every time against the datasheet's
  windows. Over the gate's run (70 ms from its UF2 file, 5 frames on the
  RP2350, 4 on the RP2040, which spends 11 ms in its second stage) it
  writes `test/hw/rp2350/ws2812.vcd.txt` and `test/hw/rp2040/ws2812.vcd.txt`,
  regenerated and compared by `run.sh` (`UPDATE=1` rewrites them): the
  gate's committed VCD evidence, not the VCD itself;
- **the timelines compared** (task 40's way): the frame programs of the
  cpu engine on the ATmega328P and on the RP2350, and of PIO on the
  RP2040, against PIO on the RP2350, bit by bit, each high within 62.5 ns
  (one core cycle at 16 MHz).

And the frame log: `gyr sim --log` (docs/sim_cm.md §9) writes it as the
monitor would, which `test/hw/check_ws2812.sh` checks; the simulator's ten
minutes are `test/hw/rp2350/ws2812.sim.log` (docs/hw.md §14.4).

### 9.7 Tests

| test | what |
|---|---|
| `std/drivers/ws2812/tests/sim.gyr` | `grb` (`gyr test`, every part of the suite's runs) |
| `test/drivers/ws2812/{m328p,rp2040,rp2350,rp2350_cpu}/frame.gyr`, `frame.run.sim` | `gyr check --programs` (the engine each part gets) and two frames of four pixels decoded: pixels, timing, latch |
| `test/drivers/ws2812/rp2350/send.gyr`, `send.run.sim` | `send` from a task: the core asleep, PIO0_IRQ_0 taken, two frames of 16 |
| `test/drivers/ws2812/rp2350/err_count.gyr`, `err_twice.gyr`, `t85/err_slow.gyr`, `nocaps/err_caps.gyr` | a frame of the wrong length; a second driver; too slow, with the note; a part without the capabilities |
| `test/types/ok_program_type.gyr`, `ok_program_type_ref.gyr`, `err_program_state.gyr`, `err_program_not.gyr` | `Program<P, S>` as a type (docs/program.md §4) |
| `test/drivers/ws2812/async/two_cores_async.gyr` | the gate with an executor on core 1 (`gyr size`) |
| `test/drivers/ws2812/run.sh` (`drivers:ws2812`) | the timelines; the gate on both parts from its UF2 file (size per core, boot, core 1 launched, the echo, the frames by decoder and `vcd.awk`, the frame log, on the RP2350 its 200 ms of records the committed ten minutes' first); the same with an async core 1 (core 1 asleep ≥ 90 %); the IR of both builds; `check_ws2812.sh` on the committed logs and refusing edited ones |
| `test/rp2350/run.sh` | the gate's line (bench/gates.txt `gate`) on both parts |
| `test/hw/pico.sh --dry-run` (`hw:pico`) | `test/hw/ws2812.sh --dry-run`: the flash to a fake drive, the simulator's frame log checked |
| `test/dap.sh`, `test/debug.sh`, `test/dwarf.sh` | the example flashed, verified and read back through the fake probe, and test_rsp at a line of it through the probe's server; gdb (lldb, test_rsp) at `two_cores.gyr:58`; readelf's line tables of both builds |
