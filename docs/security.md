# Memory-protection guards from the layout

Phase 3, task 66: `[security] mpu = "guard"` in gyr.toml makes the startup
program the part's memory protection unit from the layout the compiler
already has, so that a stack overflow, a store into flash or a jump into
RAM that is not code is a fault that names what it hit, before anything is
corrupted. This document is the spec of `src/guard.c` (the region table,
its ARMv8-M encoding, the dump, the trap's text), of the guards in the
Thumb backend (`thumb_guard_table`, `__mpu`, `__guard` in
`src/thumb_rt.c`, the granule-aligned layout in `src/thumb.c` and
`src/thumb_out.c`), of the data stacks' guards (`split` in
`src/stacks.c`), of `PROTECT` (docs/manifest.md §28), of the stack limits
in `gyr stack` (`src/stack.c`), of `gyr size --mpu`, and of what `gyr
sim` and `gyr test` say about a guard trap. The simulator's MPU, which
all of it is tested on, is docs/sim_cm.md §5.1.

Both halves are done. The Arm half: the RP2350's Cortex-M33s (ARMv8-M
Main, PMSAv8). The RISC-V half (§10): the PMP of the RV32 test parts in
the shapes of the RP2350's Hazard3 (`rv32full`) and of the ESP32-C3's core
(`rv32noa`), with its own encoder (`guard_encode_pmp`), startup (`__pmp`)
and handler (`__guard` in `src/rv32_rt.c`) over the same table; the
simulator's PMP is docs/sim_rv32.md §5.1. The RP2350 in RISC-V mode and
the real ESP32-C3 take it with their manifests (tasks 49, 56).

| file | what |
|---|---|
| `src/guard.c`, `.h` | the layout a backend states, the region table, the PMSAv8 encoding, `gyr size --mpu`'s dump, a guard trap's text (§3, §4, §6, §7) |
| `src/thumb_rt.c` | `thumb_guard_table`, `__mpu`, `__guard`, the HardFault vector (§5, §6) |
| `src/thumb.c`, `src/thumb_out.c` | the data region and `.ramtext` on the granule; the table again after layout; the `guard` line of `gyr size` (§3, §7) |
| `src/stacks.c` | a guard above each data stack (§3) |
| `src/stack.c` | each core's stack down to its guard (§5) |
| `src/manifest.c`, `std/hal/device/device.gyr` | `PROTECT`, the refusals of §2 |
| `src/comptime_io.c` | `[security]` (§1) |
| `src/sim_cm_mpu.c` | the simulator's MPU (docs/sim_cm.md §5.1) |
| `src/guard.c` (PMP) | `guard_encode_pmp`, `guard_pmpcfg`, `guard_print_pmp` (§10) |
| `src/rv32.c`, `src/rv32_rt.c`, `src/rv32_out.c` | the stack guard's depth, `rv_guard_table`, `__pmp`, `__guard`, the trap entry's hand-off, the layout on the granule (§10) |
| `src/sim_rv32_pmp.c` | the simulator's PMP and mtval (docs/sim_rv32.md §5.1) |
| `test/security/rv32/`, `rv32noa/`, `rv32e/`, `c_call/` | the RISC-V half's goldens, the refusal without a PMP, the C call (§8) |
| `test/security/` | the goldens, `run.sh`, `identical.txt`, `bytes.txt` (§8, §9) |
| `test/hw/selftest/guard/` | the board's self-test (§8) |

## 1. `[security]`

```toml
[security]
mpu = "guard"      # or "off", the default
```

`mpu` is the one key; its values are `"guard"` and `"off"`. Anything else
is an error at the value or the key (`test/security/badtoml/`). Without
the section, or with `"off"`, nothing of this document happens: the build
is byte for byte the one of the compiler before it (§9).

## 2. Which parts

`PROTECT` in a part's manifest (docs/manifest.md §28) says what unit the
part has: its kind (`"pmsav8"`, `"pmsav6"`, `"pmp"`), its regions and its
granule, the bytes a region is aligned to and the size of a guard.

