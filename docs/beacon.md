# The BLE beacon gate on the ESP32-C3

Phase 3 task 61: doc.pdf's BLE temperature beacon, with `common/frame.mt`
and the Phase 1 SHT40 driver over the C3's I2C, its frame advertised over
Espressif's BLE controller and also written COBS-framed over the
USB-Serial-JTAG port; `mote size` with Mote's bytes beside the blob and
the blob on its own line; a ten-minute `--monitor` log checked by a
script; then the deep-sleep variant. This file is the spec of the
beacon's project `test/hw/esp32c3/beacon/`, of `test/hw/esp32c3/beacon.sh`
and `check_beacon.sh`, and of the parts of other specs the task added:
`mote size`'s `mote code` line (docs/link.md §8.1), frames in the
decoder of `mote sim` and `mote flash --monitor` (docs/fmt.md §6.1), and
drivers.ble's `init` and `set_payload` (docs/blob_osi.md §7).

## 1. What is here

| file | what |
|---|---|
| `test/hw/esp32c3/beacon/mote.toml` | the board's project: the ESP32-C3 on the full executor, Espressif's archives, the ROM's symbol files, the 48 KB blob heap and the headers of `use c.esp_ble` (as drivers.ble's example, docs/blob_osi.md §7), the second-stage bootloader as a declared blob and `[flash] programmer = "esp"` (docs/esp.md §12), `[deps] common` |
| `beacon/src/main.mt` | the beacon: `mote flash test/hw/esp32c3/beacon` flashes it |
| `beacon/src/sample/sample.mt` | doc.pdf's `sample` task, generic over the controller (`H: hal.traits.Hci`) |
| `beacon/common/` | doc.pdf's `common` package (`tier = 0`): `src/frame/frame.mt`, `Sample` |
| `beacon/sim.mt` | the simulator's program: `main.mt` with a stub controller (§4) |
| `beacon/sim.run.sim` | the simulator's run as a golden case: five frames in 21 s |
| `test/hw/esp32c3/beacon.sh` | the board run, and `--dry-run` (§6) |
| `test/hw/esp32c3/check_beacon.sh` | the log's check (§5) |
| `test/hw/esp32c3/beacon.sim.log` | the simulator's ten-minute log, checked by `check_beacon.sh` |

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

`mote size` of the board program prints the 77 linked C objects of
Espressif's archives and the layer's C half on their lines and their
total on its own (`linked C objects: 77, 319643 bytes of flash, 1415 of
data, 1030 of bss`), the blob heap's line, and then Mote's bytes beside
them (docs/link.md §8.1):

    mote code 18458 bytes of flash beside the C objects' 321058: 11346 of the program, 7112 of the modules that bind them (hal.arch.riscv.esp_ble, hal.arch.riscv.esp_osi, c.esp_ble, and the modules below them)

doc.pdf's table gives the beacon "≤ 6 KB beside the BLE blob". **The
beacon does not meet it**: 18 458 bytes. By source file (each machine
instruction counted for the file of the IR instruction it was selected
for, as `mote size --driver` counts, docs/drivers.md §4):

| bytes | where |
|---:|---|
| 3606 | `hal.arch.riscv.esp_osi.objects`: the blob's heap, queues and semaphores |
| 2078 | `hal.arch.riscv.esp_osi`: the OS table's callbacks, the blob's threads |
| 1372 | `hal.arch.riscv.esp_ble`: `start()`, VHCI, its callbacks |
| 56 | `hal.arch.riscv.esp_osi.isr` |
| 3464 | drivers.ble: the commands, the advertising data, the exchange's state machine with the VHCI transport inlined |
| 1138 | hal.i2c |
| 2232 | the full executor (`exec.event`'s wakers, `exec.full`'s Channel and Signal, the run loop, its start and tick) |
| 726 | the C3's startup and clock (`hal.devices.esp32c3`) |
| 674 | std.bytes: COBS and the CRC-8 table |
| 497, 472, 315 | the sample task, the SHT40 driver, `main` |
| 430 | the timer, the console, the GPIO matrix, the executor's clock |
| 1398 | the runtime (reset, the trap entry, 64-bit division, `memcpy`), the generated call stubs, the `.data` image |

