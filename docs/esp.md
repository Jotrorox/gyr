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
build X.espimg`, `mote flash` for an ESP part), and in §13 of
`src/esp_secure.c` (images signed for Secure Boot V2: `mote build
--secure`, `mote flash --secure`). The RV32 backend and the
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

`[esp] app` names a prebuilt image or description; a project without it
builds `src/main.mt` (§12). An `.espimg` description is built in memory, and its `flash` line must
not disagree with `[esp]`. The second-stage bootloader is the declared
blob whose file name is `bootloader.bin`: none, or two, is an error.
`src/esp_cmd.c` reads these tables with its own small reader; the other
tables are the front end's, which skips `[esp]`, `[partitions]` and
`[c]`. `[secure] key = "PATH"` names the signing key of `--secure`
(§13.4).

## 6. Declared blobs and `mote.lock`

A blob is a file the project did not build and Mote does not look into:
the second-stage bootloader today, the radio archives later. `[c] blobs`
lists them, as paths relative to the project directory (not absolute, so
the lock reads the same on every machine); `[c] archives` and `[c]
objects`, the C code the linker reads (docs/link.md §8), and `[c]
symbols`, the symbol files it reads (docs/link.md §11), are declared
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
  `BLOBS_MAX` = 48 files (blobs, archives, objects and symbol files
  together, docs/link.md §8): errors.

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

**Out, after a BOOT-button entry** (`reset_into_app`). On the
USB-Serial-JTAG, RTS is a core reset, which does not sample the
strapping pins again (esptool v5.6.0's `docs/en/esptool/advanced-options.rst`:
"a chip that entered download mode manually may remain there"). A C3
plugged in with its BOOT button held (GPIO9 low) therefore stayed in
download mode after `HardReset`, its application not started, until it
was plugged in again (seen on a SuperMini, 2026-11-18). So on the
USB-Serial-JTAG (§8.4's step 3 saw `UARTDEV_BUF_NO` 3), right after the
watchdogs, while the ROM answers, READ_REG `GPIO_STRAP` (the chip's
`strap_reg`: 0x60004038 on the C3, ESP-IDF's `gpio_reg.h`; logged as
`esp: GPIO_STRAP 0x0004: the chip was strapped into download mode (its
BOOT button)`): when its SPI-boot bit (`strap_boot`, bit 3,
GPIO9: ESP-IDF's `boot_mode.h` `IS_1XXX`) is 0, the chip was strapped
into download mode and is reset by the RTC watchdog instead, as esptool's
`ESP32C3ROM.watchdog_reset` (`esptool/targets/esp32c3.py`) writes it:

    WRITE_REG RTC_CNTL_WDTWPROTECT 0x600080A8 = 0x50D83AA1   (the key)
    WRITE_REG RTC_CNTL_WDTCONFIG1  0x60008094 = 2000         (the timeout, slow-clock cycles)
    WRITE_REG RTC_CNTL_WDTCONFIG0  0x60008090 = 0xD0000102   (wdt_en, stage 0 action 5, bit 8, width 2)
    WRITE_REG RTC_CNTL_WDTWPROTECT 0x600080A8 = 0            (the lock; its answer may not come)
    then 500 ms

a system reset, which samples the straps again (the button is released
by then) and boots the application; the line states do not move. The
choice follows esptool's own for a chip on its USB port
(`ESP32S3ROM.hard_reset`: the watchdog when the strap says download mode,
RTS otherwise); esptool leaves the C3 to `--after watchdog-reset`, which
`mote flash` does not need, since it reads the strap itself. A refused
or unanswered READ_REG (Secure Download Mode, where esptool also falls
back) or a refused write leaves the RTS reset. The C6 has no
`strap_reg`: esptool's `ESP32C6ROM.watchdog_reset` falls back to RTS
("the USB-Serial/JTAG controller can cause the port to disappear"), so a
strapped C6 stays in download mode, as with esptool. None of these
addresses is in an eFuse window (§14.5). The log's last line names the
reset: `reset into the application (RTS)` or `(the RTC watchdog: GPIO_STRAP
0x0004 says the chip was strapped into download mode, which an RTS reset
keeps)`. `mote fuse --read` ends the same way (§14.3).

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
7. No FLASH_END: to the ROM loader it means leaving the loader for the
   application, after which it answers nothing (a C3 never answered it;
   esptool's `write_flash` does not send it to the ROM: "it causes the
   loader to exit and run user code"). Then the reset into the
   application (§8.3).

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
  a checksum wrong, stall, or have a bit that will not program. With
  `--strapped` it was plugged in with BOOT held: `GPIO_STRAP` (C3 only)
  reads 0x0004, the RTS reset is a core reset that keeps download mode,
  and the RTC watchdog, armed by CONFIG0's `wdt_en` with the key in place
  and a CONFIG1 timeout, resets the system 15 ms later into the
  application (the straps sampled again); its report then gives the
  strap reads and the watchdog's CONFIG1 and CONFIG0.
- `test/esp.sh`: the dumps and plans against `test/esp/expected/`
  (`UPDATE=1` rewrites them); the blob's refusals; a three-image flash
  read back out of the fake's flash byte for byte; the wrong chip refused
  by name; a dropped frame and a wrong checksum survived, a stall and a
  ROM that never answers timed out, a stuck bit caught by the MD5;
  `--monitor` printing a decoded line from the fake board; the line
  states against esptool's sequence; after a BOOT-button entry
  (`--strapped`, §8.3) the strap read before the first write, no
  FLASH_END sent (the fake's ROM loader, like a C3's, leaves at FLASH_END
  and answers nothing after it), the watchdog's exact writes, the
  application running and no line moved after the flash (`flash_strapped.txt`,
  `flash_strapped_report.txt`), `mote fuse --read` reset the same way,
  and a strapped C6 reset by RTS and left in download mode;
  `test/hw/esp32c3/blink.sh --dry-run`.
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
(task 56). `test/hw/esp32c3/accel.sh` is the accelerators' self-test
(docs/accel.md §9): its board run waits for that image step too.

## 12. The backend's image (Phase 3 task 56)

- **`mote build`** for an ESP part (a RISC-V part whose manifest's name
  is in the chip table of §1) writes, beside `PROG.hex`, `PROG.fmt` and
  `PROG.elf`, the application image `PROG.bin` (`-o X.bin`: the image
  alone), and prints its dump after the bar. `esp_cmd_app_image`
  (`src/esp_cmd.c`) calls `esp_image_write` with a segment per run of the
  RV32 image (docs/rv32.md §2.1): on the C3 the flash data at its `drom`
  address (DROM), then the code at RISCV.boot (IROM) behind a padding
  segment, as ESP-IDF's images have one; on the C6 one IROM segment. The
  DROM segment is never left out where the part reads flash data through
  a data window: Espressif's bootloader maps that window and enables its
  bus from it, so a program without flash data gets one word of zeros
  there. `.data` and `.ramtext` stay in flash and the startup copies them
  (no loaded segment). Entry RISCV.boot, flash `dio 80m 4MB`, revisions
  0.00 to any.
- **`mote flash PROJECT`** of a project with `src/main.mt` and no `[esp]
  app` builds the program, writes `NAME.bin`, `.fmt` and `.elf` in the
  current directory (not with `--dry-run`), and calls
  `esp_cmd_flash_project` with the image's bytes: the blobs' check, the
  bootloader, the partition table, the plan and the flash are the same;
  `--monitor` then decodes `NAME.fmt`, the console's log among them. A
  `.mt` outside a project is refused (the bootloader is a project's
  blob): `mote build -o NAME.bin` and `mote flash --programmer esp
  NAME.bin` write the application alone. `[esp] app` stays for prebuilt
  images and descriptions. `test/hw/esp32c3/mote_blink/` is such a
  project, `test/hw/esp32c3/blink.sh` flashes it (`--hand`: the image
  assembled by hand).
- The chip table of §1 has not moved into the manifests yet (`ESP`
  beside `UF2` and `SWD`): the backend looks a part up in it by name.
- `blobs_resolve` (`src/blobs.h`) already runs for every project the
  front end loads: a project with `[c] blobs` has them checked by `mote
  check`, `build` and the rest, and their entries kept in the lock the
  comptime pass writes.
- A second-stage bootloader for the ESP32-C6 is not in `vendor/`.

## 13. Signed images: Secure Boot V2 (`esp_secure.c`)

Task 67's second step: an image with its signature sector, made on the
host, flashed, and booted by an unfused board like an unsigned one. This
section is the spec of `src/esp_secure.c` and of `--secure` in
`src/esp_cmd.c`. The block itself (its layout, RSASSA-PSS, the key
digest) is docs/crypto.md §7; here is where it goes and what it covers.
Nothing in this section, and nothing in `src/`, writes an eFuse: reading
them is task 67's first step and burning them its third.

### 13.1 Sources

| what | where |
|---|---|
| the sector, "secure padding", which images are signed, the eFuses | ESP-IDF Programming Guide for the ESP32-C3, "Secure Boot V2" (`docs/en/security/secure-boot-v2.rst` at v5.3.1) |
| what the signer does with a file: the 0xFF padding to 4 KB, up to three blocks, appending | esptool v4.8.1, `espsecure/__init__.py` (`sign_secure_boot_v2`, `validate_signature_block`, `verify_signature_v2`) |
| the padding segment of an application | esptool v4.8.1, `esptool/bin_image.py` (`ESP32FirmwareImage.save`, `secure_pad == "2"`: what `elf2image --secure-pad-v2` does) |
| what the second-stage bootloader hashes and where it looks for the block | ESP-IDF v5.3.1, `components/bootloader_support/src/esp_image_format.c` (`process_appended_hash_and_sig`, `verify_secure_boot_signature`) |
| the partition table is not signed under V2 | ESP-IDF v5.3.1, `components/partition_table/CMakeLists.txt` (signed only with `CONFIG_SECURE_SIGNED_APPS_ECDSA_SCHEME`, Secure Boot V1's) |
| the eFuse fields and key purposes of §13.8 | ESP-IDF v5.3.1, `components/efuse/esp32c3/esp_efuse_table.csv`, `components/efuse/esp32c3/include/esp_efuse_chip.h` |
| the same fields with their write- and read-protect bits, and how a digest is burned | esptool v4.8.1, `espefuse/efuse_defs/esp32c3.yaml`, `espefuse/efuse/esp32c3/fields.py` (`EfuseKeyPurposeField.KEY_PURPOSES`), `espefuse/efuse/esp32c3/operations.py` (`burn_key`, `burn_key_digest`); read from the installed package of §13.9's cross-check |

### 13.2 A signed image

    content | block 0 | [block 1 | block 2] | FF … to 4096

The **content** is what the signature covers; it is a multiple of 4096
bytes, so that the sector "starts on a 4 KB aligned boundary and has a
flash sector of its own". The image's own footer does not change its
meaning: the checksum byte and the appended SHA-256 (§2) are still those
of the header and the segments, and the signature's digest is taken over
the whole content, that digest included ("we calculate the signature
hash over the whole file, which includes any 'simple' hash appended to
the image", `esp_image_format.c`). An unfused chip's ROM and a bootloader
built without Secure Boot read an image by its header and segments and
never look at what follows: a signed image boots there as the unsigned
one does. That is the claim a board has to confirm (§13.9).

The content of an unsigned image (`esp_secure_content`):

- **An image with a flash-mapped segment** (an application) gets
  *secure padding*: "the application image is padded to the flash MMU
  page size boundary to ensure that only verified contents are mapped".
  As `elf2image --secure-pad-v2` does it, the padding is inside the
  image: one more padding segment (load address 0, zeros) after the last
  segment, of the length that makes the image, footer and digest
  included, end on a multiple of 64 KB. With `end` the offset after the
  last segment:

      L = (0x10000 − ((end + 8) mod 0x10000) − 16 − 32) mod 0x10000

  (8: the segment's header; 16: the checksum's block; 32: the digest).
  The segment count goes up by one, the checksum byte stays (zeros XOR
  to nothing), the appended SHA-256 is computed again. esptool writes an
  empty segment when L is 0; mote writes none that is empty and takes
  0x10000 then. An image that already ends on a multiple of 64 KB is
  left as it is. Refused: an image without an appended SHA-256 (esptool:
  "secure_pad only applies if a SHA-256 digest is also appended"), and
  one that has `ESP_IMAGE_MAX_SEGMENTS` segments already.
- **An image with none** (a second-stage bootloader: every segment is
  loaded into RAM) is followed by 0xFF up to the next multiple of 4096,
  as `espsecure.py sign_data --version 2` pads a file, and as the
  bootloader hashes it ("End of the image needs to be padded all the way
  to a 4KB boundary, after the simple hash").
- Bytes that follow an unsigned image must be 0xFF (what `--pad-to-size`
  leaves); they are dropped and the padding made again. Anything else
  is refused. The image's checksum and digest must hold.

**Signing** (`esp_secure_sign`): the content, then a sector of 0xFF with
block 0 at its start: `rsa_sb2_block` for the SHA-256 of the content.
**Appending** (key rotation): an image that is signed already gets its
next block, at 1216 and at 2432, for the same content. Refused, each by
name: a fourth block (`RSA_SB2_BLOCKS` = 3), a key one of the blocks
already holds, and a sector with a block that does not verify (nothing
is added to a signature that is not one).

A file **is signed** (`esp_secure_read`) when its length is a multiple of
4096, the image ends at or before its last 4096 bytes, and those begin
with the magic byte 0xE7. The blocks are the slots from the first up to
the first one that begins with 0xFF. Each is checked with
`rsa_sb2_verify` against the SHA-256 of the bytes before the sector
(format, CRC, R and M′, the digest, the signature); the bytes after the
last block must be 0xFF. A block the ROM would skip as "invalid" (a
wrong CRC) is an error here, not a skipped block: this is a verifier
for what mote and `espsecure` write.

Only RSA-3072 blocks (version 0x02) are made and verified. The ESP32-C3
accepts nothing else. The ESP32-C6 also accepts ECDSA blocks (version
0x03): mote makes none, and reads one as a block that is not RSA, an
error. An RSA-signed image for the C6 is made the same way.

### 13.3 The dump

After the image's lines (§2), when the file is signed:

    app.bin: ESP image for the ESP32-C3 (chip ID 5), 6 segments, 196608 bytes (4096 more follow)
      …
      segment 5: padding      65368 bytes at 0x020030
      checksum 0x92 (ok)
      sha256 5c…07 (ok)
      signature sector at 0x030000 over 196608 bytes, sha256 9e…41: 1 block
      signature block 0: RSA-3072, key digest 2b…f0, verified

A block that does not verify reads `signature block 1: ` and the reason,
and the command fails. The key digest is the one a `BLOCK_KEYn` of the
eFuse would hold (docs/crypto.md §7.3). `mote crypto dump-block FILE`
prints the same blocks field by field.

### 13.4 The key

`--key KEY.pem`, else `[secure] key = "PATH"` of the project's mote.toml
(relative to the project directory, absolute, or beginning with `~/`).
The file is read, used and wiped; mote never copies it, never writes it
and records nothing of it in `mote.lock`: it is no blob. Keep it outside
the tree.

- It must be an RSA private key of **3072 bits** in a PEM form of
  docs/crypto.md §5. Refused with the reason: no key named, a file that
  cannot be read, an encrypted key (mote asks for no passphrase), a key
  of another size ("Secure Boot V2 takes an RSA key of 3072 bits; K has
  2048"), a key of another algorithm.
- **A private key that others can read is an error**, as it is for ssh:
  when the file's mode has any bit of group or others set (`mode & 077`),
  the command stops with `K is accessible to others (mode 0644): a
  signing key is its owner's alone; chmod 600 K`. A warning would scroll
  by in a build log. A public key file is exempt.
