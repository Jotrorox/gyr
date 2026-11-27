# The BLE beacon gate on the ESP32-C3

Phase 3 task 61: doc.pdf's BLE temperature beacon, with `common/frame.mt`
and the Phase 1 SHT40 driver over the C3's I2C, its frame advertised over
Espressif's BLE controller and also written COBS-framed over the
USB-Serial-JTAG port; `mote size` with Mote's bytes beside the blob and
the blob on its own line; a ten-minute `--monitor` log checked by a
script; then the deep-sleep variant. This file is the spec of the
beacon's projects `test/hw/esp32c3/beacon/` and `beacon_sleep/`, of `test/hw/esp32c3/beacon.sh`
and `check_beacon.sh`, and of the parts of other specs the task added:
`mote size`'s `mote code` line (docs/link.md §8.1), frames in the
decoder of `mote sim` and `mote flash --monitor` (docs/fmt.md §6.1), and
drivers.ble's `init` and `set_payload` (docs/blob_osi.md §7).

## 1. What is here

| file | what |
|---|---|
| `test/hw/esp32c3/beacon/mote.toml` | the board's project: the ESP32-C3 on the micro executor (§3), Espressif's archives, the ROM's symbol files, the 48 KB blob heap and the headers of `use c.esp_ble` (as drivers.ble's example, docs/blob_osi.md §7), the second-stage bootloader as a declared blob and `[flash] programmer = "esp"` (docs/esp.md §12), `[deps] common` |
| `beacon/src/main.mt` | the beacon: `mote flash test/hw/esp32c3/beacon` flashes it |
| `beacon/src/sample/sample.mt` | doc.pdf's `sample` task, generic over the controller (`H: hal.traits.Hci`) |
| `beacon/common/` | doc.pdf's `common` package (`tier = 0`): `src/frame/frame.mt`, `Sample` |
| `beacon/sim.mt` | the simulator's program: `main.mt` with a stub controller (§4) |
| `beacon/sim.run.sim` | the simulator's run as a golden case: five frames in 21 s |
| `test/hw/esp32c3/beacon.sh` | the board run, and `--dry-run` (§6) |
| `test/hw/esp32c3/check_beacon.sh` | the log's check (§5) |
| `test/hw/esp32c3/beacon.sim.log` | the simulator's ten-minute log, checked by `check_beacon.sh` |
| `test/hw/esp32c3/beacon_sleep/` | the deep-sleep variant: `src/main.mt`, `src/wake/wake.mt`, `sim.mt`, `sim.run.sim` (§7) |
| `test/hw/esp32c3/beacon_sleep.sim.log` | its simulator's ten-minute log, 19 wakes |

## 2. The program

doc.pdf writes the beacon for the C6 against an API that did not exist
yet. `src/main.mt` and `src/sample/sample.mt` are that program in the
tree's API, line for line where the API allows; every difference has a
reason:

| doc.pdf | here | why |
|---|---|---|
| `use c.esp_ble as ble`, `ble.Advertiser` | `use ble` (drivers.ble) and `use hal.arch.riscv.esp_ble` | `c.esp_ble` is the controller's C API, bindgen's (docs/blob_osi.md §6); the typed `Advertiser` is drivers.ble's, over `hal.traits.Hci` (task 60) |
| `ble.Advertiser.init(name = "mote-temp").expect("ble init")` | `(await ble.init(esp_ble.start().expect("ble init"), b"mote-temp")).expect("ble init")` | the controller is brought up first (`start()`, docs/blob_osi.md §6.1); `init` is async, each HCI command waits for its answer; Mote has no named arguments in a call |
| `adv.set_payload(f.to_bytes())` | `let _ = await adv.set_payload(&f.to_bytes())` | async, as above; the first call starts advertising (docs/blob_osi.md §7) |
| `hw.uart0.configure(115200.baud()).split()`, `uart.Tx` | `usbjtag.tx()`, `usbjtag.Tx` | the plan writes the frames to the USB-Serial-JTAG port, the C3 SuperMini's only USB |
| `await log.write(bytes.frame(f.to_bytes()))` | `for b in bytes.frame(f.to_bytes()) { await log.write(b) }` | `UartTx.write` takes a byte (docs/fmt.md §2) |
| `hw.i2c0.configure(100.khz(), sda = GPIO6, scl = GPIO7)` | `i2c.i2c(GPIO6, GPIO7)` | hal.i2c's API on an ESP part, at 100 kHz (docs/manifest.md §24.6) |
| `spawn sample(…)`, `main` returns | `let _ = await sample(…)` | the two-waiters check (docs/exec.md §14.6): `main`'s `init` and the task's `set_payload` would both wait for the controller's `READY`; one task speaks HCI |
| — | `let _ = spawn osi.run()` | the blob's threads run on the executor (docs/blob_osi.md §4) |
| `node: "c6-roof"` | `node: "c3-desk"` | the part |
| `sample` in the main file | in its own module, generic over `H: Hci` | the simulator's program runs the same task with a stub controller (§4) |

