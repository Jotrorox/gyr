# The AVR backend — the specification of `src/avr*.c`

This file is the spec of the AVR backend (Phase 1, task 15): how the IR
after the last middle-end stage becomes an Intel HEX image for the
ATtiny85, the runtime the image carries (startup, vector table, trap
handler, arithmetic helpers), the records it keeps for `mote size` and
for tasks 16–18, the debug side table of the simulator's write hook, and
the commands `mote build`, `mote size` and `mote sim FILE.mt` (`mote
stack` and `mote timing`, which read the records, are docs/stack.md). The code
follows this file; when they disagree, the code is wrong or this file is
changed first, in the same commit.

The files: `src/avr.c` (instruction selection, frames, statics, the
driver), `src/avr_ra.c` (liveness and the register allocator, §5),
`src/avr_rt.c` (the runtime parts, §3, §4, §6.6, §6.8, §7), `src/avr_out.c`
(relaxation, layout, encoding, records, the side table and the writers),
`src/avr.h` (the interface and the records) and `src/avr_impl.h` (what
the four share).

The input contract is docs/ir.md: the backend consumes the program after
the last middle-end stage, `inline` (docs/passes.md §9, after `async`,
docs/async.md), so no async instruction remains and the HAL's small
functions are already copied into their callers. Encodings,
instruction lengths and cycle counts are the simulator's (docs/sim.md
§10): every word the backend emits is decoded again with `avr_decode`
and must give back the instruction that was meant, for the avr25 core
(`avr_avr25`); a mismatch is a compiler bug (an assertion).

## 1. Targets

The backend needs a device (`p->manifest`, docs/manifest.md): from
`--target NAME` or a loaded `hal.devices.NAME`. It generates code for
`Arch.Avr25` parts with at most 8 KiB of flash, where `rjmp`/`rcall`
reach every word (the PC wraps at the end of the flash) and `jmp`/`call`
do not exist, and for `Arch.Avr5` parts with at most 64 KiB, where `lpm`
reaches every byte and a return address is two bytes; there calls and
jumps from part to part are `call` and `jmp` (§6.3) and a vector is two
words (§4). The multiplier of `Avr5` is not used: the multiply helpers
(§6.6) are the same on both. Another architecture or a larger flash is
an error that names the device (`test/avr5/err_huge.mt`). Nothing in the
backend names a part: everything device-specific comes from the
manifest: the vector count and entry size, the SRAM range and its
reserved top bytes, the I/O ranges (which registers `in`/`out` and
`sbi`/`cbi` reach; registers above them, extended I/O, take `lds`/`sts`),
the clock (delay loops, §6.8), the registers `SPL`/`SPH`/`SREG` (fixed
data addresses `0x5D`, `0x5E`, `0x5F` on every AVRe part), and SYSTEM's
watchdog and reset-flag registers and their fields (for the trap handler
and `hal.cpu.restart`, §7; docs/manifest.md §14).

**`#[ram]`.** doc.pdf's `#[ram]` places a function in SRAM, "so the
budget is exact even on an XIP part". An AVR core fetches instructions
from flash only, and its cycle counts are exact there already, so on
these parts the attribute has no effect: every image (`mote build`,
`size`, `stack`, `timing`, `sim`) warns once per function that carries
it, at the attribute, and is made as without it
(`test/avr/ram_attr.mt`):

```
warning: #[ram] has no effect on the attiny85: an AVR core executes only from flash, so fn tick stays there (where its cycle counts are exact already)
```

`[target] opt` in `mote.toml` (doc.pdf: `size | speed | debug`; speed is
the default above 1 MB of RAM, so `size` is the default for every AVR
part) selects what unused vectors do and where the table ends (§4), and `debug` turns the middle
end's inlining off (docs/passes.md §9: every call stays a call, as
written); Phase 1 has no other difference between the three.

## 2. The image

Flash, from address 0:

| part | what it is | present |
|---|---|---|
| vector table | one `rjmp` per vector of the manifest, with `opt = "size"` up to the last one bound (§4) | when it has an entry |
| startup | `__init` (§3) | always |
| functions | every IR function, in the order of the IR program (`main` first) | always |
| runtime | the trap handler and its stubs (§7), the arithmetic and delay helpers (§6.6, §6.8) and `__bad_interrupt` (§4), in the order they are first needed | when used |
| flash data | the initial values of `.data`, then every flash static (constants, string literals, `static … in flash`), in the IR's static order | when present |

Data memory, from the start of SRAM (`0x0060`): `.data` (RAM statics with
an initial value, copied from flash by the startup), then `.bss` (RAM
statics without one, and every task slot static: cleared by the
startup). The stack grows down from `RAMEND − reserved` (`0x025D` on the
ATtiny85); the reserved bytes above it belong to the trap handler (§7)
and are never written otherwise. A program with no trap handler and no
reader of the boot record (§7) keeps nothing there: its stack grows down
from `RAMEND` itself, and `mote size` says no bytes are reserved; unless
the image is for micronucleus (`program.micronucleus`, docs/hw.md §4),
which keeps them always, so that the stack never writes the bootloader's
magic word. An image `mote test` builds (`program.test_image`, docs/tools.md
§2.2) keeps two bytes more, always: the **test block**, the verdict at
`RAMEND − DEVICE.reserved` and the selected test below it (`0x025D` and
`0x025C` on the ATtiny85), so its stack grows down from `RAMEND −
reserved − 2`; std.test's built-ins `test_verdict` and `test_case` are an
`sts`/`lds` of them (`avr_image.test_verdict`, `test_case`), and an error
in any other image. The image may not overlap: statics that
do not fit the SRAM (with the stack room of main's frame) or code that
does not fit the flash are errors naming the sizes.

Statics are laid out with `type_layout` (docs/ir.md §3): a static's
initial value (`struct cval`) is written in the layout's bytes,
little-endian, integers with a byte order in theirs; `Atomic<T>` has the
layout of `T`. A static in `eeprom` or `mapped` memory, or one whose
initial value holds a reference, is an error (§10).

**Addresses.** A RAM address is a data address; a flash address is a
byte address (what `lpm` takes in `Z`). A reference is its address, two
bytes; a slice `&[T]` and a `Str` are four bytes: the address in bytes
0–1, the length (`usize`) in bytes 2–3.

## 3. Startup

```
__init:  eor  r1, r1                      ; r1 is zero from here on
         [in r24, MCUSR ; out MCUSR, r1   ; with a reader of the boot record (§7):
          ldi r25, 0x18 ; out WDTCR, r25  ; MCUSR read, the watchdog stopped,
          out WDTCR, r1 ; …]              ; the reserved word made the boot record
         [out MCUSR, r1                   ; else with a trap handler (§7):
          ldi r24, 0x18 ; out WDTCR, r24  ; clear WDRF and stop the watchdog
          out WDTCR, r1]                  ; the trap reset left running
         [ldi r28, lo8(SP0) ; ldi r29, hi8(SP0)]  ; when the stack is used or main has a frame
         [out SPH, r29 ; out SPL, r28]    ; when the stack is used; SPH first (docs/sim.md §9.5)
         [copy .data from flash]          ; only when .data is not empty
         [clear .bss]                     ; only when .bss is not empty: sts, st X+ or a loop
         [sei]                            ; only when the program binds a vector
         ; fn main() -> never: nothing, main follows and the startup falls into it
         ; any other main: rcall main ; cli ; 1: break ; rjmp 1b
```

`SP0` is the stack top less `F` (the stack top is `RAMEND − reserved`,
or `RAMEND` when nothing keeps the reserved bytes, §2), where `F` is the
size of main's frame:
main's frame is placed at the top of the stack by the startup, so `Y`
(`r29:r28`) is main's frame pointer without a prologue, and main never
needs one (§5). The startup pays only for what the program uses
(doc.pdf: "pay for what you use, bytes included"): `SP` is set only when
something uses the stack — an `rcall` or a `push` anywhere in the image,
a bound vector (an interrupt pushes the PC), or a main that returns;
`Y` is loaded only then or when main has a frame. And `SP` keeps its
reset value, `RAMEND` on these parts, when that is `SP0` (no reserved
bytes kept, no frame of main). Behind a bootloader SP is not its reset
value (micronucleus jumps to the startup with SP at 0x0258, docs/hw.md
§3; the Uno's optiboot, the "arduino" programmer, with SP at RAMEND − 2,
docs/hw.md §9), so SP is set whenever the stack is used (`program.
bootloader`, set by the driver from the programmer; micronucleus also
keeps the reserved bytes always); its high byte is RAMEND's after both,
so the startup writes only `SPL` when SP0's high byte is RAMEND's (`ldi
r28, lo8(SP0) ; out SPL, r28`; `test/avr5/isr_arduino.mt`). A program that sets neither (blink: two
bit writes and a counted loop; uart, whose calls start below `RAMEND`)
starts with `eor r1, r1` and falls into main. This decision and `mote
stack`'s bound agree: `SP` is set exactly when the bound is larger than
main's own frame and `SP0` is not `RAMEND` (docs/stack.md §3; the build
asserts it). The copy loop runs `lpm r0, Z+ ; st X+, r0` until `X`
reaches the end of `.data`; `.bss` (which follows `.data`, so `X` carries
on) is cleared by the smallest of three: `sts a, r1` per byte (4 bytes
each), `st X+, r1` per byte (2 each, plus 4 to load `X` when there is no
`.data`), or the loop `st X+, r1` until the end of `.bss` (6, plus the 4
of `X`), the first on a tie (doc.pdf's Tier 0 example clears its one
byte with one `sts`). A loop over fewer than 256 bytes compares `X`'s
low byte only. A RAM static whose initial value is all zeros goes to
`.bss`, so it costs no flash.