- A public key (`PUBLIC KEY`, `RSA PUBLIC KEY`) is enough where nothing
  has to be signed: an image that is signed already is only checked to
  hold a block of that key (§13.6).
- The salt of each signature is 32 bytes of `/dev/urandom`; `--salt HEX`
  (docs/crypto.md §8) fixes it for tests, and is then the salt of every
  block the command makes.

`mote crypto sign` and `block` show numbers and make nothing a device
runs: they do not check the mode. The keys under `test/crypto/` are test
keys (docs/crypto.md §9); the suite copies one and sets its mode.

### 13.5 `mote build --secure`

    mote build --secure --key KEY.pem [--salt HEX] X.espimg [-o OUT.bin|-]
    mote build --secure --key KEY.pem [--salt HEX] IMAGE.bin [-o OUT.bin|-]

A description is built and signed (`X.bin`). An image on disk, any ESP
image, a bootloader too, is signed into `IMAGE.signed.bin` beside it
(never over its input unless `-o` names it); one that is signed already
gets its next block (§13.2). The dump of what was written follows, and
a line with the key's digest. Without `--secure`, `mote build IMAGE.bin`
is not a command, and `--key` without `--secure` is refused. `--secure`,
`--key` and `--salt` on any other input of `mote build` or `mote flash`
(a Mote program for an AVR or RP2 part, a UF2 file) are refused too,
exit 2: what they ask for is not done there, and an image believed
signed must not be one that is not.

