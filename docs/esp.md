# ESP32 images and flashing: `esp_image.c`, `md5.c`, `blobs.c`, `flash_esp.c`, `esp_cmd.c`

The host's half of the ESP32-C3 and the ESP32-C6 (Phase 3, tasks 57 and
58): the application image the second-stage bootloader loads, the
partition table, the blobs a project declares with their hashes in
`mote.lock`, and `mote flash` speaking the ROM loader's serial protocol.
No esptool, no Python, no ESP-IDF: libc, termios and a few hundred lines.

This is the spec of `src/esp_image.c` (the chips, the image writer and
reader, the partition table), `src/md5.c`, `src/blobs.c` (`[c] blobs` and
the `[[blob]]` entries of `mote.lock`), `src/flash_esp.c` (SLIP, the ROM
loader's commands, the flash) and `src/esp_cmd.c` (the commands: `mote
build X.espimg`, `mote flash` for an ESP part). The RV32 backend and the
parts' manifests (tasks 48 and 56) do not exist yet: until they do, the
commands here work on an image description, prebuilt images and a
project's `mote.toml`, and §12 lists the entry points the backend's image
step and `mote flash PROG.mt` will call.

## 0. Sources

Every layout and number below is taken from Espressif's documentation
and sources, never from this implementation's output:

| what | where |
|---|---|
| the image header, extended header, segments, checksum, appended hash | esptool's documentation, "Firmware Image Format" (docs.espressif.com/projects/esptool, `docs/en/advanced-topics/firmware-image-format.rst` at v4.8.1); ESP-IDF's "App Image Format" (docs.espressif.com/projects/esp-idf, api-reference/system/app_image_format) and its `components/bootloader_support/include/esp_app_format.h` at v5.3.1 (`esp_image_header_t`, 24 bytes) |
| what the second-stage bootloader checks in an image | ESP-IDF v5.3.1, `components/bootloader_support/src/esp_image_format.c` (`verify_segment_header`, `should_map`, `should_load`, the checksum seed, `ESP_IMAGE_MAX_SEGMENTS`) |
| chip IDs, mapped regions, magic values, watchdog registers | esptool v4.8.1, `esptool/targets/esp32c3.py`, `esp32c6.py` |
| the partition table | ESP-IDF's "Partition Tables" (api-guides/partition-tables); `components/partition_table/gen_esp32part.py` and `components/bootloader_support/src/flash_partitions.c` at v5.3.1 |
| the flash offsets | ESP-IDF's "Bootloader" (api-guides/bootloader), esptool's `BOOTLOADER_FLASH_OFFSET` |
| the serial protocol | esptool's documentation, "Serial Protocol" (`docs/en/advanced-topics/serial-protocol.rst` at v4.8.1); `esptool/loader.py`, `esptool/cmds.py` |
| the reset sequences | esptool v4.8.1, `esptool/reset.py` (`USBJTAGSerialReset`, `HardReset`) |
| MD5 | RFC 1321 |

## 1. The chips

`esp_chips[]` in `src/esp_image.c` is the one table; nothing else names a
part.

| | ESP32-C3 | ESP32-C6 |
|---|---|---|
| name (`--target`, `chip`) | `esp32c3` | `esp32c6` |
| chip ID (image header) | 5 | 13 |
| IROM (flash-mapped) | 0x42000000–0x42800000 | 0x42000000–0x42800000 |
| DROM (flash-mapped) | 0x3C000000–0x3C800000 | 0x42800000–0x43000000 |
| bootloader's flash offset | 0x0 | 0x0 |
| magic at 0x40001000 | 0x6921506F, 0x1B31506F, 0x4881606F, 0x4361606F | 0x2CE0806F |
| flash frequency codes | 80 MHz 0xF, 40 MHz 0, 26 MHz 1, 20 MHz 2 | 80 MHz 0, 40 MHz 0, 20 MHz 2 |
| `UARTDEV_BUF_NO` (3: USB-Serial-JTAG) | 0x3FCDF07C | 0x4087F580 |
| RTC watchdog: write-protect, config0 | 0x600080A8, 0x60008090 | 0x600B1C18, 0x600B1C00 |
| super watchdog: write-protect, config, key, auto-feed bit | 0x600080B0, 0x600080AC, 0x8F1D312A, bit 31 | 0x600B1C20, 0x600B1C1C, 0x50D83AA1, bit 18 |

The RTC watchdog's key is 0x50D83AA1 on both. Other chips of the family
are in a second table by magic value only (ESP8266, ESP32, ESP32-S2,
ESP32-S3, ESP32-C2, ESP32-H2), so that a wrong chip is refused by its
name (§8.4).

Flash modes: `qio` 0, `qout` 1, `dio` 2, `dout` 3. Flash sizes: `1MB` 0,
`2MB` 1, `4MB` 2, `8MB` 3, `16MB` 4. The defaults are `dio`, `80m`, `4MB`
(the C3 SuperMini's flash).

## 2. The application image

All multi-byte fields are little-endian.

**The header**, 24 bytes:

| byte | field |
|---|---|
| 0 | magic 0xE9 |
| 1 | number of segments, 1 to 16, padding segments counted |
| 2 | SPI flash mode (§1) |
| 3 | high four bits: flash size code; low four bits: flash frequency code |
| 4–7 | entry point |
| 8 | WP pin: 0xEE (disabled; the ROM reads it, the bootloader sets the pin in software) |
| 9–11 | drive settings of the SPI pins: 0 |
| 12–13 | chip ID |
| 14 | minimal chip revision, deprecated: on the C3 the minor revision (`min_rev % 100`), else the major (`min_rev / 100`) |
| 15–16 | minimal chip revision, major × 100 + minor |
| 17–18 | maximal chip revision, major × 100 + minor (0xFFFF: any) |
| 19–22 | reserved: 0 |
| 23 | hash appended: 1 |

**A segment** is 8 bytes of header, the load address and the length of
its data, then the data, padded with zeros to a multiple of 4 (the
bootloader refuses a length that is not, and one of 16 MiB or more).

**Flash-mapped segments.** A segment whose load address is in the chip's
IROM or DROM (§1) is not copied: the bootloader maps the flash pages that
hold it, 64 KB each, so the offset of its data in the file and its load
address must be congruent modulo 0x10000 (the image starts at a multiple
of 64 KB in flash: the app partition's offset, §4). The writer:

1. takes the segments that are not mapped first, in the order given,
   then the mapped ones by rising address;
2. refuses a mapped segment whose address is not a multiple of 4, and two
   mapped segments with a 64 KB page of addresses in common (one flash
   page cannot be both);
3. before a mapped segment whose data would not land congruent, writes a
   **padding segment**: load address 0 (which the bootloader does not
   load: addresses below 0x10000000 are reserved for padding), L zero
   bytes, with L = (address − (position + 16)) mod 0x10000, position
   being where the padding segment's header goes; when L would be 0 it is
   0x10000, so no segment is ever empty;
4. refuses an image of more than 16 segments, padding counted, naming
   `ESP_IMAGE_MAX_SEGMENTS`.

**The footer.** After the last segment, zeros until the length is one
less than a multiple of 16, then the checksum byte: 0xEF XORed with every
data byte of every segment. With "hash appended", the SHA-256 of
everything before it (header, segments, padding, checksum) follows, 32
bytes: the image's length is then 32 more than a multiple of 16.

**The reader** (`esp_image_read`) parses what the writer makes and what
Espressif's tools make: the magic, the segment count, every segment
inside the file with a length that is a multiple of 4, for a known chip
ID the congruence of each mapped segment, the checksum, the digest when
the header says one is appended. What follows the image (a signature
block, a partition's 0xFF) is counted, not read. It reports the first
thing wrong, as `segment 2 at 0x1234 runs past the end of the file`.
A chip ID it does not know is printed as a number, and nothing is known
to be mapped.

**The dump** (`esp_image_print`, golden):

    app.bin: ESP image for the ESP32-C3 (chip ID 5), 3 segments, 65632 bytes
      flash dio, 80 MHz, 4 MB (bytes 2-3: 02 2f); entry 0x42000020; revisions 0.03 to any (byte 14: 3)
      segment 0: 0x3fc80000      16 bytes at 0x000020  loaded
      segment 1: padding      65480 bytes at 0x000038
      segment 2: 0x42000020      64 bytes at 0x010020  mapped (IROM)
      checksum 0x5a (ok)
      sha256 3f…e1 (ok)

`loaded`: copied to RAM by the bootloader; `mapped (IROM)` or `(DROM)`;
`padding`: load address 0 (another address below 0x10000000 reads `not
loaded`). `byte 14` is the deprecated revision field, which images made
before esp-idf v5 use alone. A checksum or digest that is
not the image's reads `(the image's is 0x…)` and is an error.

**The bootloader's header.** A second-stage bootloader is an image of the
same format. The ROM takes the flash mode, size and frequency from bytes
2 and 3 of the image at the bootloader's offset, so `mote flash` sets
them to the project's (§5) in the bytes it writes, as `esptool
write_flash` does, and recomputes the appended digest when there is one
(`esp_image_set_flash`). The blob in the tree is not changed, and the
plan says when the bytes written differ from it.

## 3. An image description: `mote build X.espimg`

Until the backend emits images, an image is made from a description, a
text file of lines (`#` starts a comment):

    chip esp32c3              # or esp32c6
    entry 0x42000020
    flash dio 80m 4MB         # optional: mode, frequency, size (§1)
    revisions 3 any           # optional: min and max, major × 100 + minor; default 0 any
    segment 0x3fc80000 hex 01 02 03 04
    segment 0x3c000020 fill 64 0xa5
    segment 0x42000020 file text.bin

`segment ADDR` takes its bytes from `hex` (bytes on the line), `fill
COUNT BYTE`, or `file NAME` (relative to the description). `mote build
X.espimg [-o OUT.bin]` writes the image (default `X.bin` beside the
description), reads it back and prints its dump; `-o -` prints the dump
only. What is wrong in a description is an error with its line.

## 4. The partition table

At flash offset 0x8000, one 4 KB sector, of which the first 0xC00 bytes
are the table (the rest is left for a signature). An entry is 32 bytes:

| byte | field |
|---|---|
| 0–1 | magic 0xAA 0x50 (0x50AA as a little-endian word) |
| 2 | type: 0 app, 1 data |
| 3 | subtype: app: 0 factory; data: 2 nvs |
| 4–7 | offset |
| 8–11 | size |
| 12–27 | name, zero-padded |
| 28–31 | flags: 0 |

After the entries comes the MD5 entry esp-idf appends and its bootloader
verifies (`esp_partition_table_verify`): 0xEB 0xEB, fourteen 0xFF, then
the MD5 of all the entries before it. The rest of the 0xC00 bytes is
0xFF, which is also the end marker.

Mote writes two entries and nothing else:

| name | type | subtype | offset | size |
|---|---|---|---|---|
| `nvs` | data | nvs | 0x9000 | `[partitions] nvs`, default 0x6000 |
| `factory` | app | factory | 0x10000 | `[partitions] app`, default 0x100000 |

Sizes are multiples of 4 KB; `nvs` ends at or before 0x10000; `factory`
ends inside the flash (`[esp] flash_size`). The reader
(`esp_ptable_read`) takes any table esp-idf's generator makes, up to
`ESP_PT_MAX` = 95 entries, and checks the MD5 entry when there is one.
The dump:

    partitions.bin: ESP partition table, 2 entries, md5 4c…9a (ok)
      nvs      data nvs      0x009000  0x006000 (24 KB)
      factory  app  factory  0x010000  0x100000 (1024 KB)

## 5. A project's `mote.toml`

    [target]
    device = "esp32c3"

    [flash]
    programmer = "esp"

    [esp]
    app = "blink.bin"          # the application image: a file, or a .espimg description
    flash_mode = "dio"         # default
    flash_freq = "80m"         # default
    flash_size = "4MB"         # default

    [partitions]
    nvs = "24 KB"              # default
    app = "1 MB"               # default

    [c]
    blobs = ["vendor/esp32c3/bootloader.bin"]

`[esp] app` is there for as long as no backend makes the image (§12);
an `.espimg` description is built in memory, and its `flash` line must
not disagree with `[esp]`. The second-stage bootloader is the declared
blob whose file name is `bootloader.bin`: none, or two, is an error.
`src/esp_cmd.c` reads these tables with its own small reader; the other
tables are the front end's, which skips `[esp]`, `[partitions]` and
`[c]`.

## 6. Declared blobs and `mote.lock`

A blob is a file the project did not build and Mote does not look into:
the second-stage bootloader today, the radio archives later. `[c] blobs`
lists them, as paths relative to the project directory (not absolute, so
the lock reads the same on every machine); `[c] archives` and `[c]
objects`, the C code the linker reads (docs/link.md §8), are declared
blobs too, hashed and checked the same way. Every command that loads a
project hashes each blob (SHA-256) and compares it with its `[[blob]]`
entry in `mote.lock`, between the `[[dep]]` and the `[[read]]` entries,
sorted by path:

```toml
[[blob]]
path = "vendor/esp32c3/bootloader.bin"
size = 11776
sha256 = "e800f0513c2737c03fe9167636e6be8f5aca12514f73ca6d7f6e5dabd23b4d04"
```

- **No entry yet**: the hash is recorded (the lock is written as before:
  only when the run reports no error, and only when its text changes).
  With `--locked` it is refused instead: `--locked: blob 'PATH' is not in
  mote.lock; run once without --locked to record it`.
- **An entry with another hash**: refused, whatever the command: `blob
  'PATH' is not the file mote.lock records: its sha256 is … (N bytes),
  mote.lock has … (M bytes); if it was replaced on purpose, delete its
  [[blob]] entry from mote.lock`. Nothing is flashed.
- **A blob that cannot be read**, an absolute path, more than
  `BLOBS_MAX` = 48 files (blobs, archives and objects together, docs/link.md §8): errors.

`--dry-run` never writes `mote.lock`: it says `(not in mote.lock yet)`.

The blob in the tree, `vendor/esp32c3/bootloader.bin`, is Espressif's
prebuilt second-stage bootloader for the ESP32-C3; where it came from,
its licence and its hashes are in `vendor/esp32c3/README.md`. It is code
the project does not control running before a Mote image: that is what
the hash in the lock is for. AGENTS.md's "libc only" is about the
compiler's own code; `vendor/` holds declared blobs, never linked into
`mote`.

## 7. The flash plan

| what | offset |
|---|---|
| the second-stage bootloader | 0x0 (the chip's, §1) |
| the partition table | 0x8000 |
| the application image | 0x10000 |

Before anything is sent: the bootloader is an image for this chip that
ends at or before 0x8000, the application is an image for this chip (a
checksum or digest that does not hold is an error) no longer than its
partition, and everything ends inside the flash. `mote flash --dry-run`
prints the blobs' checks, the two dumps and the plan, and opens no port:

    esp: plan for the ESP32-C3, flash dio 80 MHz 4 MB
      0x000000  bootloader.bin         11776 bytes  md5 …  sha256 …  (flash bytes 02 1f -> 02 2f)
      0x008000  partition table         3072 bytes  md5 …  sha256 …
      0x010000  blink.bin                208 bytes  md5 …  sha256 …

## 8. The ROM loader's protocol (`flash_esp.c`)

### 8.1 SLIP

A packet begins and ends with 0xC0; inside, 0xC0 is sent as 0xDB 0xDC and
0xDB as 0xDB 0xDD. The decoder drops the bytes before the first 0xC0
(the ROM's boot text) and empty frames, and refuses a frame longer than
`ESP_MAX_FRAME`. After the first, every 0xC0 both ends a frame and may
start the next, so noise that held a 0xC0 costs one frame that is no
response, not the answer that follows it.

### 8.2 Packets

A command: byte 0 is 0x00, byte 1 the command, bytes 2–3 the length of
the data, bytes 4–7 the checksum field (0xEF XORed with the bytes to
write, for FLASH_DATA; else 0), then the data. A response: 0x01, the
command it answers, the length, a 32-bit value (READ_REG's), then the
data, whose last four bytes are the ROM's status: a flag (0: done) and
an error code, two reserved. A response to another command is skipped
(up to `ESP_SKIP` = 64 of them).

| command | code | data |
|---|---|---|
| FLASH_BEGIN | 0x02 | size to erase, number of packets, packet size, offset, and for the ROM a fifth word 0 (not encrypted) |
| FLASH_DATA | 0x03 | data size, sequence number, 0, 0, then the data |
| FLASH_END | 0x04 | 1 (do not reboot) |
| SYNC | 0x08 | 0x07 0x07 0x12 0x20, then 32 × 0x55 |
| WRITE_REG | 0x09 | address, value, mask, delay in µs |
| READ_REG | 0x0A | address |
| SPI_SET_PARAMS | 0x0B | 0, the flash's size, 0x10000 (block), 0x1000 (sector), 0x100 (page), 0xFFFF (status mask) |
| SPI_ATTACH | 0x0D | 0 (the default pins), and for the ROM a second word 0 |
| SPI_FLASH_MD5 | 0x13 | address, size, 0, 0; the ROM answers 32 ASCII hex digits |
| GET_SECURITY_INFO | 0x14 | none; the answer's bytes 12–15 are the chip ID |

The ROM's error codes are named in messages: 0x05 "the message is
invalid", 0x06 "failed to act on the message", 0x07 "invalid CRC in the
message", 0x08 "flash write error", 0x09 "flash read error", 0x0A "flash
read length error", 0x0B "deflate error".

### 8.3 Into download mode, and out

The C3 SuperMini has no DTR/RTS circuit: the chip's own USB-Serial-JTAG
peripheral reads the CDC line states. `esp_enter_download` is esptool's
`USBJTAGSerialReset`, 100 ms between the steps:

    RTS 0, DTR 0;  100 ms;  DTR 1, RTS 0;  100 ms;
    RTS 1, DTR 0, RTS 1;  100 ms;  DTR 0, RTS 0

(the third step goes through DTR 1 RTS 1, never through 0 0), and
`esp_reset_run` is `HardReset` for a USB port: RTS 1, 200 ms, RTS 0,
200 ms. The lines are set with `TIOCMGET`/`TIOCMSET`; a port that has
none (a pseudo-terminal) is left alone. `MOTE_ESP_LINES=FILE` appends
each state the lines are set to as a line `dtr=D rts=R` to FILE: the
side channel through which the suite's fake board sees them.

### 8.4 The sequence

1. Open the port at 115200 baud (`serial_open`; USB CDC ignores the
   rate). Up to `ESP_CONNECT_TRIES` = 3 times: the reset sequence, then
   up to `ESP_SYNC_TRIES` = 8 SYNCs, each waited for 100 ms. After the
   first answer the input is drained (the ROM answers a SYNC eight
   times). No answer: `no answer to SYNC on PORT: …`.
2. **The chip.** GET_SECURITY_INFO gives its chip ID; a ROM that does
   not answer it with one is asked for the magic value, READ_REG
   0x40001000. A chip that is not the images' is refused before anything
   is written, both named: `the chip on PORT is an ESP32-C6 (chip ID 13),
   and the images are for the ESP32-C3: nothing was written`.
3. **The watchdogs.** READ_REG `UARTDEV_BUF_NO`: when its low byte is 3,
   the ROM talks through the USB-Serial-JTAG and leaves the RTC and
   super watchdogs running, which would reset the chip mid-flash; as
   esptool does, the RTC watchdog is disabled (key to its write-protect
   register, 0 to config0, 0 to write-protect) and the super watchdog
   set to feed itself (key, config |= the auto-feed bit, 0).
4. SPI_ATTACH, SPI_SET_PARAMS with the flash's size.
5. **Each image**, in the plan's order, padded with 0xFF to a multiple
   of 4: FLASH_BEGIN (the ROM erases the range now: its answer is waited
   for 30 s per MB, at least the base timeout), then FLASH_DATA in
   blocks of `ESP_FLASH_BLOCK` = 0x400 bytes, the last padded with 0xFF.
   A block not answered, or answered with an error, is sent again, up to
   `ESP_BLOCK_TRIES` = 3 times in all.
6. **Verify**: SPI_FLASH_MD5 of each image's range (8 s per MB) against
   the MD5 of what was sent. A difference is an error naming both.
7. FLASH_END once, with 1; the ROM need not answer it. Then the reset
   into the application (§8.3).

There is no stub loader and no compressed path. The base timeout is
3 s; `MOTE_ESP_TIMEOUT_MS` overrides it (the suite shortens it).
`MOTE_ESP_TRACE=1` prints a line per command, answer and line state on
stderr.

## 9. `mote flash` for an ESP part

    mote flash PROJECT_DIR [--port PATH] [--dry-run] [--monitor] [--locked]
    mote flash --programmer esp [--target esp32c3] [--port PATH] IMAGE.bin
    mote flash --programmer esp --target esp32c3 0x0=BOOT.bin 0x8000=PT.bin 0x10000=APP.bin

`esp` is a programmer (`--programmer esp`, or `[flash] programmer =
"esp"`); inputs that end in `.bin`, or are `OFFSET=FILE`, select it too.

- **A project** (§5): the three images of the plan.
- **`IMAGE.bin`**: an application image, written at 0x10000 alone. Its
  chip ID names the chip; `--target` must agree.
- **`OFFSET=FILE`**: FILE as it is at OFFSET (a multiple of 4 KB), up to
  `ESP_FLASH_MAX_IMAGES` = 8, ranges not overlapping. The chip is
  `--target`'s, else that of the images among them (they must agree).
  An image at the chip's bootloader offset is not changed in this form.

The port is `--port`, else `MOTE_PORT`, else the only USB CDC port
(docs/flash.md §11). `--dry-run` prints the dumps and the plan (§7) and
opens nothing. `--monitor` after a flash (docs/flash.md §6, §11) reads
the same port with the log table beside the application image
(`APP.fmt`), the decoder unchanged; the USB-Serial-JTAG port stays, or
goes and comes back, across the reset, which the monitor waits for.

## 10. Tests

- `test_esp` (`test/unit/test_esp.c`): MD5 against RFC 1321's suite;
  SLIP and the command packets against bytes written out from §8; the
  image writer's output for both chip IDs against bytes worked out by
  hand from §2, and read back field by field; the padding rule;
  Espressif's own bootloader (`vendor/esp32c3/bootloader.bin`) read:
  its checksum and digest hold under this reader, and its MD5 is the one
  `md5(1)` gave when it was fetched; the partition table against bytes
  from §4; the reader's refusals.
- `test_esp --serve` is the fake ROM loader (`test/unit/fake_esp.h`): a
  pseudo-terminal speaking SLIP, a 4 MB flash array (erased by
  FLASH_BEGIN, written by AND, as NOR flash is), SYNC, READ_REG,
  WRITE_REG, GET_SECURITY_INFO, SPI_ATTACH (required before the flash
  commands), SPI_SET_PARAMS, FLASH_*, SPI_FLASH_MD5; a model of the
  line states (`MOTE_ESP_LINES`): download mode only after §8.3's
  sequence, the application after the reset pulse, when it sends a
  capture of a deferred log; it can be another chip, drop a frame, call
  a checksum wrong, stall, or have a bit that will not program.
- `test/esp.sh`: the dumps and plans against `test/esp/expected/`
  (`UPDATE=1` rewrites them); the blob's refusals; a three-image flash
  read back out of the fake's flash byte for byte; the wrong chip refused
  by name; a dropped frame and a wrong checksum survived, a stall and a
  ROM that never answers timed out, a stuck bit caught by the MD5;
  `--monitor` printing a decoded line from the fake board; the line
  states against esptool's sequence; `test/hw/esp32c3/blink.sh
  --dry-run`.
- `test/esp/esptool.sh`: the same images through `esptool.py image_info`
  when esptool is installed (its checksum and validation hash must read
  valid); skipped with a reason otherwise. Not in the suite.

## 11. Hardware: open

`test/hw/esp32c3/blink.sh [-p PORT]` flashes `test/hw/esp32c3/blink`
(Espressif's bootloader, the table, and a blink for GPIO8 assembled once
by `test/hw/esp32c3/assemble.sh` with LLVM, its source and image
committed) and appends to `test/hw/esp32c3/blink.board.log`. No board has
run it: the reset sequences, the watchdog writes, the ROM's timing and
the blink image itself are from the sources of §0 and have met only the
fake. `--monitor` from a board waits for a Mote program for the part
(task 56).

## 12. For tasks 48 and 56

- The backend's image step calls `esp_image_write` (`src/esp_image.h`)
  with its loadable regions as `struct esp_segment`s and the manifest's
  chip (`esp_chip_by_name`), and writes `PROG.bin` with `PROG.fmt` beside
  it.
- `mote flash PROG.mt` for an ESP part builds that image and calls
  `esp_cmd_flash_project` (`src/flash_esp.h`) with the image's bytes in
  place of `[esp] app`: the blobs' check, the bootloader, the partition
  table, the plan and the flash are then the same. The chip table of §1
  moves into the manifests then (`ESP` beside `UF2` and `SWD`), and
  `[esp] app` goes.
- `blobs_resolve` (`src/blobs.h`) already runs for every project the
  front end loads: a project with `[c] blobs` has them checked by `mote
  check`, `build` and the rest, and their entries kept in the lock the
  comptime pass writes.
- A second-stage bootloader for the ESP32-C6 is not in `vendor/`.