`common` is a package (`common/mote.toml`: `tier = 0`) that the project
names as a path dependency, so a host program (doc.pdf's bridge) can name
the same directory. `use common.frame` reaches `common/src/frame/`
(docs/deps.md §3). `Sample` is `wire`: `seq: u16`, `temp: q<8, 8>`,
`node: [u8; ..8]` (its length, then 8 bytes), 13 bytes with no padding,
little-endian, on every target.

The task reads the SHT40 every 5 s (`timer.after(5.s())`, after the
8.3 ms the sensor measures, which the Phase 1 driver polls with
`.block()`), so frames are 5.009 s apart on the simulator.

## 3. Size

`mote size` of the board program prints the 78 linked C objects of
Espressif's archives and the layer's C half on their lines and their
total on its own (`linked C objects: 78, 319671 bytes of flash, 1415 of
data, 1030 of bss`), the blob heap's line, and then Mote's bytes beside
them (docs/link.md §8.1):

    mote code 12666 bytes of flash beside the C objects' 321086: 7256 of the program, 5410 of the modules that bind them (hal.arch.riscv.esp_ble, hal.arch.riscv.esp_osi, c.esp_ble, and the modules below them)

doc.pdf's table gives the beacon "≤ 6 KB beside the BLE blob". **The
beacon does not meet it**: 12 666 bytes (the deep-sleep variant 12 930).
By source file (each machine instruction counted for the file of the IR
instruction it was selected for, as `mote size --driver` counts,
docs/drivers.md §4):

| bytes | where |
|---:|---|
| 2630 | `hal.arch.riscv.esp_osi.objects`: the blob's heap, queues, semaphores and threads |
| 1618 | `hal.arch.riscv.esp_osi`: the OS table's callbacks, `run()` |
| 1106 | `hal.arch.riscv.esp_ble`: `start()`, VHCI, its callbacks |
| 56 | `hal.arch.riscv.esp_osi.isr` |
| 2257 | drivers.ble: `init`, `set_payload`, the exchange's state machine with the VHCI transport inlined, the advertising data |
| 1138 | hal.i2c |
| 674 | std.bytes: COBS and the CRC-8 table (256 of it) |
| 495, 462, 271 | the sample task, the SHT40 driver, `main` |
| 384 | the C3's startup and clock (`hal.devices.esp32c3`) |
| 414 | the micro executor, its events and tick, the console, the GPIO matrix |
| 1159 | the runtime (reset, the trap entry, `memcpy`, a 64-bit shift), the generated call stubs, the image's headers and the padding to the segment's 256 bytes |

From task 61's 18 458 bytes to these, with nothing the gate needs
dropped and no byte moved into the C half:

- **The micro executor** (`[std] exec = "micro"` in both projects): the
  beacon has two tasks, `main` (which awaits the sample loop) and
  `osi.run()`, and needs nothing of the full executor once the binding
  waits on flags (docs/blob_osi.md §4, §6.2): 1.4 KB of wakers, timer
  queue, Channel and Signal go. What it costs: while a task waits on
  time the micro executor's tick (1 ms, SYSTIMER's comparator in period
  mode) polls every task, so the always-on beacon takes 1000 timer
  interrupts a second where the full executor took one per deadline
  (`sim.run.sim`: 20 999 in 21 s, the core asleep 99.6 % of the time
  where it was 99.8 %); the deep-sleep variant does so for its 3 s awake. The web
  server keeps the full executor and runs the same layer.
- **The binding on flags**: `esp_ble`'s events in a byte ring and `Vhci`
  holding nothing (a 64-byte buffer copied through every `Result` before),
  `run()`'s waits on an `Atomic<bool>`.
- **drivers.ble**: one constant table of the steps' commands instead of
  an encoder call per step, `answer` on the exchange's fixed buffer.
- **Tables the range analysis proves** (docs/passes.md §5): the OS
  layer's tables as arrays side by side, the heap's blocks as offsets
  with a used bit, queue indices that wrap by comparison, each index
  tested in an `if` of its own; 141 checks left in the beacon became 18,
  and the trap calls and compares with them.

