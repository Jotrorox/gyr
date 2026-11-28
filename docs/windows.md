# Windows x86-64 — the specification of the Windows host

Phase 4 task 92: Windows on x86-64 as a host (a 1.0 target, not a Phase 4
gate). This file is the spec of:

- the host manifest `hal.hosts.windows_x86_64` (`std/hal/hosts/windows_x86_64/`:
  `manifest.mt`, `imports.mt`), §1;
- the Win64 convention at the boundary (`gen_host_call` in `src/x64_sel.c`,
  `x64_win_outgoing` and the frame's outgoing area in `src/x64.c`), §2;
- the PE32+ image (`x64_win_link` in `src/x64_win.c`, the writer
  `src/pe.c`, docs/pe.md), its unwind records (`uw_note` in `src/x64.c`),
  and what `mote build`, `mote size` and `mote run` do for it
  (`src/driver.c`), §3;
- the runtime (`src/x64_win.c`, with the Windows branches of `src/x64_rt.c`'s
  `_start` and `__mote_sigsegv`): the OS primitives, `_start`, the
  vectored exception handler, the unhandled-exception filter, the console
  control handler and the signals, data stacks and stack probes, threads,
  §4;
- std.os on Windows (`std/os/sys/sys.windows.mt`, `std/os/env/env.windows.mt`,
  `std/os/iocp/iocp.mt` with `std/os/wake/source.windows.mt`), std.thread's
  (`std/thread/os.windows.mt`, `std/thread/blocking/blocking.windows.mt`),
  §5;
- the runner that reaches a Windows machine from another
  (`test/windows/remote.sh`, `runner.sh`, `runner.ps1`, `winrun.c`), §6;
- C functions of other DLLs and the Win64 thunk of callbacks and exports
  (`x64_win_compute_abi`, `emit_thunk`), §2.1–§2.2; a DLL of Mote code
  (`mote build --lib`), §3.4; `--debug`'s DWARF in the PE file, §3.5;
  `mote prof`'s timer thread, §4.7; signals from other processes, §4.4,
  §5.5;
- what is not written yet, §7, and the tests, §8.

The code follows this file; when they disagree, the code is wrong or this
file is changed first, in the same commit.

## 1. The manifest

`HOST`: `windows-x86_64`, `X86_64`, `Windows`, ABI `Win64`, image `Pe64`,
link modes `[Dynamic]` (every image imports kernel32), boundary `Import`
against `kernel32.dll`, 4 KiB pages, `va_bits` 47, 256 MiB per checked
data stack, TLS register `gs`, wake `[Iocp]`, `ThreadModel.CreateThread`,
the CPU features of the Linux x86-64 manifest (`crc32`, `atomics`,
`sse4.2`, `avx2`). `CAPS` as Linux's but `gpu` (no Vulkan on this host
yet).

`SIGNALS` are the console's control events under the numbers of the POSIX
signals they stand for, so that `#[isr(SIGINT)]` means on Windows what it
means elsewhere: `SIGINT` 2 (Ctrl+C, `CTRL_C_EVENT`), `SIGBREAK` 21
(Ctrl+Break), `SIGTERM` 15 (the console closed, a logoff, a shutdown).

`IMPORTS` lists every import an image may make, the runtime's own (§4)
included, so that the table is the image's whole boundary: kernel32's
files, memory, the completion port, threads, processes, clocks, the
command line and text conversion; ntdll's `NtCreateFile`,
`NtDeviceIoControlFile`, `NtCancelIoFileEx` and `RtlNtStatusToDosError`
(the AFD poll, §5.2); ws2_32's Winsock 2; `api-ms-win-core-synch-l1-2-0.dll`'s
`WaitOnAddress` and `WakeByAddress*` (kernel32 does not export them; the
API set is their documented library); bcrypt's `BCryptGenRandom`. A
wrapper is named after the Win32 function: `sys_NAME` calls the import
`NAME`. Every wrapper returns the function's own result (a `BOOL`, a
`HANDLE`, a count) — Win32 reports a failure in as many ways as it has
functions (0, −1, NULL, `INVALID_HANDLE_VALUE`, `SOCKET_ERROR`), so none
gives a `Result<_, Errno>` and the boundary's −1-and-errno rule of
docs/host.md §9 is not used; std.os reads `GetLastError` (or
`WSAGetLastError`) where the function says it failed.

Plain functions of the manifest: `errno_of(code)` (§5.1), `last_errno()`,
`handle_of(&Fd)` (the raw descriptors 0, 1 and 2 are `GetStdHandle`'s:
§3.1 below), and `sys_read`, `sys_write` over `ReadFile`/`WriteFile`,
which os.stdio and os.wake call by those names on every host. The
statics `WAKE_PORT` (§4.4) and `CTRL_HANDLER` (§5.5) are the runtime's
contract with std.os, found by name as `hal.host.ARGS` is.

A Win64 import takes at most 12 words (`HOST_MAX_WORDS_WIN` in
`src/ir_lower.c`; `CreateProcessW` takes 10, `NtCreateFile` 11).

### 1.1 Handles as descriptors

A handle or a socket is a `Fd`'s raw `i32`, sign-extended at the boundary:
Windows keeps handles and sockets within 32 bits for 32-bit processes'
sake, and `INVALID_HANDLE_VALUE` is −1 in either width. A real handle is
a multiple of 4 and never 0, 1 or 2, so those three stand for the
standard handles (`GetStdHandle(-10 - fd)`), and hal.host's `STDOUT_RAW`
works unchanged.

## 2. The Win64 convention

Mote calls Mote with the backend's own convention (System V's registers,
docs/x64.md §3) on Windows too: nothing outside the image sees those
calls, so they need not be Win64's, and keeping them keeps one allocator,
one selection and one set of runtime helpers for both x86-64 hosts. What
Windows calls, or is called by, follows Win64:

- **An import** (`intrinsic import.SYM`): its first four words in rcx,
  rdx, r8, r9, the fifth and later at `[rsp + 32]`, `[rsp + 40]`, …, above
  the 32 bytes of shadow space the callee may use; rsp 16-aligned at the
  call; no `al` (Win64 has no varargs register count); the call through
  the import's IAT slot, `call [rip + slot]`. Each function reserves, in
  its frame's outgoing area, `x64_win_outgoing(n)` = 32 + 8 × max(0, n −
  4), rounded to 16, for its largest import call.
