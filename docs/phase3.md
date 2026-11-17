# Before Phase 3 — what the tree has, what the plan leaves open

`impl-phase3.pdf` (tasks 47–67) read against the tree at the end of
Phase 2. This file is not a spec of any source file: it lists what Phase 3
starts from, the points where the plan and the tree (or the plan and
itself) disagree, with a proposed answer for each, and what has to be on
the desk. A proposal here is decided when the task that needs it starts,
in that task's spec.

## 1. What Phase 3 starts from

| the plan needs | the tree has |
|---|---|
| task 47: the RP2 peripheral models reused, the two-core model | `src/sim_rp2.c`, `src/sim_pio.c`, `src/sim_dma.c`, the cores of `src/sim_cm.c` behind one bus (docs/sim_cm.md, docs/sim_rp2.md) |
| task 48: every test that is not AVR- or ARM-specific on a third simulator | `test/cm_corpus.sh` is the shape: Phase 1's cases on the Cortex-M simulator with the AVR's expectations, the others counted by reason |
| task 49: the RP2350's manifest, IMAGE_DEF, the UF2 family | docs/manifest.md §20, docs/thumb.md (the IMAGE_DEF block), `src/uf2.c` |
| task 50: the Phase 2 `test/hw/` scripts unchanged | `pico.sh`, `echo.sh`, `ws2812.sh`, `selftest.sh` and their checks; §3 says which have run on a board |
| task 56, 59: per-core memory maps, a core on the micro executor beside one on the full one | core blocks as separate programs (docs/cores.md); `[core.N] exec` (docs/cores.md §2, added for this) |
| task 57: a hash in the lockfile | `mote.lock`'s `[[dep]]` entries (docs/deps.md) |
| task 58: a serial port by termios, the monitor | `src/flash.c`, `src/flash_cdc.c` (docs/flash.md §11) |
| task 62: fixed buffers from `[memory]` regions | `[memory] data`, `stacks` (docs/stacks.md §11) |

## 2. Open points of the plan

1. **Task 59, the LP core's executor.** The plan compiles `core lp { … }`
   "under the LP core's preset (Tier 0, micro executor)" beside a full HP
   core. Phase 2 loaded one executor module per image. Done before Phase
   3: `[core.N] exec` and `--exec N=…` (docs/cores.md §2,
   `test/cores/exec/mixed/`). Left for task 56: a core's default from its
   manifest section, and core names that are not numbers (`core lp`:
   `find_blocks` refuses them today, docs/cores.md §1). Done in task 56:
   CORES (docs/manifest.md §25), `core lp { … }`, `[core.lp] exec` and
   `--exec lp=…` (docs/cores.md §1, §2); compiling the LP core's program
   under its own preset is task 59's. Done in task 59 (docs/cores.md §11,
   docs/power.md): the LP core's block an image of its own in lp_sram,
   embedded in the HP image and started by `core.lp.start()`, Tier 0 (no
   data stacks) and the micro executor; deep sleep typed `never`, kept
   statics, the warning, and the deep-sleep and LP-core models in the
   simulator. The board runs (the C3 wake counter, the C6 beacon) wait for
   the boards.
