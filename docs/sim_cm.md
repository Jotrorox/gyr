# The Cortex-M simulator — the specification of `src/sim_cm*.c`

This file is the spec of the second instruction-level simulator (Phase 2,
task 23): the ARMv6-M core of the Cortex-M0+ with its exceptions, NVIC,
SysTick and sleep, and (task 27) the ARMv8-M Main core of the Cortex-M33
with its FPU, over a bus of memory regions with per-region access
costs and pluggable peripheral models, and the `.machine` record that
describes a machine until the RP2040's manifest does (task 24). Its files:

| file | what |
|---|---|
| `src/sim_cm.h` | the interface: the decoder, the machine, the peripheral interface, the simulator |
| `src/sim_cm_dec.c` | the Thumb decoder, the cycle table, objdump's text (§3, §10) |
| `src/sim_cm_v8.c` | ARMv8-M Main's 32-bit encodings: decoder, text, cycles, execution (§3.1, §3.2) |
| `src/sim_cm_fp.c` | the FPU: decoder, text, the exact IEEE arithmetic, ExecuteFPCheck, the FP state of exceptions (§3.3) |
| `src/sim_cm.c` | the cores, the bus, exceptions, the NVIC and the SCB, SysTick, sleep, the run (§3–§7) |
| `src/sim_cm_io.c` | the `.machine` record, images, the script's own statements, the report, trace, VCD, disassembly (§2, §9) |
| `src/sim_cm_testio.c` | the test machine's I/O block, the first peripheral model, and the list of models (§8) |
| `src/sim_cm_prof.c` | `--profile` (§9.9), the resets' count and the deferred log's decoder for the driver |
| `src/sim_cm_mpu.c` | ARMv8-M's MPU: its registers and the check (§5.1) |
| `src/sim_cm_impl.h` | the state the files share (not an interface) |
| `src/sim_common.c`, `.h` | what both simulators share: text files, Intel HEX, the `.sim` script with its events, decoders and expectations, the write hook's regions, the timeline and the VCD (docs/sim.md §7, §9) |

The code follows this file; when they disagree, the code is wrong or this
file is changed first, in the same commit. Sources, in order of
authority: the ARMv6-M Architecture Reference Manual (ARM DDI 0419) for
the instruction set, the exception model and the system registers; the
Cortex-M0+ Technical Reference Manual (ARM DDI 0484) for the cycles; the
RP2040 datasheet for what a real machine maps (task 24, docs/sim_rp2.md). Where this file
picks a number the documents do not give (§4's return and tail-chain
cycles, §6's cache model), it says so; a hardware measurement (task 29)
wins over it.

## 1. Words

- **Address**: a 32-bit byte address; everything printed or read is one,
  in hex as `0x%08x` (trace columns without the `0x`).
- A **cycle** is one period of the machine's clock (`clock` in the
  record). **Time** is the cycles since the run began, whether a core ran
  or not; a core's **executed cycles** count only the cycles it ran, its
  **asleep** cycles the rest of its time. Each core has its own executed
  and asleep counts; time is the machine's.
- An instruction that starts at time `t` and takes `c` cycles **ends** at
  `t + c`; the next step of that core starts there.

## 2. The machine

The simulator models any machine a `struct cm_machine` describes: the
architecture, the clock, the cores, the NVIC's size, the boot address,
the memory regions with their costs, the peripherals, the pins and the
names of the interrupts. Nothing in `src/sim_cm*.c` names a part. Until
the RP2040's manifest exists, `mote sim --machine FILE` reads the
description from a **machine record**, UTF-8 text, one statement per line,
`#` starting a comment:

| statement | meaning | default |
|---|---|---|
| `version 1` | first, once | — |
| `machine NAME` | the name (at most 31 characters) the report, the VCD and messages use | required |
| `arch v6m\|v8m-main` | ARMv6-M, or ARMv8-M Main (§3.1; its CPUID default 0x411fd210, the Cortex-M33 r1p0) | `v6m` |
| `fpu sp` | ARMv8-M Main with the FPv5 single-precision FPU (§3.3) | none |
| `mpu N` | ARMv8-M Main with the MPU and its N regions, 1 to 16 (§5.1) | none |
| `clock HZ` | the core clock | required |
| `cores N` | 1 or 2 (`CM_MAX_CORES`); core 0 starts at reset, the others are held (§3) | 1 |
| `cpuid V` | what `CPUID` reads | `0x410cc601` (Cortex-M0+ r0p1) |
| `nvic IRQS BITS` | external interrupts and the implemented priority bits: on ARMv6-M at most 32 and 2, on ARMv8-M Main (after `arch`) at most `CM_MAX_IRQS` = 64 and 3 to 8 | `32 2` |
| `boot ADDR` | `VTOR`'s reset value: the vector table holding the initial MSP and the reset vector; 256-byte aligned | required |
| `systick-ref N` | SysTick's reference clock ticks every N processor cycles; 0: there is none and `CLKSOURCE` reads 1 | 0 |
| `region NAME BASE SIZE ACC [cost C] [wait W] [miss M line L]` | memory: `ACC` is `r`, `rw`, `rx` or `rwx` (`w`: RAM, else read-only; `x`: instructions may be fetched); C, W, M and L as §6 says | cost 2 |
| `periph KIND NAME BASE SIZE [cost C] [KEY VALUE]...` | a peripheral model of KIND (§8) over the region, with up to `CM_MAX_PARAMS` = 4 parameters | cost 2 |
| `pins NAME...` | the pins, in order (at most `CM_MAX_PINS` = 32) | none |
| `irq N NAME` | the name of external interrupt N (below 64), for scripts and the trace | none |
| `mirror NAME OF` | region NAME holds region OF's bytes again at its own address (both declared before, of one size, neither a mirror already), with its own cost and cache: the ESP32-C3's flash windows and SRAM buses (docs/sim_esp.md §2.1) | none |
| `maskrom FILE SHA256 REGION...` | the part's mask ROM: the ELF file `mote sim --rom` loads into the regions named (read-only, declared before; their mirrors count too) when its SHA-256 is the one given (docs/sim_esp.md §14) | none |

A machine's cores may also be RV32 cores, or one of each kind: the
statements `arch rv32 …`, `core N …`, `irqc`, `timing`, `irqs` and
`entry` are docs/sim_rv32.md §2's, with everything an RV32 core does.

Regions (`CM_MAX_REGIONS` = 32, peripherals included; `CM_MAX_PERIPHS` =
24) do not overlap and end at the system space, `0xe0000000`: the private
peripheral bus there is the core's own (§5). Every error is at its line
(`test/sim/cm/err_machine.sim`) and nothing runs. `mote sim --machine
FILE --manifest` prints the table the simulator uses
(`test/sim/cm/manifest.sim`).

