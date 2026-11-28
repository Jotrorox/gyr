# C-ABI export and `mote build --lib`

Phase 3, task 55. The spec of `pub extern "C" fn` (an exported
function) wherever its code is (`src/types.c`: what an export may be;
`src/check.c`, `src/ir_lower.c`: an export handed to C; `src/calls.c`:
the boundary of `return … from`; `src/cabi.c`: the names C sees), of
`mote build --lib` (`src/export.c`: the command, its refusals, the
generated header; `src/opt.c`: the roots of a library), of the Thumb
backend's library mode (`src/thumb.c`, `src/thumb_rt.c`,
`src/thumb_out.c`: the image without a startup, the relocations it
records; `src/thumb_lib.c`: the object made of it, docs/thumb.md §18),
of the RV32 backend's (`src/rv32.c`, `src/rv32_rt.c`, `src/rv32_out.c`,
`src/rv32_lib.c`: §7, docs/rv32.md §15) and of the relocatable object and archive writer (`src/elf_obj.c`, its
interface in `src/elf.h`); §10 (Phase 4 task 78) of the AArch64 backend's
library mode for the hosts (`src/a64_lib.c`: a Mach-O `MH_OBJECT` or an
ELF64 `ET_REL`; `export_write_host` in `src/export.c`; `build_host_lib` in
`src/driver.c`), which build.sh's bootstrap uses to link std.fmt.decode
into mote itself (docs/fmt.md §10.3); §11 (Phase 4 task 83) of shared
libraries on those hosts, a `.so` or a `.dylib` (`emit_elf` and
`emit_macho` in `src/a64_out.c` with `is_shared`, the lazy start
`__mote_lib_start` in `src/a64_rt.c`, `src/elf64.c`'s `ET_DYN`).

Tasks 52 and 53 brought C into a Mote image (docs/cabi.md, docs/link.md).
This is the other way round: Mote code in a C program, so that a Mote
driver can be dropped into an existing pico-sdk (or, with the RV32
backend, ESP-IDF) project one module at a time. Mote's own code is
position-independent or at addresses the manifest fixes; an object that
someone else's linker places needs symbols, and relocations for the
words that hold an address of the object's own code or data. That is the
first time Mote emits relocations, and the only kind it emits on Thumb is
`R_ARM_ABS32`.

## 1. `pub extern "C" fn`

```
pub extern "C" fn mote_crc32(data: &[u8]) -> u32 {
    crc.update(0xFFFF_FFFF, data) ^ 0xFFFF_FFFF
}
```

A function written `pub extern "C" fn` with a body is **exported**: it is
Mote code that C may call by its name, with the C calling convention.
Its C symbol is its declared name, verbatim (as an extern function's is,
docs/cabi.md §1), whatever module declares it. The rules:

- **Its signature crosses** (docs/cabi.md §2): every parameter and the
  result has a C representation, each that has none reported where it is
  written (`parameter 'm' of pub extern "C" fn set has type Mode, which
  has no C representation: …`). A slice parameter `&[T]` is two C
  arguments, `const T *data, size_t data_len`. A function-pointer
  parameter is refused, as on a callback (`which Mote cannot call`). It is
  not generic, not async (`an extern function cannot be async`), takes no
  `self` and no defaults.
- **It is `pub`.** An `extern "C" fn` with a body that is not `pub` is an
  error (`extern "C" fn f has a body, so C calls it: write pub extern "C"
  fn f to export it, or drop extern "C" to keep it Mote's`). Inside an
  `extern "C" { }` block a body stays an error (the block declares C's
  functions).
- **It is C-callable**, as a `#[c_callback]` fn is (docs/cabi.md §6): an
  entry point when something hands it to C (`fnaddr`), when a linked C
  object calls it by name, and in a library always (§2); a boundary of
  `return … from` (`'return ... from outer' cannot cross the exported fn
  'f' (…): C called it, and C's frames lie between it and any call of
  'outer'`); it may be passed for a `fn` parameter of an extern function
  like a callback. `#[c_callback]` on it is an error (`pub extern "C" fn
  f is exported: C can call it by name already; drop #[c_callback]`), and
  so is `#[stack_bound]` (it belongs on C's functions).
- **Its name is C's.** Every C-visible name of the program is checked
  once, by `cabi_names` after the call graph's check (in `mote check`
  already): two exports of one name (`two exported functions are named
  'f': C sees one symbol of that name`), an export and a `#[c_callback]`
  fn of one name, an export and an `extern "C"` declaration of one name
  (`'f' is exported here and declared extern "C" at m.mt:3: C sees one
  symbol of that name`), an export named `mote_trap` (`the name
  mote_trap is the library's trap hook (docs/export.md §5)`), and an
  export named as a C keyword (`'double' is a C keyword: the header
  could not declare it`) are errors.

In the IR an export is an ordinary function with the flags `export` and
`c_callback` (IRF_EXPORT | IRF_CCALLBACK): the Thumb backend's calling
convention is the AAPCS's already (docs/thumb.md §5), so the code is the
same as for any function. In an image (`mote build` of a program with
`fn main`) an export behaves as a callback: the C objects of `[c]` may
call it by name (`link_provide`), `mote stack` counts it on top of a C
call's bound (docs/stack.md §12), and an export nothing calls is left
out.

## 2. `mote build --lib`

```
mote build --lib FILE.mt|DIR --target rp2040|rp2350|rv32full|… [-o libNAME.a | -o NAME.o] [--asm]
```

builds the program as a **library**: its entry points are its exports,
of every module, and nothing else (`pass_reach` with `program.lib`, docs/
passes.md §2: no `fn main`, no interrupt handler, no start-up hook). It
writes:

- **the archive** `libNAME.a` (default: in the current directory, NAME
  the input's base name without `.mt`, or the project directory's name;
  `-o PATH.a` names it): a System V/GNU `ar` archive with a symbol table
  (`/`) and one member, `NAME.o` (§3); deterministic: dates, owner and
  group 0, mode 644. With `-o PATH.o` the object alone.
- **the header** beside it: `NAME.h` in the archive's directory (`libcrc.a`
  → `crc.h`, `out/x.o` → `out/x.h`; §4).