Interrupts: Mote has no construct for the global interrupt flag (doc.pdf
has none; an `#[isr]` is meant to run when its peripheral raises it). So
the startup of a program that binds a vector sets `I` (`sei`) before
main, and a source fires as soon as the program enables it (`TIMSK.toie0
= 1`); a program without `#[isr]` runs with interrupts off. The atomic
intrinsics restore `SREG` as they found it (§6.5). For `async fn main`
the startup sets no `I`: the micro executor sets it itself, before its
first poll and in `sei ; sleep` (docs/exec.md §3).

**A returning `main`.** doc.pdf, "Examples": "main() -> u8 is the host
form of main() -> never; a part that cannot exit treats a returning main
as a compile error". So an image for the part — `mote build`, plain
`mote size`, `mote stack`, `mote timing` with a device — refuses a `fn
main` whose type is not `never`, at its name:

```
error: fn main returns u8, but the attiny85 cannot exit: a returning main is a compile error on a part; declare it 'fn main() -> never' and end it with a loop (an image for the simulator, mote sim or --sim, may return)
```

and an `async fn main` that gives a value (`async fn main()`, which
gives `()`, is doc.pdf's "set up, spawn, hand over": the executor runs
on, so it is no returning main). The simulator can exit, so an image
built for it may let `main` return: `mote sim PROG.mt` builds that way,
and `--sim` asks `build`, `size`, `stack` and `timing` for the same
image (the golden cases that test the backend on a returning `main`,
`test/fuzz_bytes.sh`). The image is the same byte for byte; only the
check differs. Such a `main` (`fn main()`, `fn main() -> u8`: the value
is dropped) ends the program: interrupts off and a `break` in a loop. The
simulator stops at the `break` (docs/sim.md §3). The check is
`driver.c`, `returning_main`; `test/avr/err_main_returns.mt` and
`err_main_returns8.mt` are its cases, `test/avr/main_returns.run.sim` the
simulator's side.

Programs without `fn main` cannot be built (library mode, docs/passes.md
§2, is for `mote ir`). For `async fn main` the function the reset starts
is the micro executor's `exec.micro.run` (`IRF_START`, docs/exec.md §1),
built as a `fn main() -> never` is; without it (no device, no standard
library) the build is an error.

## 4. Vectors

Vector 0 is `rjmp __init`. Vector `k` of the manifest's `VECTORS` is
`rjmp` to the `#[isr]` function bound to it (`ir_program.vectors`), and
an unused vector is `rjmp 0` (the reset vector) with `opt = "size"`, or
`rjmp __bad_interrupt` with `speed` and `debug`: a one-instruction
handler, `reti` (doc.pdf: "unused vectors point at a one-instruction
default handler, or at reset on parts where every byte counts").

**Interrupt enables.** The core jumps to vector `k` only when its
interrupt is enabled: one field of a peripheral register, which the
manifest's `ENABLES` names for every vector but the reset
(docs/manifest.md §12), and `I`. Every store of the program (after
`inline`, in blocks a path from the entry reaches: a `cbr` on a
constant takes one way) to a register holding the enable of a vector the
program does not bind is checked:

- a field write that may set that field (an immediate with its bits, or
  a value computed at run time), and a whole-register write of a
  constant whose bits include it, are errors at the store, naming the
  vector (`test/avr/err_enable.mt`); `sbi` is a field write. On any
  table such an interrupt would run into an unused vector: the reset
  with `size`, a `reti` that does not clear its cause with `speed` and
  `debug`;

  ```
  error: this write may enable the TIMER0_OVF interrupt (TIMSK.toie0), but the program binds no #[isr(TIMER0_OVF)], so it would run into vector 5, which has no handler; bind one with #[isr(TIMER0_OVF)] fn …, or leave TIMSK.toie0 0
  ```

- a whole-register write of a value computed at run time cannot be
  decided: it is no error, but the program keeps the full table
  (`test/avr/vec_full.mt`), and `mote size -v` says why (`avr: vector
  table: all 15 vectors, unused ones at reset: fn main writes TIMSK with a
  value computed at run time, which may enable TIMER1_COMPA`).

Clearing an enable, or setting that of a bound vector, is no concern.
The runtime's own writes set no enable: the trap handler and the boot
record write `WDTCR` with `WDCE`/`WDE` (reset mode), never `WDIE`.
Stores through a computed address cannot reach a register (registers
are names, not values).

**Where the table ends.** doc.pdf: "The vector table is emitted by the
compiler. Unused vectors point at a one-instruction default handler, or
at reset on parts where every byte counts." With `speed` and `debug`
the table has every vector, the unused ones at `__bad_interrupt`. With
`opt = "size"` (every byte counts) the unused ones point at reset, and
the table ends at the last vector the program binds when the check above
proves that no unbound vector's interrupt can be enabled: then the
entries after it are provably never jumped to, so leaving them out
changes nothing doc.pdf's rule describes (doc.pdf also drops "every
function, static and vector not reachable from main, an isr …"). The
startup follows right after the last entry; a program that binds no
vector has no table at all, its startup at address 0, where the reset
starts the core (blink: 26 bytes). An entry is one `rjmp` on an `Avr25`
part and one `jmp` (two words) on an `Avr5` part, where vector `k` is at
byte `4k` — unless the image is for a
micronucleus bootloader (`program.micronucleus`, set by the driver from
the programmer, docs/flash.md §2): micronucleus 1.x moves the `rjmp`s of
words 0 and 2 below itself and puts jumps to itself there (docs/hw.md
§2), so the table keeps vectors 0 to 2, unused ones `rjmp 0` (blink on
the Digispark: 32 bytes, three `rjmp`s then the startup). Otherwise (a write the check cannot
decide, or a manifest without `ENABLES`) the table is complete, unused
entries `rjmp 0`. `mote size -v` reports which case holds (`avr: vector
table: …`). `test/exec/tier0/tier0.mt` (three entries, `PCINT0` the
last), `test/avr/blink/` (none) and `test/avr/vec_full.mt` (all 15) show
the three cases; the simulator corpus runs every program on its table
(`test/sim_corpus.sh`).

## 5. Calls, registers and frames

The calling convention is AVR-GCC's (so that `extern "C"` can use it in
Phase 2):

- `r1` is zero at every call and return; `r0` is a temporary.
- Call-used: `r18`–`r27`, `r30`, `r31` (and `r0`). Call-saved: `r2`–`r17`,
  `r28`, `r29`.
- Arguments, in order, each in the registers below the previous one,
  starting at `r26`: an argument of `n` bytes takes `n` rounded up to
  even registers, its low byte lowest (`u8` → `r24`, `u16` → `r25:r24`,
  `u32` → `r25..r22`, `u64` → `r25..r18`; the next argument below). An
  aggregate argument (a struct, tuple, array, enum, `Option`, `Result`:
  `byval` in the IR) passes its bytes by value by the same rule, whatever
  its size: a 3-byte struct after a `u8` takes `r23..r20` (low byte in
  `r20`), a 9-byte one `r23..r14`. Sizes are Mote's layout
  (`type_layout`, which aligns a field to its type), so a struct with a
  `u32` and a `u8` is 8 bytes where avr-gcc, which aligns nothing on
  AVR, would make it 5; for the same bytes the registers are avr-gcc's.
  The result address of a function whose aggregate result has more than
  8 bytes (`sret`) is its hidden first argument (`r25:r24`).