- **What survives the call.** Win64's callee keeps rbx, rbp, rdi, rsi,
  r12–r15 and xmm6–xmm15; System V's keeps rbx, rbp, r12–r15. The first
  holds the second, so a Mote value survives an import's call wherever it
  survives a Mote call: the allocator, which treats the import as a call
  (every System V caller-saved register clobbered), needs nothing new.
- **A callback** Windows calls (the vectored exception handler, the
  unhandled-exception filter, the console control handler, a thread's
  start routine) is runtime code (§4) that takes its argument in rcx,
  aligns the stack, and keeps what Win64 has a callee keep before it runs
  Mote code (the console handler saves xmm6–xmm15 too; the others end the
  process or the thread, or touch no XMM register).
- **Aggregates by reference.** No wrapper passes one by value: a struct
  crosses as its address (docs/host.md §9).

### 2.1 C functions: `extern "C"` and `[c] shared`

A program calls the C functions of any DLL as on the other hosts
(docs/host.md §19): declared `extern "C"`, by hand or through bindgen
(`use c.NAME` of a header in `[c] headers`, read with the `win64` C ABI:
`long` is 32 bits, docs/bindgen.md §3.1), the DLL named in `[c] shared`.
The manifest's `LIBS` maps the short names of Windows's own DLLs to their
files: `c`, `m` and `ucrt` the Universal CRT's `ucrtbase.dll`, `msvcrt`,
`kernel32`, `user32`, `gdi32`, `advapi32`, `shell32`, `ole32`, `ws2_32`,
`bcrypt`, `ntdll` and `vulkan` (`vulkan-1.dll`); any other is named by its
file (`"zlib1.dll"`), which the loader looks for in the program's
directory first, then the system's.

**Which DLL.** A PE import names its DLL: an import descriptor per DLL,
each with its functions (docs/pe.md §2). ELF's loader looks a symbol up in
every library and dyld has flat lookup, so the other hosts never ask which
library holds a function; Windows does. So:

- `#[link("NAME")]` on an `extern "C"` block or function (docs/cabi.md
  §1.1) names it: NAME is an entry of `[c] shared`, and the block's
  attribute is each of its functions'. The attribute is checked on every
  host (a NAME `[c] shared` lacks is an error) and used where an image
  names a function's library, which is Windows.
- With one library in `[c] shared`, every `extern "C"` function the
  program calls is imported from it (a bindgen module's functions, which
  carry no attribute, are imported so).
- Otherwise the call is refused at the declaration: `the program calls
  strlen, an extern "C" function, and a Windows image imports each
  function from a DLL it names: [c] shared names more than one, so say
  which with #[link("NAME")] on its declaration or its block`. A bindgen
  module's function, which cannot carry the attribute, is then declared
  in a block of the program's own (as docs/cabi.md §7 has it for
  `#[recursive]`).

**Decision**: the attribute, rather than reading the DLLs' export tables
at build time: the build machine is not the Windows machine and has no
DLLs to read, and a table in mote.toml would put a declaration's fact far
from it. It is Rust's `#[link(name = "user32")]`, the same place.

The driver resolves each function's DLL after the pipeline
(`host_backend_flags`, `ir_func.c_dll`) and the backend imports it from
there; the import table groups the functions by DLL beside the runtime's
kernel32 calls. **The call** (`x64_win_compute_abi`): each argument word
takes the next slot, the first four in rcx, rdx, r8, r9 — or xmm0–xmm3
for a `f32` or `f64`, by position, so `ldexp(double, int)` takes xmm0 and
edx — and the fifth on at `[rsp + 32 + 8 × (slot − 4)]`; a slice is two
slots, and one that starts in the fourth has its pointer in r9 and its
length at `[rsp + 32]`; a `c` struct of 1, 2, 4 or 8 bytes by value in
its slot, any other as the address of a copy the caller makes (16-aligned,
in its frame); a result struct of 1, 2, 4 or 8 bytes in rax, any other
through the address in the first slot. There is no `al` (Win64 has no
variadic register count). The shadow space and the stack arguments are
the caller's outgoing area, as for an import of the manifest.

### 2.2 Callbacks and exports: the Win64 thunk

A `#[c_callback]` fn (docs/cabi.md §6) and an export of a DLL (§3.4) are
called by Windows code with Win64's convention, but compiled with Mote's
(docs/x64.md §3). Each gets a **thunk**, `NAME.win64`, which is what
`fnaddr` gives on Windows and what a DLL's export table names; Mote's own
calls go straight to the function. The thunk:

1. `push rbp; mov rbp, rsp; push rdi; push rsi; sub rsp, F`, and saves
   xmm6–xmm15 at the bottom of its frame: what Win64's callee keeps and
   System V's code does not (rbx, rbp, r12–r15 Mote's code keeps itself);
2. stores the register arguments in their homes, the 32 bytes of shadow
   space above the return address that the caller reserved for them, so
   that every Win64 word is in memory at `[rbp + 16 + 8 × slot]` (the
   fifth on are already there): no move can overwrite another's source;
3. in a DLL's export of a program with data stacks, reserves them on the
   first call (`__mote_lib_start`, docs/export.md §11.3);
4. loads each argument where Mote's convention wants it: a word into its
   register or the thunk's outgoing area, a float into its XMM register,
   a struct Win64 passed by address into one or two registers by its
   bytes (no load past its end), or its address when Mote takes it by
   address too (over 16 bytes);
5. calls the function; a result Mote gives in rax and rdx that Win64
   returns through an address (3, 5, 6, 7 or 9–16 bytes) is stored there,
   and rax is that address;
6. restores what it saved and returns.

Each thunk has its unwind record (`PUSH_NONVOL` rbp, rdi, rsi,
`ALLOC`, `SAVE_XMM128` ×10), so Windows's unwinder walks through it, from
an exception in Mote code to the C frames that called it. 191 bytes for a
callback of two arguments (test/host/shared/win).