and prints what it made, on stdout:

```
libcrc.a: crc.o for the rp2040 (ARMv6-M, soft-float AAPCS)
  .text 276 .rodata 64 .data 4 .bss 4
crc.h: 6 exports
  mote_crc32         fn(&[u8]) -> u32             stack 28 bytes
  mote_crc32_calls   fn() -> u32                  stack 0 bytes
  …
  mote_trap: weak in crc.o, the default resets the part
```

the sections' bytes, each export with its type and its worst-case stack
(`mote stack`'s analysis, docs/stack.md §10, from the export: what a C
caller must leave free; a call of C inside counts the C function's
bound, docs/cabi.md §7, but not the library's exports on top of it: C
calling an export back from inside such a call is beyond the bound, as
the C code's own frames are), each C function the library calls
(`needs host_log (extern "C", undefined in shapes.o)`: an `extern "C"`
function it keeps, undefined in the object, its call stub the local
`__ccall_host_log`), the trap hook when a check remains, and `uses the
FPU, which the C program's startup turns on` when it does. `--asm`
prints the listing of the object's code first (docs/thumb.md §11;
addresses are offsets in `.text`).

**One object.** A Mote program is compiled whole: the exports share
their callees, the runtime's helpers and the statics, and the middle end
has inlined across all of it. So the library is one translation unit,
one object; everything in it but the exports (and the trap hook) is
local, so two libraries made by Mote link into one C program side by
side, each with its own runtime. A driver is dropped in one module at a
time by making one library of each, or one library of several.

**Refusals**, each an error and exit 1, nothing written:

- the part is neither a Thumb nor an RV32 part (`build --lib: the
  attiny85 is an AVR part, and --lib makes ELF objects for a C toolchain
  of a Thumb or RV32 part (rp2040, rp2350, rv32full, …); docs/export.md
  §2`);
- the program exports nothing (`build --lib: the program exports no
  function: mark what C calls pub extern "C" fn`);
- it has `fn main` (`build --lib: the program has fn main; a library's
  entry points are its exported functions, and the C program has the
  main`);
- what the image's startup or vector table would have to do: an
  interrupt handler, a `#[thread]` or `#[trap]` fn (any entry point
  `pass_reach` finds that is not an export or a callback: `build --lib:
  'alarm' (isr TIMER_IRQ_0) would need the image's vector table, and a
  library has none (docs/export.md §2)`), a core block (`build --lib: the
  program has core blocks, which the image's startup starts, and a
  library has none`), `[security] mpu = "guard"` (`[security] mpu =
  "guard" does not apply to mote build --lib: a library has no startup
  to program the MPU`, docs/security.md; `test/security/err_lib.mt`),
  `#[ram]` code (`build --lib: #[ram] fn fast is
  copied to SRAM by the image's startup, and a library has none`), the
  boot record (`build --lib: hal.cpu.boot() reads the trap word the
  image's startup checks, and a library has none`);