- **Stack arguments.** The first argument that would go below `r8`, and
  every argument after it (avr-gcc's rule: once one does not fit, the
  registers are done), is passed on the stack: the caller pushes them
  last byte first, before it moves the register arguments, so the first
  stack argument's low byte lies right above the return address, each
  argument packed after the previous one (no padding); after the call
  the caller pops them (`pop r0` for up to six bytes, else `SP` moved
  through `Z`). The callee finds them at its entry `SP + 3`: it reads
  them through `X`, from `Y + F + P + 3` (`P` the bytes its prologue
  pushed), so a function with stack parameters always has `Y` (its
  prologue pushes `Y` even with no frame). The call's record keeps the
  bytes pushed (§8). This is what avr-gcc does (checked against avr-gcc
  14: `test/avr/calls/stack_args.mt`), so `extern "C"` calls work the
  same way in Phase 2.
- A scalar result is in `r24` (1 byte), `r25:r24` (2), `r25..r22` (3–4),
  `r25..r18` (5–8), its low byte lowest. An aggregate result of 1 to 8
  bytes comes back the same way (a 3-byte struct in `r24..r22`, low byte
  in `r22`), and its `sret` address is not passed; a larger one is
  written through `sret`. doc.pdf: "On Tier 0, Result<(), E> with a
  one-byte E compiles to a single register": its layout is two bytes, the
  tag and `E` (Phase 1's layout has no niche for `Result`), so it comes
  back in the pair `r25:r24`, and the caller's `is_err()` is a compare of
  `r24` (`test/avr/calls/aggr_abi.mt`, `ok3`).
- An argument for a parameter the callee never reads is not set up.

These are avr-gcc's rules, checked against avr-gcc 14 -Os for results
and arguments of 1, 2, 3, 4, 5, 8 and 9 bytes (`test/avr/calls/
aggr_abi.mt` and its run). The IR passes both kinds of aggregate by
address (docs/ir.md §2), so the backend makes the convention explicit
on its own copy of each function before register allocation
(`agg_regs`):

- **At a call.** A call of a function whose result comes back in
  registers gets that result as its value, and stores it to the IR's
  in-place destination after the call; an aggregate argument in registers
  is loaded whole from the IR's copy before the call (the load lands in
  the argument registers). An aggregate argument on the stack is pushed
  from its bytes in memory, last byte first (`ld r0, -Z ; push r0`).
- **In the callee.** A parameter passed in registers arrives as a value
  of its bytes, and a result in registers leaves as one. When the
  function reaches its bytes only through `field`/`payload` addresses
  with constant offsets, by scalar `load`/`store`, `get_tag`/`set_tag`,
  `memcpy` and calls that take or give the whole aggregate, it stays in
  those registers (**promoted**: a load is a move of the bytes at its
  offset, a store a move into them); otherwise it gets a slot of its own
  in the frame, which the entry fills (a parameter) or `ret` reads (the
  result). A parameter on the stack stays where the caller pushed it,
  and its register holds the address (`Y + F + P + 3 + offset`).
- **Slots.** A slot of at most 8 bytes whose address is used only in
  those ways is promoted too, so `let r = f()` followed by `r.is_err()`
  keeps `r` in registers. A promoted aggregate is written in pieces;
  where no path may have written it yet, the first piece is its
  definition (the other bytes are undefined), so it is not live before.

So `fn f(x: u8) -> Result<(), E>` (with `opt = "debug"`) is `cpi r24, 3
; brne 1f ; ldi r24, 1 ; ldi r25, 1 ; ret ; 1: mov r24, r1 ; ret`, and
its caller tests `r24` without a frame, as avr-gcc's code for the same C.
The backend's own instructions on the copy (`X_EXTRACT`, `X_INSERT`:
bytes of a register run) never reach the IR's dumps or verifier.

**Register allocation** (`src/avr_ra.c`) is a linear scan over the 32
registers:

1. Liveness: a backward dataflow over the blocks (bit sets per block,
   iterated to a fixed point). Every virtual register's live range is the
   hull of the positions where it is used, defined, or live at a block's
   start or end (instructions are numbered in block order from 1; the
   parameters are defined at 0; an instruction's uses and its definition
   share its position, so a result never takes the registers of an
   operand that dies there). A backward walk through each block with a
   **call-like** instruction (a `call`, and the instructions that call a
   helper, §6.6) marks every register live after it, other than its
   result, as live across a call.
   **Two-address results**: the result of `copy`, `add`, `sub`, `and`,
   `or`, `xor`, `not`, `neg`, a shift, a `load`, a `field`/`payload` or a
   `cast` that keeps the byte order may take the registers of an operand
   of its size that dies at that instruction (the code generator computes
   these byte by byte, low first, reading each operand byte before it
   writes the result byte; the other operand of a binary operation must
   not be the same register): the dying operand's registers pass to the
   result, and `x = x + 1` is one `subi` in place. A call's result may
   take the registers of any operand that dies at the call (the arguments
   are moved before the call, the result arrives after it), unless
   another range starts at the same position (a value live into the
   block, which must not take them).
2. The allocatable registers are `r2`–`r25`. `r0`, `r1`, `X`
   (`r27:r26`) and `Z` (`r31:r30`) are the code generator's scratch, and
   `Y` (`r29:r28`) is the frame pointer. A value of `n` bytes takes `n`
   consecutive registers; values of two bytes or more start at an even
   register (the pairs are units, for `movw` and `adiw`).
3. Ranges are allocated in order of their start. A value live across a
   call-like instruction gets registers that instruction leaves alone and
   that no call of the function uses for its arguments: for a call or an
   arithmetic helper the call-saved ones (`r2`–`r17`); for the soft
   UART's transmitter, which changes only `r0`, `r18`, `r19`, `r24`, `X`
   (and `r20`, `Z` at slow bauds), also `r20`–`r23` (`avr_clobbers`,
   §6.9), so a function that sends byte after byte needs no frame. Any
   other value prefers
   call-used ones (`r18`–`r25`; one-byte values the upper ones, where
   `ldi`, `cpi`, `subi`, `andi` and `ori` work), then call-saved. A
   parameter, the result of a call and a returned value prefer the
   registers the convention puts them in. A range that finds no
   registers is **spilled**: it lives in the frame, at `Y+q`, in the
   first gap of the spill area; a spilled range's bytes are reused once
   it has ended.

**Frames.** A function's frame holds its spills (first, so `ldd`/`std`
reach them: at most 63 bytes, `AVR_MAX_SPILL`) and then its slots, at
`Y+1 … Y+F`. A function has a prologue only when it needs one: when it
has a frame, uses call-saved registers, or is an ISR; then the prologue
pushes the call-saved registers it uses (and `Y` with a frame) and moves
`SP` down by `F` (`in r28, SPL ; in r29, SPH ; sbiw r28, F ; in r0, SREG
; cli ; out SPH, r29 ; out SREG, r0 ; out SPL, r28`), and each `ret`
undoes it. A leaf function without a frame or call-saved registers has
neither prologue nor epilogue. `main` never has one (§3): it does not
return to anything that needs registers back, and its frame is placed by
the startup.

