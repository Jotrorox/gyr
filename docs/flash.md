# mote flash and --monitor — the specification of `src/flash.c`, `src/flash_stk500.c`, `src/uf2.c`, `src/flash_uf2.c`, `src/dap.c`, `src/flash_dap.c` and `src/flash_cdc.c`

This file is the spec of Phase 1's `mote flash` (task 20): building and
checking an image for a programmer, writing it with STK500v1 to an Arduino
running the ArduinoISP sketch (`src/flash_stk500.c`), handing it to
avrdude for a micronucleus USB bootloader (`src/flash.c`), and the
monitor that decodes the deferred log from a serial port (`src/flash.c`,
with the decoder of docs/fmt.md §6). `src/driver.c` holds the command
(`cmd_flash`). Phase 2 (task 26) adds flashing by copy for the parts
whose boot ROM shows a USB drive, the RP2 family: the UF2 file format
(`src/uf2.c`) and the copy to the drive (`src/flash_uf2.c`), §9. Task 43 adds flashing through a
CMSIS-DAP debug probe over SWD (`src/dap.c`, `src/flash_dap.c`), §10, and
the monitor over USB CDC (`src/flash_cdc.c`), §11. The code
follows this file; when they disagree, the code is wrong or this file is
changed first, in the same commit.

doc.pdf: "mote flash — Detects the probe (avrdude-compatible ISP,
picoprobe/CMSIS-DAP, esptool serial, UF2 drag-drop) and programs the
part; --monitor opens the serial console after"; "One toolchain, every
target. Flashing, serial monitor, …"; a device manifest describes "boot
requirements and the default flash tool"; the toolchain's "tools/ — C
code inside the mote binary: … flash protocols". The plan (task 20):
"The STK500v1 protocol as an Arduino running the ArduinoISP sketch speaks
it: open the serial device with termios at 19200 8N1, sync (0x30 0x20),
enter programming mode, read the signature and check it against the
manifest's (so flashing a tiny85 image to a 328P is refused with both
names), write flash in pages with the page size from the manifest, verify
by reading back, leave programming mode … no retries cleverer than three
syncs. … Device detection in Phase 1 is --port /dev/ttyUSB0 or
MOTE_PORT; auto-detection is a later convenience."

Phase 1 deviates in one place: besides STK500v1 it has a second
programmer, micronucleus, for boards (the Digispark) whose ATtiny85
carries that USB bootloader. USB stays out of the compiler: `mote flash`
checks the image and runs the installed avrdude, which speaks the
bootloader's protocol (a child process, `posix_spawnp`; nothing is
linked). doc.pdf's probe detection, CMSIS-DAP, esptool and UF2 are later
phases (the plan: "any backend but AVR, USB or CMSIS-DAP flashing" is not
in Phase 1).

## 1. The command

```
mote flash PROGRAM [--target NAME] [-o OUT.hex] [--port PATH] [--programmer P] [--dry-run] [--monitor [--baud N] [--until TIME]]
mote flash --monitor (TABLE.fmt | PROG.hex) --port PATH [--baud N] [--until TIME]
mote flash PROGRAM|PROG.uf2 [--target NAME] [-o OUT.uf2] [--drive PATH] [--dry-run] [--monitor …]   (a part flashed by copy, §9)
mote flash PROGRAM|PROG.uf2 --programmer cmsis-dap [--probe PATH] [--dry-run] [--monitor …]   (through a debug probe, §10)
```

PROGRAM is the program's `.mt` files, or a project directory, which
stands for its `src/main.mt` (so `src/` is the root module) and names the
image: `mote flash test/hw/attiny85/blink` builds `blink.hex`. (A project
directory is taken this way by every command that builds: `mote build`,
`mote sim`, `mote size`, …) The part is `--target`, else mote.toml's
`[target] device` (docs/manifest.md §13), else the one the program uses
(`use hal.devices.NAME`). A program that names none is one error before
anything is resolved, from `mote flash`, `mote build`, plain `mote size`,
`mote stack` and `mote timing` (`no target part: give --target NAME or
[target] device in mote.toml`; `test/flash/no_part.mt`), not the HAL's
registers undefined one by one; `mote sim` takes the attiny85, the
command line's default part (docs/sim.md §9).

`mote flash PROGRAM`:

1. builds the program as `mote build` does, for the configured clock;
2. chooses the programmer (§2) and checks the image for it (§4);
3. writes the image where `mote build` would (`-o`, else `NAME.hex` in
   the current directory) and its record beside it (`NAME.fmt`: part,
   clock, soft UART and log table, docs/fmt.md §5);
4. prints `mote build`'s bar and what it does, and does it: STK500v1
   itself (§3), micronucleus through avrdude (§4);
5. with `--monitor`, then runs the monitor (§6) on the same port.

`--dry-run` stops before writing anything, file or part: it builds and
checks, prints the bar and what it would do (for `test/hw/attiny85/blink
--programmer stk500v1`: `stk500v1: would write the attiny85 (signature
1E 93 0B) on PORT at 19200 baud: 26 bytes in 1 page of 64, then read them
back to verify`; for its own programmer: `would run: avrdude …`) and exits
0. With `--monitor` it goes on to the monitor with the program's log
table, built and not written: that is how a golden test decodes a capture
(`test/fmt/monitor.mt`).

`mote flash --monitor TABLE.fmt` (or `PROG.hex`, whose record `PROG.fmt`
is beside it, with the baud of its soft UART) runs the monitor alone. A `.fmt` or `.hex` without
`--monitor` is refused: `mote flash` writes programs it builds.

The serial port is `--port PATH`, else `$MOTE_PORT`; without one the
STK500v1 programmer is an error (`no serial port: give --port PATH or set
MOTE_PORT`), and the monitor looks for a USB CDC port (§11.1). micronucleus
needs none.

## 2. Choosing the programmer: `[flash]`

The programmer is `--programmer`, else `[flash] programmer` of mote.toml,
else `uf2` for a part whose manifest has `UF2` (the RP2040: flashed by
copy, §9; or `cmsis-dap` when a probe is there and the boot ROM's drive is
not, §10.7), else `stk500v1`, the default tool of the AVR manifests
(doc.pdf's "avrdude-compatible ISP"; doc.pdf: a manifest describes "the
default flash tool"). A bootloader is a property of a board, not of
a part, so it is said in the project, not in the part's manifest:

```toml
[flash]
programmer = "micronucleus"   # or "stk500v1", "arduino", "uf2", "cmsis-dap", "esp"
bootloader = 0x1780           # where the bootloader starts (micronucleus)
baud = 115200                 # the programmer's rate (stk500v1, arduino)
```

`programmer` must be one of the six (`esp`: an ESP32-C3 or -C6 through its ROM loader,
docs/esp.md §9, which is the spec of that path, of its `[esp]` and `[partitions]` tables and of
`[c] blobs`; `cmsis-dap`: §10; `uf2`: §9; it is refused for a part
whose manifest has no `UF2`, and every other programmer for a part flashed
by copy), `bootloader` an address (decimal
or `0x` hex) and `baud` a rate; another key is an error that names the
table's keys (`test/manifest/clock_bad`). `stk500v1` is an Arduino
running the ArduinoISP sketch (19200 baud), `arduino` a bootloader that
speaks STK500v1 itself, as the Uno's optiboot (115200 baud; avrdude's
name for it is "arduino"): §3. An image for `arduino` or `micronucleus`
runs behind a bootloader, which the backend builds it for
(`program.bootloader`: SP set, docs/avr.md §3, docs/hw.md §9). micronucleus without `bootloader` is an
error at `mote flash` (`micronucleus needs to know where the bootloader
starts: [flash] bootloader in mote.toml, as in bootloader = 0x1780`).