- **The RP2350** (`pmsav8`, 8 regions, granule 32): guards.
- **The RP2040** (`pmsav6`, 8 regions, granule 256): refused, with the
  reasons, at the value in gyr.toml (`test/security/rp2040/`). ARMv6-M's
  MPU is cheap to program but cannot do what a guard is for: the
  Cortex-M0+ has no MemManage fault and no fault address register (a
  guard hit is a HardFault that cannot say what it hit), no stack limit
  register (an overflow during exception entry is a lockup, not a fault
  the handler sees), and its regions are powers of two of at least 256
  bytes aligned to their size, so a guard under a stack costs 256 bytes and
  the RAM's split into regions rarely fits eight. Naming the region, the
  point of the task, is not possible there.
- **A part without `PROTECT`** (the AVR parts): refused ("its manifest
  declares no PROTECT").
- **`pmp`** (TOR, NA4 and NAPOT) and **`pmp-napot`** (no TOR: Hazard3's)
  are RISC-V's; the RV32 backend programs them (§10) and the Thumb backend
  refuses them (it programs ARMv8-M's unit), as the RV32 backend refuses
  `pmsav8`. `rv32full` (`pmp-napot`, 8 entries, granule 32: the RP2350's
  Hazard3 as its datasheet configures it) and `rv32noa` (`pmp`, 16
  entries, granule 4: the ESP32-C3's core) take guards; `rv32e` (the
  CH32V003's shape) declares no PROTECT and is refused
  (`test/security/rv32e/`).

## 3. The layout and the table

The backend states what it knows in `struct guard_layout` (no part and no
instruction set named): the part's flash, its boot ROM (`PROTECT`), its
RAM, its peripherals, the code in SRAM (`.ramtext`), the end of the
statics, each core that runs a program with its stack's top, and each data
stack with the address where its guard starts. `guard_build` makes the
**region table** of it, rows in priority order (the first row that holds an
address is the one a trap names):

1. a **guard under each core's stack**, one granule: the stack's floor is
   the next core's top below it, else the end of the statics (and of
   `.ramtext`), rounded up to the granule; the guard is the granule there,
   and the core's **limit**, the lowest address its stack pointer may
   take, is the guard's end. With one core running a program it is "the
   main stack", else "core N stack". A backend may ask for a deeper stack
   guard (`stack_guard`: a power of two of at least the granule, the
   guard aligned to its size): the PMP, which has no stack limit
   register, does (§10);
2. a **guard above each data stack**, one granule: with guards the data
   region starts on the granule, each stack's end is rounded up to the
   granule and the stack moved up against it (its base is the guard's
   start less its share), and the guard follows, so the first byte past a
   stack is its guard's (`split`, docs/stacks.md §5; `gyr size --stacks`
   shows the bytes this costs on its `guards` line);
3. **`.ramtext`**, read and execute, the one executable RAM: it starts on
   the granule after the statics and its size is rounded up to it;
4. **flash**, read and execute; 5. the **boot ROM**, read and execute;
6. the **RAM**, read and write, never execute; 7. the **peripherals**,
   read and write, never execute, device memory, from the manifest's I/O
   start to the private peripheral bus at 0xe0000000 (which always has
   the default map, so a region over it would mean nothing).

A row past the last is "outside every region". Everything not in a row
(the gaps of the address map) is no access.

Errors, each naming what it is about: a part whose memory does not start
and end on the granule; no room for a guard under a stack (the stack's
top below the floor plus a granule); a data stack's guard off the granule
or outside the RAM; two guards that would share bytes.

Before layout (`thumb_link`) the size of `.ramtext` is not known: the
table is made with it as one granule, the code emitted for that table's
rows and regions, and the table made again after layout, the words of its
addresses filled in then (symbols of kind `TS_GUARD`). The second table
must have as many rows, and at most as many regions, as the first; else an
error (it cannot happen with the rules above: a guard above `.ramtext`
moves with it).

## 4. ARMv8-M's MPU (PMSAv8)

`guard_encode_pmsav8` turns the table into the unit's registers. PMSAv8
regions may not overlap (an address in two regions is a fault), and
without `PRIVDEFENA` an address in no region is a fault, so **a guard is a
hole**: the regions are the runs of bytes one non-guard row rules, in
address order, cut at every row's start and end. A run joins the region
before it when their access and memory type agree and what lies between
them is nothing (no row and no guard): so the boot ROM and flash are one
region over the unmapped space between them (a store there is refused by
the region, a load is a bus fault as before). A guard inside the RAM
splits it once more, so a layout's regions are: boot ROM and flash 1,
peripherals 1, the RAM's pieces one more than the guards inside it, and
`.ramtext` 2 (itself, and the piece of RAM after it). One core, no data
stack and no `#[ram]` code: 4 of the RP2350's 8; two cores, one data stack
and `#[ram]` code: 7 (`test/security/table.gyr`). A layout that needs more
than `PROTECT.regions` is an error naming the limit and every region
(`test/security/err_regions.gyr`); fewer data stacks, no `#[ram]` code or
no core block makes it fit.

The registers (ARM DDI 0553, D1.2.110–D1.2.119): `MPU_RBAR` = base |
AP (00: read and write, privileged; 10: read-only, privileged) << 1 | XN;
`MPU_RLAR` = (end − 32) | AttrIndx << 1 | EN, AttrIndx 0 for normal
memory and 1 for the peripherals; `MPU_MAIR0` = 0x00000444: attribute 0
normal memory, outer and inner non-cacheable (the RP2350's M33s have no
cache), attribute 1 Device-nGnRE, what the default memory map gives the
peripheral and device regions (B3.5), so the peripherals behave as they
do without guards (an unaligned access to them faults either way); `MPU_CTRL` = 1: `ENABLE`, without
`PRIVDEFENA` (a guard is a hole, not the default map) and without
`HFNMIENA` (the MPU is off at execution priority −1, so the HardFault
handler, §6, runs whatever the fault was).

Gyr's code runs privileged (thread mode on MSP, handler mode), so AP's
unprivileged bit is never set.

## 5. The startup: `__mpu` and the stack limits

`__mpu` is a part of the runtime, called by `bl` with the core's limit in
r0, by `__reset` on core 0 and by each `__coreN` on its core (each M33 has
its own MPU and its own `MSPLIM`):

```
msr  MSPLIM, r0               ; the stack's limit: the end of its guard
ldr  r0, =MPU_CTRL ; movs r1, #0 ; str r1, [r0]          ; off while it is written
ldr  r2, =MAIR0 ; str r2, [r0, #0x2c]
movs r2, #k ; str r2, [r0, #4]                            ; MPU_RNR, each 4 regions
ldr  r2, =RBARk ; str r2, [r0, #8 + 8(k%4)]               ; MPU_RBAR or its alias
ldr  r2, =RLARk ; str r2, [r0, #12 + 8(k%4)]              ;   … for each region the table has
str  r1, [r0, #12 + 8(k%4)]                               ; RLAR 0 for every other region
movs r1, #1 ; str r1, [r0]    ; ENABLE
dsb ; isb ; bx lr
```

Every region of the unit is written (an unused one disabled), so nothing
a boot ROM or a previous image left stays. `__reset` calls it once `.data`,
`.bss` and `.ramtext` are in place (the fills write the data stacks'
guards, which are part of the `.bss` data region), before the boot record,
the clock's start-up hook and the other cores' launch; `__coreN` first
thing. The stack pointer cannot reach the guard: a push or a frame that
would take MSP below `MSPLIM` is a UsageFault (STKOF) before any byte is
written, and an exception frame that would cross it is not stacked
(docs/sim_cm.md §4.1). The guard is what a store through a pointer, a
data stack's overflow or another core's stack meets.

Gyr's programs run on MSP only (tasks are state machines, docs/async.md),
so `PSPLIM` is not set.

**`gyr stack`** ends each core's stack at its limit: its line says "its
guard ends at" where it said "statics end at" or "the next core's stack
at", and a worst case that does not fit above the guard is an error
naming it. The analysis stays exact: `__mpu` is a leaf with one counted
loop-free body, `__guard` an exception entry (36 bytes: the frame, as
`__bad_interrupt`'s) whose `#[trap]` hook is counted on top of the worst
case, which is more than it takes (it runs on the core's whole stack, §6).

## 6. A guard hit: `__guard` and the trap word

SHCSR's MemManage, BusFault and UsageFault enables stay off, so **every
fault is taken as HardFault** (HFSR.FORCED), at execution priority −1,
whatever priority it came from, with the MPU off (no `HFNMIENA`). The
fault's cause is still in CFSR: a guard hit is a MemManage fault (a data
access or a fetch the MPU refused) or a stack overflow (UsageFault STKOF,
or MemManage MSTKERR), taken as HardFault. The HardFault vector of a guard
build is `__guard` (a program that binds `#[isr(HARDFAULT)]` itself is
refused, `test/security/err_hardfault.gyr`). `__guard` uses no stack: the
faulting one may be full.

1. **The kind and the address.** From CFSR (0xe000ed28): STKOF or MSTKERR,
   kind 3 (a stack overflow), the address `MSPLIM − 1`, the last byte of
   the core's guard; else MMARVALID, kind 1 (a data access), the address
   MMFAR (0xe000ed34); else the stacked pc (MSP + 24) with kind 2 (an
   instruction fetch) when IACCVIOL is set, kind 4 (another fault: a bus
   fault, an undefined instruction, …) when not.
2. **The row**: the first row of the table whose start ≤ address < end, an
   unrolled compare against each row's two words; the row count when none.
3. **The trap word** (docs/thumb.md §7) at S − 4, S the top of core 0's
   stack: code 4 in bits 12–14 (Bounds: an access outside what the layout
   gives it; the codes' three bits are taken), the kind in bits 8–11, the
   row in bits 0–7, its complement in the high half; at S − 8, where a
   check's trap writes the `bl`'s address, the complement of the fault's
   address (`~address`: for every address of the RP2350's map that is not
   an address of code, which tells the two apart, below).
4. **The `#[trap]` hook**, if the program has one, with the 16-bit word in
   r0 as `__trap` calls it, on the core's whole stack: MSP is set to the
   core's stack top (core 0: below the reserved words; core N: its top, the
   core told by `CORE_NUMBER`), since the faulting stack may be full.
5. **The reset**: as `__trap` does it (docs/thumb.md §7): `SYSRESETREQ`,
   or the manifest's `system_reset` where it has one (the RP2350's, a
   watchdog reset of the whole system, docs/manifest.md §20.4). The boot record reports
   the trap on the next boot (bit 15), `hal.power.wake_cause()` gives it:
   `reason` Bounds, `addr` the low 12 bits shifted left by one (kind 3, row
   0: 0x600).

**Telling a guard trap from a check's trap** (`guard_trap_of`): code 4,
a kind of 1 to 4 in bits 8–11, and bits 0–7 equal to the row the table
gives the address at S − 8 complemented. A bounds check's trap writes the
`bl`'s address there, whose complement (0xe…, 0xd…) is outside every row,
so its word would have to hold the row count in its low byte and a kind
in bits 8–11 by chance: possible, rare, and `gyr test` would then call a
bounds trap a guard trap. A board's host decodes the word with `gyr size
--mpu`'s table.

`gyr sim`, for a program it built with guards, prints after its report

```
guard     trap word 0xc300: stack overflow in 'guard: main stack' (row 0) at 0x2000003f
```

and `gyr test` says `guard trap: data access in 'flash' (row 1) at
0x10000100` for a test that hit one.

## 7. `gyr size --mpu` and the `guard` line

`gyr size --mpu FILE` prints the table and the encoding
(`test/security/table.expected`):

```
mpu      guard on the rp2350: 3 guards of 32 bytes (96 bytes of RAM), 7 of 8 regions
 row  region                 start       end         access       bytes
   0  guard: core 0 stack    0x20081000  0x20081020  ---             32
 …
   8  outside every region
limit    core 0: the stack pointer stays at or above 0x20081020
pmsav8   region 0  RBAR 0x00000004  RLAR 0x103fffe1  0x00000000..0x10400000  boot rom .. flash
 …
pmsav8   MAIR0 0x00000444, CTRL 0x00000001 (ENABLE; no PRIVDEFENA: a guard is a hole)
```

A program without guards is an error. Plain `gyr size` has a line after
the bar:

```
guard    ram 96 bytes: 3 guards of 32; flash 440 bytes (__mpu, __guard); 7 of 8 MPU regions
```

On the RP2350 a guard is 32 bytes; the cost is mostly flash: `__mpu`
(about 130 bytes, its literals included) and `__guard` (about 200, with 22
bytes per row). `bytes.txt` records it for each program (§9).

## 8. Tests

`test/security/` (gyr.toml: the RP2350, `[security] mpu = "guard"`):

| case | what |
|---|---|
| `overflow_main.gyr` | the main stack: a `#[recursive(max_depth = 4)]` that lies runs the stack to its limit; STKOF, `__guard`, "stack overflow in 'guard: main stack'"; the second boot stays (the boot record). `gyr sim` also says the stack went past gyr stack's bound: the lie |
| `overflow_core1.gyr` | core 1's stack overflowed the same way, caught on core 1 |
| `stack.gyr` | `gyr stack` with both cores' guards |
| `overflow_data.gyr` | a store into a data stack's guard, a MemManage fault naming it |
| `flash_write.gyr` | a store into flash: "data access in 'flash'" |
| `xn_jump.gyr` | a jump into a static in SRAM: "instruction fetch in 'ram'" (XN) |
| `hook.gyr` | the `#[trap]` hook after a main stack overflow, run on the whole stack (it reboots into BOOTSEL, which stops the run) |
| `test_guard.gyr` | `gyr test`'s verdicts: a store into flash, a stack overflow |
| `table.gyr` | the dump of a full layout: two cores, a data stack, `.ramtext` |
| `err_regions.gyr` | nine regions for eight |
| `err_hardfault.gyr` | a program that binds HARDFAULT |
| `rp2040/`, `badtoml/` | the refusals of §2 and §1 |

Every case that faults has a `sim` directive: the corpora
(`test/sim_corpus.sh`, `test/thumb_corpus.sh`) run each `check`, `size`
and `stack` case of the suite and fail on a fault.

Safe Gyr cannot store past a data stack or into flash (a push past a
proven bound is not compiled, a checked push or an index traps first, and
there is no pointer to write through), so those cases make the store as C
code would, through a routine the compiler does not see into: `POKE`, two
halfwords (`str r1, [r0] ; bx lr`) in a static, found in the `.data`
image in flash with `hal.cpu.rom_u16` and called there with
`hal.cpu.rom_call(addr, target, value)`. The stack cases need no such
help: a `#[recursive(max_depth = N)]` that lies defeats gyr stack with
Gyr alone.

**The C call** (`test/security/c_call/`, with task 52's `extern "C"`):
`deep.o`, built from `deep.c` by the committed `build.sh`
(arm-none-eabi-gcc, its hash in `gyr.lock`), is a C recursion that keeps
64 bytes a level; gyr.toml's `[c] stack_bound = 32` says the call takes
32. `overflow_c.gyr` calls `deep(100000)` from `fn main`: gyr stack
believes the bound (52 bytes), the C code's pushes run MSP down to
MSPLIM, and the push that would cross it is the stack overflow
`overflow_main.gyr` has (MSPLIM does not care who pushes): `gyr sim` names
'guard: main stack' and says the stack went past gyr stack's bound. The
RV32 backend does not call C yet (docs/rv32.md §10), so the case is the
M33's; on the board in both ISA modes it is open with task 49.

**The RISC-V half** (§10), on the RV32 test parts:

| case | what |
|---|---|
| `rv32/overflow_main.gyr` | the lying recursion into the main stack's guard: a store access fault, its address worked out from the store (Hazard3's mtval reads 0), "stack overflow in 'guard: main stack'" |
| `rv32/isr.gyr` | the same with a TIMER interrupt every 20 us: `__irq` hands the exception on before touching the stack |
| `rv32/flash_write.gyr`, `rv32/xn_jump.gyr`, `rv32/overflow_data.gyr` | a store into flash, a jump into SRAM, a store into a data stack's guard, through POKE (`sw a1, 0(a0) ; ret`) and `rom_call`, which the RV32 backend has for this (docs/rv32.md §6.7) |
| `rv32/hook.gyr`, `hook.run.sim` | the `#[trap]` hook on the whole stack, its store checked |
| `rv32/stack.gyr` | `gyr stack`: the main stack down to its guard |
| `rv32/test_guard.gyr` | `gyr test`'s verdicts on RV32 |
| `rv32/table.gyr`, `table.run.sim` | the table and the entries with a data stack, `.ramtext` in two NAPOT entries and a handler; run without a fault |
| `rv32/err_entries.gyr` | nine entries for eight |
| `rv32noa/overflow_main.gyr`, `flash_write.gyr` | the same with mtval written (the ESP32-C3's core) |
| `rv32noa/table.gyr`, `table.run.sim` | NA4 for a 4-byte guard, a TOR pair for `.ramtext` |
| `rv32e/err_rv32e.gyr` | the refusal without a PMP |

**The board** (`test/hw/selftest/guard/`, docs/hw.md §15, RP2350 only):
core 0's stack (4 KB, above core 1's top) overflowed by a lying recursion
on the first boot; the second finds code 4, kind 3, row 0 in the boot
record and reboots into BOOTSEL 2 s after its start. Its `guard.run.sim`
is a golden case; `selftest.sh -P rp2350 guard` on a Pico 2 is the
board's evidence, open until a board runs it.

## 9. The numbers: `test/security/run.sh`

- **Byte-identical without guards.** `identical.txt` holds the SHA-256 of
  20 images (test/security's programs for the RP2350 and two for the
  RP2040, self-tests on both parts, the ws2812 two-core example on both,
  the heartbeats and log_temp on the AVR parts) as the compiler of commit
  9b8b8f1, main before this task, built them with its own standard
  library (built from `git archive 9b8b8f1`; test/security's programs in
  a copy of the directory without `[security]`). `run.sh` builds each
  again without `[security]` and compares; it never rewrites the file.
  The seven self-tests' rows were hashed again when their library came to
  arm the watchdog (docs/hw.md §15.1), which the compiler of 9b8b8f1
  cannot build, and the FPU's startup came to or CPACR (docs/thumb.md
  §3): built without `[security]` by that commit's compiler, they lock
  the no-guard build from there on. Every RP2350 row was hashed again so
  when the trap handler came to reset that part through the manifest's
  `system_reset` (docs/manifest.md §20.4), and again when its startup came
  to wait 64 ms for the crystal (docs/hw.md §15.4). The rows whose image
  changed were hashed again when the backend came to leave `system_reset`
  out of a program that can neither trap nor restart (docs/thumb.md §7)
  and to test the banks' done bits by `mvns ; tst.w` (§6.13).
- **What the guards cost.** `bytes.txt`: each program of test/security
  built both ways, `gyr size`'s first line without guards and with them,
  and its `guard` line; `UPDATE=1` rewrites it. On the RP2350, 330 to 440
  bytes of flash, 32 bytes of RAM per guard, and in the data region the
  rounding of each stack to the granule. On the RV32 parts (the programs
  of `rv32/` and `rv32noa/`): `__pmp` and `__guard`, 600 to 750 bytes of
  flash, the stack's guard (a power of two, its alignment below it) and
  the handler's 128-byte save area.
- **The RISC-V half without guards.** `identical.txt` has 13 more lines:
  the programs of `rv32/` and `rv32noa/` that the compiler of commit
  434742f (main before the RISC-V half) builds (those without `rom_u16`
  and `rom_call`, which it refused) and test/rv32's and test/thumb's on rv32full, rv32noa
  and rv32e, hashed as above from `git archive 434742f`, and again from
  `git archive 116d057` (main before the RISC-V half with tasks 49 and
  50, whose RV32 size work, docs/rv32.md §4, §6, changed these images
  and not the guards' absence: the same check, against a compiler with
  the same backend and no guards); and once more from `git archive
  116d057` with the echo gate's RV32 size work (docs/hw.md §17,
  docs/rv32.md §5, §6.1, §6.12) patched into its `src/rv32*.c` (no library
  mode or kept statics there, which the patch's two mentions of them
  became none), whose images equal today's compiler's without guards.

