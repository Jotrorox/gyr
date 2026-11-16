# Memory-protection guards from the layout

Phase 3, task 66: `[security] mpu = "guard"` in mote.toml makes the startup
program the part's memory protection unit from the layout the compiler
already has, so that a stack overflow, a store into flash or a jump into
RAM that is not code is a fault that names what it hit, before anything is
corrupted. This document is the spec of `src/guard.c` (the region table,
its ARMv8-M encoding, the dump, the trap's text), of the guards in the
Thumb backend (`thumb_guard_table`, `__mpu`, `__guard` in
`src/thumb_rt.c`, the granule-aligned layout in `src/thumb.c` and
`src/thumb_out.c`), of the data stacks' guards (`split` in
`src/stacks.c`), of `PROTECT` (docs/manifest.md §24), of the stack limits
in `mote stack` (`src/stack.c`), of `mote size --mpu`, and of what `mote
sim` and `mote test` say about a guard trap. The simulator's MPU, which
all of it is tested on, is docs/sim_cm.md §5.1.

The Arm half is done: the RP2350's Cortex-M33s (ARMv8-M Main, PMSAv8). The
RISC-V half (the PMP of the ESP32-C3 and of the RP2350's Hazard3 cores)
adds an encoder and a startup sequence over the same table (§10).

| file | what |
|---|---|
| `src/guard.c`, `.h` | the layout a backend states, the region table, the PMSAv8 encoding, `mote size --mpu`'s dump, a guard trap's text (§3, §4, §6, §7) |
| `src/thumb_rt.c` | `thumb_guard_table`, `__mpu`, `__guard`, the HardFault vector (§5, §6) |
| `src/thumb.c`, `src/thumb_out.c` | the data region and `.ramtext` on the granule; the table again after layout; the `guard` line of `mote size` (§3, §7) |
| `src/stacks.c` | a guard above each data stack (§3) |
| `src/stack.c` | each core's stack down to its guard (§5) |
| `src/manifest.c`, `std/hal/device/device.mt` | `PROTECT`, the refusals of §2 |
| `src/comptime_io.c` | `[security]` (§1) |
| `src/sim_cm_mpu.c` | the simulator's MPU (docs/sim_cm.md §5.1) |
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

`PROTECT` in a part's manifest (docs/manifest.md §24) says what unit the
part has: its kind (`"pmsav8"`, `"pmsav6"`, `"pmp"`), its regions and its
granule, the bytes a region is aligned to and the size of a guard.

- **The RP2350** (`pmsav8`, 8 regions, granule 32): guards.
- **The RP2040** (`pmsav6`, 8 regions, granule 256): refused, with the
  reasons, at the value in mote.toml (`test/security/rp2040/`). ARMv6-M's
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
- **`pmp`** is read and printed by `mote check --manifest`; the Thumb
  backend refuses it (it programs ARMv8-M's unit), and the RV32 backend
  will take it (§10).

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
   main stack", else "core N stack";
2. a **guard above each data stack**, one granule: with guards the data
   region starts on the granule, each stack's end is rounded up to the
   granule and the stack moved up against it (its base is the guard's
   start less its share), and the guard follows, so the first byte past a
   stack is its guard's (`split`, docs/stacks.md §5; `mote size --stacks`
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
and `#[ram]` code: 7 (`test/security/table.mt`). A layout that needs more
than `PROTECT.regions` is an error naming the limit and every region
(`test/security/err_regions.mt`); fewer data stacks, no `#[ram]` code or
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

Mote's code runs privileged (thread mode on MSP, handler mode), so AP's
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

Mote's programs run on MSP only (tasks are state machines, docs/async.md),
so `PSPLIM` is not set.

**`mote stack`** ends each core's stack at its limit: its line says "its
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
refused, `test/security/err_hardfault.mt`). `__guard` uses no stack: the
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
5. **The reset**: `SYSRESETREQ`, as `__trap` does. The boot record reports
   the trap on the next boot (bit 15), `hal.power.wake_cause()` gives it:
   `reason` Bounds, `addr` the low 12 bits shifted left by one (kind 3, row
   0: 0x600).

**Telling a guard trap from a check's trap** (`guard_trap_of`): code 4,
a kind of 1 to 4 in bits 8–11, and bits 0–7 equal to the row the table
gives the address at S − 8 complemented. A bounds check's trap writes the
`bl`'s address there, whose complement (0xe…, 0xd…) is outside every row,
so its word would have to hold the row count in its low byte and a kind
in bits 8–11 by chance: possible, rare, and `mote test` would then call a
bounds trap a guard trap. A board's host decodes the word with `mote size
--mpu`'s table.

`mote sim`, for a program it built with guards, prints after its report

```
guard     trap word 0xc300: stack overflow in 'guard: main stack' (row 0) at 0x2000003f
```

and `mote test` says `guard trap: data access in 'flash' (row 1) at
0x10000100` for a test that hit one.

## 7. `mote size --mpu` and the `guard` line

`mote size --mpu FILE` prints the table and the encoding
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

A program without guards is an error. Plain `mote size` has a line after
the bar:

```
guard    ram 96 bytes: 3 guards of 32; flash 440 bytes (__mpu, __guard); 7 of 8 MPU regions
```

On the RP2350 a guard is 32 bytes; the cost is mostly flash: `__mpu`
(about 130 bytes, its literals included) and `__guard` (about 200, with 22
bytes per row). `bytes.txt` records it for each program (§9).

## 8. Tests

`test/security/` (mote.toml: the RP2350, `[security] mpu = "guard"`):

| case | what |
|---|---|
| `overflow_main.mt` | the main stack: a `#[recursive(max_depth = 4)]` that lies runs the stack to its limit; STKOF, `__guard`, "stack overflow in 'guard: main stack'"; the second boot stays (the boot record). `mote sim` also says the stack went past mote stack's bound: the lie |
| `overflow_core1.mt` | core 1's stack overflowed the same way, caught on core 1 |
| `stack.mt` | `mote stack` with both cores' guards |
| `overflow_data.mt` | a store into a data stack's guard, a MemManage fault naming it |
| `flash_write.mt` | a store into flash: "data access in 'flash'" |
| `xn_jump.mt` | a jump into a static in SRAM: "instruction fetch in 'ram'" (XN) |
| `hook.mt` | the `#[trap]` hook after a main stack overflow, run on the whole stack (it reboots into BOOTSEL, which stops the run) |
| `test_guard.mt` | `mote test`'s verdicts: a store into flash, a stack overflow |
| `table.mt` | the dump of a full layout: two cores, a data stack, `.ramtext` |
| `err_regions.mt` | nine regions for eight |
| `err_hardfault.mt` | a program that binds HARDFAULT |
| `rp2040/`, `badtoml/` | the refusals of §2 and §1 |

Every case that faults has a `sim` directive: the corpora
(`test/sim_corpus.sh`, `test/thumb_corpus.sh`) run each `check`, `size`
and `stack` case of the suite and fail on a fault.

Safe Mote cannot store past a data stack or into flash (a push past a
proven bound is not compiled, a checked push or an index traps first, and
there is no pointer to write through), so those cases make the store as C
code would, through a routine the compiler does not see into: `POKE`, two
halfwords (`str r1, [r0] ; bx lr`) in a static, found in the `.data`
image in flash with `hal.cpu.rom_u16` and called there with
`hal.cpu.rom_call(addr, target, value)`. The stack cases need no such
help: a `#[recursive(max_depth = N)]` that lies defeats mote stack with
Mote alone.

**The C call** (with task 52's `extern "C"`): a C function whose `[c]
stack_bound` in mote.toml says less than it takes, called from `fn main`,
overflowing the main stack. The guard catches it as `overflow_main.mt`'s
recursion (MSPLIM does not care who pushes), and `mote sim` names 'guard:
main stack'. The case is for the integrator of tasks 52 and 66: a
`test/security/c_call/` project with the C file, its object built by the
committed script, the lying bound, and the same expectations as
`overflow_main.mt`, in both ISA modes on the board (the M33, and with the
RV32 half the Hazard3).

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
- **What the guards cost.** `bytes.txt`: each program of test/security
  built both ways, `mote size`'s first line without guards and with them,
  and its `guard` line; `UPDATE=1` rewrites it. On the RP2350, 330 to 440
  bytes of flash, 32 bytes of RAM per guard, and in the data region the
  rounding of each stack to the granule.

## 10. The RISC-V half: what the PMP adds

The table is the interface (`src/guard.h`): a backend fills `struct
guard_layout` and calls `guard_build`; it gets the rows in priority order,
each core's `limit`, and `guard_row_of` for the row an address is in.
What the RV32 backend adds:

- **An encoder**, `guard_encode_pmp(t, entries, &e)`, beside
  `guard_encode_pmsav8`: PMP entries are matched in priority order (the
  lowest-numbered entry that matches decides, so overlap is allowed, unlike
  PMSAv8), each NAPOT (a power of two, aligned) or TOR (from the entry
  before it to this one's address, any 4-byte bounds). So the guards come
  first as entries with no permission (R=W=X=0, L=0: machine mode is
  checked only with `mstatus.MPRV` or a locked entry, so the guards and
  the others need **L = 1** to bind machine-mode code, which then cannot
  be changed until reset), then `.ramtext` RX, flash RX, the ROM RX, the
  RAM RW, the peripherals RW; a row whose bounds are not NAPOT takes a TOR
  pair (two entries). The granule is the PMP's (4 bytes on the Hazard3, 4
  on the C3: `PROTECT.granule`); `PROTECT.regions` its entries (16 on
  both); the error of §4 names the entries.
- **The startup**: per hart, once `.data`, `.bss` and `.ramtext` are in
  place (as §5: the fills write the data stacks' guards), write
  `pmpaddrN` and `pmpcfgN` (four entries a register) with `csrw`, the
  locked entries last; there is no stack limit register, so the
  guard under each stack is what catches the overflow, which needs the
  guard at least as large as the deepest single frame the code pushes (the
  stack pointer can step over a guard of one granule: the encoder takes
  the largest frame from `mote stack` and makes each stack guard that big,
  rounded to the granule).
- **The trap handler**: `mcause` 5 (load access fault), 7 (store/AMO access
  fault) or 1 (instruction access fault) with `mtval` the address; kind
  1 for 5 and 7, 2 for 1, 3 when the address is in a stack guard, 4 for
  any other cause; the same row search over the same words and the same
  trap word, so `guard_trap_of`, `mote sim`'s line and `mote test`'s
  verdict serve both. The handler must not use the stack: on a stack
  overflow `sp` is in the guard; it sets `sp` to the hart's top before the
  `#[trap]` hook, as §6 does with MSP.
