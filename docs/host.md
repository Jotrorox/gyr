# Host manifests — the specification of `src/host.c`

This file is the spec of host manifests, the OS boundary schema, the
64-bit host front-end plumbing (Phase 4, task 68), the lowering of the
boundary's calls (§9), what `mote build`, `mote size`, `mote run` and
`mote sign` do for a host (§10, §11; tasks 70, 81, 82; `host_*`,
`build_host`, `size_host`, `cmd_run` with `--watch` and `cmd_sign` in `src/driver.c`,
`elf64_print_segments` in `src/elf64.c`, `macho_print_segments` in
`src/macho.c`), of signals as a host's interrupts (§16, task 74:
`check_signal_isrs` in `src/host.c`, the vectors' numbers in
`src/opt.c`, `src/a64_rt.c`'s handlers, `__mote_sigmask` and
`__mote_sigreturn`), of `opt = "speed"` on the AArch64 backend (§17, task
77: `src/opt_speed.c`, the selector's folds, the allocator's weights by
loop depth, `bench/kernels/`), and of data stacks, the root checks and the guard pages
on a host (§13, tasks 72 and 73: the host's reservations in `src/stacks.c`, its tops in
`src/ir_lower.c`, the sites `roots_check` keeps in `src/roots.c`, the
`root_check` intrinsic, and `src/a64_rt.c`'s `_start`, `__mote_root_check`,
`__mote_root_where`, `__mote_sigsegv`, `__mote_stacks` and the main stack's
bound; the high-water marks of `mote test` in `src/driver.c`), of
the process built-ins and the arguments (§9.1, §10.1: `hal.host`'s `exit`,
`mem_u8`, `mem_word`, `addr`, `addr_of` and `ARGS`, `src/a64_rt.c`'s
`__mote_exit` and `_start`'s argc, argv and envp), and of what a host
changes for the executor and std.os (§14: the host family's files,
docs/exec.md §16, docs/os.md), and of what threads take of a host (§18:
the thread model, the TLS register, the manifests' thread calls; the
rest is docs/threads.md), and of shared libraries a program imports from
(§19, task 83: `[c] shared` in `src/cabi.c`, `LIBS` and `loader` in
`src/host.c`, the link's decision and `mote run`'s dynamic container in
`src/driver.c`, the dynamic ELF of `src/elf64.c` with
`elf64_print_dynamic`, the Mach-O's libraries and flat binds in
`src/macho.c` with `macho_print_dynamic`). The code follows this
file; when they disagree, the code is wrong or this file is changed first,
in the same commit.

A host manifest is Mote source: the module `hal.hosts.NAME` in the
standard library (`std/hal/hosts/NAME/`). It states a hosted OS target's
facts as constants whose types come from `hal.host` (`std/hal/host/host.mt`),
and it declares the host's kernel boundary (raw syscalls on Linux, typed
dynamic-library imports on macOS). Adding a host target is writing a
manifest; nothing in `src/` changes.

`std/hal/hosts/` holds host manifests and nothing else: every module whose
name starts `hal.hosts.` is taken for one (the target prelude in
`resolve.c`, the two-manifests check of `host_check`, `mote host list`'s
directory walk), so a second module there, or a submodule of one, would be
a second manifest. Code for a host that is not its manifest lives
elsewhere: the hosted Linux HAL of Phase 4 task 80 (`OutputPin` and
`InputPin`, `SpiBus`, `I2cBus`, `UartTx`/`UartRx` over character devices)
is `hal.linux`, `std/hal/linux/` (docs/hal_linux.md); the operating system's own API is `std.os` (`std/os/`,
docs/os.md), and a module's files for one OS are its `NAME.macos.mt`,
`NAME.linux.mt` (§14).

## 1. Selecting a host

A host is selected in one of two ways:

- On the command line: `--host NAME` (e.g. `--host linux-aarch64` or
  `--host macos-aarch64`). Hyphens in `NAME` are normalized to underscores
  when resolving the module directory (`linux-aarch64` →
  `hal.hosts.linux_aarch64`, `macos-aarch64` → `hal.hosts.macos_aarch64`).
  Both forms are accepted identically.
- In `mote.toml`: `[target] host = "linux-aarch64"`.

`--target` (a bare-metal device) and `--host` (an OS host) are mutually
exclusive; specifying both is a usage error.

When a host is active:

- `front_end()` loads `hal.hosts.<mod_name>` instead of `hal.devices.<target>`,
  and the modules' files of the host's family: its OS's, else every
  host's (§14, docs/manifest.md §19).
- `types_set_ptr_size(8)` sets pointers, `usize`, and `isize` to 64 bits
  (8-byte aligned).
- The host module acts as the target prelude in `resolve.c`, just as a
  device module does for bare-metal targets.
- After `comptime_run()`, `host_check()` reads `HOST`, `CAPS`, `SIGNALS`,
  and `SYSCALLS` or `IMPORTS` into `p->host_mf` (`struct host_manifest`)
  and validates them.

`mote check --manifest --host NAME FILE.mt` prints the host table.

`mote host list [FILE.mt]` enumerates every host directory under
`std/hal/hosts/`, checks its manifest, and prints its name, architecture,
ABI, executable image format, capability tier, and capability set. When
`FILE.mt` is given, it also checks `FILE.mt` against each host and prints
either `checks` or the first error.

## 2. Schema (`std/hal/host/host.mt`)

`hal.host` defines the shared vocabulary of all host manifests:

| type | purpose |
|---|---|
| `HostArch` | `AArch64`, `X86_64` |
| `HostOs` | `Linux`, `MacOS`, `Windows` |
| `AbiKind` | `Aapcs64`, `Aapcs64Darwin`, `SysV64`, `Win64` |
| `ImageKind` | `Elf64`, `MachO64`, `Pe64` |
| `LinkMode` | `Static`, `Dynamic` |
| `BoundaryKind` | `Syscall`, `Import` |
| `WakeKind` | `IoUring`, `Epoll`, `Kqueue`, `Iocp` |
| `ThreadModel` | `Clone3`, `Pthread`, `CreateThread` |
| `CpuFeatures` | baseline and optional CPU feature names (`neon`, `crc32`, `aes`, `sha2`, `atomics`, …) |
| `Host` | host identity, ABI, image format, supported link modes, boundary kind/library, `loader` (the dynamic loader a dynamic image names, §19), `page_size`, `va_bits`, `data_stack_bytes`, `tls_reg`, `reserved_reg`, wake kinds, thread model, CPU features |
| `Syscall` | `{ name, nr, args }` entry in a raw-syscall host's `SYSCALLS` table |
| `Import` | `{ name, lib, args }` entry in an import-boundary host's `IMPORTS` table |
| `SharedLib` | `{ name, file }` entry in `LIBS`: the file a short name of `[c] shared` stands for (§19.1) |
| `SignalVec` | `{ name, num, catchable }` signal number entry in `SIGNALS`: the host's vector table, the names an `#[isr(SIG)]` fn may handle (§16) |
| `HostCaps` | tier-3 host capabilities (`ram_bytes`, `fpu32`, `fpu64`, `simd`, `mmu`, `os`, `threads`, `net`, `fs`, `gpu`, `datastacks`) |
| `Fd` | `affine struct Fd { pub raw: i32 }` — linear/affine file descriptor handle with `fd_from_raw`, `fd_raw`, and `fd_into_raw` |
| `Errno` | `pub struct Errno { pub code: i32 }` |
| `Prot`, `MapFlags` | `mmap`/`mprotect` protection and mapping bitflags (`PROT_NONE`, `PROT_READ`, `PROT_WRITE`, `PROT_EXEC`) |

Because `Fd` is `affine`, passing an integer where a `Fd` is expected is a
type error, and using a `Fd` after a consuming operation such as
`sys_close(fd)` is rejected by the affine checker.

## 3. Checked-in hosts

### 3.1 `linux-aarch64` (`std/hal/hosts/linux_aarch64/`)

- **`manifest.mt`**: `AArch64`, `Linux`, `Aapcs64`, `Elf64`, link modes
  `[Static, Dynamic]`, `BoundaryKind.Syscall`, 4 KiB page (`4096`),
  `va_bits: 39` (the smallest AArch64 Linux kernel configuration in wide
  use: the data stacks' reservations must fit in half of it, §13.1; the
  build machine's own width, `host_va_bits()` from `/proc/cpuinfo`, is
  not the target's and is not used for that), 256 MiB virtual
  `data_stack` reservation per checked data stack, TLS register
  `tpidr_el0`, wake `[IoUring, Epoll]`, `ThreadModel.Clone3`, baseline CPU
  features `[neon, crc32, aes, sha2, atomics]`, Linux `SIGNALS`
  (`SIGINT=2`, `SIGSEGV=11`, `SIGPIPE=13`, `SIGALRM=14`, `SIGTERM=15`,
  `SIGCHLD=17`, `SIGPROF=27`), `MAP_*` flags, and Linux `Errno` constants.
- **`syscalls.mt`**: 57 `SYS_*` constants and `SYSCALLS: [Syscall; 57]`
  following Linux `asm-generic/unistd.h` (AArch64), plus typed
  `#[intrinsic]` wrappers (`sys_read`, `sys_write`, `sys_openat`,
  `sys_close`, `sys_mmap`, `sys_munmap`, `sys_mprotect`, `sys_socket`,
  `sys_clock_gettime`, `sys_nanosleep`, `sys_getrusage`,
  `sys_epoll_create1`, `sys_epoll_ctl`, `sys_epoll_pwait`, `sys_exit`,
  `sys_exit_group`, and std.os's (docs/os.md §2): `sys_fsync`,
  `sys_unlinkat`, `sys_mkdirat`, `sys_fcntl`, `sys_pipe2`, `sys_dup3`,
  `sys_fstat`, `sys_getdents64`, `sys_bind`, `sys_connect`,
  `sys_accept4`, `sys_getsockname`, `sys_getsockopt`, `sys_setsockopt`,
  `sys_sendto`, `sys_recvfrom`, `sys_clone`, `sys_execve`, `sys_wait4`,
  `sys_rt_sigprocmask`, …, and std.thread's `sys_futex` and
  `sys_sched_getaffinity`, docs/threads.md §5, §6, and hal.linux's
  `sys_ioctl`, docs/hal_linux.md §2) and the C structs they take (`EpollEvent`,
  `Rusage`; `hal.host.Timespec`). A path is `&u8`, the first byte of a
  NUL-terminated copy (`sys_openat`, `sys_unlinkat`, `sys_mkdirat`,
  `sys_execve`).

### 3.2 `macos-aarch64` (`std/hal/hosts/macos_aarch64/`)

- **`manifest.mt`**: `AArch64`, `MacOS`, `Aapcs64Darwin` (`x18` reserved by
  Darwin), `MachO64`, link modes `[Dynamic]` (Apple Silicon prohibits
  static userland binaries), `BoundaryKind.Import` against
  `/usr/lib/libSystem.B.dylib`, 16 KiB page (`16384`), `va_bits: 47`,
  256 MiB virtual `data_stack` reservation per checked data stack, TLS register `tpidrro_el0`,
  wake `[Kqueue]`, `ThreadModel.Pthread`, baseline CPU features
  `[neon, crc32, aes, sha2, atomics]`, Darwin `SIGNALS` (`SIGCHLD=20`),
  Darwin `MAP_*` flags, and Darwin `Errno` constants.
- **`imports.mt`**: 63 typed `libSystem` entries in `IMPORTS: [Import; 63]`
  (`read`, `write`, `open`, `close`, `lseek`, `pread`, `pwrite`, `fstat`,
  `opendir`, `readdir`, `closedir`, `mmap`, `munmap`, `mprotect`, sockets,
  `pipe`, `dup2`, `fcntl`, `ioctl`, `posix_spawn`, `waitpid`, pthreads,
  `exit`, `_exit`, signals, `clock_gettime`, `nanosleep`, `kqueue`,
  `kevent`, `sysctlbyname`, `getenv`, `arc4random_buf`, `unlink`, `mkdir`,
  `rmdir`, `fdopendir`,
  `setitimer`, `gettimeofday`, `getsockname`, `getsockopt`, `getrusage`,
  `fsync`, the `posix_spawn_file_actions_*`, `__error`: errno's address,
  which the lowering of a `Result<_, Errno>` reads, §9, …), `VARIADIC`
  (open, fcntl, ioctl: §9), the C structs the wrappers take (`Kevent`,
  `Rusage`), plus typed `#[intrinsic]` wrappers: std.os's macOS half
  rests on them (docs/os.md §2: with task 74 also `sys_fstat`,
  `sys_mkdir`, `sys_rmdir`, `sys_fdopendir`, `sys_readdir`,
  `sys_closedir`, `sys_sendto`, `sys_recvfrom`, `sys_sigprocmask`). A path
  crosses as `&u8`, the first byte of a NUL-terminated copy (`sys_open`,
  `sys_unlink`, `sys_mkdir`, `sys_posix_spawn`).

### 3.3 `linux-x86_64` (`std/hal/hosts/linux_x86_64/`)

The x86-64 table (`syscall_64.tbl`, 64 entries) with the same wrappers as
linux-aarch64's over its own numbers, so that std.os's Linux file
(`sys.linux.mt`, shared by both Linux hosts, §14) type-checks on it;
struct stat's `st_size` is at 48 on both, and clone's argument order,
which differs after the stack, does not matter to a fork's zeros. What
differs and std.os uses is in the manifest: x86-64's packed `struct
epoll_event` (`epoll_event`, `epoll_data`) and its `O_DIRECTORY`
(`LINUX_O_DIRECTORY`), docs/x64.md §1. The x86-64 backend (task 69,
docs/x64.md) runs everything the AArch64 hosts run: the executor on
io_uring or epoll, the arguments, signal handlers, threads, data stacks
as reservations and `--check-roots`.

### 3.4 `windows-x86_64` (`std/hal/hosts/windows_x86_64/`)

Task 92 (docs/windows.md): `X86_64`, `Windows`, `Win64`, `Pe64`, link
modes `[Dynamic]`, `BoundaryKind.Import` against kernel32.dll (with
ntdll, ws2_32, bcrypt and the API set of `WaitOnAddress` in `IMPORTS`),
4 KiB pages, `va_bits` 47, wake `[Iocp]`, `ThreadModel.CreateThread`,
the console's control events as `SIGNALS` (SIGINT 2, SIGBREAK 21,
SIGTERM 15). Its wrappers return the Win32 functions' own results (no
`Result<_, Errno>`: Win32 reports failure in too many ways for §9's
rule), and its plain functions `errno_of`, `sys_read` and `sys_write`
give std.os POSIX errnos by Linux's numbers. The x86-64 backend calls
its imports with Win64's registers and shadow space (docs/windows.md §2)
and writes a PE32+ image (§3 there); `extern "C"` functions of any DLL
(`[c] shared`, `LIBS`, `#[link]`, §19.1), `#[c_callback]` fns through
Win64 thunks, and DLLs of Mote code (`build --lib`) are docs/windows.md
§2.1, §2.2 and §3.4.

## 4. `tools/syscall2mote`

`tools/syscall2mote.c` is a standalone C11 tool (built by `tools/build.sh`
into `build-tools/syscall2mote`) that generates Mote `SYS_*` constants and
a `SYSCALLS: [Syscall; N]` array from Linux kernel tables:

```sh
build-tools/syscall2mote /usr/include/asm-generic/unistd.h [NAME...]
build-tools/syscall2mote --abi 64 arch/x86/entry/syscalls/syscall_64.tbl [NAME...]
```

It understands `#define __NR_<name> <expr>` (including macro references and
`+`/`-` offsets, skipping non-syscall sentinel macros such as
`__NR_arch_specific_syscall` and `__NR_syscalls`) as well as `.tbl` files
(`nr abi name entry`, selecting `common` plus the requested `--abi`,
default `64`). Optional trailing `NAME...` arguments filter the emitted
syscalls.

## 5. `mote.toml` host configuration

In addition to embedded project tables, `mote.toml` accepts these host
configuration keys (`src/comptime_io.c`, `struct project_cfg` in
`src/resolve.h`):

```toml
[target]
host = "macos-aarch64"   # mutually exclusive with [target] device
opt = "speed"            # "size" | "speed"
link = "dynamic"         # "static" | "dynamic"
wake = "epoll"           # "io_uring" | "epoll" | "kqueue" | "iocp": one the manifest lists

[std]
features = ["net", "fs"]   # or a table of a module's features: { net = ["tls"] } (docs/tls.md §1)

[run]
container = "none"       # a command mote run shells out to (§10)
container_dynamic = "…"  # the same for a dynamic image (§19.4)

[c]
shared = ["m", "z"]      # the shared libraries a program imports from (§19.1)

[threads]
max = 8          # docs/threads.md §5.1: the slots
workers = 4      # or "cores"
queue = 256      # each type's queue

[cpu]
require = ["neon", "aes"]

[bench]
runs = 5
tolerance = 3
```

`[cpu] require` names CPU features the build assumes (docs/simd.md §9):
those of the host's arch join `comptime cpu.require(F)`'s, every function
is compiled with them, and `_start` refuses a CPU without one (status
126). A feature must be one the host's `CpuFeatures` gives, or `sse2`
(x86-64's baseline) or `dotprod` (AArch64's), which it does not list.

`[target] wake` (task 75) picks the executor's wake source among those
the manifest's `wake` lists (docs/os.md §3.4): its first by default
(io_uring on linux-aarch64), `"epoll"` for a kernel without io_uring.
`--wake NAME` on the command line wins over it. A name that is no wake
kind is the toml pass's error; one the host's manifest does not list is
`host_check`'s, at the key (test/uring/badtoml/).

`[bench]` (task 71) is mote bench's (docs/tools.md §2.9): `runs`, the
counted runs of each bench (default 5, at most 100; `--runs N` overrides
it), and `tolerance`, the most a bench's spread may be, in percent (`3` or
`"3%"`, 1 to 100; default 5); over it, the bench is refused as noisy.
Any other key is an error.