An **ISR** (`isr_enter` … `isr_exit`) saves what its body uses and
nothing more: every register its body writes (`r0` among them) and, when
it calls anything, every call-used register; `SREG` when an instruction
of the body changes a flag (or it calls, or has a frame), carried to the
stack by the first register it saves anyway (else `r0`); and `r1`,
cleared after `SREG` is saved, when the body reads `r1` as zero (an
interrupt can land in a copy loop that uses `r1`). Then its frame as
above. `isr_exit` restores them in reverse order and ends with `reti`.
doc.pdf's `changed.store(true)` is `push r26 ; ldi r26, 1 ; sts ; pop
r26 ; reti`, 11 cycles; `ticks.add(1)` on an `Atomic<u16>` 24
(test/exec/budgets.mt).

## 6. Instruction selection

Every IR instruction of docs/ir.md §2 that can follow stage `inline` is
generated, with the exceptions of §10. Values are processed byte by
byte, low byte first, so every width (1, 2, 4 and 8 bytes) goes through
the same code: an operand byte is a register, a spilled byte loaded with
`ldd` into a scratch register, or an immediate byte (`r1` when it is 0,
else `ldi` into an upper scratch register). Carries flow through
`adc`/`sbc`/`cpc`, which nothing in between disturbs (`mov`, `ldd`,
`ldi` leave the flags alone).

### 6.1 Arithmetic and comparisons

- `add`/`sub`/`and`/`or`/`xor`: `add`/`adc`, `sub`/`sbc`, `and`, `or`,
  `eor`, byte by byte; with an immediate operand and the result in an
  upper register `subi`/`sbci`, `andi`, `ori` in place (after a copy of
  the operand when the result has other registers that do not overlap
  it), and `adiw`/`sbiw` for a pair that has them and an amount up to 63;
  a one-byte add or subtract of 1 is `inc`/`dec` in any register. Two
  `ori` (or two `andi`) in a row on one register are one, with the
  immediates or-ed (and-ed): the flags are the second one's either way
  (`MCUCR & 0xC7 | mode << 3 | 0x20` with a constant mode is `in ; andi ;
  ori ; out`). Not when the first is the instruction a skip skips.
- `neg`: `0 − a` byte by byte; `not`: `com` (`bool`: `eor` with 1).
- `shl`/`shr` by an immediate: whole bytes are moved, the rest is
  `lsl`/`rol` (`lsr`/`ror`, `asr`/`ror` for a signed `shr`) per bit; by
  a register: a loop counted in `r0` (the amount is below the width:
  `check_shift` or the range analysis made sure, so its record says *at
  most* `8n − 1` trips, §8).
- `cast`: truncation takes the low bytes; widening fills with 0 or the
  sign (`lsl` of the top byte into the carry, `sbc r, r`); the byte-order
  types (`u16be` …) are their bytes reversed; `bool` to an integer
  widens. A cast between two references, or between a reference and
  `usize` (docs/ir.md §2: byte images and relative links, docs/bytes.md),
  is a move of the two address bytes, nothing at all when it can take the
  operand's registers. The null niche of `Option<&T>` (`get_tag`,
  `set_tag`) is the pointer's two bytes, or the one byte of a `u8` link
  (docs/bytes.md §5). A `varint` is a 4-byte unsigned integer, a
  `q<I,F>` the signed integer of I + F bits: the backend has no code of
  its own for either.
- Comparisons (`eq … ge`): `cp`/`cpc` (`cpi` for a one-byte immediate in
  an upper register), then a branch chosen by signedness: `breq`/`brne`,
  `brlo`/`brsh` unsigned, `brlt`/`brge` signed; `gt`/`le` swap the
  operands. A comparison read only by the `cbr` that follows it branches
  directly; otherwise it materialises the `bool` (`ldi 1`, a skipping
  branch, `ldi 0`).
- **Bit tests.** A `cbr` on `eq`/`ne (and x, 1 << b), 0` (the comparison
  right before the `cbr`, each value read only once, all in one block,
  `x` unchanged in between) tests one bit with a skip instruction:
  `x` may be `shr y, k` of an unsigned `y` (bit `b + k` of `y`), and when
  it is `load.io R` of a register `sbic` reaches, with nothing that has an
  effect between the load and the `cbr`, the load moves to the test:
  `sbic`/`sbis R, b` (the pin test `btn.is_low()` is two instructions);
  otherwise `sbrc`/`sbrs` on the register holding that byte. The skip
  is followed by `rjmp` to the successor taken when the bit is not the
  skipped value, and an `rjmp` to the other successor unless it follows.
  The instructions folded into the test emit nothing. The comparison may
  also be with the mask itself (`eq (and x, m), m`: `R.f == 1`). A skip
  over an `rjmp` over one one-word instruction is the opposite skip over
  that instruction (`sbrc r, b ; rjmp 1f ; ori r24, 16 ; 1:` is `sbrs r,
  b ; ori r24, 16`).
- `eq`/`ne x, 0` on a byte that the instruction just before computed
  with a flag-setting operation on it (`dec`, `subi`, `and`, …) uses its
  `Z` flag: no `cpi`; so does `eq`/`ne x, 0` on a value of several bytes
  that the instructions just before computed by a subtraction, low byte
  first (`subi`/`sub`, then `sbci`/`sbc` per byte: each keeps `Z` only
  while its byte is 0 too): no `cpi ; cpc` (a two-byte count, `left -%=
  1; if left == 0`). A one-byte comparison with an immediate that is the
  first instruction of a block whose only predecessor ended in a branch on
  the same comparison (same register, same immediate) reuses its flags:
  no `cpi` (a tag dispatch `tag <= 1`, then `tag == 2`). `cpi r, 0 ; breq
  1f ; X ; 1:` with `X` one one-word instruction is `cpse r, r1 ; X`.
- `ovf_add`/`ovf_sub`: the carry (unsigned) or overflow flag (signed) of
  the operation as a `bool`; `ovf_mul`: from the multiply helper.

### 6.2 Memory

- `addr $s`: `Y + q`; `global @s`: the static's address (`ldi` pairs,
  resolved when the image is laid out); `field`, `payload`: the base plus
  the offset from `type_fields`/`type_variant`; `elem`: the base (after
  the length prefix of a `[T; ..N]`, the address half of a slice) plus
  the index times the element size, the multiplication unrolled as
  shifts and adds of the constant; an `elem` whose result is read only
  by the `load` right after it (and whose element size is a power of
  two) computes the address in `Z`, where the load reads it, and an index
  that a `cast` of a byte just made (read only there) is that byte with
  `r1` as its high byte, the cast emitting nothing (`for x in DATA` is
  `movw r30, base ; add r30, i ; adc r31, r1 ; lpm`); `mkslice`: the address of element
  `lo` and the length `hi − lo`; `len`: the slice's length half, or the
  prefix of a `[T; ..N]` (1 byte when `N` ≤ 255, else 2); `set_len`
  stores it.
- `load`/`store` through a reference: the address in `Z`, then
  `ld`/`ldd`/`st`/`std` (ram), `lpm r, Z+` (flash). A `field p, k` read
  only as the address of RAM loads and stores of scalars within `ldd`'s
  reach (`k` + size ≤ 64), with `p` written once (and not by `global`,
  which lds/sts reach), emits nothing: those accesses go through `p` with
  displacement `k` (`ldd r, Z+k`); the rewrite is made on a copy of the
  function's blocks. A RAM load or store right after another one through
  the same register finds the address in `Z` already. An `elem` of a
  fixed array with a constant index is its base plus a constant (in place
  when the base dies there), and of a static's address an absolute
  address (lds/sts). A store of an immediate with one bit set to a
  register `sbi` reaches whose every field is `w1t` or `w1c` is `sbi`:
  `PINB = 1 << b` toggles the pin in one instruction. Through a constant
  register address (`io`): `in`/`out` when the manifest says they reach
  it, else `lds`/`sts`; a 16-bit register is read low byte first and
  written high byte first (the datasheets' TEMP rule).
- `memcpy`: the source in `Z`, the destination in `X`; up to 4 bytes
  unrolled, longer copies a loop `ld r1, Z+ ; st X+, r1` (`lpm` from
  flash) counted in `r0`, in chunks of 255, then `eor r1, r1`. `fill`:
  the same loop storing the element's bytes.
- `get_tag`/`set_tag`: the tag at offset 0 with the size `type_variant`
  gives; `Option<&T>` has no tag: `None` is the null reference, so
  `get_tag` tests the reference and `set_tag None` stores 0.
- `field_rmw`: a one-bit field of a register `sbi`/`cbi` reach, with an
  immediate value, is `sbi`/`cbi` (docs/manifest.md §8: on these parts
  they touch only that bit, so a `w1c` flag beside it is not cleared);
  otherwise `(v << shift) & mask` is computed, and when `keep` is not 0
  the register is read, masked with `keep`, merged and written; when it
  is 0 the value is written without a read. Reserved bits read as 0, so
  when every bit is kept, written or reserved, the read is masked with
  the field's complement only, and not at all when an immediate sets
  every bit of the field (`TIMSK.toie0 = 1` is `in ; ori ; out`).
- **Reset values.** Main's entry block (when no branch comes back to
  it) is the first code after the startup and runs once, so a port's
  `DDRx` and `PORTx` (registers whose value at reset is 0 on every AVR
  part, and which only the program changes) hold 0 there until main
  writes them, unless a function other than main writes them (an ISR
  could run once main has enabled one). From the block's first
  instruction, while each is a write of an I/O register at a constant
  address, the backend follows those two kinds of register: a write with
  constant bits (`field_rmw` with an immediate, `store.io` of one) that
  changes no bit emits nothing, and a write of a value computed at run
  time makes its bits unknown. The first instruction of any other kind
  ends the walk. `gpio.pin(PB0).output()` in main's first line is `sbi
  DDRB, 0` alone, without the `cbi PORTB, 0` that drives the pin low
  (doc.pdf's blink, `test/avr/blink/blink.mt`). docs/exec.md §3 makes the
  same argument for the executor's set-up, which writes whole.
- `fill` of an aggregate element: its value is the element's address;
  each element is a copy of its bytes (`ld r0, Z+ ; st X+, r0`), the
  elements counted in `r1`.

### 6.3 Calls

On a part with more than 8 KiB of flash the PC does not wrap and
`rjmp`/`rcall` reach 4 KiB either way, so every call and jump from one
part of the image to another (a function, a helper, a trap stub, the
vector table's entries, `__reboot`'s jump to 0) is `call`/`jmp` (two
words, 4 and 3 cycles) — always, not only out of reach: one form whatever
the layout, so the trap handler knows the length of the call it returns
from (§7). Jumps inside a part stay `rjmp` and branches; a part larger
than `rjmp`'s 4 KiB is an error at the jump. `mote stack` and `mote
timing` follow `call` and `jmp` as `rcall` and `rjmp` (docs/stack.md §2).

Arguments are moved into their registers as one parallel move (cycles
broken through `r0`), then `rcall`, then the result is moved out of
`r24…`. The parameters arrive the same way, moved into their allocated
registers at entry.

### 6.4 Checks

Each remaining check becomes the comparison that decides it, a branch
over one instruction when it passes, and `rcall __trap_R`, where `R` is
the check's reason. The return address the `rcall` pushes is how the
handler finds the faulting address (§7). `trap R` is the `rcall` alone;
`trap unreachable` after a call of a `-> never` function emits nothing
(the call does not return).

A `check_add a, k` (or `check_sub`) with an immediate `k` right before
the `add a, k` (`sub`) it guards is decided by the operation's own
flags: the operation is emitted first, then the branch over the
`rcall`. Its last flag-setting instruction covers the whole width: after
`add`/`adc` (`sub`/`sbc`, `adiw`/`sbiw`) the carry is the unsigned
overflow; after `subi`/`sbci` of the negated immediate, which is how an
add of a constant is made, a carry means no overflow, so the check
traps on carry clear; the signed check reads `V` either way (and `inc`
or `dec` for a signed ±1), except for a negated `MIN`, whose overflow
differs. `x = x + 50` on a `u8` in an upper register is `subi r24, 0xCE
; brcs 1f ; rcall __trap_overflow ; 1:`, three instructions. The
destination may hold the sum before the trap: the trap resets the part.
Any other shape (an unsigned add of 1, which is `inc` and leaves the
carry alone) is undone and checked as above.

| check | traps when |
|---|---|
| `check_add`/`check_sub` | the carry (unsigned) or the overflow flag (signed) of the operation |
| `check_mul` | the multiply helper's overflow flag (`T`) |
| `check_div` | the divisor is 0, or (signed) `a = MIN` and `b = −1` |
| `check_neg` | `a = MIN` |
| `check_shift` | `n ≥ width` (unsigned) |
| `check_lt` / `check_le` | not `i < n` / not `a ≤ b` (unsigned) |

### 6.5 Interrupts and atomics

`isr_enter`/`isr_exit` are the ISR prologue and epilogue (§5).
`atomic_load`/`atomic_store` of one byte are a plain `ld`/`st` (one byte
is never torn); wider ones, and `atomic_add`/`atomic_sub`/`atomic_swap`
of any width, run between `in r27, SREG ; cli` and `out SREG, r27`, so
the interrupt flag is restored as it was — except in an ISR, where
interrupts are off already (AVR has one interrupt level) and the guard
is left out. An atomic on a static is addressed with `lds`/`sts`.
`cli`, `sei` and `cpu_sleep` (with `sei` first when asked: `sei ; sleep`)
are the instructions; `boot` reads the reserved word (§7).

### 6.6 Helpers

The ATtiny85 has no multiplier and no divider. `mul`, `div`, `rem`,
`check_mul`, `ovf_mul` and the `unit` intrinsic call small routines that
are emitted once each and only when used; they are counted in the size
table under their names. Each takes its operands as a two-argument
function of §5 would (`a` first) and returns as one; for 8-byte operands
`b` is in `r17..r10` and the routine saves the call-saved registers it
changes, so to the allocator a helper call is a call.

| helper | does |
|---|---|
| `__mulN` | the low `N` bytes of `a × b` (shift and add, until `b` is 0: at most `8N` passes), and the unsigned overflow in `T` |
| `__smulN` | the same for signed operands: the product of the magnitudes, the sign, and the signed overflow in `T` |
| `__udivN`, `__uremN` | quotient, remainder (restoring division) |
| `__divN`, `__remN` | signed: quotient towards zero, remainder with the sign of `a` |

`N` is the width in bytes (1, 2, 4, 8). A multiplication or unsigned
division by a power of two is a shift instead, unsigned `rem` by one an
`and`. `unit.U(x)` is `x` widened to the unit's representation times
the unit's scale (`__mulN`).

### 6.7 Built-ins on values

`fits.U(x)`: two comparisons with `U`'s bounds (or none where `x`'s type
fits `U`). `as_str(s)`: the slice's four bytes.

### 6.8 `spin`: delays

`d.spin()` on a `Duration` (docs/ir.md §4) busy-waits. With an
immediate operand (the usual case: `hal.timer.delay(500.ms())` has one
call site, so pass_mconst folds the constant into the callee, docs/
passes.md §4) it is a counted loop whose count is a comptime constant
from the clock (doc.pdf: "F_CPU and everything derived from it (… delay
loops …) are comptime constants"): `c = ⌈d × clock / 10⁹⌉` cycles,
taken exactly by

| cycles | code |
|---|---|
| `c < 6` | `c` × `nop` (and `rjmp .+0` for two) |
| up to `3 × 256` | `ldi r26, n ; 1: dec r26 ; brne 1b` (3 per pass, 2 for the last) |
| up to `4 × 65536` | `ldi r26/r27 ; 1: sbiw r26, 1 ; brne 1b` (4 per pass) |
| up to `5 × 2²⁴` | a 3-byte counter `subi`/`sbci`/`sbci`/`brne` (5 per pass) |
| up to `6 × 2³²` | a 4-byte counter (6 per pass) |

plus up to five cycles of padding (`nop`, `rjmp .+0`). Longer delays are
an error naming the limit. With a register operand (a duration computed
at run time) it calls `__spin`, which subtracts the nanoseconds of one
10-cycle pass from `d` until it borrows: accurate to one pass plus the
call. Interrupts that run during a delay lengthen it.

### 6.9 `uart_tx`: the soft UART transmitter

`intrinsic uart_tx(mask, byte, baud)` (hal.uart's `write`, docs/fmt.md
§2) sends `byte` on the pin of port B whose bit is set in `mask`: 8N1,
least significant bit first. The baud is always an immediate (the value
argument of `SoftTx<baud>`); the bit time is `c = round(clock / baud)`
cycles of the configured clock, which must be at least 9 and within 2 %
of the baud (`fmt_uart_cycles`; the manifest pass checks the same at
each `soft_tx`, docs/fmt.md §2). The intrinsic is a call of the
transmitter for `c`, `__uart_tx_C`, a helper made on first use (at most
`AVR_MAX_UARTS` = 4 different bit times an image), with its own
convention: the byte in `r24`, the mask in `r25` (a register or an
immediate), which it keeps:

```
__uart_tx_C:
    in   r0, SREG
    push r0                ; the I bit, given back at the end
    cli                    ; no interrupt inside a byte
    in   r18, PORTB        ; r18: PORTB with the pin low
    mov  r19, r18
    or   r19, r25          ; r19: with the pin high
    mov  r0, r25
    com  r0
    and  r18, r0
    out  PORTB, r18        ; the start bit's edge
    ldi  r27, 9            ; 8 data bits and the stop bit (r20 at slow bauds)
    DELAY(C - 5)
