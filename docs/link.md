# The archive reader and relocation linker

Phase 3, task 53. The spec of `src/link.c` (the readers of `ar` archives
and ELF32 relocatable objects, symbol resolution with the archive walk,
the placement of sections), `src/link_reloc.c` (the relocations of both
ISAs), `src/link_dump.c` (`mote link --dump` and the link map) and
`src/link_cmd.c` (`mote link`), with their one interface, `src/link.h`.
Task 52's C boundary (docs/cabi.md) is its user: what a program's
`extern "C"` functions call is C code from the archives and objects that
`[c]` of mote.toml names, and this linker puts it into the image.

Mote's own code needs no relocation: everything it emits is PC-relative
or at an address the manifest fixes, and the backends lay their images
out whole. So this linker only ever touches C objects, and what it
exchanges with a backend is symbols, by name, and three regions of
bytes. It is a linker in the sense of `ld -r` plus placement, not a
general one: no shared objects, no dynamic relocations, no linker
scripts, no relaxation, no garbage collection of sections.

Every read is bounds-checked and every table has a limit (§10): the
input is any file, and `test/fuzz_lex.sh` with `CMD=link` throws
mutated archives at it.

## 1. What it reads

- **Archives** in the System V/GNU format (`!<arch>\n`, the `/` symbol
  table, the `//` long-name table, `/N` names) and in BSD's (`#1/N`
  names, `__.SYMDEF`), with or without a symbol table (without one, the
  members' own symbol tables are scanned, §2). A thin archive
  (`!<thin>\n`) and a 64-bit symbol table (`/SYM64/`) are refused by
  name.
- **ELF32 little-endian relocatable objects** (`ET_REL`) for `EM_ARM`
  (Thumb code: ARMv6-M, ARMv8-M Main) or `EM_RISCV` (RV32, the soft-float
  ABIs ilp32 and ilp32e). An object for the other machine, a linked file
  (`ET_EXEC`, `ET_DYN`), a 64-bit or big-endian file, an RV32 object
  built for a hard-float ABI (ilp32f, ilp32d: Mote's calls pass floats
  in integer registers) and an RV32I object for an RV32E part (or the
  other way round) are refused with what they are.

The two are told apart by their magic: `link_add_file` and
`link_add_mem` take either.

## 2. Archives

The members are listed in their order; a member's name is its long
name when it has one. The symbol table maps each defined global symbol
to its member: the GNU table's offsets must each be a member header's
(`the archive's symbol table names offset N for 'S', where no member
starts`), and BSD's `__.SYMDEF` is ignored for a scan of the members, as
an archive without a table is (`ar rcS`). The table is sorted by name,
then by member, so the first member that defines a name is the one
pulled in, as GNU ld does.

## 3. Objects

The section header table, the section name table, at most one symbol
table with its string table, and every `SHT_REL` and `SHT_RELA`
section, each relocation naming its target section, its offset (inside
the section) and its symbol (inside the table). A symbol lies inside its
section and names a section the object has (or `SHN_ABS`,
`SHN_COMMON`); its binding is local, global or weak. `SHT_SYMTAB_SHNDX`
(more than 65 279 sections) is refused. COMDAT groups (`SHT_GROUP` with
`GRP_COMDAT`) are read: the first object of a link that has a group's
signature keeps its sections, every later one drops them, as both
reference linkers do (`dup` fixture, §9).

## 4. Where a section goes

Each allocated section of a linked object goes to one of three regions,
by its type and flags:

| region | what | sections |
|---|---|---|
| `LINK_FLASH` | code and read-only data | `PROGBITS` without `SHF_WRITE`: `.text*`, `.rodata*`, `.srodata*` |
| `LINK_DATA` | initialised data: its bytes in the image, copied to RAM at startup | `PROGBITS` with `SHF_WRITE`: `.data*`, `.sdata*`; and a flash section whose name matches a `[c] ram_sections` pattern (`.iram1.*`: what must run from RAM) |
| `LINK_BSS` | zeroed data | `NOBITS`: `.bss*`, `.sbss*`; then the common symbols, in the order first seen, each at its alignment |

Within a region the sections are in link order (the objects named, in
the order given, then the archive members in the order the walk pulled
them in), each object's sections in the order of its section header
table, each at its alignment. Unwind tables (`.ARM.exidx*`,
`.ARM.extab*`, `.eh_frame*`), notes and attributes are dropped: nothing
in a Mote image unwinds. Thread-local sections and constructors or
destructors (`.init_array`, `.fini_array`, `.preinit_array`, `.ctors`,
`.dtors`, `.init`, `.fini`) are refused (`section X holds constructors
or destructors, which nothing in a Mote image runs`): a vendor archive
that needs them says so at link time rather than misbehaving at run
time. A relocation against a symbol in a dropped section is an error
(`'S' is in section X, which is not part of the image`).

Every section of a linked object is kept: the unit of selection is the
object (an archive member), not the section. `test/link/fixtures/src/
unused.c` is a member nothing wants and stays out.

## 5. Symbols and the archive walk

A link starts from what the image wants and provides:

- `link_want(L, name, who)`: a symbol the image references, a C function
  a Mote program calls; `who` is what the unresolved listing names beside
  it (`the Mote program (main.mt:9)`).
- `link_provide(L, name)`: a symbol the image defines, a `#[c_callback]`
  fn; its address comes later with `link_define`. An object that defines
  it too is an error (`'S' is defined here and by a #[c_callback]
  function of the Mote image`).

The objects named are linked whole, in order; then the archives are
walked to a fixed point: while some symbol is referenced (strongly) by
what is linked and defined by nothing linked, the first archive member
(in the order of the archives, then of each table) that defines it is
pulled in, which may reference more. So the order of the archives does
not matter, as with `--start-group … --end-group`.

Resolution:

- Two strong definitions of one global are an error naming both objects.
- A weak definition yields to a strong one, to a common one and to a
  provided one (a vendor's weak default hook is replaced by the
  `#[c_callback]` fn of that name); among weak ones the first counts.
- A common symbol (`SHN_COMMON`) yields to a strong definition; several
  common ones of one name merge to the largest size and alignment,
  placed in `LINK_BSS` (§4).
- A weak undefined symbol does not pull members in and, if nothing
  defines it, has address 0: a call of it becomes a no-op (§6.1, §6.2)
  and a pointer to it is null.
- A strong undefined symbol that nothing defines is the **unresolved
  listing**, all at once, sorted by name, each with who wants it (at
  most `LINK_MAX_WANTERS` objects named, then `and N more`; at most
  `LINK_MAX_UNRESOLVED` symbols, then the count):

```
mote: error: 5 undefined symbols in the C objects linked:
  os_free: wanted by libneeds.a(need_a.o)
  os_log: wanted by libneeds.a(need_b.o)
  os_malloc: wanted by libneeds.a(need_a.o), libneeds.a(need_b.o)
  os_ticks: wanted by libneeds.a(need_b.o)
  os_version: wanted by the Mote program (main.mt:9)
```

This is how a vendor blob's OS-layer requirements become visible (task
60): link the archive, read the list, write the `#[c_callback]`
functions it names.

