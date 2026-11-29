# The Thumb backend — the specification of `src/thumb*.c`

This file is the spec of the Thumb backend for ARMv6-M (Phase 2, task 25:
the Cortex-M0+ of the RP2040) and ARMv8-M Main (task 27: the Cortex-M33
of the RP2350, §6.10, §6.11): how the IR after the last middle-end stage
becomes an image for a Cortex-M part, the runtime the image carries
(vector table, startup, trap handler, arithmetic helpers), the records it
keeps for `gyr size` and for `gyr stack` and `gyr timing`, the write
hook's side table, and the commands `gyr build`, `gyr size` and `gyr sim
FILE.gyr` for such a part. docs/avr.md is the model: where this file says
"as on AVR" the rule there holds unchanged. The code follows this file;
when they disagree, the code is wrong or this file is changed first, in
the same commit.

| file | what |
|---|---|
| `src/thumb.h` | the interface and the records |
| `src/thumb_impl.h` | what the files share: machine instructions, locations, the calling convention, the builder |
| `src/thumb.c` | the emission interface, the calling convention, the statics, frames (prologue, epilogue), the vector table's length, `thumb_build` |
| `src/thumb_sel.c` | instruction selection, one IR instruction at a time (§6) |
| `src/thumb_ra.c` | liveness and the linear-scan allocator (§5) |
| `src/thumb_peep.c` | the clean-up after selection: the machine code's liveness and known registers, its rewrites and promotions, what a call of each function changes (§6.13) |
| `src/thumb_rt.c` | the vector table, the startup, the trap handler and its stubs, the helpers (§3, §4, §6.6, §6.8, §7) |
| `src/thumb_out.c` | literal pools, branch relaxation, layout, encoding, the records, the side table and the writers (§2, §8, §9, §11), the second stage in front of the image (§2) |
| `std/hal/thumb/thumb.gyr`, `std/hal/devices/rp2040/boot2.gyr` | the comptime Thumb assembler and the RP2040's second stages (§14) |

The input contract is docs/ir.md after stage `inline`, as for the AVR
backend. Encodings, instruction sizes and cycles are the simulator's
(docs/sim_cm.md §3, §10): every instruction the backend emits is decoded
again with `cm_decode`, and must decode to the kind meant with fields that
encode back to the same halfwords; a mismatch is a compiler bug (an
assertion). The listing prints what `cm_text` prints for those bytes,
which is `arm-none-eabi-objdump`'s text.

## 1. Targets

The backend builds for a part whose manifest's `DEVICE.arch` is
`ArmV6m` or `ArmV8mMain` and that declares `CORTEX` (docs/manifest.md
§16, §20); `thumb_target` selects it for any `Arm*` architecture, and an
Arm part of another architecture is an error naming it. On ARMv8-M Main
every ARMv6-M rule below holds, and selection uses Thumb-2 where §6.10
says; `CAPS.fpu32` there turns on f32 on the FPU (§6.11).
Nothing in the backend names a part: the vector table's place
(`CORTEX.vectors`), the initial stack pointer (`CORTEX.stacks[0]`), the
vector names (`VECTORS`), the flash and SRAM (`DEVICE.flash`, `sram`),
the clock (delays, §6.8), the atomic aliases of each register (`mf_reg.set`,
`clr`, docs/manifest.md §16.1) and the start-up hook (§3) come from the
manifest. The only fixed addresses are ARMv6-M's own System Control Space:
`AIRCR` (0xE000ED0C, the reset of §7), and for the vector table's length
`NVIC_ISER` (0xE000E100), `SYST_CSR` (0xE000E010) and `ICSR` (0xE000ED04).

**The address width.** On an Arm part an address is 4 bytes and `usize`
and `isize` are 32 bits (on AVR 2 and 16). The driver reads the
architecture from the device module's `DEVICE` before the type checker
runs (`device_ptr_size`: the syntax `arch: Arch.ArmV6m`) and sets
`types_set_ptr_size`, so every layout, the IR and the passes see the
part's width. A reference is one word, a slice `&[T]` and a `Str` two
(address, then length). A relative link narrower than `usize` is a signed
displacement of its own width (docs/bytes.md §5; on Thumb a `u16` link
too). On such a part async lowering keeps each field of a state struct at
an offset its alignment divides, and the state struct's alignment is its
largest field's (on AVR they are byte-aligned): ARMv6-M has no unaligned
loads.

`[target] opt` selects the vector table's length (§4); `debug` turns off
inlining as on AVR. `#[ram]` places a function in SRAM (§15).

## 2. The image

The image is one piece of flash from `CORTEX.vectors` (0x10000100 on the
RP2040), with the part's **second stage** in front of it (below):

| part | what it is | present |
|---|---|---|
| second stage | `__boot2`: the manifest's `BOOT2` bytes at `DEVICE.flash.start`, then 0xFF up to `CORTEX.vectors` | an image for the part whose manifest has `BOOT2` |
| vector table | the initial MSP, then one word per exception up to the last needed (§4) | always (at least four words) |
| startup | `__reset` (§3) | always |
| functions | every IR function, `main` first, each followed by its literal pool | always |
| core entries | `__coreN`: [CPACR] ; `bl core.N` ; `wfi` ; `b .-2` (docs/cores.md §6) | per core block |
| runtime | `__trap` and its stubs, the helpers, `__bad_interrupt`, in the order first needed | when used |
| flash data | the initial values of `.data`, the bytes of `.ramtext` (§15), then every flash static, each word-aligned | when present |

Data memory from the start of SRAM: `.data`, then `.bss` (then the code
of `.ramtext`, §15), every static at a
word-aligned address, each section's size a whole number of words (so
the startup copies and clears words). The stack grows down from the
**stack top**: `CORTEX.stacks[0]` less the reserved bytes of §7 (none in a
program without traps). A static whose initial value is all zero goes to
`.bss`; one in `eeprom` or `mapped` memory, or whose initial value holds
a reference, is an error, as on AVR.

**Literal pools.** A constant no short sequence makes (§6.1) and every
address (of a static, a register, an SP offset beyond the immediate
forms) is a word of the function's literal table, loaded by `ldr Rt, [pc,
#imm8 × 4]`, which reaches 1020 bytes forward from the instruction's
word-aligned PC + 4. A function's literals are shared: one word per value
per pool. The pool goes after the function's last instruction (a
function never falls off its end), word-aligned (a `.short 0x0000` pads
it). In a function long enough that a literal would be out of reach, the
layout places an **island**: when the next instruction would put the pool
out of reach of the first load that uses it (with a 16-byte margin), the
pool goes before that instruction, behind a `b` over it unless the
instruction before is an unconditional transfer (`b`, `bx`, `pop {…, pc}`);
the literals after it start a new pool. An io register's address
whose register lies within an access's reach above a literal already in
the function (0..124 bytes for a word) is that literal plus an offset
(`ldr r1, =0x40054034 ; str r0, [r1, #4]`), so the registers of a
peripheral share a pool word; a new one is the start of the access's
window (the address rounded down to 128 bytes for a word, 64 for a
halfword, 32 for a byte), so that the block's registers below it share it
too.

**Branch relaxation.** Branches start short and grow until every one
reaches: `b<c>` reaches −256..+254 bytes; beyond it, `b<!c>` over a `b`
(±2 KiB, 4 bytes); beyond that `b<!c>` over a `bl` (6 bytes). An
unconditional `b` reaches ±2 KiB, else it is a `bl`. A `bl` used as a jump
clobbers `lr`: a function whose body is long enough to need one (more
than 900 machine instructions) saves `lr` in its prologue (§5); one that
needs a far jump without having saved `lr` is an error naming it. Layout
iterates (branches only grow, pools are placed anew each round) until
nothing changes. Calls between parts are `bl` (±16 MiB).

**The second stage** (task 26). The RP2040's boot ROM copies the first
256 bytes of flash to SRAM at 0x20041F00, checks the CRC-32 in their last
four bytes and calls them; they set up the flash for execute-in-place
and enter the program through the vector table (docs/manifest.md §16.6,
§14 below). The manifest's `BOOT2` lists the part's second stages,
`[target] boot2` picks one (the first by default: the RP2040's
`w25q080`), and the backend puts its bytes at `DEVICE.flash.start` in
every image built for the part (`program.boot2`, which the driver sets
when the image is not `--sim`'s), the flash from their end to
`CORTEX.vectors` 0xFF (none on the RP2040: 256 bytes, then the table).
The code's layout does not move: `thumb_image.base` stays `CORTEX.vectors`
and the trap word's offsets (§7) count from it; the second stage is
`thumb_image.boot2` at `boot2_at` (`boot2_size` bytes, `boot2_code` of
them instructions). An image for the simulator (`--sim`, and so `gyr sim
FILE.gyr`) has none: the simulator starts it at the vector table
(docs/sim_rp2.md §2.1). The bar's flash count includes it (blink: 616
bytes, 256 of them the second stage), `gyr size` lists it as
`__boot2`, and the listing prints it first (§8).

