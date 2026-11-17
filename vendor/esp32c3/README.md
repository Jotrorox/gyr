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

# The BLE controller: Espressif's archives and the mask ROM's symbol files

Phase 3, task 60 (docs/blob_osi.md §2). The ESP32-C3's BLE controller as
ESP-IDF links it, for a project to name in `[c] archives` and `[c]
symbols`; each file's hash goes into that project's `mote.lock`. Nothing
here is linked into `mote`. `fetch.sh` downloads every file again from
the commits below and checks it against the hashes here.

| file | repository, path | commit | bytes | SHA-256 |
|---|---|---|---|---|
| `libbtdm_app.a` | https://github.com/espressif/esp32c3-bt-lib `esp32c3/libbtdm_app.a` | `aaf54a5f7e122db70b4a7ff02d2617858d43f649` | 1332852 | `862024b1918e4092178e27243949f16a0c29ede026acaba2e21dd9b08ad21c69` |
| `libphy.a` | https://github.com/espressif/esp-phy-lib `esp32c3/libphy.a` | `aa6bac1e0a83ea70fa3f03a72041efddaeb7b898` | 197680 | `accd52c10adcdbd563bbef389fc1955d6e24c4ac1753d2a8a00dc6b8776c91ee` |
| `libbtbb.a` | https://github.com/espressif/esp-phy-lib `esp32c3/libbtbb.a` | `aa6bac1e0a83ea70fa3f03a72041efddaeb7b898` | 10290 | `ff92c13d19f46438b611acec6c1fd397b63bce4a90fdb0c46a953e31de0602fa` |
| `rom/esp32c3.rom.ld` | https://github.com/espressif/esp-idf `components/esp_rom/esp32c3/ld/` | `4c2820d377d1375e787bcef612f0c32c1427d183` | 37921 | `41b5bff9b2410ef608c048a188944953d25357bdf485344af8d5459cdb29d629` |
| `rom/esp32c3.rom.bt_funcs.ld` | the same | the same | 31814 | `7afb3e25bb4afaebf1e2f57d4b07f801a93839c43ecacb7c12391c30c41319b8` |
| `rom/esp32c3.rom.eco3.ld` | the same | the same | 2869 | `da03bcb48016c2c7c4cc776adcf66fb87356787e4c8d4e0ad64d72a2a454696a` |
| `rom/esp32c3.rom.eco3_bt_funcs.ld` | the same | the same | 1489 | `6670aade1ba313d0bb037627b1717b15579f3ae7f4ff528e220488021468bb37` |
| `rom/esp32c3.rom.libgcc.ld` | the same | the same | 2568 | `5f39f099ad408b7500408684be32f12e0a6b88a7cf2a6457597af81ab485c775` |
| `rom/esp32c3.rom.newlib.ld` | the same | the same | 2119 | `5da934f9438f78de8798a637c502e3ec0f7f26bd9b9da38748277d3a659bc462` |

1 619 602 bytes in all. The archives' commits are the submodules of
ESP-IDF tag `v5.4.1` (`4c2820d377d1375e787bcef612f0c32c1427d183`,
`components/bt/controller/lib_esp32c3_family` and
`components/esp_phy/lib`), the tag whose headers are under
`test/cparse/vendor/` and whose bt.c the blob OS layer follows; fetched
2026-11-17. The ROM files are the ones ESP-IDF v5.4.1 links into an
application for a chip of revision v0.3 or later with the controller in
ROM (`components/esp_rom/CMakeLists.txt`): they state where the mask
ROM's functions are, as `NAME = ADDRESS;` lines (docs/link.md §11).

## Licence

All three repositories license these files under the Apache License
2.0, each with the same `LICENSE` file as ESP-IDF, the one beside this
README (SHA-256 `cfc7749b96f63bd31c3c42b5c471bf756814053e847c10f3eb003417bc523d30`,
compared byte for byte with the copies in `esp32c3-bt-lib` and
`esp-phy-lib` at the commits above). The archives are prebuilt by
Espressif; there is no source to them.

## Not here

`libcoexist.a` (the Wi-Fi coexistence scheduler): a BLE-only link pulls
nothing from it. The Wi-Fi archives are below (task 64).

# The mask ROM itself, for the simulator

