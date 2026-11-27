# 64-bit DWARF 5: the encoder of the host images

`src/dwarf64.h` and `src/dwarf64.c` encode the DWARF 5 sections of a host
image from a builder of types, subprograms, variables, inlined
subroutines and line rows (Phase 4, task 85). What goes into the builder
— every Mote type, the variables where the allocator put them, the
async state structs and the await chain — is `src/host_dbg.c`'s, specified
in docs/debug.md §14; this file is the encoder's part. A draft of an
earlier agent, reviewed for task 85: its Python-free script generator was
removed (the printers are host_dbg.c's, docs/debug.md §14.4) and what the
debuggers need was added (below).

## 1. The sections

`dwarf64_encode()` fills a `struct dwarf64_bundle` with each section's ELF
and Mach-O name:

| ELF64 | Mach-O `__DWARF` | contents |
| --- | --- | --- |
| `.debug_abbrev` | `__debug_abbrev` | the abbreviations, each distinct one once, made as the entries are written |
| `.debug_info` | `__debug_info` | one compile unit (32-bit DWARF, version 5, address size 8) |
| `.debug_str` | `__debug_str` | the entries' strings, each once |
| `.debug_line` | `__debug_line` | one version-5 line program (`minimum_instruction_length` 4 on AArch64, 1 on x86-64; otherwise docs/debug.md §5.2's header) |
| `.debug_line_str` | `__debug_line_str` | the directory and file names, the unit's name and directory |
| `.debug_aranges` | `__debug_aranges` | version 2, one set: every concrete subprogram's range (lldb finds a dSYM's unit by it) |
| `.debug_frame` | `__debug_frame` | only when a subprogram has frame rows (`dwarf64_sub_set_cfi`); host_dbg.c gives none |

`dwarf64_fill_elf64_sects()` turns the bundle into `elf64_extra_sect`s for
the ELF64 writer; host_dbg.c writes the Mach-O names into a dSYM.

## 2. The unit

The compile unit: `DW_AT_producer` "mote", `DW_AT_language`
`DW_LANG_C99` (docs/debug.md §5.1), `DW_AT_name` and `DW_AT_comp_dir`
(`line_strp`), `DW_AT_low_pc`/`DW_AT_high_pc` over the concrete
subprograms, `DW_AT_stmt_list`. The file table's entries 0 and 1 are both
the unit's own file (`dwarf64_init`), as docs/debug.md §5.2 has it;
`dwarf64_add_file` returns an index from 1. Children, in this order: the
types, the unit's variables (`dwarf64_add_global`: a static at
`DW_OP_addr`), the subprograms with their variables and inlined
subroutines.

## 3. Types

Base types (`dwarf64_type_base` for the fixed set, `dwarf64_type_named_base`
for a name, a `D64_ATE_*` encoding and a size, with `DW_AT_endianity`
big or `DW_AT_binary_scale`), pointers, typedefs, structs and unions
(members by `DW_AT_data_member_location`; `dwarf64_type_set_fields` gives
the members of one made first, for a type that reaches itself), bit-field
structs (`DW_AT_bit_size`, `DW_AT_data_bit_offset`), arrays (a subrange
with `DW_AT_count`, none for a count of 0), enumerations, and the helpers
the draft had (slices, growing arrays, links, `Fd`, a tagged enum with
`DW_TAG_variant_part`, the async state struct) which host_dbg.c does not
use. References between entries are `DW_FORM_ref4`, patched after the
unit is written, so a type may be used before it is made.

## 4. Subprograms, variables and inlined subroutines

A concrete subprogram has its name, declaration, `DW_AT_external`,
`DW_AT_low_pc`, `DW_AT_high_pc` (`data8`, the size) and `DW_AT_frame_base`:
`DW_OP_bregN off` when `dwarf64_sub_set_frame_base` gave one, else the
builder's frame register. An abstract one has `DW_AT_inline`
`DW_INL_inlined`. A variable or parameter has its name, type and
`DW_AT_location`, an `exprloc`: one of the fixed kinds (`DW_OP_regN`,
`fbreg`, `bregN`, `addr`, `fbreg; deref; plus_uconst`) or `D64_LOC_EXPR`,
a whole expression the caller made (copied into the builder). An inlined
subroutine has `DW_AT_abstract_origin`, its range and `DW_AT_call_file`,
`DW_AT_call_line`, `DW_AT_call_column` (gdb makes an inlined frame only
when there is a call line), with its variables and the inlined
subroutines nested in it as children.

## 5. Tests

`test/unit/test_dwarf64.c` builds an AArch64 and an x86-64 bundle that
uses every builder entry point, embeds each in an ELF64 file and has
llvm-dwarfdump `--verify` them when one is installed. The images
host_dbg.c makes are verified by `test/debug/host.sh` (docs/debug.md
§14.8): llvm-dwarfdump, readelf, gdb and lldb.