- `[c]` names files (`build --lib: [c] names 2 files; a library leaves
  C to the project it is linked into: declare what it calls extern "C"
  and link the C there`);
- `-o` names neither (`build --lib: 'crc.hex' is neither an archive
  (libNAME.a) nor an object (NAME.o)`, exit 2).

## 3. The object

An ELF32 little-endian relocatable object (`ET_REL`) for `EM_ARM`, flags
`EF_ARM_EABI_VER5 | EF_ARM_ABI_FLOAT_SOFT` (0x05000200), with:

| section | what |
|---|---|
| `.text` | `PROGBITS`, `AX`, align 4: the code of every function the exports reach, with their literal pools, and the runtime parts (trap stubs, helpers), in the backend's order (§6) |
| `.rel.text` | `REL`, `I`: a relocation per literal word that holds an address |
| `.rodata` | `PROGBITS`, `A`, align 4: the flash statics (absent when there are none) |
| `.data` | `PROGBITS`, `WA`, align 4: the RAM statics with an initial value, their initial bytes (absent when none) |
| `.bss` | `NOBITS`, `WA`, align 4: the RAM statics without one (absent when none) |
| `.ARM.attributes` | `aeabi`: Tag_CPU_name, Tag_CPU_arch (v6S-M, v8-M.mainline), profile M, Thumb only, and with the FPU in use Tag_FP_arch FPv5-SP-D16 (docs/debug.md §2); no Tag_ABI_VFP_args: the base AAPCS, which a `-mfloat-abi=soft` or `softfp` C program links with and a `hard` one refuses |
| `.symtab`, `.strtab`, `.shstrtab` | |

**Symbols**, locals first: the file (`STT_FILE`, the base name of the
first export's file);
a section symbol per allocated section; the mapping symbols `$t` at each
function and `$d` at each literal pool and `$t` after it (so objdump and
the linker tell code from data); each function and runtime part that is
not exported (`STT_FUNC`, its value with the Thumb bit, its size; the
IR's names, `crc.update`, `__trap_bounds`; an extern function's call
stub `__ccall_NAME`, so that NAME is only the undefined global); each
static (`STT_OBJECT`,
in its section, its size). Then the globals: each export (`STT_FUNC`,
`STB_GLOBAL`, Thumb bit, size), `mote_trap` (`STB_WEAK`, §5) when a
check remains, and each extern function the library calls (`STB_GLOBAL`,
`SHN_UNDEF`, `STT_NOTYPE`: the C project defines it).

**Relocations.** Mote's code reaches its own code by PC-relative
branches and its constants, statics and the addresses of functions
through literal words (docs/thumb.md §6.1); every word whose value is an
address of the image gets a relocation, everything else is resolved
already:

| the word holds | relocation | symbol, addend in the word |
|---|---|---|
| a function's address (`fnaddr`, Thumb bit set) | `R_ARM_ABS32` | `.text`, offset + 1 |
| a flash static's (+ an offset) | `R_ARM_ABS32` | `.rodata`, its offset |
| a RAM static's | `R_ARM_ABS32` | `.data` or `.bss`, its offset |
| an extern "C" function's (a call stub's literal, docs/thumb.md §17) | `R_ARM_ABS32` | the undefined global, 0 (the linker sets the Thumb bit of a Thumb function) |
| `mote_trap`'s (§5) | `R_ARM_ABS32` | the weak global, 0 |
| a peripheral register, a constant | none | |

