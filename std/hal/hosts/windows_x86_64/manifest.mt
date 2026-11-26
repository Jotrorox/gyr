// Windows x86-64 host manifest.
// Win64 uses the Microsoft x64 calling convention (RCX, RDX, R8, R9 + 32-byte
// shadow space), 4 KiB virtual memory pages, dynamic PE32+ binaries importing
// from kernel32.dll / ntdll.dll / ws2_32.dll, GS-relative Thread Environment
// Block (TEB) TLS, CreateThread, and I/O Completion Ports (IOCP).

use hal.host.{AbiKind, BoundaryKind, CpuFeatures, Errno, Host, HostArch, HostCaps, HostOs, ImageKind, LinkMode, MapFlags, SignalVec, ThreadModel, WakeKind}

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
        crc32: false,
        aes: false,
        sha2: false,
        atomics: false,
        sve: false,
        sse42: true,
        avx2: true,
        avx512: false,
    },
}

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
    gpu: true,
}

// Windows console control event equivalents (SetConsoleCtrlHandler) and
// structured exception mapping.
pub const CTRL_C_EVENT: u8 = 0
pub const CTRL_BREAK_EVENT: u8 = 1
pub const CTRL_CLOSE_EVENT: u8 = 2

pub const SIGINT: u8 = CTRL_C_EVENT
pub const SIGTERM: u8 = CTRL_CLOSE_EVENT
pub const SIGSEGV: u8 = 11

pub const SIGNALS: [SignalVec; 3] = [
    SignalVec { name: "SIGINT", num: SIGINT, catchable: true },
    SignalVec { name: "SIGTERM", num: SIGTERM, catchable: true },
    SignalVec { name: "SIGSEGV", num: SIGSEGV, catchable: true },
]

// Standard Win32 handle selector constants (GetStdHandle).
pub const STD_INPUT_HANDLE: i32 = -10
pub const STD_OUTPUT_HANDLE: i32 = -11
pub const STD_ERROR_HANDLE: i32 = -12

// VirtualAlloc allocation type flags (winnt.h).
pub const MEM_COMMIT: MapFlags = MapFlags { bits: 0x00001000 }
pub const MEM_RESERVE: MapFlags = MapFlags { bits: 0x00002000 }
pub const MEM_DECOMMIT: MapFlags = MapFlags { bits: 0x00004000 }
pub const MEM_RELEASE: MapFlags = MapFlags { bits: 0x00008000 }

// VirtualAlloc / VirtualProtect page protection constants (winnt.h).
pub const PAGE_NOACCESS: u32 = 0x01
pub const PAGE_READONLY: u32 = 0x02
pub const PAGE_READWRITE: u32 = 0x04
pub const PAGE_EXECUTE_READ: u32 = 0x20
pub const PAGE_EXECUTE_READWRITE: u32 = 0x40

// Common Win32 error codes (winerror.h).
pub const ERROR_SUCCESS: Errno = Errno { code: 0 }
pub const ERROR_INVALID_FUNCTION: Errno = Errno { code: 1 }
pub const ERROR_FILE_NOT_FOUND: Errno = Errno { code: 2 }
pub const ERROR_PATH_NOT_FOUND: Errno = Errno { code: 3 }
pub const ERROR_TOO_MANY_OPEN_FILES: Errno = Errno { code: 4 }
pub const ERROR_ACCESS_DENIED: Errno = Errno { code: 5 }
pub const ERROR_INVALID_HANDLE: Errno = Errno { code: 6 }
pub const ERROR_NOT_ENOUGH_MEMORY: Errno = Errno { code: 8 }
pub const ERROR_OUTOFMEMORY: Errno = Errno { code: 14 }
pub const ERROR_SHARING_VIOLATION: Errno = Errno { code: 32 }
pub const ERROR_FILE_EXISTS: Errno = Errno { code: 80 }
pub const ERROR_INVALID_PARAMETER: Errno = Errno { code: 87 }
pub const ERROR_BROKEN_PIPE: Errno = Errno { code: 109 }
pub const ERROR_DISK_FULL: Errno = Errno { code: 112 }
pub const ERROR_CALL_NOT_IMPLEMENTED: Errno = Errno { code: 120 }
pub const ERROR_ALREADY_EXISTS: Errno = Errno { code: 183 }
pub const ERROR_NO_MORE_FILES: Errno = Errno { code: 18 }
pub const ERROR_IO_PENDING: Errno = Errno { code: 997 }
pub const WAIT_TIMEOUT: Errno = Errno { code: 258 }
