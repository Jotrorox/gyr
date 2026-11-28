# The PE32+ writer — the specification of `src/pe.c`

This document specifies the standalone 64-bit PE32+ writer, checksum
generator, parser and `dumpbin`-layout dumper (`src/pe.h`, `src/pe.c`,
Phase 4 task 92). The Windows host that uses it — the manifest, the
Win64 boundary, the image `x64_win_link` makes through it, the runtime,
std.os on Windows and the runner — is docs/windows.md's.

## 1. Who calls it

`x64_win_link` (`src/x64_win.c`, docs/windows.md §3) lays out an image
with `pe_layout`, takes each import's IAT slot from `pe_import_rva`,
encodes the code against those addresses and writes the file with
`pe_write`; `mote size --host windows-x86_64` reads it back with
`pe_dump`. An image of Mote's is a console executable with `.text`,
`.rdata` (IAT, rodata, import directory, `.xdata`), `.pdata` and, when it
has statics, `.data`, and no `.reloc` (its code is wholly rip-relative,
docs/windows.md §3); a DLL of `mote build --lib` (docs/windows.md §3.4)
adds the export directory; `--debug` the DWARF sections and the COFF
symbol table (§2). Base relocations are the writer's and its unit test's,
not an image's.


## 2. PE32+ binary layout (`src/pe.h`, `src/pe.c`)

`src/pe.c` emits 64-bit little-endian PE32+ binaries for AMD64 (`0x8664`):

- **Image kinds**:
  - `PE_EXE`: console/GUI executable, default `ImageBase = 0x140000000`,
    `Characteristics = EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE` (`0x0022`).
  - `PE_DLL`: dynamic library, default `ImageBase = 0x180000000`,
    `Characteristics = EXECUTABLE_IMAGE | LARGE_ADDRESS_AWARE | DLL` (`0x2022`).
