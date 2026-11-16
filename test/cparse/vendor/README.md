# Vendor headers: test inputs of the bundled C parser

The headers under `esp-idf/` and `pico-sdk/` are third-party files,
copied unchanged from their repositories, each under its own licence
(`esp-idf/LICENSE`: Apache-2.0, with files of other licences as their own
headers say; `pico-sdk/LICENSE.TXT`: BSD-3-Clause). They are inputs of a
test (docs/cparse.md §9.2): `run.sh` has `mote cparse` read them and
compares the skipped-declaration lists with `expected/`. Nothing of them
is compiled or linked into `mote`.

| directory | repository | tag | commit |
|---|---|---|---|
| `esp-idf/` | https://github.com/espressif/esp-idf | `v5.4.1` | `4c2820d377d1375e787bcef612f0c32c1427d183` |
| `pico-sdk/` | https://github.com/raspberrypi/pico-sdk | `2.1.1` | `bddd20f928ce76142793bef434d4f75f4af6e433` |

Only the files the three runs read are here: `fetch.sh MOTE` clones the
tags (or takes checkouts named in `ESP_IDF_DIR` and `PICO_SDK_DIR`), asks
`mote cparse --deps` which files each run of `config.sh` reads, and
copies those with the licences. To move to another tag: change
`config.sh`, run `fetch.sh`, then `UPDATE=1 run.sh` and read the diff of
`expected/`.

| run | reads | as |
|---|---|---|
| `esp32c3` | `esp_wifi.h`, `esp_bt.h`, `esp_err.h`, `esp_log.h` and what they include (64 files) | `--abi rv32` (the ESP32-C3 has no manifest before task 56) |
| `rp2040` | `src/rp2_common/hardware_*/include/hardware/*.h` but the eight the RP2040 does not have | `--target rp2040` |
| `rp2350` | the same but `rtc.h`, which the RP2350 does not have | `--target rp2350` |

## Written by hand: `hand/`

What a build would generate and what a toolchain would bring is not in
the repositories. These files stand in for it, each minimal and saying
at its top what it is:

| file | stands in for |
|---|---|
| `hand/esp-idf/sdkconfig.h` | the project configuration ESP-IDF's build generates: the ESP32-C3's defaults, as far as an `#if` of the headers read asks |
| `hand/esp-idf/newlib/reent.h`, `sys/reent.h` | newlib's (the toolchain's): `struct _reent` by name only |
| `hand/esp-idf/newlib/machine/endian.h` | newlib's: the byte order and the three swaps ESP-IDF's `endian.h` builds on |
| `hand/pico-sdk/pico/version.h` | the pico-sdk's generated version header |
| `hand/pico-sdk/pico/config_autogen.h` | the pico-sdk's generated board configuration (empty: no board is needed) |

The rest of the C library (`<stdio.h>`, `<stdlib.h>`, `<sys/types.h>`, …)
comes from the parser's bundled headers (docs/cparse.md §7.4).

One consequence is in `expected/esp32c3.skipped`: FreeRTOS's
`StaticTask_t` holds a `struct _reent` by value, which is incomplete
here, so that struct and the three declarations that use its typedef are
skipped. With newlib's own `<sys/reent.h>` on the search path they are
read.