### 13.6 `mote flash --secure`

    mote flash --secure [--key KEY.pem] PROJECT_DIR [--dry-run] …
    mote flash --secure --key KEY.pem IMAGE.bin | OFFSET=FILE…

- **A project**: the second-stage bootloader, after its flash bytes are
  set (§2: the header is under the signature), and the application are
  signed in memory; the partition table is not (Secure Boot V2 does not
  sign it, §13.1). The files on disk are not changed. The checks of §7
  are made on what is flashed: the signed bootloader ends at or before
  0x8000, the signed application fits `[partitions] app`, sector
  included (an image of exactly 64 KB needs 68 KB).
- **`IMAGE.bin`, `OFFSET=FILE`**: every file that is an ESP image is
  signed; another file goes as it is.
- An image that is **signed already** is flashed as it is when all its
  blocks verify and one of them holds the key's digest; otherwise it is
  refused (sign it with `mote build --secure`, which appends).
- A project that names `[secure] key` and is flashed without `--secure`
  is flashed unsigned, and a line says so: signing is asked for, never
  implied.
- **`--dry-run` is the verify command**: each image's dump with its
  signature blocks parsed and verified (§13.3), the line
  `esp: signing key K: RSA-3072, key digest …`, which is the digest
  step three would burn, and the plan; no port is opened. `mote flash
  --dry-run SIGNED.bin` without `--secure` verifies a signed image's
  blocks too, against no key.