- **Headers**:
  - 64-byte `IMAGE_DOS_HEADER` (`"MZ"`, `e_lfanew = 0x80`) + 64-byte DOS stub.
  - 4-byte `"PE\0\0"` signature + 20-byte `IMAGE_FILE_HEADER`.
  - 240-byte `IMAGE_OPTIONAL_HEADER64` (`Magic = 0x020B`, `Subsystem = 3`
    Windows CUI by default, `DllCharacteristics = HIGH_ENTROPY_VA |
    DYNAMIC_BASE | NX_COMPAT | TERMINAL_SERVER_AWARE` = `0x8160`, 16 data
    directories).
  - `FileAlignment = 512`, `SectionAlignment = 4096`. With 3 sections
    (`.text`, `.rdata`, `.pdata`), headers total `128 + 4 + 20 + 240 + 120 = 512`
    bytes, fitting in a single `FileAlignment` block. The unit test's hand-made
    `hello.exe` is 2 048 bytes; the compiled one, with the runtime's filter and
    primitives, 3 072 (docs/windows.md §3.1, bench/gates.txt's `win_hello`).
- **Sections**:
  1. **`.text`** (`CNT_CODE | MEM_EXECUTE | MEM_READ`): x86-64 machine code
     starting at RVA `0x1000`.
  2. **`.rdata`** (`CNT_INITIALIZED_DATA | MEM_READ`, omitted if empty):
     - **IAT** at offset 0 (8-byte `IMAGE_THUNK_DATA64` slots grouped by DLL,
       null-terminated per DLL; linked from `DataDirectory[12]` IAT).
     - **rodata** (16-byte aligned read-only constants).
     - **Import Directory** (`IMAGE_IMPORT_DESCRIPTOR[]` + null terminator,
       linked from `DataDirectory[1]`), followed by the **ILT**
       (`OriginalFirstThunk`), 2-byte-aligned `IMAGE_IMPORT_BY_NAME`
       hint/name entries, and DLL name strings. Duplicate DLL names are
       grouped case-insensitively. Ordinal imports (`name == NULL`) set bit 63.
     - **Export Directory** (`IMAGE_EXPORT_DIRECTORY`, EAT, sorted Name
       Pointer Table, Ordinal Table, DLL and symbol strings; linked from
       `DataDirectory[0]`). Exports are sorted lexicographically by ASCII
       `strcmp` for Windows `GetProcAddress` binary search.
     - **`.xdata`** (`UNWIND_INFO` version 1 records, 4-byte aligned, even
       `UNWIND_CODE` slot count).
  3. **`.pdata`** (`CNT_INITIALIZED_DATA | MEM_READ`, emitted when `nfuncs > 0`):
     `RUNTIME_FUNCTION` table (`BeginAddress`, `EndAddress`,
     `UnwindInfoAddress`, 12 bytes each), sorted ascending by `BeginAddress`
     and linked from `DataDirectory[3]` (`IMAGE_DIRECTORY_ENTRY_EXCEPTION`).
  4. **`.data`** (`CNT_INITIALIZED_DATA | MEM_READ | MEM_WRITE`, omitted when
     `data_size == 0 && bss_size == 0`): initialized bytes followed by an
     8-byte-aligned zero-filled BSS tail (`VirtualSize > SizeOfRawData`;
     when `data_size == 0`, `SizeOfRawData = 0` and `PointerToRawData = 0`).
  5. **`.reloc`** (`CNT_INITIALIZED_DATA | MEM_DISCARDABLE | MEM_READ`,
     emitted when `nrelocs > 0`): 4 KiB page-grouped `IMAGE_REL_BASED_DIR64`
     base relocation blocks (4-byte padded with `IMAGE_REL_BASED_ABSOLUTE`),
     linked from `DataDirectory[5]`.

  6. **Extra sections** (`pe_input.extra`, at most `PE_MAX_EXTRA` = 16:
     `--debug`'s DWARF, docs/windows.md §3.5), after `.reloc`, each with an
     RVA, `CNT_INITIALIZED_DATA | MEM_DISCARDABLE | MEM_READ`; a name over 8
     bytes is `/N`, N its offset in the COFF string table.
- **COFF symbol table** (`pe_input.syms`): after the last section's bytes,
  `PointerToSymbolTable` and `NumberOfSymbols` in the file header, one
  18-byte `IMAGE_SYMBOL` per symbol (its section by RVA, the offset in it,
  type `DT_FCN` << 4 for a function, storage class external), then the
  string table (its size first, 4 bytes) holding the long names of
  sections and symbols. The parser resolves `/N` names through it and
  refuses one past it; the dump prints the table's place and counts.

## 3. Windows x64 `.pdata` / `.xdata` unwind encoding

Callers describe each function's prologue using `struct pe_func_unwind` and
`struct pe_unwind_op`:

| `enum pe_unwind_kind` | Emitted `UNWIND_CODE` opcode | Slots |
|---|---|---|
| `PE_UNWIND_PUSH_NONVOL` | `UWOP_PUSH_NONVOL` (`0`) | 1 |
| `PE_UNWIND_ALLOC` (`8..128`) | `UWOP_ALLOC_SMALL` (`2`) | 1 |
| `PE_UNWIND_ALLOC` (`136..524280`) | `UWOP_ALLOC_LARGE` (`1`, `OpInfo=0`) | 2 |
| `PE_UNWIND_ALLOC` (`>= 524288`) | `UWOP_ALLOC_LARGE` (`1`, `OpInfo=1`) | 3 |
| `PE_UNWIND_SET_FPREG` | `UWOP_SET_FPREG` (`3`) | 1 |
| `PE_UNWIND_SAVE_NONVOL` | `UWOP_SAVE_NONVOL` (`4`) / `FAR` (`5`) | 2 / 3 |
| `PE_UNWIND_SAVE_XMM128` | `UWOP_SAVE_XMM128` (`8`) / `FAR` (`9`) | 2 / 3 |

The writer automatically sorts `UNWIND_CODE` entries in descending order of
`code_offset` (reverse prologue order), pads odd slot counts to an even slot
count for 4-byte alignment, and sorts `.pdata` entries ascending by
`begin_rva`.

## 4. Two-pass API and validation

1. **`pe_layout(&in, &layout, err, errlen)`**: computes exact RVAs
   (`text_rva`, `rdata_rva`, `iat_rva`, `rodata_rva`, `pdata_rva`,
   `data_rva`, `bss_rva`, `reloc_rva`) and `file_size` without requiring
   finalized machine code bytes.
2. **`pe_import_rva(&in, &layout, idx)`**: returns the exact IAT slot RVA
   for `in.imports[idx]` (even across multiple or interleaved DLLs) so x86-64
   code generation emits direct `call qword ptr [rip + disp32]` instructions.
3. **`pe_write(&arena, &in, &buf, &layout, err, errlen)`**: emits the
   complete PE32+ image into `arena` and patches the standard 16-bit
   one's-complement PE checksum (`pe_checksum()`).
4. **`pe_parse(buf, len, &parsed, err, errlen)`** and
   **`pe_dump(buf, len, fp, err, errlen)`**: validate every header field,
   alignment, checksum, section range, RVA, import table, sorted export table,
   sorted `.pdata`/`.xdata` unwind codes, and `.reloc` blocks, rejecting
   corrupt or truncated inputs cleanly. `pe_dump()` prints a
   `dumpbin`-compatible summary.

## 5. Verification

Unit tests live in `test/unit/test_pe.c` and verify:

- Minimal `hello.exe` (2,048 bytes ≤ 4 KB) with `kernel32.dll` imports,
  RIP-relative IAT calls, and `.pdata`/`.xdata` unwind info.
- `mylib.dll` (`IMAGE_FILE_DLL`) with sorted exports, multi-prologue
  `.pdata`/`.xdata` (`PUSH_NONVOL`, `SET_FPREG`, `ALLOC_SMALL`,
  `ALLOC_LARGE` OpInfo 0 & 1, `SAVE_NONVOL`, `SAVE_XMM128`), `.data` + BSS,
  and multi-page `.reloc`.
- Multi-DLL interleaved imports, ordinal imports, and BSS-only `.data`.
- Extra sections with long names and a COFF symbol table, read back, and
  a long name past the string table refused.
- Corrupt and truncated PE rejection in `pe_parse()` / `pe_dump()`.
- Independent validation: `test/windows/run.sh` keeps llvm-readobj's view
  (`--file-headers --sections --coff-imports --unwind`) of the compiled hello as
  a golden, `test/windows/expected/hello.readobj.txt`, beside `mote size`'s
  `pe_dump` (`hello.size.txt`). There is no dumpbin without Visual Studio, which
  the test machine does not have: pe_dump prints dumpbin's layout, and LLVM's
  reader is the second opinion.