The binding of the blob alone is 7 KB of Mote: more than the line. The
rest is mostly state machines: the executor inlines each awaited future
into its task (docs/passes.md §9), so drivers.ble's command exchange is
code in every task that awaits it. What the task did about it:
drivers.ble's Advertiser sends every command through one `exchange`
(one await of `command` for every sequence, §7 of docs/blob_osi.md),
which took the beacon from 20 494 to 18 458 bytes. What would take it
further is compiler work (a state machine shared by its callers instead
of copied into them) and a smaller OSI object store; neither is this
task's. `bench/gates.txt`'s `c3_beacon` line is the beacon's size, which
only tightens (as `rv_echo`'s does), and `bench/sizes.md`'s C3 column has
the beacon's row with the split.

## 4. The simulator path

The simulator cannot run the board program: the controller's
initialisation calls into the C3's mask ROM, which the C3's machine does
not have (docs/blob_osi.md §9; task 60b loads it), and advertising needs
the radio, which no model has. `sim.mt` is the board program with a stub
in place of Espressif's controller: a `hal.traits.Hci` that answers every
command with its Command Complete, status 0. drivers.ble's exchanges run
against it, and the sample task is the board's own module, so the frames
on the console are the ones the board writes. `beacon/sim.run.sim` runs
it against the simulator's mock SHT40 for 21 s (five frames, their bytes
worked out in its comment). Once the ROM is in the machine (task 60b),
the board program built against `libphy_stub.a` stops at `start()`'s
`NoRadio` (docs/blob_osi.md §6.3), and `expect` traps there by design:
that run is task 60b's evidence, and the log stays the stub's.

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

`test/hw/esp32c3/beacon.sh [--dry-run] [-p PORT] [-T SECONDS] [-l LOG]`:

1. `mote size` of `src/main.mt`: the blob's line and the `mote code`
   line, Mote's bytes against `bench/gates.txt`'s `c3_beacon` line.
2. `mote flash --dry-run test/hw/esp32c3/beacon`: the bootloader, the
   partition table and the application, planned (docs/esp.md §9).
3. On a board: `mote flash … --monitor --frames --until SECONDS` (default
   600), the monitor's part into `test/hw/esp32c3/beacon.board.log` (or
   `-l LOG`), checked by `check_beacon.sh -m SECONDS`.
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
`src/main.run.sim` (the board program on the simulator up to its first
mask-ROM call; it caught a list in `use c.NAME`'s lock check that
overflowed when a command loads the program twice, `src/bindgen.c`),
`test/fmt/frames.mt` (the monitor's frames on a capture); `unit:fmt`'s
frame cases; `mote test std/drivers/ble` (`init_then_set_payload`).

## 7. The deep-sleep variant

Not written yet: it needs task 59 (`power.sleep(Mode.DeepSleep, …)`
typed `never` on the C3, `power.wake_cause()`, statics in `rtc_sram`,
the simulator's deep-sleep model), which is not in `main` at the commit
this task was built on (600a818). What it will be, within this spec:

- `beacon/src/` gains a second program (a project of its own beside
  `beacon/`, `beacon_sleep/`, naming the same `common` and `sample`'s
  module): at each boot, read the SHT40, `init` and `set_payload` the
  Sample with `seq` from a static in `rtc_sram`, write its frame, advertise
  for 3 s, increment `seq`, `power.sleep(Mode.DeepSleep, wake_on =
  [rtc_timer(30.s())])`;
- its log is checked by `check_beacon.sh -s -p 33` (a frame per wake,
  `seq` in order across the resets: the number that survived);
- the board run takes `-c "N uA"`, the sleep current a person measured
  once by hand in series with the board's supply, and writes it as the
  log's `# sleep current:` header line; without it the line says `not
  measured`, which `check_beacon.sh -s` refuses on a board log;
- `--dry-run` runs it on the simulator's deep-sleep model for ten wake
  cycles.

## 8. What is open

- **The board logs.** The ten-minute always-on log of a SuperMini with an
  SHT40 on GPIO6/GPIO7 (`test/hw/esp32c3/beacon.sh`, then committed as
  `beacon.board.log`), and the deep-sleep variant's with its current. No
  board is attached here; no log has been written for one.
- **The sleep current**, measured by hand: not measured.
- **The deep-sleep variant** (§7): task 59.
- **The 6 KB line** (§3): not met, 18 458 bytes.
- **The board program in the simulator** up to `NoRadio` (§4): task 60b.