Exit codes as §9's: 1 for a key, an image or a signature that is not
valid, 2 for a command line that is not one.

### 13.7 What must be signed, and what this does not make secure

From Espressif's guide: "these pieces of software include the second
stage bootloader and each application binary"; the ROM verifies the
bootloader's block and image against the eFuse's digests, the bootloader
verifies the application's. So once a chip is fused, both images of the
plan must carry a block of a key whose digest is in the eFuse, which is
what `mote flash --secure PROJECT_DIR` flashes.

What signing alone does not give, stated so that step three does not
assume it:

- `vendor/esp32c3/bootloader.bin` is built **without** Secure Boot: it
  verifies no application signature. Signed and on a fused chip, the ROM
  would accept it, and it would then boot any application: the chain
  would end at the bootloader. Step three needs a second-stage
  bootloader built with `CONFIG_SECURE_BOOT_V2_ENABLED`, as a declared
  blob.
- Such a bootloader **burns eFuses itself on its first boot** ("The
  software bootloader will enable Secure Boot on the chip"). Flashing
  one is therefore the irreversible act, whatever `mote fuse` does; it
  must not enter `vendor/` or a test project before step three decides
  how.
- On an unfused chip nothing is verified at all. `--secure` there proves
  the format is harmless, not that it is right: only a fused chip (or
  `espsecure.py`, §13.9) checks a block.

### 13.8 For steps one and three

Facts from the sources of §13.1, for `mote fuse`; none is implemented:

- The digest to burn is `rsa_sb2_key_digest` (docs/crypto.md §7.3): the
  SHA-256 of the block's bytes 36 to 812. `mote crypto key`, `mote flash
  --secure --dry-run` and every dump print it.
- It goes into one of `BLOCK_KEY0`–`BLOCK_KEY5` (eFuse blocks 4 to 9, 256
  bits each), whose `KEY_PURPOSE_n` (4 bits each in block 0, from bit 88)
  is set to `SECURE_BOOT_DIGEST0`, `1` or `2`: the values 9, 10 and 11.
  "The write-protection bit must be set, but the read-protection bit
  must not": a read-protected digest reads as zeros and nothing boots.
- `espefuse.py burn_key_digest` burns `espsecure`'s digest of the key,
  that is `rsa_sb2_key_digest`, in its own byte order: espefuse reverses
  the bytes only for the XTS-AES purposes, and a digest purpose is
  `no_need_rd_protect`. The protect bits (`esp32c3.yaml`): `BLOCK_KEYn`
  is write-protected by `WR_DIS` bit 23 + n and read-protected by
  `RD_DIS` bit n (which must stay clear); `KEY_PURPOSE_n` by `WR_DIS`
  bit 8 + n; `SECURE_BOOT_EN` by bit 15; `SECURE_BOOT_KEY_REVOKE0`–`2`
  by bits 5 to 7; `SECURE_BOOT_AGGRESSIVE_REVOKE` by bit 16.
- `SECURE_BOOT_EN` (block 0, bit 116) turns verification on.
  `SECURE_BOOT_KEY_REVOKE0`–`2` (bits 85 to 87) revoke a digest slot;
  unused slots should be revoked. `SECURE_BOOT_AGGRESSIVE_REVOKE` is bit
  117.
- Up to three digests, so up to three blocks in a sector: an image
  signed by two keys (§13.2) boots on chips fused for either.
- After Secure Boot is enabled no further eFuse can be read-protected,
  so a flash-encryption key has to be burned and protected first.

### 13.9 Tests, and what is open

- `test/unit/test_esp_secure.c` (`test_esp_secure ROOT`): the padding
  segment's length worked out by hand from §13.2 for three images, the
  padded image read back; the 0xFF rule on Espressif's bootloader; an
  image signed, read back and verified, then one byte changed at a time
  in the content, the padding and each field of the block (magic,
  version, reserved, digest, n, e, R, M′, signature, CRC, the block's
  padding, the sector's remainder): every one fails; a second and a
  third key appended, the fourth refused, the same key twice refused; a
  2048-bit key refused; the key file's mode.
- `test/esp.sh`, §10's script: the dumps of a signed description, a
  signed image on disk and a signed project against
  `test/esp/expected/secure_*.txt` under a fixed salt; the signed
  application's sector against `mote crypto dump-block` and against a
  block made by `mote crypto block` from the content (cut out with dd);
  a signed three-image flash into the fake ROM loader, its flash read
  back byte for byte against `mote build --secure`'s files; the size
  limits; the refusals of §13.4; `test/hw/esp32c3/secure.sh --dry-run`.
- `test/esp/espsecure.sh` (not in the suite; skipped with a reason
  without `espsecure.py`): `espsecure.py verify_signature --version 2`
  accepts mote's signed application and bootloader, with one block and
  with two; mote verifies what `espsecure.py sign_data --version 2`
  signs, and appends to it; the two tools' blocks for one content agree
  in every byte but the signature and its CRC (the salt is random);
  `espsecure.py digest_sbv2_public_key` gives mote's key digest;
  esptool's own writer with `secure_pad = "2"` makes mote's padded image
  byte for byte. Run once on 2026-11-16 with esptool 4.8.1 (pip, in a
  throwaway venv; Python 3.9.6): every check passed (`espsecure.sh: ok
  (espsecure.py 4.8.1)`), and a byte changed under the signature was
  refused by `verify_signature` ("Signature block image digest does not
  match").
- **Open, a board away**: `test/hw/esp32c3/secure.sh [-p PORT] [-k
  KEY.pem]` runs the verify command, flashes `test/hw/esp32c3/blink`
  with its bootloader and application signed (by default with a copy of
  the test key: an unfused chip trusts no key, and no chip may be fused
  with that one's digest) and asks whether the LED blinks as after
  `blink.sh`, appending to `test/hw/esp32c3/secure.board.log`. No board
  has run it. "A signed image accepted by an unfused board" is that run;
  the suite runs the script with `--dry-run`, on the fake ROM loader.

## 14. The eFuse: `mote fuse` (`fuse.c`)

Task 67's first step: `mote fuse --read` dumps the C3's eFuse blocks
decoded by the manifest, and `mote fuse NAME --dry-run` prints exactly
what a burn would change. **Nothing is written, and nothing can be**:
there is no burn mode, no code in the tree that programs an eFuse, and
the one place a register write leaves mote for an ESP part refuses the
eFuse controller's window (§14.5). The third step, the burn on a
sacrificial board, is deferred (§14.6).

### 14.1 Sources

- The *ESP32-C3 Technical Reference Manual*, chapter "eFuse Controller":
  eleven blocks, BLOCK0 with four backups and no coding scheme, BLOCK1 to
  BLOCK10 under a Reed-Solomon code; a bit goes from 0 to 1 once and never
  back; the read registers from `EFUSE_RD_WR_DIS_REG` at 0x6000882C on.
- esptool 4.8.1 (`pip install esptool==4.8.1`): `espefuse/efuse_defs/
  esp32c3.yaml`, the field table (name, block, word, bit, length,
  `wr_dis`, `rd_dis`); `espefuse/efuse/esp32c3/mem_definition.py`, each
  block's read address, length and protect bits; `fields.py`, the key
  purposes and their numbers, and which blocks are RS-coded;
  `efuse/base_fields.py`, what espefuse refuses before a burn (bits that
  cannot be cleared, a write-protected field, a read-protected one, a
  second write into an RS-coded block); `esptool/targets/esp32c3.py`'s
  `read_mac`, the MAC's byte order.
- ESP-IDF v5.3.1's `components/efuse/esp32c3/esp_efuse_table.csv`
  (Apache-2.0): the same fields as ESP-IDF's own code reads them.

The table in the manifest (§14.2) states these positions; its
descriptions are written for it. `test/esp/espefuse.sh` checks the
table, and the decoding of the fixtures, against esptool (§14.7).

### 14.2 The table

The C3's manifest declares `EFUSE_TABLE` (docs/manifest.md §29,
`std/hal/devices/esp32c3/efuse.mt`): the controller's register window
(0x60008800, 0x200 bytes), the eleven blocks with their read addresses
and words (BLOCK0 and BLOCK1 six, the others eight), each block's
write- and read-protect bit and whether it is RS-coded, every field of
esp32c3.yaml (block, first bit within the block, width, kind,
write- and read-protect bit, a description) and the sixteen key purposes
by number (`USER` 0, `RESERVED` 1, `XTS_AES_128_KEY` 4,
`HMAC_DOWN_ALL` 5, `HMAC_DOWN_JTAG` 6, `HMAC_DOWN_DIGITAL_SIGNATURE` 7,
`HMAC_UP` 8, `SECURE_BOOT_DIGEST0`–`2` 9 to 11; the rest unassigned).

A field's bit b of its block is bit b mod 32 of the block's word b / 32,
the words in register order; a field that crosses a word is put together
low bits first. A field's kind says how its value is printed:

| kind | value |
|---|---|
| `bool`, `uint` | the number: decimal up to 8 bits, else hexadecimal |
| `parity` | the number, and whether an odd number of its bits is set (`SPI_BOOT_CRYPT_CNT`: flash encryption on; `SOFT_DIS_JTAG`) |
| `purpose` | the number and the purpose's name |
| `bytes` | its bytes in memory order, byte i being bits 8 i to 8 i + 7 of the field (a key block, the user data) |
| `mac` | the MAC address: the field's bytes in reverse order, `aa:bb:cc:dd:ee:ff` (esptool's `read_mac`) |

`mote fuse --table [--target esp32c3]` prints the table, a line a block
and a field.

### 14.3 Reading: `mote fuse --read`

    mote fuse --read [--target esp32c3 | PROJECT_DIR | FILE.mt] [--port PATH] [-o DUMP]
    mote fuse --read --from DUMP [--target esp32c3 | …]
    mote fuse --table [--target esp32c3 | …]

The part is `--target`'s, else the program's or project's; one whose
manifest declares no `EFUSE_TABLE` is refused by name. The port is chosen as
`mote flash`'s (§9: `--port`, `MOTE_PORT`, the only USB CDC port).

From a board: §8.4's steps 1 to 3 (download mode and SYNC; the chip
identified, a chip that is not the manifest's part refused before
anything is read; the watchdogs as for a flash, which are not eFuse
registers), then one READ_REG a word of every block, in the table's
order, then the reset into the application (§8.3). That is all the
command sends. `-o DUMP` writes the words read to DUMP:

    # mote fuse: ESP32-C3 eFuse
    BLOCK0 00000000 00000000 00000000 00000000 00000000 00000000
    BLOCK1 …
    …

one line a block, its name and its words as eight hexadecimal digits;
`#` lines and blank lines are comments. `--from DUMP` reads such a file
in place of a board: every block of the table once, each with exactly
its words; anything else is an error naming the line.

The output: a line naming the source, then `blocks:`, a line a block
(name, read address, words, and `write-protected (WR_DIS n)`,
`read-protected (RD_DIS n)` when they are), then `fields:`, a line a
field (name, block, bit, width, value as §14.2, `wp` when its write-
protect bit is set, `rp` when its block reads as zeros because it is
read-protected, and its description), then `keys:`, a line per key
block (its purpose, whether it is empty, write- and read-protected), and
`security:` (Secure Boot on or off and the digest slots it would
accept, revoked slots, flash encryption by `SPI_BOOT_CRYPT_CNT`'s
parity).

Exit codes: 0; 1 for a port, a chip or a dump that is not right; 2 for a
command line that is not one.

### 14.4 Dry runs: `mote fuse NAME[=VALUE]… --dry-run`

    mote fuse NAME[=VALUE]… --dry-run [--from DUMP | --port PATH] [--target …]
    mote fuse secure_boot_digestN --key KEY.pem [--block BLOCK_KEYk] --dry-run [--from DUMP | --port PATH]

The eFuse as it is now comes from `--from` or from a board (§14.3); then
each change is checked and the burn's result printed. A NAME is a field
of the table, in either case. VALUE is the field's whole new value: a
number (decimal, `0x…`, `0b…`) for `bool`, `uint` and `parity`; a number
or a purpose's name for `purpose`; 2 n hexadecimal digits in memory
order for `bytes`; `aa:bb:cc:dd:ee:ff` for `mac`. A one-bit field
without `=VALUE` means 1; a wider one needs a value. A value wider than
the field, the same field twice, an unknown name: refused.

`secure_boot_digestN` (N 0 to 2) is espefuse's `burn_key_digest` as a
plan: the key's digest (`rsa_sb2_key_digest` of KEY.pem, private or
public, docs/crypto.md §7.3, the digest `mote crypto key` prints) into a
key block in its own byte order (byte i of the digest is byte i of the
block, §13.8), that block's `KEY_PURPOSE_k` set to `SECURE_BOOT_DIGESTN`,
and both write-protected (`WR_DIS` bit 23 + k for the block, 8 + k for
the purpose); its read-protect bit stays clear, and the plan says so.
The block is `--block`'s, else the first key block that is empty, of
purpose `USER`, and neither write- nor read-protected. A key block that
already holds that digest under that purpose needs nothing; another
block with the purpose `SECURE_BOOT_DIGESTN` already is refused.