## 6. Validation (`src/host.c`)

`host_check()` checks that:

1. `HOST` exists, has type `hal.host.Host`, and has a non-empty name, a
   power-of-two `page_size` (≥ 4096), valid `va_bits` (32..57), a positive
   `data_stack_bytes` aligned to `page_size`, at least one `LinkMode`, and
   at least one `WakeKind`.
2. When `boundary == BoundaryKind.Syscall`, `SYSCALLS` is present and has
   no duplicate names. When `boundary == BoundaryKind.Import`, `boundary_lib`
   is non-empty and `IMPORTS` is present with no duplicate names; an
   optional `VARIADIC` names only IMPORTS entries, each with at most its
   `args` fixed arguments (§9).
3. `SIGNALS` has no duplicate signal names.
4. `CAPS` exists and is converted to Mote's capability bitmap
   (`caps_of_host`, tier 3 in `src/deps.c`).

`host_va_bits(const struct host_manifest *h)` returns `h->va_bits`, except
on Linux hosts where it probes `/proc/cpuinfo` (`address sizes: ... virtual`)
and returns the detected virtual address width when present (in 36..57).

## 7. 64-bit front-end, C ABI, and IR rules

When targeting a 64-bit host (`TARGET_PTR_SIZE == 8` / `p->host_mf != NULL`):

- **Pointer width**: `usize`, `isize`, references, and raw pointers are
  64-bit with 8-byte alignment (`types_set_ptr_size(8)`).
- **Data stacks**: `src/stacks.c` aligns data stacks to `TARGET_PTR_SIZE`
  (8 bytes on 64-bit hosts, 4 on 32-bit targets, 1 on 16-bit AVR).
- **64-bit floating point (`f64`)**: `src/types.c` (`c_repr`), `src/ir.c`
  (scalar type, `%.17g` immediate printing, `IR_CAST` verification), and
  `src/ir_lower.c` (decimal literals, static initializers, constant folding,
  `f32 ↔ f64` and up to 64-bit integer ↔ float casts) accept `f64` whenever
  the host exposes `fpu64`.
- **C ABIs (`src/cparse.c`)**: adds `"lp64"`, `"aarch64"` (unsigned `char`,
  LP64, 16-byte `long double`), `"sysv64"` (signed `char`, LP64, 16-byte
  `long double`), and `"win64"` (signed `char`, LLP64 where `long` is 4
  bytes and pointers are 8 bytes). `c_align` in `src/types.c` selects
  `"lp64"` when `TARGET_PTR_SIZE == 8`.
- **IR verification**: `verify_func()` in `src/ir.c` treats host targets as
  flat memory-mapped address spaces (`v.mapped = 1`).

## 8. Tests

- `test/host/linux_aarch64.mt` — `mote check --manifest --host linux-aarch64`
- `test/host/macos_aarch64.mt` — `mote check --manifest --host macos-aarch64`
- `test/host/err_fd.mt` — type error passing raw integer where `Fd` is required
- `test/host/err_fd_use_after_close.mt` — affine error closing `Fd` twice
- `test/host/err_target_host.mt` — error passing both `--target` and `--host`
- `test/host/f64_ir.mt` — 64-bit `usize` and `f64` IR lowering + verification
- `test/host/toml_host/` — `[target] host` and Phase 4 `mote.toml` tables
- `test/host/pool_link.mt` — a pool link is its width's bytes on a
  64-bit host, not a pointer's (the AArch64 backend once stored it as
  eight, over the pool's length)
- `test/host/image.sh` — the images end to end (§10, §11): hello's sizes
  against bench/gates.txt, `readelf -l` and `otool -l` goldens, the
  Mach-O run natively and its signature, `mote sign`, `mote run`'s
  status, `[run] container`, and with `MOTE_CONTAINER` the Linux images
  in a container; test/host/run.sh runs it
- `test/testing/host/run.sh` — `mote test` on the hosts (docs/tools.md
  §2.8), `./test/run.sh`'s `host:test`; `test/host_corpus.sh` — the
  native corpus (§12), its `host_corpus`
- `test/unit/test_a64_forms.c` — every instruction form of the AArch64
  encoder (`src/a64_enc.c`, through which every word the backend emits
  goes, its fixups re-encoded too): a table that calls each entry point
  of `src/a64_enc.h` in each of its forms (both widths, every FP size and
  NEON arrangement it takes, the shift and extend kinds, sp and zr, the
  offsets' ends; 1337 rows, 259 entry points) beside the assembly it
  means. `test/a64/objdump.sh` (not in the suite; skipped without LLVM)
  assembled that text with llvm-mc and committed llvm-objdump
  `--no-print-imm-hex`'s listing of the object as `test/a64/forms.objdump`;
  the suite's `unit:a64_forms` checks, without LLVM, that each row's word
  is the word LLVM's assembler made of its text, that `a64_disasm` prints
  what llvm-objdump printed (its preferred aliases: `mov` for a move
  wide, an ORR from zr, `orr` and `ins` of vectors and `umov` of a word;
  `sbfiz`/`ubfiz`; `cinv`/`cneg`; `lsl` for the extend that changes
  nothing beside sp; system registers by their upper-case names), and
  that every entry point of the header is called by some row. adrp's rows
  go to the assembler as `.inst` words (a page address needs a linker);
  their decoding is still llvm-objdump's.
- `test/unit/test_sign.c` — the ad hoc signature (§11) of a fixed Mach-O
  against `test/sign/adhoc.txt`: the superblob byte for byte, and the
  lines `codesign -dv --verbose=4` and `codesign -d -r-` printed of the
  same image when `test/sign/fixture.sh` made the fixture on a Mac
  (identifier, CodeDirectory version, size, flags, hash count, page size,
  executable segment, its SHA-256 and the CDHash) checked against the
  superblob on any machine; the image verified, signed again to the same
  bytes, renamed, tampered with. `fixture.sh` (not in the suite; on an
  Apple Silicon Mac only) runs the image, has codesign verify and read it
  and writes the fixture (`UPDATE=1`) or compares it.
- `test/host/variadic.mt` — open's mode on the stack on Darwin (§9);
  `test/ir/host_exit.mt` — `exit`, `mem_u8`, `mem_word`, `addr` (§9.1);
  `test/host/args_linux.mt`, `args_macos.mt`, `args_none.mt` — `_start`
  keeps argc, argv and envp only for a program that reads them (§10.1);
  `test/host/watch.sh` — `mote run --watch` (§10.2);
- `test/os/` — std.os and the executor on the hosts (docs/os.md §8)
- `test/host/run.sh` — `mote host list` (the four hosts, and a program
  checked against each), hyphen/underscore parity, 64-bit `cparse` ABIs,
  and `tools/syscall2mote` end-to-end check; `./test/run.sh` runs it as
  `host`

## 9. The boundary's calls

A host manifest's `#[intrinsic] pub fn sys_NAME(…)` (any `#[intrinsic]`
function of a `hal.hosts.*` module whose name starts with `sys_`) is a
call across the OS boundary. `src/ir_lower.c` (`host_call`) lowers it to
one of two IR built-ins (docs/ir.md §4), the facts from the manifest:

- on a Syscall host, `intrinsic syscall.NAME(nr, w0, …)`: `nr` is the
  number of the SYSCALLS entry named `NAME` (an error when there is none),
  at most six words;
- on an Import host, `intrinsic import.SYM(w0, …)`: `SYM` is the C name of
  the IMPORTS entry named `NAME` (its `symbol` without the Mach-O leading
  underscore), at most eight words (twelve on Windows: a Win64 call passes
  the fifth on on the stack, docs/windows.md §2).

Every argument becomes `i64` words: an integer or `bool` extended by its
own signedness; a slice (`&[u8]`, `&mut [u8]`) its address and its length,
two words; a struct of exactly one integer field (`Fd`, `Errno`, `Prot`,
`MapFlags`), by value or by reference, that field; any other reference
(`&mut u8`, `&mut [i32; 2]`, a struct) its address. Anything else (`Str`,
which has no NUL terminator, a function) is an error naming the wrapper,
and so is a result type other than those below. The
number of words must equal the entry's `args`, or the call is an error that
names both. (No manifest's wrapper takes a `Str` any more: every path is
`&u8`, task 74; the refusal stays for a manifest that would.)

The built-in gives the raw `i64` result (x0, rax). The lowering makes it
the declared result: an integer by `cast`; a one-field struct its field;
unit nothing; a `Result<T, Errno>` (T unit, an integer or a one-field
struct) is

- on a Syscall host Err when the word, unsigned, is at least −4095 (the
  kernel's −errno), the errno its negation;
- on an Import host Err when the word is −1, or, for a T narrower than 64
  bits (C's `int`), when its low 32 bits are −1 (the Ok value is then
  those 32 bits sign-extended); the errno is the `i32` at the address
  libSystem's `__error()` gives, itself `intrinsic import.__error()`, so
  the manifest's IMPORTS must have an `__error` entry. (A libSystem call
  that returns its error code instead of −1, as the pthread functions do,
  is not a `Result<_, Errno>` wrapper.)

The backends expand the built-ins: AArch64 moves the words to x0–x5 and
the number to x8 and issues `svc #0`, or moves them to x0–x7 and calls
through the import's bound pointer (its library from the IMPORTS entry,
else the manifest's `boundary_lib`); x86-64 moves the words by a parallel
move into rdi, rsi, rdx, r10, r8, r9 with the number in rax and issues
`syscall`, or into the SysV argument registers (the seventh and later on
the stack) with al = 0 and calls through the import's GOT slot
(docs/x64.md §5). Both treat the built-ins as calls (caller-
saved registers clobbered). Darwin passes a variadic argument on the
stack: an Import host's manifest lists its variadic imports in
`VARIADIC: [Variadic; N]` (`hal.host.Variadic { name, fixed }`, checked
against IMPORTS by `host_check`), and on Darwin the AArch64 backend
passes an import's arguments after its `fixed` ones in the caller's
outgoing area, 8 bytes each from `[sp]` (`a64_import_fixed`), the rest
in registers (test/host/variadic.mt: open's mode at `[sp]`). Before,
open's mode went in x2, where Darwin does not look, and a file it
created got whatever mode the stack held. Linux passes variadic
arguments as the others; so does the SysV x86-64 ABI.

### 9.1 The process built-ins (`hal.host`)

`hal.host` (std/hal/host/host.mt) declares what a hosted program needs
of its own process beyond the manifest's calls, lowered by
`src/ir_lower.c` (`intrinsic_call`) only for a host:

- **`exit(status: i32) -> never`**: the IR built-in `exit` (docs/ir.md
  §4), then `trap unreachable`. The process ends as when main returns,
  from any depth: the AArch64 backend calls `__mote_exit`, which in a
  `mote run --statics` image writes the statics first (§10), then
  `exit_group` on Linux and libSystem's `_exit` on macOS; the x86-64
  backend's `__mote_exit` does the same (docs/x64.md §6.3). std.os's `process.exit` and the
  executor's end (docs/exec.md §16) are it. A part's backend refuses it.
- **`mem_u8(addr: usize) -> u8`, `mem_u32(addr: usize) -> u32`,
  `mem_word(addr: usize) -> usize`**: loads from memory the OS gave the
  process (argv's and envp's strings; an io_uring's rings, docs/os.md
  §3.4, where `mem_u32` is the one 32-bit load an index the kernel moves
  needs), or within a slice `addr` gave (std.str's `eq` and `find` on a
  host, docs/stacks.md §8.2, at any alignment, which a host's loads
  take): a `cast` of the address to a reference and a `load`, no
  built-in. Nothing can be stored through them.
- **`wake_ring() -> bool`**: whether the program's wake source is
  io_uring (docs/os.md §3.4): `--wake`, else `[target] wake`, else the
  manifest's first `wake` kind (`host_check` chooses it,
  `host_manifest.wake_sel`; a kind the manifest does not list is an
  error naming those it does). A constant: like `exec.event.exec_full()`
  (`exec_full_cond`), an `if` on it lowers only the branch the program
  takes. `mote size --host` prints the choice for a program that runs
  the executor: `wake source: io_uring`, `wake source: epoll (the
  fallback)`.
- **`addr(b: &[u8]) -> usize`, `addr_of<T>(r: &T) -> usize`**: an
  address as the OS takes it in an array of pointers (posix_spawn's
  argv): a `cast`; a number, through which nothing can be reached.
- **`size_of<T>() -> usize`**: T's bytes in its layout (`type_layout`),
  an immediate; a type with no fixed size is refused at the call (std.gpu
  sizes a buffer of T and copies one T into its mapping by it,
  docs/gpu.md §5.3).
- **`prof_gpu() -> bool`**: whether `mote prof --gpu` built the image
  (`program.prof_gpu`), a constant as `wake_ring()` is: std.gpu's frame
  lines (docs/gpu.md §7) fold away in any other build.
