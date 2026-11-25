# 64-bit DWARF 5 Debug Info & Pretty-Printer Scripts

`src/dwarf64.h` and `src/dwarf64.c` implement full 64-bit DWARF 5 debug
section emission and Python-free GDB/LLDB pretty-printer script generation
(Phase 4, Task 85 Part A).

## 1. Emitted sections & container reuse

`dwarf64_encode()` produces a `struct dwarf64_bundle` containing up to six
DWARF 5 sections with both ELF64 and Mach-O `__DWARF` / `.dSYM` section names:

| ELF64 name | Mach-O `__DWARF` name | Contents |
| --- | --- | --- |
| `.debug_abbrev` | `__debug_abbrev` | Dynamically deduplicated abbreviation table |
| `.debug_info` | `__debug_info` | 64-bit (`address_size = 8`) DWARF 5 compile unit, types, subprograms, locals, inlined await chains |
| `.debug_str` | `__debug_str` | Deduplicated DIE string table |
| `.debug_line` | `__debug_line` | 64-bit DWARF 5 line number program (`min_inst = 4` on AArch64, `1` on x86-64) |
| `.debug_line_str` | `__debug_line_str` | Deduplicated directory and filename table |
| `.debug_frame` | `__debug_frame` | 64-bit CIE + FDE call-frame unwinding records (emitted when any subprogram supplies CFI) |

`dwarf64_fill_elf64_sects()` converts a `struct dwarf64_bundle` directly into
`struct elf64_extra_sect` descriptors for `elf64_write_static()`,
`elf64_write_dynamic()`, or `elf64_write_shared()`.

## 2. Mote types in `.debug_info`

Every Mote type maps to standard DWARF 5 DIEs with CU-relative `DW_FORM_ref4`
references (forward-patched after CU emission so types may be registered in any
order):

- **Base types** (`DW_TAG_base_type`): `u8`, `u16`, `u32`, `u64`, `usize`,
  `i8`, `i16`, `i32`, `i64`, `isize`, `f32`, `f64`, `bool`; `void` as
  `DW_TAG_unspecified_type`.
- **Pointers** (`DW_TAG_pointer_type`): 8-byte pointers (`*T`, `*void`).
- **Structs & unions** (`DW_TAG_structure_type`, `DW_TAG_union_type`): members
  with explicit `DW_AT_data_member_location`.
- **`bits(uN)` register structs**: `DW_TAG_structure_type` whose `DW_TAG_member`
  children carry DWARF 5 `DW_AT_bit_size` and `DW_AT_data_bit_offset`.
- **Fixed arrays `[T; N]`**: `DW_TAG_array_type` with a `DW_TAG_subrange_type`
  child (`DW_AT_count = N`).
- **Slices `&[T]` and `Str`**: 16-byte `DW_TAG_structure_type` `{ ptr: *T @0, len: usize @8 }`.
- **Data-stack growing arrays `[T; >..]`**: 24-byte `DW_TAG_structure_type`
  `{ ptr: *T @0, len: usize @8, cap: usize @16 }`.
- **Relative links (`Link<T>` / generational links)**: non-generational links
  emit `DW_TAG_typedef` over the index integer; generational links emit a
  `DW_TAG_structure_type` `{ offset, gen }`.
- **Affine file descriptors (`Fd`)**: 4-byte `DW_TAG_structure_type` `{ raw: i32 @0 }`.
- **Enums**: C-like enums emit `DW_TAG_enumeration_type` + `DW_TAG_enumerator`;
  payload enums emit `DW_TAG_structure_type` with `DW_TAG_variant_part`
  (`DW_AT_discr` pointing to the `$tag` member DIE) and `DW_TAG_variant`
  children.
- **Async state structs (`<fn>$state`)**: named `DW_TAG_structure_type` with
  `$state` at offset 0 followed by every live local across `await` points at its
  exact frame slot offset.

## 3. Subprograms, variables, locations & inlined await chains

- Concrete `DW_TAG_subprogram` DIEs carry 8-byte `DW_AT_low_pc`, relative
  8-byte `DW_AT_high_pc`, and `DW_AT_frame_base` (`DW_OP_reg29` on AArch64,
  `DW_OP_reg6` `rbp` on x86-64).
- Abstract async functions emit `DW_TAG_subprogram` with `DW_AT_inline = DW_INL_inlined`
  and abstract parameter/variable children.
- Poll functions embed nested `DW_TAG_inlined_subroutine` DIEs referencing the
  abstract async subprogram via `DW_AT_abstract_origin` with call-site file,
  line, and column attributes. Concrete variables inside the inlined chain
  reference abstract parameters/locals via `DW_AT_abstract_origin` and carry
  `DW_AT_location` expressions (`DW_OP_regN`/`regx`, `DW_OP_fbreg`,
  `DW_OP_bregN`/`bregx`, `DW_OP_addr`, or `DW_OP_fbreg` + `DW_OP_deref` +
  `DW_OP_plus_uconst`) pointing directly into the task's `$state` struct.

## 4. Python-free GDB & LLDB pretty-printer scripts

`dwarf64_write_debug_script()` generates zero-Python debugger init scripts:

- **GDB** (`D64_DBG_GDB`): `define mote-reg`, `define mote-pool`,
  `define mote-str`, `define mote-fd`, `define mote-task`, plus per-register
  `mote-reg-<NAME>` bit-field decoders, per-pool `mote-pool-<NAME>` relative and
  generational link decoders, and per-task `mote-task-<NAME>` state inspectors.
- **LLDB** (`D64_DBG_LLDB`): `command alias` equivalents for all five core
  commands plus per-register, per-bitfield, per-pool, and per-task aliases.

## 5. Verification

`test/unit/test_dwarf64.c` builds complete AArch64 and x86-64 DWARF 5 bundles,
embeds both into minimal ELF64 binaries via `src/elf64.h`, validates both with
`llvm-dwarfdump --verify --debug-info --debug-line --debug-frame` (zero errors),
and verifies both GDB and LLDB script generators.