A change is **refused** when:

- the field is write-protected: its `WR_DIS` bit is set (for a key block
  or BLOCK1–BLOCK3 the block's bit, which is the field's);
- its block is read-protected: it reads as zeros, and what is burned in
  it cannot be known;
- it would take a bit from 1 to 0 (the message gives the value the field
  would have to be: the old bits with the new);
- its block is RS-coded (BLOCK1–BLOCK10) and not empty: the check bytes
  were burned with its first write, so no bit can be added;
- the field is not in the table.

A change to the value already there is no change, and is said to be.
The changes of one run are one burn checked against the eFuse as read
(a field and the `WR_DIS` bit that protects it can be in the same run,
as espefuse burns them in one BLOCK0 program). A refused change prints
`refused:` lines on stderr and no plan, exit 1.

Otherwise the output is: a line naming the source and saying that
nothing is written, a line a change (`NAME: block B bit b, w bits: old
-> new`), `the burn would change:` with a line a word that changes
(block, word, read address, old and new value, the bits set), and the
consequences: each `WR_DIS` bit the burn sets with every field and block
it write-protects from then on; each `RD_DIS` bit with the block it
hides; `SECURE_BOOT_EN` with the digest slots the ROM would accept after
the burn (none: "nothing would boot") and §13.7's bootloader; a digest
purpose over an empty key block; a parity field that changes its state.
Exit 0.