**The test machine**, `test/sim/cm/m0plus.machine`: ARMv6-M at 1 MHz (a
cycle is a microsecond), 64 KiB of zero-wait flash at `0x10000000` (the
RP2040's XIP address), 32 KiB of SRAM at `0x20000000`, the test I/O block
(§8.1) at `0x40000000` on pins `P0`..`P7` with its line on IRQ 5 (`IO`).
`xip.machine` adds access costs, `dual.machine` a second core. No part is
these machines.

**From a manifest** (task 24, docs/sim_rp2.md §2): a Cortex-M part's
manifest fills the same `struct cm_machine` (`cm_machine_from_manifest`
in `src/driver.c`, as `device_from_manifest` fills the AVR's `struct
sim_device`), its blocks named by model in `periphs[]`, and `mote sim
--target rp2040` selects this simulator by the manifest's architecture.
Such a machine has a core clock at reset other than its clock (`core_hz`,
§7.1), which `--manifest` prints on a `core` line. The record stays for
test machines; it has no statement for the core clock.

## 3. The core

An interpreter for ARMv6-M (ARM DDI 0419, chapters A5–A6): every 16-bit
Thumb instruction of the architecture, and the 32-bit `BL`, `MSR`, `MRS`,
`DSB`, `DMB`, `ISB` and `UDF.W`. The registers: `r0`–`r12`, the two stack
pointers `MSP` and `PSP` (`r13` is the MSP in Handler mode and in Thread
mode with `CONTROL.SPSEL` clear, else the PSP; bits 1:0 always read 0),
`LR`, the PC (reads as the instruction's address + 4), the xPSR (`APSR`'s
N Z C V in bits 31..28, `EPSR.T` in bit 24, `IPSR` in bits 5..0),
`PRIMASK` and `CONTROL` (`nPRIV`, `SPSEL`). Flags follow the manual's
pseudocode: `AddWithCarry` for every addition, subtraction and comparison
(C is "no borrow"), `Shift_C` for shifts by an immediate (0 encodes 32
for `LSR` and `ASR`) and by `Rm[7:0]` (0 leaves the value and C; 32 and
above give 0 or the sign, C as the manual says; `ROR` by a multiple of 32
keeps the value with C = bit 31); logical operations, `MOVS` and `MULS`
set N and Z and keep C and V.

**Cycles** are the Cortex-M0+ TRM's (table 3-1) for zero-wait memory with
its 2-cycle loads and stores; `cm_cycles` (§10) is the only place they are
written, and §6 adds what a region costs beyond them:

| cycles | instructions |
|---|---|
| 1 | data processing, `MOVS`/`MOV`, `ADDS`/`ADD` (not to the PC), `ADR`, `ADD`/`SUB` SP, extend, reverse, `MULS` (the single-cycle multiplier), `CPSIE`/`CPSID`, `NOP`, `YIELD`, `SEV`, other hints |
| 2 | every load and store, `B`, `BX`, `BLX`, `MOV PC, Rm`, `ADD PC, Rm`, `WFI`, `WFE` (then the core sleeps, §7) |
| 1 + N | `PUSH`, `POP` without the PC, `LDM`, `STM` (N registers) |
| 3 + N | `POP` with the PC |
| 3 | `BL`, `MRS`, `MSR`, `DSB`, `DMB`, `ISB` |
| 1, taken 2 | `B<c>` |
| 0 | `SVC`, `UDF`, an undefined or faulting instruction: their exception entry is counted (§4) |

**Privilege**: unprivileged Thread mode (`CONTROL.nPRIV`) ignores `CPS`
and `MSR` to the stack pointers, `PRIMASK` and `CONTROL`; memory
accesses are not checked against privilege (there is no MPU).

What the simulator refuses or faults on:
- **UNDEFINED** on ARMv6-M — every encoding the architecture does not
  define, `UDF`, `UDF.W`, the ARMv7-M/v8-M encodings the decoder knows
  (`CBZ`, `CBNZ`, `IT`, and every other 32-bit one): a HardFault, as on
  the part (§4). The architecture flag (`arch` in the machine, `struct
  cm_insn.arch`, the first architecture that has the instruction) makes
  them instructions on ARMv8-M Main (§3.1), where an UNDEFINED encoding is
  a UsageFault UNDEFINSTR (§4.1).
- **UNPREDICTABLE** forms (a `PUSH`/`POP`/`LDM`/`STM` with no registers,
  an `STM` storing its base when it is not the lowest register, `ADD PC,
  PC`, `CMP` of two low or of the PC in its high form, `BLX PC`, `CPS`
  with other than the `i` bit, `MSR`/`MRS` of a `SYSm` ARMv6-M does not
  have or of SP/PC, an exception return to Thread mode while another
  exception is active): a simulator error naming the instruction (§6 of
  docs/sim.md: `stop error`).
- `BKPT` stops the run **before** it executes (as a debugger would halt):
  its cycles are not counted, the PC stays on it, `stop break`. A test
  program ends with `bkpt`; a program built for the simulator will end
  there when its `main` returns (task 25).

**Two cores**: a `struct cm_core` holds everything a core has — its
registers, its NVIC and SCB, its SysTick, its cycle counts and its
watermark — and the machine has `cores` of them over the one bus. At reset
core 0 starts from the vector table at `boot` (its MSP and reset vector;
`LR` 0xffffffff, as TakeReset sets it), or, on a machine with a second
stage whose image holds it, as the boot ROM starts it (docs/sim_rp2.md
§2.1); the others are **held**: they
execute nothing and their time does not run until `cms_core_start(s,
core, pc, sp)` releases one, which is what the RP2040's launch protocol
(task 36: the SIO FIFO handshake) will call. `test_sim_cm` runs two cores
that way (§11).

### 3.1 ARMv8-M Main: the Cortex-M33 (task 27)

A machine with `arch v8m-main` (the RP2350's manifest, `m33.machine`)
runs ARMv8-M Main (ARM DDI 0553, chapter C2; for every instruction here
it agrees with the ARMv7-M manual, ARM DDI 0403): ARMv6-M's instructions,
`CBZ`/`CBNZ` and `IT`, and the 32-bit encodings a compiler and a HAL use
(`src/sim_cm_v8.c`, the FPU's `src/sim_cm_fp.c`):

- data processing with a modified immediate (`ThumbExpandImm_C`: C from
  bit 31 when the constant rotated, else unchanged) or a shifted register
  (`DecodeImmShift`, `RRX`): `AND BIC ORR ORN EOR ADD ADC SBC SUB RSB TST
  TEQ CMP CMN MOV MVN`, each with and without S; `MOVW`, `MOVT`, `ADDW`,
  `SUBW`, `ADR.W`; `LSL/LSR/ASR/ROR.W` by a register;
- loads and stores of words, halfwords and bytes, signed loads, with
  imm12, negative imm8, pre- and post-index with write-back, a register
  shifted by 0..3, the literal form, the unprivileged `LDRT`/`STRT`
  (plain accesses: no MPU), `PLD`/`PLI` (hints: nothing), `LDRD`/`STRD`,
  `LDM`/`STM` IA and DB with `PUSH.W`/`POP.W` among them;
- `B.W`, `B<c>.W`, `TBB`, `TBH`; `MUL.W MLA MLS UMULL SMULL UMLAL SMLAL`,
  `SDIV`/`UDIV` (towards zero; by 0 the result is 0, or a UsageFault
  DIVBYZERO with `CCR.DIV_0_TRP`; `0x80000000 / -1` is `0x80000000`);
  `BFI BFC UBFX SBFX CLZ RBIT REV.W REV16.W REVSH.W`, `SXTB SXTH UXTB
  UXTH` with a rotation, `SSAT`/`USAT` (Q, bit 27 of the APSR, set by a
  saturation; `MSR APSR_nzcvq` writes it);
- `LDREX`/`STREX` (and the `B`/`H` forms), `CLREX`, `LDA`/`STL`,
  `LDAEX`/`STLEX`: the **local exclusive monitor** of each core tags an
  address and size at a load-exclusive; a store-exclusive succeeds (0 in
  Rd, the store made) only when it is open for the same address and size,
  and opens it either way; `CLREX`, every exception entry and return
  open it, and a store by another core to the tagged bytes does (the
  global monitor, modelled that way; `strex_irq.sim`);
- `MRS`/`MSR` of `MSPLIM`, `PSPLIM`, `BASEPRI`, `BASEPRI_MAX` (a write that
  only raises the mask), `FAULTMASK` (not set at execution priority -1),
  `CONTROL.FPCA`; `CPSID/CPSIE f`; the 32-bit hints (`nop.w` ...).

**IT blocks.** `IT` sets ITSTATE (firstcond and mask, the manual's
`ITAdvance`); an instruction in a block whose condition fails takes one
cycle and does nothing (no fault: `ldreq` from no region is skipped); the
16-bit forms that set the flags outside a block do not inside one (their S
goes; the 32-bit forms follow their S bit). ITSTATE is EPSR's IT bits in
the stacked xPSR (bits 26:25 and 15:10), cleared on entry and restored by
the return (`it_irq.sim`). `IT`, `CBZ`, `CBNZ`, `B<c>`, ARMv8's
unconditional FP forms inside a block, and a branch that is not its last
instruction are UNPREDICTABLE: a simulator error.

**Unaligned accesses.** ARMv8-M Main allows `LDR`, `STR`, `LDRH`, `STRH`
and `LDRSH` (16- and 32-bit forms) to an unaligned address of a memory
region: the access is made byte by byte and takes one cycle more (the
model's). With `CCR.UNALIGN_TRP`, to a peripheral or the System Control
Space, and for `LDM`, `STM`, `LDRD`, `STRD`, the exclusives, the
acquire/release forms, `VLDR`, `VSTR`, `VLDM` and `VSTM`, it is a
UsageFault UNALIGNED.

**Security.** The RP2350's M33 has the Security Extension; the boot ROM
starts an Arm image that declares itself Secure (its IMAGE_DEF, docs/
sim_rp2.md §2.2) in Secure state, and a program of this compiler never
leaves it. The simulator runs everything in Secure state: the registers
above are the Secure ones, `EXC_RETURN` has `S` and `DCRS` set and `ES`
set (so it is ARMv7-M's 0xfffffff1/9/d, and 0xffffffe1/9/d with the FP
frame), and the SAU, `SG`, `TT*`, `BXNS`, `BLXNS`, the Non-secure aliases
of the special registers and the callee-register frame are not modelled
(the instructions are UNDEFINED or UNPREDICTABLE, an access to the SAU a
"not modelled" error). Neither are the DSP extension (`SMUL*`, `QADD`,
`SEL`, the parallel and extend-and-add forms: UNDEFINED), MVE, the MPU
(memory is not checked against privilege), and half- and
double-precision FP.

### 3.2 The Cortex-M33's cycles

The Cortex-M33's TRM gives no per-instruction table; its pipeline is the
Cortex-M4's three stages, so the table is the Cortex-M4 TRM's (ARM DDI
0439, table 3-1 and, for the FPU, table 7-1) at its least where it gives a
range, with the model's choices marked. A hardware measurement (task 29)
wins. ARMv6-M's 16-bit instructions keep §3's cycles on both cores.

| cycles | instructions |
|---|---|
| 1 | 32-bit data processing, `MOVW`, `MOVT`, `ADDW`, `SUBW`, `ADR.W`, shifts, `MUL.W`, `UMULL`, `SMULL`, `UMLAL`, `SMLAL`, bit fields, `CLZ`, `RBIT`, reverses, extends, `SSAT`, `USAT`, `CLREX`, `PLD`, `PLI`, `IT`, hints; FP data processing, `VMOV` (every form but two registers), `VCMP`, `VCVT`, `VSEL`, `VMAXNM`, `VMINNM`, `VRINT`, `VMRS`, `VMSR`; an instruction an IT block skips |
| 2 | 32-bit loads and stores, the exclusives, `LDA`, `STL`, `B.W`, `MLA`, `MLS`, `VLDR`, `VSTR`, `VMOV` of two registers, `WFI.W`, `WFE.W` |
| 1, taken 2 | `B<c>.W`, `CBZ`, `CBNZ` |
| 3 | `LDRD`, `STRD`, `VLDR`/`VSTR` of a D register; FP multiply-accumulate (`VMLA` ... `VFNMS`) |
| 4 | `LDR PC` (2 and a refill of 2), `TBB`, `TBH` |
| 1 + N, + 2 with the PC | `LDM`, `STM`, `PUSH.W`, `POP.W`; `VLDM`, `VSTM`, `VPUSH`, `VPOP` (N words) |
| 14 | `VDIV`, `VSQRT` |
| 2..11 | `SDIV`, `UDIV`: 2 when the divisor is 0 or the quotient 0, else 3 + (clz(divisor) − clz(dividend) + 3) / 4 of the magnitudes (the model's, `cm_div_cycles`; `mote timing` takes 2..11) |

An unaligned access adds 1 (§3.1); an FP instruction that makes the lazy
save adds 17 (§3.3). Exceptions: §4.1.

### 3.3 The FPU

`fpu sp` (and the RP2350's `fpu32`) gives an ARMv8-M Main core the FPv5
single-precision FPU: `S0`..`S31` (`D0`..`D15` their pairs for the
transfers), `FPSCR` (N Z C V, DN, FZ, RMode, and the cumulative flags IOC
DZC OFC UFC IXC IDC; writable 0xf7c0009f), `CPACR`, `FPCCR`, `FPCAR`,
`FPDSCR`, and `MVFR0`..`2` (0x10110021, 0x11000011, 0x00000040). Its
instructions: `VADD VSUB VMUL VNMUL VDIV VSQRT VABS VNEG`, `VMLA VMLS
VNMLA VNMLS` (two roundings), `VFMA VFMS VFNMA VFNMS` (one), `VCMP`,
`VCMPE` (with a register or #0.0), `VMOV` (register, immediate, a core
register either way, two of them either way, a D register), `VMRS` (to a
register or `APSR_nzcv`), `VMSR` (`FPSCR`: other system registers are not
this FPU's), `VLDR VSTR VLDM VSTM VPUSH VPOP` (S and D lists), `VCVT` to
and from 32-bit integers (towards zero; `VCVTR` by FPSCR; `VCVTA/N/P/M`)
and to and from 16- or 32-bit fixed point (to it towards zero, from it to
nearest), `VSEL`, `VMAXNM`, `VMINNM`, `VRINTR/Z/X/A/N/P/M`. Half precision
and doubles are UNDEFINED.

**The arithmetic is the manual's on any host**: integer arithmetic on the
encodings, not the host's `float` (`round_pack` is `FPRound`: the exact
result rounded once, tininess detected before rounding, overflow to
infinity or the largest finite number by the rounding mode, `OFC` and
`IXC` together; `FPProcessNaNs`: a signalling NaN first, quietened with
`IOC`, then a quiet one, in operand order, the default NaN 0x7fc00000 with
`DN` or for an invalid operation; `FZ` flushes a denormal input with `IDC`
and a tiny result with `UFC`; exact zeros +0 but −0 rounding down;
`FPMulAdd`'s quiet-NaN addend with infinity × 0 is the default NaN with
`IOC`; `VMAXNM`/`VMINNM` let a number beat a quiet NaN, +0 beat −0).
FPSCR and FPDSCR reset to 0.

**`ExecuteFPCheck`**: before every FP instruction, CP10's access in
`CPACR` (none, or privileged only from unprivileged Thread mode: a
UsageFault NOCP), then a pending lazy save (`FPCCR.LSPACT`: S0-S15 and
FPSCR stored at `FPCAR`, LSPACT cleared, 17 cycles more), then with
`FPCCR.ASPEN` (reset 1) a new FP context when `CONTROL.FPCA` is 0: FPSCR's
controls (bits 26:22) from FPDSCR, and FPCA set.

**Lazy stacking** (§4.1): an exception taken with `CONTROL.FPCA` set
pushes the extended frame of 26 words (8, then S0-S15, FPSCR and a
reserved word), forcing 8-byte alignment, `EXC_RETURN` bit 4 clear; with
`FPCCR.LSPEN` (reset 1) the FP words are only reserved: `FPCAR` the S0
slot, `LSPACT`, `USER`, `THREAD`, `HFRDY` recorded; without it they are
stored at once (17 cycles more). The handler starts with FPCA clear. Its
return through an extended frame finds LSPACT still set (the handler never
used the FPU: nothing to load, LSPACT cleared) or loads S0-S15 and FPSCR
(17 cycles more); FPCA becomes the inverse of bit 4 (`lazyfp.sim`).

## 4. Exceptions

Exception numbers are ARMv6-M's: 1 Reset, 2 NMI, 3 HardFault, 11 SVCall,
14 PendSV, 15 SysTick, 16 + n external interrupt n. Priorities: NMI −2,
HardFault −1, the others the top `prio_bits` bits of their byte (`SHPR2`
for SVCall, `SHPR3` for PendSV and SysTick, `NVIC_IPRn` for interrupts):
0x00, 0x40, 0x80 or 0xc0, lower is more urgent. The **execution
priority** is the highest priority of the active exceptions (256 in
Thread mode with none), raised to 0 by `PRIMASK`. A pending, enabled
exception is taken at an instruction boundary when its priority is
higher than the execution priority; of several, the highest priority,
then the lowest number. Late arrival (a more urgent exception displacing
one during its stacking) is not modelled: the choice is made when the
entry begins.

**Entry** (B1.5.6): the frame — `r0`, `r1`, `r2`, `r3`, `r12`, `LR`, the
return address, the xPSR — is stacked on the current stack at `(SP −
0x20) & ~4`, so 8-aligned; when that moved the SP by 4 more, bit 9 of the
stacked xPSR says so. The return address is the next instruction for an
interrupt (and the one after `WFI` it woke from) and for `SVC`, the
faulting instruction for a fault. `LR` becomes `EXC_RETURN`: 0xfffffff1
from Handler mode, 0xfffffff9 from Thread mode on the MSP, 0xfffffffd on
the PSP. Then Handler mode, `IPSR` the number, `CONTROL.SPSEL` 0, the
exception active and no longer pending, and the PC from the vector table
at `VTOR + 4 × number` (bit 0 into `EPSR.T`). An asynchronous exception's
entry (not SVCall, not HardFault) sets the event register (B1.5.18).

**Return**: `BX` or a `POP` that loads a value 0xFxxxxxxx into the PC in
Handler mode. Only 0xfffffff1, 0xfffffff9 and 0xfffffffd are valid;
another is a HardFault. The returning exception is deactivated; if a
pending exception's priority is higher than the execution priority the
return goes back to (Thread mode's 256, or 0 with `PRIMASK`; or what the
remaining active exceptions give), it is **tail-chained**: taken at once,
the frame left as it is, `LR` keeping the same `EXC_RETURN`. Otherwise
the frame is unstacked from the stack `EXC_RETURN` names (realigned by
bit 9), with `IPSR` and `EPSR.T` from its xPSR, Thread mode taking
`SPSEL` from it; with `SCR.SLEEPONEXIT` a return to Thread mode then
sleeps (§7).

**Cycles**, counted from the end of the last instruction before the
sequence to the start of the next instruction executed:

| sequence | cycles | source |
|---|---|---|
| entry (`CM_ENTRY_CYCLES`) | 15 | the TRM's interrupt latency with zero-wait memory |
| return (`CM_RETURN_CYCLES`) | 15, after the returning instruction's own (`BX` 2, `POP` 3 + N) | the model's: the eight words unstacked as they were stacked |
| tail-chain (`CM_TAILCHAIN_CYCLES`) | 11, after the returning instruction's own | the model's: NXP's Kinetis L (M0+) figure |

They are constants in `sim_cm.h`, the one place to correct them from a
measurement; the region costs of §6 do not change them. `SVC` and a
faulting instruction count no cycles of their own: the entry's 15 are the
whole cost from the boundary; an invalid `EXC_RETURN` faults after its
instruction's cycles.

**Faults** — all HardFaults, ARMv6-M has no other fault exception: an
UNDEFINED instruction (§3); an instruction in ARM state (`EPSR.T` 0,
after a branch to an even address or a frame's xPSR without T: the
instruction at the target faults); a fetch from no region, from a
peripheral or from a region without `x`; a load or store to no region, an
unaligned word or halfword access (ARMv6-M has no unaligned support), a
store to a read-only region, a non-word access to the System Control
Space, an access a peripheral refuses; `SVC` at an execution priority not
lower than SVCall's (escalation); an invalid `EXC_RETURN`. The report
lists each (`fault` lines, at most `CMS_MAX_FAULTS` = 16, then a count).
A fault at execution priority −1 or −2 (in HardFault or NMI), a frame that
cannot be stacked or unstacked and a vector that cannot be read are a
**lockup**: a simulator error that ends the run (`test/sim/cm/
lockup.sim`).

**Reset**: `cms_reset` (§10), and `AIRCR.SYSRESETREQ` with the key
0x05fa: every core and peripheral is reset, the memories keep their
contents, the report lists the reset (`reset SYSRESETREQ at T`).

### 4.1 Exceptions on ARMv8-M Main

As above, with the Cortex-M33's differences:

- **Numbers and priorities**: 4 MemManage, 5 BusFault, 6 UsageFault, with
  their priorities in `SHPR1`; the implemented priority bits are the
  machine's (`nvic IRQS BITS`, 3 to 8; the RP2350 has 4: sixteen levels).
  `AIRCR.PRIGROUP` n makes bits n..0 of a priority its subpriority: only
  the group priority preempts, the whole priority (then the number)
  orders the pending ones. The execution priority is raised by `BASEPRI`
  (when not 0), to 0 by `PRIMASK` and to −1 by `FAULTMASK`, which every
  return but NMI's clears. A return to Thread mode with other exceptions
  active is allowed (ARMv8-M has no `CCR.NONBASETHRDENA`).
- **Faults**: the configurable faults, with their bits in `CFSR`
  (write one to clear): UsageFault for an UNDEFINED instruction
  (UNDEFINSTR 0x10000), a T bit of 0 (INVSTATE 0x20000), an invalid
  `EXC_RETURN` (INVPC 0x40000), an FP instruction without CP10 (NOCP
  0x80000), the SP below its limit (STKOF 0x100000), an unaligned access
  §3.1 refuses (UNALIGNED 0x1000000), a division by 0 with DIV_0_TRP
  (DIVBYZERO 0x2000000); BusFault for a data access to no region, refused
  by a peripheral, or a store to read-only memory (PRECISERR and BFARVALID
  0x8200, the address in `BFAR`) and a fetch from no region (IBUSERR
  0x100); MemManage for a fetch from a peripheral or a region without `x`
  (IACCVIOL 0x1). A fault whose enable in `SHCSR` (bits 16..18) is clear,
  or whose priority does not preempt, escalates to HardFault and sets
  `HFSR.FORCED`; a HardFault at execution priority −1 (in HardFault or
  NMI, or with FAULTMASK) is a lockup. The report names what was taken:
  `fault core 0 at …: UsageFault: …`, or `HardFault (escalated
  UsageFault): …` (`faults_v8.sim`; ARMv6-M's lines are unchanged).
- **Stack limits**: an instruction that would set the SP below `MSPLIM`
  or `PSPLIM` (the current stack's) does not: the store of a `PUSH` is not
  made, the SP stays, and a UsageFault STKOF is taken at it. An entry
  whose frame would cross the limit stacks nothing, leaves the SP at the
  limit and takes the UsageFault STKOF (or its escalation) instead of the
  exception, which stays pending if it is an interrupt (the model's;
  the manual leaves the stacked words and the SP IMPLEMENTATION DEFINED).
  `MSR` to a stack pointer is not checked.
- **Entry and return**: §3.3's extended frame with `CONTROL.FPCA`;
  ITSTATE and Q in the stacked xPSR; the exclusive monitor opened.
  `EXC_RETURN` 0xfffffff1, 9, d (and 0xffffffe1, 9, d for an extended
  frame, on a machine with the FPU) are the valid values; another is a
  UsageFault INVPC. Cycles (`cm_exc_cycles`; the Cortex-M4's, which ARM
  gives for the M33 too): entry 12, return 10 after its instruction,
  tail-chain 6; 17 more for the FP state stored at entry (LSPEN clear) or
  loaded by a return.

## 5. The NVIC and the SCB

The private peripheral bus `0xe0000000`..`0xe00fffff` is each core's own:
an access goes to the accessing core's registers. Only word accesses are
allowed (B3.2: the System Control Space is word-accessible); a byte or
halfword access is a HardFault. The registers modelled:

| address | register | |
|---|---|---|
| `0xe000e010` | `SYST_CSR` | `ENABLE`, `TICKINT`, `CLKSOURCE` (reads 1 without a reference clock), `COUNTFLAG` (cleared by reading) |
| `0xe000e014`, `018`, `01c` | `SYST_RVR`, `SYST_CVR`, `SYST_CALIB` | 24 bits; a write to `CVR` clears it and `COUNTFLAG`; `CALIB` reads `NOREF` without a reference clock, else 0 |
| `0xe000e100`, `180` | `NVIC_ISER`, `NVIC_ICER` | write 1 to enable / disable; both read the enables |
| `0xe000e200`, `280` | `NVIC_ISPR`, `NVIC_ICPR` | write 1 to pend / clear; both read the pending interrupts |
| `0xe000e400`.. | `NVIC_IPR0`..`7` | a byte per interrupt, the top two bits kept |
| `0xe000ed00` | `CPUID` | the machine's |
| `0xe000ed04` | `ICSR` | `NMIPENDSET`, `PENDSVSET`/`CLR`, `PENDSTSET`/`CLR`; reads `ISRPENDING`, `VECTPENDING` (the exception that would be taken next), `VECTACTIVE` |
| `0xe000ed08` | `VTOR` | bits 31:8 |
| `0xe000ed0c` | `AIRCR` | reads 0xfa050000; `SYSRESETREQ` with the key (§4) |
| `0xe000ed10` | `SCR` | `SLEEPONEXIT`, `SLEEPDEEP`, `SEVONPEND` |
| `0xe000ed14` | `CCR` | reads 0x208 (`STKALIGN`, `UNALIGN_TRP`) |
| `0xe000ed1c`, `020` | `SHPR2`, `SHPR3` | SVCall; PendSV and SysTick |

On ARMv8-M Main also: `ICTR` (0xe000e004), the second words of
`NVIC_ISER`/`ICER`/`ISPR`/`ICPR` (64 interrupts) and `NVIC_IABR`
(0xe000e300, active, read only), `AIRCR.PRIGROUP`, `CCR` (UNALIGN_TRP,
DIV_0_TRP, BFHFNMIGN, STKOFHFNMIGN writable; reset 0x201), `SHPR1`
(0xe000ed18), `SHCSR` (0xe000ed24: the three enables, and the active bits
of the system exceptions), `CFSR`, `HFSR` (write one to clear), `MMFAR`,
`BFAR`, `AFSR` (0), `CPACR` (0xe000ed88: CP10 and CP11 with the FPU, and
the bits `SWD.rom_cpacr` names, which a machine with the boot ROM's
stand-in starts with: docs/sim_rp2.md §2.3; the others RAZ/WI), `STIR`
(0xe000ef00), `FPCCR`, `FPCAR`, `FPDSCR`, `MVFR0`..`2`; and byte and
halfword accesses to `NVIC_IPR` and the `SHPR`s, which ARMv8-M allows;
with `mpu N` in the machine record, the MPU (§5.1). The SAU, the debug
and trace blocks are not modelled (the error below).

Any other address of the private peripheral bus is a simulator error
naming it ("a register of the private peripheral bus the simulator does
not model", `test/sim/cm/unmodelled.sim`) rather than a silent zero.

**Interrupt lines** (`cms_irq_pulse`, `cms_irq_level`, §8): an external
interrupt goes to every core's NVIC, as the RP2040 wires most of them;
`cms_irq_level_core` holds a line of one core's NVIC only (the RP2040's
SIO FIFO and IO bank interrupts, docs/sim_rp2.md §5, §6). A
pulse sets the interrupt pending (also while it is active: it is taken
after the return, which is how the tail-chain of `nested.sim` comes
about). A level holds it pending while high and the interrupt is not
active (B3.4.1's level-sensitive interrupts): a handler that does not clear
its source is entered again after its return. With `SCR.SEVONPEND` an
interrupt that becomes pending sets the event register.

### 5.1 The MPU (ARMv8-M's PMSAv8)

`src/sim_cm_mpu.c`, per core, on an ARMv8-M Main machine whose record says
`mpu N` (1 to `CM_MPU_MAX` = 16 regions; the RP2350's manifest gives 8,
docs/manifest.md §28, and `mote sim --target rp2350` builds its machine
with them). ARM DDI 0553: the registers of D1.2.110–D1.2.119, the check of
B5 (`MPUCheck`).

| address | register | |
|---|---|---|
| `0xe000ed90` | `MPU_TYPE` | `DREGION` = N in bits 15:8, `SEPARATE` 0; writes ignored |
| `0xe000ed94` | `MPU_CTRL` | `PRIVDEFENA` (2), `HFNMIENA` (1), `ENABLE` (0); 0 at reset; `HFNMIENA` without `ENABLE` is UNPREDICTABLE, a simulator error |
| `0xe000ed98` | `MPU_RNR` | the region RBAR and RLAR name; N or more is a simulator error |
| `0xe000ed9c`, `da0` | `MPU_RBAR`, `MPU_RLAR` | region `MPU_RNR`'s: `BASE[31:5]`, `SH`, `AP[2:1]`, `XN`; `LIMIT[31:5]`, `AttrIndx[3:1]`, `EN`; RLAR's bit 4 RES0 |
| `0xe000eda4`..`db8` | the aliases 1–3 | alias n is region `MPU_RNR[7:2]:n` |
| `0xe000edc0`, `dc4` | `MPU_MAIR0`, `MPU_MAIR1` | kept (the memory types change nothing here: no cache) |

**The check**, for every data access, each word of an exception frame
stacked or unstacked, and each instruction fetch (its first and last
byte): with the MPU off, or at a negative execution priority (HardFault,
NMI, `FAULTMASK`) without `HFNMIENA`, nothing; the private peripheral bus
always has the default map; else the enabled regions whose base..limit|31
hold the address: none, the default map for privileged code with
`PRIVDEFENA` and a fault otherwise; two or more, a fault; one, its `AP`
(00 read and write privileged, 01 any, 10 read-only privileged, 11 any)
and `XN` for a fetch. What the default map allows is the bus's (§6): the
model only refuses.

**The faults**, MemManage (exception 4, enabled by `SHCSR.MEMFAULTENA`,
else HardFault with `HFSR.FORCED`, §4.1's escalation): a refused load or
store `DACCVIOL` with `MMARVALID` and the address in `MMFAR`, the access
not made; a refused fetch `IACCVIOL`, `MMFAR` not written; a refused word
of a frame being stacked `MSTKERR` (the words below it stacked, the SP the
frame's, the MemManage fault or its escalation taken in place of the
exception, which stays pending; a lockup at priority −1); of a frame being
unstacked `MUNSTKERR` (nothing popped, the fault entered in the return's
place). The report's fault line says which address and why ("store to
0x10000100 in MPU region 0, which is read-only").

The tests are `isa.txt`'s MPU block (§11): every row of the check, the
faults and their registers, from the manual.

## 6. Memory and the bus

The bus maps the machine's regions; each access finds its region:
- a **RAM** region (`rw`) holds bytes, little-endian; a **read-only**
  region (`r`, `rx`: flash, ROM) holds the image, and a store to it is a
  HardFault; a **peripheral** region calls its model (§8) with the offset;
  the private peripheral bus is §5; anything else is a HardFault.
- **Costs**: a single load or store in a region takes its `cost` (2 by
  default, the TRM's cycles; 1 for a single-cycle I/O port like the
  RP2040's SIO) plus its `wait` states; `LDM`, `STM`, `PUSH` and `POP`
  keep the TRM's one cycle per word and add each word's wait states (their
  `cost` does not apply). An instruction fetch adds its region's `wait`
  states. A region with `miss M line L` sits behind a cache: the first
  access (fetch or data) to each L-byte line since reset costs M more
  cycles, every later one nothing. That is the whole cache model: XIP is
  "a fixed miss cost", enough for `mote timing` to say "bounded" honestly
  and for `#[ram]` code to be exact (task 28); capacity and replacement
  are not modelled (`test/sim/cm/xip.sim` derives a run's cycles). A
  model may serve the misses (`cms_set_miss_hook`: the RP2040's XIP_SSI
  checks at each miss that the flash would answer the read it makes,
  docs/sim_rp2.md §9); the cost stays M.
- Exception stacking and unstacking cost what §4 says, whatever the
  region.

The **write hook** (docs/sim.md §9.3, `simc_check_regions`) checks every
store to a RAM region — `STR`, `STRH`, `STRB`, `STM`, `PUSH` and an
exception's stacking — with the storing instruction's PC (for stacking,
the return address); a store reports at most one hit. Regions are
`.regions` files with 32-bit addresses, `PROG.regions` beside `PROG.hex`
by default.

## 7. Time, sleep and SysTick

**The run**: each step is one step of one core — an instruction, an
exception entry, a wake-up, or a stretch of sleep. The core that steps is
the one whose time is earliest (a running core before a sleeping one at
the same time); the machine's time is that core's, and the script's events
and the peripherals' clocks are brought up to it first. With one core this
is the AVR simulator's rule (docs/sim.md §7): an instruction's accesses
reach the peripherals at its start, their clocks then run through its
cycles; a pin it drives changes at its end, `t + c`, which is when the
timeline records it.

**Sleep**: `WFI` takes its 2 cycles, then the core sleeps; it wakes when
an exception is pending whose priority is higher than the execution
priority computed without `PRIMASK` — so with `PRIMASK` set it wakes
without taking it and goes on after the `WFI` (`wfi.sim`). `WFE` with the
event register set clears it and goes on (2 cycles); otherwise the core
sleeps until the event register is set (`SEV` on any core sets every
core's; §4, §5) or an exception would be taken, and clears it on waking.
`SLEEPDEEP` changes nothing but the report's word (`until (asleep, wfi,
deep)`). Waking takes no cycles beyond the entry's 15. Asleep, a core's
executed cycles stop and its asleep cycles run; a sleeping core's time
moves straight to the next thing that could wake it: a script event, a
peripheral's next event, its SysTick's next count to 0, the time of
another core that runs or that sleeps with a wake already pending (that
one steps first at its time and may wake this one: before task 36's
executor per core a second sleeping core could not, and a core asleep at
the same time as one about to wake slept past it), or the end of the run.

**SysTick**, per core (B3.3): with `ENABLE` the counter decrements on
every processor clock (`CLKSOURCE` 1, or no reference clock) or on every
reference tick (every `systick-ref` cycles of time, at multiples of it);
from 0 it reloads `RVR` on the next tick, and counting from 1 to 0 sets
`COUNTFLAG` and, with `TICKINT`, pends SysTick — every `RVR + 1` ticks.
`RVR` 0 never signals again. It counts asleep too. The counter is brought
up to date lazily, at each access and each step, in closed form, so a
long sleep costs nothing; the store that enables it gives it its first
tick in its own first cycle (`systick.sim` derives the timing).

Without a script's `until` or `--until`, a run ends after 1 s of time.

### 7.1 The core clock

A machine's clock is the time base; the cores run at the **core clock**,
which starts at `core_hz` (the clock when 0) and changes when a model
calls `cms_set_core_clock(s, hz)` (the RP2040's clk_sys, docs/sim_rp2.md
§4). A core cycle then takes clock / hz cycles of time, carried as a
fraction per core (`core_time`): an instruction of c cycles moves its
core's time by c × clock / hz with the remainder kept, so no time is
lost over a run; exception entry, return and tail-chain likewise. A
core's executed cycles count core cycles; time, the asleep cycles, the
script's times, the peripherals' clocks and the VCD are in time-base
cycles. While the two differ, SysTick on the processor clock counts
time-base cycles (the startup that changes the clock does not use it; its
reference tick is exact). `cms_core_clock` gives the core clock.

## 8. Peripherals

A model is a `struct cms_periph_ops` (`sim_cm.h`): its kind (the name a
machine's `periph` statement uses), the size of its state, and hooks —
`init` (check the parameters), `reset`, `read` and `write` of 1, 2 or 4
bytes at an offset (returning −1 is a bus error: HardFault), `next` (the
time of its next change of state on its own) and `advance` (run its clock
to a time), `pin_changed` (a pin's logic level changed), `report` and
`reg_name` (for the trace). It reads the time with `cms_now`, raises its
interrupt lines with `cms_irq_pulse`/`cms_irq_level` and drives pins with
`cms_pin_drive` (low, high, or z to let go), asks which core is accessing
(`cms_core`), finds the models it works with (`cms_find_periph`) and
reads a pin's value (`cms_pin_level`, `cms_pin_model_drive`). The models
are listed in `cms_periph_kinds[]`: `testio` (§8.1) and the RP2 family's
`resets`, `xosc`, `pll`, `watchdog`, `clocks`, `timer`, `pads`, `sio`,
`pl011`, `iobank`, `ssi`, `qspipads` (task 26) and the stand-in `absent`
(task 24, `src/sim_rp2.c`, docs/sim_rp2.md), `pio` (task 41, `src/sim_pio.c`, docs/sim_pio.md)
and `dma` (task 37, `src/sim_dma.c`, docs/sim_rp2.md §13), and the
simulator's own network device `netdev` (Phase 3 task 62, `src/sim_net.c`,
docs/sim_net.md).

**A bus master that is not a core** (the DMA) reaches memory and the
peripherals with `cms_bus_access(s, write, addr, size, &v, why, n)`: a
load or store of 1, 2 or 4 aligned bytes as a core's reaches them (a
peripheral's `read` or `write` hook, a cache line marked as filled, the
global monitor's tags cleared by a store), but not the System Control
Space; a store to RAM goes through the write hook as if core 0's current
instruction made it (§9.3). It returns −1 with the reason for no region,
a read-only region, a refusing block or a misaligned address.

**Exact models.** A model whose pins must change at their own cycles
(the PIO's, the DMA's transfers, the PL011's bits: docs/sim_rp2.md §8, always
exact, with no event while no frame is under way) turns itself exact with `cms_exact(p, 1)` while it has
something running, and off with `cms_exact(p, 0)`. While exact, its
`next` events are steps of their own: before a core's step the run
first takes every exact event earlier than that core's time, one at a
time (the script's events up to it, then every model advanced to it); and
after an instruction, the exact events before its end are taken the same
way, each at its time, with the pins the instruction itself drove held
back until its end, where the timeline records them as always (§7). So
the timeline stays in time order and both kinds of edge are exact. A
model turned off is not advanced either (it must have nothing to do on
its own until it turns on again), so an idle one costs the run nothing.

A pin's level: what a model drives; else what the script drives; else
z. A pin both drive is contention: the model wins and a warning names
the pin, once.

### 8.1 The test I/O block (`testio`)

The test machine's only peripheral (no part has it), word access only:

| offset | register | |
|---|---|---|
| 0x00 | `OUT` | the level of each pin whose `OE` bit is set |
| 0x04 | `OE` | 1: the block drives the pin; 0: lets it go |
| 0x08 | `IN` | the pins' logic levels (read only; writes are ignored) |
| 0x0c | `EDGE` | a bit per pin, set by a rising edge; write 1 to clear |
| 0x10 | `IRQEN` | the bits of `EDGE` that raise the line |

Its parameter `irq N` names its interrupt line, level-sensitive: high
while `EDGE & IRQEN` is not 0 (`pin.sim`).

## 9. `mote sim --machine`

    mote sim PROG.hex|PROG.bin --machine FILE [SCRIPT.sim] [--script FILE]
             [--until TIME] [--vcd FILE] [--trace] [--regions FILE]
    mote sim --disasm PROG.hex --machine FILE
    mote sim --machine FILE --manifest

runs an Intel HEX image (data in the machine's memory regions; anywhere
else an error at its record) or a raw binary (loaded at `boot`) on the
machine, until `--until`, a `bkpt`, or a simulator error, and prints the
report. A program's `.mt` files run with `--target` (the Thumb backend
builds them, docs/thumb.md §11), not with a `.machine` record; such a
run takes `--profile` (§9.9), checks the run against `mote stack` and
`mote timing` (docs/stack.md §6, §10) and decodes the program's deferred
log (docs/fmt.md §6: the log table's UART pin and baud, the records
printed after the report as `log` lines, as the AVR simulator prints
them), and an image's (`PROG.hex`, `.bin`, `.uf2`) from the record
`PROG.fmt` beside it, whose clock it does not take: the models keep their
own (test/rp2040/gate.sh); `--log FILE` with a program's `.mt` files writes
the decoded log as `mote flash --monitor` prints it, headed as simulator
output (the gate's ten-minute frame log, docs/hw.md §14.4); `--frames`
decodes the USB-Serial-JTAG console's bytes (else the log table's UART)
as std.bytes frames instead of records (docs/fmt.md §6.1), printed and
written by `--log` the same way (the beacon's log, docs/beacon.md §5); `--bootloader`
is the AVR simulator's. Exit codes, the script, the expectations, `print`, `uart`
decoders, the timeline and `--vcd` are docs/sim.md §6 and §9's, through
`sim_common.c`. The report:

    stop      break at 0x100000d6
    time      230 cycles (230.000 us), 143 executed, 87 asleep (87.000 us)
    core 1    held
    stack     core 0: 72 bytes (lowest MSP 0x20007fb8), PSP 48 bytes (lowest 0x20003fd0, from 0x20004000)
    exception core 0: 3 taken, 1 tail-chained, nested 2 deep
    fault     core 0 at 0x100000c2 (cycle 2): HardFault: word load from 0x30000000, which is in no region of the memory map
    reset     SYSRESETREQ at 1200 (1.200 ms)
    uart P1   "Hi\n" (3 bytes at 9600 baud)
    mem       0x20000008: b8 7f 00 20
    expect    12 met

`stop` is `break at PC`, `error at PC`, `until`, `until (asleep, wfi)`
or `bootsel` (the boot ROM's stand-in rebooted into BOOTSEL,
docs/sim_rp2.md §2.3, with its `bootsel` line after `fault`) (with two
cores, `(core N)` after the PC, or after `bootsel`). `time` gives the time and core
0's executed and asleep cycles; a `core N` line each other core's (or
`held`). The `stack` line per core is §9.5's watermark; `exception` per
core that took any; `fault`, `reset`, then the uart decoders, each
peripheral's report lines, the `print`s and the expectations.

`--trace` prints every instruction and event before the report:

         cycle        pc  instruction                      cyc  effect
           115  100000d8  push {r4, lr}                      3  sp=20007fd8 [0x20007fd8]=00000000 [0x20007fdc]=fffffff9
           130  --------  IRQ1: entry, frame at 0x20007fb8 (msp)

The columns: the time the instruction starts, its address, its text
(objdump's, §10), its cycles, and its effect — the registers that changed
(`r0=00000005`, `sp`, `lr`), `apsr=` with its set flags (`-` for none),
`primask=`, `control=`, on ARMv8-M the FP registers and `fpscr=` (an
instruction in an IT block is shown with its condition), and the stores, a System Control Space or
peripheral register by name (`NVIC_ISER=00000007`, `io.OUT=00000001`),
memory as `[0x20000000]=00000001` in the store's width. Events — script
events, entries, tail-chains, returns, faults, sleeps and wakes, the
`bkpt` — print as `cycle  --------  event`; with two cores a core column
follows the cycle.

`--disasm` prints the loaded halfwords line for line as `arm-none-eabi-
objdump -D -b ihex -m armv6s-m -M force-thumb` prints them, without its
headers (`test/sim/cm/disasm.sim` covers every ARMv6-M form): addresses,
halfwords, mnemonic, operands and objdump's comments (`@ 0xff`, `@
(0x10000058)`, `@ (adr r0, …)`, `@ (mov r8, r8)`, `@ <UNDEFINED>
instruction: …`). Literal pools disassemble as instructions, as objdump
does. On an ARMv8-M Main machine it prints what `objdump -m armv8-m.main`
prints, IT blocks tracked (the conditions joined to the mnemonics, `@
unpredictable <IT:…>` and `@ unpredictable branch in IT block` as objdump
marks them), the FPU's instructions included (`test/sim/cm/disasm_v8m.sim`:
every form of §3.1 and §3.3, identical to objdump's). ARMv6-M's
disassembly does not decode `hlt`, which objdump does.

### 9.1 Scripts

docs/sim.md §9.1's statements and expectations, with this simulator's
pins and memory: `mem` statements reach the bytes of memory regions only
(RAM and read-only alike, by no instruction), and their errors say so.
It adds:

| statement | meaning |
|---|---|
| `at TIME: irq N` | a pulse on external interrupt N (a number below the machine's `nvic` count, or a name from its `irq` statements) |
| `at TIME: nmi` | NMI pending on every core |
| `trng SEED` | the TRNG model's sequence starts from SEED (a machine with a `trng` block, docs/sim_rp2.md §14.2, or with an `espregs` block's random number register, docs/sim_esp.md §13.3; else `the rp2040 has no TRNG to seed`) |
| `expect REG V` | a register of core 0 at the end: `r0`..`r12`, `sp`, `lr`, `pc`, `xpsr`, `msp`, `psp`, `primask`, `control`; on ARMv8-M also `basepri`, `faultmask`, `msplim`, `psplim`, `fpscr`, `fpccr`, `cfsr`, `hfsr`, `s0`..`s31` |
| `expect asleep N` / `exceptions N` / `tailchains N` | core 0's asleep cycles, exceptions taken (tail-chains included), tail-chains |
| `expect core K REG V`, `… cycles N`, `… asleep N`, `… exceptions N`, `… tailchains N` | the same for core K |
| `expect bootsel after T1 before T2` | the run stopped by the boot ROM's reboot into BOOTSEL (docs/sim_rp2.md §2.3), at a time from T1 to T2 (`expectation failed: no reboot into BOOTSEL`, `… the reboot into BOOTSEL at N (T)`) |

`expect cycles N` is core 0's executed cycles; `expect resets N` counts
`SYSRESETREQ` resets; `expect stop sleep` is a run that ended by `until`
with core 0 asleep, `expect stop bootsel` one the boot ROM's reboot into
BOOTSEL ended. The i2c bus and its sensors are the AVR simulator's.

### 9.3 The write hook

Data stacks' tails (docs/stacks.md §7, docs/sim.md §9.3) are checked as
on AVR, the top a u16 in RAM (`test/stacks/hook_cm.run.sim`).

§6; the file format and the messages are docs/sim.md §9.3's, with
32-bit addresses (`test/sim/cm/writehook.sim`).

### 9.4 Pins and the models

**The models see every change of a pin** (`pin_changed`), the high
impedance included: a pad's pull makes `z` a level of its own for the
peripheral models (docs/sim_rp2.md §5), so a button the script lets go
(`GPIO2 z` under a pull-up) is an edge to the IO bank. The script's
`uart` decoders follow the logic level only.

### 9.5 Stack watermark, per core

Each core keeps the lowest MSP and the lowest PSP it had, sampled at
every write of a stack pointer (`PUSH`, `SUB SP`, `MOV SP`, `ADD SP`,
`POP`, `MSR`, an exception's stacking). The MSP's top is its reset value
(or the highest an `MSR MSP` wrote); the PSP's the highest an `MSR PSP`
wrote. The report prints the depth below each top per core (`stack core
0: 8 bytes (lowest MSP 0x20007ff8), PSP 48 bytes (…, from
0x20004000)`); `cms_lowest_msp`/`cms_lowest_psp` give them to the tasks
that compare them with `mote stack` (task 35: NVIC nesting; task 36: a
line per core).

**The blob threads' stacks** (Phase 3 task 64, docs/wifi.md §11): the
blob OS layer runs each of a vendor blob's threads on a stack it takes
from the `[c] blob_heap` (docs/blob_osi.md §4), below the main stack. A
run of a program that links a heap is told its range
(`cms_thread_stacks`, from the link's heap symbol): an sp inside it is a
thread's, and marks a watermark of its own (`tsp_min`,
`cms_lowest_thread_sp`) instead of the main stack's, which stays what
`mote stack`'s bound is checked against; an sp below the heap, or
anywhere else, is the main stack's as before, so an overrun past the
heap is still one. The report adds `; the blob threads' stacks in the
blob heap: lowest sp X, N bytes above the heap's start`. What a thread
does inside the heap (its stack is the size the blob asked
`task_create` for) is not checked: an overflow there writes into the
heap's next block, which neither the watermark nor `mote stack` sees
(`test/hw/esp32c3/web/web.run.sim` is the golden; counted as one stack,
that run's threads read 210 928 bytes against a bound of 49 184).

### 9.6 VCD

docs/sim.md §9.6's writer (`simc_write_vcd`): the machine's pins, and a
sleep signal per core (`sleep`, or `sleep0`, `sleep1`), 1 while that core
sleeps; the timeline keeps them only when a VCD is written.

With two cores running (task 36, docs/cores.md §8) a pin change one core
makes at the end of a long instruction can be recorded after the other
core's at the end of a shorter one that started later: `simc_record`
puts it in its place (at most 64 entries back), so the timeline and the
VCD stay in time order. A program's core 1 drives its pins through the
same SIO and IO bank as core 0, so the VCD shows both cores' pins
(test/cores/frames.vcd.sim).

### 9.8 Limits

docs/sim.md §9.8's (in `sim_common.h`), and `CM_MAX_CORES` 2,
`CM_MAX_REGIONS` 32, `CM_MAX_PERIPHS` 24 (the RP2040's manifest has 2 memory regions and 15 blocks), `CM_MAX_PARAMS` 4, `CM_MAX_IRQS`
64 (32 on ARMv6-M, `CM_V6M_MAX_IRQS`), `CM_MAX_PINS` 32, `CMS_MAX_FAULTS` 16 (faults and resets listed), `CMS_MAX_PROFILE` 4096 and `CMS_MAX_PROFILE_DEPTH` 64 (§9.9).

### 9.9 Profile

`mote sim PROG.mt --target PART --profile` times every call and every
exception, as docs/sim.md §9.9 does on AVR (`sim_cm_prof.c`): a call is
entered by `bl` or `blx` (at its target) and ends at the instruction that
makes the PC its return address with SP back at its value at the call (a
`bx lr` or a `pop {…, pc}`); a `bl` to a place inside its own function
that is not the function's entry is a far jump (Thumb-1's `b` reaches
2 KiB; the full executor's run loop on the RP2040 has them), no call,
and frames above a returning call, left by any other jump, are dropped;
code run from data (the cpu engine's routine, entered by `blx` into its
SRAM copy and left by `pop {…, pc}`, docs/program.md §17.6) is a call
like any other, its cycles its caller's too, and its line in the table
is named `(code in data: the cpu engine's routine)`; an exception from its handler's first instruction,
after the entry's 15 cycles (or a tail-chain's 11), to the end of the
instruction that returns, before the unstacking. A number is
**executed cycles as from SRAM**: the cycles of the instructions, less
the exceptions that landed in it (from the cycle before their entry to
the end of their unstacking, a tail-chain included; an exception nested
in another counts once, when it returns, and its outer one counts the
rest when it returns — priority executors nest three deep, docs/exec.md
§15) and less what the
memory added beyond the TRM's 2-cycle loads and fetches (the XIP cache's
misses, a region's wait states, the SIO's single-cycle access counted
back: every instruction's `extra` of §6), so it is what `mote timing`
computes (docs/stack.md §10) wherever the code runs. Time asleep is not
counted. All open calls end at a reset. The report adds the table after
the peripherals' lines, one line per entry address with the calls and
their least and most cycles (`CMS_MAX_PROFILE` = 4096 addresses,
`CMS_MAX_PROFILE_DEPTH` = 64 open calls per core, each limit reported
once when passed):

    profile     calls       min       max  function
                   10        22        22  0x1000021c tick

then `mote sim` checks each against the build's analysis and prints
`bound` and `timing` (docs/stack.md §6). `test/thumb/stack/*.run.sim` and
`test/thumb_corpus.sh` (every program of the suite) run it.

**The misses.** Each call and exception also counts the cycles of the
cache misses its instructions took (fetches and data accesses, §6), less
those of the exceptions that landed in it; a vector's read at an
exception's entry is the entry's, outside both (`cms_profile_misses`:
per entry address the most cycles as from SRAM plus misses, and the most
misses). `mote sim FILE.mt --profile` checks them against `mote timing`'s
XIP bound and its resident parts (docs/stack.md §10.2), and with `--xip`
prints the count after `timing`:

    xip       4 bounded within worst + XIP miss cost, 0 over; 4 in SRAM without a miss, 0 with one

## 10. The API (`sim_cm.h`)

The decoder, for the Thumb backend (task 25: its encodings checked against
the decoder, its size records) and `mote timing` (cycles written once):
- `int cm_decode(uint16_t hw1, uint16_t hw2, struct cm_insn *i)`: the
  kind (`enum cm_op`), size (2 or 4), operands, the first architecture
  that has it, whether the form is UNPREDICTABLE, and the base cycles;
  returns the size, or 0 for an undefined encoding. `cm_is32(hw1)`.
- `unsigned cm_cycles(const struct cm_insn *i, int taken)`: §3's cycles,
  +1 for a taken `B<c>`.
- `cm_text`, `cm_text_line`: objdump's mnemonic, operands and comment.

The machine: `cm_machine_load` (a record at a source-map file),
`cm_machine_print`. The simulator: `cms_new(arena, machine)` (NULL after
reporting a peripheral it refuses), `cms_load_hex`, `cms_load_bytes`,
`cms_load_script`, `cms_load_regions`, `cms_reset`, `cms_core_start`;
`cms_parse_time`, `cms_set_until`, `cms_set_vcd`, `cms_set_trace`;
`cms_run`, `cms_step`, `cms_run_hook` (`cms_run` asking a function
after each step whether to pause: `mote sim --gdb`'s breakpoints,
docs/debug.md §9); after the run `cms_check`, `cms_report`,
`cms_write_vcd`, `cms_disasm`; the state `cms_reg`/`cms_set_reg` (the
`CMS_R_*` registers; setting `XPSR` makes its exception the one active,
for tests), `cms_peek`/`cms_poke` (memory regions), `cms_store` (a word
through the bus as a store would, the System Control Space included),
`cms_cycles`, `cms_asleep`, `cms_time`, `cms_exceptions`,
`cms_tailchains`, `cms_lowest_msp`, `cms_lowest_psp`, `cms_stopped`,
`cms_asleep_now`. The decoder's ARMv8-M part (task 27): `cm_cycles_max` (a
divide's 11), `cm_div_cycles`, `cm_exc_cycles`, `cm_sets_flags_outside_it`,
`cm_text_it` and `cm_text_line_it` (the text in an IT block),
`cm_it_start`, `cm_it_cond`, `cm_it_text_cond`, `cm_it_advance` (an IT
block across a disassembly); the registers `CMS_R_BASEPRI` ..
`CMS_R_MONITOR` and `CMS_R_S0` + n. For models: §8's interface, `cms_param`, `cms_now`,
`cms_clock`, `cms_irq_pulse`, `cms_irq_level`, `cms_irq_level_core`,
`cms_pin_drive`, `cms_pin_logic`, `cms_pin_level`, `cms_pin_model_drive`,
`cms_core`, `cms_core_held`, `cms_find_periph`, `cms_set_core_clock`, `cms_bus_access`,
`cms_core_clock`, `cms_exact`, `cms_fail`; between the RP2 models
(`sim_rp2.c`, `sim_pio.c`): `rp2_inputs`, `rp2_held`, `rp2_pins_update`,
`rp2_pio_inputs`, `rp2_pio_pads`.

## 11. Tests

- `test/sim/cm/isa.txt`, run by `test/unit/test_sim_cm.c` (`unit:sim_cm`
  in `test/run.sh`): 528 single-instruction tests (238 ARMv6-M, 290 ARMv8-M
  Main, marked `arch v8m`: the test machine as a Cortex-M33 with the FPU,
  three priority bits and CP10 enabled) in the shape of
  `test/sim/isa.txt` (the file's header documents it): the halfwords as
  arm-none-eabi-as encoded them, the text arm-none-eabi-objdump printed
  for them (the decoder must print it too), the state before, the steps,
  and the registers, all four flags, the SRAM, the PC and the cycles
  after, worked out by hand from the manual's pseudocode. They cover
  every instruction form, the flag edge cases (carry and overflow of
  `ADDS`/`SUBS`/`CMP`/`CMN`/`ADCS`/`SBCS`/`NEGS`, shifts by 0, 1, 31, 32,
  33 and 256), `MULS`, the extends and reverses, the high registers and
  writes to the PC, `PUSH`/`POP` with LR and PC, `LDM`/`STM` with the
  base in the list, every condition taken and not taken, `BX`/`BLX`
  (also to ARM state), `BL` both ways, `MRS`/`MSR` with the privilege
  and Handler-mode rules, `CPS`, the barriers and hints, `WFI`/`WFE`/
  `SEV`, `SVC` (also escalated, from the PSP, from a handler), `BKPT`,
  `UDF`, the encodings ARMv6-M does not have, the UNPREDICTABLE forms,
  the faults of loads and stores, frame realignment, interrupt entry,
  masking and nesting, exception returns of every kind, a tail-chain and
  a lockup. The same program checks the decoder against §3's cycle table
  and over all 65 536 first halfwords, runs two cores with their own
  cycle counters and watermarks, times SysTick waking `WFI`, and reads the
  machine record's errors.
- `test/sim/cm/*.sim`: golden cases running the programs beside them
  (`*.hex`, assembled from the `*.s` with `test/sim/cm/assemble.sh`, which
  needs the GNU Arm toolchain and is not part of the suite; `smoke.bin`
  is `smoke.hex` as a raw binary). The ones that state timing derive their
  cycles in their comment and assert them: `nested.sim` (IRQ0 preempted
  by IRQ1, both frames checked in memory, IRQ2 tail-chained, with
  `--trace`), `wfi.sim` (the executed cycles stop until a scripted
  interrupt; `PRIMASK` wakes without taking it), `systick.sim` (a pin
  toggled every 100 cycles, the VCD), `xip.sim` (cache misses, wait
  states, a single-cycle region), `pin.sim` (a pin's edge on a
  level-sensitive line), `nmi.sim`; and `pendsv.sim` (SVCall and PendSV
  priorities, the tail-chain), `psp.sim` (MSP and PSP through
  `CONTROL`, both watermarks), `hardfault.sim` (three bad accesses),
  `lockup.sim`, `writehook.sim`, `dual.sim` (a held second core),
  `disasm.sim` (identical to objdump's), `bin.sim`, `manifest.sim`, and
  the error paths `err_machine.sim`, `err_script.sim`, `err_expect.sim`,
  `err_image.sim`, `unmodelled.sim`. On `m33.machine` (task 27):
  `disasm_v8m.sim`, `it_irq.sim` (an IT block across an interrupt, ITSTATE
  in the frame), `strex_irq.sim` (the STREX after an interrupt fails, the
  retry adds to the handler's increment), `lazyfp.sim` (the extended frame
  reserved, its FP area unwritten by a handler without FP and saved by one
  with it, the cycles derived) and `faults_v8.sim` (UsageFaults NOCP,
  DIVBYZERO and STKOF logged from CFSR).