## 3. The PE32+ image

`x64_link_and_emit` relaxes the branches and packs the sections as for
ELF, then `x64_win_link` lays out a PE32+ executable through
`src/pe.c` (docs/pe.md): `.text` (the functions, `_start` the entry),
`.rdata` (the IAT, then the read-only statics and the runtime's constants,
the import directory, the ILT, the hint/name table and the DLL names, and
`.xdata`), `.pdata`, and `.data` (the statics with an initial value, then
`.bss` as its zero-filled tail). Each import's IAT slot is
`pe_import_rva`'s (`C->pe_iat`), what `call [rip + slot]` names.
`ImageBase` is 0x140000000; the image is wholly rip-relative (no static
holds an address: docs/x64.md §6.6), so it carries no `.reloc` and keeps
`DYNAMIC_BASE` and `HIGH_ENTROPY_VA`: the loader places it anywhere.
Subsystem CUI (a console program), `SizeOfStackReserve` 8 MiB (Linux's
usual limit; a `--check-roots` image's is its frames' bound, §4.5),
`SizeOfStackCommit` 64 KiB, `NX_COMPAT`, the checksum set.

### 3.1 The file

`mote build FILE --host windows-x86_64` writes `NAME.exe` (Windows starts
a program by that suffix), or `-o PATH`. hello is 3 072 bytes (bench/gates.txt's
`win_hello`, ≤ 4 KB).

### 3.2 Unwind records

Every function with a frame gets a `RUNTIME_FUNCTION` in `.pdata` and an
`UNWIND_INFO` in `.xdata`, though nothing in an image unwinds, because
the loader, debuggers and crash dumps expect them. The prologue
(`[probe]; sub rsp, F; mov [rsp + o], r…`, with `push rbp; mov rbp, rsp`
first in an image that keeps a frame pointer, `--debug`: docs/x64.md §3)
is described from rsp, with no frame register: `UWOP_PUSH_NONVOL rbp`
when rbp is pushed, `UWOP_ALLOC_SMALL`/`LARGE F`, `UWOP_SAVE_NONVOL` of
each callee-saved register (rbp among them when the allocator takes it)
at its offset from rsp after the allocation — Windows measures a save
from the frame register when there is one, and the saves lie below rbp,
which an offset cannot say; `mov rbp, rsp` is part of the prologue's
length but no operation. A leaf without a frame needs no record. The
runtime's helpers have none (they are not functions Windows walks
through: each ends the process or returns to Mote code); an epilogue
Windows's unwinder does not recognise matters only to an asynchronous
exception in it.

### 3.3 `mote size`

Prints the backend's table and the image read back by `pe_dump`
(dumpbin's layout: the file and optional headers, each section, the
imports per DLL, the function table with each record's unwind codes).
`llvm-readobj --file-headers --sections --coff-imports --unwind` reads the
same file; there is no dumpbin on the test machine (no Visual Studio), so
the fixture is pe_dump's own golden and the unit test's (§8).

### 3.4 A DLL: `mote build --lib`

`mote build --lib --host windows-x86_64 FILE [-o NAME.dll]` makes the
program's `pub extern "C"` functions (docs/export.md §1) a DLL, with the
C header of docs/export.md §4 beside it (`NAME.h`, `lib` dropped from the
name as for a `.so`; `size_t` 64 bits, `c` structs laid out by Win64's C
ABI). The default output is NAME.dll; any other suffix is refused (`-o`
names a DLL, `NAME.dll`: Mote writes no COFF object). The roots are the
exports; `#[thread]` and `#[isr]` fns are refused as for a `.so`
(docs/export.md §11.3).

The image is the executable's layout (§3) as `PE_DLL` (`Characteristics`
with `IMAGE_FILE_DLL`, `ImageBase` 0x180000000, `DYNAMIC_BASE` and
`HIGH_ENTROPY_VA`): no `_start` and no entry point (`AddressOfEntryPoint`
0: the loader calls no `DllMain`, and there is nothing to set up before
the first call), and an export directory naming each export by its C name
at its thunk (§2.2), sorted for `GetProcAddress`'s binary search. The code
is wholly rip-relative and no static holds an address, so the loader
relocates nothing (no `.reloc`) wherever it places it. A DLL imports
kernel32 for its runtime (a trap's line, the data stacks' reservation) and
whatever `[c] shared` names, as an image does.