## 6. Relocations

After `link_place`, every relocation of a linked section is applied to
its bytes. S is the symbol's address (bit 0 set for a Thumb function),
A the addend (`SHT_RELA`) or the field's own (`SHT_REL`: Arm), P the
place's address. A value out of its field's range is an error naming
the relocation, the object, the section and offset, and the symbol
(`R_ARM_THM_JUMP11 at .text+0x12 of x.o (to 'f'): 4100 does not fit`).
A relocation type the linker does not apply is refused by name (`is a
relocation the linker does not apply`), never silently skipped.

### 6.1 Thumb (ELF for the Arm Architecture)

| type | field | value |
|---|---|---|
| `R_ARM_NONE`, `R_ARM_V4BX` | — | nothing |
| `R_ARM_ABS32`, `R_ARM_TARGET1` | word | S + A (TARGET1: as ABS32, what a bare-metal link takes it for) |
| `R_ARM_REL32` | word | S + A − P |
| `R_ARM_PREL31` | 31 bits of a word | S + A − P |
| `R_ARM_THM_CALL` | BL (a BLX, or a BL to an Arm-state function, is refused: these cores run Thumb only) | S + A − P, ±16 MB (the J1/J2 encoding both cores have) |
| `R_ARM_THM_JUMP24` | B.W | S + A − P, ±16 MB |
| `R_ARM_THM_JUMP19` | B<c>.W | S + A − P, ±1 MB |
| `R_ARM_THM_JUMP11` | B (T2) | S + A − P, ±2 KB |
| `R_ARM_THM_JUMP8` | B<c> (T1) | S + A − P, ±256 B |
| `R_ARM_THM_MOVW_ABS_NC`, `R_ARM_THM_MOVT_ABS` | MOVW, MOVT | (S + A) & 0xffff, (S + A) >> 16 |