What would close the rest of the gap is the compiler's: the RV32 code
recomputes an element's address at every access (no common
subexpressions: 14 bytes for `t.count[i]`), spills heavily in the one
large function the executor's loop is (5134 bytes, every task's body
inlined into it), and each `await` of a future that returns a `Result`
copies its state and value through two or three places. By a per-line
profile of the image (the ELF's line table, `mote debug --dump`), those
three are most of what is left in the binding and in drivers.ble; how
much a pass that shares an element's address and a future's state would
save is that pass's measurement to make. The source-level measures above
are what was left to the standard library.
`bench/gates.txt`'s `c3_beacon` line is the beacon's size, which only
tightens (as `rv_echo`'s does), and `bench/sizes.md`'s C3 column has the
beacon's row with the split.

## 4. The simulator path

The simulator cannot run the board program to its frames: with the C3's
mask ROM loaded (task 60b, docs/sim_esp.md §14) the controller's
initialisation runs, but the baseband of the real `libphy.a` and
`libbtbb.a` then sets RF registers (the first at 0x6000E0C4) that no
model has, and the run stops there with a bus error naming the address
(`beacon/src/main.run.sim`, as docs/blob_osi.md §9 says of the example
built for the board). Built against the stub PHY the same program would
stop at `start()`'s `NoRadio` instead, where `expect` traps by design
(docs/blob_osi.md §9 shows that run, `test/blob_osi/sim/`). So the log
comes from `sim.mt`: the board program with a stub in place of
Espressif's controller, a `hal.traits.Hci` that answers every command
with its Command Complete, status 0. drivers.ble's exchanges run against
it, and the sample task is the board's own module, so the frames on the
console are the ones the board writes. `beacon/sim.run.sim` runs it
against the simulator's mock SHT40 for 21 s (five frames, their bytes
worked out in its comment).

## 5. The log and its check

`mote flash --monitor --frames` (docs/flash.md §6) and `mote sim --frames
[--log FILE]` (docs/sim_cm.md §9) decode the console's bytes as std.bytes
frames (docs/fmt.md §6.1): one line per frame,

    5.019272 frame 13 bytes: 01 00 80 16 07 63 33 2d 64 65 73 6b 00

`test/hw/esp32c3/check_beacon.sh [-m SECONDS] [-p SECONDS] [-t LO:HI]
[-s] LOG` reads each frame as a `Sample` and passes the log when:

- its first line is the monitor's header (`# monitor …`, a board's) or
  the simulator's (`# simulator output, not a board log: …`);
- no frame was dropped (no `?` line), every frame has 13 bytes and a name
  of at most 8 printable bytes, the same in every frame;