The first call of an export of a program with data stacks reserves them
(`__mote_lib_start`, from the export's thunk when `__mote_ds` is still 0:
the reservation `_start` makes, §4.5), so a growing array in an export
works from any caller. What the DLL does not do, as a `.so` does not
(docs/export.md §11.3): no vectored exception handler (a guard hit is the
caller's access violation), no console handler, one thread at a time. A
failed check ends the process as an image's trap does: its line on stderr,
`ExitProcess(128 + reason)`.

`mote build --lib` prints the summary (`winlib.dll: a PE32+ DLL for the
windows-x86_64 (Win64), exporting by name`, the sections, each export
with its stack), then the DLL read back by `pe_dump` (its exports with
ordinal, hint, RVA and name). An export's stack counts its kernel32 calls
at the host's C bound (64 KB, docs/cabi.md §7) where it can trap, since a
trap writes its line through `WriteFile`.

### 3.5 `--debug`: DWARF in the PE file

`mote build --debug --host windows-x86_64` puts the image's DWARF 5
(docs/debug.md §14.1, the same builder and encoder as the Linux images',
`host_dbg_build`) in the PE file itself, as MinGW's toolchain does: a
section per DWARF section after the image's own, named as on ELF
(`.debug_abbrev`, `.debug_info`, `.debug_str`, `.debug_line`,
`.debug_line_str`, `.debug_aranges`), mapped (each has an RVA, which
`SizeOfImage` counts) and `MEM_DISCARDABLE | CNT_INITIALIZED_DATA |
MEM_READ`. A section name has 8 bytes in its header, so a longer one is
`/N`, N the offset of the name in the COFF string table; the string table
follows the COFF symbol table (`PointerToSymbolTable`), after the last
section's bytes: a symbol per function (type `DT_FCN`) and per static,
storage class external, its section and offset (docs/pe.md §2). The
addresses in the DWARF are the image's at its `ImageBase`; a debugger
slides them by where the loader put the image, as for any image with
`DYNAMIC_BASE`. Without `--debug` the file is byte for byte what it was.

**Decision**: DWARF rather than CodeView in a PDB: the builder and the
encoder are the other hosts' (docs/dwarf64.md), `mote debug --dump` reads
it back with the same reader (`src/dwarf64_read.c` finds a PE's sections
by name), and the debuggers that read DWARF read it in a PE (gdb, lldb,
LLVM's tools: MinGW's images are this layout). A PDB is a different format
for Visual Studio's debuggers, which no part of Mote speaks.

Checked: `llvm-dwarfdump --verify` (Xcode's, LLVM 19) finds no error in
small, types and the web server (test/debug/host.sh); binutils' `objdump
-h` reads the file as `pei-x86-64` with the sections `DEBUGGING`, and gdb
16 on the x86-64 Linux box reads its DWARF from the PE file (`info line
main`: line 38 of small.mt at the image's address of main; `info
functions`), by hand on 2026-11-28. **No debugger runs the program on the
test VM**: Windows Server ships no debugger (WinDbg and cdb come with the
Debugging Tools for Windows, and read PDBs, not DWARF; gdb and lldb for
Windows come with MSYS2 or LLVM's installer), and nothing may be installed
there.

## 4. The runtime

### 4.1 The OS primitives

`src/x64_rt.c`'s and `src/x64_threads.c`'s helpers are written against a
few Linux system calls. On Windows `x64_em_syscall` emits a call of a
helper standing for each (`x64_win_os_call`), which keeps the system
call's contract — arguments in rdi, rsi, rdx, r10, r8, r9, the result or
−error in rax, every general register but rax, rcx and r11 kept (no XMM register holds a value across a helper's call) —
so those helpers are one source for both hosts:

| system call | primitive | over |
|---|---|---|
| `write(fd, buf, n)` | `__mote_w_write` | `WriteFile`; fd 0–2 `GetStdHandle`'s, else a handle |
| `exit_group(s)`, `exit(s)` | `__mote_w_exit`, `__mote_w_exit_thread` | `ExitProcess`, `ExitThread` |
| `mmap(0, n, …)` | `__mote_w_mmap` | `VirtualAlloc(MEM_RESERVE \| MEM_COMMIT, PAGE_READWRITE)` |
| `mprotect(a, n, PROT_NONE)` | `__mote_w_mprotect` | `VirtualFree(MEM_DECOMMIT)`: a guard; any other protection `VirtualProtect(PAGE_READWRITE)` |
| `munmap(a, …)` | `__mote_w_munmap` | `VirtualFree(MEM_RELEASE)` |
| `mincore(a, n, vec)` | `__mote_w_resident` | `K32QueryWorkingSetEx`'s Valid bit, 64 pages a call |
| `clock_gettime(MONOTONIC)` | `__mote_w_clock` | `QueryPerformanceCounter` over its frequency |

Any other system call in the runtime is an error naming it
(`x64_win_os_call`). `mote prof`'s sampler has a Windows source of its
own (§4.7); its dump is `src/x64_prof.c`'s, through these primitives.

### 4.2 `_start`

The PE entry is called with rsp 8 past a multiple of 16: it aligns rsp,
calls `SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX |
SEM_NOOPENFILEERRORBOX)` (a fault ends the process rather than wait for a
click on a dialog), installs the unhandled-exception filter (§4.3) and
`SetThreadStackGuarantee(32 KB)` (room for the filter's line after a
stack overflow), then does what the Linux `_start` does (docs/x64.md
§6.1) with these Windows steps: no argc/argv (`hal.host.ARGS` stays
zero; os.env reads the command line, §5.6); a test image's selected test
is the command line's second word (`x64_win_test_arg`); the data stacks'
mapping (§4.5); a TLS slot (§4.6); the vectored exception handler (§4.3)
when there are data stacks, threads or `--check-roots`; `--check-roots`'
main-stack bounds from the TEB (§4.5); the console control handler (§4.4).
main's status ends the process through `ExitProcess`.

### 4.3 Traps, guards and faults

A trap (`__mote_trap`) writes its line to stderr and ends the process
with 128 + reason, as on Linux. The **vectored exception handler**
(`__mote_veh`, the Linux SIGSEGV handler's code with a Win64 entry,
`emit_sigsegv_helper`) runs before any frame's handler: an access
violation whose address (`ExceptionInformation[1]`) lies in a data
stack's guard is the trap `stack` naming the stack; a stack overflow
(`STATUS_STACK_OVERFLOW`, which Windows raises when a stack's guard page
is hit) names the thread's stack, or main's in a `--check-roots` image;
anything else is `EXCEPTION_CONTINUE_SEARCH`, so that the frames'
handlers (system DLLs use them) see it. A fault no handler takes reaches
the **unhandled-exception filter** (`__mote_fault`): one line,

    mote: fault: exception 0xc0000005 at 0x00007ff6c3a51077

then the statics (`--statics`) and the process's end by
`TerminateProcess` with status 128 + the POSIX signal the exception
stands for (an access violation or a stack overflow 11, an illegal
instruction 4, a division by zero 8, a breakpoint 5, anything else 6),
so that `mote run` and the corpus read a fault as they read one on the
other hosts.

### 4.4 Signals: the console's control events

`_start` registers `__mote_ctrl` with `SetConsoleCtrlHandler` when the
program binds an `#[isr(SIG)]` fn. Windows runs the handler on a thread of
its own for each event; `__mote_ctrl` maps the event to its signal, takes
the **handlers' lock** (an SRW lock in `.bss`, its owner's thread id
beside it), runs the `#[isr]` fn, lets the lock go, posts a completion of
no operation to the completion port in `WAKE_PORT` (when os.iocp made
one), and returns TRUE (FALSE for an event the program does not handle:
Windows's default ends the process). Since the handler does not
interrupt the program's thread, masking is that lock:
`__mote_sigmask(0)` (`cli`, `mask`) takes it unless this thread holds it
already (and says so), `__mote_sigmask(1)` (`sei`, `unmask`) lets it go,
so a `Critical<T>`'s section and the executor's test of its ready mask
keep a handler out as they keep an ISR out on a part. The executor's wait
lets the lock go for the `GetQueuedCompletionStatusEx` alone (os.iocp,
§5.2): a handler that ran meanwhile, or before, has its completion in the
port, and the wait returns at once — no wake is lost.

A program that handles SIGINT first clears the "ignore Ctrl+C" flag
(`SetConsoleCtrlHandler(NULL, FALSE)`): a process inherits that flag from
its parent as a POSIX process inherits SIG_IGN across exec (the test VM's
ssh sessions start everything with it set), and with it set Windows calls
no handler for Ctrl+C; a program that binds `#[isr(SIGINT)]` asks for the
signal, and its children inherit the cleared flag.

**A signal from another process.** The console delivers its events only
to the processes attached to it, all of them (§5.5), and has none for
SIGTERM that a program can send. So `_start` also makes, for each
handled signal, an auto-reset event named `Local\mote-signal-PPPPPPPP-NN`
(the process id in 8 hex digits from the TEB, the signal in two decimal
digits; `Local\` is the session's namespace) and registers a wait on it
(`RegisterWaitForSingleObject`, `WT_EXECUTELONGFUNCTION`) whose callback
is `__mote_ctrl` itself with the console event the signal stands for as
its argument (a wait callback takes its context in rcx, as a console
handler takes its event): a pool thread runs the handler exactly as the
console's thread would, lock, wake and all. os.sys's `kill` sets the
event (§5.5). Two sends before the callback runs are one, as two POSIX
signals before delivery are.

### 4.5 Data stacks, main's stack, stack probes

Data stacks are reserved as on the other hosts (docs/host.md §13.1), one
mapping with a guard above each stack — but **committed**: Windows has
no `MAP_NORESERVE`, and committing on demand from the exception handler
would leave the kernel's own writes into a page nothing touched yet
failing (`ReadFile` or `recv` into a fresh growing array gives
`ERROR_NOACCESS`, not a fault the handler sees). So the reservation costs
commit charge, not memory: Windows backs a committed page on its first
touch, and the high-water mark of `mote test` (`__mote_stacks`) reads the
working set. A guard is decommitted (`MEM_DECOMMIT`), so a touch is an
access violation (§4.3).

Main runs on the stack the OS gave it, `SizeOfStackReserve` of the PE
header; Windows grows a stack only through the guard page below what it
has committed, a page at a time, so **a frame of a page or more probes
its pages** from the top before rsp moves (`X64_WIN_PROBE`, 4080 bytes:
`mov rax, rsp; lea r11, [rsp - F]; loop: sub rax, 4096; cmp qword [rax],
0; cmp rax, r11; ja loop`), as MSVC's `__chkstk` does. (Without it a
frame skips the guard page and its first store is an access violation
the kernel cannot even report: the exception frame would be pushed into
the same uncommitted pages, test/windows/probe.mt.) `--check-roots`
keeps main on that stack too (switching to a stack of its own would hide
it from the kernel's exception dispatch): `SizeOfStackReserve` is the
frames' bound (docs/host.md §13.2) plus the guarantee and 64 KB, and
`__mote_stack` is `{DeallocationStack, it + 4096, StackBase}` from the
TEB, for `__mote_root_where`; Windows's own guard page raises the stack
overflow that names main's stack.

### 4.6 Threads

`__mote_thread_spawn` allocates the block (the program's statics after
the header, from the template) and the data stacks with `VirtualAlloc`,
and starts the thread with `CreateThread(…, stack, __mote_thread_entry,
block, STACK_SIZE_PARAM_IS_A_RESERVATION, …)`: the stack is the OS's, a
reservation of the descriptor's size with its guard page. The handle goes
into the slot (offset 64), and the slot's tid is 1 while it is joinable.
The TLS base is a slot of the TEB's `TlsSlots` (`TlsAlloc` in `_start`;
its gs offset, 0x1480 + 8 × slot, in `.bss`): `x64_emit_tls_base` reads
`mov rd, [rip + off]; mov rd, gs:[rd]`, 0 in main's thread and in any
thread Windows makes (a console handler's). `__mote_thread_entry` (the
start routine, rcx the block) stores the block in its slot, notes its
stack's ends from the TEB, calls the entry and ends through
`__mote_thread_exit`: the result and state into the slot, a byte to the
notify handle when thread.blocking gave one, `ExitThread`. std.thread
joins by `WaitForSingleObject` on the handle and closes it (§5.7).

### 4.7 `mote prof`: a timer thread

Windows has no SIGPROF and no perf_event_open, and a thread cannot be
interrupted in place by a handler; what it has is another thread that
suspends one and reads its registers. So `mote prof --host
windows-x86_64` (the timer source, docs/prof.md §2.5) builds a profiling
image whose `__mote_prof_start` (`emit_prof_start`, src/x64_win.c):

1. commits the sample buffer (`VirtualAlloc`, 64 MiB of commit charge,
   backed as it is written; a refusal is `mote: prof refused c` and
   status 125, as on Linux);
2. puts main's thread in the **thread table** (`.bss`, 64 entries: the
   thread id, its stack's ends from the TEB, `DeallocationStack` and
   `StackBase`, its own handle from `DuplicateHandle`, the cycles it had
   run at the last tick, and its credit); each `#[thread]` worker adds
   itself the same way first thing (`__mote_prof_thread`, from
   `__mote_thread_entry`);
3. starts the **sampler thread** (`CreateThread`, 64 KB of stack,
   `THREAD_PRIORITY_TIME_CRITICAL`).

The sampler first measures how many cycles `QueryThreadCycleTime` counts
in 2 ms of its own running (it spins on `QueryPerformanceCounter`):
1/HZ of CPU time is that × 500 / HZ cycles, a **period**. Then, on a
high-resolution waitable timer (`CreateWaitableTimerExW` with
`CREATE_WAITABLE_TIMER_HIGH_RESOLUTION`, a plain one where that is
refused) set to 1/HZ each round, it looks at every thread of the table:
the cycles it ran since the last tick go to its credit, and a thread
whose credit reaches a period is sampled, the credit less a period kept
(at most a period, so a thread is sampled at most once a tick and never
in a burst). So a sample stands for 1/HZ of the thread's CPU time, as
ITIMER_PROF's do, and a thread that waits takes none. A sample:
`SuspendThread`, `GetThreadContext` (`CONTEXT_CONTROL | CONTEXT_INTEGER`:
rip, rsp, rbp), the record of docs/prof.md §2.1 written as the Linux
handler writes it (the word at rsp as lr, the task pointer and its tag,
the frame-pointer chain), `ResumeThread`. The suspended thread's stack is
read only within the ends the table holds — lr only when rsp lies in
them, each frame record only when it does — so a frame pointer that a
system DLL used as a register is never followed out of the stack, and
the sampler cannot fault. The sampler takes no lock a suspended thread
could hold: its calls are the kernel's.

The dump is docs/prof.md §3's, with Windows's EVENT 5 (`SuspendThread`
in the table's header), MAIN main's thread id, and CPU_US from
`GetProcessTimes`; before it writes, it stops the sampler (the stop flag,
then `WaitForSingleObject` on its thread, at most 2 s). A run stopped by
`--until` ends on the Windows machine by its runner (`TerminateProcess`),
which writes no samples, so the spin leg of test/prof/run.sh is skipped
there.

**The rate.** A sample stops the thread while the sampler reads it: on
the test VM about 30 µs (the suspension crosses the hypervisor, an IPI to
the thread's vCPU and back), so 1000 samples a second cost the line
counter +3.2 % (best of 15) and +3.8 % (median), over task 84's 3 %, and
500 a second +1.8 % and +1.4 %. **Decision**: the default rate on Windows
is 500 Hz (`PROF_RATE_DEFAULT_WIN`); `--rate` asks for any other, as on
the other hosts. (test/prof/overhead.sh runs natively only; these were
measured by hand on the VM, the two images run 15 times interleaved from
PowerShell, each with its standard handles redirected, test/prof/results.md.)

Measured on the test VM (4 vCPUs, 2026-11-28): the line counter 100.0 %
in count_newlines (348 samples at 500 Hz over 0.75 s of CPU, 464 a
second; at 1000 Hz 673 to 3 211); the HTTP server's tasks section with
the 8 serve instances and `(executor) the wait call: os.iocp.wait`;
threads.mt's two workers named, main with nothing but its own few
samples.

## 5. std.os on Windows

### 5.1 Errors

An error is `errno_of`'s: the POSIX error a Win32 or Winsock code means,
by **Linux's numbers** (`ERROR_FILE_NOT_FOUND` and `ERROR_PATH_NOT_FOUND`
are `ENOENT` 2, `ERROR_ALREADY_EXISTS` `EEXIST` 17, `WSAEWOULDBLOCK`
`EAGAIN` 11, `WSAECONNREFUSED` `ECONNREFUSED` 111, …), so that a program
compares with `sys.ENOENT` on every host and a test prints the same lines
on all of them; a code with no POSIX name keeps its value plus 0x10000.

### 5.2 The wake source: an I/O completion port

`os.iocp`'s `Iocp` is os.wake's `Source` on Windows. The executor sleeps
in one `GetQueuedCompletionStatusEx` on the port (128 entries, the timer
queue's next deadline as its timeout in milliseconds, rounded up), and
each completion completes its operation. What a task waits for is
readiness, as on kqueue and epoll: std.os makes its non-blocking calls
itself and on `WSAEWOULDBLOCK` arms the socket. Winsock has no readiness
call that completes on a port, but the driver under it, AFD, has:
`IOCTL_AFD_POLL` (0x12024) on a handle of `\Device\Afd` (opened by
`NtCreateFile` and associated with the port, key 1) completes, through
the port, when the socket allows what was asked — `AFD_POLL_RECEIVE |
ACCEPT` for reading, `AFD_POLL_SEND` for writing, and always
`DISCONNECT | ABORT | LOCAL_CLOSE | CONNECT_FAIL`. It is how libuv, mio
and wepoll wait for sockets on Windows. Each poll is issued by
`NtDeviceIoControlFile` with the operation's user data as its APC
context, which the port gives back as the completion's OVERLAPPED
pointer: the waiting task's waker crosses the kernel in it. The poll's
`IO_STATUS_BLOCK` and `AFD_POLL_INFO` are the kernel's until it completes:
48 bytes per slot of os.wake's table (`POLLS`, in `.bss`). `cancel` is
`NtCancelIoFileEx`; a cancelled poll still completes, so cancel takes
the port's completions (completing the others) until its own has come,
and a slot is never completed by a stale one. `submit` is the readiness
sources' `ENOSYS`: `hal.host.wake_ring()` is false, and std.os takes its
readiness paths. `wait_fd` (no executor) is `WSAPoll` on the one socket.
A file is read and written on the spot, as on kqueue and epoll.

### 5.3 Files, directories, maps

A path crosses as UTF-16 (`MultiByteToWideChar` from the caller's
UTF-8). `open` turns open(2)'s flags into `CreateFileW`'s access
(`O_APPEND` is `FILE_APPEND_DATA` alone: every write at the end) and
disposition, sharing read, write and delete (so a file may be removed
while open, as on POSIX); a directory opened as a file is `EISDIR`.
`read` and `write` try `recv`/`send` first and take `ReadFile`/`WriteFile`
on `WSAENOTSOCK`; `pread`/`pwrite` are `ReadFile`/`WriteFile` at an
OVERLAPPED's offset with the file's position put back; `close` tries
`closesocket`, then `CloseHandle`. A directory is read by
`FindFirstFileW`/`FindNextFileW` on `PATH\*` (its first entry kept for the
first `dir_next`); a map is `CreateFileMappingW` and `MapViewOfFile`
(`PAGE_WRITECOPY`/`FILE_MAP_COPY` for a copy-on-write one), the mapping's
handle closed at once. `pipe` is `CreatePipe`, neither end inherited.

### 5.4 Sockets

Winsock is started once (`WSAStartup(2.2)`). A socket is `WSASocketW`
with `WSA_FLAG_NO_HANDLE_INHERIT`, non-blocking (`FIONBIO`). `reuse_addr`
does nothing: Windows binds a port again while its old connections wait
out TIME_WAIT without it, and its own `SO_REUSEADDR` lets a second socket
take a port in use. A non-blocking connect under way (`WSAEWOULDBLOCK`)
is `EINPROGRESS`; a datagram cut to its buffer (`WSAEMSGSIZE`) is its
buffer's length; there is no `SIGPIPE` to avoid.

### 5.5 Processes and signals

`start_process` builds a command line from argv, each argument quoted as
`CommandLineToArgvW` and the C runtime read it back, and calls
`CreateProcessW` with no application name (the program is found as the
command line's first word is: this program's directory, the system's,
`PATH`, with `.exe` added), the child's standard handles given and
inherited for the call alone, and this program's environment. The process
handle is kept in a table of 64 (`CHILDREN`), so that `waitpid` gets the
exit code after the process is gone; its status is a wait status: the
code's low byte << 8, or a signal — the one `kill` ended it with, or the
one an exception code stands for (§4.3). `kill` of this process runs the
runtime's console handler (`CTRL_HANDLER`) on a thread of its own, as
Windows runs it, and waits for it, so the handler has run when `raise`
returns; with no handler the process ends with 128 + sig.

`kill(0, sig)`, the process group, is the console's control event,
`GenerateConsoleCtrlEvent(CTRL_C_EVENT or CTRL_BREAK_EVENT, 0)` for SIGINT
or SIGBREAK: every process attached to this console gets it, this one too
(asynchronously: Windows runs the handlers on threads of their own); a
process without a handler for it ends as Ctrl+C ends one
(`STATUS_CONTROL_C_EXIT`, a wait status of SIGINT). SIGTERM is the
console's close, which no program can send: `EINVAL`. **Decision**: the
console's events stand for the group, not for one process, because that
is what they reach: Ctrl+C can be sent only to the whole console
(`dwProcessGroupId` 0), and Ctrl+Break to a group only where the target
was created leading one (`CREATE_NEW_PROCESS_GROUP`), which a parent is
not to its child.

`kill` of another process sets that process's event for the signal
(§4.4) when it has one — a Mote program that handles the signal — and
its handler runs there; this is how test/os/windows/sigexec.mt's and
sigterm.mt's children signal their parent. Otherwise the process is ended
with `TerminateProcess(128 + sig)`, POSIX's default action for the three
signals. `block_signals` and `unblock_signals` do nothing (§4.4).

A console's events need the program to have a console of its own when
they are sent to its group: `test/windows/runner.ps1` starts each image
with `CreateNoWindow` (a hidden console shared with its children only);
the plain path of §6.1 does not (its image writes to the ssh session's
handles directly), so test/os/run.sh runs `windows/sigbreak.mt` through
the runner alone.

### 5.6 The command line and the environment

`os.env`'s Windows file splits `GetCommandLineW`'s line once, at the
first call, into UTF-8 in statics (96 KB, 1024 arguments), as
`CommandLineToArgvW` and the C runtime split it: argument 0 up to the
next quote if it starts with one, else up to a blank; then blanks
separate, a quote opens or closes a quoted stretch (two quotes in one
give a quote), 2n backslashes before a quote are n and the quote counts,
2n + 1 are n and a quote that is text, other backslashes are text.
`get(name)` is `GetEnvironmentVariableW`; `envp()` is 0 (a child gets
this program's environment).

### 5.7 Clocks, threads, the rest

The monotonic clock is `QueryPerformanceCounter`, the wall clock
`GetSystemTimePreciseAsFileTime`; `sleep_ns` is `Sleep` (rounded up);
the CPU time `GetProcessTimes`, the resident set the working set
(`K32GetProcessMemoryInfo`). std.thread parks in `WaitOnAddress` and
wakes with `WakeByAddressSingle`, joins by the handle, counts the CPUs
with `GetActiveProcessorCount(ALL_PROCESSOR_GROUPS)`. thread.blocking's
pipe is a pair of connected loopback sockets (`sys.socket_pair`), since
the port waits on sockets and not on pipes: the write end is a blocking
socket that is not overlapped, so the runtime's `WriteFile` at the
thread's end writes it. `random` is `BCryptGenRandom` with the system's
preferred generator.

## 6. Running on a Windows machine

There is no Windows on the development machine, so `mote run` and `mote
test` for windows-x86_64 go through `[run] container` of mote.toml, else
the environment's **`MOTE_WINDOWS`** (for every other x86-64 host
`MOTE_CONTAINER_AMD64`), a command line run with `/bin/sh -c` as a
container's is (docs/host.md §10). `test/windows/remote.sh` is that
command for a Windows machine reached by ssh:

    MOTE_WINDOWS='sh /path/to/mote/test/windows/remote.sh {image}'

with `MOTE_WIN_HOST` (the ssh destination, default `mote-win`),
`MOTE_WIN_SSH` (the ssh command, e.g. `ssh -F FILE`) and `MOTE_WIN_DIR`
(default `C:\mote`). Every PE image imports, so `MOTE_CONTAINER_DYNAMIC`
plays no part.

### 6.1 The plain path

`remote.sh` copies the image (`scp -r` of a directory of the run's own,
`run-PID-TIME`, so that the run has a directory, the image as `NAME.exe`)
and runs it there over ssh: PowerShell (the machine's ssh shell) starts
it through `Diagnostics.ProcessStartInfo` with the arguments as one
command line, which `remote.sh` quotes as `CommandLineToArgvW` reads it
back and carries in base64 (PowerShell 5.1's own passing of a native
command's arguments loses quotes), its standard handles the session's;
the directory is removed and the run's exit status is the script's. A
stopped run (`--until`, ^C) is stopped there too: the trap ends the image
by its directory. (Not the image over the session's stdin: Windows's
sshd hands a PowerShell child at most 64 KB of it.) A run costs two ssh
sessions, 2.5 s on the test VM, PowerShell's start most of it.

### 6.2 The fast path

`sh test/windows/runner.sh start` opens one ssh session that runs
`runner.ps1` (passed as `-EncodedCommand`: no file left behind, no
execution policy met) and forwards this machine's `127.0.0.1:PORT` to the
runner's (`MOTE_WIN_PORT`, default 50731). With `MOTE_WIN_PORT` set,
`remote.sh` runs through `winrun.c` (built on the spot by `$CC`): one TCP
connection a run, `"MWR1"` and four length-prefixed strings (the image's
name, the command line's tail, the run's stdin, the image), answered by
frames (stdout, stderr, the exit code, the runner's error). The runner
runs the image in a directory of its own, pumps its stdout and stderr as
they come, and ends it when the client goes away. A run costs about
0.2 s. `runner.sh stop` ends the runner by the id it wrote to `MOTE_WIN_DIR\runner-PORT.pid` (Windows's sshd leaves a closed session's processes running), then the session.

## 7. Not written yet

- A CodeView/PDB for Visual Studio's debuggers: `--debug` writes DWARF
  (§3.5), which gdb, lldb and LLVM's tools read; no debugger runs on the
  test VM (none ships with Windows Server).
- `mote prof --until` on Windows writes no samples: the runner ends the
  image by `TerminateProcess` (§4.7).
- A Mote DLL is one-threaded and installs no exception handler, as a
  `.so` is (docs/export.md §11.3); a variadic C function (printf) is not
  called with Win64's floats-in-both-registers rule (no `extern "C"`
  declaration is variadic).
- A child's wait in the completion port; IPv6; files read and written
  through the port (overlapped `ReadFile`).
- Not yet run after the C imports, the DLL, `--debug`, mote prof and the
  signals (2026-11-28): a whole `./test/run.sh` to its end (the run was
  stopped in the host corpus's `--check-roots` legs, 132 steps passed; its
  four failures were three goldens since re-recorded, debug:host, hw:host
  and windows, which pass alone, and hw:selftest's wall-clock timing of
  the RP2350's self-test dry run, under the load of another suite, which
  none of this work touches), and `test/host_corpus.sh windows-x86_64`
  with `CHECK_ROOTS=1` (the plain leg passes: 307 programs, 99 simulator
  cases, 252 std tests).
- `os.dir` on a reparse point names it a link; symbolic links are not
  created or followed otherwise.

## 8. Tests

- `test/windows/run.sh` (`./test/run.sh`'s `windows`): hello's size
  against bench/gates.txt's `win_hello` (≤ 4 KB; 3 072 bytes), `mote
  size`'s table and pe_dump's read-back against `expected/hello.size.txt`,
  llvm-readobj's view of the same file against `expected/hello.readobj.txt`
  (when an llvm-readobj is there: the independent reader in place of
  dumpbin, which needs Visual Studio), the prologue of a frame that probes
  (`probe.mt`) and a thread's TLS read through gs; with `MOTE_WINDOWS`, on
  the machine: hello, main's status, an errno (`EBADF` 9, as on Linux),
  `--statics`, a trap, a fault (128 + 11), a data stack's guard, a
  recursion into main's stack (a fault; with `--check-roots` the trap
  naming the stack), and the large frame; `small.mt` built `--debug`, its
  DWARF sections and COFF symbols read back (`expected/debug.size.txt`);
  `lib/winlib.mt` as a DLL, its summary, read-back and header
  (`expected/winlib.lib.txt`); and on the machine `cimport/` (C functions
  of ucrtbase, user32, ws2_32 and kernel32 with three callbacks: qsort's,
  qsort_s's with its fifth argument on the stack, CopyFileExW's progress
  routine of nine arguments), `bindgen/` (use c.wincrt) and the DLL beside
  `lib/use`'s image that imports it (its trap's 129) and called from
  PowerShell's P/Invoke (`lib/pinvoke.ps1`).
- `test/host/shared/win/` (the import table of two DLLs and a thunk's
  unwind record), `err_win/`, `err_win_names/`; `test/types/ok_link.mt`,
  `err_link_place.mt`, `err_link_arg.mt`.
- `test/debug/host.sh`: llvm-dwarfdump `--verify` of small, types and the
  web server built for windows-x86_64, and `mote debug --dump` of small
  against `expected/small.windows-x86_64.txt`.
- `test/prof/run.sh`'s windows-x86_64 leg: the line counter over 95 % in
  count_newlines, the HTTP server's serve instances and wait call, the two
  workers named, the raw samples read back (§4.7).
- `test/unit/test_pe.c`: the writer, the parser and the dumper on
  hand-made images (an EXE, a DLL with exports and relocations, extra
  sections with long names and a COFF symbol table, corrupt and truncated
  files).
- `test/ir/host_import_win.mt`: a Win64 import of ten words through the
  verifier (its limit was eight, which os.iocp's eleven-word
  `NtCreateFile` broke in every verified build).
- `test/os/run.sh`, `test/threads/run.sh`, `test/testing/host/run.sh`,
  `test/host_corpus.sh windows-x86_64` (with `CHECK_ROOTS=1` too) and
  `bench/goose/run.sh`: their windows-x86_64 legs through `MOTE_WINDOWS`,
  each skipped with a line without it. On the test VM (2026-11-28): the
  corpus's 307 programs built and run with none failing, its 99 simulator
  cases with 226 expectations, `mote test` on std's 19 test directories
  (252 tests), the same counts as linux-x86_64's on the x86-64 box, and
  425 runs and test directories alike under `--check-roots`; test/os's 14
  programs (with sigexec, sigterm and sigbreak, §5.5) and std.os's 32 tests (`windows/proj`), test/threads's 9
  programs plain and checked, and the 17 Goose ports at their small size
  against Goose's lines.
- `test/windows/echo.sh` (`./test/run.sh`'s `windows:echo`): the echo
  server under IOCP (§5.2), `test/windows/echo`, server and client in one
  image (the server starts itself again as the client): 10 000 connections
  at once, none refused, every echo right three times, 0 % CPU over 2 s
  idle, a working set ≤ 16 MB, the code ≤ 32 KB;
  `test/windows/echo.results.txt` (10 676 KB, 28 525 B of code).
