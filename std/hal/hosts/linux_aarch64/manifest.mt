// Linux AArch64 host manifest (AAPCS64, ELF64, direct kernel syscall boundary).
// Syscall numbers follow the Linux kernel's asm-generic/unistd.h ABI and live in
// syscalls.mt alongside this file (regenerable via tools/syscall2mote).

use hal.host.{AbiKind, BoundaryKind, CpuFeatures, Errno, Host, HostArch, HostCaps, HostOs, ImageKind, LinkMode, GpuEngine, MapFlags, SharedLib, SignalVec, ThreadModel, WakeKind}

pub const HOST: Host = Host {
    name: "linux-aarch64",
    arch: HostArch.AArch64,
    os: HostOs.Linux,
    abi: AbiKind.Aapcs64,
    image: ImageKind.Elf64,
    link_modes: [LinkMode.Static, LinkMode.Dynamic],
    boundary: BoundaryKind.Syscall,
    boundary_lib: "",
    loader: "/lib/ld-linux-aarch64.so.1",
    page_size: 4096,
    // The smallest AArch64 Linux kernel configuration in wide use (4 KiB
    // pages, three levels: 512 GiB a process): the data stacks' reservations
    // must fit in half of it (docs/host.md §13.1).
    va_bits: 39,
    data_stack: 256 * 1024 * 1024,
    reserved_reg: "",
    tls_reg: "tpidr_el0",
    wake: [WakeKind.IoUring, WakeKind.Epoll],
    thread_model: ThreadModel.Clone3,
    cpu: CpuFeatures {
        neon: true,
        crc32: true,
        aes: true,
        sha2: true,
        atomics: true,
        sve: false,
        sse42: false,
        avx2: false,
        avx512: false,
    },
}

// The shared libraries [c] shared names by a short name (docs/host.md
// §19.1): their sonames, as glibc installs them; musl's loader takes the
// same names for its one libc.
pub const LIBS: [SharedLib; 8] = [
    SharedLib { name: "c", file: "libc.so.6" },
    SharedLib { name: "m", file: "libm.so.6" },
    SharedLib { name: "dl", file: "libdl.so.2" },
    SharedLib { name: "pthread", file: "libpthread.so.0" },
    SharedLib { name: "rt", file: "librt.so.1" },
    SharedLib { name: "z", file: "libz.so.1" },
    SharedLib { name: "vulkan", file: "libvulkan.so.1" },
    SharedLib { name: "SDL3", file: "libSDL3.so.0" },
]

// The GPU engines (docs/shader.md §11.1): Vulkan, through the system's
// loader and the driver it finds.
pub const GPU: [GpuEngine; 1] = [
    GpuEngine { name: "spirv", backend: "gpu.vulkan", libs: "vulkan" },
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
    gpu: true,
}

// Linux AArch64 signal numbers (asm-generic/signal.h).
pub const SIGINT: u8 = 2
pub const SIGPIPE: u8 = 13
pub const SIGALRM: u8 = 14
pub const SIGTERM: u8 = 15
pub const SIGSEGV: u8 = 11
pub const SIGCHLD: u8 = 17
pub const SIGPROF: u8 = 27

pub const SIGNALS: [SignalVec; 7] = [
    SignalVec { name: "SIGINT", num: SIGINT, catchable: true },
    SignalVec { name: "SIGSEGV", num: SIGSEGV, catchable: true },
    SignalVec { name: "SIGPIPE", num: SIGPIPE, catchable: true },
    SignalVec { name: "SIGALRM", num: SIGALRM, catchable: true },
    SignalVec { name: "SIGTERM", num: SIGTERM, catchable: true },
    SignalVec { name: "SIGCHLD", num: SIGCHLD, catchable: true },
    SignalVec { name: "SIGPROF", num: SIGPROF, catchable: true },
]

// Linux asm-generic mmap flags.
pub const MAP_SHARED: MapFlags = MapFlags { bits: 0x01 }
pub const MAP_PRIVATE: MapFlags = MapFlags { bits: 0x02 }
pub const MAP_FIXED: MapFlags = MapFlags { bits: 0x10 }
pub const MAP_ANON: MapFlags = MapFlags { bits: 0x20 }

// Common Linux errno values (asm-generic/errno-base.h, errno.h).
pub const EPERM: Errno = Errno { code: 1 }
pub const ENOENT: Errno = Errno { code: 2 }
pub const ESRCH: Errno = Errno { code: 3 }
pub const EINTR: Errno = Errno { code: 4 }
pub const EIO: Errno = Errno { code: 5 }
pub const EBADF: Errno = Errno { code: 9 }
pub const ECHILD: Errno = Errno { code: 10 }
pub const EAGAIN: Errno = Errno { code: 11 }
pub const ENOMEM: Errno = Errno { code: 12 }
pub const EACCES: Errno = Errno { code: 13 }
pub const EFAULT: Errno = Errno { code: 14 }
pub const EBUSY: Errno = Errno { code: 16 }
pub const EEXIST: Errno = Errno { code: 17 }
pub const ENOTDIR: Errno = Errno { code: 20 }
pub const EISDIR: Errno = Errno { code: 21 }
pub const EINVAL: Errno = Errno { code: 22 }
pub const EMFILE: Errno = Errno { code: 24 }
pub const ENOSPC: Errno = Errno { code: 28 }
pub const ESPIPE: Errno = Errno { code: 29 }
pub const EPIPE: Errno = Errno { code: 32 }
pub const ERANGE: Errno = Errno { code: 34 }
pub const ENOSYS: Errno = Errno { code: 38 }
pub const EADDRINUSE: Errno = Errno { code: 98 }
pub const ECONNRESET: Errno = Errno { code: 104 }
pub const ETIMEDOUT: Errno = Errno { code: 110 }
pub const ECONNREFUSED: Errno = Errno { code: 111 }