1:  mov  r0, r18
    sbrc r24, 0
    mov  r0, r19           ; 3 cycles whichever the bit is
    out  PORTB, r0         ; this bit's edge
    sec
    ror  r24               ; the next bit; ones shift in, the last is the stop bit
    DELAY(C - 9)
    dec  r27
    brne 1b
    pop  r0
    out  SREG, r0
    ret
```

`DELAY(n)` is §6.8's exact loop; its counter is `r26` (`X`, and `Z` past
4 × 65 536 cycles). The bit counter is `r27` when the delays fit `r26`
alone (`C ≤ 775`, every baud from 1300 up at 1 MHz), else `r20`. So the
transmitter changes `r0`, `r18`, `r19`, `r24`, `X` (and `r20`, `Z` when
the bits are that slow) and keeps everything else, `r25` included:
`avr_clobbers` tells the register allocator (§5), and a value live
across it may stay in `r20`–`r23`. `fmt.put_u16` holds the logger's
address and the value there and needs no frame (docs/fmt.md §3).

Each edge is `C` cycles after the one before: from the start bit's
`out`, `ldi` (1), the delay and the 4 cycles to the next `out`; in the
loop, `sec`, `ror` (2), the delay, `dec` (1), the taken `brne` (2) and
the 4. The stop bit lasts at least `C` (the rest of the last pass, `pop`,
`out`, `ret`, and the caller's next call). With the two images of `PORTB`
made with interrupts off, nothing else can change the port during the
byte. The helper is `10 × C + 13` cycles (1053 at 104), exact for `mote
timing` (its loops are counted: 9 passes, and the delays), and uses one
byte of stack beyond its return address; interrupts wait at most that
long. A `uart_tx` whose mask is an immediate with one bit records the pin
and baud in the image (`avr_image.uarts`). `test/fmt/uart.run.sim` and
`test/fmt/mhz16/uart.run.sim` assert every edge at its cycle at 1 MHz
(104) and 16.5 MHz (143).

### 6.10 `run_code`: the cpu engine's routine

`intrinsic run_code(state, routine)` (docs/program.md §17.4) calls the
code of a cpu engine Image, a flash constant aligned to a word (`struct
ir_static.align`, which `avr_link` honours): the state in r24:r25 and the
Image's address in r22:r23, as a call of two pointers; `movw r30, r22 ;
lsr r31 ; ror r30 ; icall`, the routine's status back in r24. It clobbers
what a call does (the routine keeps r2–r17 and Y, and leaves r1 zero).
`mote stack` counts the `icall` as 22 bytes below the frame: its return
address and the 20 the routine may push (docs/stack.md §3); `mote timing`
cannot follow it (the routine's own timing is its contract).


## 7. Traps

All checks share one handler, `__trap`, reached through one stub per
reason in use (`__trap_overflow: ldi r24, CODE ; rjmp __trap`). The
reason codes are `enum ir_trap`'s order plus one:

| code | reason |
|---|---|
| 1 | overflow |
| 2 | div_zero |
| 3 | shift |
| 4 | bounds |
| 5 | unreachable |
| 6 | cancelled |
| 7 | unwrap (`.unwrap()`, `.expect(msg)` on `None`/`Err`, docs/bytes.md §2) |

A failed `assert(c)` (IR reason `assert`, docs/tools.md §2.3) calls
`__trap_unreachable`: the word's three bits hold seven codes (bit 15 is
the boot record's, below), so it shares code 5, and the image's trap
sites tell the two apart. A stale pool link (IR reason `stale`,
docs/bytes.md §5.2) calls `__trap_unwrap` and shares code 7 the same
way: it is the ? form's None where a live link was demanded. A data
stack's limit and an array's `max =` (IR reason `stack`, docs/stacks.md
§7) call `__trap_bounds` and share code 4: they are a length past its
bound. This is the one mapping of IR reasons to codes; the Thumb backend
uses it unchanged (docs/thumb.md §7).

**Trap sites.** The backend records every call of a trap stub with the
IR check or trap it was made for: `avr_image.traps`, each with the byte
address of the `rcall` (or `call`), the IR reason and the source span of
the check, in address order. The word address in the reserved word is
that `rcall`'s, so `mote test` names the line a test trapped at
(docs/tools.md §2.4): on a part above 8 KiB it matches the address
modulo 4096 words.

The handler (doc.pdf: "a shared handler writes a reason code and the
faulting address to a reserved RAM word … and resets through the
watchdog"):

1. `cli`; pops the return address of the check's `rcall` and subtracts
   one (two for a `call`, on a part above 8 KiB, §6.3): the **word
   address of the faulting call**;
2. writes the reserved word, little-endian at `RAMEND − 1`
   (`0x025E`/`0x025F` on the ATtiny85): bits 0–11 the word address (the
   byte address is twice it; 12 bits cover the 4096 words of an 8 KiB
   part, and on a larger part they are the word address modulo 4096),
   bits 12–15 the reason code. The simulator's report shows it in
   each `reset` line (`reserved 0x025e: 23 11` is an overflow at byte
   address `0x0246`);
3. starts the watchdog in reset mode with the shortest timeout through
   the timed sequence (`WDCE|WDE`, then `WDE`; 16 ms) and waits for it
   in a loop; behind micronucleus, where a watchdog reset leaves the part
   resetting every 16 ms, it jumps to `__reboot` instead, which puts the
   I/O registers the program writes back at 0 and jumps into the
   bootloader (docs/hw.md §5). The word does not survive that: the
   bootloader clears it, so behind micronucleus only the `#[trap]` hook
   sees it, and the startup does not stop a watchdog nobody started.

