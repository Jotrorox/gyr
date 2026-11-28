// The Windows x86-64 host manifest (docs/windows.md §1): Win64's calling
// convention at the boundary (rcx, rdx, r8, r9, the 32-byte shadow space,
// rbx, rbp, rdi, rsi, r12-r15 and xmm6-xmm15 kept by the callee), a PE32+
// image whose imports.mt table the loader binds, 4 KiB pages, the I/O
// completion port as the executor's wake source, CreateThread for the
// workers, and the console's control events as the signals.

use hal.host.{AbiKind, BoundaryKind, CpuFeatures, Errno, Host, HostArch, HostCaps, HostOs, ImageKind, LinkMode, SharedLib, SignalVec, ThreadModel, WakeKind}

pub const HOST: Host = Host {
    name: "windows-x86_64",
    arch: HostArch.X86_64,
    os: HostOs.Windows,
    abi: AbiKind.Win64,
    image: ImageKind.Pe64,
    link_modes: [LinkMode.Dynamic],
    boundary: BoundaryKind.Import,
    boundary_lib: "kernel32.dll",
    loader: "",
    page_size: 4096,
    va_bits: 47,
    data_stack: 256 * 1024 * 1024,
    reserved_reg: "",
    tls_reg: "gs",
    wake: [WakeKind.Iocp],
    thread_model: ThreadModel.CreateThread,
    cpu: CpuFeatures {
        neon: false,
        crc32: true,
        aes: false,
        sha2: false,
        atomics: true,
        sve: false,
        sse42: true,
        avx2: true,
        avx512: false,
    },
}

// [c] shared's short names (docs/host.md §19.1, docs/windows.md §2.1): the
// DLLs that ship with Windows. The C runtime is the Universal CRT's
// ucrtbase.dll (strlen, qsort, the math functions); msvcrt.dll is the
// older one, still there for programs that name it.
pub const LIBS: [SharedLib; 14] = [
    SharedLib { name: "c", file: "ucrtbase.dll" },
    SharedLib { name: "m", file: "ucrtbase.dll" },
    SharedLib { name: "ucrt", file: "ucrtbase.dll" },
    SharedLib { name: "msvcrt", file: "msvcrt.dll" },
    SharedLib { name: "kernel32", file: "kernel32.dll" },
    SharedLib { name: "user32", file: "user32.dll" },
    SharedLib { name: "gdi32", file: "gdi32.dll" },
    SharedLib { name: "advapi32", file: "advapi32.dll" },
    SharedLib { name: "shell32", file: "shell32.dll" },
    SharedLib { name: "ole32", file: "ole32.dll" },
    SharedLib { name: "ws2_32", file: "ws2_32.dll" },
    SharedLib { name: "bcrypt", file: "bcrypt.dll" },
    SharedLib { name: "ntdll", file: "ntdll.dll" },
    SharedLib { name: "vulkan", file: "vulkan-1.dll" },
]

pub const CAPS: HostCaps = HostCaps {
    fpu32: true,
    fpu64: true,
    simd: true,
    mmu: true,
    os: true,
    threads: true,
    datastacks: true,
    net: true,
    fs: true,
    gpu: false,
}

// The signals: the console's control events (SetConsoleCtrlHandler's
// CTRL_C_EVENT 0, CTRL_BREAK_EVENT 1, CTRL_CLOSE_EVENT 2), under the
// numbers of the POSIX signals they stand for, so that a program's
// #[isr(SIGINT)] means on Windows what it means elsewhere
// (docs/windows.md §4.4): SIGINT is Ctrl+C, SIGBREAK Ctrl+Break, SIGTERM
// the console's close (and a shutdown or logoff).
pub const SIGINT: u8 = 2
pub const SIGBREAK: u8 = 21
pub const SIGTERM: u8 = 15

pub const SIGNALS: [SignalVec; 3] = [
    SignalVec { name: "SIGINT", num: SIGINT, catchable: true },
    SignalVec { name: "SIGBREAK", num: SIGBREAK, catchable: true },
    SignalVec { name: "SIGTERM", num: SIGTERM, catchable: true },
]

// The console's control events.
pub const CTRL_C_EVENT: u32 = 0
pub const CTRL_BREAK_EVENT: u32 = 1
pub const CTRL_CLOSE_EVENT: u32 = 2

// GetStdHandle's selectors.
pub const STD_INPUT_HANDLE: i32 = -10
pub const STD_OUTPUT_HANDLE: i32 = -11
pub const STD_ERROR_HANDLE: i32 = -12

// VirtualAlloc's and VirtualFree's kinds, the page protections (winnt.h).
pub const MEM_COMMIT: u32 = 0x1000
pub const MEM_RESERVE: u32 = 0x2000
pub const MEM_DECOMMIT: u32 = 0x4000
pub const MEM_RELEASE: u32 = 0x8000
pub const PAGE_NOACCESS: u32 = 0x01
pub const PAGE_READONLY: u32 = 0x02
pub const PAGE_READWRITE: u32 = 0x04
pub const PAGE_WRITECOPY: u32 = 0x08

// The Win32 errors std.os tells apart (winerror.h, winsock2.h).
pub const ERROR_FILE_NOT_FOUND: i32 = 2
pub const ERROR_PATH_NOT_FOUND: i32 = 3
pub const ERROR_ACCESS_DENIED: i32 = 5
pub const ERROR_INVALID_HANDLE: i32 = 6
pub const ERROR_NOT_ENOUGH_MEMORY: i32 = 8
pub const ERROR_NO_MORE_FILES: i32 = 18
pub const ERROR_FILE_EXISTS: i32 = 80
pub const ERROR_INVALID_PARAMETER: i32 = 87
pub const ERROR_BROKEN_PIPE: i32 = 109
pub const ERROR_DIR_NOT_EMPTY: i32 = 145
pub const ERROR_ALREADY_EXISTS: i32 = 183
pub const ERROR_DIRECTORY: i32 = 267
pub const ERROR_NO_DATA: i32 = 232
pub const ERROR_IO_PENDING: i32 = 997
pub const WSAEINTR: i32 = 10004
pub const WSAEINVAL: i32 = 10022
pub const WSAEMFILE: i32 = 10024
pub const WSAEWOULDBLOCK: i32 = 10035
pub const WSAEINPROGRESS: i32 = 10036
pub const WSAEMSGSIZE: i32 = 10040
pub const WSAEADDRINUSE: i32 = 10048
pub const WSAECONNABORTED: i32 = 10053
pub const WSAECONNRESET: i32 = 10054
pub const WSAESHUTDOWN: i32 = 10058
pub const WSAETIMEDOUT: i32 = 10060
pub const WSAECONNREFUSED: i32 = 10061

pub const ERROR_SUCCESS: Errno = Errno { code: 0 }

// The I/O completion port the executor sleeps in, which os.iocp stores
// here when it makes it, so that a console control handler, which Windows
// runs on a thread of its own, can post the completion that ends the sleep
// (docs/windows.md §4.4; the runtime finds it by this name).
pub static var WAKE_PORT: i64 = 0

// __mote_ctrl, the console control handler, stored by _start when the
// program reads this (os.sys does, for signal.raise: the handler run on a
// thread of its own as Windows runs it, docs/windows.md §4.4); 0 when the
// program handles no signal.
pub static var CTRL_HANDLER: usize = 0