A call or jump to an undefined weak symbol becomes a no-op: `NOP.W`
on ARMv8-M Main, `B.N` to the next instruction and `NOP` on ARMv6-M
(which has no `NOP.W`), as the reference linkers do. gcc's Cortex-M0+
and M33 objects (`-Os`, `-ffreestanding`) contain exactly ABS32,
REL32, PREL31, TARGET1, THM_CALL, JUMP24, JUMP19, JUMP11, JUMP8,
MOVW/MOVT and NONE (the fixtures of §9 list them); the GOT, PLT, TLS,
Arm-state, `MOVW_PREL` and group relocations are refused by name.

### 6.2 RV32 (the RISC-V ELF psABI)

| type | value |
|---|---|
| `R_RISCV_NONE` | nothing |
| `R_RISCV_RELAX` | nothing: honoured by not relaxing; every instruction keeps its size |
| `R_RISCV_ALIGN` | its NOPs kept (§6.3) |
| `R_RISCV_32` | S + A |
| `R_RISCV_32_PCREL` | S + A − P |
| `R_RISCV_HI20` | the upper 20 bits of S + A, rounded for the signed low 12 |
| `R_RISCV_LO12_I`, `LO12_S` | the low 12 bits of S + A, in an I- or S-type immediate |
| `R_RISCV_PCREL_HI20` | the upper bits of S + A − P (AUIPC) |
| `R_RISCV_PCREL_LO12_I`, `_S` | the low bits of the value of the `PCREL_HI20` at the label its symbol names (the AUIPC's place), which must be in the same section |
| `R_RISCV_CALL`, `CALL_PLT` | AUIPC + JALR pair: S + A − P, ±2 GB |
| `R_RISCV_BRANCH` | B-type, ±4 KB |
| `R_RISCV_JAL` | J-type, ±1 MB |
| `R_RISCV_RVC_BRANCH` | C.BEQZ/C.BNEZ, ±256 B |
| `R_RISCV_RVC_JUMP` | C.J/C.JAL, ±2 KB |
| `R_RISCV_ADD8/16/32`, `SUB6/8/16/32`, `SET6/8/16/32` | the field + (S + A), − (S + A), or = (S + A), at its width (DWARF and jump-table differences) |

An undefined weak symbol has address 0 here too: a `CALL` to it
reaches address 0 as ld.lld's does, and the C code tests the pointer
before it calls. The GOT, TLS, `RVC_LUI`, ULEB128 and
dynamic relocations are refused by name.

### 6.3 `R_RISCV_ALIGN`

An object compiled with relaxation on pads each aligned point (`.align`,
`.p2align` in code) with NOPs and marks it with `R_RISCV_ALIGN`, whose
addend is the padding's bytes: the most the alignment can need, which
the linker is to cut down to what the final address needs. The linker
relaxes nothing, but this it must do, as `ld.lld --no-relax` does too:
otherwise the point is not aligned. Since a section's offset in its
region is a multiple of its alignment, the point's final alignment is
known when the object is read (`lk_riscv_align`): the padding kept is
what aligns the point within the section (NOPs again, `c.nop` last when
two bytes are left), the rest is cut, and every symbol, symbol size and
relocation offset after a cut moves back by the bytes cut before it. An
alignment greater than its section's, or padding the section does not
hold, is an error.

## 7. A backend's image step

The order of the calls:

```c
struct link *L = link_new(arena, LINK_THUMB or LINK_RV32, sub);
link_ram_sections(L, "pattern");        /* [c] ram_sections */
link_add_file(L, path);                 /* each [c] archive and object */
link_provide(L, "callback");            /* each #[c_callback] fn */
link_want(L, "c_function", who);        /* each extern "C" fn the program keeps */
link_resolve(L);                        /* the walk; the sizes */
link_size(L, r), link_align(L, r);      /* for the backend's layout */
...                                     /* the backend lays out its image */
link_finish(L, base, lookup, ctx);      /* place, define, relocate */
link_bytes(L, LINK_FLASH / LINK_DATA);  /* the bytes to copy into the image */
link_symbol(L, "c_function", &addr);    /* what a call loads */
```

`sub`: for `LINK_RV32` an RV32E part; for `LINK_THUMB` an ARMv8-M Main
part. `cabi_link()` (src/cabi.h, docs/cabi.md §5) does the first six
lines for a program; a backend calls it, lays out, then `link_finish`
with a `lookup(ctx, name, &addr, &thumb)` that gives each provided
symbol's address (each `#[c_callback]` fn's, from the backend's own
function table), copies `link_bytes` into its image, and resolves each
call of an extern function by `link_symbol` of its declared name
(`decl->name`). `base[r]` must be a multiple of `link_align(L, r)`.

