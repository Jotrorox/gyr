# PE32+ executable & DLL writer and Windows x86-64 host manifest

This document specifies the Windows x86-64 host manifest
(`std/hal/hosts/windows_x86_64/`) and the standalone 64-bit PE32+ writer,
checksum generator, parser, and `dumpbin`-compatible dumper (`src/pe.h`,
`src/pe.c`, Phase 4 Task 92).

## 1. Windows x86-64 host manifest (`std/hal/hosts/windows_x86_64/`)

- **`manifest.mt`** declares `hal.hosts.windows_x86_64`:
  - `arch: X86_64`, `os: Windows`, `abi: Win64`, `image: Pe64`.
  - `link_modes: [Dynamic]`, `boundary: Import`, `boundary_lib: "kernel32.dll"`.
  - `page_size: 4096`, `va_bits: 47`, `data_stack: 256 MiB`, `tls_reg: "gs"`,
    `reserved_reg: ""`, `wake: [Iocp]`, `thread_model: CreateThread`.
  - Baseline CPU features: `sse42`, `avx2`.
  - `SIGNALS`: Windows console control equivalents (`SIGINT = 0` /
    `CTRL_C_EVENT`, `SIGTERM = 2` / `CTRL_CLOSE_EVENT`) and `SIGSEGV = 11`.
  - Standard Win32 handle selectors (`STD_INPUT_HANDLE`, `STD_OUTPUT_HANDLE`,
    `STD_ERROR_HANDLE`), `VirtualAlloc`/`VirtualProtect` constants (`MEM_*`,
    `PAGE_*`), and common Win32 `ERROR_*` codes as `Errno`.
- **`imports.mt`** declares 52 dynamic imports across `kernel32.dll`,
  `ntdll.dll`, and `ws2_32.dll` (process/file I/O, virtual memory, IOCP,
  threads, console control, performance counters, environment/process
  creation, directory traversal, runtime unwind/context capture, and
  Winsock2 sockets), plus typed `#[intrinsic]` boundary wrappers.

Verify with:

```sh
./mote check --manifest --host windows-x86_64 FILE.mt
./mote host list
```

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
    bytes, fitting in a single `FileAlignment` block. A minimal `hello.exe`
    (importing `GetStdHandle`, `WriteFile`, `ExitProcess` with `.pdata`/`.xdata`)
    is **2,048 bytes** (≤ 4 KB).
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
- Corrupt and truncated PE rejection in `pe_parse()` / `pe_dump()`.
- Independent validation with `llvm-readobj --file-headers --sections
  --coff-imports --coff-exports --coff-basereloc --unwind` and `llvm-objdump`.