So a program with a trap handler starts by clearing `MCUSR.WDRF` and
stopping the watchdog (§3), which `WDRF` would otherwise keep running;
the reserved word survives the reset (SRAM is not cleared) and tells the
program why it restarted. A part whose manifest has no `WDTCR`/`MCUSR`
stops in the loop instead.

**The hook.** When the program has `#[trap] fn on_trap(t: Trap)`
(docs/exec.md §6), the handler calls it between steps 2 and 3: a `Trap`
is a two-byte struct, passed by value (§5), so the word goes to
`r25:r24` (`movw r24, r30 ; rcall on_trap`). The hook
is `#[checkfree]`, so it cannot trap in turn. `mote stack` follows the
trap stubs' `rjmp` into the handler (a tail transfer runs on the stub's
frame, docs/stack.md §3).

**The boot record.** A program that reads it (`power.wake_cause()`, the
built-in `boot`) starts instead by reading `MCUSR` into `r24`, clearing
it and stopping the watchdog, then: after a watchdog reset (`WDRF`) whose
reserved word holds a trap (a reason in bits 12–14, bit 15 clear), bit 15
is set (the word is this boot's; a later watchdog reset finds bit 15 and
does not report the trap again); after any other reset, the word becomes
`MCUSR`'s flags in the low byte and 0 in the high byte. `boot` is `lds`
of the two bytes.

## 8. Records

The backend's result (`struct avr_image`, avr.h) keeps, besides the
bytes:

- per function (`struct avr_fn`): its name, IR function, kind (function,
  ISR with its vector, helper, runtime part), byte address and size; its
  **frame**: the bytes it pushes (saved registers, `Y`, an ISR's `r0`,
  `r1`, `SREG`), its locals (`F`), and the return address (2; 0 for
  `main` reached by `rjmp`, and for parts that are jumped to); its
  **callees** with the byte address of each `rcall` and the bytes of
  stack arguments the caller pushed for it (`struct avr_call.args`: on
  the stack below the caller's frame during that call); its **blocks**
  (`struct avr_block`: IR block number, byte range); its **loops**
  (`struct avr_loop`: byte range of the body, header block, trip count:
  a constant, or −1 for unknown, and `bound` when the constant is only an
  upper bound) — IR loops whose counter starts at a constant, moves by a
  constant once a pass (its step is in the header block or in the latch,
  which every pass runs, as `i = i + k` or `t = i + k ; i = t`) and is
  compared with a constant in the header: `trips` is how often the
  header's test passes (a step before the test in the header counts from
  the stepped value), so the body runs `trips` times and the test once
  more; and the backend's own loops, which test at the bottom, so their
  body runs `trips` times: the delay, copy, fill and clear loops (counts
  it chose), the division helpers (`8N`), and *at most* the multiply
  helpers' (`8N`) and the shift by a register (`8n − 1`);