The writers, each of the flash from its start (`thumb_flash_start`: the
second stage's address, else `CORTEX.vectors`): Intel HEX with extended
linear address records (type 04) for `PROG.hex` (the second stage's
records, then the image's); the raw bytes for `PROG.bin` (the gap to the
vector table 0xFF); and UF2 blocks of the part's family for `PROG.uf2`
(docs/flash.md §9.1). A raw binary's load address is therefore the
start of flash when it begins with a second stage and `CORTEX.vectors`
when not; `gyr sim PROG.bin` tells them apart as the boot ROM would, by
the CRC (docs/sim_rp2.md §2.1).

### 2.1 The IMAGE_DEF block (ARMv8-M Main: the RP2350)

The RP2350's boot ROM starts no second stage: it scans the first 4 KB of
flash for a block of metadata, the IMAGE_DEF, and enters an image only
when the block says it is an executable for Arm on this chip (datasheet
§5.9). A manifest with `IMAGE_DEF` (docs/manifest.md §20.2) has its
words appended to the vector table, in the vectors part (so a layout
change cannot move it past the scan): the start marker 0xffffded3, the
IMAGE_TYPE item 0x10210142 (an executable, secure, for Arm, on the
RP2350), the LAST item 0x000001ff, the link 0 (the block is alone) and
the end marker 0xab123579, 20 bytes. With no VECTOR_TABLE or ENTRY_POINT
item the boot ROM takes the vector table at the start of the image and
enters through its reset vector. The table of `gyr size` shows the
block as `__image_def`; the listing prints `; IMAGE_DEF: the boot ROM's
metadata block, 5 words` and the words. The boot ROM's scan, its check
and the entry are the simulator's (docs/sim_rp2.md §2.2); a second
stage is built for the RP2350 only when its manifest gets a `BOOT2` (an
XIP tuning the project asks for; none today). `test/unit/test_uf2.c`
reads the block back from a built UF2 file with a reader of its own.

## 3. Startup

```
__reset: [ldr r0, =.data image ; ldr r1, =.data       ; .data, when not empty: up to 4 words
          ldr r3, [r0, #4k] ; str r3, [r1, #4k] …]    ;   unrolled, else ldmia/stmia until its end
         [movs r3, #0 ; ldr r1, =.bss ; str r3, [r1, #4k] …]   ; .bss, when not empty: up to
                                                       ;   6 words unrolled, else stmia until its end
         [the copy of .ramtext (§15)]                  ; when a function is #[ram]
         [the boot record (§7)]                        ; when the program reads it
         [bl clock_init]                               ; the manifest's start-up hook
         [ldr r0, =vectors ; ldr r1, =stack ; ldr r2, =__coreN+1 ; bl core_launch]
                                                       ; per core block: the start method (docs/cores.md §6)
         ; fn main() -> never follows and the startup falls into it
         ; ([b main] over the startup's literal pool when it has one);
         ; any other main (an image for the simulator):
         [bl main ; cpsid i ; 1: bkpt #0 ; b 1b]
```

The core loads the MSP from the vector table's first word (the stack top)
and starts at `__reset`, so the startup sets no stack pointer and the
interrupts are on (PRIMASK 0 at reset; an interrupt still needs its
enable at the NVIC and in its block). The **start-up hook** is the
manifest's `pub fn clock_init()` (docs/manifest.md §16.3): pass_reach makes
it an entry point flagged `init` (`IRF_INIT`, printed in the IR dump),
so it is lowered, optimised and kept as any entry is, and the startup
calls it before main; a manifest without it has no call. A returning
`main` is refused for the part and allowed for the simulator exactly as
on AVR (docs/avr.md §3); the simulator stops at the `bkpt`.

**The FPU (ARMv8-M Main).** When the image has an FP instruction (§6.11)
the startup turns the coprocessors CP10 and CP11 on for both privilege
levels after `.data` and `.bss` and before `clock_init` and main, or'ing
their bits into CPACR: `ldr r0, =0xE000ED88 ; ldr r1, [r0] ; ldr r2,
=0x00F00000 ; orrs r1, r2 ; str r1, [r0] ; dsb ; isb` (FPCCR keeps its
reset value, ASPEN and LSPEN set: automatic, lazy state preservation).
The or keeps what the boot ROM enabled: the RP2350's leaves CP7, the
redundancy coprocessor, which its own functions use (`SWD.rom_cpacr`,
docs/manifest.md §16.7), and a store of 0x00F00000 cleared it, so that
`hal.power.bootsel()`'s ROM call took the NOCP UsageFault (the board's
`fpu` self-test, docs/hw.md §15.2; the pico-sdk's
`runtime_init_per_core_enable_coprocessors` ors CP10 in the same way).
Each core block's entry does the same for its core's CPACR. An image
without FP instructions leaves CPACR as the boot ROM left it (0 on a part
whose ROM enables nothing), so a stray FP instruction faults (NOCP).

## 4. Vectors

The table's word 0 is the stack top, word `k + 1` the handler of
`VECTORS[k]` (word 1 the reset, `__reset`), each with bit 0 set (Thumb).
A bound vector's word is its `#[isr]` function; an unbound one's is
`__bad_interrupt`, `b .`. The table always has the reset, NMI and
HardFault. With `opt = "size"` (the default) it ends at the last vector
the program binds when no unbound interrupt can be enabled: every store
of the program to `NVIC_ISER` (bit n enables `VECTORS[15 + n]`), to
`SYST_CSR` (`TICKINT`, SysTick) and to `ICSR` (`PENDSVSET`, PendSV) is
checked as on AVR (docs/avr.md §4): one with constant bits that enables
an unbound vector is an error at the store,

```
error: this write may enable the TIMER_IRQ_0 interrupt, but the program binds no #[isr(TIMER_IRQ_0)], so it would run into vector 15, which has no handler; bind one with #[isr(TIMER_IRQ_0)] fn …
```

and one of a value computed at run time keeps the full table (`15 +
CORTEX.irqs` entries). With `speed` and `debug` the table is full.
`gyr size -v` says which (`thumb: vector table: …`).

An `#[isr]` function is a plain AAPCS function (§5): the core stacks r0–r3,
r12, lr, the return address and xPSR before it runs and unstacks them on
the exception return its `bx lr` or `pop {…, pc}` makes (lr holds
`EXC_RETURN`), so it saves only the callee-saved registers it uses.
Its record's exception frame is 32 bytes; on ARMv8-M Main in an image
that uses the FPU it is 104 (0x68: the extended frame with s0–s15 and
FPSCR, which lazy stacking reserves even when it saves nothing), and the
listing's `; frame` line and `gyr stack` count that (docs/stack.md §10).

## 5. Calls, registers and frames

The calling convention is the AAPCS's base procedure call standard, so
that `extern "C"` costs nothing later:

- **Registers.** r0–r3 are arguments, results and scratch; r4–r11 are
  callee-saved; r12 (ip) is scratch; r13 the SP, r14 lr.
- **Arguments**, each parameter in order (the next core register NCRN and
  the next stacked argument address NSAA as AAPCS §5.5): a scalar of up to 4
  bytes takes one register; an 8-byte integer (`u64`, `i64`, `Duration`)
  two, starting at an even register (r0:r1 or r2:r3), low word first; a
  slice or `Str` two consecutive registers (address, length; it is a
  composite of words, so no even rounding). An aggregate (`byval` in the
  IR) is passed by value: its words, the size rounded up to a word, in
  consecutive registers (an even first one when its alignment is 8), split
  between the last registers and the stack when it does not fit and
  nothing is stacked yet (AAPCS C.5). What does not fit goes on the stack
  at NSAA, word-aligned (8-aligned for an 8-byte integer), the first
  stacked argument at the caller's SP. An argument the callee never reads
  is not set up.
- **Results**: a scalar of up to 4 bytes in r0, an 8-byte one (and a slice
  or `Str`) in r0:r1; an aggregate result of up to 4 bytes in r0 (its bytes
  from the low end: `Result<(), E>` with a one-byte E is the tag in r0's
  low byte and E in the next); a larger one is written through the result
  address, passed in r0 as the first argument (the others move up).
A slice or `Str` that gets r3 and the first stacked word (split, AAPCS
C.5) arrives with its length on the stack: the callee loads it into its
location at entry, as it does a wholly stacked parameter.