## 10. The RISC-V half: the PMP

The table is the interface (`src/guard.h`): `rv_guard_table`
(`src/rv32_rt.c`) fills `struct guard_layout` as `thumb_guard_table` does
(one hart: the RV32 backend has no core blocks, docs/rv32.md §10; its top
is the stack top below the reserved words), with `stack_guard` set, and
calls `guard_build` and `guard_encode_pmp`.

**The stack's guard.** The PMP has no stack limit register, so the guard
must be deep enough that no frame steps over it. Let F be the largest
frame of the image's functions and handlers (`pushed + locals`) and I the
trap entry's frame (80 bytes, 48 on RV32E; 0 without `#[isr]`), F at
least I and at least 16 (the frame of code the analysis does not see, as
what `rom_call` reaches, is not known: 16 is a floor, not a bound). The guard is the smallest power of two of at least 2F + I and
the granule, aligned to its size (one NAPOT entry). The argument: every
store a frame makes is inside the frame. The first frame whose stack
pointer reaches into the guard started above it, so it reaches at most F
in, and its stores are above the guard's start. The next frame below it
(a call, which must store `ra`, or the trap entry, which stores its
registers at once) starts at least F + I into a guard of 2F + I, so it
lies wholly in the guard and its first store is refused before anything
below the guard is touched. A leaf that stores nothing cannot go deeper.