With micronucleus the image keeps vectors 0 to 2 even when it needs no
vector table (docs/avr.md §4): the bootloader moves the `rjmp`s of words
0 and 2 below itself. The backend sees it through `program.micronucleus`,
which the driver sets from the programmer before it builds, so `mote
build` of a micronucleus project makes the same image as `mote flash`
(blink: 32 bytes instead of 26), and it builds the rest of docs/hw.md §4
on it (SP, the reserved bytes, the restart).

## 3. STK500v1 (`src/flash_stk500.c`)

`stk500_flash(opts, image, n, err)`, for an Arduino running ArduinoISP:

1. Open the port: termios, raw, 8N1, at the programmer's rate (`[flash]
   baud`, else 19200 for `stk500v1` and 115200 for `arduino`;
   `serial_open`).
2. Wait `settle_ms` (2000 for `stk500v1`, 50 for `arduino`, or
   `MOTE_STK500_SETTLE_MS` milliseconds, 0 to 60000: the suite's fake
   programmer needs none): opening the port resets an Arduino; ArduinoISP
   starts after the board's bootloader, while optiboot listens for about
   a second right after the reset.
3. **Sync**: `0x30 0x20` (`GET_SYNC`, `CRC_EOP`), answered `0x14 0x10`
   (`INSYNC`, `OK`), at most `STK500_SYNCS` = 3 times, each after
   flushing the input and with `timeout_ms` (500) for the answer. No
   sync: `no sync with the programmer on PORT after 3 attempts (is it an
   Arduino running the ArduinoISP sketch, at 19200 baud?)`.
4. `SET_DEVICE` (`0x42` and 20 bytes): ArduinoISP takes the page size
   (bytes 12–13, big-endian), the EEPROM and flash sizes from it, and its
   device code (0: an AVR, reset active low). Then `ENTER_PROGMODE`
   (`0x50`).
5. `READ_SIGN` (`0x75`): three bytes, compared with the manifest's
   `signature`. A mismatch is refused before anything is written, naming
   both parts: `the part answers with signature 1E 95 0F (atmega328p),
   but the image is for the attiny85 (1E 93 0B); nothing was written`.
   The found part is named from the standard library's device manifests
   (each `hal/devices/NAME` is loaded for its signature; `a part no
   manifest names` otherwise).
6. Chip erase: `UNIVERSAL` (`0x56`) `AC 80 00 00`, 20 ms, and
   `ENTER_PROGMODE` again (what avrdude does: programming flash only
   clears bits, so the part is erased first); not for `arduino`, whose
   bootloader erases each page as it writes it.
7. Write: for each page of the manifest's page size (`flash.page`), from
   address 0 to the end of the image, `LOAD_ADDRESS` (`0x55`, the word
   address, low byte first) and `PROG_PAGE` (`0x64`, length big-endian,
   `F`, the page's bytes; the last page is filled with `0xFF`).
8. **Verify**: for each page `LOAD_ADDRESS` and `READ_PAGE` (`0x74`), and
   every byte compared with what was written; the first difference is
   the error: `verify failed at 0x0047: wrote 0xf4, read back 0xe4`.
9. `LEAVE_PROGMODE` (`0x51`), also after an error once in sync (the
   first error is the one reported).

**optiboot** (the Uno's, 4.4, from `ArduinoCore-avr/bootloaders/optiboot/
optiboot.c`): it answers `GET_SYNC`; takes `SET_DEVICE`'s 20 bytes and
ignores them (its page size is its own); answers `ENTER_PROGMODE` and
every command it does not know with `INSYNC OK` (its default branch);
`READ_SIGN` with the part's signature; would answer `UNIVERSAL` with 0
(no erase, so `arduino` sends none); `LOAD_ADDRESS` takes the word
address; `PROG_PAGE` erases the page and writes it; `READ_PAGE` reads it
back; `LEAVE_PROGMODE` (`Q`) starts the program through a 16 ms
watchdog reset. So the same sequence writes and verifies through it, at
115200 baud. The fake peer of `test/unit/test_flash.c` has an optiboot
mode (115200 only, `SET_DEVICE` ignored, no chip erase accepted, page by
page over an old program).

Every command ends with `CRC_EOP` and its answer must be `INSYNC`, its
data, `OK`; anything else, or nothing within `timeout_ms`, is an error
that names the command (`the programmer did not answer READ_PAGE`).
Nothing is retried but the sync. `mote flash` prints the steps
(`signature 1E 93 0B: the attiny85`, `wrote N bytes in M pages of 64`,
`verified N bytes`).

## 4. micronucleus through avrdude

Before avrdude runs, `micronucleus_check` checks the image against the
bootloader at `B = [flash] bootloader` (micronucleus 1.x, docs/hw.md §2):

- it fits below the six bytes the bootloader keeps below itself (the
  OSCCAL it calibrated and the two vectors it moved): at most `B − 6`
  bytes (0x1780: 6010; avrdude reports 6012 as available, but the
  bootloader writes OSCCAL at `B − 6`);
- its words 0 and 2, the reset and the PCINT0 vector, are `rjmp`s: the
  bootloader moves both below itself, adding an `rjmp`'s offset, and
  puts jumps to itself there (`the image's PCINT0 vector (word 2) is
  0x2411, not the rjmp micronucleus moves below itself`).

Then `mote flash` runs

```
avrdude -c micronucleus -p attiny85 -V -x wait=60 -U flash:w:blink.hex:i
```

`avrdude` is `$AVRDUDE` when set, else found on `PATH`; `-p` is the
manifest's part name (avrdude takes it as written); `-V` because the
bootloader cannot read flash back, which `mote flash` says
(`micronucleus cannot read flash back: the image is not verified`);
`-x wait=60` makes avrdude wait up to a minute for the board to be
plugged in (the bootloader listens only for a few seconds after power-up,
so a board that already holds a program is replugged when avrdude
waits). avrdude's own output goes to the terminal. avrdude failing is an
error with its status (`avrdude failed (exit 1)`); not finding it is
`cannot run avrdude: … (install it, or name it with AVRDUDE)`.

## 5. The serial port

`serial_open(path, baud, write, &tty, err)` (`src/flash_stk500.c`): a
terminal is set raw (no echo, no line discipline, no flow control,
`CLOCAL`), 8N1, at `baud`, which must be one termios names (1200, 2400,
4800, 9600, 19200, 38400, 57600, 115200), and flushed; a FIFO or a
regular file is opened as it is (read-only for the monitor). `serial_read`
waits with `select` (macOS's `poll` does not wait on devices) and reports
the end of the input as -1, a timeout or a signal as 0.

## 6. The monitor

`monitor_run` (the plan: "--monitor then reopens the port at the baud the
program's soft UART declares, reads raw bytes, and decodes the
deferred-log stream … printed with the format string from the table and a
host timestamp"):

- The port is opened at the log table's baud (docs/fmt.md §4), or
  `--baud N`; neither is an error (`the log table names no log UART, so
  its baud is not known: give --baud N`).
- A header line: `# monitor PORT at BAUD baud, log table NAME; times are
  …`.
- Every byte goes through the decoder (docs/fmt.md §6); each record is
  one line, `TIME LEVEL TEXT`, written out at once. With `--frames` the
  stream is std.bytes frames instead (docs/fmt.md §6.1): a line per
  frame, the header says `frames, log table …`, the summary counts
  frames, and without a baud from the table or `--baud` the port is
  opened (and a capture timed) at 115200 (docs/beacon.md §5).
- **The time.** For a terminal or a FIFO it is the host's monotonic
  clock from opening the port, the time a record's first byte was read.
  For a regular file — a capture — there is no arrival time to read, so
  it is the byte's place in the stream at the baud: byte `k` (from 0) at
  `k × 10 / baud` seconds, ten bit times a byte. That is deterministic,
  so a golden test pins it (`test/fmt/monitor.mt`), and it is the time
  the byte would have arrived on a line that sent the capture back to
  back. The header says which.
- It stops at the end of the input (a file read to its end, a FIFO whose
  writer closed it), when `--until TIME` has passed (a number and `ns`,
  `us`, `ms`, `s` or `min`; host time, or capture time for a file; task
  21 reads `--until 10min`), or at SIGINT/SIGTERM. A record cut short is
  reported, then the summary: `# 4 records, 95 bytes dropped; end of
  input` (or `time is up`, `interrupted`).

## 7. Limits

`STK500_SYNCS` (3 syncs), pages of at most 256 bytes, `FLASH_MAX_PARTS`
(16 manifests read to name a signature), at most 16 avrdude arguments.
For UF2 (§9): `UF2_MAX_BLOCKS` (65536 blocks, 16 MiB of data in a file),
`FLASH_MAX_UF2` (16 manifests read to name a family or a Board-ID),
`UF2_TIMEOUT_MS` (30 s for the drive to go). For CMSIS-DAP and the CDC monitor: §10.8, `CDC_WAIT_MS`
(§11.3).

## 8. Tests

| test | what |
|---|---|
| `test/unit/test_flash.c` (`unit:flash` in test/run.sh) | STK500v1 against a fake ArduinoISP and, in its optiboot mode, the Uno's bootloader at 115200 (and no answer at 19200): a child process on the master side of a pseudo-terminal (`posix_openpt`) answers as the sketch does, with a part's flash behind it; the four cases of the plan: a good flash and verify (and programming mode left), a 328P signature refused with both names, no sync after three attempts (a silent peer), a verify failure at the first bad address (the peer flips a bit of 0x0047); and a page size or port that cannot work; `micronucleus_check`: words 0 and 2, the 6010 bytes below 0x1780 |
| `test/flash.sh` (`flash` in test/run.sh) | the micronucleus path with a fake avrdude (`AVRDUDE`, a script that records its arguments): the exact command line for `test/hw/attiny85/blink`, `blink.hex` identical to `mote build`'s, avrdude failing (exit 3), avrdude missing; the monitor reading a FIFO, timed by the host, and an image's record for its baud; and the whole STK500v1 command, `mote flash test/hw/attiny85/blink --programmer stk500v1 --port PTY`, against `test_flash --serve` (the fake ArduinoISP of the unit test, serving a pseudo-terminal): written, verified and left programming mode; and a 328P's signature refused with both names, the found part named from std's manifests |
| `test/hw/attiny85/blink/src/main.mt` | `mote flash --dry-run` of the Digispark blink project: the bar (32 bytes), the micronucleus checks, the avrdude command line |
| `test/fmt/monitor.mt`, `monitor_dropped.mt` | the monitor on a capture (docs/fmt.md §8) |
| `test/manifest/clock_bad` | `[flash]`'s refusals |
| `test/unit/test_uf2.c` (`unit:uf2`) | §9: the writer read back by the reader (every field, the zero padding), each refusal of the reader (a magic, the family flag, another flag, a block count or number, a misaligned or overlapping address, a payload size, a length, a second family), CRC-32/MPEG-2's check value, the drive's checks (found under `/media/USER`, two drives, no `INFO_UF2.TXT`, another Board-ID, a forced drive, the copy, the timeout), and the plan's test: the image `mote build` makes for the RP2040, whose first 256 bytes pass the boot ROM's CRC check, recomputed by a second, table-driven CRC |
| `test/uf2.sh` (`flash:uf2`) | §9 end to end: `mote build` writes `blink.uf2` and `blink.fmt`, `mote flash --dry-run blink.uf2` prints its block table; the file boots in the simulator through the second stage into main (docs/sim_rp2.md §2.1), as its `.bin` and `.hex` do, and a broken CRC is refused; the copy to a fake drive (a background job takes the file and removes the drive, as the boot ROM does), the drive found under `MOTE_UF2_ROOT/media/USER/`, a prebuilt UF2 copied as it is; the refusals: no drive, another part's drive, no `INFO_UF2.TXT`, a read-only drive, a drive that stays (`MOTE_UF2_TIMEOUT_MS`), a UF2 file for another `--target`; with `arm-none-eabi-as`, both second stages' bytes against the GNU assembler's (`test/thumb/boot2/*.S`); `test/hw/rp2040/blink.sh -y` on a fake drive |
| `test/flash/uf2.mt`, `uf2_wrong_part.mt`, `uf2_programmer.mt`, `uf2_avr.mt`, `uf2_rp2350.mt` | §9 as goldens: the dry run's block table (the reader's round trip of the writer) and the copy it would make to `uf2drive` (a directory with an `INFO_UF2.TXT`); an RP2040 image refused on an RP2350's drive, naming both parts; another programmer for the RP2040; `uf2` for an AVR part; the RP2350's own file (family 0xe48bff59, its IMAGE_DEF in the first block) checked against `rp2350drive` |
| `test/hw/rp2040/blink/src/main.mt` | the Pico's blink project's dry run (the hardware step: test/hw/README.md) |

CMSIS-DAP and the CDC monitor's tests are §10.9 and §11.4.

What a board shows is outside the suite: test/hw/ holds the hardware
programs, their checkers and the board's logs (docs/hw.md).

## 9. Flashing by copy: UF2 (Phase 2, task 26)

The plan: "Both appear as a USB mass-storage drive when held in BOOTSEL,
so mote flash on these parts is: write a .uf2 file, copy it to the mounted
drive. That is a file copy and needs nothing." The manifest says a part is
flashed so by `UF2` (docs/manifest.md §16.6): its UF2 family ID, the
Board-ID its drive's `INFO_UF2.TXT` gives, and the drive's volume name
(the RP2040: 0xE48BFF56, `RPI-RP2`, `RPI-RP2`). The RP2350 has a family
per core section (docs/manifest.md §24.10): 0xE48BFF59 for the Arm image,
0xE48BFF5A for the RISC-V one (`--target rp2350-riscv`), the drive the
same (`RP2350`); a UF2 file is matched to its core section by its family
(§9.3), and the list of known parts that names the drive's Board-ID in a
refusal reads both.

### 9.1 The file (`src/uf2.c`)

A UF2 file is 512-byte blocks, each (little-endian words) `0x0A324655`,
`0x9E5D5157`, the flags, the target address, the payload size, the block
number, the number of blocks, the family ID, 476 bytes of data, and
`0x0AB16F30` at its end. **The writer** (`uf2_encode`, through
`thumb_write_uf2`) puts the image's flash from its start (the second
stage's first byte, docs/thumb.md §2) into blocks of 256 data bytes at
256-aligned addresses, flags `0x00002000` (the family field is set), the
part's family, numbered 0..n−1 with n in every block; the rest of the 476
bytes is 0, and the last block's data is padded with zeros to 256 (as the
pico-sdk's `elf2uf2` pads; the boot ROM erases each 4 KB sector it writes
a page to, so the rest of the last sector reads 0xFF). Blink is 3 blocks.

**The reader** (`uf2_read`) checks every field mote relies on and
reports the first that is wrong, naming the block: the length a whole
number of blocks (at most `UF2_MAX_BLOCKS`), both magics and the final
one, the family flag set and no other flag (`not main flash`, a file
container, checksums and extension tags are not written by mote and are
refused), the same family in every block, 256 data bytes, a 256-aligned
address, block k numbered k, the count the file's, and each block's
address above the last one's end (no overlap; gaps are allowed). `mote
sim PROG.uf2` loads a file through it, so what is simulated is the file
that is flashed, and `mote flash` reads every file it writes back
through it before copying.

**The block table** (`uf2_print`) is the reader's dump: `uf2 NAME: N
blocks of 256 bytes, family 0x… (PART)`, then a line per run of
consecutive blocks, `  0xSTART..0xEND  blocks i..j  crc32 0x…`, the CRC
the CRC-32/MPEG-2 (`crc32_mpeg2`: polynomial 0x04C11DB7, from 0xFFFFFFFF,
most significant bit first, no reflection, no final XOR, the boot ROM's
check of its second stage, docs/manifest.md §16.6) of the run's data.

**What `mote build` writes** for a part with `UF2`: `NAME.uf2` (and
`NAME.fmt` beside it, docs/fmt.md §5) when `-o` is not given; `-o X.uf2`,
`X.hex` and `X.bin` pick the format by the extension (docs/thumb.md §11);
`-o X.uf2` for a part without `UF2` is an error.

### 9.2 The drive and the copy (`src/flash_uf2.c`)

`mote flash PROGRAM` on such a part (the programmer `uf2`):

1. builds the image for the part (its second stage first), writes
   `NAME.uf2` (`-o` must end in `.uf2`) and `NAME.fmt`, prints the bar,
   reads the file back (§9.1) and prints its block table;
2. **finds the drive**: `--drive PATH`, else `$MOTE_DRIVE`, else the
   volume (`UF2.volume`) as a directory under `/Volumes/` (macOS),
   `/media/` and `/media/*/` and `/media/*/*/` (Linux: udisks mounts under
   `/media/USER/`), `/run/media/*/`. `MOTE_UF2_ROOT` is a prefix to those
   places (the suite's fake `/`). None: `no RPI-RP2 drive: hold BOOTSEL
   while plugging the board in (it shows the drive), or give --drive PATH
   or MOTE_DRIVE`; two: an error naming both (which board is not
   guessed);
3. **checks it** by its `INFO_UF2.TXT`: its `Board-ID:` line must be the
   manifest's `UF2.board`; another is refused before anything is copied,
   naming the part std's manifests give that Board-ID (`the drive at P is
   the rp2350 (Board-ID: RP2350 in its INFO_UF2.TXT), and the image is for
   the rp2040 (Board-ID: RPI-RP2); nothing was copied`; a Board-ID no
   manifest has is `a part no manifest names`). A directory
   without `INFO_UF2.TXT` (or without a Board-ID in it) is no boot ROM's
   drive and is refused when it was found by looking; a drive given with
   `--drive` or `MOTE_DRIVE` is taken anyway, with a line that says so;
4. **copies** the file to `DRIVE/NAME.uf2` with `open`, `write` (until
   all is written) and `fsync`; an error names the path and errno's text
   (`cannot write P: Permission denied` for a read-only drive);
5. **waits for the drive to go**: the boot ROM writes each block as it
   arrives and reboots into the program after the last, so the volume
   disappears. The directory is polled every 50 ms for up to
   `UF2_TIMEOUT_MS` (30 s; `MOTE_UF2_TIMEOUT_MS`, 0 to 600000, the suite's
   shorter one); still there is an error (`the drive at P is still there
   30.000 s after the copy: the boot ROM did not take the image (is the
   file whole, and for this part?)`). Then `uf2: copied; the drive went`;
6. with `--monitor`, the monitor (§6) on `--port`, as after STK500v1, or
   on the USB CDC port it finds and waits for (§11).

`--dry-run` does steps 1–3 without writing anything (the file is built in
memory and read back) and says what it would copy where, or that the
drive is not mounted (exit 0). `test/flash/uf2.mt` is the golden of the
round trip.

### 9.3 A UF2 file as it is

`mote flash PROG.uf2` copies a UF2 file mote (or another tool) made: it
is read and checked (§9.1), its block table printed, its part found by
its family among std's manifests (`--target` must agree: `PROG.uf2 is for
the rp2040 (UF2 family 0xe48bff56), not the attiny85`), and copied as in
§9.2; with `--monitor` the monitor follows, with `PROG.fmt` beside it.


## 10. Through a debug probe: CMSIS-DAP over SWD (Phase 2, task 43)

The plan: "flash_dap.c: the CMSIS-DAP v1 command set over 64-byte HID
reports read and written on /dev/hidraw* (Linux only in Phase 2; the
device is found by its USB vendor/product strings in /sys/class/hidraw),
SWD line reset and DP / AP register access, halting the core, writing the
image through the AHB-AP into flash by calling the bootrom's flash
functions on the RP2 parts (the ROM lookup table gives their addresses),
verifying, and resetting. This is what lets mote flash work without
BOOTSEL and what mote debug will build on." And from its introduction:
"open / read / write on a device file and still libc-only; macOS probe
support waits for a later phase rather than pulling in IOKit."

`src/dap.c` is layers 1–4 below, `src/flash_dap.c` layer 5 and the
command, `src/dap_gdb.c` the gdb server in front of a probe (docs/
debug.md §12). No part is named in them: what a part answers over SWD and
how its boot ROM flashes it is the manifest's `SWD` (docs/manifest.md
§16.7).

### 10.1 The transport and finding the probe

A CMSIS-DAP v1 probe is a USB HID device: each command is one output
report, each answer one input report, of the probe's packet size (64
bytes on a full-speed probe). On Linux the kernel's hidraw driver makes
each HID interface a device file: a `write` of 1 + 64 bytes (the report ID
0 — the probe's reports are unnumbered — then the report) is one report
out, a `read` returns one report in. That is all mote does with it: open,
write, read, with `select` for the timeout (`DAP_TIMEOUT_MS`, 1 s;
`MOTE_DAP_TIMEOUT_MS` 1 to 60000). The first command goes in a 64-byte
report; DAP_Info's packet size (16 to `DAP_MAX_PACKET` = 1024) is the
report size from then on.

**Which probe**: `--probe PATH`, else `$MOTE_PROBE`, else the sysfs scan
(`dap_choose`): every `SYSFS/class/hidraw/hidrawN` whose
`device/uevent` has a `HID_NAME` (the USB manufacturer and product
strings) containing `CMSIS-DAP` — the CMSIS-DAP convention, which every
debugprobe/picoprobe build follows ("Debugprobe on Pico (CMSIS-DAP)") —
or whose USB interface string or USB device's `product` does. Its device
file is `DEV/hidrawN`. SYSFS is `$MOTE_SYSFS`, else `/sys`; DEV is
`$MOTE_DEV`, else `/dev` (the tests point both at a directory of their
own). The USB device's sysfs directory (the one above with `idVendor`)
is kept: the monitor finds the probe's own CDC port by it (§11.1). Two
probes are an error naming both (`name one with --probe PATH`); none is
`no CMSIS-DAP probe in /sys/class/hidraw (none plugged in, or no HID
interface named CMSIS-DAP)`.

**CMSIS-DAP v2.** Current debugprobe firmware (the Raspberry Pi Debug
Probe, VID 0x2E8A PID 0x000C, and debugprobe on a Pico) speaks CMSIS-DAP
v2 by default: bulk USB endpoints, which hidraw does not show and which
need libusb or the kernel's usbfs with ioctls; mote does not speak them in
Phase 2. A probe with a CMSIS-DAP v1 HID interface (older picoprobe
builds; debugprobe builds that keep the HID interface) works. When the
scan finds a USB device whose product string says CMSIS-DAP but no hidraw
node of it, the error says exactly that: `the USB device 1-3 ("Debugprobe
on Pico (CMSIS-DAP)") is a CMSIS-DAP probe with no HID interface: it
speaks CMSIS-DAP v2 over bulk endpoints only, which mote does not in
Phase 2 …`. test/hw/rp2350/README.md says which firmware to load.

**Off Linux** (macOS) nothing is scanned: without `--probe`/`MOTE_PROBE`
(or `MOTE_SYSFS`) the programmer says `CMSIS-DAP probes are found through
/dev/hidraw, on Linux only in this phase; give --probe PATH or MOTE_PROBE
for a device file that speaks CMSIS-DAP reports`. A device file that is a
terminal, a FIFO or a socket is a **stream** rather than a report device:
a terminal is set raw, and a report is read until its packet's bytes are
in. That is how the suite's fake probe works, on a pseudo-terminal
(§10.9), on any POSIX host.

### 10.2 The commands

`dap_command` sends one command and reads its answer, whose first byte
must echo the command (an earlier, late answer is read past; `0xFF` is
the probe's "unknown command": `the probe does not know DAP_SWD_Sequence
(its CMSIS-DAP is 1.1.0)`). No answer within the timeout: the probe is sent
DAP_TransferAbort, late answers are drained, and a command that changes
nothing when repeated is sent again (up to `DAP_RETRIES` = 3 attempts);
DAP_Transfer and DAP_TransferBlock are not — they come back as a timeout
for the layer above to redo the whole operation, whose first transfer
sets TAR again (§10.3). One command is outstanding at a time (DAP_Info's
packet count is read and reported, not used).

| command | used for |
|---|---|
| `DAP_Info` 0x00 | vendor 0x01, product 0x02, serial 0x03, CMSIS-DAP version 0x04, firmware 0x09, capabilities 0xF0 (bit 0 SWD: required, else `the probe … has no SWD (its capabilities are 0x02)`), packet count 0xFE, packet size 0xFF |
| `DAP_HostStatus` 0x01 | the connected and running LEDs |
| `DAP_Connect` 0x02 / `DAP_Disconnect` 0x03 | SWD mode (port 1) / the end |
| `DAP_TransferConfigure` 0x04 | 0 idle cycles, 64 WAIT retries in the probe, no match retries |
| `DAP_SWD_Configure` 0x13 | one turnaround cycle, no data phase |
| `DAP_SWJ_Clock` 0x11 | `DAP_SWD_HZ`, 2 MHz |
| `DAP_SWJ_Sequence` 0x12 | the wake-up sequences (§10.3) |
| `DAP_SWD_Sequence` 0x1D | the multidrop TARGETSEL write (CMSIS-DAP 1.2 on) |
| `DAP_Transfer` 0x05 | DP and AP registers; CSW, TAR and a DRW access in one |
| `DAP_TransferBlock` 0x06 | DRW in blocks: (packet − 5) / 4 words written, (packet − 4) / 4 read per command |
| `DAP_TransferAbort` 0x07 | after a timeout |
| `DAP_WriteABORT` 0x08 | ABORT = 0x1E: STKERRCLR, STKCMPCLR, WDERRCLR, ORUNERRCLR |
| `DAP_SWJ_Pins` 0x10 | nRESET (`dap_swj_pins`; the Debug Probe has no reset wire, so mote resets through AIRCR, §10.4) |

A transfer's ACK: OK goes on; **WAIT** (after the probe's own 64 retries)
and **FAULT** (a bus error, which sets CTRL/STAT.STICKYERR, after which
every AP access faults until it is cleared) end the operation, which is
redone after `DAP_WriteABORT` clears the sticky errors, up to `DAP_RETRIES`
times more: `the target answered FAULT 4 times running` is the error
after that (an address with no memory behind it). No ACK at all is final:
`the target does not answer a DP access over SWD (no ACK): is it powered,
and are SWDIO, SWCLK and GND wired?`. A parity error is retried.

### 10.3 SWD: the wake-up, the debug port, memory

`dap_connect(target)`: DAP_Connect, the clock and transfer settings, then
on the line (least significant bit first): a line reset (56 ones, 8
zeros), JTAG-to-SWD (0xE79E), a line reset, SWD-to-dormant (0xE3BC),
dormant-to-SWD (8 ones, the 128-bit selection alert 0x19BC0EA2
E3DDAFE9 86852D95 6209F392, 4 zeros, the activation code 0x1A, 12 ones)
and a line reset. That takes any DP to the reset state of SWD: a DPv0/v1
in JTAG or SWD state (the first part), a DPv2 dormant (the alert) or in
SWD state (the line resets). Then on a **multidrop** bus (`SWD.targetsel`
non-zero: the RP2040's two cores' DPs and its rescue DP share SWDIO) the
TARGETSEL write that selects core 0's DP: no target drives its ACK, so it
is a DAP_SWD_Sequence — 8 bits out (0x99: start, DP, write, A = 0xC,
parity, stop, park), 5 cycles in (turnaround, three ACK cycles nobody
drives, turnaround), 33 bits out (the value and its parity) — and two idle
cycles. The first access after a line reset must read **DPIDR**; its
version field (bits 15:12) says the debug architecture: 1 or 2 ADIv5,
3 ADIv6 (the RP2350). Then: ABORT clears the sticky errors; SELECT 0;
CTRL/STAT = CDBGPWRUPREQ | CSYSPWRUPREQ, polled (100 times) until both
ACKs are set; on DPv2 and later TARGETID (DP bank 2) and DLPIDR (bank 3);
and the MEM-AP's IDR, which must be a MEM-AP's (class 0x8).

**Registers.** A DP register is A[3:2] with its bank in SELECT.DPBANKSEL
(CTRL/STAT's address is banked; on ADIv6 DPIDR's too). An AP register on
ADIv5 is SELECT = APSEL << 24 | APBANKSEL, A[3:2]; on ADIv6 an AP is a
base address (the RP2350's core 0: 0x2000) and its registers are at base +
0xD00 + the ADIv5 offset (CSW 0xD00, TAR 0xD04, DRW 0xD0C, IDR 0xDFC),
SELECT = that address with bits 3:0 the DP bank. SELECT and CSW are
written only when they change, and forgotten after any failure.

**Memory** (`dap_read_mem`, `dap_write_mem`): CSW = 0xA2000000 (DbgSwEnable,
privileged data access by the debugger, Secure) with the size (word or
byte) and single increment; TAR; then DRW in DAP_TransferBlock. TAR
increments only within a 1 KB block (`DAP_TAR_WRAP`, ADIv5 C2.2.2), so a
transfer is split at every 1 KB boundary and TAR written again; each such
piece is the unit redone after a WAIT, FAULT or lost answer. Unaligned
ends are written a byte at a time (CSW byte size, the byte in its lane of
DRW) and read as the words around them.

### 10.4 Cortex-M debug

`DHCSR` (0xE000EDF0, writes with the key 0xA05F): halting is C_DEBUGEN |
C_HALT and S_HALT polled; running clears C_HALT (C_MASKINTS, which may
change only while halted, is set first with C_HALT); a step is C_STEP.
Core registers through `DCRSR` (REGSEL: r0–r12, 13 SP, 14 LR, 15 the debug
return address, 16 xPSR, 17 MSP, 18 PSP, 20 CONTROL/PRIMASK; bit 16
write) and `DCRDR`, S_REGRDY polled. **Reset** (`dap_reset`): DEMCR.VC_CORERESET
set to halt or cleared to run, DHCSR read once (that clears a stale
S_RESET_ST), AIRCR = 0x05FA0004 (SYSRESETREQ; the answer may be cut off by
the reset), then DHCSR polled for S_RESET_ST (and S_HALT) within 1 s; the
vector catch is cleared again. `CPUID` (0xE000ED00) gives the part number
(bits 15:4: 0xC60 the Cortex-M0+, 0xD21 the Cortex-M33). The **FPB**
(`FP_CTRL` 0xE0002000, `FP_COMPn` from 0xE0002008): the comparators
(NUM_CODE, bits 7:4 and 14:12; at most `DAP_MAX_FPB` = 8 used) and the
revision (bits 31:28): revision 0 (ARMv6-M's BPU, the M0+'s 4) breaks in
the code region only, `COMP = addr[28:2] | REPLACE (0b01 the lower
halfword, 0b10 the upper) | ENABLE`; revision 1 (ARMv8-M, the M33's 8)
anywhere, `COMP = addr | BE`. The unit is enabled with KEY.

### 10.5 Flashing an RP2 part through its boot ROM

`dap_flash(opts, uf2)`, the part `P` (its manifest's `SWD`, `CORTEX.cpuid`
and flash):

1. **The part check** (the plan: "a wrong-part signature refused"):
   connect as P expects (its TARGETSEL, then DPIDR and TARGETID must be
   P's); halt; read CPUID and the boot ROM's magic at `SWD.rom_at` (and the
   version byte after it). If anything is not P's, nothing is written:
   the probe's part is named by trying each std manifest's SWD identity in
   turn (`DAP_MAX_PARTS` = 16 read), as STK500v1 names a signature (§3):
   `the probe finds the rp2350 (DPIDR 0x4c013477), but the image is for
   the rp2040 (DPIDR 0x0bc12477, TARGETID 0x01002927); nothing was
   written`. (An RP2040 image against an RP2350: the TARGETSEL write is
   ignored by its single DP, whose DPIDR is not the RP2040's. An RP2350
   image against an RP2040: without TARGETSEL nothing answers on the
   multidrop bus, and the RP2040's identity, tried next, does.) A part
   that answers no manifest's identity is `a part no manifest names`; one
   that answers nothing gives the first connection's error.
2. **Reset and halt** at the boot ROM's reset vector (vector catch,
   §10.4), before the boot ROM runs: no program code runs while flashing,
   the clocks and the flash interface are as the reset leaves them, and
   the second core is held by the reset.
3. **The functions.** The halfword at `SWD.table` (0x14) points at the
   boot ROM's function table. With `SWD.flags` 0 (the RP2040, datasheet
   §2.8.3) the table is (code, address) halfword pairs up to code 0, a
   code being two ASCII letters, the first in the low byte ('I' | 'F' <<
   8). With flags (the RP2350, datasheet §5.4) an entry is its code, its
   flags, and a halfword per flag set, in flag order (0x01 RISC-V, 0x04 Arm
   Secure, 0x10 Arm Non-secure, …): the entry with a flag of `SWD.flags`
   (0x0004) is taken, its halfword after one per lower flag set. The table
   is read through the MEM-AP, mote's own lookup (no ROM code runs for it),
   up to 512 entries. `SWD.setup` (the RP2350: `SR` with 1, the boot
   ROM's state reset for this core; `RA`, the flash's address translation
   reset) and the six `SWD.functions` are looked up: connect
   (`connect_internal_flash`, IF), exit XIP (`flash_exit_xip`, EX), erase
   (`flash_range_erase(off, count, block, cmd)`, RE), program
   (`flash_range_program(off, data, count)`, RP), flush (`flash_flush_cache`,
   FC), enter XIP (`flash_enter_cmd_xip`, CX).
4. **A call** (`rom_call`): the trampoline `blx r7; bkpt #0` (b8 47 00 be)
   is written at `SWD.scratch` once; per call r0–r3 are the arguments, r7
   the function (bit 0 set), SP `scratch + DAP_STACK` (0x1000), LR the
   trampoline, the PC the trampoline, xPSR 0x01000000 (Thumb); DFSR
   cleared; the core runs with interrupts masked and must halt within
   `DAP_CALL_MS` (5 s) at the bkpt, `scratch + 2` — else `the boot ROM's
   RE (0x2349) stopped at 0x…, not at the trampoline's bkpt`. The 8 KB at
   `SWD.scratch` (`DAP_SCRATCH`) are the trampoline, the stack below
   0x1000 and one sector's data above it.
5. **Read first**: the setup calls, IF, CX, FC — the flash readable
   through XIP (serial 0x03 reads) — and each 4 KB sector the image's
   blocks touch is read and compared with what it must hold: the blocks'
   bytes, 0xFF elsewhere (what the boot ROM's own UF2 copy leaves).
   `cmsis-dap: 1 sector of 4096 bytes (0x10000000..0x10001000): 1 differs
   from the image, 0 already hold it`. So flashing the same image again
   erases nothing (kind to the flash, and quick).
6. **Write**: EX, then for each sector that differs: RE (the sector's
   offset, 4096, `SWD.block` 65536, `SWD.block_cmd` 0xD8: with a count
   below the block size the ROM erases the 4 KB sector), its bytes written
   to `scratch + 0x1000`, RP (offset, that address, 4096); then FC and CX.
7. **Verify**: every touched sector read back through XIP and compared:
   `verify failed at 0x10000105: wrote 0x0b, read back 0x00`, or
   `cmsis-dap: verified 4096 bytes in 1 sector by reading them back`.
8. **Reset and run** (vector catch off), DAP_Disconnect.

Each step prints a progress line (`cmsis-dap: the rp2040 (DPIDR …, CPUID
0x410cc601, boot ROM version 3)`, `reset and halted at its reset vector`,
`boot ROM functions IF 0x… …`, the sectors, `erased and programmed`, the
verify, `reset: the rp2040 runs the image`).

**Assumptions not checked on hardware** (they are the manifests', and
test/hw/rp2350/probe.sh checks them on a board): the RP2350's DPIDR
0x4C013477 and TARGETID 0x00040927, its single (not multidrop) SW-DP and
core 0's AHB5-AP at 0x2000 (OpenOCD's rp2350.cfg uses `-ap-num 0x2000`);
its boot ROM's magic 'M' 'u' 2 at 0x10, the table pointer at 0x14 and the
flagged entries with one halfword per flag; `SR` with 1 and `RA` being
enough before the flash functions after a reset (what OpenOCD's rp2xxx
driver calls); the flash functions' codes and signatures being the
RP2040's; and that the RP2350's flash reads back through XIP at
0x10000000 after CX. On the RP2040 (datasheet §2.3.4.2, §2.8.3) the
identity and the ROM table are documented; that SYSRESETREQ with vector
catch halts core 0 at the boot ROM's reset handler with core 1 held is
what OpenOCD relies on too.

### 10.6 The plan of a dry run

`--dry-run` opens nothing: it builds, reads the UF2 file back, prints its
block table and then the plan (`dap_flash_plan`):

```
cmsis-dap: would flash through the probe /dev/hidraw7
  connect over SWD (multidrop TARGETSEL 0x01002927); check DPIDR 0x0bc12477, TARGETID 0x01002927, the CPUID part 0xc60 and the boot ROM's magic 4D 75 01 at 0x10
  halt at the reset vector; call the boot ROM's IF CX FC through a trampoline at 0x20000000
  compare 1 sector of 4096 (0x10000000..0x10001000) with the image; erase and program those that differ (EX RE RP FC CX)
  read every sector back to verify; reset and run
```

With no probe found it says `cmsis-dap: no probe (WHY); with one, it
would` and the same plan, and exits 0; an ambiguous choice (two probes, a
v2-only probe) is an error.

### 10.7 The programmer `cmsis-dap`

`--programmer cmsis-dap`, or `[flash] programmer = "cmsis-dap"`, for a part
whose manifest has `SWD` (an AVR part: `the attiny85 has no SWD in its
manifest: a CMSIS-DAP probe flashes the Cortex-M parts`). `mote flash
PROGRAM` builds the image as for `uf2` (§9.2 step 1: `NAME.uf2` and
`NAME.fmt` written, the file read back and its table printed) and hands
the blocks to `dap_flash`; `mote flash PROG.uf2 --programmer cmsis-dap`
flashes a UF2 file as it is, its part found by its family. **When nothing
names a programmer** on a part with both `UF2` and `SWD`: the boot ROM's
drive when it is mounted (`uf2`, §9.2), else a probe when one is there
(given or found), else `uf2` with its message (`no RPI-RP2 drive: hold
BOOTSEL …`). So a board in BOOTSEL is copied to, and one wired to a probe
is flashed through it, with no flag. Exit codes as for the other
programmers: 0 written and verified (or a dry run), 1 any error.

### 10.8 Limits

`DAP_MAX_PACKET` (1024 bytes), `DAP_RETRIES` (3), `DAP_TIMEOUT_MS` (1 s),
`DAP_CALL_MS` (5 s per boot ROM call), `DAP_MAX_PROBES` (8 listed by the
scan), `DAP_MAX_PARTS` (16 manifests read to name a part), `DAP_MAX_FPB`
(8 comparators), `DAP_TAR_WRAP` (1 KB), `MF_MAX_ROMCALLS` (4 setup calls),
512 ROM table entries. Not in Phase 2: CMSIS-DAP v2 (bulk), macOS and
Windows device discovery, high-speed HID probes whose report is not 64
bytes before DAP_Info is answered, pipelining several commands (DAP_Info's
packet count), SWO, JTAG, flashing a part without a boot ROM's flash
functions (no flash algorithm is loaded into RAM).

### 10.9 Tests: the fake probe and the fake part

No probe and no board are connected where the suite runs, so the probe and
the part are faked at the level the host speaks to — and the part's CPU is
not faked at all. `test/unit/fake_dap.h` is:

- **a CMSIS-DAP v1 command processor** (`fk_command`): DAP_Info (vendor
  "Raspberry Pi", product "Debugprobe on Pico (CMSIS-DAP)", version 1.3.0,
  capabilities and packet size configurable), the commands of §10.2, and
  a refusal of requests longer than its packet;
- **an SWD target at the DP/AP level**: the line's states (dormant at
  power-up, SWD, the reset state after a line reset; the selection alert
  and activation code, SWD-to-dormant and line resets decoded bit by bit
  from DAP_SWJ_Sequence), the multidrop TARGETSEL decoded from
  DAP_SWD_Sequence (the RP2040: nothing answers before it; the RP2350
  ignores it), DPIDR, CTRL/STAT's power-up handshake, TARGETID, DLPIDR,
  SELECT, ABORT and the sticky error, the MEM-AP (ADIv5 AP 0, or ADIv6 at
  0x2000) with CSW, TAR (the 1 KB wrap), DRW's sizes and byte lanes, IDR;
- **behind the MEM-AP, the part itself**: the tree's Cortex-M simulator
  (`src/sim_cm.c`) on the part's machine from its manifest
  (`driver_cm_machine`, every peripheral model), plus a boot ROM written
  in the fake: the vector table, the magic and version, the function
  table laid out as the real one is (the RP2350's with RISC-V, Arm Secure
  and Arm Non-secure halfwords and a decoy without a Secure entry), and
  the flash functions modelled in C at their Secure entries (IF, EX, RE,
  RP, FC, CX, SR, RA: erase to 0xFF, program as NOR flash does — bits clear
  only — with the call order checked: no erase in XIP mode, whole pages,
  data in SRAM); the core executes the host's trampoline, the `blx`, and
  the return to the `bkpt` for real. DHCSR (halt, run, step — core 0's:
  with core 1 launched the simulator steps until core 0 has executed an
  instruction; a `bkpt` or an FPB match halts before the instruction,
  DFSR set), DCRSR/DCRDR onto
  the simulator's registers, DEMCR's vector catch, AIRCR's SYSRESETREQ (a
  new simulator with the flash kept: halted at the boot ROM's reset
  handler, or booted — the boot modelled as the simulator's boot ROM
  start, docs/sim_rp2.md §2), CPUID, the FPB (4 comparators revision 0, or
  8 revision 1). The flash reads through the MEM-AP only in XIP mode;
- **faults**: WAIT for the next N AP accesses, FAULT with the sticky
  error, a request never answered, a stuck flash bit, no SWD, a CMSIS-DAP
  1.1 probe (no DAP_SWD_Sequence), a reset request ignored;
- **the probe's UART bridge**: the part's log UART decoded by the
  simulator (`cms_log_uart`) and its bytes written to a second
  pseudo-terminal, the fake CDC port.

| test | what |
|---|---|
| `test/unit/test_dap.c` (`unit:dap`) | in process, through `dap_open_xfer`: DAP_Info, no SWD, a packet size out of range, an unknown command, an oversized request; the connection to both parts (dormant, then again from SWD; no TARGETSEL on the multidrop bus; CMSIS-DAP 1.1), DPIDR, TARGETID, DLPIDR, IDR, a wrong AP; 3001 bytes unaligned across two TAR wraps with packets of 64, 32 and 512 bytes; WAIT, FAULT (sticky, in a block), a lost request (a transfer redone, an idempotent command resent), a FAULT and a WAIT that stay; halt, reset-halt at the reset vector, registers, a step, the FPB on both revisions, a `bkpt`, a reset that never comes; the flash on both parts: written and read back out of the fake's flash, again with nothing erased, one sector changed, a stuck bit caught by the verify, the other part's image refused naming both, a missing ROM function, a CPUID mismatch, a block outside the flash, a part no manifest names, the dry run's plan; the sysfs scan (a probe and a keyboard, the probe's tty, two probes, a v2-only probe, none, `--probe` and `MOTE_PROBE` first) and `cdc_choose` |
| `test/dap.sh` (`flash:dap`) | `test_dap --serve` on a pseudo-terminal, for the RP2040 and the RP2350: the gate, the ws2812 example (`std/drivers/ws2812/examples/two_cores.mt`, docs/hw.md §14), flashed by `mote flash --programmer cmsis-dap --probe PTY`, the part's flash dumped and compared byte for byte with `mote build -o two_cores.bin`; flashed again with `0 differ`; the other part's image refused, nothing written; `--monitor --port CDC` after a flash printing frame logs from the simulated part — the rehearsal's (`test/rp2040/gate`, a frame every 2 ms on UART0), since the gate logs one every 16 ms of the part's time and the fake under the sanitizers runs the part thousands of times slower than real time; WAIT, FAULT and a lost request survived; a stuck bit caught; a probe without SWD; `mote debug --gdb 0 --probe PTY` with test_rsp's breakpoint at `two_cores.mt:58`, a line of core 0's animate task (§12 of docs/debug.md); `test_dap --rsp` against the same server: every FPB comparator taken and the next refused (`E0e`), an interrupt (0x03) during a continue (`S02`), memory where there is none (`E01`), a detach; `mote debug` finding the probe through `MOTE_PROBE` and running a stand-in debugger on its server; the CDC monitor (§11.4); no probe found, and off Linux |
| `test/flash/dap.mt`, `dap_rp2350.mt`, `dap_avr.mt` | the dry run's plan for each part; `cmsis-dap` refused for an AVR part |

What a real probe and board show is test/hw/rp2350/probe.sh's (docs/hw.md):
flashing and verifying the ws2812 example through a debugprobe on Linux,
the wrong-part refusal against a Pico 2, `--monitor` over the probe's CDC
port and the `mote debug` session.

## 11. The monitor over USB CDC (Phase 2, task 43)

The plan: "--monitor learns USB CDC: /dev/ttyACM* through the same termios
code as Phase 1, with the deferred-log decoder unchanged." A USB CDC ACM
device (the debugprobe's UART bridge, or a part's own USB serial) is a
terminal like a USB serial adapter: `serial_open`, raw, 8N1. What differs
in practice, and what `src/flash_cdc.c` and `monitor_run` do about it:

### 11.1 Which port

`--port PATH`, else `$MOTE_PORT`, else (`cdc_choose`):

1. the probe's own UART bridge: when a CMSIS-DAP probe is given or found
   (§10.1), the tty in `SYSFS/class/tty/` whose device is under the same
   USB device as the probe's HID interface (the debugprobe's CDC interface
   beside its CMSIS-DAP one): `DEV/ttyACMn`;
2. else the only `ttyACM*` (Linux) or `cu.usbmodem*` (macOS) in DEV
   (`$MOTE_DEV`, else `/dev`); two or more are an error naming them;
   none is `no serial port: give --port PATH or set MOTE_PORT (no USB CDC
   port, /dev/ttyACM* or /dev/cu.usbmodem*, is there)`.

### 11.2 The lines and the baud

A CDC ACM device often sends only while DTR is asserted (pico-sdk's
`stdio_usb` counts a host as connected by DTR), so after opening a
terminal the monitor asserts DTR and RTS (`TIOCMBIS`; refused quietly by
a pseudo-terminal or a FIFO). Opening resets nothing: unlike an Arduino's
USB serial chip, neither the debugprobe nor an RP2's own USB resets the
part on DTR; but pico-sdk's `stdio_usb` reboots into BOOTSEL when the
host sets 1200 baud, so the monitor never opens a port at 1200 (its baud
is the log table's, docs/fmt.md §4, or `--baud`). The baud means nothing
to a part's own CDC; on the probe's UART bridge it is the UART's rate,
so `--baud` stays.

### 11.3 The port that goes away

After a flash or a reset a part's own USB device re-enumerates, and a
probe that is re-plugged takes its tty with it: the device node goes and
comes back. So for a terminal:

- **not there yet** at the start: when the port names a device (under
  `/dev/` or `$MOTE_DEV`), was found (§11.1), or `MOTE_MONITOR_WAIT_MS` is
  set, the monitor waits for it (`# waiting up to 10.000 s for PORT`),
  polling every 50 ms;
- **a hang-up** (`read` at its end, `EIO`): the record being read is cut
  short and reported (docs/fmt.md §6), the decoder starts again (its
  totals kept), `# PORT went away at T s; waiting up to 10.000 s for it`;
  every 50 ms the path is tried, a node that is still the dead one (its
  first read ends at once) is closed again, and `# PORT is back at T s`
  when one reads. The decoder then resynchronises as docs/fmt.md §6
  defines (bytes that start no record are skipped). Not back within the
  wait (`CDC_WAIT_MS` = 10 s; `MOTE_MONITOR_WAIT_MS` 0 to 600000), or
  `--until` passing first, ends the monitor (`the port went away`, `time is
  up`).

A FIFO and a capture file end at their end as before (§6); host times run
on across a gap. Partial reads at any boundary are the decoder's business,
which is byte by byte and unchanged.

### 11.4 Tests

`test/dap.sh` step 7: `test_dap --cdc LINK CAPTURE MODE WATCH` makes a
pseudo-terminal, links `DEV/ttyACM0` to it, and once the monitor's output
shows it listening writes CAPTURE (the gate's log bytes, from the fake
part's UART bridge in step 4) one byte at a time, in one burst, or half,
then removes the link, closes the pty, makes a new one, links it again and
writes the rest once the monitor says it is back. Before it closes a pty
it waits until the monitor has read every byte written to it (`FIONREAD`
on the slave side at 0, at most 30 s), and the monitor runs with
`MOTE_MONITOR_WAIT_MS` 0 (3000 for the third) and `--until 40s` as a
ceiling only, so each case ends when the port goes for good, not on a
clock a loaded machine could beat. `mote flash --monitor
gate.fmt` with no `--port` finds the port in `MOTE_DEV`; its lines (times
left out) must equal the capture decoded as a file for the first two, and
for the third every frame log must be one of the capture's with at most
two missing (the record cut by the gap, and one read across it).
`test/unit/test_dap.c` covers `cdc_choose` and the probe's tty by sysfs.