- **`static var ARGS: [usize; 3]`**: argc, argv and envp (§10.1).
- **`view<T>(owner: &T, addr: usize, len: usize) -> &mapped [u8]`,
  `view_mut<T>(owner: &mut T, …) -> &mut mapped [u8]`**: `len` bytes the
  OS mapped at `addr` as a slice (os.mmap's maps, docs/os.md §9): a `cast`
  of the address to a reference to `[u8; 1]` in the mapped space and a
  `mkslice` of it, no built-in; `owner` is evaluated and dropped, and is
  what root inference roots the slice at, interior (docs/roots.md §5).
- **`view_as<E, T>(owner: &T, addr: usize, count: usize) -> &mapped [E]`,
  `view_mut_as<E, T>(owner: &mut T, …) -> &mut mapped [E]`**: the typed
  form, `count` values of E (a type of fixed size: a gpu struct, a
  number, a simd) at `addr`, both type arguments written; the same cast
  and `mkslice`, rooted the same way. std.gpu's buffers as slices
  (`gpu.values`, `values_mut`, docs/gpu.md §11).
- **`static var HANDLED: u64`**: the signals the program handles, bit
  n − 1 for signal n, which `_start` stores only when the program reads
  this static (os.wake's sources do, docs/os.md §3.2a), as it does `ARGS`
  (§16).
- **`Timespec`** (`c`: seconds and nanoseconds), what `clock_gettime`,
  `nanosleep` and `kevent` take on both AArch64 hosts.

## 10. Images, `mote build`, `mote size`, `mote run`

For a host program (`--host NAME` or `[target] host`) the driver runs the
whole pipeline and the host's backend: `a64_build` (docs: `src/a64.h`) for
an AArch64 host, `x64_build` (docs/x64.md) for an x86-64 one, which make
the same image record (`struct a64_image`); for windows-x86_64 the x86-64
backend writes a PE32+ executable, `NAME.exe` (task 92, docs/windows.md §3). `[target] opt =
"speed"` selects the backends' speed mode, `[target] link = "dynamic"` a
dynamic ELF (which a program that imports gets anyway, and `link =
"static"` refuses for it, §19), `--debug` symbols, `--check-roots` the root checks and guard pages (§13).

- **`mote build FILE`** writes the executable, named as the program
  without `.mt` (a project as its directory, `.` and `..` as the
  directory they name) in the current directory, or `-o PATH`, mode 0755: a
  static ELF64 on Linux (no `.interp`, no dynamic section, no section
  headers without `--debug`; one `PT_LOAD` for text and rodata, a second,
  read-write, only when the program has data or bss, and
  `PT_GNU_STACK`), a Mach-O on macOS (`__PAGEZERO`, `__TEXT`, `__DATA`
  for the imports' bound pointers and the statics, `__LINKEDIT` with the
  bind opcodes and the ad hoc signature of §11; written to a sibling file
  and renamed, so the kernel never sees a cached signature of an earlier
  file at that path). It prints one line: the path, the host, the image
  kind and its bytes. With `--asm` it prints the listing instead
  (`a64_print_asm`, `x64_print_asm`), and writes the file only with `-o`;
  an AArch64 listing's instructions read as `llvm-objdump -d
  --no-print-imm-hex` prints them (§8, `test_a64_forms`).
  `async fn main` runs on the hosted executor (§14, docs/exec.md §16) on
  every host that builds images.
  `fn main() -> u8` gives the process's exit status: `_start` ends in
  `exit_group` with it on Linux, and returns it to dyld on macOS; a
  `fn main()` exits 0.
  The AArch64 backend starts a static of a page (`HOST.page_size`) or more
  on a page, as C's linkers do: a `read(2)` into a misaligned buffer costs
  the kernel more (bench/simd/notes.md). A `.bss` static's address is
  only known after the layout, so `realign_bss` (src/a64_out.c) lays the
  section out again then, its size grown by the padding.
- **`mote size FILE`** prints the backend's table (functions, statics,
  sections, the image's bytes), the image kind and its bytes, and the
  image read back: for ELF64 its type, machine, entry and program headers
  (`elf64_print_segments`, as `readelf -l`), for Mach-O its header, its
  `LC_SEGMENT_64` commands with their protections and the names of the
  other load commands (`macho_print_segments`, as `otool -l`). hello is
  349 bytes as a static ELF for linux-aarch64 and 16 768 bytes as a
  Mach-O (bench/sizes.md). The Mach-O's figure is that of the file `mote
  build` writes by default, signed with its name (§11). bench/size.sh's
  AArch64 column (task 79) is the five bench programs ported to a host
  (`bench/host/`) against the same in C (`bench/c/host/`, no libc) by
  clang -Os and ld.lld: `mote size --host linux-aarch64`'s text, rodata
  and data against the ELF's `.text`, `.rodata` and `.data`, recorded in
  bench/sizes.md, not gated.
- **`mote run FILE [-- ARGS…]`** builds the image into a fresh directory
  under `$TMPDIR` and runs it with ARGS (which the program reads through
  std.os.env, §10.1; `test/os/args.mt` on both AArch64 hosts), then
  removes it; the program's
  exit status (or 128 + the signal that ended it, which mote run then
  names on stderr: `mote: run: the program was ended by signal N (NAME)`,
  so it is not taken for main's status) is `mote run`'s. When
  the host is the machine mote runs on (macOS or Linux on AArch64, Linux
  on x86-64) the image runs natively. Otherwise `[run] container` of
  mote.toml, else the environment's `MOTE_CONTAINER` (for an x86-64 host
  `MOTE_CONTAINER_AMD64`: on an Apple silicon Mac an amd64 container under
  QEMU user mode, `podman run --rm --init --platform linux/amd64 -v
  {dir}:/w:ro localhost/busybox:amd64 /w/{name}`), is a command line
  mote runs with `/bin/sh -c`: `{dir}` in it
  is replaced by the directory holding the image, `{name}` by the image's
  file name and `{image}` by its path; when it names neither `{name}` nor
  `{image}`, the image's path is appended; then each argument, quoted for
  the shell. So a podman machine runs a Linux image with `container =
  "podman run --rm --arch arm64 -v {dir}:/w:ro docker.io/library/busybox
  /w/{name}"`, and a `docker exec` or `limactl shell` command with the
  temporary directory shared is given the image's path. With neither, or
  with `container = "none"`, `mote run` is an error. `[run] container`
  holds at most `CFG_CONTAINER_MAX` − 1 (511) bytes, a longer one an
  error (test/uring/longrun/); the command with its arguments has at most
  `RUN_CMD_MAX` (8192) bytes. A container command
  should run the image under an init (`podman run --init`, `docker run
  --init`): the image is the container's process 1 otherwise, which the
  kernel does not end by a signal it has no handler for, so a stopped run
  (below) would leave it running in the container's machine. Where the
  image is local, `--pull=never` saves a registry round trip a run (with
  podman's `--arch arm64` one is made every time). A linux-aarch64
  program that runs the executor makes an io_uring (docs/os.md §3.4),
  which Docker's and podman's default seccomp profiles refuse, and an
  SELinux host's container label too: the suite's `MOTE_CONTAINER` is
  `podman run --rm --init --pull=never --security-opt seccomp=unconfined
  --security-opt label=disable -v {dir}:/w:ro docker.io/library/busybox
  /w/{name}` (a program built `--wake epoll`, or one with no executor,
  needs neither).

  `--until TIME` (ns, us, ms, s or min) is the run's wall-clock limit:
  the image runs in a process group of its own, which at the limit gets
  SIGTERM (which a container's client passes on to its image), then after
  5 s (`RUN_TERM_MS`) SIGKILL; `mote run` says so and exits 124.

  `--statics` (AArch64 hosts; `HOST_OPT_STATICS`, `__mote_statics` in
  src/a64_rt.c): the image writes, when main returns and when a trap ends
  it (after the trap's line), the bytes of its writable sections to
  stderr as one line, `mote: statics HEX`; `mote run` reads the run's
  stderr (at most `RUN_STATICS_MAX`, 1 MB), passes the rest of it on, and
  prints that line static by static on stdout, `static    @NAME  BYTES`
  in hex, in the backend's table's order (the names are `mote size --sim`'s
  on a part). So a host run shows what the simulator's `expect mem` reads
  (test/host_corpus.sh, §12). A run that ends otherwise (a signal, the
  limit) wrote none, which is an error.

### 10.1 The arguments and the environment

`_start` keeps argc, argv and envp in `hal.host.ARGS` — on Linux from the
initial stack (argc at `[sp]`, argv after it, envp after argv's NULL), on
macOS from dyld's call of the entry as `main(argc, argv, envp, apple)`
(x0, x1, x2) — **only in a program that reaches `ARGS`**: the AArch64
backend finds the static `hal.host.ARGS` among the image's (`args_sym`,
src/a64.c) and emits the stores before anything else in `_start`; a
program that never reads its arguments has no `ARGS` and no such code
(`test/host/args_linux.mt`, `args_macos.mt` with them, `args_none.mt`
and `hello.mt` without). std.os.env reads the strings where the OS left
them (`mem_word`, `mem_u8`, §9.1; docs/os.md §6). The x86-64 backend's
`_start` keeps them the same way (docs/x64.md §6.1).

### 10.2 `mote run --watch`

`mote run --watch FILE [-- ARGS…]` builds and runs the program as `mote
run` does, then watches its source files — every file of its modules
that are not the standard library's, and its mote.toml — for a change
of their modification time, looking every `RUN_WATCH_MS` (100 ms), at
most `RUN_WATCH_MAX` (256) files (one more is a line saying it is not
watched). While the program runs, a change stops it (its process group:
SIGTERM, then after `RUN_TERM_MS` SIGKILL, as `--until` does) and builds
and runs it again; once it has ended, mote prints `mote: run: exit N;
watching K files for a change` and waits for one. A change is named,
`mote: run: FILE changed: building again`; a build that fails is reported
and watched the same way. SIGINT or SIGTERM to mote stops the program
and mote, whose status is then 128 + the signal. `test/host/watch.sh`
(`./test/run.sh`'s `host:watch`) runs a copy, edits it and sees the
second run, on each AArch64 host that runs here, every wait bounded
(test/timeout.sh).

## 11. `mote sign`

Apple silicon refuses to run an unsigned arm64 binary, so `mote build`
signs every Mach-O it writes ad hoc (`src/sign.c`: `LC_CODE_SIGNATURE`, a
CodeDirectory of SHA-256 hashes of every 4 KB page, the superblob in
`__LINKEDIT`). The identifier is the file's name, as codesign gives it:
the backend signs the image as the last part of the path its file will
have, which the driver gives `a64_build` (`mote build` the file it writes,
`mote size` the name `mote build` would give it, so the two count the
same bytes, `mote run` and `mote test` their temporary files' names;
`a.out` when there is none). **`mote sign FILE`**
signs an existing Mach-O again (one whose signature was removed, or that
another tool changed) through a sibling file and a rename, keeping its
mode, with the file's name as the identifier, then reads the signature
back, verifies it and prints the summary
(`macho_verify_signature`): identifier, CodeDirectory, CDHash. A file that
is not a 64-bit Mach-O is an error. `--identity` (a developer certificate)
is refused: it is not in Phase 4.

## 12. The native corpus (`test/host_corpus.sh`)

Phase 4 task 79's Done line ("every Phase 1–3 test that is not
ISA-specific runs natively … with the expected output") is
`test/host_corpus.sh MOTE ROOT [HOST]`, run by `./test/run.sh` as
`host_corpus`, on macos-aarch64 natively on an Apple silicon Mac and on
linux-aarch64 natively on Linux on AArch64 or in the container
`MOTE_CONTAINER` names (§10); a host that can run neither way is skipped
with a line. For each host:

1. every program of the golden suite (the selection of
   test/rv_corpus.sh) is built for the host and run, `mote run --statics
   --until 2s`: a fault (an end by a signal) fails, a trap of the
   program's own is counted by reason, and a run still going at the limit
   is counted as the simulator's runs to their `--until` are;
2. every simulator case (`# mote: sim PROG.mt`) whose program builds for
   the host runs with its part-independent expectations: `expect stop
   break`, `expect resets N` (a trap or none), the AVR's trap word's
   reason code, and `expect mem` of a static's bytes, through `--statics`
   by name (from the case's part's `mote size --sim` table) at the same
   offset;
3. `mote test` on every test directory of std/ (docs/tools.md §2.8).

Everything not run is counted by its reason, none silently: a part's
registers, pins, vectors or HAL; a capability a host does not have
(cores, DMA, the program construct's engines, accelerated traits);
cycle
counts, times and stimuli of a script; the simulator's pins, UART, log
and devices; an address that is no static; a static laid out otherwise
with 8-byte `usize` and references; a case whose golden expects the
simulator to fail. With `CHECK_ROOTS=1` (as `./test/run.sh` runs it)
every run of the first two halves is made again from a `--check-roots`
build (§13), and must end alike: the same trap or none, the simulator
case's expectations met again (a program's statics may differ in padding
that a stack temporary's bytes filled, which a fresh stack holds as
zeros); and every test directory of the third passes again under
`mote test --check-roots`. The programs of `test/host/roots/` run into a
guard on purpose and are counted apart (§13.4).

## 13. Root checks and guard pages without a simulator (task 72)

On a part the simulator's write hook watches every store against the
regions the compiler states (docs/sim.md §9.3, docs/avr.md §9); a host has
no simulator. `--check-roots` (`mote build`, `size`, `run`, `test` for a
host) is its replacement: the image checks its own stores and guards its
own stacks, on both backends (the x86-64 one's helpers in docs/x64.md
§6.5).

### 13.1 Data stacks on a host: reserved address space (tasks 72, 73)

A host's manifest has `CAPS.datastacks`, so growing arrays (docs/stacks.md)
are placed, coloured and bounded as on a part: the stack assignment, the
one-on-top rule, the counts and the proven stacks are docs/stacks.md's,
unchanged. What differs is the backing (task 73): on an AArch64 host each
data stack is a **reservation** of address space with a guard at its
growing end, so that growth needs no compare at all: the bound is the
guard.

- **The reservation.** A checked stack (docs/stacks.md §4.3: an array on
  it is unbounded) reserves `[memory] data` (in B, KB, MB or GB, at most
  `DS_HOST_RESERVE_MAX`, 1024 GB, `data = "1024 GB"`), else the
  manifest's `data_stack` (256 MiB on both AArch64 hosts), rounded up to
  the host's page: **each** checked stack the whole of it, not a share of
  one region. A proven stack reserves its need, and a pinned stack its
  size (docs/stacks.md §11.1), as on a part. There is no per-stack
  figure: a stack is numbered by the colouring, which moves as the program
  changes, so a key naming stack 2 would silently name other arrays
  tomorrow; an array that needs less says so with `max =` (its stack is
  then proven and reserves its need), and a program that needs more
  raises `[memory] data` for all its checked stacks. `mote size --stacks`
  shows each stack's reservation.
- **The guard** above each stack is `PROT_NONE`, G bytes: the host's page
  (4 KiB on linux-aarch64, 16 KiB on macos-aarch64), or, when an element or
  a header of an array of the program is larger, that rounded up to the
  page, so that no element straddles a guard: every byte a push or a
  declaration stores lies in its stack's reservation or in its guard.
  The stacks and their guards are laid out end to end as docs/stacks.md §5
  lays out guards (each stack's end against its guard, its guard on a
  G-byte boundary); a data stack grows up, so its guard is above it (the
  main stack's, which grows down, is below it, §13.2).
- **No compare.** No push and no declaration compares the top with a
  limit (`ds_checked` is false on an AArch64 host; `mote size --checks`
  lists no data-stack check): the first store past a reservation is a
  store into its guard, which faults. A push compares the length only for
  elements of no bytes, which never move the top (with 2³² − 1), and when
  the stack's reservation holds more elements than the view's N (below:
  `[memory] data` above 1 GiB with elements of fewer than 4 bytes), with N.
- **Tops** are `usize` offsets from the base of the reservations' mapping
  (a part's are `u16`: its region has at most 65 535 bytes, a host's
  more); the IR's `@ds.topK` has that type (`ds_tty` in
  `src/ir_lower.c`). The array's length is a `u32`: the view is `[T; ..N]`,
  N the most elements of T 1 GiB (`DS_HOST_REGION_MAX`) holds and at least
  65 536 (`gview_host_len`), so its length is four bytes (a capped array's
  length is four bytes above 65 535 elements, docs/stacks.md §7) and its
  size fits a `u32`. Task 71's ports hold up to 128 M elements on one
  stack (bench/goose/sum.mt); the length was a `u16` until then, and a
  push past 65 535 trapped.
- **The mapping.** The reservations are no static of the image. `_start`
  maps all of them, with their guards, in one `mmap` (`PROT_READ |
  PROT_WRITE`, `MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE`), so a page is
  committed when it is first touched and an untouched reservation costs no
  memory and no commit charge (Linux does not count a `MAP_NORESERVE`
  mapping against its overcommit limit; macOS commits anonymous memory as
  it is touched anyway), keeps its base and size in `__mote_ds`, and makes
  each guard `PROT_NONE`; a failed `mmap` is the trap `stack`. One mapping,
  not one per stack: the address space each stack gets is the same, and
  the tops stay offsets from one base, so the lowering, `--check-roots`'
  `__mote_root_where` (§13.3) and a pinned pool's instances need nothing
  new; the IR's `global @ds.region` reads the base from `__mote_ds`. So
  `mote run --statics` shows no region.
- **A guard hit** is task 72's trap report (§13.2), in **every** build of
  a program with data stacks, not only a `--check-roots` one: `_start`
  installs `__mote_sigsegv` on its alternate signal stack whenever it maps
  data stacks (without it, growth past a reservation would end the process
  by a bare SIGSEGV or SIGBUS, which names nothing):

      mote: trap: stack: data stack 0 ran into its guard page

  then the statics (`--statics`) and exit 128 + 9.
- **The address space.** The reservations and their guards together must
  fit in half the host's user address space, 2^(`va_bits` − 1) bytes,
  `va_bits` the manifest's `HOST.va_bits`: 39 on linux-aarch64 (the
  smallest AArch64 Linux kernel configuration in wide use, 4 KiB pages
  and three levels of tables: 512 GiB a process; a kernel with more takes
  the image as it is) and 47 on macos-aarch64. The other half is left to
  the image, its libraries, main's stack and the program's own mappings.
  Past it, an error at `[memory] data` (or at the first growing array):

      error: the data stacks reserve 322122551296 bytes of address space with their guards, more than half of linux-aarch64's (2^39 bytes, HOST.va_bits 39): lower [memory] data

  (`test/host/reserve/va/`: `data = "300 GB"` refused on linux-aarch64,
  taken on macos-aarch64).
- **x86-64** reserves them the same way since task 69 (docs/x64.md §6.2;
  `test/host/reserve/x64/region.mt`: `data = "2 GB"`, each checked
  stack's reservation, which task 72's 1 GiB `.bss` region refused).

**`mote size --stacks`** on an AArch64 host (docs/stacks.md §6) prints the
reservations, the guards and the address space they take, and the
**high-water marks measured** by the last `mote test --host` run of the
same root:

```
data     1048576 bytes reserved for each checked stack ([memory] data), 1 stack: 0 proven (0 bytes), 1 checked (1048576 bytes); 1064960 bytes of address space with the guards, at most 2^46 (half of macos-aarch64's)
checked  stack 0  at +0     1048576 bytes reserved, its guard the bound (no compare)
  bytes        fill           [u8; >..]      elem 1   unbounded             hwm.mt:10:9
guards   16384 bytes: a guard of 16384 bytes above each stack, the stack's end on a 16384-byte boundary (the host's pages, mapped PROT_NONE)
measured stack 0  212992 of its 1048576 bytes resident at most, the last mote test --host macos-aarch64 of hwm.mt (.mote/stacks/last.txt)
```

(test/host/reserve/hwm: a test pushes 200 KB after the 4-byte length, 13
pages of 16 KiB; 51 of 4 KiB on linux-aarch64.)

A **test image** (`HOST_OPT_TEST`, docs/tools.md §2.8) with data stacks
writes, when main returns, `mote: stacks HHHHHHHHHHHHHHHH …`: for each
stack, in hex, the bytes of its pages that are resident (`__mote_stacks`
in `src/a64_rt.c`: `mincore` over the pages from the one holding the
stack's base to its guard, 4096 pages at a time — the system call on
Linux, libSystem's on macOS). A stack's pages are touched upward from its
base and committed on first touch, so that count is the stack's
high-water mark, to the page (a page the kernel swapped out is not
counted; on Linux a transparent huge page counts its 2 MiB). `mote test
--host H` keeps, per stack, the most over the root's tests that wrote the
line, and writes it to **`.mote/stacks/last.txt`** in the project's
directory (that of mote.toml, else the current directory, as
`.mote/bench/last.txt`, docs/tools.md §2.9): one line per stack, `ROOT
HOST K RESERVED RESIDENT`, tab-separated, ROOT as mote test names the root
(its directory, or the first file given); a run replaces the lines of its
root and host and keeps the others. `mote size --stacks --host H FILE`
prints the lines of host H whose ROOT is FILE as it is given (a leading
`./` aside), or, with none, `measured no mote test --host H run of FILE
is recorded (.mote/stacks/last.txt)`; a FILE with `#[test]` functions and
no `fn main` is sized as mote test builds it, with its harness (docs/
tools.md §2.2), so its layout is the test image's.

That the reservation costs only what is used is measured by
`test/host/reserve/run.sh` (§13.4): a stack grown to 100 MiB (13 107 200
pushes of a u64 onto a stack reserving the default 256 MiB), then the
process's resident set, `VmRSS` of `/proc/self/status` on linux-aarch64
and `ru_maxrss` of `getrusage` on macos-aarch64, must lie within 100 MiB
and 100 MiB + 4 MiB, with `VmSize` above the 256 MiB reservation. Measured
on 2026-11-25 (Apple silicon; linux-aarch64 in a podman machine, kernel
7.2, busybox): linux-aarch64 `VmRSS` 104 878 080 bytes (100 MiB and 20 KiB:
the image and its stacks), `VmSize` 268 673 024 (the reservation and
236 KiB); macos-aarch64 `ru_maxrss` 106 332 160 (100 MiB and 1.4 MiB, dyld
and libSystem's pages with it).

### 13.2 Guard pages and main's stack

A `--check-roots` image, and every image with data stacks (§13.1),
installs a SIGSEGV and SIGBUS handler (`__mote_sigsegv`, `SA_SIGINFO |
SA_ONSTACK`) on a 64 KB alternate signal stack. A fault whose address (`si_addr`) is in a guard page is a trap of
reason `stack`, its line naming the stack, then the statics (`--statics`)
and exit 128 + 9:

    mote: trap: stack: the main stack ran into its guard page
    mote: trap: stack: data stack 0 ran into its guard page

Any other fault puts the signal's default action back and returns, so the
instruction faults again and the process ends by the signal, as it would
without the handler (a fault stays a fault, which the corpus fails).

**Main's stack** is the image's own in a `--check-roots` build: `_start`
maps a guard of `A64_STACK_GUARD` (64 KB, at least a page) and the stack
above it, makes the guard `PROT_NONE`, keeps `{guard, lowest byte, top}`
in `__mote_stack`, and runs main (and the statics after it) with sp at the
top, dyld's or the kernel's stack kept in x19. The stack's size is the
backend's bound of what _start calls on it (`a64_stack_bound`), plus
`A64_STACK_MARGIN` (256 bytes), 16-aligned: over the image's functions,
each frame plus the deepest of what it calls by `bl` or `b`, and each C
call through an import:

- an `extern "C"` function: its `#[stack_bound]`, else `[c] stack_bound`,
  else 64 KB on a host (`cabi_stack_bound`, docs/cabi.md §7), plus the
  deepest `#[c_callback]` fn unless it is `#[c_leaf]`;
- a manifest's import (a `sys_*` wrapper on macOS): 64 KB;
- the runtime's own (write, `_exit`, `mmap`, `mprotect`, `sigaction`:
  libSystem's system-call stubs): `A64_RT_IMPORT_STACK` (1 KB).

A Linux image's boundary is `svc`, which uses no stack. A cycle of calls
or a call through a function value makes the bound unbounded, and the
stack is `A64_STACK_DEFAULT` (8 MB). The stack starts exactly its size
above the guard (the mapping's rounding to a page is above the top), so a
C function that uses more than its bound runs into the guard. `mote size`
prints both lines of a `--check-roots` image:

    data stacks: 8192 bytes of address space reserved at the start (MAP_NORESERVE), a guard of 4096 bytes above each of its 1 stack
    main stack: 336 bytes (the frames and C calls' bound 80 and 256 more), a guard of 65536 bytes below

Without `--check-roots`, main runs on the stack the OS gave, behind the
OS's own guard. A thread's stack is its own mapping with a guard below
it, sized from its entry's frames (docs/threads.md §7).

### 13.3 The root check

Root inference keeps, for every store through a reference — an
assignment (`=`, or a compound one) whose place is a field or element of
what a reference or slice points to, or `r = v` that stores through `r` —
the roots of the place there, as its reporting round finds them
(`p->root_sites`, `roots_site()`, docs/roots.md §12). A `--check-roots`
build for a host lowers each such store with, before it (docs/ir.md §4):

    intrinsic root_check(addr, size, lo0, hi0, …) "ROOTS"

the current extent of each root, `[lo, hi)`: a static's object; a local's
(its slot, a growing array's header and elements below its length); an
interior root that is a capped or growing array, its elements below the
current length, so that `pop` and `clear` truncate it. An interior root
that is no array — an `Mmap`, whose slice `hal.host.view` roots there
(docs/os.md §9) — has no extent: its bytes do not bound the map it owns. A
root with no extent in the function (a parameter's target, data behind one, "a
static", a temporary, a local out of scope) or more than four roots give
no extents.

The AArch64 backend calls `__mote_root_check` for it (x0 the address, x1
the size, x2 the place and the roots' names, x3 the number of extents,
x4–x11 the extents; the allocator counts the call as a call). The bytes
must lie in one of the extents; and neither their first nor their last
byte may be memory no store may reach now, which `__mote_root_where`
tells from the address, as the write hook's regions do (docs/avr.md §9):

- **a data stack above its top** (docs/stacks.md §7: freed, or not yet
  pushed): the region's base from `__mote_ds`, each stack's share from the
  front end, its top `@ds.topK` — the tops exported to the check;
- **the stack below sp** (a frame that returned), or the main stack's
  guard;

and it names what an address is otherwise: `data stack K`, `the stack (a
live frame)`, `static 'NAME'`, or memory outside the program's statics
and stacks. A failed check writes one line, then the statics
(`--statics`), and exits 128 + 3 (bounds):

    mote: trap: root: store at kept.mt:14:5 through a reference rooted at local 'xs' (interior) lands outside that root, in data stack 0
    mote: trap: root: store at freed.mt:16:5 through a reference rooted at local 'ys' lands in data stack 0 above its top (freed or not yet pushed)

Every other store, `memcpy` and fill of the program to an address in a
register gets the same call with no extents and no roots ("store at
FILE:LINE:COL lands in …"): the write hook checks every store. What the
write hook states and the host check does not: the tail of a `[T; ..N]`
at a static address after a `set_len` (docs/avr.md §9, its third kind) — a push stores
its element before its length, so only a check that knows the store is
through a reference may hold it to the length, which is the extent above;
a slot after its last use (its fourth) — the frame is live until it returns,
after which the stack-below-sp check holds; ISRs — a host has none.

`--no-root-check` is a test flag: root inference runs and keeps its
sites, and reports none of its rules' errors (its limits' still), so a
program it refuses can be built to show the check trapping. `mote ir
--check-roots --host H` shows the intrinsics (test/ir/host_roots.mt).

### 13.4 Tests

- `test/host/roots/run.sh` (`./test/run.sh`'s `host:roots`): each case
  built with `--check-roots --no-root-check` and run on each host that
  runs here (natively, or linux-aarch64 in `MOTE_CONTAINER`), against
  `CASE.HOST.expected`: `kept.mt`, a reference kept across a pop;
  `freed.mt`, one that outlives its array's block; `deep.mt`, a recursion
  with no end into the main stack's guard; `lying.mt`, libSystem's
  `realpath` (which keeps more than 4 KB of path buffers on the stack)
  declared with `#[stack_bound(64)]`; `overrun.mt`, libSystem's `memset`
  told to clear a megabyte from a growing array's first element, into its
  data stack's guard (the last two on macos-aarch64 only: a Linux image
  links no C; without `--check-roots` the guard's trap is the same, §13.1). The
  cases are golden `mote check` cases too.
- `test/host/roots_size.mt`: `mote size --check-roots`'s two lines;
  `test/ir/host_roots.mt`: the intrinsic.
- `CHECK_ROOTS=1 test/host_corpus.sh` (§12): the corpus silent under the
  checks.
- `test/stacks/host.sh` (`./test/run.sh`'s `stacks:host`, task 73): every
  program of test/stacks (docs/stacks.md §9, the Phase 2 stack suite) built
  for each AArch64 host that runs here and run, plain and with
  `--check-roots`: each checks itself with `assert`, so it passes when it
  exits 0.
- `test/host/reserve/run.sh` (`host:reserve`, task 73), on each host that
  runs here: `grow.mt`, a stack grown to 100 MiB, its resident set read by
  the program (§13.1: `VmRSS` and `VmSize` of `/proc/self/status`, which
  the container's shell opens for it as fd 3, on linux-aarch64; `ru_maxrss`
  on macos-aarch64) and checked within 100 MiB and 100 MiB + 4 MiB, the
  numbers measured printed; `over/over.mt`, growth past a reservation of
  1 MB, against `over.HOST.expected` (the trap naming data stack 0);
  `hwm/`, `mote test --host` of a root whose test grows a stack to 200 KB
  and then `mote size --stacks` of it, the measured line against
  `hwm.HOST.expected`, in a copy under `$TMPDIR` so that `.mote/stacks/`
  lands there. `test/host/reserve/va/` holds the address-space error
  (`err_va.mt`, linux-aarch64) and the same reservation taken on
  macos-aarch64 (`ok_va.mt`), golden cases of the suite.

## 14. The executor and std.os on a host (task 81)

A module directory's files for a host's operating system — `NAME.macos.mt`,
`NAME.linux.mt`, `NAME.windows.mt` — and for every host, `NAME.host.mt`,
are loaded as a part's family files are (docs/manifest.md §19): the
host's family is its OS, the part of its name before the first `-` or
`_`, and it falls back on `host`. That is how the executor and std.os
are written once with what differs per OS behind the same names:

- **The executor** (docs/exec.md §16): `async fn main` on an AArch64 host
  runs on the full executor; its host files (`exec.event`'s
  `event.host.mt` and `clock.host.mt`, `exec.full`'s `start.host.mt`,
  `hal.timer`'s `timer.host.mt`, `hal.timer.tick`'s `tick.host.mt`) put the clock on the host's
  monotonic clock and the sleep in the wake source, `os.wake`'s
  `WakeSource` trait (docs/os.md §3): kqueue on macOS; on Linux task
  75's io_uring, the manifest's first wake kind, or epoll where a build
  chooses the fallback (`--wake`, `[target] wake`, docs/os.md §3.4).
  The process ends when `async fn main` returns
  or nothing can wake a task again. The micro executor and priority
  executors are refused, each with its reason.
- **std.os** (docs/os.md): files, directories, maps, TCP and UDP
  sockets, processes, clocks and the calendar, the arguments and the
  environment, stdio, signals. Its OS-specific half, `os.sys`, is one
  file per OS behind one set of names: on macOS over the manifest's
  imports, on Linux over its system calls (task 74; both Linux hosts
  share it, §3.3), on Windows over kernel32 and ws2_32 (task 92,
  docs/windows.md §5).
- **std.net** (docs/net.md): the package's host files
  (`std/net/src/NAME.host.mt`) are the Tier 3 implementation of its
  handles over std.os's sockets (docs/os.md §12), so a program written
  against std.net — std.http's server among them — builds for a host
  unchanged.

The corpus (§12) runs the suite's programs with `async fn main` on the
executor: a program whose main returns ends with status 0, one whose
tasks wait for nothing that can come ends likewise (a simulator case's
`expect stop sleep`), and one that waits for ever (a heartbeat) runs to
the limit.

## 15. The Goose benchmark (task 71)

The plan: "Goose's sixteen benchmarks rewritten in Mote under
bench/goose/, one file per benchmark, run natively on the Mac against
Goose's Apple-silicon build compiled with clang, same machine, same day,
committed as bench/goose/results.md with the machine named".

- **The sixteen** are those of Goose's `bench/run_bench.py` at commit
  1838de45 (github.com/aardappel/goose), with the file its headline row
  uses where it has two (graph: CSR; words: the hand-written table;
  particles: per component; respond: streaming; blur: flat indexing):
  `bench/goose/sizes.txt` lists them with their small, medium and large
  sizes. None of them uses threads; the threaded Mandelbrot task 76 names
  is `bench/goose/mandel.mt` (`bench/goose/threads.txt`, docs/threads.md
  §10), run in both modes of `run.sh` as a row of its own outside the
  geometric mean; the threaded matmul of Goose's `bench/kostya` is not
  ported (results.md says why).
- **A port** is `bench/goose/NAME.mt`, one program (benched whole by mote
  bench, §2.9 of docs/tools.md, and run by `mote run`): the same
  algorithm, input (Goose's xorshift64) and checksum lines, its size on
  a `// BENCH_N` line at Goose's large size, its header naming every
  difference of representation. `bench/goose/mote.toml` names
  macos-aarch64, `opt = "speed"` and `[memory] data = "1024 MB"`, each
  checked data stack's reservation (§13.1; the region the stacks shared
  until task 73).
- **Goose's lines** at the small and large sizes, from its own build, are
  `bench/goose/expected/NAME.small` and `NAME.large`.
- **`bench/goose/run.sh MOTE ROOT`** (./test/run.sh's `goose`) builds every
  port at its small size natively and compares its lines with Goose's;
  `… compare` (with `GOOSE` and `GOOSE_BENCH`) builds both sides at
  `SIZE` (default large) and times each as a whole process, two warm-up
  runs then the best of `REPS` (3), as Goose's results are measured
  (`bench/goose/wall.c`), and prints the ratios (Mote / Goose) and their
  geometric mean. `bench/goose/results.md` is that table, the machine and
  the decision for task 79 on its first line.

## 16. Signals: a host's interrupts (task 74)

A host has no interrupt controller; what interrupts a running program is
a signal, and the manifest's `SIGNALS` (`hal.host.SignalVec { name, num,
catchable }`) is its vector table. An `#[isr(SIG)]` fn on a host is SIG's
handler:

- **The front end.** `host_check` (`check_signal_isrs`, `src/host.c`)
  refuses an `#[isr]` whose name is not in `SIGNALS` (`'SIGWINCH' is not
  a signal of linux-aarch64; SIGNALS in hal.hosts.linux_aarch64 lists
  them`), one that is not catchable, and two handlers of one signal in a
  module, as the manifest pass refuses a part's vectors (a library's
  handler of a part's vector is let through and refused by pass_reach if
  the program binds it on a host). `calls_check` holds the handler to the
  ISR rules (docs/calls.md §2) unchanged: `#[isr_safe]` calls only, and an
  `Atomic<T>` or `Critical<T>` for what it shares. `pass_reach` binds it
  as an entry; `ir->vectors` gives each bound signal its number
  (`build_vectors`, `src/opt.c`).
- **Installation.** The AArch64 `_start` installs each bound handler
  before main (after the data stacks and the guard handler):
  `rt_sigaction(num, act, NULL, 8)` on Linux with `SA_RESTORER` and the
  restorer `__mote_sigreturn` (`rt_sigreturn`), libSystem's `sigaction`
  on macOS (whose `_sigtramp` returns for the handler); `sa_mask` is the
  set of handled signals, so handlers do not nest. A handler is an
  ordinary Mote function — AAPCS64's callee-saved registers saved by its
  prologue, its return through x30 into the trampoline — so nothing else
  is generated for it; the kernel saves and restores everything else.
  When the program reads `hal.host.HANDLED`, `_start` stores the set
  there.
- **Masking.** On such a host an interrupt is a signal: the IR's
  `intrinsic cli`/`sei` and `mask`/`unmask` (`mask_to`/`unmask_to`) —
  empty on a host whose program handles none — call `__mote_sigmask`,
  which blocks the handled signals (`rt_sigprocmask`/`sigprocmask`,
  `SIG_BLOCK`) and gives whether they were blocked already, or lets them
  through; `unmask(s)` lets them through unless `s` says they were
  blocked before. So a `Critical<T>`'s section, `exec.full`'s sync
  primitives and the executor's test of its ready mask hold against a
  handler as against an ISR (docs/os.md §3.2a, §10), and the allocator
  treats those built-ins as calls.
- **The stack.** A `--check-roots` main stack's bound (§13.2) adds the
  deepest handler and `A64_SIGFRAME_STACK` (16 KB) for the kernel's
  signal frame.
- **x86-64.** The same, with `SA_RESTORER` naming `__mote_sigreturn`,
  which x86-64's kernel requires of every handler (docs/x64.md §6.3).

Tests: test/os/sigint.mt, sigexec.mt, sigterm.mt and
proj/tests/signal.mt run on both AArch64 hosts; test/os/err_signal_*.mt
are the refusals (docs/os.md §11).

## 17. `opt = "speed"` on the AArch64 backend, and std's kernels (task 77)

The plan's Done line: "the CRC32, ChaCha20 and SHA-256 kernels from std
within 20 % of clang -O2". What `opt = "speed"` does for a host, after the
middle end (docs/passes.md §5, §9: check elimination over 64-bit
registers, `OPT_INLINE_SPEED`, the checks once more after inlining), in
`src/opt_speed.c` (each pass per function, in this order) and in the
selector:

Before them, over the whole program, **an `Option<&T>` parameter passed
as its word** (`pass_niche_params`, round 3 of task 87): a byval
parameter of a niche `Option<&T>` (8 bytes, the reference, 0 for None:
docs/ir.md §2) of a function nothing references but direct calls (no
address taken, no future or spawn, not exported, no callback, no entry
point, handler, poll or cancel function) is a `usize`: each caller loads
the word from the copy it made through a `usize` reference (a cast of the
copy's address), and the callee stores it the same way into a slot of
its own at its entry, the old parameter's reads reading that slot. The
word may be 0 (None), so it is never made a reference: `pass_niche` takes
a reference stored as the payload for Some, and a branch on the tag it
gives then goes one way (it did once: a walk's first test of a None
argument was skipped, `link_branches` in `test/testing/host/speed`).
`pass_niche` below takes such a whole-word access of a slot as a copy of
its register, and makes both slots registers: the Option sexp's `walk` makes to
pass a list's first node to `walk_chain` goes in x0 with no store and
reload on either side (it went through two stack slots).

First, **loops of a constant count copied out** (`pass_unroll`, task 87's
   second round): a loop of a header block and one body block, the header
   pure but for its `cbr` on `lt|le iv, B` (or `gt|ge B, iv`), B an
   immediate, its true edge into the body and its false edge out, the body
   ending in `br` to the header and writing the counter iv (an integer, not
   a bit field, endian, varint or fixed point type) once, by `add iv, S`
   (S an immediate, 1 to 4096), the one block that enters the loop setting
   iv by `copy C0` last: its trips T are known. When T is at most
   `UNROLL_MAX_TRIPS` (16), `C0 + T × S` stays within iv's type (else the
   counter wraps and the loop runs on), the copies' instructions number at
   most `UNROLL_MAX_INSNS` (600) and the function has grown by at most
   `UNROLL_MAX_GROWTH` (4096) instructions so, the loop is one block: T
   copies of the header's instructions and the body's, then the header's
   once more (the last test's values), then a `br` to the exit. In copy k
   iv reads as its value `C0 + k × S`, an immediate (as an operand of
   arithmetic, a comparison, a check, an element's index or a stored
   value; a cast of it folds), the `add` becomes `copy` of the next value,
   and an integer operation whose operands are then all immediates is a
   `copy` of its result in its type (wrapping as the type wraps; no
   division), which later copies read as an immediate in turn. A
   *temporary* — a register written once in the loop, read nowhere else
   and only after that write — has a register of its own in each copy
   (the IR is not SSA: one register written in every copy is no value
   the later passes propagate nor an address the selectors fold). Loops
   are taken innermost first, one at a time with `ir_prune` between (at
   most `UNROLL_MAX_ROUNDS`, 64), so an outer loop whose inner loops were
   copied out is one body block itself: scene's 3×3 product (27
   multiply-adds at constant offsets), `test/opt/speed/unroll.mt`,
   `test/testing/host/speed`'s `unroll.mt` (a counter that would wrap, a
   step of 2, a check that fails in the fourth copy). The stage vectorize
   leaves such a loop alone (docs/simd.md §12.1).
   Then **an `Option<&T>` in a slot as a register** (`pass_niche`): an
   Option of a whole reference is that reference, 0 for None (the
   backends' null niche, docs/ir.md §2). A slot of that type whose
   addresses (`addr $k`, written once, and `payload` of one at `Some.0`)
   only `get_tag.ram`, `set_tag`, a load or a store of the payload and a
   whole `memcpy.ram` into or out of it, or a load or store of its whole
   word through a `usize` reference cast from its address, use is a
   `usize` register (0 at
   the entry): `set_tag 0` is `copy 0`, `set_tag 1` nothing, the payload's
   store a `cast` of the reference into it and its load a `cast` out,
   `get_tag` `ne r, 0` cast to the tag's type (and that tag compared with
   1 or 0 the boolean or its `not`), a copy between two such slots a
   `copy`, a copy from or to other memory a load or store of its word
   through a `usize` reference. The Option a function makes, tests and
   copies to pass it to a call (sexp's `walk_chain`) is no store and
   reload; a slot passed to a call keeps its memory.
0. **Branches on what a path knows** (`pass_thread`, task 87, §20):
   `a || b` and `a && b` lower to a boolean each half sets and a block
   where the halves meet that tests it again (a chain of them for `a || b
   || c`). A *test block* is one of at most `THREAD_MAX_COPIES` (4)
   copies (of a register or an immediate) and a `cbr` on a register. An
   edge into it whose source decides it (the edge of a `cbr` on the
   boolean, true for a `bool` and false for any; a block ending in copies
   of constants, which this pass makes) goes instead to a new block of
   its copies, a source known on the edge written as its constant, ending
   in a `br` to the arm it takes; a block ending in a `br` to a test block
   with more than one predecessor that it does not decide takes a copy of
   it, whose `cbr` reads the register its copies read, so the half that
   compared branches at once. A copy is kept only when a target reads its
   register (liveness over the blocks there were), and none of the
   rewriting happens when a copy of a test block writes what an earlier
   one read. `THREAD_MAX_NEW` (4096) blocks made or copied per function
   bound it; `ir_prune` then drops what no edge reaches, the copies no
   path reads go, and a comparison right before the `cbr` that alone
   reads it gets a register of its own, so that the selector's
   compare-and-branch (one use, below) sees it. The JSON tokeniser's
   dispatch (`b == 32 || b == 10 || …`) and digit loops (`i < n &&
   is_digit(s[i])`) became `cmp; b.cond` (`test/testing/host/speed`'s
   `threaded_conditions`).
   Then **a small join copied into its predecessors** (`pass_taildup`,
   round 3): a block J of at most `TAILDUP_MAX` (20) instructions, none a
   call, an intrinsic or async, with two or more predecessors, none of
   them J itself or a block J dominates (J heads no loop), ending in
   `br`, `cbr` or `ret`: each predecessor that ends in `br J` and knows
   at its end something J reads before J writes it takes a copy of J's
   instructions in place of that branch. What it knows is looked for in
   it and up the chain of blocks each the one predecessor of the next (at
   most `TAILDUP_UP`, 8), what `pass_eqknown`, `pass_lenreg` and memfwd
   below carry: a register an edge on the chain compares with a constant
   (`eq x, K`, `ne x, K` in the edge's source) or branches on, or a tag or value J reads
   again through an address register a chain block read it through into
   such a register (one once `pass_avail` merges the two: a match's arms
   and the walk's step after it); a length J reads or sets that a chain
   block set; a value or tag J reads through an address register a chain
   block stored or set it through; a register written there as an
   immediate. A length or a value read again is no reason (`pass_avail`
   merges those without the copy). A copy with
   nothing to gain stays a branch: interp's arms, copied, lost `eval` its
   frameless leaf return (the allocator gave a value of the frameless
   path a callee-saved register). Once J is copied, J, its successors and
   the predecessors that took a copy are left alone for the rest of the
   pass (the CFG it computed is out of date there). A register J writes
   once and reads only there after that write has a register of its own
   in each copy (the IR is not SSA: any other register is the same one
   in every copy). At most `TAILDUP_GROWTH` (2048) instructions a
   function; `ir_prune` then joins blocks. What a predecessor knows at its
   end reaches what J computes: the arm of a match that meets the others
   to step a pointer by the variant's size, two pushes on either side of
   a join. Then **what the edge into a block says of an integer**
   (`pass_eqknown`; again after copies are coalesced, when the tags a
   walk read twice are one): a block whose one predecessor ends in `cbr
   %c` to it, c written there by `eq x, K` (on the true edge) or `ne x,
   K` (on the false one), x an integer not written after the comparison,
   knows that x is K (and that c is true or false), at most `EQK_MAX`
   (32) such registers at once: until
   x is written, x read by arithmetic (not `neg` or `not`), a comparison,
   a cast, a copy, a check or as an element's index reads K, a cast of a
   known value its type holds is a copy of it, a copy of an immediate is
   known (a register written once so, everywhere: at most `EQK_GLOBAL`,
   1024), an operation of two immediates is a copy of its result (as
   `pass_unroll` folds it), `x + 0`, `x - 0`, `x | 0`, `x ^ 0`, shifts by
   0 and `x * 1` are copies of x, a load from flash of an element at a
   known index of a constant array of integers (the size table of a
   variable-mode enum, docs/enums.md §8) is a copy of the element, and a
   `cbr` on a known condition is a `br` (then `ir_prune`); a block that
   only one block enters starts from what that one knew at its end. The
   vectoriser's guards of the FIR filter's tap loop, `(i + 31) - (i + 1)
   == 31 - 1` once the tap counter's 1 is known, fold to a branch that
   always goes one way (with `pass_fold_sums`' `(x + c1) - (x + c2)`, which
   is `c1 − c2` in every width). records' walk steps its pointer by an
   immediate in three of its four arms, a load fewer on the chain from
   one record to the next (1.97 to 1.68 G cycles; Goose's C, 1.51 G).
1. **Values computed again** (`pass_avail`, after copies are propagated,
   task 87): an arithmetic, logic, shift or comparison instruction,
   `%d = len %p` of a slice or of a capacity array (`[T; ..N]`, every
   growing array's view) whose length facts are kept (docs/passes.md
   §5.1), `get_tag.ram %p` and `load.ram|flash %p`, is `copy` of an
   earlier one of the same operation, operands and type that is
   *available* there: done on every path to it with nothing since that
   may change what it gives (an available-expressions analysis over the
   instructions done more than once, at most `AVAIL_MAX` (1024) of them
   in a function, grouped by a hash table over at most `AVAIL_SCAN`
   (65 536); each path passes the earlier one, which so dominates). What
   may: a write of an operand (of p); for a length what §5.1 says; for a
   tag or a load, a store, copy, fill, length or tag written through a
   register whose root may alias p's, a call or an intrinsic but the pure
   ones unless p's root is a slot or fresh view that does not escape
   (flash is never written). d is written once. Copies are propagated
   again. Then **branches on what the edge into a block decides**
   (`pass_known`): a block whose one predecessor ends in `cbr %c` to it
   knows c there (and what that block knew at its end, and a copy or
   `not` of c that block made and did not write again), a copy or `not`
   of a known boolean is known, and a `cbr` on a known one is a `br` (at
   most `KNOWN_MAX`, 32, known at once); `ir_prune` drops what no edge
   reaches. The JSON tokeniser's `i + 1` an arm computes again after
   testing it is the tested one, and its check goes; what jump threading
   left of `a || b` branches once. Both run once more after copies are
   coalesced (step 3): the tag a match's arms read again where they meet
   (records' events).
2. **LICM** from every block of a natural loop with one preheader, not
   only its header: an instruction that cannot trap (`insn_is_pure`; a
   `div` or `rem` by a constant other than 0 and −1 among them, round 2:
   scene's `f % 7` in its inner loop),
   writes a register defined once in the loop and not live into the
   header, from operands invariant and defined at the preheader's end.
   Also hoisted (task 87): the length of a slice, and of a capacity array
   whose length nothing in the loop may change (§5.1; a reference is
   never dangling, so reading it before a loop that runs no iteration is
   safe); and a load of RAM or flash at an address valid wherever it is
   defined (a static's, a slot's, a reference parameter never written, a
   field of one, an element of a fixed array at an index below its
   length) that nothing in the loop may write: no call, no intrinsic but
   the pure ones, and every store, copy, fill, `set_len` or `set_tag` into
   an array of another root (§5.1; a static that a loop only reads, as
   lru's `mask`, is read once). Not hoisted: a field's, a slot's or an
   element's address at an immediate index read only as the address of
   loads and stores, and a `copy` of an immediate (`folds_into_access`):
   one instruction where used, nothing once folded into the access
   (below), a register or a reloaded spill across the loop if hoisted.
   Such an address that is an element's base (`s.buf[i]`) is hoisted.
3. **Values in memory** (`pass_memfwd`): an address's *descriptor* is a
   root (a slot, a static, whichever register holds its address, or a
   register written once that the walk does not follow) and a byte range, through `field`, `elem` (an immediate index
   exactly; a register index anywhere in a fixed or capacity array, every
   access being in bounds), `copy` and `addr`; its *exact place* the same
   but an element at a register index (written once) its own root, so two
   accesses through one such element compare by their offsets (task 87:
   `p.vel.y` read after a store to it through `p = &mut ps[i]`), and two
   elements with the same array and index registers, neither written
   since, are one element; an index register that is a copy or a cast
   keeping every value (the same signedness and no narrower, or an
   unsigned value widened) of a register written once (or a parameter
   never written), itself written once, counts as that register (round
   4: scene's update makes `pool[n]` twice from `n as usize`, and its
   world's stores no longer drop what its local's loads read: 76 loads
   to 52). A load of
   what a store or a load earlier left at the same address (the same
   register, the same exact descriptor or exact place, the same type),
   with no store between whose range may overlap and no call, intrinsic
   or other write between, is a `copy` of that value; `get_tag` of what an
   earlier `get_tag` of the same enum read is a `copy` of it (a match's
   arms test the tag once); `len p` after `set_len p, v` or another `len
   p` is v or that one; a `set_tag`, `fill` or `memcpy` forgets what may
   overlap the object it writes, and lengths. A block whose one
   predecessor came before it in the function starts from what that one
   knew at its end (nothing runs on the edge). Backward, within a block,
   a store that a later store to the same exact address overwrites, with
   no read of an overlapping range, no check and no barrier between, goes
   (a trap ends the program with memory as it is); so does a `set_len
   p` that a later `set_len` of the same register p sets again with
   nothing between that may read a length: a `len` of p or of a register
   whose array may be p's, a load (but one of flash, or through an
   element's address or a field of one, which points into a live
   array's elements, never at a length; not an element of a data stack's
   region, which the lowering casts to headers), a check, a call or any
   other barrier. A `set_len` reads no memory and a `len` no scalar
   static, so neither stops a store's going (round 4: a push's data-stack
   top and length, stored again by the next push in the block, are stored
   once for a declaration and the pushes after it; respond's
   straight-line pushes). With `--check-roots` every `set_len`, `len`
   and write but a store into a slot or a static outside the data stacks'
   region stops it: such a write's check reads the tops and lengths in
   memory (§13.3). Two slots never
   overlap; a slot and a register root may. `MEM_MAX_KNOWN` (64) values
   at once. Then **a static's value is carried across a loop**
   (`pass_promote`, task 87): a loop that reads a scalar static (not
   `static shared`) through its address and writes it only by stores
   through its address, with no call, no intrinsic but the pure ones and
   no other write that may reach it (§5.1; a reference parameter to an
   object of another type cannot reach a scalar static, which is inside
   no other object), loads it once before the loop into a register that
   each of its stores in the loop also sets; its loads in the loop are
   copies of that register. The stores stay: memory is what it was at
   every check and exit, only the load after each store goes (calc's
   `POS`). A capacity array's length likewise (its register not written
   in the loop, its root's facts kept): when every instruction of the
   loop that may change it is a `set_len` of that register, it is read
   once before the loop and each `set_len p, v` also sets the register
   its `len p`s become copies of (a push in a loop: the next push no
   longer reads the length the last one stored). When nothing in the
   loop could see memory — no check, no `trap`, no call, no intrinsic,
   and nothing else reads the static (a load or copy through what may
   alias it) or the array's header (another register's `len`, a copy of
   the array; an address computed from it, an element's field among them,
   reads nothing: round 4, push's record of two fields) — the stores
   themselves go too: each only sets the
   register, and the static (the length) is stored once on each way out
   of the loop, before a `ret` in it, at an exit all of whose
   predecessors are in it, or in a block of its own on the edge (not with
   `--check-roots`, whose checks read the tops and lengths in memory,
   §13.3; a push
   loop stores its data stack's top and its length once, as Goose's C
   does). A check, an intrinsic or a `trap` in a block that does not run
   every iteration (it dominates no latch: a branch taken now and then)
   no longer stops that: the register is stored before it as well, so
   memory is what it was wherever the loop could stop (round 2 of task
   87: push's `marks.push(&items[i])` once in 64 kept a store of the top
   and the length an element); a stored value only those stores read
   then, and a length whose `len`s LICM already hoisted, is carried so
   too, its every other use a store, an element's load or an address as
   a number (an operand that is no reference reads no memory); a round
   that finds a loop's only writes of it right before such a check
   leaves it. Up to `PROMOTE_MAX` (8) statics a loop; the pass runs again
   (at most 8 rounds) after a loop that added blocks, the others' loops
   being out of date. Values in memory run again after it (when copies
   are coalesced, below; else on their own): a top or length a loop
   stores on its way out that the next push in the exit block stores
   again goes then (respond's name loop). Before that, **a slot
   that holds a copy read right after** (`pass_copyfwd`): `memcpy $k,
   src` into a slot nothing else writes, reads other than by a load
   through its fields later in the same block, or lets go anywhere, with
   nothing between the copy and its last load that may write src's
   memory (§5.1) or src: the loads read src's fields in place and the
   copy goes (`for n in &pool` copied each 120-byte element of scene's
   pool to read three fields). The slot's fields' addresses may be made
   anywhere (round 4: LICM had hoisted those of scene's loop slot out of
   the loop, and the copy stayed): each load gets the chain of fields
   from src made again right before it (`COPYFWD_DEPTH`, 16, links). Then **copies are coalesced** (`pass_coalesce`): `%d = copy
   %v`, d written there alone, whose v is written nowhere d is live
   (liveness over the blocks; a function past `COALESCE_MAX_BITS`, 2^27,
   of liveness is left): d's reads read v and the copy goes, three rounds
   at most (a register a replacement touched waits for the next); the
   pointer a loop steps and the copy of it a match's arms read are one.
   Then values in memory once more. Then, after `pass_eqknown`'s second
   run, **a length known on every path** (`pass_lenreg`, round 3): for a
   capacity array at a register p (not a `static shared`'s; at most
   `LENREG_MAX`, 64, a function), a register L holds its length wherever
   every path passed a `set_len p, v` or a `len p` with nothing since that
   may change it (§5.1) and no write of p: a forward must-analysis over
   the blocks, in which a `set_len p` in a loop ends what L holds (a
   loop's lengths are `pass_promote`'s: L there would be a second register
   carried around the loop, graph's edge loop) and a `len p` in one gives
   nothing. A `len p` where L holds is `copy L`; each `set_len p, v`
   and each `len p` where it does not is followed by `L = copy` of what it
   set or read, or, when v is written once earlier in the block and read
   only there, L not touched between, v's instruction writes L itself;
   copies into L that no read follows go. Memory is as it was (only loads
   become copies), and the `len`s' own registers stay written once (it
   runs after coalescing). Two pushes in two blocks no longer pass the
   length through memory (bintrees' make: a store and a load on the chain
   from one node to the next).
   Then copies are propagated (`pass_copyprop`): `%d = copy %v`
   with d and v each written once (v a parameter never written, or
   written there alone) everywhere, d being defined before each read and
   v never changing (the references inlining copies); otherwise within a
   block, while v is not written; and what nothing reads goes
   (`pass_dce`). Then **sums of a register and constants** (`pass_fold_sums`):
   in a block, `len %s` of `s = mkslice p, lo, hi` is `sub hi, lo` (lo
   and hi unchanged since, or written once), `sub (add x, c1), c2` is
   `add x, c1 − c2`, `add (add x, c1), c2` is `add x, c1 + c2`, `sub (add
   x, c1), (add x, c2)` is `c1 − c2` (round 3) and `sub
   (add x, y), x` is y, x not written between (the same bits, wrapping or
   not; checks are instructions of their own): `&s[i..i + 8]`'s length
   is 8 and the eight checks of `c[0]` … `c[7]` go (words' `hash_le64`).
   Then **sums of registers that cancel, across blocks** (`pass_linear`,
   round 3): an add or sub of plain integers whose registers are each
   written once (a parameter never) and of its type is a sum of at most
   `LIN_TERMS` (4) registers that are no such add or sub, with
   coefficients, and a constant, in the type's wrapping arithmetic; a sum
   whose registers cancel is a copy of its constant, one that is a single
   register is a copy of it (every read of a register written once comes
   after its write: the sums hold wherever the instruction is).
4. **The same value twice in a block** (`pass_cse`): arithmetic, logic,
   shifts, comparisons, a static's address and the length of a slice (a
   `[T]`, whose length is part of the reference; a growing or capped
   array's when nothing between may change a length, §5.1: sexp's
   `n.name.len()` read twice), on the same operands with none written
   between, both results written once: the later one goes. Not addresses
   or casts the selector folds (two of those cost nothing), except an
   address a constant away that both times is an element's base. A later
   one read in other blocks too (a value LICM hoisted into a preheader,
   where no access folds it) goes even when it is a cast, an element's, a
   field's, a payload's, a slot's or a static's address, its readers in
   every block reading the earlier one (written once, it holds that value
   wherever the later one did), unless the later one is read between the
   two (the value an earlier run of the block left): lru's preheader kept
   four copies of one element's address and three casts of the region's
   (round 2 of task 87). Then a
   check the same as an earlier one of its block (the same condition, the
   same operands, none written between: it cannot fail where that one
   passed) goes; so does one the same as a check in a block that
   dominates its own (`pass_checkdom`, round 3, at most `CHECKDOM_MAX`,
   4096, checks a function), when every register operand is written at
   most once in the function (a parameter never): its operands hold the
   same values at both (make's `depth - 1` checked again for its second
   call). Then docs/passes.md §5's analysis runs once more on the
   function, quietly (`opt_checks_again`): the copies that recomputed a
   check's operands now read the first computation, so the facts the
   first check gives reach them (an element's index plus 1 or 2 after
   `V.load(img, r0 + x)`'s check, task 87). `mote size --checks` still
   lists what `pass_checks` left.
5. **Loop versioning** (`pass_version`, task 87): an innermost loop with
   a preheader ending in `br` to its header, whose header ends in a `cbr`
   on `lt i, B` (or `gt B, i`) right before it, true into the loop, false
   out of it, where the counter i is written in the loop once, by `add i,
   1` in a latch (a block ending in `br` to the header), and B is
   invariant. In such a loop every check outside the header (before the
   add in its latch) sees i within [i₀, B − 1]. Two kinds of check are
   *guarded*:
   - `check_lt idx, n`, n invariant, idx the counter plus loop-invariant
     registers and constants through `copy`, `cast`, `add` and `sub` (the
     counter added, never subtracted), each link written once, in the
     loop, and *exact* by docs/passes.md §5's analysis
     (`opt_ranges_build`: an add, sub or mul whose exact interval fits its
     type, a cast that keeps its value): so idx is that sum in integers,
     at most its value at i = B − 1. Checks whose sums have the same
     registers and length share a guard, the largest constant;
   - a sum, `check_add acc, v : T` right before `acc = add acc, v` (or
     `sub`), acc written in the loop there alone (so at most once an
     iteration: the loop is innermost), T signed or at most 32 bits, v
     within [vlo, vhi] at the check, each bound within 2^31
     (`VERSION_MAX_STEP`): after k iterations acc is within acc₀ + k ×
     [vlo, vhi], and there are at most B − i₀ of them.

   The loop is copied without its guarded checks (registers it alone
   writes and reads renamed in the copy), and guards go in front of it, a
   block each, in i64, every operand's interval at the preheader's end
   within 2^58 (`VERSION_BOUND`): `(B − 1) + registers + constant < n` for
   each index guard; for sums `B − i₀` at most 2^31 as a u64
   (`VERSION_MAX_TRIPS`; a negative count fails it) and then `acc₀ ≤
   max(T) − trips × vhi` (when vhi > 0) and `acc₀ ≥ min(T) + trips ×
   −vlo` (when vlo < 0). Each guard's true edge goes to the next, the
   last's to a preheader of the copy; a false edge to the loop as it was,
   which keeps every check and fails where it failed before. Every check
   the copy goes without would pass there: nothing else changes.

   In the copy, when the counter starts at a constant i₀ ≥ 0, an element
   of an invariant array (a capacity, fixed or slice array) at an index
   of the same form with at least one register is in a *row*: one per
   array and registers whose constants lie within `VERSION_ROW_SPAN` (64)
   of the row's first (at most `VERSION_MAX_ROWS`, 16). Each row's slice
   `mkslice p, regs + cmin + i₀, len p` is made in the copy's preheader
   (usize arithmetic: the row's first index, valid where the copy runs),
   and the element is `elem` of it at `i + (c − cmin − i₀)`, in the
   counter's type when its largest value fits it (else in usize), cast to
   usize (which the selector folds into the access): no `y * w + x` per
   access, an add per constant per iteration, shared by every row (blur's
   nine loads: two adds a pixel). Rows are made only when the loop's
   registers (what it reads and does not write, a slice two, the counter
   and the bound) and two per row, with `GPR_TEMPS` (3) for its own
   values, fit what the target's allocator gives (`GPR_BUDGET_A64`, 24;
   `GPR_BUDGET_X64`, 9: there blur's four rows would spill every value). At most
   `VERSION_MAX_GUARDS` (16) guards of each kind and `VERSION_MAX_DROPS`
   (256) checks a loop, of `VERSION_MAX_INSNS` (4096) instructions; a
   loop past a limit, or one that would pass `IR_MAX_REGS` or
   `IR_MAX_BLOCKS`, keeps its checks. Goose's blur, nine loads and a store
   a pixel, keeps none in its copy; Goose's sum, its pass's overflow check.
6. **An array's elements as a slice across a loop** (`pass_slicebase`,
   task 87): in a counted loop (its header tests a register the loop
   changes against one it does not) where a capacity array at an
   invariant p keeps its length (§5.1), `elem p, i` at a register index is
   `elem s, i` of `s = mkslice p, 0, len p` made in the preheader: its
   elements stay where they are, and the selector folds an element of a
   slice at a register index into the access (`ldrb w, [x, w, uxtw]`),
   where the length in front of a capacity array's elements costs an add.
   The outermost loop that qualifies takes it; not a probe loop, which
   may stop after one iteration (lru's `find`).
7. **Narrow values in 32 bits** (`pass_widen`, task 87): an add, sub or
   mul of u8 or u16 values that is exact (§5's analysis: it cannot wrap),
   an and, or, xor or shift right by under 8 of them, and a widening cast
   to them, compute the same value in a u32: each writes a u32 register
   instead, its narrow operands cast up (free for a normalised value),
   and its narrow register is a cast down of that, read where something
   other than such an operation, a cast or a comparison with an immediate
   reads it (otherwise it goes): blur's nine-term u16 sum is nine 32-bit
   adds with no `uxth` between. Then **multiplications by a power of two**
   (`pass_pow2`) are shifts, which the selectors fold into the operation
   that reads them (`add w, w, w, lsl #1`). Then **chains of equality
   tests as a search** (`pass_switch`): blocks each testing one integer
   register against a different constant (`eq` or `ne` and the `cbr` on
   it, the comparison read there alone), every link after the first
   entered from the one before alone — an if-else chain, `b == 32 || b
   == 10 || …`, a match on a byte — at least `SWITCH_MIN` (5) and at most
   `SWITCH_MAX` (256) of them: the tests are pure and their constants
   distinct, so their order does not matter, and the chain is a binary
   search on `lt` of the sorted constants, leaves of at most
   `SWITCH_LEAF` (3) tests in a row, the chain's end where nothing
   matched (no recursion: a stack of ranges). The JSON tokeniser's
   dispatch: four compares where a string's quote took eleven.
8. **Layout** (as before, and round 2 of task 87): of a block ending in a
   `cbr` on `eq x, C` (C an immediate, x no tag a `get_tag` read: a
   match's arms are as likely as each other), the false successor is the
   one placed next when the two score alike, the true edge (a byte
   against one value of 256) the taken branch: the JSON tokeniser's
   string loop takes one branch a byte, as clang's does. Before it, an
   integer comparison of a register with itself (two that CSE made one:
   the vectoriser's guard of an index that is the counter itself) is the
   constant it is, and a `cbr` in its block on it a `br`
   (`pass_selfcmp`, after CSE), and `rem a, k` and `div a, k` of one
   register and one constant (not 0, not −1), the second where the
   first's block dominates it and no path between writes a, are one
   division: the remainder `a − q × k`, exact since |q × k| ≤ |a| and the
   IR's division truncates (`pass_divrem`: respond's `d % 10` and `d /=
   10`, one reciprocal multiply where there were two).
9. **Loop rotation** (`pass_rotate`, after versioning, which needs the
   test in the header): a header of at most `ROTATE_MAX_HEAD` (4) pure
   instructions, a comparison and the `cbr` on it, whose comparison's
   register is written there alone and read by that `cbr` alone, is
   copied over each latch's `br` to it, the copy's comparison into a
   register of its own: one conditional branch per iteration instead of a
   branch back and the header's. A comparison read elsewhere stays (`while
   a && b`, whose second half writes the first's register: the case
   `test/testing/host/speed` keeps).
   Then **an element's offset from a length, at a loop's exits**
   (`pass_topexit`, round 4; not with `--check-roots`): a register T that
   a loop writes only as `T = cast(elem X, L) - R + K` with `L = L + n`
   later in the block and K = n × the element's size (n an immediate or
   a register, K then n, `mul n, size` or `shl` of it) — a push's or an
   extend's new data-stack top, which pass_promote carries in a register
   to store once on the way out — or as `T = cast(elem X, L) - R` (K =
   0), with X and R written before the loop and not in it, holds after
   each such write T = f(L) = cast(elem X, L) - R: the address of
   element L, past the last, as an offset from R (an element's address is
   its array's elements' start plus the index times the size, in
   wrapping `usize` arithmetic, so f(L + n) is the push's sum). A forward
   analysis over the loop's blocks says at each point whether T is still
   as at the loop's entry (no path from the entry wrote it), is f(L) (on
   every path such a write came after the last write of L), or neither;
   T may be read in the loop only by a store of it where it is one of
   the first two (a read in a write's window before L's update, or
   anywhere else, leaves T alone). Then T's writes in the loop go, a
   store of T where it is f(L) stores f(L) computed there, and an edge
   out of the loop after which T is read (liveness) gets `T = f(L)` where
   T is f(L), nothing where it is as at the entry, at the start of an
   exit whose every predecessor is such an edge or else in a block of its
   own on the edge, placed right after the edge's source; a loop with an
   edge out where T is neither keeps its writes. It runs after rotation,
   so that a loop's way out (from the rotated latch) comes after an
   iteration while the edge that runs none leaves from the guard in front
   of it, where T is as before; the innermost loops first, so an inner
   loop's exit is the outer loop's write of the K = 0 form (at most
   `TOPX_ROUNDS`, 64, loops, `TOPX_MAX_EDGES`, 256, blocks on edges, and
   `TOPX_CANDS`, 8, registers a loop). Nothing it changes is memory: a
   store of T stores what it stored. Blur's fill loop pushes onto two
   arrays with no top computed (17 instructions to 11), push's records,
   sum's and particles' fills likewise (`test/opt/speed/tops.mt`,
   `test/testing/host/speed`'s `round4.mt`: a callee's array above the
   caller's after each kind of loop).
10. **Scheduling** (unchanged).
11. **Sinking** (`pass_sink`): a shift by an immediate, an element's or a
   field's address, a cast or a `not`, read once later in its block, moves
   to just before its reader (before the producers already sunk next to
   that reader: an index cast stays next to its element; a store's
   address right before the store, after what its value needs), unless an
   operand is written or a call is between; then a rotate (two opposite
   shifts of one register and their `or`, `xor` or `add`) read once later
   moves, all three, next to its reader.

`mote ir --after speed` prints the IR after these passes (a host and
`opt = "speed"`; docs/passes.md §8), `test/opt/speed/` a case of each.

The selector (`src/a64_sel.c`) folds a producer into the instruction right
after it when that instruction is its one reader (`g->uses`):

| producer, then | emitted |
|---|---|
| `elem p, k` or `field p` → `load`/`store` of it | the access at `[p, #off]` (scaled, in range) |
| `elem p, i` → `load`/`store` | `[p, i, lsl #log2 size]` (the element's size a power of two, no prefix) |
| `cast` of an unsigned ≤ 32-bit `j` to usize → `elem p, (that)` → access | `[p, wj, uxtw #k]` |
| `shl x, k`, `shr x, W − k` (either order, unsigned) → `or`/`xor`/`add` | `ror` |
| the same rotate → `and`/`or`/`xor` | that operation with the operand `ror #k` |
| `shl`/`shr` by an immediate → `add`, `sub` (second operand), `and`, `or`, `xor` | the shifted-register form (`asr` for a signed `shr`) |
| `not y` → `and`/`or`/`xor` | `bic`, `orn`, `eon` |

The allocator (`src/a64_ra.c`) weighs each register by its reads and
writes, 8^loop depth each (round 2: the natural loops a block is in,
`loop_depths`: an edge whose target dominates its source is a back edge,
the target's loop what reaches the source without passing it; the
layout's backward branches had counted each guard of a versioned loop
as a loop, so that blur's vector loop and its scalar fallback weighed
alike and the vector loop's nine pointers were spilled; at most 6), and
spills, of the interval it allocates and the active ones
whose registers would do, the one that weighs least (of equal weights the
one ending last, as before): a value an inner loop does not use goes to
the stack before one it does.

The AArch64 runtime's `__mote_memcpy` (`src/a64_rt.c`: an aggregate copy
of more than 32 bytes, a byval argument of more than 64, an aggregate
fill) copies 16 bytes at a time by `ldp`/`stp` of x16 and x17 while more
than 16 are left, then the last 16, which overlap what is copied, and
under 16 the first and the last 8, 4, 2 or 1 the same way (task 87; it
copied 8 bytes a loop step, then single bytes); it still touches only
x0-x2, x16 and x17, and still stores upward, as an extend's copy does
(docs/stacks.md §8.1). bench/goose/scene.mt copies a 120-byte node a step.

The selector also no longer extends the result of an `and`, `or` or `xor` of operands of
fewer than four bytes (both are normalised), nor a
normalised unsigned narrow value cast to 32 or 64 bits (`mov w`, or
nothing to the same register). Nor (round 2) a value of one or two bytes
that only stores of its size read (`stored_only`: no other instruction,
copy or call reads its register, not a parameter, not with
`--check-roots`), a narrowing cast to it none: its bits above the size are
never looked at (`b'0' + (d % 10) as u8` pushed: no `uxtb` before the
`strb`).

**What a register holds (task 87, the a64 workstream).** A value of at
most four bytes is held as its 32-bit form, normalised (an unsigned one
zero-extended, a signed one sign-extended to 32 bits), and zero above bit
31, which every W-form instruction writes. C does not promise either: the
result of an `extern "C"` call, of a call through a function value and of
an `import` or `syscall` built-in, and on entry the parameters of a
`#[c_callback]` or exported function, are normalised to it (`norm_from_c`:
`mov w`, `uxtb`, `sxth`, …). So a cast of an unsigned value of at most
four bytes to 64 bits is no instruction when it stays in its register,
and a widening cast between narrow types (`u8` to `u16`; a signed one to
a signed one) none at all.

**Bounds** (`a64_bounds`): each register of an unsigned type (or `bool`)
has a bound over all its writes, to a fixed point from below (a parameter,
a load, a call: its type's largest value; an `and` the smaller bound; an
`add` or `mul` the sum or product; a shift by an immediate the bound
shifted; `or` and `xor` the bound's bits filled; `rem` by d at most d − 1;
a cast from an unsigned type its operand's, and an `i64` cast from one the
same bits; a capacity array's `len` its prefix's largest, a fixed array's
its length; a `sub` right after the `check_sub` of its operands its
minuend's), a register still growing after
`UB_ROUNDS` (8) rounds going to its type's largest. An `add`, `mul` or
`shl` of a type of one or two bytes whose operands' bounds keep the result
within its type needs no `uxtb`/`uxth`, a narrowing cast of such a value
none, a cast of a 64-bit value below 2^32 to 4 bytes none in its register, and the shifted-operand fold above applies to them too (`add w7, w7,
w8, lsl #1` for blur's `src[i] as u16 * 2`). A wrapping operation that may
leave its type is normalised as before (`test/testing/host/speed`'s
`narrow_bounds`).

More of the selector (each in `test/testing/host/speed`):

| what | emitted |
|---|---|
| `div`/`rem` of an unsigned value by a constant that is not a power of two | the dividend times its reciprocal (Granlund and Montgomery): `umulh` and a shift; when the reciprocal needs 65 bits, an even divisor's dividend shifted right first, else `t + ((n − t) >> 1)`; a 4-byte one as 64 bits; the remainder `msub` (`div_by_constant`) |
| the same of a signed value (not by 0, 1 or −1) | `smulh` by Hacker's Delight's magic (§10-6), the dividend added or subtracted, `asr`, plus the sign bit; by a power of two the bias `(n >> 63) >>> (64 − k)` added and `asr` (`and` and `sub` for the remainder) |
| `mul` by 2^k + 1, 2^k − 1 | `add rd, x, x, lsl #k`; `lsl` and `sub` |
| `check_add`/`check_sub`/`check_mul` a, b right before the `add`/`sub`/`mul` of the same operands (4 or 8 bytes) | the operation once, into its register: `adds`/`subs` and the branch on V or C; for `mul` the high half (`smulh`/`umulh`, or `smull`/`umull` and a compare of the 64-bit product with its low half extended) |
| a check's trap | out of line: the check branches to a stub after the function's `ret` (`mov w0, #reason; bl __mote_trap`, with the check's place), so the path that passes falls through, no taken branch per check; a stub is placed sooner, behind a branch over it, once the oldest branch to it is `A64_STUB_SPAN` (65536) words back (`b.cond` reaches 1 MB) |
| a capacity array's element at a register index → its one load or store | `add x16, base, i, lsl #k` and the access at the prefix's offset (`[x16, #4]`); with an index cast folded, `add x16, base, wi, uxtw #k` |
| an `or` tree of byte loads `b[k + j] as T << 8j` (or `<< 8 (n − 1 − j)`), j < n, n 2, 4 or 8, its loads, casts, shifts and inner `or`s read once, one array, its index an immediate or a register plus an immediate, no store, call or intrinsic between the first load and the root, neither register written there (`a64_combine`) | one `ldrh`/`ldr w`/`ldr x` (`ldur` for an offset that does not scale) at the root, `rev16`/`rev` for the big-endian order; the allocator keeps the array's and the index's registers live to the root (`combined_loads`) |
| `fill` of a constant, at most `A64_FILL_INLINE` (256) bytes | the constant's bytes in one 64-bit pattern (`xzr` for zero), `stp` of 16 bytes at a time, the tail in smaller stores |
| `memcpy` of at most `A64_COPY_INLINE` (256) bytes | `ldp`/`stp` of `q30`, `q31`, 32 bytes at a time, then 16, 8, 4, 2, 1 |
| a folded access at an offset its size does not divide, −256 to 255 | `ldur`/`stur` (`ldursh`, …) |
| a load, then a cast of it to 8 bytes that reads it alone | the load extends: `ldrsw x`, `ldrsh x`, `ldrsb x` for a signed one, the zero-extending load into the cast's register for an unsigned one (`access_forms`) |
| a load or store whose address (a field's, a payload's, an element's at an immediate index) an earlier instruction of its block computes for it alone, its base not written between (the scheduler moves loads away from their addresses) | the access at `[base, #offset]` there, the address instruction gone; the allocator keeps the base live to the access |
| *addresses as chains* (round 3, `a64_combine`): a load or store whose address is a field's, a payload's or an element's of an address the block computes for it alone, and so on, `ACHAIN_MAX` (8) deep, at most one element at a register index among them, the chain's base and index not written between, its offsets summed below 32760; the last link may be an address at a constant offset others read too (written once), which goes when every read of it is such a chain's | one base, the index scaled into it once (`add x16, base, i, lsl #k`; (2^s + 1) 2^t bytes two adds; else `madd`), the access at the summed offset (`[x16, #40]` for scene's `pool[i].local.t.x`, not `madd`, `add #4`, `add #36` and `[x0]`); the inner address instructions gone; the allocator keeps base and index live to the access (`address_chains`) |
| an address instruction read twice or more whose operand is such a chain | its whole address at once: the scaled index and one add of the summed offset (lru's `items[f].val`) |
| `get_tag` of an `Option<&T>` (a link: 0 is None) read once, by an `eq` or `ne` with 0 or 1 that a `cbr` right after reads alone, or by the `cbr` itself (round 3) | the link's load and `cbz`/`cbnz` (not `cmp`, `cset`, `cmp #1`, `b.ne`) |
| a cast to an integer no wider than its operand, read once, by a cast of it to 8 bytes right after (round 3) | one extension of the operand from the narrow width (`sxth x5, w4`, not `sxth w5, w4; sxth x5, w5`) |
| a `mul` of 4 or 8 bytes read once, by the `add` right after it or the `sub` that subtracts it, not by 2^k or 2^k ± 1 (round 3) | one `madd`/`msub` into the add's register (a remainder `pass_divrem` made `n - q × d`: respond's digits) |
| a store of the integer 0, or of an enum's tag 0 (round 3) | from `xzr`/`wzr` (no `mov` of 0 into a scratch register first) |
| a float `mul` one of whose operands is 2.0 (an immediate, or a register written once, by a copy of it) (round 3) | `fadd d, x, x`: the same value, exactly, with an add's latency (mandel's `two * x * y`, in its loop's chain) |
| a byval aggregate passed in registers alone (16 bytes at most) whose argument is a slot's address (a register written once, by `addr`) (round 3) | its words loaded from the slot into the argument registers, no copy into the call's temporaries first |
| an element of (2^s + 1) 2^t bytes at a register index | `add x15, i, i, lsl #s; add rd, base, x15, lsl #t`, no `mov` and `madd` |
| a comparison with a small negative constant | `cmn` of its negation |
| a float constant: +0.0, or ±n/16 × 2^r (n 16..31, r −3..4) (round 2) | `fmov s, wzr`; `fmov s, #imm` (`a64_fmov_imm`; else a `mov` and an `fmov` from it) |
| `mkslice p, lo, hi` into registers (round 2) | the pointer straight into its register when neither bound is there, the length `sub` into its own: no copies through scratch |
| `add`/`sub` of a constant whose negation is below 4096 (round 2) | the other operation of the negation (`sub x1, x2, #1`, not a `mov` of −1 and an `add`) |
| a lone `check_add`/`check_sub` of a constant below 4096 (round 2) | `adds`/`subs` with the immediate and the branch on V or C (no register for it) |
| a comparison a `cbr` right after reads, read again later too (round 2) | `cmp`, its `cset`, and `b.cond` on the flags (not `cbz` on the `cset`'s register) |
| a copy, or a cast that keeps the bits, whose source and destination are one stack slot (the allocator's one value, spilled) (round 2) | nothing (not a load and a store back) |
| `add` of a constant and a register | the constant second (`add rd, x, #imm`, `adds`) |

**The allocator, further.** Before the scan (`a64_ra_run`):

- *one value, one place*: `d = copy s`, `d = len s` (s a fat
  reference) or `d = cast s` where the cast leaves the register as it is
  (between two 8-byte integers, references or pointers, or of an unsigned
  integer of at most 4 bytes to 8), or `d = field s` or `d = payload s`
  at offset 0 whose hull lies within s's, s no parameter and no call in
  s's hull (round 3: particles' `p.pos`, no `mov`; an alias makes its
  root one segment, its hull, which must not take a parameter across a
  call: sexp's `walk` stays shrink-wrapped), d and s each
  written once (a parameter at the entry), puts
  d where s is (s's register, its pair's second, or its stack slot plus
  8) for the whole of both hulls, so the copy is no move and two names of
  one value take one register;
- a copy's destination whose source ends at the copy prefers the
  source's register (`hsrc`);
- *where a value is live*: per block, from just before its first
  instruction (live in) or a write there, to its last read before the
  next write that does not read it, or to the block's end (live out)
  (round 2: a value written again in a block is dead from its last read
  to that write, and another value may have its register there); a value
  crosses a call only where a segment holds the call, not wherever its
  hull does;
- a constant written once (a copy of an immediate) that is spilled is
  made again where it is read (`A64L_REMAT`, a `mov`), never stored, and
  weighs a quarter against the others.

After the scan, *copies biased* (`bias_copies`, round 2): for each `d =
copy s`, or a cast that leaves the bits as they are (`same_bits_cast`),
their roots in two registers, d takes s's register when no other value
given that register has a segment meeting d's (and, d crossing a call,
the register is callee-saved), else s takes d's likewise, two rounds at
most. s does not count against d where d's segment begins at such a copy
of s and ends in its block before either is written again: both hold one
value there (the pointer a loop over a variable-mode array copies for its
comparison, records). A value copied into a temporary and back in a loop (`r = xs_next(r)`
inlined: `mov x3, x0`, three `eor`s on x3, `mov x0, x3`) is one register,
the copies none (`biased_copies`).

After allocation, *loops* (`promote_in_loops`): for a loop of the layout
(blocks h .. b, a branch from b back to h) with no call, which only one
block p outside it enters (at h), a value spilled or rematerialised that
the loop reads and neither the loop nor p writes goes into a register free
over the whole loop and the end of p: loaded once in p, after its last
call, and read from the register inside the loop (its aliases too).
Likewise a constant the loop needs in a register each time it runs (a
`mul`'s, but not one by 2^k or 2^k ± 1, which the selector makes a
shift, add or sub; or one of two or more instructions to make), and
(round 2) the multiplier and, for a remainder, the divisor of a division
by a constant (`a64_div_consts`: what `div_by_constant` makes in a
register; the selector reads it from the loop's register by its bits,
`const_reg`, and an operation's own immediate forms see the immediate,
never the register), (round 3) the constant of a comparison, an add or
a sub that fits none of their immediate forms (12 bits, or 12 shifted
by 12, either sign: one `mov` each time it runs, mandel's
`i < 20000`), and (round 3) the size an element at a register
index multiplies its index by when it is neither 2^k nor (2^s + 1) 2^t
bytes (`madd`; scene's 120-byte nodes): made once there. And a float constant an add, sub,
mul, div or comparison of floats reads that takes two instructions or
more (not +0.0, not an `fmov` immediate) goes into a V register free over
the loop (`loop_fconst`): particles' `- 0.0625` a step. Innermost loops
first, the values read most first, at most `OVR_MAX_PER_LOOP` (8) each of
values, integer and float constants a loop (`loop_promotion`; respond's
FNV loop over its output, after inlining into a main whose callee-saved
registers the calls around it take; `loop_constants`).

**The frame** (`compile_func` in `src/a64.c`): a function that saves its
frame record and passes no arguments on the stack keeps the record
(x29, x30) and its callee-saved registers at the bottom of its frame:
`stp x29, x30, [sp, #-frame]!` makes the frame and saves the pair at once,
`mov x29, sp`, and the epilogue's `ldp x29, x30, [sp], #frame` undoes both
(frames above 504 bytes: `sub`, `stp`, and `ldp`, `add`); the frame base
of the debug information is x29 itself. Two instructions fewer per call
in a recursive function (bintrees' `check`, tree, sexp, interp).

**Shrink-wrapping** (`a64_sw_prepare`, `a64_sw_ok` in `src/a64_ra.c`,
round 2; `opt = "speed"`, not `--debug`): the blocks a function runs from
its entry through blocks with no call, no slot's address, no intrinsic
but NEON's (nor anything else that needs the frame: a helper call, an
async or ISR instruction), less every block reachable from one that needs
it, are *R*; the rest reachable from R are *F*. When some R block returns
(an early exit; a leaf whose checks alone asked for the frame record,
its traps' stubs being out of line and never returning, is all R), R
runs without the frame: its `ret` is `ret`, and the prologue goes in a
*landing* block before each F block an R block branches to, every
such edge going to it. A register live into such a target is renamed in
F (v′), the landing copying it (`v′ = copy v`, which the allocator never
makes one value with v: its `aux` is `A64_SW_COPY`), so v can be in a
caller-saved register in R and v′ in a callee-saved one across F's calls.
Before that, each `br t` to a block t of at most `A64_SW_TAIL` (4)
instructions ending in `ret`, none needing the frame, takes a copy of t
(the arms of a match meeting at its `ret` return each by itself: interp's
`eval` returns a number's value without a frame). After allocation, R's
values, the parameters and any constant a loop in R keeps in a register
must be in caller-saved registers or rematerialised constants (never the
stack), else the function is compiled again without any of it. A function
whose blocks are all R makes no frame at all (`stack_frame` 0). At most
`A64_SW_MAX_BLOCKS` (4096) blocks; not a function with an aggregate
result, a byval or stack parameter, an ISR, an async, exported or
C-callback function (`shrink_wrap`).

**Pairs of accesses** (`pair_accesses` in `src/a64.c`, round 2; `opt =
"speed"`, not `--debug`): after a function is emitted, two loads (or two
stores) of 4 or 8 bytes next to each other in its code, through one base
register, at unsigned offsets one access apart (the lower below 64
accesses), are one `ldp` (`stp`), unless the second is a branch's target
or a relocation's word; a load's first destination may not be the base,
and the two destinations differ. The words after it move down one, and
every index into them (labels, fixups, line and trap marks, the body's
start) with them: lru's probe reads a slot's two fields with one `ldp`, a
node pushed in bintrees stores its two links with one `stp`
(`paired_accesses`). Round 3: two accesses of floats (`ldr s`, `ldr d`,
`str s`, `str d`) pair likewise (`ldp s`, `stp d`), and before pairing a
load or store moves up, over at most `PAIR_WINDOW` (8) words, to the one
of its kind one access away through the same base (`hoist_pairs`): every
word it passes a data-processing instruction or an access at an unsigned
offset, none naming its register in any register field nor writing its
base, an access only a load past a load or, through the same base, one
whose bytes are disjoint from its own; no branch, branch target,
relocation or trap mark among them (particles' `pos.x` and `pos.y` one
`ldp s`). A constant made again into the register that already holds it
(the same `movz`, `movn` or `orr` of `xzr` and an immediate, up to
`FWD_WINDOW` words after, every word between no branch target and
writing no register of that number) goes, and two stores it separated
pair (bintrees' leaf, `NONE` twice: one `mov` and one `stp`). Before the pairs, a load of 4 or 8 bytes
of what a store of the same size wrote (or, at sp plus an offset, what
a load of the same size read: a spilled value reloaded) at most
`FWD_WINDOW` (8) words
before, at the same base and offset (or at sp plus the offset when the
store's base is `add base, sp, #imm` up to as many words before it: a
slot's address), every word between neither a branch's target nor
anything but a data-processing instruction, a load at an unsigned
offset or a conditional branch out, none writing the stored register or
a base, reads the stored register: nothing when the two registers
are one, else a `mov` (`stored_reloads`: lru's loop counter spilled and
read back right after its store; sexp's `walk_chain` passing its
`Option<&Node>` through a slot).

Where linear scan spills, a second allocator runs on the same intervals
(`run_greedy`): heaviest first (shorter first among equal weights), each
into a register free over its segments (its hint, a copy's source's
register, then the pool's order), else the stack; of the two allocations
the one whose spilled values weigh less is kept. Linear scan is optimal
when nothing spills; the greedy one keeps an inner loop's values in
registers ahead of long-lived ones an outer loop reads (respond's FNV
loop kept its hash on the stack before).

**The kernels** (`bench/kernels/`, as `bench/goose/`): `crc32.mt`,
`chacha20.mt`, `sha256.mt` run std's `std.math.crc32.update`,
`std.tls.chacha20_xor` (verified against RFC 8439 §2.3.2 and §2.4.2 on the
host) and `std.crypto.sha256.digest_of` over a 64 MB buffer filled from
xorshift32, `REPS` passes, timing the passes alone with
`os.clock.monotonic_ns`; `c/NAME.c` is the same algorithm in portable C
(clock_gettime), built with `clang -std=c11 -O2`. `sh bench/kernels/run.sh
MOTE ROOT` (./test/run.sh's `kernels`) runs each at 1 MB, one pass, against
`expected/NAME.small` (made by the C side, the CRC and the digest checked
against zlib's and hashlib's); `… compare` builds both at full size, keeps
the best of `RUNS` (7) runs after a warm-up, Mote's and C's alternating,
checks the outputs equal and
prints Mote / C with the 1.20 gate; `UPDATE=1` writes the table into
`bench/kernels/results.md`, which says what misses and why: at the last
run crc32 1.00, sha256 1.21 (on the gate, 1.16 to 1.27 over runs on a
loaded machine), chacha20 2.99.

Task 87 (the a64 workstream) restructured the two slow kernels' Mote,
the algorithms unchanged: `std.tls`'s block function keeps the state's
sixteen words in sixteen locals through the twenty rounds (the quarter
round written out on them, `cc_block`), the key stream is a `[u32le; 16]`
whose bytes (`to_bytes`) are the little-endian serialisation, and
`chacha20_xor` xors a whole block sixteen bytes at a time in
`simd<u8, 16>` (byte by byte for a last partial block), as clang
vectorises the C fixture's loop; `std.crypto.sha256` writes Maj in its
four-operation form, `(a & (b ^ c)) ^ (b & c)`. With the selector's and
the allocator's work above (kernel cycles, the difference of a run of
`2 REPS` and of `REPS`, on a loaded Mac): chacha20 1.05, sha256 1.13,
crc32 1.01.

## 18. Threads (task 76)

What a host gives threads, the rest being docs/threads.md:

- **The thread model.** `ThreadModel.Clone3` (linux-aarch64): a thread is
  `clone3` with `CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND |
  CLONE_THREAD | CLONE_SYSVSEM | CLONE_SETTLS | CLONE_PARENT_SETTID |
  CLONE_CHILD_CLEARTID`, on a stack and with a TLS base of its own, raw
  system calls throughout (no libc). `ThreadModel.Pthread`
  (macos-aarch64): `pthread_create` with a stack of Mote's own
  (`pthread_attr_setstack`), through libSystem's imports, as everything on
  macOS. `ThreadModel.Clone3` on linux-x86_64: the same `clone3`, its TLS
  `fs_base` (docs/x64.md §6.4). `ThreadModel.CreateThread`
  (windows-x86_64): `CreateThread`, the block in a TLS slot of the TEB
  (docs/windows.md §4.6).
- **The TLS register.** `HOST.tls_reg` names what a thread program's
  statics are addressed through (docs/threads.md §4): `tpidr_el0` on
  linux-aarch64, which `CLONE_SETTLS` sets to the thread's block;
  `tpidrro_el0` on macos-aarch64, the TSD array, whose slot of a pthread
  key holds the block; `fs_base` on linux-x86_64, set to the block, whose
  word at 64 is the block's own address (`mov reg, fs:[64]`).
- **The manifests' calls** std.thread makes from Mote: `sys_futex` and
  `sys_sched_getaffinity` (both Linux hosts' tables, so std.thread
  type-checks on linux-x86_64 too), `sys_ulock_wait`, `sys_ulock_wake`
  (IMPORTS `ulock_wait`, `ulock_wake`: libSystem's `__ulock_wait` and
  `__ulock_wake`), `sys_pthread_join` and `sys_sysctlbyname` on macOS. The
  runtime's own (`clone3`, `munmap`, `pthread_create`,
  `pthread_attr_setstack`, `pthread_key_create`, `pthread_setspecific`,
  `pthread_exit`, `pthread_sigmask`) are emitted by the backend
  (src/a64_rt.c), as `_start`'s are.
- **`[threads]`** of mote.toml (§5): `max`, `workers`, `queue`
  (docs/threads.md §5.1).

## 19. Shared libraries: imports through the GOT (task 83)

A host program may call C functions of the system's shared libraries:
libm, zlib, Vulkan, SDL3. It declares them `extern "C"`, by hand or
through bindgen (`use c.NAME` of a header in `[c] headers`,
docs/bindgen.md §5), and names the libraries in `[c] shared`; the system's
loader binds them when the program starts. What the program imports
decides its link: an image that imports is dynamic, one that does not is
static (on Linux; every Mach-O is dynamic, §10). `mote size` says which
(§19.5). The reverse direction, a Mote library loaded by a C program, is
`mote build --lib -o libNAME.so|libNAME.dylib` (docs/export.md §11), or
`-o NAME.dll` on Windows (docs/windows.md §3.4).

### 19.1 `[c] shared` and the manifest's `LIBS`

```toml
[c]
headers = ["include"]                 # where use c.m finds m.h (docs/bindgen.md §5)
shared = ["m", "z", "libfoo.so.2"]   # at most CFG_MAX_C_SHARED (16), each once
```

Each entry is a library the image's loader loads before the program
starts (`cabi_config` in src/cabi.c reads it, `resolve_shared` in
src/host.c resolves it):

- a **short name** (no `.`, no `/`): the host manifest's `LIBS:
  [SharedLib; N]` (`hal.host.SharedLib { name, file }`) gives its file.
  The Linux hosts map `c`, `m`, `dl`, `pthread`, `rt`, `z`, `vulkan` and
  `SDL3` to their sonames as glibc and the distributions install them
  (`libc.so.6`, `libm.so.6`, `libdl.so.2`, `libpthread.so.0`, `librt.so.1`,
  `libz.so.1`, `libvulkan.so.1`, `libSDL3.so.0`); musl's loader takes the
  same names for its one libc. macos-aarch64 maps `c`, `m`, `dl` and
  `pthread` to `/usr/lib/libSystem.B.dylib` (libSystem holds them), `z`
  to `/usr/lib/libz.1.dylib`, `vulkan` and `SDL3` to Homebrew's files,
  and `objc`, `Metal`, `QuartzCore` and `Foundation` to the system's
  install names (in the dyld shared cache). A short name `LIBS` does not list is an
  error at the entry that names the list and the file form;
- a **file name** (with a `.` or a `/`): taken as it is, the soname the
  loader searches for (`libvulkan.so.1`) or a dylib's path
  (`/opt/homebrew/lib/libSDL3.0.dylib`).

The libraries an image that imports needs, in order (`host_manifest.needed`):
macOS's `boundary_lib` (libSystem, library 1: the runtime's own calls),
then `[c] shared`'s files as written, then on Linux the C library (`LIBS`'
`c`), each once; after the pipeline, an image that keeps an import of
std.gpu (a module `gpu` or `gpu.*`) adds the libraries the manifest's
`GPU` gives the program's shader engine (`host_add_gpu_libs`,
docs/gpu.md §10.1). They are written only for an image that imports, or one
`[target] link = "dynamic"` asks for; a program that names `[c] shared`
and calls none of its functions gets a static image. `[c] shared` on a
part is an error at the entry (a part links C as archives and objects,
docs/cabi.md §7). windows-x86_64's `LIBS` maps the short names of
Windows's own DLLs (`c`, `m` and `ucrt` to `ucrtbase.dll`, `user32`,
`ws2_32`, …); a PE import names its DLL, so each function's comes from
`#[link("NAME")]` on its declaration or block (docs/cabi.md §1.1), or is
the one library of `[c] shared` (docs/windows.md §2.1). Every PE image
imports (kernel32 for its runtime), so `needed` there starts with
`boundary_lib`.

**The link.** After the pipeline, the driver (`host_backend_flags`)
looks for an `extern "C"` function the program still calls (an unused
declaration is gone with `reach`). One makes the image dynamic: the
AArch64 backend's `a64_add_import`, the x86-64 backend's `X64_F_DYNAMIC`.
`[target] link = "static"` with one is refused, with the reason:

```
mote: error: [target] link = "static": the program imports hypot (an extern "C" function), which only the system's dynamic loader binds, and a static image has no loader; a program that imports is linked dynamically (docs/host.md §19.1)
```

A Linux program that imports and has a `#[thread]` fn is refused too:
glibc's loader gives main's thread its TCB in `tpidr_el0`, where the
Linux thread runtime (§18) keeps a worker's block and reads 0 as main's.

### 19.2 bindgen on a host

`use c.NAME` in a host program reads its header with the host's C ABI
(`aarch64` on both AArch64 hosts, `sysv64` on linux-x86_64, `win64` on
windows-x86_64; `deps_opts.host`, `program.c_host`), and on the 64-bit
ABIs an 8-byte `double` is `f64` (docs/bindgen.md §3.1): `double
hypot(double, double)` becomes `pub fn hypot(x: f64, y: f64) -> f64`.
f64 crosses the C boundary on a host (docs/cabi.md §2): the AArch64
backend passes it in `d0`–`d7`.

### 19.3 The image

**Linux (ELF64, src/elf64.c `elf64_write_dynamic`).** `ET_EXEC` at
0x400000, as the static image, with:

- `PT_INTERP`: `HOST.loader` (`/lib/ld-linux-aarch64.so.1`,
  `/lib64/ld-linux-x86-64.so.2`), the `.interp` section first in the
  read-execute segment;
- `.hash` (the SysV hash, which glibc's and musl's loaders read),
  `.dynsym` (one undefined `STT_FUNC` global per import), `.dynstr` and
  `.rela.dyn`, then `.text` and `.rodata`;
- in the read-write segment, page-aligned: `.dynamic` (`PT_DYNAMIC`:
  `DT_NEEDED` per library of §19.1, `DT_HASH`, `DT_STRTAB`, `DT_SYMTAB`,
  `DT_STRSZ`, `DT_SYMENT`, `DT_RELA`, `DT_RELASZ`, `DT_RELAENT`,
  `DT_FLAGS` = `DF_BIND_NOW`), `.got` (8 bytes per import, zero in the
  file), `.data`, `.bss`; `PT_GNU_STACK` read-write;
- one `R_AARCH64_GLOB_DAT` (1025) or `R_X86_64_GLOB_DAT` (6) per import,
  against its dynamic symbol, at its GOT slot: the loader writes the
  function's address there before the entry runs.

Mote code calls an import through its slot, never through a PLT:
`adrp x16, slot; ldr x16, [x16, :lo12:slot]; blr x16` on AArch64, `call
[rip + slot]` on x86-64. There is no lazy binding (no PLT, no `.got.plt`),
so every import is bound at load (`BIND_NOW`), and a missing one stops
the program before `_start` with the loader's message. `_start` is the
static image's: the loader jumps to it with the kernel's stack (argc at
`[sp]`), having run the libraries' initialisers, and the program ends in
`exit_group` as before (the libraries' finalisers do not run, as after
`_exit`).

**macOS (Mach-O, src/macho.c).** Task 81's writer, signed ad hoc as
before (§11): an `LC_LOAD_DYLIB` per library of §19.1 after libSystem's.
An import's bind names its library's ordinal when the backend knows it
(the runtime's own and the manifest's IMPORTS: libSystem, 1); an `extern
"C"` function's is libSystem's when that is the only library, else
**flat lookup** (`BIND_SPECIAL_DYLIB_FLAT_LOOKUP`, n_desc ordinal
`DYNAMIC_LOOKUP_ORDINAL`, as ld64's `-undefined dynamic_lookup`): dyld
finds it in whichever loaded image defines it, since Mote does not know
which library of `[c] shared` holds which function.

### 19.4 `mote run` of a dynamic image

A dynamic Linux image needs the loader and the libraries in the system
it runs in. `mote run` runs it natively when the host is this machine,
else in `[run] container_dynamic` of mote.toml, else the environment's
`MOTE_CONTAINER_DYNAMIC`, else `[run] container`/`MOTE_CONTAINER` (§10;
`{dir}`, `{name}`, `{image}` as there). The suite's busybox image is
busybox's glibc build: it has `/lib/ld-linux-aarch64.so.1`, libc and libm
but no libz, so the tests use a Debian image: `docker.io/library/debian:12-slim`
for arm64 tagged `localhost/debian:arm64` (`MOTE_CONTAINER_DYNAMIC='podman
run --rm --init --pull=never -v {dir}:/w:ro localhost/debian:arm64
/w/{name}'`). musl's loader (Alpine) runs the same images when the image's
`PT_INTERP` names it; `HOST.loader` is glibc's.

### 19.5 What `mote size` says, and the dumps

After the image line (`ELF64, dynamic` or `ELF64, static`; a Mach-O is
always dynamic) `mote size` prints, for an image with imports or
libraries, two lines:

```
needed: libm.so.6, libz.so.1, libc.so.6 (loaded by /lib/ld-linux-aarch64.so.1)
imports: hypot, crc32 (2, bound into the GOT)
```

then the image read back: the segments (§10) and what the loader reads,
`elf64_print_dynamic` (the interpreter, the dynamic section with
`NEEDED` and `SONAME` by name, the relocations against their symbols'
names, the dynamic symbols; as `readelf -l -d -r --dyn-syms`) or
`macho_print_dynamic` (each `LC_LOAD_DYLIB` and a dylib's
`LC_ID_DYLIB`, every bind decoded from the bind opcodes with its address,
symbol and library ordinal or flat lookup, every name of the export trie;
as `dyld_info -dylibs -fixups -exports`).

### 19.6 Tests

- `test/host/shared/` (golden cases): `linux/`, `macos/`, `x64/` — `mote
  size` of a program importing hypot and crc32 (crc32 alone on x86-64),
  with the dumps; `err_static/` (the refusal of §19.1), `err_names/` (a
  name twice, a short name `LIBS` lacks), `err_part/`.
- `test/hw/host/run.sh` (`./test/run.sh`'s `hw:host`): `test/hw/host/libm`
  (hypot, hypotf and zlib's crc32 through bindgen, `[c] shared = ["m",
  "z"]`) built for both AArch64 hosts and run natively on a Mac and in
  `MOTE_CONTAINER_DYNAMIC`, against `libm.out`; and the libraries of
  docs/export.md §11.5. Each half is skipped with a line where it cannot
  run.
- Verified by hand (2026-11-26) on a Debian 13 x86-64 machine: `readelf
  -a -W` of the linux-aarch64 images (the dynamic executable, the `.so`
  files) reports nothing, and the linux-x86_64 image of
  `test/host/shared/x64` runs natively, crc32 bound by glibc's loader
  through `R_X86_64_GLOB_DAT`. hypot on x86-64 is not yet right: the
  x86-64 backend's selection passes an f64 constant argument as 0 (task
  69's, src/x64_sel.c).

## 20. The host speed gates (task 87)

The plan: "The concept's host table, run as a bench/host/ suite and
committed with the machine named: on the Mac natively (AArch64) and on a
GitHub-hosted x86-64 runner (the only place an x86-64 number is honest),
never under Rosetta." Its rows, each Mote against a fixture that machine's
own compiler builds, both run natively on the same machine at the same
time:

| group | rows | Mote | against | gate |
|---|---|---|---|---|
| kernels | crc32, chacha20, sha256 | `bench/kernels/NAME.mt` (std's code, §17) | `bench/kernels/c/NAME.c`, `clang -std=c11 -O2` | ≤ 1.20 |
| kernels | json | `bench/host/speed/json.mt`: a JSON tokeniser (every token of RFC 8259, strings with every escape, numbers by the grammar) over 32 MB of generated records, 16 passes | `bench/host/speed/c/json.c`, the same statement for statement | ≤ 1.20 |
| simd | lines | `bench/simd/count_lines.mt` (docs/simd.md §11), a 1 GiB file on stdin | `bench/simd/count_lines.c`, NEON or AVX2 intrinsics | ≤ 1.10 |
| simd | fir | `bench/host/speed/fir.mt`: a 32-tap FIR filter in `simd<f32, 16>` over 4 Mi samples, 48 passes | `c/fir.c`, NEON (`float32x4_t` ×4) or AVX2 (`__m256` ×2) | ≤ 1.10 |
| simd | conv2d | `bench/host/speed/conv2d.mt`: a 3×3 convolution in `simd<f32, 8>` over a 2048×2048 image, 400 passes | `c/conv2d.c`, NEON or AVX2 | ≤ 1.10 |
| goose | Goose's sixteen and the threaded Mandelbrot | `bench/goose/` (§15, docs/threads.md §10) at the large size | Goose's own build | ≤ 1.20 (task 71's line) |
| cpp | the sixteen | the same ports | Goose's idiomatic C++ (`$GOOSE_BENCH/../cpp`, `bench/host/goose_cpp.txt`: the first implementation Goose's run_bench.py files as "idiomatic"), `clang++ -std=c++20 -O2` | none: faster or slower, written down; `alloc` rows (the C++ allocates per object) are where Mote is expected to be faster, `flat` rows information |
| cpp | orderbook | `bench/host/speed/orderbook.mt`: a limit order book in Goose's style (20 M events: limit orders matched by price and time, cancels), every order an element of one growing array, a level a FIFO of indices | `cpp/orderbook.cpp`: `std::map` of `std::list` levels and a `std::unordered_map` from id to place | as the `alloc` rows |

**The fixtures.** The FIR filter and the convolution compute the same
operations in the same order on both sides — a multiply, then an add,
since std.simd has no fused multiply-add (docs/simd.md §3) — so their
checksums are equal bit for bit; every C or C++ fixture prints the lines
its Mote program prints, and `run.sh` fails a row whose outputs differ.
Goose's C++ is read from Goose's checkout (not copied into the tree:
it is third-party code, Apache-2.0, and its rows need that checkout for
Goose anyway). The order book's C++ is ours.

**`bench/host/run.sh MOTE ROOT`** (./test/run.sh's `hostspeed`): the four
programs of `bench/host/speed/` at their small size against
`speed/expected/NAME.small`, and their C and C++ fixtures against them
(with a compiler); the other rows' programs are checked by their own
scripts (`bench/kernels`, `bench/goose`, `test/simd`). **`… compare`**
times every row on this machine: `bench/host/runner.c` runs each side
twice as a warm-up and then `RUNS` (20) times, the sides taking turns run
by run (a Goose port's three sides together: Mote, Goose, C++), and
prints each side's median, minimum, maximum and spread, the numbers of
mote bench (docs/tools.md §2.9); a side whose spread, (max − min) /
median, is over `TOL` percent (5, mote bench's default tolerance) makes
the row NOISY, which is no result: its verdict says so, and only adds
whether the ratio of the medians and the ratio of the minima (each side's
best run) fall on the same side of the gate (`NOISY (MISS by medians and
by minima)`), which a reader may take as a hint and no more. The verdict
of a row that is not noisy is the ratio of the medians against the gate
(`PASS`, `MISS`; `faster`, `slower` against C++). A kernel's time is its own clock
around the kernel (its `ns` line on stderr), every other row's the whole
process. mote bench itself times only Mote images (a C program has no
`#[bench]`), so the runner applies its rule to both sides alike instead.
`UPDATE=1` writes this machine's section of `bench/host/results.md`
(between `<!-- run.sh: HOST … -->` marks, one per host): the machine, the
compilers' versions, Mote's version, the load average before and after,
and a row per benchmark with both medians, their ratio, the ratio of the
minima, both spreads and a one-line verdict. It runs natively on macOS on Apple silicon, Linux on
AArch64 and Linux on x86-64 (`-mavx2` for the intrinsics there), and skips
with a line elsewhere, under Rosetta too. `results.md` names, under the
tables, every row that misses as a Phase 5 optimiser task with the gap as
its budget.

**x86-64.** The plan wants a GitHub-hosted runner. There is no remote for
this repository; the x86-64 machine of task 69 (an i9-13900HX container)
is the stand-in, and `sh bench/host/run.sh ./mote . compare` there (with
`GOOSE=/root/goose/build/goose GOOSE_BENCH=/root/goose/bench/goose`) fills
its section. When it cannot be reached its rows say so (results.md).

**The first numbers** (2026-11-27, the Mac, results.md): crc32 1.00 and
the line counter 1.04 pass; sha256 1.22, json 1.83, chacha20 2.38, fir
1.25 and conv2d 1.38 miss; Goose's sixteen are 2.16 × Goose's time
(geometric mean), the threaded Mandelbrot 1.20; against idiomatic C++
Mote is faster in 7 of the 13 rows that allocate per object (0.06 to
0.74) and slower in 6 (1.08 to 1.72), 0.65 × over the 13. results.md
lists every miss as a Phase 5 optimiser task with its gap as the budget,
and what this task's optimiser work (§17's steps 0 and 5, docs/passes.md
§5) bought: conv2d 2.56 → 1.38, fir 1.79 → 1.25, json 2.28 → 1.83,
chacha20 2.92 → 2.38.