BL and B between the object's functions stay resolved: they lie in one
section. The addend is in the word (Arm's `REL`), as GNU as emits it;
the section symbol is the target, so a linker that places the sections
anywhere (word-aligned) gets every address right. In library mode the
backend gives up the two optimisations that knew a RAM static's address
before layout (docs/thumb.md §6.10, §6.13: one static's address made
from another's by an add): each address is its own literal.

What our own linker and the cross toolchain read of it is golden:
`mote link --dump` of the archive and `arm-none-eabi-readelf -a`,
`arm-none-eabi-nm` (§8).

## 4. The header

```c
/* crc.h: the C interface of crc.o (libcrc.a), made by mote build --lib
 * from crc.mt for the rp2040 (docs/export.md §4). Do not edit. */
#ifndef MOTE_CRC_H
#define MOTE_CRC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct Pair Pair;
struct Pair {
	uint16_t lo;
	uint32_t hi;
};

/* crc.mt:12: stack 32 bytes */
uint32_t mote_crc32(const uint8_t *data, size_t data_len);
/* crc.mt:17: stack 8 bytes */
Pair mote_split(uint32_t v);

/* A check of the Mote code failed: code 1 overflow, 2 division by zero,
 * 3 shift, 4 bounds, 5 unreachable, 6 cancelled, 7 unwrap; pc the address
 * of the check. The library's own mote_trap is weak and returns, and the
 * library then resets the part (AIRCR.SYSRESETREQ); define it to do
 * otherwise. */
void mote_trap(uint32_t code, uint32_t pc);

#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 201112L
_Static_assert(sizeof(Pair) == 8 && _Alignof(Pair) == 4, "Pair as Mote lays it out");
_Static_assert(offsetof(Pair, hi) == 4, "Pair.hi as Mote lays it out");
#endif

#ifdef __cplusplus
}
#endif
#endif
```

- The guard is `MOTE_` and the header's name in upper case, non-letters
  `_`.
- **Types**, docs/cabi.md §2's table the other way round: `u8`…`u64`
  `uint8_t`…`uint64_t`, `i8`…`i64` `int8_t`…, `usize` `size_t`, `isize`
  `ptrdiff_t`, `bool` `bool`, `f32` `float`, `()` and `never` as a result
  `void` (no parameters: `(void)`); `&T`, `?&T`, `*T` `const T *`, `&mut
  T`, `?&mut T`, `*mut T` `T *` (a reference to an array `[T; N]` is a
  pointer to its first element); a slice parameter `p: &[T]` two
  parameters, `const T *p, size_t p_len` (`&mut [T]`: `T *p`); a `c`
  struct by value its typedef.
- **Structs**: every `c` struct an export's signature names, directly or
  through fields and pointers, first a `typedef struct S S;` each, then
  the definitions with a by-value field's struct before the struct that
  holds it; each field with its C type (an array field `T f[N]`, nested
  `T f[N][M]`); since a `c` struct is laid out as C lays it out
  (docs/cabi.md §3), no padding is written, and a `_Static_assert` per
  struct (size and alignment) and per field (offset) lets the C compiler
  check that it agrees.
- **Exports** in the backend's order (the program's functions as the IR
  holds them), each with its file, line and worst-case stack in a
  comment. A parameter whose
  name is a C keyword gets `_` after it.
- `mote_trap` (§5) when a check remains.

## 5. Traps

A check that fails in a library cannot use the image's trap word (the
bytes below the stack top are the C program's). The library's `__trap`
(docs/thumb.md §7) calls `mote_trap(code, pc)` instead, with the
reason's code (docs/avr.md §7) in r0 and the faulting `bl`'s address in
r1: `bl __trap_hook`, a part of two instructions `ldr r2, =mote_trap ;
bx r2` whose literal word is relocated against the global symbol (a
tail jump `mote stack` follows into the weak definition); when that
returns, `__trap` resets the part as the image's does
(`AIRCR.SYSRESETREQ`, `b .`). The object defines `mote_trap` itself, weak (`bx lr`), so a C
program that does not care gets the image's behaviour, and one that
defines `mote_trap` gets the call (its own definition wins at link time;
it need not return). Interrupts are left as they are. A library without
a check has neither.

## 6. The Thumb backend's library mode

docs/thumb.md §18 is the backend's part; in short: no vector table, no
startup, no second stage or IMAGE_DEF; the code from address 0 (so the
listing's and the records' addresses are `.text` offsets), the exports
first in their order, then every other function, then the runtime
parts; the flash statics after the code (`.rodata`); the RAM statics as
in an image (`.data` with an initial value, `.bss` without), at the
part's SRAM start, only to give them addresses the relocations subtract
again. Each literal word that holds a symbol's address is recorded at
encoding (`thumb_image.relocs`), and `thumb_object` turns the image into
§3's object. `pass_reach` links no C for a library: its extern functions
stay undefined.

## 7. RV32

The RV32 backend's library mode is docs/rv32.md §15; the writer, the
archive, the header and the command are shared, so `--lib` takes an RV32
part as it takes a Thumb one. What differs:

- `e_machine` `EM_RISCV` (243), `e_flags` `EF_RISCV_RVC` (1) when the
  compressed forms are chosen and `EF_RISCV_RVE` (8) on an RV32E part,
  the soft-float ABI (0); `.rela.text` (`SHT_RELA`, the addend in the
  entry, the field written 0); the mapping symbol `$x`; no
  `.riscv.attributes`.
- **Addresses**: RV32 code has no literal pools; every address of a
  static (flash or RAM), of an extern function (its call stub's) and of
  the trap hook is an `auipc` + `addi` pair, which gets
  `R_RISCV_PCREL_HI20` against the section symbol (or the undefined or
  weak global) and `R_RISCV_PCREL_LO12_I` against a local label
  `.Lpcrel_hiN` at the `auipc`: the medany pair clang and gcc emit,
  which ld.lld, GNU ld and our own linker (docs/link.md §6.2) apply. A
  pair to a function of `.text` needs none. Never `R_RISCV_RELAX`
  (nothing may be relaxed: the code's size and timing are the
  analysis's). A word in data that held an address would get
  `R_RISCV_32`; the backend makes none.
- **Calls of C**: the call stub is a tail jump through a pair relocated
  against the undefined global (docs/rv32.md §14), so the C project's
  linker resolves it however far the C function lies.
- The summary names the part's ISA and ABI (`libcrc.a: crc.o for the
  rv32full (rv32imac_zba_zbb_zbs_zbkb, ilp32)`); the header's trap comment
  says the library resets the part by the manifest's `RESET` store.
- The verification is §8's with `clang --target=riscv32` and `ld.lld` in
  place of arm-none-eabi-gcc, `llvm-readelf` and `llvm-nm` in place of
  binutils', on the RV32 simulator, for rv32full (ILP32) and rv32e
  (ILP32E). The board (the Longan Nano, GD32VF103, or the Pico 2 in RISC-V
  mode, docs/phase3.md §2.2) is open: `test/hw/export.sh` knows the Picos'
  Arm side only.

## 8. Tests

- Types: `test/types/ok_export_c.mt`, `err_export_c_*.mt` (not pub, a
  type that does not cross, a function-pointer parameter, `#[c_callback]`
  or `#[stack_bound]` on an export, two of one name, an export and an
  extern declaration of one name, a C keyword, `mote_trap`, the boundary
  of `return … from`; the module `test/types/cexport/`),
  `test/ir/export.mt` (the flags).
- `test/export/` (in the suite, `sh test/export/run.sh ./mote .`), for
  the rp2040 and the rp2350, and for rv32full and rv32e with §7's tools
  (`c/start.rv32.S` and `c/rv32.ld` in place of `start.S` and `PART.ld`,
  `blink.c` with `-DRV32`: no LED, the results at 0x20000400; the C
  program compiled by clang and linked by ld.lld when LLVM is there, else
  skipped; `expected/PART.readelf.txt` from `llvm-readelf` and `llvm-nm`;
  on rv32e, with 2 KB of SRAM, `shapes.mt` and the calling project get
  `[c] stack_bound = 512`; no board script):
  - `crc.mt` built with `--lib` into a temporary directory: the summary,
    the listing, the header and `mote link --dump` of the archive, and
    the same of `shapes.mt` (nested, self-referring and array fields, a
    C keyword as a parameter's name, a C function it calls) built as an
    object, against `test/export/expected/PART.lib.txt` (`UPDATE=1`);
  - the archive linked again by our own linker (`mote link --isa
    thumb[2] --want mote_crc32 --want mote_split`: its map,
    `PART.relink.txt`), and called from Mote through `extern "C"` with the
    archive in `[c] archives` (`mote test` of a temporary project made
    from `calls_lib.mt.in`: 0xCBF43926 for "123456789", a u8 result, a
    struct by value);
  - the C program `c/blink.c` with its startup `c/start.S` (compiled once
    by arm-none-eabi-gcc into the committed `c/PART/blink.o` and
    `start.o`) linked with the fresh archive by `mote link` and run on the
    simulator with `c/PART/blink.sim`'s expectations: the CRC-32 of
    "123456789" 0xCBF43926 and of nothing 0, the count of calls, the last
    result, 200 +% 100 = 44 as a u8, a struct by value, the verdict, then
    the trap hook C defines with code 2 at a pc inside `mote_div`;
  - `c/PART/blink.hex`, which `c/build.sh` (not in the suite) made with
    arm-none-eabi-gcc and its linker script `c/PART.ld` against the
    archive of that day (committed beside it with its header), is a
    golden case of its own (`c/PART/blink.sim`);
  - with arm-none-eabi-gcc present (else skipped, with the reason): the
    C program compiled and linked by it against the fresh archive and
    run the same way; the headers compiled as C11 (`-pedantic`) and as
    C++ with every warning an error; `arm-none-eabi-readelf -h -S -s -r`
    and `nm` of the archive and the object against `PART.readelf.txt`;
  - `test/hw/export.sh --dry-run -P PART`.
- The refusals: `test/export/err_*.mt` and `test/export/cfiles/`, golden
  cases of `mote build --lib`.
- `test/unit/test_elf_obj.c`: the writer against the linker's reader,
  an Arm object with REL relocations and an RV32 one with RELA, in
  archives with long member names, linked and relocated (R_ARM_ABS32 and
  R_RISCV_32: S + A), and the limits.
- `test/hw/export.sh [--dry-run] [-P rp2040|rp2350] [-m MOTE] [-d
  DRIVE] [-y]` (docs/hw.md §16): the library built fresh, the C program
  compiled and linked against it by arm-none-eabi-gcc (with `--dry-run`
  and no such compiler: the committed objects linked by `mote link`, the
  `.data` bytes appended to the flash for the startup's copy), the image
  made a UF2 file of the part's family by the script itself, copied to
  the BOOTSEL drive by `mote flash`; the board blinks GPIO25 three times
  slowly when every result is right, then fast for ever (the trap hook),
  and a person's yes is logged to `test/hw/PART/export.board.log`.
  `--dry-run`: `mote flash --dry-run` of the file, then the file run on
  the simulator with `c/PART/blink.sim`'s expectations. The board run is
  open evidence.

## 9. Limits

`OBJ_MAX_SECTS` (16 sections of an object), `OBJ_MAX_SYMS` (65 536
symbols), `OBJ_MAX_RELS` (2^20 relocations), `AR_MAX_MEMBERS` (64
members of an archive Mote writes), `EXPORT_MAX` (256 exports of a
program), `EXPORT_MAX_STRUCTS` (128 `c` structs in one header); each is
an error that names it.

## 10. The AArch64 hosts' library mode

Phase 4 task 78. `mote build --lib --host macos-aarch64|linux-aarch64
FILE.mt|DIR [-o NAME.o] [--asm]` makes the program's exports a
relocatable object for the host's own C toolchain (`cc`, clang, gcc and
their linkers), and the header of §4 beside it. It is what build.sh's
bootstrap uses: stage 0 builds `std/fmt/decode` so, and the C compiler
links the object into the final mote (docs/fmt.md §10.3).

### 10.1 The command

```
decode.o: a Mach-O MH_OBJECT for the macos-aarch64 (AAPCS64, Apple's variant)
  text 12816 rodata 669 data 0 bss 0, 64 relocations
decode.h: 4 exports
  mote_fmt_start     fn(&mut Decoder, &[u8], bool) stack 1040 bytes
  …
  needs _write (undefined in decode.o: libSystem's, or the C program's)
  needs __exit (undefined in decode.o: libSystem's, or the C program's)
  a failed check ends the process as an image's does (docs/export.md §10)
```

The output is an object, `NAME.o` (default: the input's base name in the
current directory); no archive (`build --lib: for a host, -o names an
object (NAME.o), which the host's C toolchain links; 'libcrc.a' is not
one`). The roots are §2's: the exports, nothing else; each export's stack
is `fn_depth` of the backend's analysis from it (docs/host.md §13.2),
the runtime's own system-call stubs counting 1 KB. Refused: linux-x86_64
(`build --lib: host linux-x86_64: the x86-64 backend makes no relocatable
objects or shared libraries for Linux yet; --lib takes the AArch64 hosts
and Windows`; windows-x86_64 makes a DLL, docs/windows.md §3.4), `[c]`
files (as §2), and what only an image's `_start` sets up (§11.3). A
program with data stacks is a library too, since task 83: its exports
reserve them lazily (§11.3). `-o libNAME.so` or `-o libNAME.dylib` makes a
shared library instead (§11).

### 10.2 The object

The backend lays the image out from address 0 (`.text`, then `.rodata`,
`.data` and `.bss`, each 16-aligned: the addresses relocations subtract
again) and `a64_emit_object` writes it:

- **Mach-O** (macos-aarch64): `MH_OBJECT` for `CPU_TYPE_ARM64`, without
  `MH_SUBSECTIONS_VIA_SYMBOLS` (each section is one atom to the linker);
  one unnamed `LC_SEGMENT_64` with `__TEXT,__text` (pure instructions),
  `__TEXT,__const`, `__DATA,__data` and `__DATA,__bss` (zero fill), each
  2^4-aligned; `LC_BUILD_VERSION` (macOS, the backend's minimum, 14.0);
  `LC_SYMTAB` and `LC_DYSYMTAB`. Symbols: a local at each section's start
  (`ltmp0` … `ltmp3`, as clang names them), each function that is not
  exported (`_` and its IR name); then the exports (`N_SECT | N_EXT`) and
  the imports (`N_UNDF | N_EXT`), each group sorted by name.
- **ELF64** (linux-aarch64): `ET_REL` for `EM_AARCH64`, sections
  `.text`, `.rodata`, `.data`, `.bss`, `.rela.text`, an empty
  `.note.GNU-stack` (no executable stack), `.symtab`, `.strtab`,
  `.shstrtab`. Symbols: the file, a section symbol each, each function
  that is not exported (`STT_FUNC`, local), then the exports and the
  imports (global).

**Relocations.** A `b`/`bl` between two of the object's functions is
resolved: they lie in one section. Everything else the C program's
linker places gets a pair:

| the instructions | Mach-O | ELF64 |
|---|---|---|
| `adrp` + `add` of a static, the runtime's rodata or bss, or a function's address | `ARM64_RELOC_PAGE21` + `ARM64_RELOC_PAGEOFF12` against the section's `ltmpN`, each after an `ARM64_RELOC_ADDEND` with the offset when it is not 0 | `R_AARCH64_ADR_PREL_PG_HI21` + `R_AARCH64_ADD_ABS_LO12_NC` against the section symbol, the offset the addend |
| `adrp` + `ldr` of an imported function's GOT slot | `ARM64_RELOC_GOT_LOAD_PAGE21` + `ARM64_RELOC_GOT_LOAD_PAGEOFF12` against the undefined symbol | `R_AARCH64_ADR_GOT_PAGE` + `R_AARCH64_LD64_GOT_LO12_NC` |

The instructions' immediates are 0 (the linker writes them). An offset
past `ARM64_RELOC_ADDEND`'s 24 bits (8 MB into a section) is an error
that names it; the runtime's test-image symbols that need the statics'
bounds have no place in a library and are refused by name.

**Traps.** A host has no reset to fall back on, so a library's failed
check does what an image's does: `__mote_trap` writes `mote: trap:
REASON` to stderr and ends the process with 128 + the reason (docs/x64.md,
docs/host.md §9). On macOS it calls libSystem's `write` and `_exit`
through the GOT (the object's two undefined symbols, which the C link
resolves); on Linux it makes the system calls. There is no `mote_trap`
hook on a host.

### 10.3 The header

§4's, with the host's name; `size_t` is the host's 64 bits, so a slice
parameter is `const T *p, size_t p_len` as on a part. A `c` struct is laid
out by the host's C ABI (`aarch64`, docs/host.md), and the
`_Static_assert`s let the C compiler check it: build.sh's bridge includes
`decode.h` and asserts `sizeof(Decoder)` against the room `struct
fmt_decoder` keeps for it.

### 10.4 Tests

`test/export/host.sh MOTE ROOT` (in `./test/run.sh` as `export:host`):
`crc.mt` built for both hosts, its summary and header against
`test/export/expected/macos-aarch64.lib.txt` and `linux-aarch64.lib.txt`
(`UPDATE=1`); for the host that is this machine, the object linked by
`$CC` into `test/export/c/host.c` and run (the CRC-32 of "123456789"
0xCBF43926, the calls, 200 +% 100 = 44 as a u8, a struct by value, a
division), and a division by zero in the library ending the process with
129 and `mote: trap: div_zero`; the refusals of an x86-64 host and of an
archive. `test/fmt/decoder/run.sh` (docs/fmt.md §10.4) is the bootstrap's
own evidence. Verified by hand (2026-11-26): the ELF64 object linked by
gcc and by clang in a Debian arm64 container, and build.sh's whole
bootstrap there.

## 11. Shared libraries on the AArch64 hosts

(Windows's DLL, the same idea with a PE32+ image, an export directory and
a Win64 thunk in front of each export, is docs/windows.md §3.4.)

Phase 4 task 83. `mote build --lib --host linux-aarch64 FILE -o
libNAME.so` makes an ELF64 shared object (`ET_DYN`), `--host macos-aarch64
… -o libNAME.dylib` a Mach-O dylib (`MH_DYLIB`, signed ad hoc as every
Mach-O, docs/host.md §11), exporting the program's `pub extern "C"`
functions, with §4's header beside it. A C program links against it as
against any shared library, and Python's ctypes loads it.

### 11.1 The command

The suffix of `-o` chooses: `.o` the object of §10, `.so` or `.dylib` a
shared library; the other host's suffix is refused (`build --lib:
'libx.dylib' is a .dylib, and host linux-aarch64's shared library is a
.so`), and so is an x86-64 host (task 69). The header is named without
the `lib`: `libcrc.so`'s is `crc.h`. The summary:

```
libcrc.dylib: a Mach-O MH_DYLIB for the macos-aarch64 (AAPCS64, Apple's variant), install name @rpath/libcrc.dylib, signed ad hoc
  text 368 rodata 365 data 4 bss 4, 33520 bytes
crc.h: 6 exports
  mote_crc32         fn(&[u8]) -> u32             stack 0 bytes
  …
  a failed check ends the process as an image's does (docs/export.md §10)
```

then the libraries and imports (docs/host.md §19.5) and the image read
back: its segments and what the loader reads (`elf64_print_dynamic`,
`macho_print_dynamic`).

### 11.2 The image

The executable's layout (docs/host.md §19.3) from address 0, every
reference in `.text` PC-relative and no pointer in the data (the AArch64
backend refuses a static whose initial value holds a reference), so the
loader relocates nothing but the GOT:

- **ELF64**: `ET_DYN`, no `PT_INTERP`; `.dynsym` holds the exports
  (`STT_FUNC`, global, defined in `.text`, with their sizes) after the
  imports; `DT_SONAME` is the file's name (`libcrc.so`), which a C program
  linked with `-lcrc` records as its `DT_NEEDED` (and finds through its
  run path, `-Wl,-rpath,'$ORIGIN'`); the trap's system calls are raw, so a
  library without `extern "C"` imports needs nothing, not even libc.
- **Mach-O**: `MH_DYLIB` with `LC_ID_DYLIB` `@rpath/libNAME.dylib` (a C
  program linked against it finds it through its own `LC_RPATH`,
  `-Wl,-rpath,@executable_path`), the exports in the export trie and the
  symbol table (`_` and the name), libSystem's `write` and `_exit` for the
  trap bound as an executable's; written through a sibling file and a
  rename, as `mote build` writes an executable.

### 11.3 The lazy start

A library has no `_start`. What `_start` does for a program that has data
stacks (docs/host.md §13.1: reserve their region with `MAP_NORESERVE`,
the guard pages `PROT_NONE`) the library does on the first call of an
export: each export of a program with data stacks begins, before its
frame, with

```
adrp x16, __mote_ds ; add x16, x16, :lo12:__mote_ds ; ldr x16, [x16]
cbnz x16, 1f
stp x29, x30, [sp, #-16]! ; bl __mote_lib_start ; ldp x29, x30, [sp], #16
1:
```

and `__mote_lib_start` (`A64H_LIB_START`, src/a64_rt.c) keeps the
arguments (x0–x8, d0–d7) across `_start`'s reservation code. The front
end takes a library's exports for entry points of main's context
(docs/stacks.md §3.3: `stacks_check` with `program.lib`), so a growing
array in one is laid out on a data stack. The summary says so (`the first
call of an export reserves the data stacks: N bytes of address space`).
The same holds for §10's objects.

What the library does not do, each the C program's business: a guard
page hit is a plain SIGSEGV (no handler is installed in a process the
library does not own); `cpu.has` sees no `AT_HWCAP` on Linux (`_start`
reads it), so it reports the baseline and a `#[dispatch]` takes its
scalar body; the data stacks are the library's statics, so two threads
must not call into it at once. Refused, with the reason: a `#[thread]`
fn (`a #[thread] fn's runtime is set up by an image's _start, and a
library has none`) and an `#[isr]` fn (the C program owns the process's
signals).

### 11.4 Imports

A library may import as a program does (`[c] shared`, docs/host.md
§19): its `DT_NEEDED` entries or `LC_LOAD_DYLIB` commands and GOT are an
executable's, so the loader loads the libraries with it.

### 11.5 Tests

`test/hw/host/run.sh` (docs/host.md §19.6): `test/export/crc.mt` as
`libcrc.dylib` and `libcrc.so`, the summary, `crc.h` and the read-back
against `test/hw/host/expected/HOST.lib.txt` (`UPDATE=1`); the dylib
linked by the system's C compiler into `test/export/c/host.c` and run
(every export, the trap's 129) and called from a Python ctypes one-liner
(python3, a test-only tool); the `.so` linked by `zig cc -target
aarch64-linux-gnu` and run in `MOTE_CONTAINER_DYNAMIC`, and called from
Python in `MOTE_CONTAINER_PYTHON` (`localhost/debian-python:arm64`:
debian:12-slim with `apt-get install python3-minimal`, committed by
hand); `test/hw/host/stack.mt`, an export with a growing array, called
from `stack.c` the same ways (its first call reserves, its second grows
the stack past a megabyte); the refusals.