The Thumb backend (docs/thumb.md §17) puts `LINK_FLASH` after the flash
statics, `LINK_DATA` at the end of `.data` (so the startup's copy loop
takes it along with Mote's initialised statics) and `LINK_BSS` at the
end of `.bss` (so the clear loop zeroes it). The RV32 backend
(docs/rv32.md §14) does the same with the same shared layout of the
statics, its `LINK_FLASH` after its flash statics too, and calls each C
function through a call stub that tail-jumps to `link_symbol`'s address;
nothing in `link.h` is Thumb's.

A link's errors go through `diag` and each step returns -1 after one;
everything is allocated in the arena given to `link_new`.

## 8. `[c]`, `mote.lock`, `mote link`, `mote size`

```toml
[c]
archives = ["vendor/libcrc.a"]       # pulled in member by member
objects = ["vendor/start.o"]         # linked whole
symbols = ["vendor/rom.ld"]          # a mask ROM's addresses (§11)
blob_heap = "48 KB"                  # a heap for the C objects alone (§12)
ram_sections = [".iram1.*"]          # flash sections that go to RAM
stack_bound = "2 KB"                 # docs/cabi.md §7
```

Paths are relative to the project. Each file of `archives`,
`objects` and `symbols` is a declared blob (docs/esp.md §6): its SHA-256 is recorded in
a `[[blob]]` entry of `mote.lock` the first time, a file whose hash
differs from its entry is refused, and with `--locked` a file without an
entry is refused (`src/blobs.c` reads `blobs`, `archives` and `objects`
alike; `BLOBS_MAX` = 48 files in all).

`mote link` runs the linker without a Mote program:

- `mote link --dump FILE…`: an archive's members and symbol table, and
  each object's header, sections, symbols and relocations (types by
  name), in the file's order. Every pass dumps text.
- `mote link --isa thumb|thumb2|rv32|rv32e [--flash A] [--data A] [--bss
  A] [--want SYM]… [--define SYM=ADDR]… [--ram-section PAT]… [--symbols
  FILE]… [--heap N] FILE…`: a
  link at the given addresses (default flash 0x10000000, data
  0x20000000, bss after data); `--define` provides a symbol at an
  address (bit 0: a Thumb function); prints the link map (`--map`
  prints it with the outputs too), or writes `--flash-out FILE`,
  `--data-out FILE` (raw bytes of a region) or `-o FILE.hex` (Intel HEX of
  both regions; `--word ADDR=SYM` adds a word holding SYM's address at
  ADDR, so that code linked elsewhere can find it).

`mote build --map` prints the link map of a program's C objects before
it writes the image (`C objects: none linked` when there are none).

The link map lists the inputs with their sizes and SHA-256, the
regions with address, size and alignment, each object's sections with
their addresses, and every global symbol with its address and object.

Plain `mote size` of a program that links C prints, after the
function and static tables, one line per linked object with its bytes
in each region, and the totals:

```
linked C objects: 3, 338 bytes of flash, 4 of data, 4 of bss
  libcrc.a(crc32.o)                    48 flash      4 data      4 bss
  libcrc.a(crc32_update_table.o)      116 flash      0 data      0 bss
  libfold.a(fold.o)                   174 flash      0 data      0 bss
```

The bar's flash and RAM include them. `mote size --unsafe` lists them too
(docs/cabi.md §8).

### 8.1 Mote's bytes beside the C objects