Without `--dry-run` the command is an error, exit 2: `mote fuse:
burning an eFuse is not implemented: task 67's third step is deferred
(docs/esp.md §14.6); --dry-run prints what a burn would change`.

### 14.5 Why nothing can be burned

- `src/fuse.c` reads and computes; it calls `esp_read_regs`
  (`src/flash_esp.h`), which sends §8.4's steps 1 to 3 and READ_REG.
- `write_reg` in `flash_esp.c`, the only function that sends WRITE_REG,
  refuses an address in the eFuse controller's window of either chip
  (0x60008800–0x600089FF on the C3, 0x600B0800–0x600B09FF on the C6),
  whatever asks for it, before anything is sent.
- No address of the controller's program, command, configuration or
  timing registers is in the manifest or in `src/`; §14.6 lists them for
  the task that will need them.
- The fake ROM loader serves the eFuse's read registers from a dump
  (`test_esp --serve --efuse DUMP`) and counts any WRITE_REG into the
  window, refusing it; `test/fuse.sh` requires that count to be 0 after
  every read and dry run.

### 14.6 Step three: deferred

The plan: "If the RSA work threatens the phase's end, the third step
moves to Phase 4 and this task closes at step two with the fence noted."
It is noted here: steps one and two are done in software (this section,
§13), and step three, `mote fuse secure_boot_en` and the flash-encryption
key burned on a board, is not implemented. No fuse is burned on any
board. What it needs, in order:

1. **The board**: a second C3 SuperMini, not the gate's, its MAC (from
   `mote fuse --read`) and serial number recorded in
   `test/hw/esp32c3/fused.md` before anything is burned.
2. **The bootloader**: a second-stage bootloader built with
   `CONFIG_SECURE_BOOT_V2_ENABLED`, as a declared blob (§13.7), and the
   decision whether it enables Secure Boot itself on its first boot (it
   burns the digest and `SECURE_BOOT_EN`) or `mote fuse` does it before
   that bootloader is flashed. Either way the flash-encryption key is
   burned and read-protected first: after Secure Boot no eFuse can be
   read-protected (§13.8).
3. **The burn primitive**, from the TRM's "Programming of Parameters":
   the block's new bits into `EFUSE_PGM_DATA0..7`, for BLOCK1–BLOCK10 the
   Reed-Solomon check bytes into `EFUSE_PGM_CHECK_VALUE0..2` (an RS
   encoder over GF(2^8) as espefuse's `reedsolo` computes it, 12 check
   bytes for 32 data bytes, with its test vectors), `EFUSE_CONF_REG` to
   the write op code 0x5A5A, `EFUSE_CMD_REG` to the program command with
   the block number, waiting for it to clear, then the read op code
   0x5AA5 and the read command to reload the read registers, then the
   block read back and `EFUSE_RD_RS_ERR0/1` and `EFUSE_RD_REPEAT_ERR0..4`
   checked; the timing registers (`EFUSE_DAC_CONF`, `EFUSE_WR_TIM_CONF1/2`)
   set for the clock as the TRM says. This is the code that does not
   exist, and the write guard of §14.5 stays for every other path.