- per static (`struct avr_static`): name, space, address and size;
- the totals: flash used, `.data`, `.bss`, the reserved bytes and the
  stack top.

The listing (§11) prints the records with each function: a line `; frame
N: P pushed, L locals (S spilled), R return address` and one line per
loop, `; loop 0x02e0..0x0302 (bb1): 80 trips` (`trips unknown` when it is
not a constant, `at most N trips` for a bound; no `(bbN)` for the
backend's own loops), and `; bbN`
where each IR block starts.

Task 16 reads the sizes, task 17 the frames, callees, blocks and loops:
`mote stack` sums frames along the call graph from `main` and each ISR
(adding at each call the stack arguments its record names, and the two
bytes of the return address), and `mote timing` sums `avr_cycles` over the
instructions of each block, times the trip counts, without re-deriving any
of it. A block's machine code may contain instructions the bit tests
(§6.1) skip over: a skip instruction takes 1, 2 or 3 cycles by what it
skips. `ir_func.size` is set to the function's size in bytes. Functions
that the middle end inlined everywhere (docs/passes.md §9) have no record:
their code is in their callers' blocks, and their loops are their
callers' loops. `__bad_interrupt`'s return address is 2: the interrupt
that reaches it pushes the PC, as for an ISR.

## 9. The write hook's side table (debug builds)

`mote build --debug` writes `PROG.regions` beside `PROG.hex`
(docs/sim.md §9.3), and `mote sim FILE.mt` always uses the table of the
build it makes. The table lists data regions that no store may reach
while the PC is in a range: memory the program has freed or truncated
at that point (docs/roots.md §5, truncation points). Phase 1 covers what
a static table can state, and states nothing it cannot be sure of (the
whole suite runs silently with it, test/sim_corpus.sh):

1. **Below the stack.** For every function at a static stack depth —
   `main`, and every function `main` reaches through calls only, whose
   deepest stack pointer the stack analysis gives (docs/stack.md §3: the
   deepest over every way it is reached, from main and from an interrupt;
   functions on or below a call cycle are left out) — the memory between
   the end of `.bss` and its stack pointer, over the function's own code
   (helpers and trap stubs that main reaches through `rcall` included). The frames of functions that
   returned, and every slot of a callee that went out of scope with its
   frame, lie there. The two bytes an `rcall` (or an interrupt entry)
   stores at the stack pointer are outside the region, and so are the
   stack arguments the function pushes for its calls (as many bytes as
   its largest call pushes, §5); a callee's stack pointer is its caller's
   less those arguments and the return address.
2. **ISRs.** An interrupt arrives at most at main's deepest point (AVR
   has one interrupt level, so ISRs do not nest): an ISR enters with
   `SP` at most two below the lowest stack pointer of §9.1 (its
   arguments included), and it and every function it calls get the
   region below their stack from there, over their code; a function
   reached both from main and from an ISR gets one region, below the
   deeper of the two. When main's call graph has a cycle ISRs get none.
3. **The tail of a `[T; ..N]`** at a static address (a static, or a slot
   of a function's frame at a static depth that every way reaches it at,
   docs/stack.md §3), after a `set_len`, from the
   `set_len` to the next instruction in its block that may change a
   length or write the array whole (a `set_len` of any array, a
   `memcpy`, a `fill`, a call, the end of the block): with a constant
   length (`clear()`, a literal) the elements beyond it,
   `buf[0..8] after set_len`; with a length computed at run time (`pop()`,
   `push()`) a **tail** line (docs/sim.md §9.3), whose start the
   simulator computes from the length in memory when a store happens:
   `buf[len..8] after set_len`.
4. **Slots after their last use.** For each slot of a function at a
   static depth whose address stays in registers (never stored as a
   value: every access goes through a register derived from its `addr` by
   `copy`, `field`, `elem`, `payload`, `mkslice`, or a call that takes
   one and returns a reference; an address written into an aggregate held
   in registers, §5, or passed to a call whose aggregate result comes
   back in registers, counts as stored), the code from which no access to it is
   reachable any more — the rest of the block after its last access when
   no successor reaches one, and every block from which none is reachable
   — as ranges of whole instructions: `buf of main after its last use`
   (a temporary is `a slot`). A callee the slot's address was passed to
   cannot keep it (root inference, docs/roots.md), so a store there is a
   dangling reference.

5. **Data stacks** (docs/stacks.md §7): per stack, a **tail** line over
   the code after the startup (which clears `.bss`), the bytes from the
   stack's top — the u16 at its `@ds.top<k>`, an offset from the start
   of `@ds.region`, element size 1 — to the end of its share: `data
   stack 0 above its top`. A push stores the top before it writes, so
   only a store above a stack's top hits (`test/stacks/hook.run.sim`).

Region names say what was freed. `test/avr/hook.mt` and
`test/avr/hook_kinds.mt` show the tables; their `.run.sim` scripts run
them with deliberately wrong tables, one per kind, and show the hook
firing.
## 10. Not supported by the AVR backend