After the objects (and the blob heap's line, §12), plain `mote size` on a
Cortex-M or RISC-V part prints one more line when at least one object is
linked (Phase 3 task 61, docs/beacon.md §3):

```
mote code 18458 bytes of flash beside the C objects' 321058: 11346 of the program, 7112 of the modules that bind them (hal.arch.riscv.esp_ble, hal.arch.riscv.esp_osi, c.esp_ble, and the modules below them)
```

- **The C objects' bytes**: each linked object's flash and data (its
  `.data` initial values are in flash), summed.
- **Mote code**: the bar's flash less the C objects' bytes. It is the
  rest of the image: Mote's functions and flash statics, the startup and
  the runtime, the `.data` image of Mote's statics, headers and padding.
- **The modules that bind them**: every module other than the program's
  own (the root module) that declares an `extern "C"` function (a
  generated `c.NAME` module does, docs/bindgen.md §5) or a
  `#[c_callback]`, and every module whose directory is below such a
  module's. Their bytes are counted by source file, as `mote size
  --driver` counts a driver's (docs/drivers.md §4): each machine
  instruction for the file of the IR instruction it was selected for,
  wherever the middle end copied it, a prologue for its function's file,
  each flash static for its declaration's. The modules that qualified by
  themselves are named in parentheses, in load order, with ", and the
  modules below them" when others came in by their directory.
- **The program's**: Mote code less the binding's.

A program that calls C from its own module only (a root module with an
`extern` block) has 0 bytes of binding: its calls are the program's.

## 9. Fixtures

`test/link/fixtures/build.sh` builds, once and not in the suite, from the
sources in `test/link/fixtures/src/` with arm-none-eabi-gcc
(`-mcpu=cortex-m0plus`, `-mcpu=cortex-m33 -mfloat-abi=soft`) and
Homebrew LLVM (`clang --target=riscv32-unknown-elf -march=rv32imac` and
`rv32imc`, `llvm-ar`), for each of the four variants:

- `libcrc.a`: `crc32.o` (CRC-32 by nibble table, a word of `.data`, a
  word of `.bss`), `crc32_update_table.o` (a long member name, the table
  in `.rodata`, pulled in by crc32.o: the walk runs twice), `unused.o`
  (stays out). In thumb-m0plus also `libcrc.bsd.a` (BSD format) and
  `libcrc.nosym.a` (no symbol table).
- `libfold.a`: C that calls back into Mote (docs/cabi.md §10).
- `libneeds.a`: symbols nothing defines (the unresolved listing).
- `rel_a.o`, `rel_b.o`: hand-written assembly with every relocation
  type of §6 that the variant's ISA has, against local, global, weak
  defined, weak undefined, absolute and section symbols, with addends;
  `mote_cb` is defined from outside as a callback is.
- `dup_a.o`, `dup_b.o`: one COMDAT group in both.

and a fifth variant, `rv32ec` (`-march=rv32ec -mabi=ilp32e`, for the
rv32e test part): `libcrc.a` and `libfold.a` only (`build.sh rv32ec`
builds it alone, with LLVM only).

and beside them what the reference linker (arm-none-eabi-ld, `ld.lld
--no-relax`) makes of the same objects with `ref.ld`, at flash
0x10002000, data 0x20001000, bss 0x20002000, `mote_cb` at 0x10000400:
`crc.flash.bin`, `crc.data.bin`, `rel.flash.bin`, `rel.data.bin`,
`dup.flash.bin`. `rv32imac/caller.hex` is a hand-written RV32 caller at
the RV32 test machine's boot address.

`sh test/link/run.sh ./mote .` (in the suite) links each fixture with
`mote link` at those addresses and compares the bytes with the reference
linker's, for all four variants and both archive formats; links the RV32
`libcrc.a` behind the caller and runs it on the RV32 simulator
(`test/sim/rv32/hazard3.machine`): the CRC-32 of "123456789" is
0xCBF43926 twice and `crc32_calls()` is 2; and compares what `mote link`
prints with `test/link/expected/` (`UPDATE=1`): the dumps of an archive
and of each ISA's every-relocation object, a link map, the unresolved
listing, and the refusals (wrong machine, twice defined, not ELF, thin
archive, truncated archive). The Thumb backend's use is tested by `mote
test test/link/rp2040` and `test/link/rp2350` (docs/cabi.md §10) and by
the goldens of `test/link/size/` and `test/link/needs/`; the RV32
backend's by `mote test test/link/rv32full`, `rv32noa` and `rv32e` and
the goldens of `test/link/rv32size/` (docs/rv32.md §14).

## 10. Limits

`LINK_MAX_FILE` (64 MB of one file), `LINK_MAX_INPUTS` (64 files),
`LINK_MAX_MEMBERS` (8192 of an archive), `LINK_MAX_OBJECTS` (4096
linked), `LINK_MAX_SECTIONS` (8192 of an object), `LINK_MAX_SYMBOLS`
(2^18 of an object), `LINK_MAX_RELOCS` (2^22 of an object),
`LINK_MAX_GLOBALS` (2^18 of a link), `LINK_MAX_REGION` (64 MB of a
region), `LINK_MAX_ALIGN` (4096), `LINK_MAX_NAME` (1024 bytes of a name),
`LINK_MAX_UNRESOLVED` (256 listed), `LINK_MAX_WANTERS` (4 named per
symbol). Each is an error that names it.

`CMD=link ./test/fuzz_lex.sh 60` fuzzes `mote link --dump` under ASan and
UBSan with mutated fixtures and an ar/ELF dictionary; with `ARGS="--isa
thumb --want crc32 --want fold --want rel_entry"` (or `rv32`) the
mutated files are linked, so resolution and the relocations run on them.

## 11. Symbol files: what a mask ROM provides

Phase 3, task 60. A part's mask ROM holds code a vendor archive calls by
name: nearly all of the ESP32-C3's BLE controller is in its ROM, and
`libbtdm_app.a` alone leaves 137 symbols undefined (`test/blob_osi/
expected/unresolved_archives.txt`), every one of them a ROM function or a
ROM variable. Espressif states their addresses in linker scripts
(`esp32c3.rom.ld` and its siblings, `vendor/esp32c3/rom/`), and a
**symbol file** is the subset of a linker script that does that:

```
/* comments, and // comments (Espressif's scripts go through cpp) */
ets_delay_us = 0x40000050;
PROVIDE ( esp_rom_crc32_le = crc32_le );
```

- `NAME = VALUE;` (an **assignment**) defines NAME at VALUE before any
  object is read: no archive member is pulled in for it, and a linked
  object's definition of it is ignored, as ld's (and ld.lld's) script
  assignments win over objects. The map says whose definition it replaced
  (`crc_seed  assign.ld (not libcrc.a(crc32.o)'s)`). Espressif lists
  ROM functions an archive also has this way, so that the ROM's are used.
- `PROVIDE(NAME = VALUE);` (and `PROVIDE_HIDDEN`) defines NAME only when
  nothing else does after the archive walk: a member that defines it is
  pulled in and wins.
- VALUE is a number (decimal or `0x…`, at most 32 bits) or the name of
  another definition of a symbol file (an alias), before or after it; an
  alias of a name no symbol file defines defines nothing (a reference to
  it is in the unresolved listing). A later definition of a name replaces
  an earlier one.
- A `#[c_callback]` fn (or `--define`) of the same name wins over both:
  that is how a ROM function is replaced.
- Anything else (`SECTIONS`, `MEMORY`, expressions) is refused with the
  file and line (`bad.ld:1: a symbol file holds NAME = ADDRESS; and
  PROVIDE(NAME = ADDRESS); statements only`), as are an unterminated
  comment and a value over 32 bits.

A symbol file is an input of the link (`link_add_symbols`, counted by
`LINK_MAX_INPUTS`): the map lists it with its size, its number of
definitions and its SHA-256, and every symbol of it that something
references (or whose object definition it replaced) with the file as
its origin. On Thumb, bit 0 of a value is the Thumb bit, as for
`--define`. In mote.toml the files are `[c] symbols`, declared blobs like
the archives (§8: hashed into mote.lock); on the command line, `mote
link --symbols FILE`.

## 12. `[c] blob_heap`: the heap a blob allocates from

```toml
[c]
blob_heap = "48 KB"
```

A vendor blob calls malloc; the blob OS layer (docs/blob_osi.md) gives it
a bounded heap that exists for the C objects alone. `blob_heap` (bytes,
or a size) makes it part of the link: a common symbol `mote_blob_heap`
of that size, 16-byte aligned, placed in `LINK_BSS` with the other
common symbols (so the startup clears it and the bar's RAM counts it),
and the absolute symbol `mote_blob_heap_size` whose address is the size
(`link_heap`, `link_heap_size`). An object that defines either is an
error. `mote link --heap N` does the same.

`mote size` prints it on its own line after the linked objects', and
`mote size --unsafe` at the end of its last section:

```
blob heap ([c] blob_heap): 49152 bytes of bss at 0x3fc81110, for the C objects alone
```

and the link map lists `mote_blob_heap` (`[c] blob_heap, 49152 bytes`)
and its size symbol. Goldens: `test/blob_osi/heap/` (RP2350),
`test/blob_osi/heap_rv32/` (rv32noa), `test/blob_osi/size/` (the
ESP32-C3's controller), and `sym_*` and `heap_taken` of
`sh test/blob_osi/run.sh ./mote .`.
