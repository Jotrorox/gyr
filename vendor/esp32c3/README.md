# vendor/esp32c3: Espressif's second-stage bootloader, a declared blob

`bootloader.bin` is the prebuilt second-stage bootloader for the
ESP32-C3 that the chip's ROM loads from flash offset 0x0 and that loads a
Mote application image (docs/esp.md §6, §7). It is **not** built from
this tree and nothing in `src/` links it: `mote flash` writes it to the
part as it is, except for bytes 2 and 3 of its header (the flash mode,
size and frequency, set to the project's as `esptool write_flash` does,
with the appended SHA-256 recomputed; docs/esp.md §2). A project names it
in `[c] blobs` and its SHA-256 is recorded in the project's `mote.lock`.

## Where it came from

| | |
|---|---|
| repository | https://github.com/espressif/arduino-esp32 (Espressif's own) |
| tag, commit | `2.0.2`, `caef4006af491130136b219c1205bdcf8f08bf2b` |
| path there | `tools/sdk/esp32c3/bin/bootloader_dio_80m.bin` |
| URL fetched | `https://raw.githubusercontent.com/espressif/arduino-esp32/caef4006af491130136b219c1205bdcf8f08bf2b/tools/sdk/esp32c3/bin/bootloader_dio_80m.bin` |
| last changed there by | commit `6d400df952b7f07ff05d41bcc43351f67a222aa1`, "IDF release/v4.4 f23dcd3555 (#5996)", 2021-12-14 |
| built from | ESP-IDF `release/v4.4` at `f23dcd3555cd59dfd44f4d7fbf2242c9827f91f1` (2021-12-09), by Espressif, per that commit's message; not rebuilt or verified here |
| fetched | 2026-11-16, unchanged since (compare the hashes below) |

It is the last tag of arduino-esp32 that ships the ESP32-C3's bootloader
as a finished `.bin` with its SHA-256 appended; later tags ship an ELF
file that their build converts.

| | |
|---|---|
| size | 11776 bytes |
| SHA-256 | `e800f0513c2737c03fe9167636e6be8f5aca12514f73ca6d7f6e5dabd23b4d04` |
| MD5 | `f251097cd3913605a12dfdacf4c2b981` |
| as an image | for chip ID 5 (ESP32-C3), 3 segments loaded into RAM, entry 0x403CE000, flash DIO, 80 MHz, 2 MB; checksum and appended SHA-256 valid (`mote flash --dry-run --target esp32c3 0x0=vendor/esp32c3/bootloader.bin`) |

## Licence

The bootloader is built from ESP-IDF's `components/bootloader` and
`components/bootloader_support`, which are licensed under the Apache
License 2.0; `LICENSE` here is ESP-IDF's licence file (from its `v4.4`
branch; SHA-256
`cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30`).
ESP-IDF has no NOTICE file at that commit. The repository the binary was
taken from, arduino-esp32, is itself LGPL-2.1 for its own sources; the
binary in it is ESP-IDF's code, and it is ESP-IDF's licence that covers
it. The source is at https://github.com/espressif/esp-idf at the commit
above.

## Not here

No bootloader for the ESP32-C6: none has been fetched. A C6 project
needs one declared the same way before `mote flash` can write its three
images.