Each of these is an error at the instruction's span, `… is not supported
by the AVR backend`:

- `eeprom` and `mapped` statics and loads (the simulator models neither);
- a static whose initial value holds a reference or a `Str`;
- a delay longer than `6 × 2³²` cycles;
- a frame whose spills pass `AVR_MAX_SPILL` (63 bytes).

And the program-level errors: no device, a device that is not avr25 or
has more than 8 KiB of flash, no `fn main` (nor the executor of `async fn
main`), a program larger than the flash, statics larger than the SRAM.

## 11. Commands

```
mote build FILE… [--target NAME] [-o OUT.hex] [--debug] [--asm] [--sim]
mote size FILE… [--target NAME] [-v] [--sim]
mote sim FILE.mt [SCRIPT.sim] [sim options]
```

- `mote build` writes the Intel HEX image (`-o`, default the first
  file's name with `.hex` in the current directory; `-o -` writes it to
  stdout), records of 16 bytes, type 00 and a final 01, and then prints
  doc.pdf's one-line bar ("prints flash, static RAM, data-stack regions
  and worst-case stack as a one-line bar"): the first line of `mote
  size` below, on stdout, or on stderr when the image itself goes to
  stdout. The data stacks' region is a static of `.bss` (docs/stacks.md
  §7) and counts in the bar's ram (`test/avr/blink/build.mt`,
  `test/avr/hex.mt`). `--debug` also
  writes the side table of §9 beside it (`OUT.regions`). `--asm` prints
  the listing instead of writing files (unless `-o` is given too): every
  part of §2 under a header `ADDRESS <name>:`, a `; bbN` line where an IR
  block starts, and each instruction exactly as `avr-objdump -d` (and
  `mote sim --disasm`) prints it; flash data as `.byte` lines; with
  `--debug`, the side table after it. The golden tests diff it.
- `mote size` prints the per-function and per-static table, sorted by
  size (largest first, then by name), then the totals:

  ```
  flash 92 of 8192 bytes, ram 1 of 512 bytes, stack 3 bytes from 0x025f
     size  addr    function
       66  0x000e  main
       12  0x0050  on_change
        8  0x0006  __init
        6  0x0000  (vectors)
     size  addr    static
        1  0x0060  @changed (ram .bss)
  ```

  (doc.pdf's Tier 0 example, `test/exec/tier0/tier0.mt`; a program with
  a trap handler or a reader of the boot record says `ram N of 510 bytes
  (+2 reserved)` and its stack starts at `0x025d`, §2). The stack is
  `mote stack`'s worst case, from the stack top down
  (docs/stack.md §3). Statics say where they live: `flash`, `ram .data` (copied from the
  `.data` image, which has a row of its own) or `ram .bss`.

  With `-v` the backend reports on stderr (`avr: …`, after the passes'
  lines): the sizes in bytes of the instances, and each function's
  frame and spills. The monomorphisation budget (docs/passes.md §3) is
  checked here, in bytes.
- `mote size --driver NAME` measures a driver in its examples against
  its `[size]` budget (docs/drivers.md §4). It counts bytes by source:
  every machine instruction keeps the source file of the IR instruction
  it was selected for (`avr_mi.file`; a prologue's and an epilogue's are
  their function's, the vectors', the startup's and the runtime's none),
  so code the middle end copied into a caller still counts for the file
  it came from (`avr_bytes_of_files`, with the flash statics declared
  there). It keeps the position of that IR instruction too
  (`avr_mi.pos`; `pro` marks the prologue): the line table of the ELF
  file (docs/debug.md §4).
- doc.pdf's other `mote size` flags: `--why`, `--checks`, `--tasks` and
  `--traps` (every trap site and `.block()`) report on the IR
  (docs/passes.md §7, docs/async.md §11); `--diff` (against the last
  build) and `--unsafe` (every escape hatch in use) are not in Phase 1;
  `--stacks` prints the data stacks the front end placed (docs/stacks.md
  §6).
- `--sim` (also for `mote stack` and `mote timing`): the image is for
  the simulator, so `fn main` may return (§3); without it a returning
  `main` is an error.
- `mote sim FILE.mt` builds the program (with the side table) and runs
  it as `mote sim PROG.hex` would (docs/sim.md §9); the target defaults
  to `attiny85`, and the image is one for the simulator (`--sim`, §3).
- Every image also gets its record beside it, `OUT.fmt` (docs/fmt.md
  §5: the part, the clock it is built for, the soft UART and the log
  table), when `OUT` ends in `.hex`; `mote sim OUT.hex` runs at that
  clock. And `OUT.elf`, the image as an ELF file with DWARF 5 line
  tables, unless `--strip` (docs/debug.md). `mote flash`
  (docs/flash.md) builds as `mote build` does and writes the same files.

## 12. Limits

| limit | value | what |
|---|---|---|
| `AVR_MAX_SPILL` | 63 | bytes of spills in one frame (`ldd`/`std` reach `Y+63`) |
| `AVR_MAX_UARTS` | 4 | different soft UART bit times in one image (§6.9) |
| `AVR_MAX_FRAME` | 32767 | bytes of one frame |
| `AVR_MAX_MI` | 1 << 20 | machine instructions of one function |
| `AVR_MAX_LIVE_BITS` | 1 << 27 | liveness bits of one function (blocks × registers) |
| `AVR_MAX_REGIONS` | 1024 | side-table regions (the simulator's `SIM_MAX_REGIONS`) |

## 13. Tests

- `test/avr/`: each program `P.mt` is a golden case of its own (`// mote:
  build --target attiny85 --asm`, the listing, or `// mote: size …`, the
  table) and is run by `P.run.sim`, a simulator script whose first line
  is `# mote: sim P.mt` (so its golden is `P.run.expected`), with
  expectations on pins, UART output, memory and resets:
  `first` (`fn main() -> never { loop {} }` for a million cycles),
  `blink/` (doc.pdf's program; the toggles at their exact cycles,
  `blink/size.mt`, the size table that locks the gate's number, and
  `blink/build.mt`, `mote build`'s bar),
  `uart/` (a soft UART, "Hello, world!" decoded at 9600 baud),
  `arith8`, `arith16`, `arith32`, `arith64a`, `arith64b` (every
  operation at every width, against values worked out outside the
  compiler; the programs check themselves and the script reads the count
  of checks and failures), `casts`, `calls/` (with `opt = "debug"`, so
  the calls stay: 18 bytes of arguments in registers and more on the
  stack, sret, byval, recursion, values across calls; `stack_args`, the
  listing of stack arguments on both sides; `aggr_abi`, aggregates by
  value: results and arguments of 1, 2, 3, 4, 5, 8 and 9 bytes, an
  array parameter in a slot, an aggregate on the stack, and doc.pdf's
  `Result<(), E>` in `r25:r24`), `aggr` (fields, elements
  of 1 to 5 bytes, slices, `[T; ..N]`, fills, copies over 255 bytes,
  enums, Option, Result, flash data), `eq_enum` (`==` and `!=` on enums
  with payloads, `Option`, `Result` and tuples, docs/ir.md §2),
  `ram_attr` (the `#[ram]` warning, §1), `err_enable`, `vec_full`,
  `vec_full_v` (the enable check and the full table, §4), `check_fuse` (checked adds and
  subtracts of constants decided by the operation's flags, §6.4, and the
  two shapes that keep the separate check; `traps/add8` and
  `traps/sadd8` trap through them), `misc` (unit conversions at run
  time, a frame over 63 bytes, initialised statics), `io` (sbi/cbi,
  masked writes), `isr` (Timer0's overflow, registers saved), `delay`
  (every delay form, exact to the cycle), `trap` (an overflow, the
  watchdog reset, the reserved word), `hook` (the side table, and the
  hook firing on a wrong one), `hook_kinds` (every kind of region of §9,
  and the hook firing on a wrong table of each: a tail, a slot after its
  last use, an ISR), `bits` (the bit tests of §6.1: debounce with a
  scripted button), `loops` (byte loop counters, the address in `Z`, a
  constant slice), `reach` (what no entry point reaches is not in the
  image), `opt_speed/`, and the errors of §10 (`err_*`, `opt_bad/`).
  `async_main` builds an `async fn main` on the executor. The
  executor, the boot record and the trap hook are tested in `test/exec/`
  (docs/exec.md §9).
- `test/sim_corpus.sh` (run by `test/run.sh`): every program of the
  suite that the IR accepts and that has a `fn main` is built and run
  for 20 ms of simulated time with its side table and `--profile`; any
  backend error, any simulator error, any write-hook hit, a watermark
  over `mote stack`'s bound and a function whose measured cycles differ
  from `mote timing`'s fails (docs/stack.md §6). Programs with `async fn
  main` run on the micro executor (docs/exec.md), with no skip.
- `bench/size.sh` (its own CI job, `size`): five programs (blink, a
  counter on a port, a soft-UART hello, a byte checksum, a debounce loop)
  in Mote (`bench/*.mt`) and C (`bench/c/*.c`, the same behaviour: the
  same pin set-up as the HAL does, the same register writes, the same
  clock and exact delays), flash bytes of both in `bench/sizes.txt`. The
  C column is regenerated only where avr-gcc is installed (`AVR_GCC`),
  else kept from the table. The script fails when blink is over 120 bytes
  (doc.pdf: "Mote compiles a blinking LED to under 120 bytes"), when a
  program is more than 10 % larger than its C equivalent, or when a Mote
  row grows without the table being updated.

- `test/hw/attiny85/` (docs/hw.md §12): the images behind micronucleus:
  vectors 0 to 2, SP set (`accept/isp_behind.run.sim` shows the ISP image
  without it behind the bootloader's model), `__reboot` (`probe/`), and
  `test/ir/restart.mt`, `intrinsic restart`.

## 14. The HAL of Phase 1

doc.pdf's blink uses `hal.gpio` and `hal.timer`, which Phase 1 writes in
Mote, minimal on purpose (docs/exec.md §7 lists task 18's: pin
interrupts, power and `timer.after`):

- `std/hal/gpio`: `pin(p)` claims a pin (`#[claim(p)]`,
  docs/manifest.md §7) and gives an affine `Gpio`; `output()`,
  `input()` and doc.pdf's `input(pullup)` (a `Pull` from the manifest,
  default `Pull.Floating`) configure it into an affine `Output` or
  `Input`; `edge()` waits for a change on the micro executor
  (docs/exec.md §5); `toggle`, `set_high`, `set_low`, `set` and `is_high`,
  `is_low` use it; `release`/`close` hand the `Pin` back (the closers
  cancel glue calls, docs/async.md §7). The registers are the device
  prelude's `PINB`, `DDRB`, `PORTB` (docs/manifest.md §1), so the module
  needs a device; Phase 1 drives port B, the ATtiny85's only port.
- `std/hal/timer`: `delay(d)` is `d.spin()` (§6.8). With one constant
  duration at its calls (blink), pass_mconst folds it into the callee and
  the delay is exact; several durations make it the run-time delay,
  unless pass inline copies `delay` into each call (it is small), where
  each duration is a constant again.

The HAL's functions are small or called once, so pass inline
(docs/passes.md §9) copies them into the program, and a pin that is a
constant there (`gpio.pin(PB0)`) folds into immediates: `output()` is
`cbi PORTB, 0 ; sbi DDRB, 0`, `toggle()` `sbi PINB, 0` (§6.2), `is_low()`
`sbic PINB, b` and an `rjmp` (§6.1). doc.pdf's blink is 26 bytes: no
vector table (it binds none, §4), a 2-byte startup at address 0, and
main, whose `output()` is `sbi DDRB, 0` alone (§6.2).
