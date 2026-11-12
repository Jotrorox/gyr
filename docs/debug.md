# Debug information and `mote debug` — the specification of `src/elf.c`, `src/dwarf.c`, `src/elf_read.c`, `src/debug.c`, `src/gdbstub.c` and `src/dap_gdb.c`

Phase 2, task 45: "Enough DWARF 5 for a debugger to map addresses to
lines and show function names: .debug_line, .debug_info with subprograms
and their ranges, .debug_abbrev, .debug_str, in an ELF container written
by mote build beside the .hex/.uf2 for both backends. … mote debug is a
thin wrapper that launches an external gdb or lldb with the ELF and a
target command for the probe from task 43, decoding register field names
from the manifest in a print helper; the debugger itself stays external
and optional." doc.pdf: mote build "writes DWARF 5 beside the image
unless --strip", which "is what mote debug and mote prof read". The code
follows this file; when they disagree, the code is wrong or this file is
changed first, in the same commit.

| file | what |
|---|---|
| `src/elf.h` | the debug image (`struct dbg_image`), the ELF and DWARF constants, the interfaces |
| `src/elf.c` | the debug image of an `avr_image` or a `thumb_image` (§4, §6), the ELF writer (§2, §3), `PROG.elf` beside the image |
| `src/dwarf.c` | the DWARF sections of a debug image (§5, §6), LEB128, the line program |
| `src/elf_read.c` | the independent reader: `mote debug --dump` and its checks (§8) |
| `src/debug.c` | `mote debug`: the launch, the register helper, `--decode`, `--regs` (§7) |
| `src/gdbstub.c` | the GDB remote serial protocol over a backend (`struct gdb_backend`): the Cortex-M simulator for `mote sim --gdb` (§9) |
| `src/dap_gdb.c` | the backend in front of a CMSIS-DAP probe: `mote debug --gdb` and the probe's server `mote debug` starts (§12) |

## 1. What is written, when

`mote build` writes `PROG.elf` beside every image it writes to a file
whose name ends in `.hex`, `.bin` or `.uf2` — where it writes `PROG.fmt`
(docs/fmt.md §5) — for both backends, the simulator's images (`--sim`)
included. Not for `-o -` or `-o /dev/null`, nor for `--asm` without
`-o`; `--strip` writes none. `mote flash` writes it beside the image it
writes, as `mote build` does (docs/flash.md). Golden cases build to
stdout, `/dev/null` or a temporary directory, so no ELF file lands in the
tree. The image, the listing and every other output are unchanged by it:
the line records of §4 are fields the backends fill, not instructions.

The ELF file describes the image it lies beside, byte for byte: loading
its `PT_LOAD` segments at their physical addresses gives the flash the
`.hex`/`.uf2` holds.

Core blocks (task 36, docs/cores.md §8): core N's functions are parts
like any (`coreN.F`, its block `core.N`, its entry part `__coreN`), with a
symbol and line rows each; the entry part's frame is outermost, as the
startup's is. `mote sim --gdb` shows a thread per core (§9.1).

## 2. The ELF container

A 32-bit little-endian `ET_EXEC` file, version 1, System V ABI:

| field | Arm (RP2040, RP2350) | AVR (ATtiny85, ATmega328P) |
|---|---|---|
| `e_machine` | `EM_ARM` (40) | `EM_AVR` (83) |
| `e_flags` | `0x05000200`: EABI version 5, soft-float procedure calls (an f32 travels in core registers, docs/thumb.md §6.11) | the AVR architecture's number, as binutils has it: 25 for `Avr25` (ATtiny85), 5 for `Avr5` (ATmega328P) |
| `e_entry` | the startup `__reset`, with the Thumb bit | 0 |
| addresses | bus addresses | flash: byte addresses from 0; data space: `0x800000` + the data address (binutils' convention, `AVR_DATA_OFFSET`) |

The file is: the ELF header, the program headers, the allocated
sections (each at a file offset congruent to its address modulo 4), the
other sections, and the section headers. One `PT_LOAD` segment per
allocated section, `p_vaddr` where it runs, `p_paddr` where its bytes
are loaded from (a debugger's `load` writes them there), flags `R`, `RX`
or `RW`, `p_filesz` 0 for `.bss`.

**Sections** (§3 for each backend's): the allocated ones, then
`.ARM.attributes` (Arm only), `.debug_abbrev`, `.debug_info`,
`.debug_str`, `.debug_line_str`, `.debug_line`, `.debug_aranges`,
`.debug_rnglists`, `.debug_frame` (Arm only, §6), `.symtab`, `.strtab`,
`.shstrtab`.

**Symbols.** The null symbol; then, on Arm, the mapping symbols (local,
`STT_NOTYPE`): `$t` at the start of each part of code, `$d` at each
literal pool and data part (the vector table with its IMAGE_DEF words,
the second stage's pool and CRC), `$t` again after a pool inside a
function (an island), so that objdump and gdb decode pools as data; then
the global symbols: `STT_FUNC` per part of the image (`mote size`'s names:
functions and instances, `__reset`/`__init`, the trap handler and its
stubs, the helpers, `__bad_interrupt`, `__boot2`), its value with the
Thumb bit on Arm and its size; `STT_OBJECT` for the vector table
(`__vectors`) and for every static (its name, its address as in the table
above, its size). `sh_info` of `.symtab` is the first global.

**`.ARM.attributes`** (the `aeabi` subsection, one file-scope list):
`Tag_CPU_name` `"6S-M"` or `"8-M.MAIN"`, `Tag_CPU_arch` 12 (v6S-M) or 17
(v8-M.mainline), `Tag_CPU_arch_profile` `'M'`, `Tag_ARM_ISA_use` 0,
`Tag_THUMB_ISA_use` 1 (Thumb-1) or 3 (as the architecture permits), and
for an image that uses the FPU `Tag_FP_arch` 8 (FPv5-SP-D16) and
`Tag_ABI_HardFP_use` 1 (single precision). It is what makes objdump and
gdb pick the M0+ or the M33 instruction set without being told.

## 3. The sections of each backend

| section | Arm | AVR | vma / lma |
|---|---|---|---|
| `.boot2` | the second stage and its 0xFF up to the vector table (docs/thumb.md §2); RP2040 part images only | — | flash |
| `.text` | from `CORTEX.vectors`: the vector table (+ IMAGE_DEF), the startup, the functions with their pools, the runtime; up to `.data`'s initial bytes, `.ramtext`'s image or the first flash static | from 0: the vectors, `__init`, the functions, the runtime; the same end | flash |
| `.data` | RAM statics with an initial value | the same | vma: SRAM (AVR: + 0x800000); lma: their initial bytes in flash |
| `.ramtext` | the code of `#[ram]` functions and the runtime copies they call (docs/thumb.md §15), after `.bss` | — | vma: SRAM; lma: its image in flash, after `.data`'s bytes |
| `.rodata` | flash statics, after `.data`'s and `.ramtext`'s bytes | the same | flash |
| `.bss` | `NOBITS`: the RAM statics without one | the same (+ 0x800000) | SRAM |

A section is written when it is not empty. `.ramtext`, code that runs
from SRAM with its bytes in flash, is a `dbg_sect` with `exec` set and
`vma` ≠ `lma`, as `.data` is: the writer gives it a section and a
`PT_LOAD` with `p_vaddr` ≠ `p_paddr` (`R E`), and its parts are
`dbg_func`s at their run addresses in SRAM (the addresses their MIs
carry), so their symbols (Thumb bit set), mapping symbols, line rows and
frames are at the addresses the core executes, and a unit's
`DW_AT_ranges` lists its flash and its SRAM pieces apart (each
subprogram is in one piece: `low_pc`/`high_pc` suffice). A runtime
copy's frame (§6) reads its first instruction from the image
(`thumb_bytes_at`). The cpu engine's routine (docs/program.md §17) is
the bytes of a flash constant copied into a RAM static at run time: data,
an `OBJECT` symbol with no rows; a debugger stepping into it by `blx`
sees no source.

## 4. Line records in the backends

Every machine instruction keeps, besides `file` (docs/avr.md §11,
`mote size --driver`), the position of the IR instruction it was
selected for: `avr_mi.pos`, `thumb_mi.pos` = 1 + the byte offset of the
start of that instruction's span in its file (0: none), turned into a
line and a column (`diag_line_col`) when the ELF file is written. The
IR keeps each instruction's span through every pass, and inlining
(docs/passes.md §9) copies a callee's instructions with their own spans,
so an instruction that came from an inlined callee in another file keeps
that file and line: its rows name the callee's file inside the caller's
function (`gpio.arm.mt:196` inside `main`). The inliner records no call
site, so there is no `DW_TAG_inlined_subroutine`: a stop in inlined code
shows the callee's source line in the caller's frame.

- The **prologue** (the pushes, the frame set-up) has its function's
  position (the name in its declaration) and is marked (`pro` = 1); the
  first instruction after it gets `prologue_end`, where a debugger's
  `break FUNCTION` lands.
- An **epilogue** has the position of the return it was expanded for
  (Thumb marks it `pro` = 2, for the frames of §6).
- Code that layout puts between instructions — the branch over a literal
  pool island (docs/thumb.md §2) — belongs to the row before it.
- The vector table, the startup, the second stage, the trap handler and
  its stubs, the helpers and `__bad_interrupt` are no source's: they have
  symbols, no unit and no rows.
- Literal pools are data: no row covers them, and a sequence ends before
  each one.

`--asm` listings, sizes and images do not change.

## 5. The DWARF 5 subset

Addresses are 4 bytes in every unit (AVR code addresses are byte
addresses of flash, as avr-gcc's are), 32-bit DWARF format.

### 5.1 Units and their entries

One compile unit per source file that declares a function with code, in
the order of their first function in the image, holding a subprogram per
function instance declared there, in address order. `.debug_abbrev`
(code: tag, children; attributes and forms):

| code | tag | children | attributes (form) |
|---|---|---|---|
| 1 | `DW_TAG_compile_unit` | yes | `DW_AT_producer` (`strp`) `"mote"`, `DW_AT_language` (`data2`) `DW_LANG_C99`, `DW_AT_name` (`line_strp`) the file as the source map names it, `DW_AT_comp_dir` (`line_strp`) the working directory of the build, `DW_AT_low_pc` (`addr`) 0, `DW_AT_ranges` (`sec_offset`) its list in `.debug_rnglists`, `DW_AT_stmt_list` (`sec_offset`) its line program |
| 2 | `DW_TAG_subprogram` | no | `DW_AT_name` (`strp`) the instance name `mote size` prints, `DW_AT_decl_file` (`udata`) 1, `DW_AT_decl_line` and `DW_AT_decl_column` (`udata`), `DW_AT_external` (`flag_present`), `DW_AT_low_pc` (`addr`), `DW_AT_high_pc` (`data4`: the size) |

`DW_LANG_C99`: Mote has no language code; gdb and lldb load a unit of an
unknown or user-range language with complaints (lldb creates no type
system for it), and C is the language their expressions (`p
*(unsigned int *)0x…`, the helper of §7.2) need. Function names with dots
(`hal.gpio.banks_on`) are fine for both: gdb wants them quoted in
expressions (`break 'hal.gpio.banks_on'`), lldb takes them as they are.

`.debug_str` holds the producer and the function names, `.debug_line_str`
the directory and file names; each string once. `.debug_rnglists` is one
version-5 table with no offset array: per unit its functions' ranges as
`DW_RLE_start_length` entries, adjacent functions merged, then
`DW_RLE_end_of_list`. `.debug_aranges` (version 2) has one set per unit:
each function's address and size, then the terminating pair.

### 5.2 The line program

One version-5 line program per unit:

| header field | value |
|---|---|
| `address_size`, `segment_selector_size` | 4, 0 |
| `minimum_instruction_length` | 2 (Thumb halfwords, AVR words) |
| `maximum_operations_per_instruction` | 1 |
| `default_is_stmt` | 1 |
| `line_base`, `line_range`, `opcode_base` | −5, 14, 13 |
| `standard_opcode_lengths` | 0, 1, 1, 1, 1, 0, 0, 0, 1, 0, 0, 1 |
| directories | format (`DW_LNCT_path`, `line_strp`); 0: the unit's `comp_dir`, then each file's directory (its path up to the last slash, as the source map names it), once |
| files | format (`DW_LNCT_path`, `line_strp`), (`DW_LNCT_directory_index`, `udata`); 0 and 1: the unit's own file (1 because DWARF 4 readers and the line register's initial value count from 1); then every other file a row names, in the order first named; each by its last path component and its directory |

No MD5. The program has a sequence per contiguous run of a function's
instructions: `DW_LNE_set_address` at its first instruction, a row
wherever the position (file, line, column) changes or the prologue ends,
and at the end `DW_LNS_advance_pc` to the end of the last instruction and
`DW_LNE_end_sequence`. A function's sequences are emitted in address
order, and a literal pool ends one (the code after it starts the next),
so addresses ascend within each sequence and no address is covered
twice. A row is: `DW_LNS_set_file` when the file changes,
`DW_LNS_set_column` when the column does, `DW_LNS_set_prologue_end` at
the prologue's end, then the step: a special opcode when the line step
lies in −5..8 and the opcode fits (address advance ≤ 17 units),
`DW_LNS_const_add_pc` and a special opcode when that makes it fit,
`DW_LNS_advance_pc` and a special opcode with no advance otherwise; a
line step outside −5..8 is a `DW_LNS_advance_line` first. Every row is a
statement (`is_stmt`); columns are 1-based bytes, as mote's messages
count them.

## 6. Call frames (`.debug_frame`, Arm)

So that a debugger unwinds from a crash address (`bt`) beyond the first
frame, the Arm image has a `.debug_frame` (version 4: the version of
`.debug_frame` in DWARF 5) with one CIE — code alignment 2, data
alignment −4, return address column 14 (`lr`), initially `CFA = r13 + 0`
— and an FDE per part whose frame is known:

- **functions and ISRs**: from their own machine instructions — each
  push of the prologue (`CFA` grows by 4 per register; the registers
  saved, r8..r11 through the low registers they were moved to), the
  stack pointer's move (`sub sp`, or a literal added to `sp`), and the
  epilogues (`add sp`, `pop`), after which the body's frame holds again;
  a push in the body that a pop undoes (a far call's `push {r0}`,
  docs/thumb.md §15) moves the CFA and saves nothing;
  rows are `DW_CFA_advance_loc*`, `DW_CFA_def_cfa_offset`,
  `DW_CFA_offset`, `DW_CFA_restore`. `main` (and an executor's run loop)
  that saves no `lr`, and the startup, have the return address
  `DW_CFA_undefined`: the outermost frame. An ISR's frame is described
  as a function's; the debugger's own Cortex-M unwinder takes over at
  the `EXC_RETURN` value in `lr`.
- **runtime parts and helpers**: one that pushes nothing has the CIE's
  frame (return address in `lr`); one that pushes once at its entry with
  a 16-bit `push` gets the row after it. Their pops are not described.
- the vector table and the second stage have none.

The AVR image has none: its return address is two bytes on the stack in
the opposite byte order to the data and counts words, which a CFA rule
cannot express; avr-gdb unwinds AVR code by analysing prologues, which
mote's are plain (docs/avr.md §5). Variables, types and frame bases are
not described (task 45's scope: "lines and frames").

## 7. `mote debug`

```
mote debug PROG.mt|PROJECT_DIR|PROG.elf [--target PART] [--debugger gdb|lldb|PATH]
           [--connect HOST:PORT] [--sim] [--dry-run]
mote debug --dump PROG.elf|PROG.mt|PROJECT_DIR [--line FILE:LINE]
mote debug --regs gdb|lldb [PROG.mt | --target PART] [REGISTER…]
mote debug --decode [PROG.mt | --target PART] REGISTER=VALUE…
```

### 7.1 The launch

A program is built as `mote build` builds it (with `--sim`: an image for
the simulator), into the current directory: `NAME.hex` (or `.uf2`),
`NAME.fmt`, `NAME.elf`; an ELF file is used as it is. Beside the ELF file
mote writes the register helper (§7.2) for every register of the part,
`NAME.regs.gdb` or `NAME.regs.lldb`, and the init script `NAME.gdb` or
`NAME.lldb`, then runs the debugger on it and returns its exit code:

```
# mote debug: gate.elf (docs/debug.md §7.1)
set confirm off
file gate.elf
source gate.regs.gdb
# the target: --connect
target extended-remote localhost:3333
break main
```

(lldb: `target create`, `command source`, `gdb-remote HOST:PORT`,
`breakpoint set --name main`). The break at `main` is there when the ELF
file has a `main` (an `async fn main` program's entry is its executor's
run loop). **The target**, the first of: `--sim` (mote debug starts
`mote sim --gdb` on a free port of localhost in a child process, on the
program built for the simulator, §9, and connects to it); `--connect
HOST:PORT`; `[debug] target = "HOST:PORT"` of the mote.toml at or above
the program; the probe's gdb server (`probe_target` in `src/debug.c`,
§12: with a CMSIS-DAP probe given or found, mote serves gdb in front of it
on a free port of localhost in a child process, and the script's target is
that port); else none, and the script loads the ELF file for inspection only
(`info line`, `list`, `disassemble`) and says how to name one. A target
is a gdb server's address, which mote turns into each debugger's
command, so one setting serves both. **The debugger**: `--debugger`
(`gdb`, `lldb`, or a path or command name; a name containing `lldb` is
an lldb), else `[debug] debugger` of mote.toml, else `$MOTE_GDB`, else
`$MOTE_LLDB`, else the first on `$PATH` of `arm-none-eabi-gdb`,
`gdb-multiarch`, `gdb` (on AVR `avr-gdb`, `gdb-multiarch`, `gdb`), then
`lldb`. None found is an error naming them. gdb runs as `gdb -q -x
NAME.gdb`, lldb as `lldb -s NAME.lldb`. Only `mote debug` reads the
`[debug]` table; the compiler ignores it.

`--dry-run` builds into a temporary directory, writes and runs nothing,
and prints the debugger, the command line and the init script, with the
names the real run would use (`localhost:PORT` for `--sim`'s port); with
`--debugger` it names that debugger as asked, so the output is the same
on every machine (`test/debug/dryrun_*.mt`, `test/debug/proj`).

### 7.2 The register helper

doc.pdf: "print TCCR0A shows decoded fields". From the manifest
(`mf_reg` and its `reg_info`: name, address, size, fields), for gdb one
user command per register named as the register, so typing `UART0_CR` at
the prompt prints it:

```
define TCCR0A
  set $mote_v = *(unsigned char *)0x0080004a
  printf "TCCR0A @0x4a = 0x%02x\n", $mote_v
  printf "  wgm0         = %u\n", ($mote_v >> 0) & 0x3
  …
end
document TCCR0A
…
end
```

(plain gdb CLI, no Python; reserved fields left out; AVR registers read
at `0x800000` + their data address). lldb's command files have no
`printf` and no multi-line user commands, so its helper is what they can
do: an alias per register reading it (`command alias UART0_CR memory read
--size 4 --format x --count 1 0x40070030`) and an alias per field
printing that field (`UART0_CR_txe`, an `expression` of the shift and the
mask). `mote debug --regs gdb|lldb` prints the helper, for the registers
named or all of them; a name the part does not have is an error.

### 7.3 `--decode`

`mote debug --decode REGISTER=VALUE…` prints each value's fields by name
from the manifest — the register, its address and the value; per field
its bit or bits and value (in hex too when it is wider than three bits);
reserved bits only when they are not zero — with no debugger and no
target: the decoding is useful with any tool's raw number. The part is
the program's (a `.mt` argument) or `--target`'s. A register the part does
not have, a value wider than the register, or an argument that is not
`NAME=NUMBER` (`strtoull`'s bases: `0x…`, `0…`, decimal) is an error;
the others are still decoded.

## 8. `mote debug --dump`

Every pass dumps text: `mote debug --dump FILE.elf` decodes an ELF file
with a reader that shares nothing with the writer but the constants of
`elf.h`; given a program it builds it first (into a temporary directory,
printing the build's bar) and decodes that. It prints:

- the header (`elf32 arm executable, entry …, flags …`), the sections
  (index, name, type, flags `a`/`w`/`x`, address, size) and the segments
  (`load vma … lma … file … mem … rwx`);
- the symbols but the mapping symbols, by address (value, size, type,
  binding, name), then the mapping symbols on a `mapping:` list;
- `.ARM.attributes` as tag=value pairs;
- `units:` each unit (name, `comp_dir`, producer, language), its ranges
  from `.debug_rnglists`, and its subprograms (name, range, declaration
  as file:line:column);
- `lines:` per unit its line program's header, directories, files and
  rows (`0xADDR file:line:col`, `not-stmt`, `prologue_end`; `end` for a
  sequence's end);
- `frames:` the CIE and each FDE with its rules;
- and the checks, `check: ok, N units, M functions, R rows`, or one
  `check:` line per failure (exit 1).

Paths are printed relative to the reader's working directory (with
`../`), so the dumps do not depend on where the tree is. **The checks**
(the plan's "every function's lines in the right order"): within each
sequence the rows' addresses strictly ascend; every row lies inside one
of its unit's subprograms; and each subprogram's bytes are covered by its
rows exactly once except the data its `$d` mapping symbols mark — so
every instruction has a line and none has two. `--line FILE:LINE` prints
instead the address where each run of rows of that line starts, and the
function it is in (`main.mt:35: 0x100004d4 in exec.micro.run`): where a
debugger's breakpoint by file and line goes (exit 1 when there is none).
FILE matches a file's whole path or its last components.

## 9. `mote sim --gdb`

`mote sim PROG.mt|PROG.uf2|PROG.hex --target PART --gdb PORT` runs the
Cortex-M simulator (docs/sim_cm.md) behind a GDB remote serial protocol
server on `127.0.0.1:PORT` (0: a free port), printing `gdb: listening on
localhost:PORT` on stderr; it serves one connection, then prints the run's
report as `mote sim` does. The simulator is reset (core 0 at its first
instruction, stopped) when the debugger connects. The packets:

| packet | reply |
|---|---|
| `qSupported` | `PacketSize=1000;qXfer:features:read+` |
| `qXfer:features:read:target.xml:OFF,LEN` | the target description: `org.gnu.gdb.arm.m-profile`, r0..r12, sp, lr, pc (0..15) and xpsr (25) |
| `?` | `S05` while the program runs (`T05thread:N;` with more than one core running), `W00` when it has ended |
| `g` / `G` | the current thread's core's r0..r15 and xPSR, 4 bytes each, little-endian |
| `p N` / `P N=V` | one of them (`xxxxxxxx` for another number) |
| `m A,L` / `M A,L:DATA` | memory by the simulator's peek and poke (no instruction runs; `E01` where nothing is mapped) |
| `Z0`/`Z1`,A,K / `z0`/`z1` | a breakpoint at A (at most `GDB_MAX_BREAKS`), or its removal |
| `c [A]` | runs every core (one step first, so a breakpoint at the pc does not stop it again) until a core's pc is at a breakpoint after one of its steps (`S05`, or `T05thread:N;` naming that core's thread, §9.1), the debugger's interrupt byte 0x03 (`S02`, `T02…`), or the run's end (`W00`; `X0b` on a simulator error) |
| `s [A]` | one step of the `Hc` thread's core (else the current one's): an instruction, an exception entry or a stretch of sleep (docs/sim_cm.md §4); the other core runs up to it |
| `qAttached`, `qSymbol` | `1`, `OK` |
| `qC`, `qfThreadInfo`/`qsThreadInfo`, `qThreadExtraInfo,N` | `QCN` (the current thread), `m1` or `m1,2` / `l`, `core N-1` in hex (§9.1) |
| `Hg N`, `Hc N`, `T N` | `OK` for a thread that runs (0 and -1: any, all), else `E01` |
| `!` | `OK` (extended mode: `target extended-remote` works too) |
| `D` | `OK`, and the session ends |
| `k`, `vKill` | `X09`, `OK`, and the session ends |
| anything else | the empty reply (not supported) |

Acknowledgements are sent and expected (no no-ack mode). The stops come
from `cms_run_hook`, `cms_run` with a question after each step
(sim_cm.h). No
watchpoints, no `vCont`, no flash programming packets (the simulator's
image is loaded from the build); the AVR simulator has no server. `mote
debug --sim` starts it on a listening socket it made (`opts.gdb_fd`).

### 9.1 A thread per core (task 36)

Each core that runs is a thread: core 0 is thread 1, core 1, once its
launch has started it, thread 2 (a held core is none; a program without
core blocks has one thread and the replies above are exactly the ones it
had: `S05`, `QC1`, `m1`). The simulator's backend (`struct gdb_backend`'s
`threads`, `select`, `stopper`) reads and writes the registers of the
core `Hg` names, steps the core `Hc` names (else `Hg`'s), and stops the
run when the core that just stepped is at a breakpoint, whichever core
that is: every core stops then, as they do when the debugger interrupts
(the simulator steps no core while the server waits). With two threads
running a stop names its thread, `T05thread:N;`, which becomes the
current one, so `info threads`, `thread 2` and `bt` there show core 1's
program, `coreN.F` frames and all. test/debug.sh, step 5: in
test/rp2350/two_cores a breakpoint at a line of core 0's animate task
stops both cores with thread 1, one at a line of core 1's block with
thread 2, whose pc is that line and whose step is core 1's (`test_rsp
PORT ADDR THREAD`), on both parts.

The probe's server (§12) shows one thread, core 0: the RP2040's core 1 is
a second target of SWD multidrop and the RP2350's a second AP, which
docs/flash.md §10's layers do not select; it answers `qfThreadInfo` with
`m1`, and core 1 runs on, unseen, while core 0 is halted (a breakpoint in
core 1's code is a comparator of core 0's FPB, which core 1 never
matches). Debugging core 1 on a board waits for that second target.

## 10. Tests, and the debuggers verified

- `test/unit/test_dwarf.c`: LEB128 against the standard's examples and
  edge values; the line program against the reader's decoder on line
  steps outside the special opcodes' range, advances past them and past
  `const_add_pc`'s, file numbers above 127, gaps, rows with no position,
  the prologue's end, a malformed program; a whole ELF file of a made-up
  image (two functions, a pool, `.data`, `.bss`, a frame) read back with
  its checks passing, a lookup, and a failing check.
- `test/debug/dump_{attiny85,atmega328p,rp2040,rp2350}.mt`: the dump of
  the same small program on the four parts (main with gpio inlined from
  std, a function called twice, the three kinds of statics), every
  check passing; `line.mt` a lookup; `decode.mt`, `err_decode.mt`,
  `regs_gdb.mt`, `regs_lldb.mt`; `dryrun_gdb.mt`, `dryrun_sim.mt`,
  `dryrun_none.mt`, `proj/` (the `[debug]` table);
  `dump_ram_{rp2040,rp2350}.mt`: `.ramtext` (a `#[ram]` ISR, a `#[ram]`
  function main calls far, the trap stub copy), its segment loaded from
  flash and run in SRAM, symbols, rows and frames at the run addresses,
  the far call's `push {r0}` in main's frame.
- `test/dwarf.sh` (the plan's golden): readelf's decoded line table of
  those four programs, of `dump_ram_*` (and their `.ramtext`
  segment: executable, VMA in SRAM, LMA in flash), of the gate rehearsal (`test/rp2040/gate`) and of
  the gate, the ws2812 example (`std/drivers/ws2812/examples/two_cores.mt`, `ws2812_*.txt`), on
  the RP2040 and the RP2350 against `test/debug/readelf/*.txt`, rows
  normalised to `file line address` (binutils versions differ in the
  layout around them; the files were made with arm-none-eabi-readelf
  2.47); readelf's raw line, info, frames, aranges, rnglists, header,
  section, segment and symbol dumps without a warning; objdump `-d -l`
  naming a source line before every function's first instruction.
  Skipped without a readelf (arm-none-eabi-readelf reads the AVR files'
  DWARF as well as the Arm ones).
- `test/debug.sh` (the plan's "gdb stops at a source line in the ws2812
  example on a breakpoint set by file and line", on the simulator): the
  ws2812 example's (`std/drivers/ws2812/examples/two_cores.mt`) part and
  simulator ELF files on both Arm parts pass the dump's checks; `--line
  two_cores.mt:58` (core 0's animate task: the debugger shows core 0)
  gives the address; `test_rsp`
  (`test/unit/test_rsp.c`), a scripted client, stops `mote sim --gdb`
  there and exercises the other packets; lldb (macOS's, when it runs)
  loads the ELF file and the generated helper, connects, sets the
  breakpoint by file and line, continues and reports the stop at
  `two_cores.mt:58`, and reads UART0_CR through the helper's alias; gdb
  (`gdb-multiarch` or `arm-none-eabi-gdb`, when present) does the same
  and its `info line *$pc` names line 58 at that address. CI's
  `debuggers` job installs gdb-multiarch and binutils-arm-none-eabi and
  runs both scripts with nothing skipped (`test/debuggers.sh`).
- On this machine (macOS arm64) lldb was verified against the RP2040's
  and the RP2350's ELF files offline (`breakpoint set --file --line`,
  `image lookup -a`, `image dump line-table`, `source list`) and live on
  `mote sim --gdb` (breakpoint, `next` to the following line); it also
  resolves breakpoints by file and line in the AVR files offline. gdb was
  not available here: its scripts (the helper, the init script) and its
  live session are exercised in CI. The board itself waits for a probe:
  `test/hw/rp2350/gdb.sh` (test/hw/README.md) through OpenOCD today,
  task 43's probe later.

## 11. Limits

| limit | value | what |
|---|---|---|
| `DBG_MAX_SECTS` | 8 | allocated sections of one image |
| `RD_MAX_SECT` | 64 | sections the reader reads |
| `RD_MAX_FUNCS` | 4096 | subprograms, and half the symbols, the reader keeps |
| `RD_MAX_ROWS` | 2¹⁸ | rows of one unit the reader decodes |
| `RD_MAX_FILES` | 256 | directories and files of one line table the reader keeps |
| `DEBUG_MAX_ELF` | 64 MiB | bytes of an ELF file `--dump` reads |
| `GDB_MAX_BREAKS` | 64 | breakpoints at once (`E0e` beyond) |
| `GDB_MAX_PACKET` | 4096 | bytes of one packet |

## 12. The probe's gdb server (task 43)

The plan: the CMSIS-DAP probe "is what lets mote flash work without BOOTSEL
and what mote debug will build on". `mote debug` launches an external
debugger with a target command (§7.1); with a probe, the target is a GDB
remote serial protocol server mote serves in front of it: the protocol
layer of `src/gdbstub.c`, the same packets as §9, over a second backend
(`src/dap_gdb.c`) that speaks to the part through docs/flash.md §10's
layers.

**The backend.** `src/gdbstub.c` serves any `struct gdb_backend`: core
registers 0..15 and 16 (xPSR, gdb's 25), memory read and write,
breakpoints set and cleared, resume (step, or continue until a stop, asking
the server now and then whether the debugger sent 0x03 or hung up), the
state for `?`, and a detach. The simulator's backend is §9's (software
breakpoints by address, peek and poke); the probe's:

| packet | through the probe |
|---|---|
| `g`, `G`, `p`, `P` | `DCRSR`/`DCRDR` (REGSEL 0..15, 16 xPSR) while halted |
| `m`, `M` | the MEM-AP (`dap_read_mem`, `dap_write_mem`): RAM, flash through XIP, peripherals |
| `Z0`/`Z1`, `z0`/`z1` | an FPB comparator each (the M0+ has 4, the M33 8; `E0e` when every one is taken): flash takes no software breakpoint, so `Z0` is a hardware breakpoint too |
| `s` | the comparators off, `C_STEP` with the interrupts masked, the comparators on (`S05`) |
| `c` | that step first (the FPB matches the fetch, so a breakpoint at the pc would stop it before its instruction), then run and poll `DHCSR` every 2 ms: `S_HALT` (a breakpoint, a `bkpt`) is `S05`; the debugger's 0x03 halts it, `S02`; `S_LOCKUP` is `X0b` |
| `D`, `k`, a hang-up | the comparators cleared, the core left running, DAP_Disconnect |

A probe error is reported once (`gdb: the probe: …`) and the session goes
on answering errors (`E01`, `X0b`).

**Starting it.** `mote debug --gdb PORT [--probe PATH]` serves it alone on
`127.0.0.1:PORT` (0: a free one), printing `gdb: listening on
localhost:PORT` as `mote sim --gdb` does, for a debugger started by hand or
an IDE. It needs no program: the part is the first of std's manifests
whose SWD identity answers (docs/flash.md §10.5), and it is reset and
halted at its reset vector before the debugger connects (as `mote sim
--gdb` starts the simulator reset): `gdb: the rp2040 through /dev/hidraw0
(Debugprobe on Pico (CMSIS-DAP)), halted at its reset vector; the FPB has
4 comparators`. `continue` then runs the boot ROM, which boots the image
in flash, and a breakpoint by file and line in flash stops there.
`mote debug PROG` with no `--sim`, `--connect` or `[debug] target`:
`probe_target()` chooses the probe (`--probe`, `MOTE_PROBE`, the sysfs
scan, docs/flash.md §10.1), opens the listening socket, and a child serves
it while the debugger runs, the init script's target being `localhost:PORT`
and its comment `# the target: the CMSIS-DAP probe, behind mote's gdb
server`; a dry run names it `localhost:PORT` and opens nothing. The
program is not flashed by `mote debug`: `mote flash` does that.

**Tests** (`test/dap.sh`, docs/flash.md §10.9): `mote debug --gdb 0 --probe
PTY` in front of the fake probe, whose fake part holds the gate's image
(the ws2812 example), for the RP2040 and the RP2350: test_rsp sets a
breakpoint at the address of `two_cores.mt:58` from the part image's line
table, continues — the fake
part's boot ROM boots the image through its second stage (the RP2040) or
IMAGE_DEF (the RP2350) — and checks the core stopped there (an FPB match in
the fake), then steps, writes and reads memory below SP, writes r0, and
kills; and `mote debug PROG --debugger STAND-IN` with `MOTE_PROBE` set, the
stand-in running test_rsp against the port the init script names. On real
hardware: test/hw/rp2350/probe.sh.

## 13. For later tasks

- **`mote prof`** (Phase 4) reads the ELF file: `.symtab` (functions and
  their sizes), `.debug_line` (an address to file:line:column),
  `.debug_info` (the function and its unit) and `.debug_frame` (to unwind
  a sample's stack on Arm).
