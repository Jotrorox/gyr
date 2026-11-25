# The blob OS layer and the BLE binding

Phase 3, task 60. The spec of `std/hal/arch/riscv/esp_osi/` (the OS that
Espressif's BLE controller runs on: its Mote side `esp_osi.mt`, its pure
tables `objects/objects.mt`, its ISRs `isr/isr.mt`, its C half `c/`),
`std/hal/devices/esp32c3/osi.mt` (the part's facts), `std/hal/arch/riscv/
esp_ble/` (the controller brought up, as a `hal.traits.Hci`),
`std/drivers/ble/` (one typed `Advertiser`), the vendored blobs of
`vendor/esp32c3/`, and `test/blob_osi/`. The linker's part, symbol files
and `[c] blob_heap`, is docs/link.md §11 and §12; `#[c_leaf]` is
docs/cabi.md §7.

## 1. What the controller is, and what it expects

The ESP32-C3's BLE controller is Espressif's prebuilt `libbtdm_app.a`
(ESP-IDF's `esp32c3-bt-lib` submodule; the plan says `libbt.a`, which is
the C6's name), beside `libphy.a` and `libbtbb.a` (the PHY and the
baseband, `esp-phy-lib`). Most of its code is in the chip's mask ROM:
the archive is the part ESP-IDF patches or keeps in flash. Its operating
system is not a set of undefined symbols but a table: ESP-IDF's
`components/bt/controller/esp32c3/bt.c` hands it a `struct osi_funcs_t`
of 58 function pointers (magic `0xFADEBEAD`, version `0x00010009`) through
`btdm_osi_funcs_register`, and the controller calls tasks, semaphores,
mutexes, queues, interrupts, malloc and free, critical sections, random
numbers, the low-power clock's conversions, sleep and coexistence hooks
through it. ESP-IDF v5.3.1 and v5.4.1 have the same table.

So the unresolved-symbol list decides the work in three steps
(`sh test/blob_osi/run.sh ./mote .`, goldens in `test/blob_osi/expected/`):

| link | undefined | what they are |
|---|---|---|
| the three archives alone | 137 | the mask ROM's functions and variables |
| + the ROM's symbol files (docs/link.md §11) | 4 | `phy_enter_critical`, `phy_exit_critical`, `phy_printf`, `sprintf`: what libphy.a wants of an OS |
| + the layer's C half, `libesp_osi.a` | 24 | the `mote_osi_*` callbacks of the Mote side |
| + a Mote program using the layer | 0 | `test/blob_osi/link/main.mt`, `test/blob_osi/size/` |

The plan's fallback, ESP-IDF's own OSI linked as one more archive, is not
taken: the table is 58 entries over objects an executor carries
(§4, §5), and ESP-IDF's would bring FreeRTOS with it.

Task 64 hands the same layer to the Wi-Fi driver, whose table is
`wifi_osi_funcs_t` (docs/wifi.md §3): its threads, semaphores and queues
are these, and the layer grew what that table asks for beyond the
controller's (event groups, recursive mutexes, a thread's own semaphore,
delays, 64-bit time, a send to a queue's front).

## 2. The blobs (docs/phase3.md §2.7)

`vendor/esp32c3/` holds, beside the bootloader of task 57, each with its
source, commit, licence (Apache-2.0, ESP-IDF's `LICENSE`) and SHA-256 in
`vendor/esp32c3/README.md` and re-fetched and checked by
`vendor/esp32c3/fetch.sh`:

| file | bytes | from |
|---|---|---|
| `libbtdm_app.a` | 1 332 852 | `espressif/esp32c3-bt-lib` at ESP-IDF v5.4.1's submodule commit |
| `libphy.a` | 197 680 | `espressif/esp-phy-lib`, the same way |
| `libbtbb.a` | 10 290 | `espressif/esp-phy-lib` |
| `rom/esp32c3.rom.ld`, `.bt_funcs.ld`, `.eco3.ld`, `.eco3_bt_funcs.ld`, `.libgcc.ld`, `.newlib.ld` | 78 780 | ESP-IDF v5.4.1, `components/esp_rom/esp32c3/ld/` |

1 619 602 bytes in all. v5.4.1 because its headers are the ones already
under `test/cparse/vendor/` (the controller's configuration struct must
be the archive's). `libcoexist.a` (Wi-Fi coexistence) is not here: a
BLE-only link pulls nothing from it; task 64 adds it with the Wi-Fi
archives. The ROM files are those ESP-IDF links for a chip of revision
v0.3 or later (`eco3`; the SuperMini's are v0.4) with the controller in
ROM (the default, not `BT_CTRL_RUN_IN_FLASH_ONLY`).

Linked, the controller is 319 854 bytes of flash, 1 424 of data and
1 056 of bss (`test/blob_osi/expected/blob.txt`), plus the 48 KB heap.
The flash is large because Mote's linker keeps every section of a member
it pulls in (docs/link.md §4) and v5.4.1's archive carries a flash copy
of code the ROM symbol files override; garbage collection of sections
would drop it (a follow-up, not a correctness matter).

A project names them in `[c] archives` and `[c] symbols`, so each is
hashed into its `mote.lock` (docs/esp.md §6); `std/hal/devices/esp32c3/
osi.mt` lists them. None is linked into `mote`.

## 3. The C half: `c/esp_osi.c`, `c/vhci.c`, `c/switch.S`

What Mote cannot write because it is pointers, built once by
`c/build.sh` (clang, rv32imc, ilp32) into `libesp_osi.a` and committed;
`llvm-ar D` makes the archive the same bytes on every machine. Its
members (task 64 split the first in two, so that the Wi-Fi driver's
programs link the threads without the controller's table, docs/wifi.md
§3.6): `esp_osi.o` (the threads, the queue slot's copy, the heap's
pointers, what libphy.a wants, and the functions the Wi-Fi table's
`wifi.c` shares: `esp_osi_task_create`, `_task_delete`, `_yield`,
`_in_isr`, `_malloc`, `_free`, `_queue_xfer`), `bt.o` (the controller's
table and interrupt slots, `esp_osi_register`), `vhci.o`.

- **The table** `mote_osi_funcs` in ESP-IDF's layout; each entry an
  adapter that turns the controller's pointers into numbers and calls a
  Mote callback by name: a handle is an object's id (index plus one, so
  never null), a heap pointer an offset into the heap (plus one), an
  item a copy at an offset. The entries that are machine operations or
  fixed answers stay in C: `ets_delay_us` is the ROM's, the sleep and
  coexistence entries give what ESP-IDF's do with modem sleep off and no
  Wi-Fi, `cause_sw_intr_to_core` and the two sleep-exit hooks are NULL as
  in ESP-IDF's table.
- `esp_osi_register()`: `btdm_osi_funcs_register(&mote_osi_funcs)`.
- **Threads** (§4): the stack pointers and entry functions of up to 4
  blob threads; `esp_osi_resume`, `esp_osi_block`, `esp_osi_thread`;
  `switch.S` is the switch (callee-saved registers and ra in a 64-byte
  frame).
- **Interrupts** (§4.3): the handler and argument of each of 4 slots,
  `esp_osi_isr(slot)`, and `is_in_isr`.
- **What libphy.a wants**: `phy_enter_critical` and `phy_exit_critical`
  (the layer's critical section), `phy_printf` (nothing: the PHY's debug
  output), `sprintf` (copies the format: only the PHY's debug dumps call
  it).
- `vhci.c`, a member of its own: the controller's host callbacks
  (`vhci_host_callback_t`, a struct of two function pointers) calling
  `mote_ble_ready` and `mote_ble_recv`; and `esp_osi_no_hci_tl()`, the
  NULL the configuration's `hci_tl_funcs` is under VHCI (a raw pointer
  Mote cannot make, docs/cabi.md §2).
- `phy_stub.c` → `libphy_stub.a` (§6.3).

`test/blob_osi/c/harness.c` (with `start.s`, built by its `build.sh`)
stands in for both neighbours of `libesp_osi.a` on the RV32 simulator: C
versions of the callbacks, and a controller that checks the table's magic
and version and drives it. It checks a thread's switch both ways, a
blocking take, a give, a send and a yield across it, the thread's end,
malloc in the heap and its alignment, an interrupt slot with `is_in_isr`,
nested critical sections and sprintf (`harness` in `run.sh`).

## 4. Threads on the executor

A blob task is a C function that never returns and blocks inside the OS
calls it makes; the controller makes one (`btdm_controller_task`).

- `task_create` takes its stack from the blob heap (the size the
  controller asks for, at least 256 bytes), gets a thread id from
  `mote_osi_task_new` and lays out a first frame that returns into a
  trampoline calling the entry.
- `esp_osi.run()`, an `async fn` the program spawns once, is the reserved
  loop: it resumes each runnable thread, highest priority first (the
  controller's numbers, higher first), until it blocks, ends or yields;
  then it waits on the executor for its wake-up flag (`WAKE`, an
  `Atomic<bool>`: a give, a send, a receive a blocked thread waits for,
  a new thread; the store wakes the task, docs/async.md §9) or the
  earliest timeout. The layer uses nothing of the full executor, so a
  program runs it on either (the beacon on the micro one, docs/beacon.md
  §3; the web server on the full one): a yield is `event.wake()` and a
  `pending()`, a timed wait a loop of `pending()` that tests the flag and
  the clock (`event.now()`), with the deadline in the full executor's
  timer queue (`event.schedule`) or, on the micro executor, a look at
  every tick. One task serves every thread: a `#[pool]`
  task per thread, each on a signal of its own, is what the plan
  describes, and the two-waiters check (docs/exec.md §14.6) cannot follow
  which instance waits on which signal; one waiter on one signal it can.
- A callback that must block (a take, a queue's slot) records what the
  thread waits for and until when, and calls `esp_osi_block`, which
  switches back to `run()`; when resumed it tests its condition again, and
  gives up when its timeout has passed. Outside a blob thread (Mote
  calling the controller) a wait that would block gives up at once, as a
  timeout of 0 does: ESP-IDF's API calls take nothing there that the
  controller's task holds.
- A yield marks the thread runnable after the others; the end of the
  entry (or `task_delete`) ends the thread; its stack stays in the heap.

### 4.1 Stacks

The controller's code and the callbacks it calls run on the thread's
stack in the heap, which `mote stack` does not see; on the stack that
calls them, the two switches push their 64-byte frame and go elsewhere,
so they are `#[c_leaf]` (docs/cabi.md §7) with bounds of 80 and 96 bytes.
`test/blob_osi/size/stack.mt` is the golden.

### 4.2 Critical sections

`mote_osi_mask`/`mote_osi_unmask` nest (the controller's
`global_intr_disable`/`restore`, the PHY's critical sections) over
`hal.cpu.mask`: the outermost restores. Every callback that changes a
table runs in one, so the controller's ISR-side calls (`_from_isr`) and
its task never see half an update; `mote_osi_queue_slot` returns masked
and `mote_osi_queue_done` unmasks, so the C half's copy is inside the
section.

### 4.3 Interrupts

`interrupt_alloc(cpu, source, handler, arg)` gets a slot for the source
(`mote_osi_intr_alloc`, ETS_*_INTR_SOURCE numbers, the manifest's
`VECTORS[1 + source]`); `interrupt_enable`/`disable` set the slot's
enable bit; the slots are atomics, read by `esp_osi.interrupt(source)`,
`#[isr_safe]`, which calls `esp_osi_isr(slot)` for each enabled slot of
the source. The ISRs are `isr/isr.mt`'s: `BT_MAC`, `BT_BB`, `RWBT`,
`RWBLE` (sources 4, 5, 7, 8), part of a program when it calls
`isr.bind()` (`esp_ble.start()` does); the RV32 backend routes each
through the interrupt matrix to a CPU line (Phase 3 task 56b,
docs/rv32.md §4.1).

## 5. The objects (`objects/objects.mt`)

Plain tables with no executor, interrupt or C, so `mote test` runs them
(`std/hal/arch/riscv/esp_osi/tests/`, 13 tests on the C3's machine):

1. **The heap**: first fit over a table of at most `HEAP_BLOCKS` (96)
   blocks covering the heap without a gap, each entry a block's offset
   with bit 0 set while it is used (a block ends where the next starts:
   the size is no entry of its own); sizes and offsets multiples of
   8 (the ilp32 ABI's largest alignment), the heap at most `HEAP_LIMIT`
   (16 MB, so sums of offsets cannot wrap); free merges with free
   neighbours by dropping a boundary; a split that would need one entry
   more gives the whole block.
   `used`, `peak` and `fails` (`esp_osi.heap_used()` …) are what `mote
   size` cannot know. The heap's size is the link's `mote_blob_heap_size`.
2. **Semaphores** (`SEMS` = 24): counting from
   `init` up to `max`; a mutex is a semaphore of max 1 that starts given
   (ESP-IDF's `xSemaphoreCreateMutex` is not recursive; the Wi-Fi table's
   recursive mutexes keep an owner and a depth beside it, docs/wifi.md
   §3.1). `block_size` gives a used block's size (a realloc's copy).
3. **Queues** (`QUEUES` = 8): a ring of `len` items of `item` bytes in
   the heap (each at most 0xFFFF), read and written at slot indices that
   wrap round by a comparison (no division); `queue_slot` gives the offset the next send writes or the
   next receive reads, `queue_done` counts it; `queue_front_slot` and
   `queue_front_done` a send to the front, `queue_count` the items
   waiting (the Wi-Fi table's, docs/wifi.md §3.1).
3a. **Event groups** (`GROUPS` = 4, the Wi-Fi table's): 24 bits each;
   `group_change` sets and clears, `group_take` meets a wait for all or
   any of some bits, clearing them when asked.
4. **Threads** (`THREADS` = 4): what each waits for (a semaphore, a
   queue's room or items, an event group's bits, only its timeout), until
   when; `waiters` gives and clears the
   threads blocked on an object, `timeouts` and `next_timeout` the timed
   waits that are over and the next to end, `highest` the runnable
   thread of the highest priority.

The tables are arrays side by side (a semaphore's `max` of 0, a queue's
`off` of 0 mark a free entry; the threads' `used` is a bit mask), written
so that `pass_checks` proves their indices (docs/passes.md §5): each
function tests an index against its table's length itself, in an `if`
of its own (a test inside `&&` or `||`, or one made by another function,
proves nothing there). The beacon's size gate is why (docs/beacon.md §3).
5. **The rest**: the low-power clock's conversions (bt.c's, on the 40 MHz
   crystal divided to 1 MHz: `LP_US` = 2^19, `LP_FRAC` = 19), xorshift32
   for `rand`, the MAC address from the eFuse words.

## 6. The controller: `hal.arch.riscv.esp_ble`

`use c.esp_ble` generates the controller's API (docs/bindgen.md §5) from
`std/hal/arch/riscv/esp_ble/include/esp_ble.h`: ESP-IDF's `esp_bt.h`
(its configuration struct, modes and power levels), the controller's own
entry points as bt.c declares them, the PHY's as `phy.h` does, the C
half's VHCI glue, and one constant per field of
`BT_CONTROLLER_INIT_CONFIG_DEFAULT()` (bindgen evaluates macros, not
initialisers: the project's `[c] headers` name that directory and
`test/cparse/vendor/`'s ESP-IDF subset with its hand-written
`sdkconfig.h`, whose values the defaults are).

### 6.1 `start()`

ESP-IDF v5.4.1's `esp_bt_controller_init` and `_enable`, in order:
`isr.bind()`; the modem's power domain on, its common clocks on
(`0x78078F`), its blocks reset once (`MODEM_RESET_FIELD_WHEN_PU`,
`0x2A1F`), out of isolation; the BT module's clock on
(`SYSTEM_WIFI_CLK_BT_EN_M`, bits 11, 16 and 17, `0x30800`, which the
common bits do not include) and its blocks reset once (BTBB, RW_BTMAC,
RW_BTLP and their registers', `0x3E08`), as `periph_module_enable` and
`_reset` of `PERIPH_BT_MODULE` do: without that clock the BT block's
registers at `0x60031000` read 0 and drop writes, the exchange memory's
mapping is lost, and the controller's task faults in the ROM's
`r_rf_em_init` storing to `0x3FC00100`; `btdm_controller_rom_data_init`; the OS
table (`osi.register()`, which first tells the ROM's `ets_delay_us`, an
entry of the table, the CPU clock with the ROM's
`ets_update_cpu_frequency`, as ESP-IDF's startup does: the ROM's data
hold the crystal's 40 MHz until then); the low-power clock on the main
crystal divided by 40; the controller initialised with `config()`; the
PHY (`register_chipv7_phy` with ESP-IDF's C3 init data at the default
20 dBm and a full calibration), then `coex_pti_v2()`, the coexistence
arbiter's priorities for BLE, which ESP-IDF's `esp_phy_enable` calls
after the calibration when BT is enabled (without it the controller
runs and answers every command, but the radio neither sends nor
receives); the controller enabled for BLE; the VHCI callbacks.
`API_vhci_host_register_callback` gives -1 until the controller's task
has made the VHCI layer (`r_vhci_init`, from the task's first round),
which ESP-IDF's FreeRTOS runs at once but `run()` only once main
awaits: `start()` tries once, and on -1 leaves the registration to the
transport's first `send`, which yields a round of the executor between
tries (§6.2). Each step's refusal is an `Error`. A refusal after the
controller is initialised takes it down again, as ESP-IDF's error path
does (`bt_controller_deinit_internal`): `btdm_controller_deinit` (after
`btdm_controller_disable` once it is enabled), which deletes the
controller's task before `run()` has resumed it (`start()` runs on
main's stack without yielding) and gives its heap back, all but the
task's stack (§4).

### 6.2 `Vhci`, the transport

`send` first registers the VHCI callbacks if `start()` could not
(`REGISTERED`; between tries `event.wake()` and `await event.pending()`,
a round of the executor in which `run()` resumes the controller's task),
then waits for `API_vhci_host_check_send_available` (the controller's
`notify_host_send_available` sets the flag `READY`) and hands the packet
over from a static buffer (`Vhci` holds nothing); `mote_ble_recv` copies
each event (at most 64 bytes; more, or no room, is counted in
`dropped()`) into a ring of 256 bytes, its length first, and sets the
flag `RX_HAS`, which `recv` waits on when the ring is empty. Flags, so
the binding runs on either executor; the callbacks run on a blob thread,
from `run()`'s task, so no interrupt touches the ring.

### 6.3 The stub PHY

A build for the simulator names `libphy_stub.a` (`c/phy_stub.c`) in
place of `libphy.a` and `libbtbb.a`: it defines what the controller and
`start()` call of them, and its `register_chipv7_phy` returns -1, so
`start()` gives `Error.NoRadio` there: the point where the blob needs
the radio (its `coex_pti_v2`, like its baseband functions, does nothing;
nothing reaches it). The archive committed with `coex_pti_v2` was built
by Espressif's `riscv32-esp-elf-gcc` with `c/build.sh`'s flags
(`-march=rv32imc_zicsr`) and `ar rcsD`, `libesp_osi.a` left as it was:
`c/build.sh`, with Homebrew LLVM, makes both again. `test/blob_osi/sim/` runs that on the simulated C3 with its
mask ROM (docs/sim_esp.md §14): §9 says what runs.

## 7. `drivers.ble` and `hal.traits.Hci`

`hal.traits.Hci` is a controller's host interface: whole H4 packets
(0x01 command, 0x04 event), `send` and `recv`. `drivers.ble`
(`std/drivers/ble`, a package, tier 0, `requires = ["hal.Hci"]`) is one
typed `Advertiser` over it, legacy advertising (Core 5.4 Vol 4 Part E):

- `advertiser(hci)`: HCI_Reset; `advertise(name, payload, interval)`:
  LE Set Advertising Parameters (non-connectable undirected, all three
  channels, 20 ms .. 10.24 s in 0.625 ms units), LE Set Advertising Data
  (Flags, Complete Local Name, the payload as Manufacturer Specific Data
  under the unassigned company 0xFFFF; 31 bytes at most, `TooLong`), LE
  Set Advertising Enable (disabled first when on); `update(payload)`: new
  data, the name kept; `stop()`.
- doc.pdf's form (Phase 3 task 61, docs/beacon.md §2): `init(hci, name)`:
  HCI_Reset, and the data holds the name with no payload yet;
  `set_payload(payload)`: the payload after that name, and at the first
  call the parameters (`INTERVAL_UNITS`, 1600: 1 s, or `advertise`'s last
  interval), the data and enable; while on, the data alone. On a part
  `set_payload` of the beacon's 13-byte `Sample` under `mote-temp` fills
  the 31 bytes exactly.
- Each command waits for its Command Complete or Command Status: a
  non-zero status is `Status(code)`, eight events that answer nothing are
  `BadEvent`. Every sequence (reset; off, parameters, data, on; or a part
  of it) goes through one `exchange` that sends each step's command and
  awaits its answer in a loop, so a program that uses the Advertiser has
  the exchange's state machine once, not once per command (the beacon's
  size, docs/beacon.md §3). A step's command is a row of one constant
  table (`STEPS`: the encoders' bytes, the interval patched in, the data
  appended), not an encoder call; `answer` reads the event in the
  exchange's `[u8; 64]` buffer. The payload is rebuilt in place after the
  name (`ad_payload`, the rest of the 31 bytes zero, as the AdvData's
  non-significant part must be), and the encoders write into
  `[u8; CMD_MAX]` (36), the longest command, and the advertising data
  into `[u8; 31]`.
- The encoders are plain functions. `std/drivers/ble/tests/hci.mt` (11
  tests on the C3's machine) checks every command's bytes against the
  specification's layout, the AD structures, the events, and the
  Advertiser's sequences and refusals against a mock controller (`init`
  and `set_payload` among them): the paths that need no radio.

`std/drivers/ble/examples/advertise.mt` advertises `mote-temp` with a
counter; its project names the archives, the symbol files, the heap and
the headers. It builds (task 56b routed the C3's interrupts) for the
board, with the real PHY; `test/blob_osi/sim/main.mt` is its path with
the stub PHY and a console log, for the simulator.

## 8. Tests

- `sh test/blob_osi/run.sh ./mote .`: the unresolved lists (§1), the
  controller's link (`blob`), the C half on the RV32 simulator
  (`harness`), the symbol files and the heap (docs/link.md §11, §12).
- Golden cases: `test/blob_osi/check.mt` (the layer type-checks),
  `link/main.mt` (`mote size --why` of a callback: kept because C calls
  it by name, no symbol undefined), `size/` (`mote size`, `--unsafe` and
  `mote stack` of the C3 image with the controller and the heap),
  `heap/`, `heap_rv32/`, `bindgen/` (`use c.NAME` on an ESP part),
  `test/types/ok_c_leaf.mt`, `err_c_leaf_place.mt`; `sim/` (the
  controller initialised on the simulated C3 up to the stub PHY, §9:
  `main.run.sim`, the console's log and the report's calls into the mask
  ROM), and `rom_missing` of `run.sh` (the ROM's file not found).
- `mote test std/hal/arch/riscv/esp_osi`, `mote test std/drivers/ble`,
  on the C3's own machine (`test/testing/esp32c3.mt` shows a failure is
  reported there).
- `test/hw/esp32c3/ble.sh [--dry-run] [-p PORT]`: the board run (a
  phone's scanner lists mote-temp); `--dry-run` checks the example and
  its link and prints what the board run does.

## 9. The simulator's run, and what is open

**The simulator's init** (`sh test/golden.sh … test/blob_osi/sim`,
`test/blob_osi/sim/main.run.expected`). With the mask ROM loaded
(docs/sim_esp.md §14), `main.mt` spawns `osi.run()`, logs and calls
`start()`, which runs ESP-IDF's sequence of §6.1 against Espressif's
archive and the ROM: the modem's power and clocks, the ROM's data,
`ets_update_cpu_frequency(160)`, the OS table, the low-power clock, and
`btdm_controller_init`, which makes the controller's task in the blob
heap (22 600 bytes at most). The stub PHY then reports no radio, the
controller is taken down again (4 096 bytes, the task's stack, stay
used), `start()` gives `NoRadio` and the console log says so; main waits,
the core asleep. 35 calls into the ROM, 3 313 instructions there; the
peripherals the init touches are the ones the machine models (RTC_CNTL
and APB_CTRL for the modem's power and clocks, SYSTEM, TIMG0, SYSTIMER,
the interrupt matrix, the USB-Serial-JTAG): no register of the radio.

That is the furthest honest point, and it is where the plan puts it.
Taken further (the controller's task resumed without the PHY's refusal),
the task reads the MAC from the eFuse and then programs the BLE core at
0x60031000 (the first store at 0x60031204), which is the radio's own
digital block: Espressif documents none of its registers and the
simulator models none of them. The example as built for the board (the
real `libphy.a`, `libbtbb.a`) goes further still inside
`btdm_controller_init`: the baseband's `bt_set_chn` sets RF registers at
0x6000E0C4. Neither is modelled; a run that reaches them stops with a
bus error naming the address.

**Open.**

- **The board.** `test/hw/esp32c3/ble.sh` on a SuperMini; the PHY's init
  data and the modem's power-up are ESP-IDF's, unchecked on a board.
- **The C6.** The layer is the C6's too; its part file and archives
  (`libble_app.a`, a different controller, task 64's neighbour) are not
  written.
