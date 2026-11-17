# The RV32 simulator — the specification of `src/sim_rv32*.c`

This file is the spec of the third instruction set the simulators run
(Phase 3, task 47): RV32 cores — the RP2350's Hazard3, the ESP32-C3's
RV32IMC core, an RV32E core — as cores of the Cortex-M simulator's machine
(docs/sim_cm.md), so that the bus, the memory regions with their costs,
the peripheral models, the pins, the script, the report, the trace, the
VCD and the write hook are the ones Phase 2 has, unchanged. Its files:

| file | what |
|---|---|
| `src/sim_rv32.h` | the interface: the decoder, the core flags, an RV32 core's state |
| `src/sim_rv32_dec.c` | the decoder, the compressed encodings' expansion, the cycle tables, llvm-objdump's text (§3, §9) |
| `src/sim_rv32.c` | the cores: execution, the CSRs, traps and `mret`, `wfi`, Xh3irq, the trace, the disassembly (§3–§7, §9) |
| `src/sim_rv32_irq.c` | the ESP32-C3's interrupt matrix, a peripheral model (§6.2) |
| `src/sim_rv32_pmp.c` | the PMP: its CSRs and the check of every access (§5.1) |
| `src/sim_cm.c`, `sim_cm_io.c`, `sim_cm_impl.h` | the machine, the bus and the run both kinds of core share; what changed in them for RV32 is §2 and §8 |
| `src/sim_net.c` | the network device of the machine, behind either kind of core, with its host (`mote sim --net`): docs/sim_net.md |

The code follows this file; when they disagree, the code is wrong or this
file is changed first, in the same commit. Sources, in order of
authority: the RISC-V unprivileged specification (RV32I, M, A, C, Zicsr,
and the B extension's Zba, Zbb, Zbs with Zbkb of the scalar cryptography
extensions) for the instruction set; the privileged specification for
machine mode, its CSRs and traps; the Hazard3 documentation (its
"Instruction Cycle Counts", "CSRs" and "Custom Extensions" sections) for
Hazard3's cycles, its CSRs' implementation-defined parts and Xh3irq;
ESP-IDF's `soc/interrupt_core0_reg.h` and `riscv/vectors.S` for the
ESP32-C3's interrupt matrix. Where this file picks a number or a rule the
documents do not give, it says "the model's"; a measurement on a board
(tasks 50 and 57) wins over it.

## 1. Words

docs/sim_cm.md §1's: an address, a cycle of the machine's clock, time,
a core's executed and asleep cycles. A **parcel** is 16 bits of an
instruction; an instruction is one parcel (a compressed one: its low two
bits are not 11) or two.

## 2. The machine

An RV32 core is a core of a `struct cm_machine` (docs/sim_cm.md §2):
`rv[k]` is 0 for an Arm core of the machine's `arch`, or `RV_ON` with the
flags that shape core k:

| flag | meaning |
|---|---|
| `RV_E` (`e`) | RV32E: 16 registers; an instruction that names x16–x31 is an illegal instruction (§3.2) |
| `RV_NO_A` (`no_a`) | no A extension: its opcodes are illegal instructions (the ESP32-C3) |
| `RV_ZB` (`zb`) | Zba, Zbb, Zbs and Zbkb are there (Hazard3); without it they are illegal instructions |
| `RV_NO_M` (`no_m`) | no M extension: `mul`..`remu` are illegal instructions (an RV32EC part such as the CH32V003; task 48) |

Every RV32 core has C and Zicsr, and M unless `no_m`. The machine's RV32 cores share an
interrupt controller, `rv_irqc` (`RV_IRQC_NONE`, `RV_IRQC_XH3IRQ`,
`RV_IRQC_C3`: §6), over its `nirqs` external interrupt lines, and a cycle
table, `rv_timing` (`RV_TIMING_HAZARD3`, `RV_TIMING_C3`: §3.3). Nothing in
`src/sim_rv32*.c` names a part.

The **machine record** (docs/sim_cm.md §2) describes one with these
statements beside its own:

| statement | meaning | default |
|---|---|---|
| `arch rv32 [e] [no_a] [no_m] [zb]` | every core is an RV32 core with these flags | — |
| `core N v6m\|v8m-main\|rv32 [e] [no_a] [no_m] [zb]` | core N alone (below `CM_MAX_CORES` = 2) is of this architecture: an RV32 core beside an Arm one (§8), or cores with different flags; after `arch` | the machine's `arch` |
| `irqc none\|xh3irq\|c3` | the RV32 cores' interrupt controller (§6); `c3` needs a `periph intmatrix` | `none` |
| `timing hazard3\|c3` | their cycle table (§3.3) | `hazard3` |
| `pmp N GRANULE [napot]` | their PMP: N entries (1 to 16), a granule of a power of two of at least 4 bytes, `napot`: no TOR (§5.1) | none |
| `mtval` | an access fault writes its address to `mtval` (§5.1) | `mtval` reads 0 |
| `irqs N` | the external interrupt lines, 1 to `CM_MAX_IRQS` = 64 (an Arm machine's `nvic IRQS BITS` sets the same count; `nvic` on a machine without an Arm core is an error) | 32 |
| `entry N PC SP` | core N (not core 0) is released at reset at PC with the stack pointer SP: a test machine's stand-in for a launch protocol, for cores of either kind | held |

`boot ADDR` is where an RV32 core 0 starts (§4). `cpuid`, `nvic`'s
priority bits, `fpu` and `systick-ref` are the Arm cores'. Errors are at
their lines (`test/sim/rv32/err_machine.sim`); `irqc` or `timing` without
an RV32 core, and `irqc c3` without the interrupt matrix, are errors at
the record's end. `mote sim --machine FILE --manifest` prints an RV32
core's ISA as a `-march` string, the controller and the cycle table, and
leaves `cpuid`, `nvic` and `systick` out when no core is an Arm core
(`manifest_c3.sim`, `manifest.sim`).

**The test machines**, in `test/sim/rv32/`: `hazard3.machine` (RV32IMAC
with `zb`, Xh3irq over 52 interrupts, Hazard3's cycles, at 1 MHz: 64 KiB
of zero-wait flash at `0x10000000`, 32 KiB of SRAM at `0x20000000`, the
Cortex-M test machine's I/O block of docs/sim_cm.md §8.1 on `P0`..`P7`
with its line on IRQ 5); `rv32e.machine` (`e no_a`, no controller: the
shape of a CH32V003); `c3.machine` (`no_a`, the interrupt matrix at
`0x600c2000`, the C3's cycle table); `xip.machine` (access costs);
`rp2.machine` (a Hazard3 over the RP2 family's models of Phase 2 — the
reset controller, the IO bank, the pads and the SIO at the RP2040's
addresses — which are reused unchanged: a model does not know what kind of
core accesses it); `mixed.machine` (§8). No part is these machines.

**From a manifest** (tasks 49 and 56): a RISC-V part's manifest will fill
the same fields of `struct cm_machine` in `cm_machine_from_manifest`
(`src/driver.c`) — `rv[]` from its core section's ISA, `rv_irqc`,
`rv_timing`, `nirqs`, `boot`, and the interrupt matrix among `periphs[]`
— and everything else as an Arm part's does today. The record has no
statement a manifest cannot express.

## 3. The core

An interpreter for RV32 in machine mode, the only privilege mode it has:
`x0`..`x31` (`x0` reads 0; 16 of them with `e`), the PC, and the CSRs of
§4.1. The instructions:

- **RV32I**: `lui auipc jal jalr`, `beq bne blt bge bltu bgeu`, `lb lh lw
  lbu lhu sb sh sw`, `addi slti sltiu xori ori andi slli srli srai`, `add
  sub sll slt sltu xor srl sra or and`, `fence` and `fence.i` (which do
  nothing: one core's memory order is always the program's), `ecall`,
  `ebreak`. `jalr` clears bit 0 of its target. A shift takes the low five
  bits of its amount.
- **M**: `mul mulh mulhsu mulhu div divu rem remu`. Division rounds
  towards zero; by zero the quotient is all ones and the remainder the
  dividend; `-2^31 / -1` gives `-2^31` and remainder 0. No division traps.
- **A** (not with `no_a`): `lr.w sc.w` and `amoswap.w amoadd.w amoxor.w
  amoand.w amoor.w amomin.w amomax.w amominu.w amomaxu.w`; the `aq` and
  `rl` bits change nothing on these cores. `lr.w` reserves its word;
  `sc.w` stores and writes 0 only when the core holds a reservation for
  the same word, else writes 1 and stores nothing, and ends the
  reservation either way. A store by another core to the reserved word
  ends it (the Cortex-M simulator's global monitor, docs/sim_cm.md §3.1:
  the two kinds of core share it, §8); so do an AMO of the same core and
  `mret` (the model's: the privileged specification allows it, and a
  handler that returns into an `lr.w`/`sc.w` pair of another context must
  not let it succeed).
- **C**: every RV32C encoding (§3.1).
- **Zicsr**: `csrrw csrrs csrrc csrrwi csrrsi csrrci` (§4.1).
- **Zba, Zbb, Zbs, Zbkb** (with `zb`): `sh1add sh2add sh3add`; `andn orn
  xnor clz ctz cpop max maxu min minu sext.b sext.h zext.h rol ror rori
  orc.b rev8`; `bclr bclri bext bexti binv binvi bset bseti`; `pack packh
  brev8 zip unzip`. `zext.h` is `pack` with `rs2` zero and is decoded as
  it. `clz` and `ctz` of 0 give 32.
- **Privileged**: `mret` (§5), `wfi` (§7).

What the simulator faults on or refuses:
- an encoding that is no instruction of the above, one of an extension
  the core's flags leave out, and with `e` one that names x16–x31: an
  **illegal instruction** exception (§5). So are the F and D forms, the
  RV64 forms, `sret`, `uret`, and the extensions the RP2350's Hazard3 has
  beyond these (Zcb, Zcmp, Xh3bextm): a program for this simulator does
  not use them; the backend of task 48 does not emit them.
- `ebreak` and `c.ebreak` stop the run **before** they execute, as a
  debugger would halt: `stop break`, the PC on it, no cycles. A test
  program ends with one. (Breakpoint exceptions, mcause 3, are therefore
  never taken.)

### 3.1 Compressed instructions

A compressed encoding is expanded to the 32-bit base instruction it
abbreviates before anything else looks at it (`rv_expand`, the
unprivileged specification's tables of the C extension), so the core has
one table: `c.addi4spn` → `addi rd', x2, uimm`; `c.lw`, `c.sw` → `lw`,
`sw`; `c.nop`, `c.addi`, `c.li`, `c.addi16sp` → `addi`; `c.lui` → `lui`;
`c.jal`, `c.j` → `jal x1` / `jal x0`; `c.srli c.srai c.andi` → `srli srai
andi`; `c.sub c.xor c.or c.and` → `sub xor or and`; `c.beqz`, `c.bnez` →
`beq`, `bne` with `x0`; `c.slli` → `slli`; `c.lwsp`, `c.swsp` → `lw`,
`sw` on `x2`; `c.jr`, `c.jalr` → `jalr x0` / `jalr x1`; `c.mv`, `c.add` →
`add`; `c.ebreak` → `ebreak`. A `struct rv_insn` keeps which form it was
(`cop`, for the text) and both encodings (`enc`, `base`). The encodings
RV32C does not define are illegal instructions: the all-zero parcel, a
`c.addi4spn` or `c.addi16sp` of 0, `c.lui` of 0, a shift by 32 or more,
`c.lwsp` to `x0`, `c.jr x0`, the RV64 register forms, and the F and D
loads and stores. Of the 49 152 parcels that are not the start of a
32-bit instruction 28 823 are instructions; `test_sim_rv32` checks every
one against its base form.

### 3.2 The flags

`rv_has(insn, flags)` is the one place the flags are applied: an A
instruction with `no_a`, an M instruction with `no_m`, a Zb instruction
without `zb`, and with `e` an
instruction whose `rd`, `rs1` or `rs2` field is a register above x15 (a
shift amount, a CSR instruction's immediate and `lr.w`'s zero field are
not registers). The exception's `mepc` is the instruction, `mcause` 2
(`e_x20.sim`, `no_a.sim`).

### 3.3 Cycles

`rv_cycles` and `rv_cycles_max` (§10) are the only place the cycles are
written; §7 adds what a region costs.

**Hazard3** (`timing hazard3`): the Hazard3 documentation's table, for the
RP2350's configuration (the fast multiplier, two quotient bits a cycle):

| cycles | instructions |
|---|---|
| 1 | everything else: register and immediate arithmetic, `lui`, `auipc`, loads, stores, `mul mulh mulhsu mulhu`, the CSR instructions, the bit manipulation set, `lr.w`, `sc.w`, `fence`, `fence.i`, `wfi` |
| 2 | `jal`, `jalr`, `mret` |
| 1 or 2 | a branch: 1 predicted right, 2 mispredicted |
| 18 | `divu`, `remu`; `div`, `rem`: 19 with a sign correction |
| 4 | an AMO |
| 0 | `ecall`, an instruction that takes an exception: the trap's entry is counted (§5) |
| + 1 | an instruction that uses, as `rs1` or as `rs2` other than a store's data, the register the instruction before it loaded (`lb`..`lhu`, `lr.w`, and `sc.w`'s result): the load-use bubble |
| + 1 | `lr.w`, `sc.w` or an AMO directly after `lr.w` or `sc.w` (one bubble, also when it uses the register) |
| + 1 | a jump, a mispredicted taken branch or an `mret` to a 32-bit instruction at an address 4n + 2: its two parcels are fetched in two bus cycles |

The **branch predictor** is the documentation's: the core remembers the
last taken backward branch and predicts that branch taken; every other
branch is predicted not taken; a branch predicted taken that is not taken
clears it. A trap's entry takes 3 cycles (the documentation's "time for
jumping to `mtvec`" of `ecall`; an interrupt's the same: the model's).
The model's where the documentation is silent: `mret` as a jump, `wfi` and
`fence.i` 1, and the sign correction: a `div` or `rem` with a negative
operand. A write to a PMP CSR takes 3, as the documentation gives (the
trigger CSRs, also 3 there, the simulator does not have).

**The ESP32-C3's core** (`timing c3`): Espressif publishes no cycle
table, so this one is the model's, a four-stage pipeline without a branch
predictor, to be replaced by measurements on the board (task 57): 1 for
everything not named; a load 2; `jal`, `jalr`, `mret` 3; a branch 1, taken
3; `mul`..`mulhu` 2; a divide 34; a trap's entry 4; no bubbles.

## 4. Reset and state

`cms_reset` starts an RV32 core 0 at the machine's `boot` address with
every register 0 (a program sets its own `sp`); the other cores are held
until `cms_core_start(s, core, pc, sp)` or the record's `entry` releases
one, with `x2` = `sp`. `mstatus` is 0 (interrupts off), `mie` 0, `mtvec`
0 (the C3's 1: vectored), `mcountinhibit` 5 (Hazard3's: both counters
inhibited), `meicontext.noirq` 1. A `struct rv_core` holds what an RV32
core has beyond what every core has (`struct cm_core`: its id, state, PC,
time, cycle counts, trap count and depth, reservation, watermark).

### 4.1 The CSRs

A CSR instruction reads the CSR into `rd` and writes it, as the
unprivileged specification says: `csrrw` with `rd` = `x0` does not read
(no read side effect), `csrrs`/`csrrc` with `rs1` = `x0` and the immediate
forms with 0 do not write. A CSR the core does not have, and a write to a
read-only one (addresses with bits 11:10 = 3), are illegal instructions,
as on Hazard3. The CSRs, with their implementation-defined parts as
Hazard3 has them:

| address | CSR | |
|---|---|---|
| `0x300` | `mstatus` | `MIE` (3) and `MPIE` (7) writable; `MPP` (12:11) reads 3: machine mode only |
| `0x301` | `misa` | read-only: `mxl` 1, `i` or `e`, `m` unless `no_m`, `c`, `a` unless `no_a`, `b` with `zb`, `x` with Xh3irq |
| `0x304` | `mie` | `MEIE` (11), `MTIE` (7), `MSIE` (3) |
| `0x305` | `mtvec` | bit 0: vectored; bit 1 reads 0; the base word-aligned. The C3's: vectored only, the base 256-byte aligned (§6.2) |
| `0x310` | `mstatush` | 0 |
| `0x320` | `mcountinhibit` | `cy` (0) and `ir` (2); reset 5 |
| `0x340` | `mscratch` | 32 bits |
| `0x341` | `mepc` | bit 0 reads 0 |
| `0x342` | `mcause` | bit 31 and the low 4 bits (the C3's: 5) |
| `0x343` | `mtval` | 0, writes ignored (Hazard3's); with `mtval` (the C3's core) written as §5.1 says and writable |
| `0x3a0`–`0x3a3`, `0x3b0`–`0x3bf` | `pmpcfg0..3`, `pmpaddr0..15` | §5.1; only with `pmp` |
| `0x344` | `mip` | read-only: `MEIP` from the controller (§6), `MTIP` and `MSIP` the lines a model holds (`rvs_irq_line`) |
| `0xb00`, `0xb80` | `mcycle`, `mcycleh` | the core's executed cycles while `cy` is 0 |
| `0xb02`, `0xb82` | `minstret`, `minstreth` | instructions retired while `ir` is 0 |
| `0xf11`–`0xf14` | `mvendorid`, `marchid`, `mimpid`, `mhartid` | 0, 0, 0, the core's number |
| `0xbe0`–`0xbe5` | Xh3irq's | §6.1; only with `irqc xh3irq` |

A write to a counter or to `mcountinhibit` takes effect after its
instruction: the instruction that frees a counter is not counted, a
counter read sees the count before its own instruction, and one written n
reads n in the next instruction. The PMP's CSRs exist with `pmp` (§5.1).
The trigger and debug CSRs,
`mcounteren`, `mconfigptr`, Hazard3's `msleep` and every user or
supervisor CSR are not there.

## 5. Traps

**Entry** (the privileged specification, 3.1.6–3.1.15): `mepc` is the
instruction that took the exception, or for an interrupt the next one to
execute (after a `wfi` it woke from: the one after it); `mcause` the
cause, bit 31 set for an interrupt; `mstatus.MPIE` becomes `MIE` and `MIE`
0; the PC becomes `mtvec`'s base, or for an interrupt with `mtvec` bit 0
set the base ORed with four times the cause (Hazard3 ORs: the table is
aligned to its size). The entry takes §3.3's cycles from the end of the
last instruction to the start of the handler's first; the instruction
that took an exception counts none.

**Exceptions**: 1 instruction access fault (a fetch from no region, from
a peripheral or from a region without `x`), 2 illegal instruction (§3),
4 load address misaligned and 6 store/AMO address misaligned (a halfword
or word access, `lr.w`, `sc.w`, an AMO at an address not a multiple of
its size: these cores trap on them), 5 load access fault and 7 store/AMO
access fault (no region, a read-only region, an access a peripheral
refuses; an AMO's load too is a store/AMO fault), 11 `ecall`. All are
precise. The report lists each but `ecall` on a `fault` line with its
name and reason (`fault.sim`), at most `CMS_MAX_FAULTS` = 16.

**Interrupts** are taken at an instruction boundary when `mstatus.MIE`
is set: of the bits set in both `mip` and `mie`, the external interrupt
(cause 11) first, then software (3), then timer (7); the C3's are §6.2.

**`mret`**: the PC becomes `mepc`, `MIE` becomes `MPIE`, `MPIE` 1; the
reservation ends; Xh3irq's priority stack is restored (§6.1).

**A trap that cannot be left**: an exception taken at the trap vector
itself (the handler's first instruction faults, or `mtvec` names no
memory) would be taken forever. That is a simulator error naming it
(`lockup: … at the trap vector … itself`, `stop error`), not an endless
run.

The report counts traps per core (`trap core 0: 5 taken, nested 2
deep`): the depth rises at an entry and falls at an `mret`.

### 5.1 The PMP and `mtval`

The privileged specification's physical memory protection (version 1.12,
§3.7), per core, with `pmp N GRANULE [napot]` (from a manifest: its
`PROTECT` of kind `pmp` or `pmp-napot`, docs/manifest.md §28). `pmpcfg0`
to `pmpcfg3` hold four entries' bytes each (R 0, W 1, X 2, A 4:3: OFF,
TOR, NA4, NAPOT; bits 6:5 read 0; L 7), `pmpaddr0` to `pmpaddr15` an
address's bits 33:2; the entries past N read 0 and ignore writes; all are
0 at reset. A locked entry's byte and address ignore writes until reset,
and so does the address below a locked TOR entry. With a grain G (a
granule of 2^(G+2) bytes) of at least 1, NA4 is not selectable and an
entry's `pmpaddr` reads its bits G−1:0 as 0 when it is OFF or TOR; with G
at least 2 a NAPOT entry's bits G−2:0 read 1. A unit without TOR
(`napot`, Hazard3 as the RP2350 configures it) and the unselectable NA4
are WARL: the entry stays OFF (A 0), as Hazard3's documentation says of
NA4.

**The check**, of every fetch, load, store and AMO before the bus sees it:
the lowest-numbered entry that matches any byte of the access decides; if
it matches only some of the bytes the access fails; a locked entry
applies its R, W and X to machine mode (the only mode these cores run),
an unlocked one allows everything; an access no entry matches is allowed.
NAPOT with k trailing ones in `pmpaddr` is 2^(k+3) bytes from `pmpaddr`
with those ones (and the zero above them) cleared, times 4 (`pmpaddr` all
ones: the whole space); TOR is pmpaddr[i−1]·4 ≤ a < pmpaddr[i]·4, from 0
for entry 0. A fetch is checked a parcel (two bytes) at a time. An AMO
needs R and W; `lr.w` R, `sc.w` W. A refused fetch is an instruction
access fault (1), a refused load a load access fault (5), a refused store
or AMO a store/AMO access fault (7); the report's line names the entry:
`store to 0x10000100 in PMP entry 1 (locked, r-x)`.

**`mtval`**: Hazard3 hardwires it to 0. With `mtval` (a machine from a
manifest whose `RISCV.timing` is `c3`: the ESP32-C3's core writes it) a
trap writes it: an access fault or a misaligned access's address (a
fetch's: the parcel's), 0 for every other exception and for an interrupt.

## 6. Interrupt controllers

The machine's external interrupt lines are docs/sim_cm.md §5's:
`cms_irq_level`, `cms_irq_level_core` hold a line high, `cms_irq_pulse`
(and a script's `at T: irq N`) pulses one. For an RV32 core a line is a
level-sensitive request; a pulse is a request that stays until it is
taken, in the controller's own way. With `irqc none` there is no
controller: `mip.MEIP` is the OR of the lines and the pulses, and the
entry to the external interrupt takes the pulses.

### 6.1 Xh3irq (`irqc xh3irq`)

Hazard3's interrupt controller, as its documentation describes version
1.0: the machine's `irqs` external interrupts (52 on the RP2350, at most
64 here), each with an enable, a force bit and a 4-bit priority, and a
three-level stack of preemption priorities. Six CSRs:

| address | CSR | |
|---|---|---|
| `0xbe0` | `meiea` | the enables: bits 31:16 are a window of 16 interrupts |
| `0xbe1` | `meipa` | read-only: the requests, a line held high or a force bit |
| `0xbe2` | `meifa` | the force bits; a pulse sets one; hardware clears one when `meinext` is read and names its interrupt |
| `0xbe3` | `meipra` | the priorities: bits 31:16 are a window of four, 4 bits each |
| `0xbe4` | `meinext` | read: `noirq` (31), or `irq` × 4 (10:2), the highest-priority request that is enabled and not below `meicontext.ppreempt`, the lowest-numbered of equals. Writing 1 to bit 0 (`update`) sets `meicontext.irq` and `noirq` from it and `preempt` to its priority + 1, or to 16 with no request |
| `0xbe5` | `meicontext` | `pppreempt` (31:28), `ppreempt` (27:24), `preempt` (20:16), `noirq` (15), `irq` (12:4), `mtiesave` (3), `msiesave` (2), `clearts` (1), `mreteirq` (0) |

The **window** of an array is chosen by the low bits of the value the
same CSR instruction writes (5 bits for `meiea`, `meipa`, `meifa`; 7 for
`meipra`), whatever the instruction does with the rest: `csrrs a0, meiea,
a0` reads window `a0`, `csrrc` with the index and a mask clears bits of
that window; an instruction that does not write reads window 0. Bits of
interrupts beyond the machine's read 0.

`mip.MEIP` is set when a request is enabled and its priority is at least
`preempt`. **Entering the external interrupt vector** saves the priority
stack (`pppreempt` ← `ppreempt` ← `preempt`'s low four bits), sets
`preempt` one above that request's priority, and sets `mreteirq`; any
other trap clears `mreteirq`. **`mret`** with `mreteirq` set restores it
(`preempt` ← `ppreempt` ← `pppreempt` ← 0) and clears `mreteirq`. So a
handler that re-enables `mstatus.MIE` is preempted only by a higher
priority, and the preempting frame's `meinext` does not show the requests
the preempted frame may be serving (`preempt.sim`, with the
documentation's dispatch loop). `clearts`, written 1, clears `mie.MTIE`
and `mie.MSIE` and reads their values in `mtiesave` and `msiesave` in the
same instruction; those two bits written 1 set the enables again.

### 6.2 The ESP32-C3's interrupt matrix (`irqc c3`)

The C3's core has 31 CPU interrupt lines and no `mie`: the interrupt
matrix, a peripheral (`periph intmatrix NAME BASE SIZE`, the kind
`intmatrix`, on the part at `0x600c2000`), maps each of 62 peripheral
sources — the machine's external interrupt lines 0..61 — to a line and
holds the lines' controls. Its registers, word access only (ESP-IDF's
`INTERRUPT_CORE0_*`):

| offset | register | |
|---|---|---|
| `0x000` + 4 × source | the source's map | the CPU line, 5 bits; 0: none |
| `0x0f8`, `0x0fc` | `INTR_STATUS_0`, `_1` | read-only: the sources' requests |
| `0x100` | `CLOCK_GATE` | bit 0, reset 1; nothing depends on it |
| `0x104` | `CPU_INT_ENABLE` | a bit per line |
| `0x108` | `CPU_INT_TYPE` | 1: the line is edge-triggered |
| `0x10c` | `CPU_INT_CLEAR` | a bit written 1 clears an edge line's latch |
| `0x110` | `CPU_INT_EIP_STATUS` | read-only: the lines pending |
| `0x114` + 4 × line | `CPU_INT_PRI_n` | 4 bits |
| `0x194` | `CPU_INT_THRESH` | 4 bits |
| `0x7fc` | the date | `0x02007210` |

A line is pending while a source mapped to it requests (level), or from a
rise of that request until `CPU_INT_CLEAR` (edge). The core takes, when
`mstatus.MIE` is set, the pending enabled line of the highest priority
that is not under the threshold and not 0, the lowest-numbered of equals
(the comparison with the threshold is ESP-IDF's use of it, a handler
setting it one above its priority; that priority 0 never interrupts and
the tie's order are the model's). `mcause` is the line's number with bit
31; `mtvec` is vectored only, its base 256-byte aligned, so the entry is
`mtvec & ~0xff` + 4 × line, and an exception enters at the base. `mie`
and `mip.MEIP` play no part. Nesting is software's, by raising the
threshold. A pulsed source requests until its line is taken. `c3.sim`
derives a run.

## 7. Memory, time and sleep

The bus is docs/sim_cm.md §6's, with an RV32 core's rules:
- an access finds its region as an Arm core's does; the private
  peripheral bus at `0xe0000000` is an Arm core's own and no memory of an
  RV32 core;
- a region's `wait` states add to every access, fetches included, and a
  cache line's first access since reset costs its `miss` (the XIP model,
  the same configurable cost; each parcel of an instruction is a fetch,
  so a 32-bit instruction across two lines can miss twice); a region's
  `cost` is the Cortex-M's two-cycle memory's and adds nothing here;
- the write hook checks every store of `sb`, `sh`, `sw`, `sc.w` and an
  AMO with its instruction's address (§9.3).

**The run** is docs/sim_cm.md §7's: the core whose time is earliest
steps (the lower-numbered one of two at the same time), an instruction's
accesses reach the peripherals at its start, a pin it drives changes at
its end.

**Sleep**: `wfi` takes its cycle, then the core sleeps until an interrupt
would be taken with `mstatus.MIE` set — a bit in both `mip` and `mie`, or
on the C3 an enabled line not under the threshold — whether `MIE` is set
or not: with it clear the core wakes and goes on after the `wfi`
(`wfi.sim`). A request that is already there is taken before the `wfi`.
Waking takes no cycles beyond the entry's. The core clock (docs/sim_cm.md
§7.1) applies to an RV32 core's cycles as to an Arm core's.

**Hazard3's hints** (task 49; the Hazard3 documentation's custom hint
instructions, on a machine whose `timing` is `hazard3`): `h3.block`,
`slt x0, x0, x0` (0x00002033), sleeps as `wfi` does, and also wakes at an
`h3.unblock` of another core; an unblock posted since the core's last
block (its latch, the Arm event register's model) makes it fall through
and clears the latch. `h3.unblock`, `slt x0, x0, x1` (0x00102033), sets
every other core's latch. Each takes the cycle of an `slt`; the trace
says `h3.block: asleep` and `wake (unblock)`. With the `c3` table they
are the no-ops they are architecturally.

**The watermark**: each core keeps the lowest `sp` (`x2`) it had; the top
it is measured from is the first value its program gave `sp` (or
`cms_core_start`'s), raised by any higher value later. The report's
`stack core N: B bytes (lowest sp 0x…)`, `rvs_lowest_sp`, `rvs_sp_top`.

## 8. An RV32 core beside an Arm core

A machine may have cores of both kinds — the RP2350 can run one Hazard3
and one Cortex-M33 — and the plan uses that only as a test of the model:
`arch v8m-main`, `cores 2`, `core 1 rv32 zb`. Each core steps on its own
instruction set and cycle table over the one bus and the one set of
peripherals; an interrupt line reaches a core's own controller (the NVIC
or §6's); the reservation of an RV32 core and the exclusive monitor of an
Arm core are the same tag, so a store of either ends the other's; the
report, the trace and `expect core K …` name each core's own registers.
A reset requested by the Arm core (`SYSRESETREQ`) resets both.
`test_sim_rv32` and `mixed.sim` add to one word from both cores, the M33
with `ldrex`/`strex` and the Hazard3 with `amoadd.w`, and lose nothing.

## 9. `mote sim --machine`

docs/sim_cm.md §9's command, on a record with an RV32 core: an Intel HEX
image or a raw binary (at `boot`), `--trace`, `--disasm`, `--vcd`,
`--until`, `--regions`, a `.sim` script. The report's lines are the same;
an RV32 core has `stack core N: … (lowest sp …)` and `trap core N: T
taken, nested D deep` for an Arm core's `stack` and `exception` lines,
and its sleep is `until (asleep, wfi)`.

`--trace` prints an instruction as §9's text below, and as its effect the
registers that changed by their ABI names, the CSRs `mstatus`, `mie`,
`mtvec`, `mscratch`, `mepc`, `mcause`, `meicontext` that changed (as the
core holds them: `mstatus` without `MPP`), and the stores; events are the
traps (`external interrupt (IRQ3): trap to …, mepc …`), faults, `wfi:
asleep`, wakes and the `ebreak`.

**The text** of an instruction (`rv_text`) is what `llvm-objdump -d -M
no-aliases` prints: the base mnemonics and the `c.` forms, ABI register
names, immediates in hex (`-0x5`), a branch's target as its address (llvm
adds `<symbol>`), a CSR by name when it is one of §4.1's standard ones
and by number otherwise, `.aq`, `.rl`, `.aqrl` on the A instructions.
`--disasm` prints the loaded parcels line for line as llvm-objdump does,
without its headers and labels; an encoding that is no instruction prints
`<unknown>`. `test/sim/rv32/assemble.sh` compares the two for `disasm.s`,
which has every form.

### 9.1 Scripts

docs/sim_cm.md §9.1's, with an RV32 core's registers in `expect REG V`
and `expect core K REG V`: `x0`..`x31` or the ABI names (`zero ra sp gp
tp t0`.. `s0`/`fp`.. `a0`..), `pc`, `mstatus`, `mie`, `mip`, `mtvec`,
`mscratch`, `mepc`, `mcause`, `mtval`, `meicontext`, `reservation` (the
reserved word's address, 0: none). An Arm core's names are not an RV32
core's (`expect r0` is an error, `err_script.sim`). `expect exceptions N`
counts traps; `expect tailchains` is always 0. `at T: irq N` pulses line
N (§6); `at T: nmi` reaches Arm cores only.

### 9.3 The write hook

docs/sim.md §9.3's regions, as on the Cortex-M simulator (docs/sim_cm.md
§6): `PROG.regions` beside the image, each store checked with its
instruction's address (`writehook.sim`).

### 9.9 `--profile`

docs/sim_cm.md §9.9's, on an RV32 core (task 48): a `jal` or `jalr` whose
`rd` is not zero opens a call at its target (a `jal` to a place in its own
function, not its entry, is a far jump, as Thumb's `bl`), the `jalr zero`
that returns to the call's address with the same sp closes it; a trap
opens an exception at the handler (a vectored entry, `irqc c3`, at
mtvec's base, where the backend's trap entry and its symbol begin, not at
the line's slot), `mret` closes it and its cycles, entry
to the end of the `mret`, are left out of the frames it landed in. The
cycles are the table's: a region's wait states and cache misses are left
out (counted apart for `--xip`), so each number is what `mote timing`
computes (docs/stack.md §12). `mote sim PROG.mt --target PART --profile`
compares them, as for an Arm core. `--gdb` serves Arm cores only.

### 9.8 Limits

docs/sim_cm.md §9.8's; an RV32 machine's interrupts are at most
`CM_MAX_IRQS` = 64, so Xh3irq's arrays have four windows (Hazard3 allows
512 interrupts; the RP2350 has 52), and the C3's 62 sources fit.

## 10. The API (`sim_rv32.h`)

The decoder, for the RV32 backend (task 48: its encodings checked against
the decoder, its choice of compressed forms) and `mote timing` (cycles
written once):
- `int rv_decode(uint32_t word, struct rv_insn *i)`: the kind (`enum
  rv_op`), the size (2 or 4), the extension, the registers the
  instruction names (0 where its format has none), the immediate, the CSR,
  the compressed form and both encodings; returns the size, or 0 for no
  instruction. `rv_is32(parcel)`, `rv_expand(c, &cop)`.
- `rv_has(insn, flags)`: §3.2.
- `rv_cycles(insn, timing)`, `rv_cycles_max`, `rv_trap_cycles(timing)`,
  `RV_LOAD_USE_CYCLES`, `RV_UNALIGNED_JUMP_CYCLES`,
  `rv_uses_early(insn, reg)` (does the instruction use the register in
  the stage a load's data is not there yet): §3.3.
- `rv_text`, `rv_text_line`, `rv_op_name`, `rv_reg_name`, `rv_csr_name`.

The simulator is sim_cm.h's (`cms_new`, `cms_load_hex`, `cms_reset`,
`cms_core_start`, `cms_run`, `cms_step`, `cms_report`, the peripheral
interface, …), on a machine with `rv[]` set. For an RV32 core's own
state: `rvs_reg`/`rvs_set_reg` (0..31 the x registers, then `RVS_R_PC`,
`_MSTATUS`, `_MIE`, `_MIP`, `_MTVEC`, `_MSCRATCH`, `_MEPC`, `_MCAUSE`,
`_MTVAL`, `_MEICONTEXT`, `_RESERVATION`), `rvs_csr_read`/`rvs_csr_write`
(a CSR by address as `csrrs` with `x0` and `csrrw` would, −1 for one the
core lacks), `rvs_flags`, `rvs_traps`, `rvs_lowest_sp`, `rvs_sp_top`, and
for the models that drive them `rvs_irq_line(s, core, RV_MIP_MTIP |
RV_MIP_MSIP, high)`: the timer and software interrupt lines of a core's
`mip` (the RP2350's SIO has both for its Hazard3 cores, task 49).
`cms_cycles`, `cms_asleep`, `cms_time`, `cms_exceptions` (traps),
`cms_stopped`, `cms_asleep_now`, `cms_core_held` work on any core;
`cms_reg` and `cms_set_reg` are an Arm core's. `cms_intmatrix_ops` is the
interrupt matrix's model, listed in `cms_periph_kinds[]`.

## 11. Tests

- `test/sim/rv32/isa.txt`, run by `test/unit/test_sim_rv32.c`
  (`unit:sim_rv32` in `test/run.sh`): 357 single-instruction tests in the
  shape of `test/sim/cm/isa.txt` (the file's header documents it): the
  encoding as clang assembled it, the text llvm-objdump printed for it
  (the decoder must print it too), the state before, the steps, and the
  registers, the CSRs, the SRAM, the PC, the traps and the cycles after,
  worked out by hand from the specifications and the Hazard3
  documentation. They cover every RV32I, M and A instruction with their
  edge cases (the divisions by zero and the overflow, the reservation's
  rules, the AMO set), every compressed form at its limits and the
  compressed encodings that are no instruction, the Zb sets, the CSR
  instructions and each CSR's masks, the counters, traps of every cause,
  `mret`, `wfi` asleep, woken and not woken, Hazard3's branch predictor,
  load-use and exclusive bubbles and the unaligned jump, Xh3irq's arrays,
  `meinext`, `meicontext` and preemption rules, the machine without a
  controller, the three flags (`e` trapping on x16, x20 and x31, `no_a`
  on `lr.w`, `sc.w` and an AMO, the Zb set without `zb`), and the C3's
  cycles and interrupt matrix, and the PMP (§5.1: its CSRs and their
  WARL rules for both shapes, locking, the grain's bits, NAPOT, NA4 and
  TOR matching, the lowest entry's priority, unlocked entries, fetches,
  AMOs and `lr.w`) with `mtval` written and not. The same program checks the cycle tables,
  every compressed parcel against its base form, the memory's costs, the
  API, the machine record's RV32 statements and their errors, and runs
  one Cortex-M33 and one Hazard3 on one word (§8).
- `test/sim/rv32/*.sim`: golden cases running the programs beside them
  (`*.hex`, assembled from the `*.s` with `test/sim/rv32/assemble.sh`,
  which needs LLVM's clang, `ld.lld` and `llvm-objcopy` and is not part of
  the suite; `smoke.bin` is `smoke.hex` as a raw binary). The ones that
  state timing derive their cycles in their comment and assert them:
  `smoke.sim` (with `--trace`), `preempt.sim` (Xh3irq: IRQ 3 preempted by
  IRQ 9, a second IRQ 3 hidden from the preempting frame and dispatched
  by the first, both frames checked in memory), `wfi.sim` (the executed
  cycles stop until a scripted interrupt; `mstatus.MIE` clear wakes
  without taking it; the VCD), `e_x20.sim` (the E subset traps on x20),
  `no_a.sim` (`lr.w` traps on the C3's machine), `c3.sim` (the interrupt
  matrix: a pin's edge through the vector table, the threshold),
  the guards' programs of `test/security/rv32/` and `rv32noa/` (the PMP
  on a whole program, docs/security.md §10),
  `xip.sim` (cache misses, wait states), `rp2.sim` (the RP2 models behind
  a Hazard3: the IO bank's edge interrupt through Xh3irq, the SIO driving
  a pin, the VCD), `fault.sim` (four exceptions and the trap that cannot
  be left); and `mixed.sim` (§8), `writehook.sim`,
  `disasm.sim` (identical to llvm-objdump's), `bin.sim`, `manifest.sim`,
  `manifest_c3.sim`, and the error paths `err_machine.sim`,
  `err_machine2.sim`, `err_expect.sim`, `err_script.sim`.