Callee side: a parameter that arrives in registers moves to its location
at entry (a parallel move, cycles broken through r12); an aggregate that
arrives in registers is stored into a **save area** in the frame, whole
(its stacked part copied after it), and its IR register gets the area's
address; one wholly on the stack stays there and its register gets its
address in the caller's area. A result in r0 of an aggregate is built in
a **result slot** of the frame (the IR's `sret` register is its address)
and loaded into r0 at `ret`. Caller side: the stacked words are stored
into the outgoing area first; then the address of each aggregate passed
in registers that a register move would overwrite goes into a **call
temporary** of the frame; then the scalar words move into r0–r3 (one
parallel move); then each aggregate's words are loaded through its
address into its registers, the address held in the last of them until
it is read. After the `bl` the result moves out of r0 (r1), or an
aggregate result in r0 is stored through the IR's destination address,
which the allocator keeps in a register the call does not change.

**Register allocation** (`src/thumb_ra.c`) is a linear scan as on AVR
(docs/avr.md §5): liveness by a backward dataflow over the blocks;
positions numbered in block order from 1 (the parameters at 0); a range is
the hull of where a register is used, defined or live at a block's
boundary; a range live across a call-like instruction (a `call`, and the
instructions that call a helper, §6.6) may only take r4–r7 (or spill). A
value takes one register, an 8-byte value two (any two). Ranges are
allocated in order of their start over the **low registers** r0–r7,
preferring r3..r0 and then r4..r7, or the register a hint names (a
parameter's arrival register, r0 for a call's result and a returned value,
the argument register of a value that dies at the call that passes it).
A 32-bit result may take the register of an operand that dies where it is
defined (two-address: `x = x + 1` is one `adds` in place). **At most six
low registers hold values at any position**, so the code generator finds
two free low registers for its scratch at every instruction (the
occupancy of each position is recorded and the scratch are taken from
what it leaves, caller-saved first). An expansion releases a scratch
register once it has read it for the last time (the operands of an add, a
sub or an and once the result is computed), so a range test after the
operation finds one again. A range that finds no low register
is **spilled**: to a high register, r12 first when nothing in its range uses
r12 itself (a call, a return, the entry, an intrinsic, a `field_rmw`: their
moves and critical sections do) and it is not live across a call, then
r8–r11 (a `mov` to use it; the prologue saves them), then to a word of the frame's spill area (an SP-relative `ldr`/`str`), the
spill area's words reused once their range has ended. When an expansion
needs a third register (a copy whose two addresses are both spilled, a
read-modify-write of a register through a computed value, a store to a
spill slot beyond 1020 bytes), it **borrows** one: `push {rN}` … `pop
{rN}`, SP-relative offsets adjusted meanwhile, and the frame record counts
the 4 bytes.

**An address beyond an instruction's offset** (a field behind a large
array: more than 124 bytes from its base on ARMv6-M, 31 for a byte and 62
for a halfword; more than 4095 on ARMv8-M Main) is `base + offset` in a
register, and the offset, when no `adds` holds it, a constant in another.
That is up to two registers beside the access's own, and the base and
the value may hold both scratch registers already (a spilled pointer and
a spilled value, as in a task's poll function, where most values live
across the checks' calls). So neither step may fail for want of a
scratch: the constant is made in the address register itself
(`movs rA, #k … ; adds rA, rA, rBase`) when no scratch is left for it;
the address is made in the destination of a load, which the load
overwrites anyway; and where even that is not to be had (a store whose
base cannot move and whose value is in the other scratch), the register
is borrowed as above. `test/thumb/far_field.gyr` is `std.test.pipe`'s
struct with its array first, at 512 and at 4608 bytes, in a task and in
a function with eleven values live across calls, run on both parts.

**Frames.** Offsets from SP after the prologue: the outgoing argument
area (the largest stacked arguments of the function's calls) at 0, the
call temporaries, the spill area, then the slots, each slot at an offset
its alignment (at least 4) divides, its size rounded up to a word, the
save areas and the result slot after them. The prologue pushes the
callee-saved low registers the body uses (assigned or scratch) and `lr`
when the function makes a call that returns (a `bl` of a function or
helper; a trap stub's `bl` does not return), in one `push`; the high
registers it uses go through low ones (`mov r4, r8 ; push {r4}`, r4 pushed
by the first `push`); then `sub sp, #F` (several for F above 508; above
2032 a literal added to SP through r4). Each `ret` undoes it: `add sp`,
the high registers popped and moved back, then `pop {…, pc}`, or `pop
{…}` and `bx lr` without `lr`. `main` saves nothing: a `-> never` main
returns to nothing, and the startup that calls a returning one needs no
register back (it saves `lr` to return when it calls). SP stays word-aligned; the
AAPCS's 8-byte alignment at a public interface is kept where C is called,
by the call stub of §17 (the core realigns an exception frame itself).

## 6. Instruction selection

Every IR instruction of docs/ir.md §2 that can follow stage `inline` is
generated. **Scalars are normalised**: a value narrower than a word is
held zero-extended, or sign-extended when its type is signed (a
byte-order type, `u16be` …, holds its bytes in memory order and is
zero-extended); `bool` is 0 or 1. So comparisons are one `cmp` and
widening a value to a word costs nothing; an operation whose result may
leave the type's range (add, sub, mul, shl, neg, not of an unsigned type,
a narrowing cast) ends with `uxtb`/`sxtb`/`uxth`/`sxth`, unless a check
right before it proved the result in range (§6.4).

### 6.1 Arithmetic and comparisons

- A constant goes into a register as `movs #k` (k < 256), `movs ; mvns`
  (its complement), `movs ; lsls` (k a byte shifted), `movs #255 ; adds`
  (up to 510), `movs ; negs` (a small negative), else a literal (§2).
- `add`/`sub`: `adds Rd, Rn, Rm` / `subs`; with a constant `adds Rd, Rn,
  #imm3`, `adds Rdn, #imm8` (or the subtraction of the negated constant),
  else the constant in a scratch register. `and`/`or`/`xor`/`mul` are
  two-address (`ands Rdn, Rm`, `muls Rdm, Rn, Rdm`): the result's register
  gets one operand first, or takes the other when it is that operand's;
  `and` with 0xff/0xffff is `uxtb`/`uxth`, with 2^n − 1 or a run of high
  bits two shifts, with a constant whose complement is a byte `bics`.
- Shifts by a constant: `lsls`/`lsrs`/`asrs` with 5-bit immediates; by a
  register: `lsls Rdn, Rm` (the amount is below the width: `check_shift`
  made sure). `neg` is `negs`; `not` `mvns` (`bool`: `eors` with 1).
- **8-byte values** are pairs: `adds ; adcs`, `subs ; sbcs` (nothing
  between them changes the flags: the code generator moves with `mov`,
  `ldr`, `str` and a literal load there, never `movs`), `and`/`or`/`xor`
  word by word, shifts by a constant as two shifts and an `orrs`, `neg` as
  `negs` of the low word and `sbcs` of the high word from 0. A shift by a
  register and a multiplication are helpers (§6.6).
- **Comparisons**: `cmp Rn, Rm` / `cmp Rn, #imm8` (`cmn` with a small
  negative constant for `eq`/`ne`), then `b<c>`: `eq`/`ne`, `lo`/`ls`/`hi`/`hs`
  unsigned, `lt`/`le`/`gt`/`ge` signed. A comparison read only by the
  `cbr` after it branches directly (`b<c>` to one successor, `b` to the
  other unless it follows; the condition inverted when the true successor
  follows); otherwise it materialises the `bool` (`b<c> 1f ; movs #0 ; b
  2f ; 1: movs #1 ; 2:`, or when the bool's register is no operand's
  `movs rd, #0` before the compare and `b<!c> 1f ; movs rd, #1 ; 1:`
  after it). A compare whose bool only a `not` reads, itself read only by
  the `cbr` after it, branches on the inverse condition. **A
  short-circuit's join**, a block that is a `cbr` of a bool alone, every
  predecessor before it ending in a compare into that bool and a branch
  to it (or the compare and a `cbr` of the bool with the join one of its
  successors), the bool read by nothing but those `cbr`s, has no code:
  each predecessor's compare branches where the join's `cbr` would
  (`thumb_bool_joins`; `a > 0 && b >= c` is two compares and their
  branches, no bool). Not with `opt = "debug"`. 8-byte `eq`/`ne` is `cmp` of the low words, `bne`
  over the `cmp` of the high words; `lt`/`ge` `cmp` of the low words and
  `sbcs` of a copy of the high words (`gt`/`le` swap the operands).
- **Bit tests**: `[shr s = x, k ;] and a = s, 1 << n ; eq/ne a, 0 (or the
  mask) ; cbr`, each value read once and in a row, is `lsls t, x, #(31 −
  n − k)` and `bmi`/`bpl` (`while XOSC_STATUS.stable == 0 {}` is `ldr ;
  lsls ; bpl`).
- **Counted loops**: a loop whose record (§8) counts at least one trip,
  whose header block is its test alone (a compare and the `cbr`), whose
  body runs from the block after the header to its one latch (the block
  that branches back) and whose exit is the block after the latch, has
  its test at the bottom of the latch (`cmp ; b<c>` to the body) and no
  code in its header, so it is entered at its body: the latch's `b` to
  the header goes. Its record is then one of a loop that tests at the
  bottom (`ir_head` none: docs/stack.md §4 counts trips − 1 passes of the
  back edge). Not with `opt = "debug"`.
- An induction variable narrower than a word, `x = x + s` in the latch of
  a loop whose header tests `x < K` (unsigned) before the body, defined
  only there and once before the loop, with K − 1 + s within its type,
  needs no normalisation (`for i in 0..8` on a `u8`: no `uxtb`).
- `cast`: through the native integer of the source's width; a big-endian
  byte-order type (`u16be`, `u32be`) is `rev16`/`rev` (`revsh` into a
  signed 16-bit), a pair's words reversed and swapped; a little-endian one
  (`u16le`, `u32le`) is the core's own order, a plain unsigned integer;
  widening to 8 bytes fills the high word with 0
  or the sign (`asrs #32`); narrowing normalises. A reference to a
  reference or to `usize` is a move.
- `ovf_add`/`ovf_sub`: the carry (unsigned) or overflow flag (signed) of
  the 32-bit (or paired) operation; for a narrower type the 32-bit result
  against the range (`lsrs #8n` nonzero unsigned, `sxtb`/`sxth` and `cmp`
  signed); `ovf_mul` of a narrower type the product against the range,
  else a helper.

### 6.2 Memory

- `addr $s`: `add Rd, sp, #off` (or a literal added to SP); `global @s`: a
  literal of the static's address; `field`/`payload`: base plus the
  offset; `elem`: base plus the index times the element size (`lsls` for a
  power of two, else `muls` by the size) plus the prefix of a `[T; ..N]`;
  `mkslice`: the address of element `lo` and `hi − lo`; `len`: the slice's
  second word, or the prefix of a `[T; ..N]` (1 byte when N ≤ 255, else
  2), or the constant.
- **Folded addresses.** An `addr`, `global`, `field`, `payload` or an
  `elem` with a constant index whose result only the next instruction
  reads (a `load`, `store`, `get_tag`, `set_tag`, `len`, `set_len`) emits
  nothing, or only the base: the access uses `[Rn, #imm5]` with the offset
  (`[sp, #imm8]` for a word of a slot), a field of a field adding up.
- `load`/`store`: `ldrb`/`ldrh`/`ldr` and `strb`/`strh`/`str` by size
  (`[Rn, #imm]` when the offset fits, else the address computed), a
  signed narrow load then `sxtb`/`sxth`, an 8-byte value two words. Flash
  is memory-mapped: `load.flash` is the same `ldr`. **Alignment**: every
  reference register carries a known alignment (`thumb_alignments`: a
  slot's or static's address 4, a field's the base's and the offset's
  common divisor, an element's also the element size's, a parameter or a
  loaded reference its pointee's natural alignment); an access whose
  address may be less aligned than its size (a field of a `wire` or
  `packed` struct) goes byte by byte on ARMv6-M. ARMv8-M Main takes an
  unaligned word or halfword (`ldr`, `ldrh`, `str`, `strh`, 16- and
  32-bit forms) in Normal memory, which every non-`io` reference is (RAM,
  flash): such an access is one instruction, marked `unal` (the image's
  `thumb_fn.unal`), and `gyr timing` allows it the cycle it takes more
  when it is unaligned (docs/stack.md §10.1). There, an offset up to 4095
  of any alignment is the 32-bit form's. `io`: the register's address (a
  literal, §2), then `ldr`/`str` of the register's size.
- `memcpy`: up to 16 bytes inline, words, halfwords or bytes as the two
  addresses' alignment allows; longer copies call `__memcpy`. `fill`: up to
  32 bytes of a scalar element unrolled, else `__fill`.
- `get_tag`/`set_tag`: the tag at offset 0 of its size; `Option<&T>` has no
  tag: `get_tag` is the reference (or a pool link's byte) against 0
  (`subs t, x, #1 ; sbcs x, t`), `set_tag None` stores 0.

### 6.3 Calls

`bl` to the callee, with §5's moves around it. Calls are always `bl`;
there is no tail call in v1. The words of an aggregate passed by value
that go on the stack are copied through a free low register; where every
low register is live at the call (a call deep in a large function, such
as a `gyr test` image's main with its tests inlined), one that is not the
aggregate's address is parked in r12 for the copy and moved back after it
(an address that is itself spilled is loaded again before each word, into
that one register). An aggregate of up to four bytes returned in r0 is
stored through its destination's address; when no low register is free
for that address, r1..r3 are taken: after the `bl`
they hold nothing, since a value live across a call sits in r4..r7 or is
spilled (§5).

### 6.4 Checks and `field_rmw`

Each remaining check is the comparison that decides it, `b<c>` over `bl
__trap_R` when it passes (6 bytes). A `check_add`/`check_sub` right before
the `add`/`sub` it guards, on the same operands, is decided by the
operation itself, computed into its destination: its carry or overflow
flag for a word, its result against the type's range for a narrower one
(which then needs no normalisation). `check_mul` of a narrower type is the
product against the range; of a word or a pair, a helper's verdict.
`check_div`: the divisor against 0, and (signed) `MIN / -1`; `check_neg`:
`MIN`; `check_shift`: the amount against the width, unsigned;
`check_lt`/`check_le` unsigned on `usize`.

**An io store chain.** `if x == k { R0 = v } else if x == k + 1 { R1 = v }
…` (k at most 7; each test after the first a block of its own, each arm a
block of one `store.io` of the same value and a branch to one join after
the chain, the registers a progression of 1, 2, 4 or 8 bytes, at least
three of them, every block of the chain with the chain as its only
predecessor) is one range check and an indexed store: `[subs ri, x, #k ;]
cmp ri, #n ; bhs else ; [lsls rt, ri, #s ;] ldr rb, =R0 ; str rv, [rb,
rt]`, the chain's other blocks placed without code (`cg.skip_block`).
std's PIO program load (`imem0`, 32 arms) is one: 448 bytes less in the
gate. Not with `opt = "debug"`.

`field_rmw` (docs/ir.md §2): with `keep` 0 the value `(v << shift) & mask`
is stored, no read. **A register with atomic aliases** (the manifest's
`mf_reg.set`, `.clr`) takes a constant field write as one store of the
field's zero bits to the clear alias and one of its one bits to the set
alias (either left out when empty), no read: `RESETS_RESET.io_bank0 = 0` is
`ldr r1, =0x4000f000 ; movs r0, #32 ; str r0, [r1]`, and `TIMER_INTE.alarm_0
= 1` one `str` to the set alias; a value computed at run time is stored to
the set alias and its complement within the mask to the clear alias.
Otherwise the register is read, masked, merged and written: masked with
`bics` of the field when no bit outside `keep` and the field is `w1c` or
`w1t` (writing back what was read leaves those bits alone), else with
`ands` of `keep`.

### 6.5 Interrupts and atomics

`atomic_load`/`atomic_store` of up to a word are a plain `ldr`/`str` (one
access is never torn on ARMv6-M); wider ones and every
`atomic_add`/`atomic_sub`/`atomic_swap` run between `mrs ip, PRIMASK ;
cpsid i` and `msr PRIMASK, ip`, so the interrupt mask is restored as it
was — in an ISR too, since a higher-priority interrupt may preempt it.
`cli`/`sei` are `cpsid i`/`cpsie i`; `cpu_sleep` is `wfi`, and with `sei`
asked `wfi ; cpsie i`: a WFI with interrupts masked still wakes on a
pending interrupt (ARMv6-M B1.5.19), which the `cpsie` then takes, so an
interrupt that came after the executor's test is not lost (`cpsie i ;
wfi` would take it before the WFI and then sleep). `restart` is `dsb ;
str` of `0x05FA0004` to `AIRCR` (the SYSRESETREQ of the architecture) `;
dsb`; when the manifest has `fn system_reset()` (docs/manifest.md §20.4)
it is `bl system_reset`, which does not return.

### 6.6 Helpers

ARMv6-M has a 32-bit `muls` and nothing else. The helpers are emitted
once each, only when used, AAPCS functions (r4..r11 kept), counted in the
size table under their names:

| helper | does |
|---|---|
| `__udiv32`, `__urem32` | quotient, remainder (restoring division, 32 passes) |
| `__div32`, `__rem32` | signed: towards zero, the remainder with the sign of a |
| `__udiv64`, `__urem64`, `__div64`, `__rem64` | the same for pairs (64 passes) |
| `__umull` | the 64-bit product of two words, by 16-bit halves |
| `__mul64` | the low 64 bits of a pair product |
| `__ovf_umul32`, `__ovf_smul32`, `__ovf_umul64`, `__ovf_smul64` | 1 when the product does not fit, else 0 |
| `__shl64`, `__shr64`, `__sar64` | a pair shifted by r2 (below 64) |
| `__spin` | the run-time delay (§6.8) |
| `__memcpy` | dst r0, src r1, n r2: words when all three are aligned, else bytes |
| `__fill` | dst r0, the element at r1 of r2 bytes, r3 times |

A division by a power of two (unsigned) is a shift, a remainder by one an
`and`, a multiplication by one a shift. `unit.U(x)`: `x` widened times
the unit's scale (a shift, a `muls`, or `__mul64`).

### 6.7 Built-ins on values

As on AVR: `fits.U(x)` two comparisons, `as_str(s)` the slice's two
words. The soft UART transmitter `uart_tx` is an AVR port's and an error
here (`… is not supported by the Thumb backend`); hal.uart on a Cortex-M
part is the PL011's (docs/exec.md §13).

### 6.8 `spin`: delays

With a constant duration, `c = ⌈d × clock / 10⁹⌉` core cycles of the
configured clock (docs/manifest.md §13), taken exactly from SRAM by `c`
× `nop` below 6, else `movs r, #n` (or a literal, 2 cycles, for n above
255) and `1: subs r, #1 ; bne 1b` (3 cycles a pass, 2 the last) and a
`nop`, or for two cycles a `b` to the next instruction (one halfword, a
taken branch's 2 cycles); at most 3 × 2³² cycles. From XIP flash the first pass may miss
the cache (`gyr timing`'s "bounded", task 28). With a duration computed
at run time `__spin` subtracts the nanoseconds of one 4-cycle pass until
it borrows.

### 6.9 Known registers

As each function's body is copied after its prologue (`finish_func`), a
load of what its register already holds is left out: a literal's word,
or a constant of one or two instructions (`movs`, then `lsls`, `mvns`,
`negs` or `adds`), when no reader of the flags follows it (a conditional
branch, `adcs`, `sbcs`). What a low register holds is followed through
the body: a literal load or a constant sets it, an instruction that
writes the register forgets it, a call forgets r0–r3 (r4–r7 survive), and
a label that a branch targets, a pool and the epilogue forget everything;
a label only fallen into keeps it. So consecutive stores to one
peripheral load its base once (`ldr r1, =0x40028000 ; str r0, [r1] ;
movs r0, #125 ; str r0, [r1, #8]`). Not with `opt = "speed"`.

### 6.10 ARMv8-M Main: Thumb-2

On the M33 everything above holds, and these take Thumb-2's forms
(every one decoded again with `cm_decode`, as any instruction is):

- **Constants**: a value of more than 8 bits that is a modified
  immediate is one `mov.w` (or `mvn.w` of its complement), else one
  `movw` up to 0xFFFF, else the literal (`thumb_imm`); none sets the
  flags. A load of what the register holds already includes these
  (§6.9).
- **Immediates of operations**: `and`, `or`, `xor` of a modified
  immediate are `and.w`, `orr.w`, `eor.w` (`bic.w` of the complement),
  and a compare with one (or with its negation) `cmp.w` (`cmn.w`),
  where ARMv6-M loads the constant first.
- **Division**: 32-bit `div` is `sdiv`/`udiv`, `rem` the quotient's
  `mls` (`r = a - q * b`), no helper; the divide-by-zero check stays a
  check (the instruction gives 0). 64-bit division keeps its helpers.
- **A bool from a comparison**: `ite c ; mov rd, #1 ; mov rd, #0`.
- **CBZ and CBNZ**: a conditional branch on eq or ne right after `cmp
  rn, #0` (rn low) becomes `cbz`/`cbnz rn` when its target is 0..126
  bytes ahead; layout turns it back into the compare and `b<c>` (or
  `b<c>.w`) when the target is behind it or farther. The flags of such a
  compare are read by that branch alone (§6.1's compares).
- **Branches**: beyond the 16-bit forms' reach `b.w` (±16 MB) and
  `b<c>.w` (±1 MB), never `bl` as a far jump; layout's relaxation grows
  a branch from 2 to 4 bytes.
- **field_rmw**: a write of a field of a register with no atomic aliases
  every bit of which is a field (the IR's keep is the complement of the
  mask) is the read, `bfi rd, rv, #lsb, #width` (`bfc` for 0) and the
  write; a register with reserved bits keeps §6.4's sequence (its
  reserved bits written 0).
- **Bit tests** (§6.1): the sign bit by `cmp rx, #0` (no scratch); another
  bit by `lsls` into the value's own register when this is its one use in
  the block that defines it.
- **Loads and stores**: an offset beyond a 16-bit form's reach (124, 62,
  31) up to 4095 is the 32-bit form `ldr.w`/`str.w` `[rn, #imm12]`; a
  register's address within 4 KB above a literal of the function shares
  that literal.
- **Atomics**: an `Atomic`'s add, sub, or, and and swap are the IR's
  `ldrex`/`strex` loop (docs/ir.md §2.4): `ldrex[bh] rd, [rn]` and `strex[bh] rs,
  rv, [rn]`, the status in a register that is neither; loads and stores of
  at most a word stay single instructions, 64-bit ones and `Critical`
  keep PRIMASK (§6.5), as do the full executor's ready mask
  (`atomic_or` from `wake_bits`) and `cpu.mask()`/`unmask()`: `mrs rd,
  PRIMASK ; cpsid i` and `msr PRIMASK, rs`, on both cores.
  `cpu.mask_to(p)`/`unmask_to(s)` (the priority executors' section,
  docs/exec.md §15.4) are `mrs rd, BASEPRI ; msr BASEPRI_MAX, rp` and
  `msr BASEPRI, rs`, so the interrupts above `p` stay live; on ARMv6-M,
  which has no BASEPRI, they are `mask`/`unmask`.
- **Known registers** (§6.9) on ARMv8-M Main: the address of a static in
  RAM is a known number (the statics are placed before selection); a
  literal load of a number within 255 of what its own register holds
  becomes `adds`/`subs rd, #d`, within 7 of another register's `adds rd,
  rk, #d` (not before a reader of the flags); and what the registers hold
  at a label a branch targets is the meet of the fall-through and every
  branch to it, iterated to a fixed point from "anything" (at most
  `KNOWN_MAX_ROUNDS`, 32; else nothing is known there), so a wait loop's
  head keeps a base the loop does not change.

Not used yet: UBFX for a field's read (`lsls ; lsrs` keeps the same 4
bytes), LDRD/STRD, TBB/TBH (a chain of compares; an io store chain is
§6.4's indexed store), UMULL/SMULL for a 64-bit product (the helper
stays), tail calls (a call is `bl` and the return its own; `gyr stack`'s
frames and the DWARF frames assume it, docs/stack.md §10, docs/debug.md
§4) and LDM/STM copies. A base kept across a loop, and one loaded once
for a function, are §6.13's.

### 6.11 f32 on the FPU (ARMv8-M Main with `CAPS.fpu32`)

An `f32` (docs/ir.md §2.6) lives where a 32-bit integer does: in a core
register, in a slot, in r0–r3 as an argument and in r0 as a result (the
base procedure call standard, softfp; no second register class). Each
operation moves its operands to s0 and s1, computes into s0 and moves
the result back, so the FPU's registers hold nothing across the IR's
instructions (an operand's scratch register is free again once it is in
s0 or s1, so an operation needs at most two: test/hw/selftest/fpu, whose
inlined loops left only two free, is the case):

| IR | instructions |
|---|---|
| `add`, `sub`, `mul`, `div` | `vmov s0, ra ; vmov s1, rb ; vadd.f32` (`vsub`, `vmul`, `vdiv`) `s0, s0, s1 ; vmov rd, s0` |
| `neg` | `eor.w rd, ra, #0x80000000` (the sign bit, as VNEG) |
| `eq` … `ge` | `vmov s0, ra ; vmov s1, rb ; vcmp.f32 s0, s1` (against 0.0: `vcmp.f32 s0, #0.0`) `; vmrs APSR_nzcv, fpscr`, then eq, ne, mi (lt), ls (le), gt, ge: false when either is NaN but ne |
| `cast` to f32 | `vmov s0, ra ; vcvt.f32.s32` (`.u32` for an unsigned source) `s0, s0 ; vmov rd, s0` |
| `cast` from f32 | `vcvt.s32.f32` (toward zero) or `.u32` for u32; for a narrower integer `.s32` then `ssat`/`usat rd, #bits` (saturating at its bounds, NaN 0) |

A constant is its bits, materialised as any word (§6.1). An image with an
FP instruction turns the FPU on at reset (§3) and has the extended
exception frame (§4). f64 is refused by the IR (no part has a
double-precision FPU), and so is f32 on a part without `fpu32`.

### 6.12 `run_code`: the cpu engine's routine

`intrinsic run_code(state, routine)` (docs/program.md §17.4) is call-like
(`thumb_calllike`): the state in r0, the routine's SRAM address in r1,
`adds r1, #1 ; blx r1` (the Thumb bit), the status back in r0, what a call
clobbers. `gyr stack` counts the `blx` as 36 bytes below the frame, what
the routine pushes (docs/stack.md §10).

### 6.14 The boot ROM: `rom_u16` and `rom_call`

hal.cpu's two built-ins for the boot ROM (docs/ir.md §4), with which a
manifest's `rom_bootsel` finds and calls a ROM function (docs/manifest.md
§20.3): `intrinsic rom_u16(addr)` is `ldrh rd, [rd]` with the address in
the result's register (a halfword the program does not own: the ROM's
well-known pointers and table); `intrinsic rom_call(f, a0, a1, a2, a3)`
is call-like (`thumb_calllike`): the four words in r0–r3 and the
function in one of r4–r7 at once (a parallel move, docs/thumb.md §5; a
free one, else one pushed before and popped after the call), `blx` to it
(the address as the ROM gives it, the Thumb bit set: `rom_bootsel` ors it
in), the word back in r0, what a call clobbers. `gyr stack` counts the
`blx` as the cpu engine's routine's 36 bytes (docs/stack.md §10); the
boot ROM's own stack is not counted, and its cycles are not known
(timing: opaque). The AVR backend refuses both.

### 6.13 The clean-up after selection (`src/thumb_peep.c`)

Once every function of the program is selected and allocated (before
the runtime and layout), `thumb_peephole` rewrites each function's
machine instructions by what one IR instruction at a time cannot see.
The functions are taken callees first (a post-order of their `bl`s; in
a cycle, the function reached first keeps a call's default). Not with
`opt = "debug"`. For each function it computes:

- what each instruction reads, always writes and may write, the flags as
  two registers of their own (N and Z; C and V; a conditional branch reads
  those its condition tests, an instruction that sets N and Z only keeps
  C and V); an instruction an IT block covers may not write, so it kills
  nothing. A function holding what the pass does not know (a branch
  instruction as an operation, a write of the pc, a pool) is left as it is;
- liveness, backward to a fixed point: a return reads the result's
  registers (§5) and r4–r11 unless the function saves nothing (main);
- what r0–r7 hold before each instruction (a number, or the word of a
  literal of the function; a static in RAM is a number): at a label a
  branch targets, the meet of every way to it, iterated from "anything"
  (at most `PEEP_KNOWN_ROUNDS`, 32, passes; then nothing is known at the
  labels);
- calls: a `bl` of a function of the program reads that function's
  argument registers and changes what its code writes of r0–r3, r12 and
  lr with what its own calls change (its clobbers, taken once it is
  clean); a `bl` of a helper, a far call and a `blx` read r0–r3 and change
  r0–r3, r12, lr; a trap stub's `bl` does not return.

Then it makes one rewrite at a time, the facts computed again after each
(at most `PEEP_MAX_ROUNDS`, 512, a function):

1. **A known value's definition** (a literal's load, `movs`, `mov.w`,
   `mvn.w`, `movw`, or one of thumb_imm's two-instruction constants)
   goes when its register holds the value already; when another low
   register holds it, it goes and its readers read that register instead:
   in the straight code up to the next write of either (a read the field
   written is too, a call's argument or a return cannot be renamed), or
   across branches and labels where every reader the definition reaches
   finds both registers holding the value, however it was reached (at
   most `PEEP_MAX_WALK`, 4096, instructions visited). The flags it set
   must be dead.
2. **A register copy** (`mov rd, rm`, `movs rd, rm`, `adds rd, rm, #0`)
   goes, its readers reading rm, up to the next write of either.
3. **Address adds**: `adds rx, ra, rb` right before a load or store at
   `[rx, #0]`, rx read by nothing after, makes the access `[ra, rb]`;
   `adds rx, rb, #k` (or `mov rx, rb ; adds rx, #k`) whose readers up to
   rx's next write are all loads and stores at `[rx, #o]` goes, those at
   `[rb, #o + k]` (the 32-bit form on ARMv8-M Main where the offset needs
   it).
4. **A dead instruction**: a constant, a literal's load or data
   processing (no load: an io register's read may matter) whose result
   and flags nothing reads (a spill to a high register included). `str
   rt, [sp, #o]` and right after it `ldr rl, [sp, #o]`: the load goes, or
   is `mov rl, rt`. A `uxtb`/`uxth` of a value that fits already (a byte
   or halfword load or extension, a shift right, a small constant, and
   `orrs`/`eors`/`ands` of such, in the straight code before it) is a copy
   (rule 2) or nothing. `cmp r, #0` right after the instruction that
   wrote r and set N and Z from it goes when nothing reads C and V after
   it. On ARMv8-M Main, `and.w rx, ry, #K ; cmp.w rx, #K ; beq`/`bne`, a
   test that every bit of K is set (a reset's done bits), is `mvns rx, ry
   ; tst.w rx, #K` when rx and the flags are dead after the branch: Z is
   the same (ry & K == K exactly when ~ry & K == 0), two bytes fewer in
   the same cycles.
5. **A literal's load**: of a number within 255 of what its register
   holds, `adds`/`subs rd, #d`; within 7 of another register's, `adds rd,
   rk, #d` (the flags dead). The only load of a literal (its word goes) on
   ARMv8-M Main is `add.w`/`sub.w` from a register holding a number a
   modified immediate away, `addw`/`subw` 12 bits away, else `mov.w`,
   `mvn.w` or `movw` of it; on ARMv6-M, thumb_imm's `movs` and `lsls`,
   `mvns`, `adds` or `negs` (4 bytes against 6).
6. **Promotion**, when nothing above applies: a value defined at two
   places or more goes into a low register the function may keep it in
   throughout (named by no other instruction and live nowhere, or written
   only by definitions of the value and not live at the entry; a
   caller-saved one that none of its calls changes; r4–r7 only in main or
   when the prologue saves them anyway), defined once at the start of the
   nearest block that dominates the definitions that would go (a loop's
   head: its dominator instead), a copy of the cheapest of them (its flags
   dead there); then rule 1 removes them. It is made when the bytes it
   saves (the definitions, a literal word no longer loaded) are more than
   the copy's, preferring a register the function writes anyway (its
   callers keep the others); when the function has settled and is not
   smaller, it is undone and the value not tried again.

So a wait loop reads through the base register it was entered with, a
peripheral's base or a constant used through a function is loaded once
and kept across calls that do not change it, a copied value is read
where it is, and a field at a fixed offset from a computed address is
the access's offset.


## 7. Traps

All checks share `__trap`, reached through one stub per reason in use
(`__trap_overflow: movs r0, #CODE ; b __trap`), with the codes of
docs/avr.md §7 (`assert` shares unreachable's code and stub, a stale pool
link unwrap's, a data stack's limit bounds'). The backend records every
`bl` of a stub with the check it was made for (`thumb_image.traps`:
address, reason, span), as on AVR.

**The reserved words.** A program with a check, a trap or a reader of the
boot record keeps 8 bytes below `CORTEX.stacks[0]` (S): the **trap word**
at S − 4, a 16-bit word in its low half (bits 0–11 the halfword offset of
the faulting `bl` from the image's start, modulo 4096; bits 12–14 the
reason code; bit 15 "this boot's", below) and its complement in its high
half, so that SRAM's power-on contents are not mistaken for a trap; and at
S − 8 the faulting `bl`'s whole address. The handler: `cpsid i`; the
faulting address `lr − 5`; both words written; with a `#[trap] fn
on_trap(t: Trap)` (docs/exec.md §6) it calls it with the 16-bit word in r0
(a `Trap` is two bytes, by value, §5); then the reset: `str` of
`0x05FA0004` to `AIRCR` and a `b .` while it takes effect, or, when the
manifest has `fn system_reset()` (docs/manifest.md §20.4), `bl
system_reset` (the RP2350's: its AIRCR resets only the core, so a trap's
reset would leave clocks, SIO and blocks as the program left them; the
board's guard self-test did not come back from it, docs/hw.md §15.2). That
function is a part of the image only when something can call it: when the
IR has a check, a trap, the restart intrinsic or a reference to it, or the
build has guards (`reset_maybe_called` in `src/thumb.c`), it is laid out in
the program's order like any function; otherwise it has no part, and
should selection call it all the same (`thumb_reset_hook`) it becomes one
then, after the others. The simulator
reports the reset (`reset SYSRESETREQ at T`, docs/sim_cm.md §4); SRAM
survives it.

**The boot record.** A program that reads it (`cpu.boot()`) has the
startup check the trap word: when its two halves agree, bit 15 is clear
and a reason is set, bit 15 is set (a later reset does not report the
trap again); in any other case the word becomes 1, power-on (the reset
cause of a Cortex-M part is in part-specific registers this backend does
not read). `boot` is `ldrh` of the word.

**Guards** (`[security] mpu = "guard"`, docs/security.md §5, §6): the
image always keeps the reserved words; `__reset` calls `__mpu` (MSPLIM,
the MPU's regions, ENABLE) once `.data`, `.bss` and `.ramtext` are in
place, each `__coreN` first thing; the HardFault vector is `__guard`,
which writes the trap word with code 4, the fault's kind and the region
table's row, and `~address` at S − 8, calls the `#[trap]` hook on the
core's whole stack and resets. The data region and `.ramtext` start on
the granule, and `.ramtext`'s size is rounded up to it. Without guards
nothing of this is in the image.

**A test image** (`program.test_image`, docs/tools.md §2.2) keeps 8 bytes
more: the verdict byte at S − 12 and the selected test at S − 16
(`thumb_image.test_verdict`, `test_case`); `test_verdict(v)` is `strb`,
`test_case()` `ldrb` of them. The stack top is S less all reserved bytes.

## 8. Records

The backend's result (`struct thumb_image`, thumb.h) keeps, besides the
bytes, per part (`struct thumb_fn`): name, IR function, kind (vectors,
startup, function, ISR with its vector, runtime part, helper), address and
size (its literal pools included); its **frame**: `pushed` (the
prologue's pushes: registers and `lr`), `locals` (outgoing area, call
temporaries, spills, slots, plus 4 for a borrow), `spill`, `outgoing`,
`saves_lr`, and `exc_frame` (32 for an ISR: the frame the core stacks
before it runs, which the core may move 4 bytes lower to realign it, docs/sim_cm.md §4); a runtime part's or a helper's
`pushed` is what its `push` puts on the stack (each pushes once, at its
entry); its **calls** (`struct
thumb_call`: the address of each `bl` of a function, helper or trap stub, the callee
part, and the bytes of stacked arguments it passes, which lie in the
caller's outgoing area, part of the caller's locals); its **blocks** (IR
block number, address range; the last block ends before the final pool);
its **loops** (as docs/avr.md §8: IR loops with their trip counts from the
same analysis, and the backend's own loops: delays, copies, the division
helpers' 32 or 64 passes, unknown for the helpers that run until a
condition); and its **pools** (`struct thumb_pool`: the address ranges of
data inside its bytes, islands and the final pool). Per static: name,
space, address and size; the totals: `.data`, `.bss`, the reserved bytes
and the stack top. A `bl` whose target is inside its own part is a far
jump (§2), not a call. A part in SRAM has `ram` set, `addr` its address
there and `load` its bytes' in flash; a far call's `blx` is one of its
calls and `far` says it has one (§15). `ir_func.size` becomes the function's bytes.

The listing starts with the second stage, when the image has one:
`10000000 <__boot2>:`, `; second-stage loader w25q080: 256 bytes, 204 of
code, run at 0x20041f00`, its instructions (as at their flash addresses,
though they run from SRAM: every branch and literal load is relative),
then its pool and CRC as `.word`s, a run of zero words as one `.fill N,
1, 0x00`. Then it prints with each function `; frame N: P pushed, L locals (S
spilled, O outgoing)` (and `, 32 exception frame` for an ISR), its loops,
`; bbN` where each IR block starts, every instruction as
`arm-none-eabi-objdump -d` prints it, and the pools' words as `.word`.

Each machine instruction keeps its IR instruction's source file and
position (`thumb_mi.file`, `pos`; `pro` marks the prologue, 1, and the
epilogues, 2): the ELF file's line table and frames (docs/debug.md §4,
§6).

`gyr stack` and `gyr timing` for Thumb read these (docs/stack.md §10):
frames along the call graph from the startup and each interrupt entry,
cycles from `cm_cycles` over each part's instructions (the pools
skipped); `thumb_build` runs the analysis (`thumb_image.stack`,
`stack_bound`).

## 9. The write hook's side table (debug builds)

`gyr build --debug` writes `PROG.regions` beside the image, and `gyr sim
FILE.gyr` uses its build's table, in docs/sim.md §9.3's format with 32-bit
addresses. v1 states one region, which it can be sure of: **below main's
stack**, from the end of `.bss` to main's stack pointer less 40 bytes
(the 32 of an exception frame that an interrupt stacks there, its 4 of
realignment and a borrow's 4; 112 in an image that uses the FPU, whose
interrupts stack the extended frame of 104 bytes, docs/stack.md §10.1),
over main's code after its prologue: while
main's own code runs, every callee's frame has been popped, so a store
there is a store into a dead frame. And per data stack a `tail` line
over the code after `__reset`, as docs/avr.md §9 (item 5) states it
(docs/stacks.md §7, `test/stacks/hook_cm.run.sim`). With code in SRAM,
two `.ramtext (code in SRAM)` regions over it (§15), and "below main's
stack" starts after it. `test/thumb/hook.run.sim`
shows the hook firing on a wrong table.

## 10. Not supported by the Thumb backend

Each of these is an error at the instruction or the static, `… is not
supported by the Thumb backend`: `eeprom` and `mapped` memory; a static
whose initial value holds a reference or a `Str`; `uart_tx`; a delay longer
than 3 × 2³² cycles. And the program-level errors: a part that is not
ARMv6-M, no `fn main`, a program larger than the flash, statics that do
not fit below the stack top, a frame over `THUMB_MAX_FRAME`.

## 11. Commands

```
gyr build FILE… --target rp2040 [-o OUT.uf2|OUT.hex|OUT.bin] [--debug] [--asm] [--sim]
gyr size FILE… --target rp2040 [-v] [--sim]
gyr sim FILE.gyr --target rp2040 [SCRIPT.sim] [sim options]
```

The part is `--target`'s or `[target] device`'s; the driver chooses this
backend by the manifest's architecture. `gyr build` writes a UF2 file
by default for a part flashed by copy (`NAME.uf2`, docs/flash.md §9: the
RP2040), else Intel HEX (`NAME.hex`); `-o` picks by its extension: `.uf2`,
`.bin` the raw binary, anything else Intel HEX (`-o -`: on stdout); the
record goes beside a `.uf2`, `.hex` or `.bin` (`NAME.fmt`, docs/fmt.md §5) and the ELF
file unless `--strip` (`NAME.elf`, docs/debug.md), the side table with
`--debug` (`NAME.regions`), and prints the bar, `flash N of M bytes, ram N
of M bytes (+R reserved), stack N bytes from 0xADDR` (the bound `gyr
stack` computes, docs/stack.md §10), and with code in SRAM a line for it (§15). `--asm` prints the listing (§8),
then with `--debug` the side table. `gyr size` prints the bar and the
per-part and per-static table with 8-digit addresses; with `-v` the
backend reports on stderr (`thumb: …`: the vector table, each function's
size, address and frame). `--why`, `--checks`, `--traps` and `--tasks`
are the IR's and work for any part. `gyr sim FILE.gyr --target rp2040`
builds the image for the simulator and runs it on the machine of the
part's manifest (docs/sim_rp2.md §2) as `gyr sim PROG.hex` would, with
the build's side table, checks the watermark against `gyr stack`'s
bound, times every call with `--profile` (docs/sim_cm.md §9.9) and
decodes the deferred log; `gyr stack`, `gyr timing` and `gyr test`
take `--target rp2040` too (docs/stack.md §10, docs/tools.md §2.6);
`--log FILE` writes the decoded log (docs/sim_cm.md §9); `--bootloader`
is the AVR simulator's.

## 12. Limits

| limit | value | what |
|---|---|---|
| `THUMB_MAX_FRAME` | 1 MiB | bytes of one frame |
| `THUMB_MAX_MI` | 1 << 20 | machine instructions of one function |
| `THUMB_MAX_LIVE_BITS` | 1 << 27 | liveness bits of one function |
| `THUMB_MAX_LITS` | 4096 | distinct literals of one function |
| `THUMB_MAX_REGIONS` | 1024 | side-table regions |

## 13. Tests

- `test/thumb/sel/` (its `gyr.toml`: the RP2040, `opt = "debug"`, so every
  call stays a call): the listings of selection, each a program that checks
  itself, run by its `.run.sim` (every check runs, none fails; the same
  programs pass on the ATtiny85): `arith.gyr` (constants of every form,
  32-bit and narrow operations, normalisation, compares, `+?`, `try_into`,
  byte-order casts), `wide.gyr` (pairs and their helpers), `mem.gyr` (folded
  addresses, slices, `[T; ..N]`, a `wire` struct's unaligned fields byte
  by byte, `__memcpy`, `__fill`, the null niche, a flash table), `abi.gyr`
  (§5: a pair at r2:r3, stacked words, a slice, a split aggregate, results
  in r0 and through the result address), `frame.gyr` (a 2 KB frame, stacked
  parameters through literals, the atomics' critical sections), `systick.gyr`
  (an ISR that calls: `push {r4, lr}` … `pop {r4, pc}`).
- `test/thumb/`: `isr.gyr` (§4, §6.5: TIMER's alarm, the table ending at its
  vector, an ISR that saves nothing, 17 interrupts in 3 ms), `rmw.gyr`
  (§6.4: the aliases, constant and computed, and read-modify-write of the
  core's registers, read back), `delay.gyr` (§6.8), `trap.gyr` (§7: the trap,
  the reset, the trap word and the boot record), `long.gyr` (§2: islands, a
  `b<!c>` over a `bl`, the back edge a `bl`), `hook.gyr` (§9: the table, and
  the hook firing on `hook_bad.regions`), `hex.gyr` (`-o -`: the second
  stage's records first), `vec_full_v.gyr`
  (`gyr size -v`, the full table), the errors `err_enable.gyr`,
  `err_eeprom.gyr`, `err_main_returns.gyr`, and `blink/` (task 25's blink
  without a HAL: its listing with the field writes as single stores to the
  aliases, `size.gyr` locking its bytes, `build.gyr` the bar, and
  `blink.run.sim` the pin in the VCD every 12507 cycles). Where a Phase 1
  test's source is target-independent the script runs that same file
  (`# gyr: sim ../avr/arith8.gyr --target rp2040`): `arith8`, `arith16`,
  `arith32`, `arith64a`, `arith64b`, `casts`, `aggr`, `eq_enum`, `misc`,
  `check_fuse`, `calls`, `aggr_abi` (`.run.sim` each), and
  `test/return_from/parse.cm.sim`, `frames.cm.sim` (task 32's example in both
  simulators: 5 and 26 checks, none failed).
- `test/thumb/boot2/` (§2, §14): `generic/` (`[target] boot2 =
  "generic_03h"`: its listing), `bad/` (a name BOOT2 has not got),
  `avr/` (`[target] boot2` for a part without BOOT2); `w25q080.S` and
  `generic_03h.S`, the pico-sdk's sequences for GNU as, which
  `test/uf2.sh` assembles when `arm-none-eabi-as` is there and compares
  with the second stages' bytes (they are the same, byte for byte, and
  the W25Q080 one's CRC is the pico-sdk's `bs2_default`'s, 0x7A4EB274).
  The W25Q080 listing is in `blink/blink.expected`, `isr.expected` and
  `trap.expected`; `test/unit/test_uf2.c` recomputes the CRC of the first
  252 bytes of a built image (docs/flash.md §8).
- `test/thumb_corpus.sh` (run by `test/run.sh`): every program of the
  suite the front end and the IR accept for the RP2040 is built with
  `--asm` and run for 20 ms with its side table; a backend error or
  crash, an instruction that does not disassemble, a simulator error, a
  write-hook hit or a fault fails; and blink's raw binary must run as its
  HEX image does.
- `test/thumb/pressure.gyr` (+ `.run.sim`): a fused `check_add` of two
  spilled i16 values whose result is spilled too, with only the two
  scratch registers free: the operands' scratch registers are released
  once read (§5), so its range test finds one (the "no scratch register"
  assertion before); `sel/abi.gyr`'s split slice (§5); the startup's `b
  main` over its pool (§3) runs in every trap case of the corpora.
- `test/thumb/known.gyr`: the literal of a register's window and the
  known registers of §6.9 in a listing.
- The size work of tasks 25/27 (§6.1, §6.2, §6.4, §6.8, §6.13):
  `peep.gyr` (the RP2040: a base promoted into a free register, a loop
  indexing by register and testing at the bottom, offsets folded, the
  clock's wait loops reading through the base they hold) and
  `peep_v8m.gyr` (the RP2350: a base kept across calls by their
  clobbers, a `wire` struct's fields read unaligned, bases derived by
  `add.w`/`sub.w`), each with a `.run.sim` checking the values (and the
  cycles: `--profile`); `switch.gyr` (§6.4's indexed store in a rotated
  loop; `switch.run.sim`, `switch_v8m.run.sim` read the pads back on
  both parts); `rotate.gyr` (`gyr timing` of two rotated counted loops,
  exact; `rotate.run.sim`, `rotate_v8m.run.sim` time them with
  `--profile`); `fuse.gyr` (§6.1's short-circuit join, a `not` fused,
  ARMv6-M's six-byte bool, a uxtb and a `cmp #0` left out;
  `fuse.run.sim`, `fuse_v8m.run.sim`); `delay.gyr` (§6.8's `b` for two
  cycles).
- `test/thumb/stack/` (docs/stack.md §10) and `test/rp2040/` (the HAL and
  the micro executor, docs/exec.md §13).
- `test/cm_corpus.sh` (run by `test/run.sh` as `cm_corpus`): Phase 1's
  simulator cases on the Cortex-M simulator, Phase 2 task 25's Done line
  made mechanical. Every `test/**/*.sim` that runs an AVR program is
  taken: one whose program or script shows an AVR specific (an AVR image,
  AVR pins, port or other registers or vectors, an AVR-only HAL module,
  the micronucleus model, the AVR core's cycle counts, eeprom, the AVR
  side table, an AVR data address in the script) is skipped and counted
  under its reason; every other runs with `--target rp2040` and the same
  script, its addresses translated byte by byte to the same bytes of the
  same statics (both parts' `gyr size --sim` tables), the trap word
  compared on its reason bits, `expect resets N` as "it trapped", a trap
  run's memory as the first reset leaves it, and every time of the script
  2 ms later (the RP2040's startup). It must exit as the AVR case's golden
  says, meet as many expectations, and print the same log and UART lines.
  At task 25: 43 run, none fails, 92 AVR-specific (44 name AVR pins, 35
  are AVR images; the pin programs' behaviour is test/rp2040/'s, by hand).
- `test/thumb_corpus.sh` runs every program with `--profile` too, checking
  `gyr stack` and `gyr timing` against the run (docs/stack.md §10).
- `test/fuzz_lex.sh` with `CMD=build ARGS="--target rp2040 --asm"` (a CI job).
- ARMv8-M Main (task 27): `test/thumb/v8m/` (its `gyr.toml`: the RP2350,
  `opt = "debug"`): `alu.gyr` (§6.10's constants, `sdiv`/`udiv` with
  `mls`, the `ite` bool; `alu.run.sim` checks the values), `bfi.gyr`
  (`bfi`/`bfc` field writes), `atomic.gyr` (the `ldrex`/`strex` loop of
  `Atomic<u32>.add` in the listing; `atomic.run.sim`: SysTick adds to the
  same static every 97 cycles, the handler takes main's loop between its
  LDREX and STREX 334 times, and no increment is lost), `or_and.gyr`
  (`or` and `and` of a byte and a word as `ldrex`/`strex` loops against
  SysTick's handler, and nested `cpu.mask()`/`unmask()`; `or_and.run.sim`
  checks the statics and the three masks), `f32.gyr` (§6.11:
  `vadd.f32` … `vdiv.f32`, `vcmp.f32` with NaN, the conversions with
  their saturation, the CPACR startup; `f32.run.sim` checks every bit
  pattern, worked out by hand), `f32_tasks.gyr` (f32 in two tasks of the full executor:
  TIMER_IRQ_0 over an FP context stacks the extended frame, and the write
  hook's region leaves room for it, §9), `f64.gyr` (the error), and
  `test/thumb/sel/f32_nofpu.gyr` (f32 on the RP2040: the error);
  `test/ir/exclusive.gyr` (the IR's loop); `test/flash/uf2_rp2350.gyr` and
  `test/hw/rp2350/blink` (the RP2350's UF2 file and its IMAGE_DEF).
  `test/thumb_corpus.sh GYR ROOT rp2350` and `test/cm_corpus.sh GYR
  ROOT rp2350` run the corpora on the RP2350 (`thumb_corpus:rp2350`,
  `cm_corpus:rp2350`: 241 programs, 43 cases, none failing; every exact
  function's cycles equal to `gyr timing`'s), `gyr test std --target
  rp2350` the standard library's tests, `test/stacks/run.sh` the data
  stacks, `test/sim/pio/timing.sh` the WS2812 program at 150 MHz, and
  `test/rp2350/run.sh` test/rp2040's programs with their scripts and the
  gate (blink 264 bytes, the UART echo 864 on the full executor, 820 on
  the micro one, the gate 1548 since tasks 25/27's size work: 304, 892
  (micro) and 2200 before it; each under its limit of 400, 900 and
  4096).

## 14. The comptime Thumb assembler and the second stages

The plan (task 26): "write it in Gyr as hal/devices/rp2040/boot2.gyr for
the W25Q080 on the Pico (a comptime-assembled constant like a PIO
program, with the CRC computed at comptime), and have the backend prepend
it." The bytes are a constant the comptime interpreter computes from Gyr
source; nothing in `src/` knows an instruction of them.

**`hal.thumb`** (`std/hal/thumb/thumb.gyr`) is a Thumb assembler of
`#[comptime]` functions over an `Asm` value: a capped array of halfwords,
labels, fix-ups and a literal table. It has the ARMv6-M instructions a
piece of code before the program needs: `movs`, `cmp_i`, `adds_i`,
`ands`, `orrs`, `tst`, `cmp`, `bics`, `str`/`ldr` with a word offset or a
register, `ldr_lit` (`ldr Rt, =value`: a pool word, each value once), `b`
with a condition or always, `bl`, `bx`, `push`/`pop` (with `lr`/`pc`),
`ldm`, `msr_msp`. A branch may name a label placed later; `assemble`
resolves them, puts the pool after the code (word-aligned, a zero
halfword before it when needed), and returns the bytes. Every branch and
literal load is PC-relative, so the bytes run wherever they are copied to
a word-aligned address. A mistake (an immediate out of range, a branch or
literal out of reach, a register above r7 where a low one is needed, a
full table) fails the `assert` beside it at compile time. The encodings
are the ARMv6-M manual's, and `test/uf2.sh` holds them to GNU as's.

**`boot2.gyr`** (one more file of `hal.devices.rp2040`) assembles the two
second stages with it, instruction for instruction the pico-sdk's
(`boot2_w25q080.S`, `boot2_generic_03h.S`, with `exit_from_boot2.S`,
`wait_ssi_ready.S`, `read_flash_sreg.S`), and computes the CRC-32 the boot
ROM checks (`crc32`: CRC-32/MPEG-2, docs/flash.md §9.1) over the first 252
bytes into the last four, little-endian; the rest is zeros:

- `w25q080` (the default; the Pico's W25Q16JV answers it): the QSPI pads
  tuned (SCLK 8 mA fast, the data pins' Schmitt triggers off), XIP_SSI
  off, SCK at clk_sys / 2, a 1-cycle sample delay; status register 2 read
  (0x35) and, when its QE bit is clear, a write enable (0x06) and a status
  write (0x01, SR1 0, SR2 0x02) polled to its end (0x05); a dummy 0xEB
  quad I/O read with mode bits 0xA0, which leaves the flash in
  continuous-read mode; then XIP as quad I/O without a command (CTRLR0
  0x005F0300, SPI_CTRLR0 0xA0002022: 24 address and 8 mode bits, 4 dummy
  clocks). 204 bytes of code and pool.
- `generic_03h`: XIP as the serial 0x03 read at clk_sys / 4 (CTRLR0
  0x001F0300, SPI_CTRLR0 0x03000218), which every SPI flash answers;
  slower. 52 bytes.

Both end in the exit: called with `lr` 0 (the boot ROM's call) they write
the vector table's address, 0x10000100, to VTOR, load the MSP and the
reset vector from it (`ldmia r0, {r0, r1} ; msr msp, r0 ; bx r1`);
called with a return address they return. `BOOT2` in manifest.gyr lists
them with their `code` length (the listing's split of instructions and
data), the load address 0x20041F00 and `crc: true`; the manifest pass
checks the CRC again in C (docs/manifest.md §16.6).


## 15. `#[ram]`: code in SRAM (task 28)

The plan: "A function marked #[ram] … is placed in a .ramtext section
copied at startup; everything else runs from XIP." On the RP2040 and the
RP2350 code runs from the QSPI flash behind its cache, whose first fetch
of each line costs a miss (docs/sim_cm.md §6); code in SRAM costs what
SRAM costs, every time. So `#[ram]` is what makes a function's cycles
exact (docs/stack.md §10.2).

**What goes to SRAM.** A `#[ram]` function (the front end sets `IRF_RAM`
for a Cortex-M part, printed ` ram` in the IR dump): every instance of a
generic one, the function that implements a trait's method for a type
(the attribute goes on the fn with the body: `#[ram]` on a method
declaration without one is an error), and an async fn's poll function
(`settle.poll`, its machine's `poll` keeps the flag). With it, the runtime
parts that SRAM code calls get **copies in SRAM** of their own, named with
`_ram` after them (`__udiv32_ram`, `__trap_bounds_ram`), so that every call
from SRAM code to a helper stays a `bl` and its cycles exact; a trap stub's
copy is `movs r0, #CODE ; ldr r1, =__trap+1 ; bx r1` (the handler itself
stays in flash and reads the `bl`'s return address in lr as always, §7).
Nothing else moves: a function a `#[ram]` one calls stays in flash unless
it is `#[ram]` too (docs/stack.md §10.2 says what that costs), the literal
pools go with their function, statics are in SRAM already, and flash
constants stay in flash. `pass_inline` keeps a `#[ram]` function a
function of its own where its caller runs from flash (inlined, its code
would run from flash), and stage `flatten` does not copy a `#[ram]` async
fn into the task that awaits it; into a `#[ram]` caller it may go.

**Refused.** `#[ram]` with arguments, on a `#[comptime]` or an
`#[intrinsic]` fn (no code on the part), on anything but a fn (`#[ram]
belongs on a fn`), and on a fn without a body are errors at the
attribute (`src/resolve.c`); on `fn main` an error of the backend (the
startup falls into main, which runs once; mark what main calls instead).
On an AVR part `#[ram]` stays a warning that it has no effect
(docs/avr.md §1: an AVR core fetches from flash only, where its cycles
are exact already). A Cortex-M part whose code region has no miss cost
still places `#[ram]` code in SRAM; its timing just has no "bounded".

**The section.** `.ramtext` is in SRAM after `.bss`, from the first word
after it (`thumb_image.ramtext_start`), so the statics keep the addresses
selection reads on ARMv8-M Main (§6.10); its parts in image order, each
laid out like a part in flash (pools, islands, relaxation). Its bytes are
in flash right after the `.data` image (`ramtext_load`), its size a whole
number of words (`ramtext_size`); `thumb_fn.ram` marks its parts, whose
`addr` is the run address in SRAM and `load` the address of their bytes
in flash (`thumb_bytes_at` reads the bytes of any run address). It must
fit below the stack top with the statics, else an error names both.
Flash from `CORTEX.vectors`: vector table, startup, functions, runtime,
the `.data` image, the `.ramtext` image, the flash statics.

**The startup** copies it after `.data` and `.bss`, before the boot
record, the FPU, `clock_init` and main, so before any interrupt can be
enabled; with nothing in SRAM the startup is what it was (§3):

```
         [ldr r0, =.ramtext image]   ; only when .data's copy was not a loop: its
                                     ;   loop leaves r0 at the end of the .data image,
                                     ;   where .ramtext's starts
          ldr r1, =.ramtext ; ldr r2, =.ramtext end
       1: ldmia r0!, {r3} ; stmia r1!, {r3} ; cmp r1, r2 ; bcc 1b
```

Its loop's record has the word count as its trips, set after layout, so
`gyr timing` times the startup as before. In SRAM `.ramtext` does not
follow `.data` (`.bss` is between), so it is a second loop on the same
source pointer rather than one copy.

**Far calls.** A `bl` reaches ±16 MiB; flash (0x10000000) and SRAM
(0x20000000) are 256 MiB apart. A call between them is

```
  push {r0} ; ldr r0, =callee+1 ; mov ip, r0 ; pop {r0} ; blx ip
```

10 bytes and a pool word, 9 cycles on the Cortex-M0+ (`blx` 2 of them):
ip is free at every call (AAPCS's intra-procedure scratch, never live
across a call, §5) and r0 is kept, so the arguments stay where §5 put
them; the same on ARMv8-M Main. The machine instruction is `TK_FARCALL`
(the `blx`), recorded as a call (`thumb_fn.calls`, at the `blx`'s
address), so `gyr stack` and `gyr timing` follow it; the frame record
counts the `push` as 4 locals, as a borrow (`thumb_fn.far`). A veneer
per callee (`bl` to a stub in the caller's region) would save bytes where
a callee has several callers, but the stub would hide the callee from the
profile, which times the call it is entered by (docs/sim_cm.md §9.9), so
the call site carries the far form. There is no tail call (§6.3); the
only far jump is a trap stub copy's `ldr r1, =__trap+1 ; bx r1`, which the
analysis reads as a jump to `__trap` (docs/stack.md §10.2). The vector
table holds a `#[ram]` ISR's SRAM address, Thumb bit set.

**The records and commands.** The listing prints the parts in flash,
the `.data` image, then `; .ramtext: N bytes of code in SRAM at 0x…,
copied by __reset from 0x…` and the parts in SRAM at their run addresses,
then the flash statics. The bar's ram figure includes `.ramtext` and a
line follows it, `ramtext N bytes of code in SRAM at 0x…, in both
figures: its image in flash at 0x…`; `gyr size` marks each part `(in
SRAM, .ramtext)` and lists `(.ramtext image)` among the flash data. The
side table (§9) states `.ramtext` as code once the startup has copied it:
two regions over its bytes, `.ramtext (code in SRAM)`, one for stores
from flash after the startup (from the end of `__reset` to the end of the
code), one for stores from SRAM code; "below main's stack" starts after
`.ramtext`. The writers need nothing new: `.ramtext`'s image is flash
bytes, so the HEX, binary and UF2 files and the boot ROM's start through
the second stage or the IMAGE_DEF carry it (`test/uf2.sh` boots one on
each part). Placing an ISR in SRAM costs its bytes twice (SRAM and their
image in flash) and the startup's copy once, 28 bytes of flash
(test/rp2040/tier0.gyr: 776 bytes of flash and 4 of SRAM become 804 and
32, its 28-byte handler in SRAM).

**The cpu engine** (docs/program.md §17) keeps its own copy: its routine
is data that comptime builds and `load` copies into a buffer at run time,
and the copy is what lets a program load another routine; `#[ram]`
places compiled functions, so it could only replace the buffer for a
routine fixed at build time, and then for no fewer bytes. Not a clear
win: left as it is.

Tests (`test/thumb/ram/`, its `gyr.toml` the RP2040 with `opt =
"debug"`): `layout.gyr` (the listing: `.data` by a loop, `.ramtext` on the
same pointer, far calls both ways, the ISR's vector, a trap stub's copy)
and `layout_rp2350.gyr`, with `layout.run.sim` and `layout_rp2350.run.sim`
(far calls run); `kinds.gyr` (`gyr size`: a generic fn's instances, a
trait method's fn); `hook.gyr` (the side table), `hook.run.sim` (silent),
`hook_bad.run.sim` (with `hook_bad.regions`, whose range wrongly takes in
the startup's copy: the store into `.ramtext` is a hit; a correct Gyr
program cannot store into its code); `stack.gyr` (`gyr stack`);
`err_attr.gyr`, `err_main.gyr`; the timing cases of docs/stack.md §10.2;
`test/rp2040/ram_async.gyr` (an async fn's poll function, `pass_inline`
and `flatten` keeping a `#[ram]` fn, opt `size`) and its run; every listing
of the suite without `#[ram]`, whose startup is byte for byte what it was.

## 16. Core blocks (task 36)

docs/cores.md: core N's program is linked into core 0's before the
backend runs (`ir_link`), so the backend builds one image: core N's
functions (`coreN.F`, `ir_func.core` N) after core 0's, then the entry
part `__coreN` (`THF_CORE`; its own CPACR when the image uses the FPU,
then `bl core.N` and a `wfi` loop), then the runtime. The startup calls
the manifest's start method once per core block after the clock hook and
before main (§3); one vector table serves both cores. The image records
each core's entry part and stack top (`thumb_image.core_part`,
`core_top`) and, once `gyr stack` knows it, its bound (`core_bound`);
each static records the programs that use it (`thumb_static.cores`). The
size bar adds a line per core (docs/cores.md §8), and the write hook's
side table a region per pair of cores (§9, docs/cores.md §8). The
built-ins `sev`, `wfe` and `fence` are `sev`, `wfe` and `dmb sy`.

### 16.1 A core's executor

A core block of the item form (docs/cores.md §1) is its program's async
fn main, and its entry part calls the executor that runs it: `bl
coreN.exec.full.run` (or `exec.micro.run`), the function `pass_reach`
flags `IRF_START | IRF_CORE` in that program. Core 0's main is the
`IRF_MAIN`/`IRF_START` function of core 0 (`ir_func.core` 0): the startup
falls into or calls that one alone. A function core N's program shares
with core 0's, compiled alike (`IRF_SHARED`, docs/cores.md §2), is one
part, the image's: its flash and the statics it uses count as shared in
the size bar, and the side table gives it to no core.

### 16.2 One vector table, a stub where both programs bind a vector

Every core's VTOR points at the one table (the launch hands core 1 its
address). A vector one program binds holds that program's handler; the
line is enabled only in the NVIC of the core whose program enables it
(the HAL's NVIC writes run on that core, and each core's NVIC is its
own). A vector both programs bind (IO_IRQ_BANK0 with pin waits on both
cores, PendSV with priority executors on both, the RP2350's SIO FIFO
line) holds a stub `__dispatch_V` (a runtime part) that asks which core
took the interrupt and goes on to that core's handler with the exception
frame as it was:

    ldr r0, =CORE_NUMBER ; ldr r0, [r0] ; cmp r0, #1 ; beq 1f
    ldr r1, =core0_handler+1 ; bx r1
    1: ldr r1, =core1_handler+1 ; bx r1

28 bytes with its literals: less than a second table (4 × (16 + IRQs)
bytes, aligned to its size). `ldr rN, =target+1 ; bx rN` reaches anywhere
and is the tail jump `gyr stack` follows (docs/stack.md §10.4), which
counts each handler as an interrupt entry of its own core. A core with no
handler of a vector both bind is never one whose NVIC enables it; its arm
of the stub goes to `__bad_interrupt`.

## 17. C objects: the call stub and the image (task 52)

A program that calls C (docs/cabi.md) links C objects (docs/link.md):
`thumb_build` calls `cabi_link(ir, …, LINK_THUMB, v8m, …)` before it lays
out the statics, so it knows the regions' sizes, and `thumb_link` places
and relocates them once every address is known:

- **Layout.** The C objects' `LINK_DATA` goes at the end of `.data` and
  their `LINK_BSS` at the end of `.bss` (each at its region's alignment,
  at least 4), so the startup's copy loop takes the C data's initial bytes
  along with Gyr's and its clear loop zeroes the C bss. Their
  `LINK_FLASH` (code and constants) goes after the flash statics. The
  bar's flash and RAM count them; `img->clink`, `c_base[]` and `c_size[]`
  record where.
- **Relocation.** `thumb_link` calls `link_finish` with the three bases
  and a lookup that gives each `#[c_callback]` fn's address (Thumb bit
  set) from the image's own parts, before it encodes; then it copies
  `link_bytes` of `LINK_FLASH` to its address and of `LINK_DATA` into the
  `.data` image.
- **A callback's address**, `fnaddr @f`, is a literal of the part's
  symbol with the Thumb bit (`thumb_lit(…, 1, fn_sym)`).
- **The call stub.** Each extern function the program keeps becomes a
  part of kind `THF_CCALL`, named as the function, which Gyr code calls
  with `bl` exactly as it calls a Gyr function (the AAPCS of §5: the
  arguments arrive in r0–r3 and at SP as C wants them):

```
        push {r4, r5, r6, lr}
        mov  r4, sp                  ; SP as it was, kept over the call
        ldr  r5, =function           ; its linked address (TS_CSYM), Thumb bit set
        mov  ip, r5
        mov  r5, sp
        subs r5, #A                  ; A: the stacked arguments' bytes, rounded up to 8
        lsrs r5, r5, #3
        lsls r5, r5, #3              ; SP rounded down to a multiple of 8 (AAPCS)
        mov  sp, r5
        ldr  r6, [r4, #16 + 4k]      ; each stacked argument word k …
        str  r6, [sp, #4k]           ; … copied below the realigned SP
        blx  ip
        mov  sp, r4
        pop  {r4, r5, r6, pc}
```

  Its frame for `gyr stack` is the 16 bytes pushed and A + 4 of locals
  (the copies and the realignment's at most 4 bytes); its `blx` is the C
  code, whose stack is the declared bound (docs/stack.md §13). r0–r3
  pass through untouched; r4–r6 are restored; the result comes back in
  r0 (r1). At most `CABI_MAX_STACK_ARGS` = 27 stacked words. With nothing
  stacked the stub is 28 bytes with its literal (`crc32` in
  `test/link/size/size.expected`), 4 more per stacked word; ARMv8-M Main
  uses the same instructions.

`test/link/rp2040/` and `test/link/rp2350/` run C from the fixture
archives in the simulator through these stubs, and C calling back
(docs/cabi.md §10).

## 18. A library: no startup, relocations recorded (task 55)

`gyr build --lib` (docs/export.md) builds with `program.lib`, and
`thumb_build` then makes a **library image**, which `thumb_object`
(`src/thumb_lib.c`) turns into a relocatable object:

- **No vector table, no startup**, no second stage, no IMAGE_DEF, no
  reserved words below the stack top (no trap word: §7 does not apply);
  the C objects of `[c]` are not linked (the extern functions the library
  calls stay undefined: their call stubs, §17, load an address the C
  project's linker fills in). `img->lib` is set; `img->base` is 0, so the
  code lies at its `.text` offsets, and the listing and every record say
  those.
- **Order**: the exports first (`img->exports`, the program's order),
  then every other function, then the runtime parts; the flash statics
  after the code, word-aligned (`img->ro_start`, `ro_end`; no `.data`
  image in flash: the C program's startup copies `.data`); the RAM
  statics as in an image, at the part's SRAM start, `.data` (with an
  initial value) then `.bss`.
- **Addresses as literals only.** Every address of the image a function
  needs is a literal word (§6.1); in library mode the two places that
  knew a RAM static's address before layout give that up (`lit_known` on
  ARMv8-M Main, §6.10, and the clean-up's `lit_kv`, §6.13), so no address
  is made from another's by an add and each is its own word. At encoding
  each pool word whose literal names a symbol (anything but `TS_ABS`) is
  recorded in `img->relocs`: its address, the symbol and the value added.
  `thumb_object` makes each an `R_ARM_ABS32` (docs/export.md §3) and
  writes the addend into its copy of the word.
- **The trap** (docs/export.md §5): `__trap` is `mov r1, lr ; subs r1,
  #5 ; bl __trap_hook` and the reset; `__trap_hook` is `ldr r2,
  =gyr_trap ; bx r2`, its literal of the symbol kind `TS_HOOK` (the part
  `gyr_trap`, `bx lr`, which the object makes a weak global). No `cpsid
  i`: the C program's interrupts are its own.
- **What a library refuses** (docs/export.md §2): a `#[ram]` function
  (no startup copies `.ramtext`), `hal.cpu.boot()` (no trap word);
  `pass_reach` refuses interrupt handlers and the other entries before.
- **`gyr stack`** runs from the first export as its root; each export's
  depth is read from its part (`stack_info.p[].depth`) for the header and
  the summary. On Thumb a jump to `img->base` is not a restart (that is
  the AVR's `__reboot`, docs/hw.md §5): in a library it is the first
  export. A library's exports are not counted on top of a C call's bound
  (docs/stack.md §12): they are C's entry points.
- With the FPU in use the object's attributes say so and `img->uses_fp`
  is set, but no CPACR write is made: the C program's startup turns the
  FPU on.
