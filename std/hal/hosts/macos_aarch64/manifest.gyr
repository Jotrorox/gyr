// macOS AArch64 (Apple Silicon) host manifest.
// Darwin AAPCS64 reserves x18 as the platform register, uses 16 KB virtual
// memory pages, requires dynamic Mach-O binaries linked against
// /usr/lib/libSystem.B.dylib (direct kernel syscalls are not an ABI), and
// wakes asynchronous I/O through kqueue.

use hal.host.{AbiKind, BoundaryKind, CpuFeatures, Errno, Host, HostArch, HostCaps, HostOs, ImageKind, LinkMode, GpuEngine, MapFlags, SharedLib, SignalVec, ThreadModel, WakeKind}

pub const HOST: Host = Host {
    name: "macos-aarch64",
    arch: HostArch.AArch64,
    os: HostOs.MacOS,
    abi: AbiKind.Aapcs64Darwin,
    image: ImageKind.MachO64,
    link_modes: [LinkMode.Dynamic],
    boundary: BoundaryKind.Import,
    boundary_lib: "/usr/lib/libSystem.B.dylib",
    loader: "/usr/lib/dyld",
    page_size: 16384,
    va_bits: 47,
    data_stack: 256 * 1024 * 1024,
    reserved_reg: "x18",
    tls_reg: "tpidrro_el0",
    wake: [WakeKind.Kqueue],
    thread_model: ThreadModel.Pthread,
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
// §19.1): libSystem holds the C library, libm, libdl and the threads; a
// library outside the system's is named by its path.
// vulkan and SDL3 are Homebrew's on Apple silicon (its prefix is
// /opt/homebrew; the Vulkan loader finds MoltenVK through the ICD file
// Homebrew installs beside it, docs/gpu.md §5.1). A loader elsewhere (the
// LunarG SDK's /usr/local/lib) is named by its file in [c] shared. objc,
// Metal, QuartzCore and Foundation are the system's (in the dyld shared
// cache, by their install names): the Metal backend's (docs/gpu.md §10).
pub const LIBS: [SharedLib; 11] = [
    SharedLib { name: "c", file: "/usr/lib/libSystem.B.dylib" },
    SharedLib { name: "m", file: "/usr/lib/libSystem.B.dylib" },
    SharedLib { name: "dl", file: "/usr/lib/libSystem.B.dylib" },
    SharedLib { name: "pthread", file: "/usr/lib/libSystem.B.dylib" },
    SharedLib { name: "z", file: "/usr/lib/libz.1.dylib" },
    SharedLib { name: "vulkan", file: "/opt/homebrew/lib/libvulkan.1.dylib" },
    SharedLib { name: "SDL3", file: "/opt/homebrew/lib/libSDL3.0.dylib" },
    SharedLib { name: "objc", file: "/usr/lib/libobjc.A.dylib" },
    SharedLib { name: "Metal", file: "/System/Library/Frameworks/Metal.framework/Versions/A/Metal" },
    SharedLib { name: "QuartzCore", file: "/System/Library/Frameworks/QuartzCore.framework/Versions/A/QuartzCore" },
    SharedLib { name: "Foundation", file: "/System/Library/Frameworks/Foundation.framework/Versions/C/Foundation" },
]

// The GPU engines (docs/shader.md §11.1), the first the default: Metal,
// which every Mac has (Metal Shading Language source, compiled by the OS
// at load), then Vulkan through Homebrew's loader and MoltenVK, chosen by
// [shader] engine = "spirv".
pub const GPU: [GpuEngine; 2] = [
    GpuEngine { name: "msl", backend: "gpu.metal", libs: "objc Metal QuartzCore Foundation" },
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

// Darwin signal numbers (sys/signal.h).
pub const SIGINT: u8 = 2
pub const SIGSEGV: u8 = 11
pub const SIGPIPE: u8 = 13
pub const SIGALRM: u8 = 14
pub const SIGTERM: u8 = 15
pub const SIGCHLD: u8 = 20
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

// Darwin mmap flags (sys/mman.h).
pub const MAP_SHARED: MapFlags = MapFlags { bits: 0x0001 }
pub const MAP_PRIVATE: MapFlags = MapFlags { bits: 0x0002 }
pub const MAP_FIXED: MapFlags = MapFlags { bits: 0x0010 }
pub const MAP_ANON: MapFlags = MapFlags { bits: 0x1000 }

// Common Darwin errno values (sys/errno.h).
pub const EPERM: Errno = Errno { code: 1 }
pub const ENOENT: Errno = Errno { code: 2 }
pub const ESRCH: Errno = Errno { code: 3 }
pub const EINTR: Errno = Errno { code: 4 }
pub const EIO: Errno = Errno { code: 5 }
pub const EBADF: Errno = Errno { code: 9 }
pub const ECHILD: Errno = Errno { code: 10 }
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
pub const EAGAIN: Errno = Errno { code: 35 }
pub const EADDRINUSE: Errno = Errno { code: 48 }
pub const ECONNRESET: Errno = Errno { code: 54 }
pub const ETIMEDOUT: Errno = Errno { code: 60 }
pub const ECONNREFUSED: Errno = Errno { code: 61 }
pub const ENOSYS: Errno = Errno { code: 78 }