- the sequence numbers go up by one (mod 65 536): none lost, none
  repeated (with `-s` across the deep sleep's resets too);
- every temperature is within `-t` (default -10 to 50 °C);
- every gap is the period `-p` (default 5 s) within 10 %;
- the frames cover at least `-m` seconds (default 600): last minus first,
  plus a period;
- with `-s` (the deep-sleep log), the header has `# sleep current: N
  UNIT` with a number and uA, µA or mA, the current measured once by
  hand. A simulator log may say `# sleep current: not measured (…)`; a
  board log must give the number.

It prints one line, `ok    beacon: simulator log: 120 frames from
c3-desk, seq 0..119 in order, 21.500..23.750 C, 5.009..5.009 s apart,
601.1 s covered`, or a `FAIL` line per problem and exits 1.

## 6. The scripts

`test/hw/esp32c3/beacon.sh [--sleep [-c CURRENT]] [--dry-run] [-S sht40|aht20] [-p PORT] [-T SECONDS] [-l LOG]`:

1. `mote size` of `src/main.mt`: the blob's line and the `mote code`
   line, Mote's bytes against `bench/gates.txt`'s `c3_beacon` line.
2. `mote flash --dry-run test/hw/esp32c3/beacon`: the bootloader, the
   partition table and the application, planned (docs/esp.md §9).
3. On a board: `mote flash … --monitor --frames --until SECONDS+10`
   (default 600: the monitor opens as the board resets and the first
   frame comes a period later, so it runs 10 s past the span checked),
   the monitor's part into `test/hw/esp32c3/beacon.board.log` (or `-l
   LOG`), checked by `check_beacon.sh -m SECONDS`. `-S aht20`: the board's
   sensor is an AHT20 (the AHT20 + BMP280 breakout, docs/drivers.md §8) on
   the same pins; the run flashes a copy of the project made in its
   temporary directory with the driver `aht20` in place of `sht40` (the
   same `Dev`, `read_celsius` and `Error`), `mote.toml`'s paths made
   relative to there and no `mote.lock` (it names the tree's paths); the
   size line and the dry run stay the committed program's. The committed
   `beacon.board.log` is such a run (2026-11-27, a SuperMini, the AHT20
   on GPIO6 and GPIO7): 121 frames, 5.043 s apart, and a Mac's scanner
   meanwhile saw `mote-temp` with the frames' bytes, its log's second
   line.
4. With `--dry-run` (the suite's `esp32c3:beacon`): `sim.mt` on the
   simulator for `-T` seconds (default 60) against a mock SHT40 from
   21.50 °C, a quarter of a degree warmer every minute, its log checked by
   `check_beacon.sh -m T` and compared with the first frames of the
   committed `beacon.sim.log` (the simulator is deterministic);
   `check_beacon.sh -m 600` on `beacon.sim.log`; and what
   `check_beacon.sh` must refuse, each log made from the committed one: a
   lost frame, a repeated one, 64 °C, a dropped frame, five minutes for
   ten, a sleep log without its current, a board log whose current is not
   a number (and the passing cases beside them), a log with neither
   header. `-T 600 -l test/hw/esp32c3/beacon.sim.log` writes the
   committed log again.

Golden cases: the four files of the project (`mote size` of both
programs, `mote check` of the module and the package), `sim.run.sim`,
`src/main.run.sim` (the board program on the simulator, through the
mask ROM up to the baseband's first RF register),
`test/fmt/frames.mt` (the monitor's frames on a capture); `unit:fmt`'s
frame cases; `mote test std/drivers/ble` (`init_then_set_payload`).

## 7. The deep-sleep variant

`test/hw/esp32c3/beacon_sleep/` (a project of its own, naming the same
`common` and the same controller, bootloader and flash keys) is the
plan's "sample, advertise for a few seconds, DeepSleep with the sequence
number in rtc_sram, wake on the RTC timer, repeat", on task 59's
`hal.power` (docs/power.md):

    static var SEQ: u16 in rtc_sram = 0

    async fn main() -> never {
        let _ = spawn osi.run()
        … the bus, the sensor, the console, ble.init as in §2 …
        await once(&mut sensor, &mut adv, &mut log, SEQ)
        SEQ +%= 1
        power.wake_after(30.s())
        power.sleep(Mode.DeepSleep, wake_on = [RTC_CORE])   // never: the wake is a reset
    }

`src/wake/wake.mt`'s `once` reads the SHT40, `set_payload`s the Sample
with `seq`, advertises for `ADVERTISE_MS` (3 s), stops, and then writes
its frame and waits (100 ms at most) for the host to take it
(hal.usbjtag's `wait_sent`). The frame comes at the end of the window
because the USB-Serial-JTAG port is off the bus while the part sleeps,
and after each wake the host takes a few hundred milliseconds to find it
and open it again (docs/power.md §2.1, docs/sim_esp.md §8.1): a frame
written at the start of the window, as task 61 had it, would be lost on
a board, and is on the simulator now. The deep sleep itself is
docs/power.md §2.1's (task 59's first sleep entry never reset a board). `SEQ` is a kept static: the startup sets it to 0 at a cold boot
and leaves it at a wake (docs/power.md §3, §4), so the frames' sequence
numbers count on across the resets, and `mote check` gives no warning
for it (docs/power.md §5). `sim.mt` is the same program with §4's stub
controller; on the simulator's deep-sleep model (docs/sim_esp.md §15)
the core powers down at each sleep, the RTC timer wakes it 30 s later
(`wake_after` calibrates the slow clock first, 7 ms, against the
simulator's RC_SLOW at 150 kHz, docs/power.md §2.1), and it boots again
with `SEQ` kept: a frame every 33.017 s, 3.01 s after each boot, the core
off 90 % of the time (`beacon_sleep/sim.run.sim`, three wakes).

`beacon.sh --sleep` does for it what §6 says for the beacon (its size is
printed, not gated; `bench/gates.txt`'s line is the always-on beacon's):
the board run writes `test/hw/esp32c3/beacon_sleep.board.log` with the
header line `# sleep current: CURRENT` from `-c CURRENT`, the current a
person measured once by hand in series with the board's supply (`not
measured` without it, which `check_beacon.sh -s` refuses on a board
log), checked with `check_beacon.sh -s -p 33`; `--dry-run` runs `sim.mt`
for 140 s (five wakes), checks it, compares its frames with the committed
ten-minute simulator log `test/hw/esp32c3/beacon_sleep.sim.log` (19
wakes, seq 0..18; its header says the current was not measured), checks
that log, and that a lost wake's frame is refused. The suite runs it as
`esp32c3:beacon_sleep`.

## 8. What is open

- **The board logs.** The ten-minute always-on log of a SuperMini with an
  SHT40 on GPIO6/GPIO7 (`test/hw/esp32c3/beacon.sh`, then committed as
  `beacon.board.log`), and the deep-sleep variant's
  (`beacon.sh --sleep -c CURRENT`, `beacon_sleep.board.log`). No board is
  attached here; no board log has been written.
- **The sleep current**, measured by hand: not measured (no number is
  given anywhere in the tree).
- **The deep sleep on a board**: task 59's C3 sequence has not run on a
  SuperMini either (docs/power.md §2); the slow clock is taken at its
  nominal frequency, so a board's period is within a few per cent of
  33 s, inside `check_beacon.sh`'s 10 %.
- **The 6 KB line** (§3): not met, 12 666 bytes (task 61: 18 458).