**The encoder**, `guard_encode_pmp(t, entries, tor, &e)`: the rows in
priority order become entries in the same order, the lowest-numbered
matching entry deciding (overlap is allowed, unlike PMSAv8), every entry
**locked** (L: machine mode is checked only by a locked entry, which then
cannot change until reset). Each row is:

1. one NAPOT entry when it is an aligned power of two (NA4 for 4 bytes);
2. else one NAPOT entry over the smallest aligned power of two that holds
   it, when what that adds is an earlier row's (decided by an earlier
   entry) or no later row's that allows something else: the RAM's 264 KB
   widened to 512 KB over the peripherals' row, which allows the same, and
   the peripherals widened to the whole address space (pmpaddr
   0x1fffffff): what no row holds then gets read and write, never execute,
   where machine mode with no matching entry would be allowed everything;
3. else, with TOR (`pmp`), a pair: an OFF entry with the start, a TOR entry
   with the end;
4. else (`pmp-napot`) the aligned powers of two it is made of, largest
   first.

So the entries of a simple program are four (the stack's guard, flash,
RAM, peripherals); a data stack's guard adds one, `.ramtext` one to a few.
A layout that needs more than `PROTECT.regions` is an error naming the
limit and what each row takes (`test/security/rv32/err_entries.gyr`).
pmpcfg's byte is L (7), A (4:3: OFF 0, TOR 1, NA4 2, NAPOT 3), X, W, R;
a NAPOT pmpaddr is base/4 | (size/8 − 1).