2. **Task 55 verifies on the Longan Nano**, a GD32VF103, and no task
   writes its manifest. Proposal: verify on the Pico 2 in RISC-V mode
   (task 49's part, already on the desk), and leave the GD32VF103 to the
   day a driver wants it. Done for now on the Thumb backend (docs/export.md:
   the RP2040 and the RP2350, arm-none-eabi-gcc the system cross compiler,
   the simulator's run in the suite, `test/hw/export.sh` for the board);
   the RV32 side is the small addition docs/export.md §7 lists, once task
   48 is in.
3. **The intro puts the radio archives "on the C6"**; tasks 60 and 64
   link the C3's (`libbt.a`, `libphy.a`, `libnet80211.a`, `libpp.a`,
   `libcoexist.a`). The tasks are right: the C3 is the board. Done for
   Wi-Fi in task 64 (docs/wifi.md §2): the C3's `libnet80211.a`,
   `libpp.a`, `libcoexist.a` and `libcore.a`, which `libnet80211.a` cannot
   link without.
4. **Task 62's TAP device** is given to "a simulated C6", whose model
   after task 56 is the HP core without peripherals. Proposal: the
   `NetDevice` model belongs to `sim_rv32.c`'s machine record, and the
   test runs on the C3's machine, the part of the gate. Done in task 62
   (docs/sim_net.md): the model `netdev` is a block of the machine both
   kinds of core share, given to a part by its manifest's `SIM_BLOCKS`;
   the run is on the C3's machine (docs/sim_net.md §8).
5. **Task 53 depends on task 48** in the table while the text calls M10
   and M11 "dependency-free". The linker's Thumb-2 half can start on the
   Thumb backend; only its RV32 half waits for task 48. Done that way:
   the linker (docs/link.md) applies both ISAs' relocations and is tested
   against arm-none-eabi-ld and ld.lld on committed fixtures; the RV32
   crc32 runs on the RV32 simulator behind a hand-written caller, and the
   RV32 backend's image step calls the interface of docs/link.md §7.
6. **Task 62 on this machine.** `/dev/net/tun` is Linux's: on macOS the
   TAP tests run in a Linux VM, so they are a CI job (and a script that
   skips with a reason elsewhere, as `test/deps.sh` does without git),
   not a part of `./test/run.sh` on the Mac. Done that way, and the Mac
   runs the same client over a socket pair in lockstep with the machine
   (`--net fd:3`, in the suite): docs/sim_net.md §3, §7.
7. **Blobs in the tree.** Tasks 57, 60 and 64 need Espressif's
   `bootloader.bin` and archives under `vendor/esp32c3/`, with their
   licence beside them and their hashes in `mote.lock`. Done for the
   bootloader (tasks 57 and 58, docs/esp.md §6, `vendor/esp32c3/README.md`):
   `[c] blobs`, `[[blob]]` entries, and AGENTS.md's "libc only" says that
   it is about the compiler's own code. The archives are tasks 60 and 64's.
   Done for BLE in task 60 (docs/blob_osi.md §2, `vendor/esp32c3/README.md`,
   `fetch.sh`): `libbtdm_app.a`, `libphy.a`, `libbtbb.a` of ESP-IDF
   v5.4.1 and the mask ROM's symbol files (`[c] symbols`, docs/link.md
   §11), 1.6 MB; `libcoexist.a` and the Wi-Fi archives stay task 64's.
   Done for Wi-Fi in task 64 (docs/wifi.md §2, the README's second table,
   the same `fetch.sh`): `libnet80211.a`, `libpp.a`, `libcore.a` of
   `esp32-wifi-lib` and `libcoexist.a` of `esp-coex-lib` at ESP-IDF
   v5.4.1's submodule commits, 1.76 MB.

## 3. Phase 2's evidence that is still a board away

Software: `./test/run.sh` exits 0. On a board, so far: blink on a Pico 2
(`test/hw/rp2350/blink.board.log`). Not yet run on a board, each a
"Done" line of Phase 2:

| task | command | what it commits |
|---|---|---|
| 29 | `test/hw/pico.sh rp2040`, `test/hw/pico.sh rp2350` (or `echo.sh -P PART -p PORT`) | the echo logs under `test/hw/PART/` |
| 42 | `test/hw/ws2812.sh -P rp2350 -p PORT`, then `test/hw/check_ws2812.sh` | the ten-minute frame log |
| 26 | `test/hw/rp2040/blink.sh` | blink by copy on a Pico |
| 43, 45 | `test/hw/rp2350/probe.sh`, `test/hw/rp2350/gdb.sh` (Linux, a CMSIS-DAP v1 probe) | flash, verify and gdb through the probe |
| §15 | `test/hw/selftest.sh -P rp2350` | `selftest.board.log` |

Task 50 runs the first three "unchanged" on the Hazard3 cores: run them
on the Arm cores first, so that a failure there has one cause.

## 4. On the desk and on the machine

| what | for |
|---|---|
| a git remote with CI | `ci-finished`, and the gcc `-Werror` build (the local compiler is clang) |
| `riscv-none-elf-gcc` (or `riscv64-unknown-elf-gcc`) | task 48's columns of `bench/sizes.md`; fixtures of tasks 52, 53, 55 are built once and committed, so CI needs none |
| a Pico 2 | tasks 49, 50, 55 (§2.2), 66 |
| an ESP32-C3 SuperMini, and a second one to fuse | tasks 57–61, 64; task 67's third step |
| a Linux VM with `/dev/net/tun` | task 62 (§2.6) |
| an SHT40 on the C3's I2C, a phone with a BLE scanner | task 61 |

## 5. Task 67's third step: deferred

Task 67 closes at step two "with the fence noted", as its paragraph
allows: `mote fuse --read` and `mote fuse NAME --dry-run` (step one,
docs/esp.md §14) and Secure Boot V2 signing with `mote flash --secure`
(step two, docs/esp.md §13) are in; burning `SECURE_BOOT_EN` and the
flash-encryption key on a sacrificial C3 (step three) moves to Phase 4.
mote has no code that burns an eFuse, and `flash_esp.c` refuses a
register write into the eFuse controller's window (docs/esp.md §14.5).
What step three needs — the board and `test/hw/esp32c3/fused.md`, a
Secure Boot bootloader as a declared blob, the program sequence with its
Reed-Solomon encoder, the typed-back confirmation, the evidence — is
docs/esp.md §14.6.