4. **The command**: the same plan as `--dry-run` printed first, then the
   name of every field to be burned typed back before anything is sent;
   one plan per run; the result read back and compared with the plan.
5. **The test**: the fake ROM loader's eFuse grows a program path
   (under test only); on the board, after the burn, `mote fuse --read`
   shows the plan's bits, a signed image boots, and an unsigned one is
   refused, which is the evidence the plan asks for.

### 14.7 Tests

- `test_fuse` (`test/unit/test_fuse.c`): the decoder against eFuse
  words worked out by hand from esp32c3.yaml's positions (a field inside
  one word, one across two words, KEY_PURPOSE_0 at bit 88, SECURE_BOOT_EN
  at 116, the MAC's order against `read_mac`'s, a key block's bytes); the
  dump's reader and its refusals; the burn checks of §14.4 one by one on
  a hand-made table; the C3's manifest table loaded and spot-checked
  against esp32c3.yaml's numbers.
- `test/fuse.sh`: `mote fuse --table` and `--read --from` of the
  fixtures `test/fuse/*.efuse` (a fresh chip; one with Secure Boot's
  digest in BLOCK_KEY0, its purpose and protect bits set) against
  `test/fuse/expected/`; `--read` from the fake ROM loader, its dump
  equal to the fixture; dry runs: a key purpose, `secure_boot_en`, the
  digest of `test/crypto/test3072.pem` (the digest the plan prints is the
  one `mote crypto key` prints), refusals (1 → 0, write-protected,
  read-protected, an RS block written, an unknown name, too wide), the
  command without `--dry-run`; the wrong chip refused; and the fake's
  count of eFuse writes, 0 after every run. `UPDATE=1` rewrites the
  goldens.
- `test/esp/espefuse.sh` (not in the suite; skipped with a reason
  without esptool): every field of esptool's `esp32c3.yaml` against
  `mote fuse --table`, name, block, bit, width and protect bits, both
  ways; each block's address and length against `mem_definition.py`;
  and the fixtures decoded by `espefuse.py --virt summary --format json`
  (a read-only command, on a copy of the fixture as espefuse's virtual
  eFuse file) against `mote fuse --read --from`. It burns nothing, not
  even on espefuse's virtual eFuse.