**The startup**: `__pmp`, a leaf `__reset` calls once `.data`, `.bss` and
`.ramtext` are in place (the fills write the data stacks' guards), writes
`pmpaddr0..` with `csrw` and then `pmpcfg0..3` (four entries a register,
the entries lock as they are written; every configuration register of
the unit, those with no entry 0). Without `#[ram]` code the table does not
move with the layout and its values are immediates; with it, the table
is made again after layout as on Thumb (§3) and `__pmp` writes every entry
of the unit from literals the layout fills (`TS_GUARD` words), the unused
ones off.

**The trap**: `mtvec` is `__guard` (aligned to 4), or `__irq` when the
program binds an interrupt; then `__irq` first swaps t0 into `mscratch`,
reads `mcause` and sends an exception to `__guard` before it touches the
stack (on a stack overflow sp is in the guard). `__guard` uses no stack:

1. every register into a save area of 128 bytes below the reserved words
   (x0 as 0, t0 from `mscratch`), so `reserved` is 144 in a guard build;
2. the kind and the address from `mcause`: 1 (instruction access fault)
   kind 2 with `mepc`, the fetch's address; 5 or 7 (load, store/AMO
   access fault) kind 1 with `mtval`, or where the core leaves `mtval` 0
   (Hazard3 hardwires it), the address worked out from the instruction at
   `mepc` and its base register's saved value: a 32-bit load (I-type
   offset), store (S-type), AMO, `lr.w` or `sc.w` (no offset), `c.lw`,
   `c.sw`, `c.lwsp`, `c.swsp`; any other cause kind 4 with `mepc`;
3. the row, as on Thumb; a data access in the stack's guard (row 0) kind
   3, a stack overflow;
4. the trap word and ~address beside it, as §6 has them (so
   `guard_trap_of`, `gyr sim`'s line and `gyr test`'s verdict serve both);
5. the `#[trap]` hook with the word in a0, sp set to the stack top first;
6. the reset: the store of `RESET` (docs/manifest.md §24.4).

`gyr size --mpu` prints the table and the entries
(`test/security/rv32/table.expected`), plain `gyr size` a `guard` line:

```
guard    ram 288 bytes: 2 guards, the stack's 256; and 128 of the handler's save area; flash 740 bytes (__pmp, __guard); 6 of 8 PMP entries
```

`gyr stack` ends the stack at the guard's end (`limit`), as on Thumb.

**What the RP2350 in RISC-V mode needs** (task 49): its Hazard3 manifest
with `PROTECT { kind: "pmp-napot", regions: 8, granule: 32 }`, a hart's
save area and stack top per core once the RV32 backend has core blocks,
and the RP2350-E6 erratum (the PMP's R, W and X fields transposed on the
A2–A4 steppings, as reported: to be checked against the erratum sheet),
which the encoder would then swap for that part.