Phase 3, task 60 (docs/sim_esp.md §14). `rom/esp32c3_rev3_rom.elf` is the
ESP32-C3's mask ROM as Espressif publishes it: the ROM of chip revisions
v0.3 and v0.4 (ECO3; the SuperMini's are v0.4), whose functions the ROM
symbol files above place. `mote sim` loads its code, constants and its
data's initial values into the simulated C3 when a program calls into the
ROM (the part's manifest names the file and its SHA-256 in `MASK_ROM`).
It is a test input: nothing links it into `mote` or into an image, and no
image needs it on a board, where the ROM is the chip's.

| | |
|---|---|
| repository | https://github.com/espressif/esp-rom-elfs (Espressif's own) |
| release | `20241011` (tag at `37b4a88f50e151f1b9e0d6c5409471035ea0ea37`), the version ESP-IDF v5.4.1's `tools/tools.json` names for `esp-rom-elfs` |
| URL fetched | `https://github.com/espressif/esp-rom-elfs/releases/download/20241011/esp-rom-elfs-20241011.tar.gz` |
| the archive | 3540038 bytes, SHA-256 `921f000164a421c7628fbfee55b173384aafaa51883adc65cd27bf9b0af9e9a9` (as `tools.json` and the release's checksum file give it) |
| the member taken | `esp32c3_rev3_rom.elf`, 556332 bytes, SHA-256 `19ac22e08707df926fb0cf4c54795d4067b983fae8635f396ded173a6d78fc3c` |
| fetched | 2026-11-17 |

As an ELF file: an executable for RISC-V, its code from 0x40000000 to
0x40059590 (ROM0, and ROM1 from 0x40040000), its constants at 0x3FF19C00
and 0x3FF1EE3C (ROM1 through the data bus), the initial values of its
data at the top of SRAM (0x3FCDF060 to 0x3FCE0000), and a symbol table
(1 966 global functions, and the fixed jump table's entries
`__call_NAME`). Its other members (the other chips and revisions) are
not kept.

## Licence

`rom/LICENSE` is esp-rom-elfs's licence file at the tag above (SHA-256
`c71d239df91726fc519c6eb72d318ec65820627232b2f796219e87dcf35d0ab4`), the
Apache License 2.0. Its README: "The ROMs of ESP32 series of chips are
Copyright (c) 2015-2022 Espressif Systems (Shanghai) Co. Ltd. [...] The
ROM code of the currently available ESP32 series of chips is not
open-source. You can use the ELF files in this repository under the terms
of Apache License 2.0, provided in the file LICENSE", the ELF files being
the licence's "Object" form; the third-party libraries the ROM includes
are listed in ESP-IDF's COPYRIGHT page (ROM source code copyrights).

# The Wi-Fi driver: Espressif's archives

Phase 3, task 64 (docs/wifi.md §2). The ESP32-C3's Wi-Fi as ESP-IDF
v5.4.1 links it for a station (`components/esp_wifi/CMakeLists.txt`'s
blobs `core`, `net80211`, `pp`, and `components/esp_coex`'s `coexist`),
for a project to name in `[c] archives` beside `libphy.a` and the ROM
symbol files above; each file's hash goes into that project's
`mote.lock`. Nothing here is linked into `mote`. `fetch.sh` downloads
them again with the others.

| file | repository, path | commit | bytes | SHA-256 |
|---|---|---|---|---|
| `libnet80211.a` | https://github.com/espressif/esp32-wifi-lib `esp32c3/libnet80211.a` | `3b8d9c40491730667c835dcbb03e1c224ba19941` | 1148912 | `9941800cb856ca46e229f975fcf62c6ad503725b7d6ddd8d6349fb8d4bb07f47` |
| `libpp.a` | the same, `esp32c3/libpp.a` | the same | 523058 | `61da73d6fa45106acf22081665ad2d962cf05c8a0a8e11df7e77d1c189730d50` |
| `libcore.a` | the same, `esp32c3/libcore.a` | the same | 4012 | `8660e69ad35c6ae2b64597a243ad8ffa1668c7682f30314793074e21e57b7221` |
| `libcoexist.a` | https://github.com/espressif/esp-coex-lib `esp32c3/libcoexist.a` | `bd19cd56bc0831a33d1fcad338f32859f6fd7d45` | 83930 | `c3325dcc7db68bfb8ee74abf0ea2f83e51ae49ab693b557e0b1924e81a93000f` |

1 759 912 bytes in all. The commits are the submodules of ESP-IDF tag
`v5.4.1` (`components/esp_wifi/lib` and `components/esp_coex/lib`),
fetched 2026-11-17. `libcore.a` is one member (`misc_nvs.o`: the
driver's log levels and its NVS cache, which `nvs_enable = 0` leaves
unused) that `libnet80211.a` cannot link without. Not taken from
`esp32-wifi-lib`: `libmesh.a` (ESP-MESH: the few functions of it that
`ieee80211_ioctl.o` names are refusals in the layer's C half,
docs/wifi.md §3), `libespnow.a`, `libsmartconfig.a`, `libwapi.a`.

## Licence

Both repositories license these files under the Apache License 2.0 with
the same `LICENSE` file as ESP-IDF, the one beside this README (its
SHA-256 above, compared byte for byte with the copies in
`esp32-wifi-lib` and `esp-coex-lib` at the commits above). The archives
are prebuilt by Espressif; there is no source to them.
