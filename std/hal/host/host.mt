// The facts a host manifest states, as types. A host manifest is the module
// hal.hosts.NAME: it declares HOST, SIGNALS, CAPS, and either SYSCALLS (for a
// direct syscall boundary) or IMPORTS (for a dynamic library boundary), plus
// typed boundary wrappers over Fd. The compiler reads these constants after
// comptime has evaluated them, so a new host OS or architecture is a new
// manifest. The rules are in docs/host.md.

// The host CPU instruction set architecture (64-bit).
pub enum HostArch { AArch64, X86_64 }

// The host operating system family.
pub enum HostOs { Linux, MacOS, Windows }

// The C and platform calling convention ABI.
pub enum AbiKind { Aapcs64, Aapcs64Darwin, SysV64, Win64 }

// The native executable / image container format.
pub enum ImageKind { Elf64, MachO64, Pe64 }

// Supported binary linking modes.
pub enum LinkMode { Static, Dynamic }

// How Mote programs cross the OS kernel boundary: directly via trap
// instructions (Linux syscalls) or via imported system library stubs
// (macOS libSystem, Windows kernel32/ntdll).
pub enum BoundaryKind { Syscall, Import }

// Native asynchronous I/O and readiness wakeup mechanisms.
pub enum WakeKind { IoUring, Epoll, Kqueue, Iocp }

// Native OS thread creation and TLS model.
pub enum ThreadModel { Clone3, Pthread, CreateThread }

// Baseline CPU ISA features guaranteed by the host target.
pub struct CpuFeatures {
    pub neon: bool,
    pub crc32: bool,
    pub aes: bool,
    pub sha2: bool,
    pub atomics: bool,
    pub sve: bool,
    pub sse42: bool,
    pub avx2: bool,
    pub avx512: bool,
}

// The top-level host description, declared as `pub const HOST: Host`.
pub struct Host {
    pub name: Str,              // canonical CLI name, e.g. "linux-aarch64"
    pub arch: HostArch,
    pub os: HostOs,
    pub abi: AbiKind,
    pub image: ImageKind,
    pub link_modes: [LinkMode], // supported link modes; first is the default
    pub boundary: BoundaryKind,
    pub boundary_lib: Str,      // dynamic library path for Import boundary, else ""
    pub loader: Str,            // the dynamic loader a dynamic image names (PT_INTERP, LC_LOAD_DYLINKER), else ""
    pub page_size: u32,         // virtual memory page size in bytes (4096 or 16384)
    pub va_bits: u8,            // default user virtual address width (overridable at runtime)
    pub data_stack: u64,        // default virtual reservation for a data stack (e.g. 256 MiB)
    pub reserved_reg: Str,      // ABI-reserved platform register (e.g. "x18" on Darwin), else ""
    pub tls_reg: Str,           // thread-pointer register ("tpidr_el0", "tpidrro_el0", "fs", "gs")
    pub wake: [WakeKind],       // available readiness mechanisms; first is preferred
    pub thread_model: ThreadModel,
    pub cpu: CpuFeatures,
}

// A direct kernel system call entry, listed in `pub const SYSCALLS`.
pub struct Syscall {
    pub name: Str,
    pub nr: u32,
    pub args: u8,
}

// A system library import entry, listed in `pub const IMPORTS`.
pub struct Import {
    pub name: Str,
    pub lib: Str,
    pub symbol: Str,
    pub args: u8,
}

// A variadic C function among the imports, listed in `pub const
// VARIADIC`: its IMPORTS entry's name and how many of its arguments come
// before the "...". Darwin's AAPCS64 passes the rest on the stack, so
// open's mode, fcntl's and ioctl's third argument go there
// (docs/host.md §9).
pub struct Variadic {
    pub name: Str,
    pub fixed: u8,
}

// A shared library by the short name `[c] shared` of mote.toml gives it,
// listed in `pub const LIBS`: the file the image's DT_NEEDED or
// LC_LOAD_DYLIB names, which the loader finds. The entry named "c" is the C
// library, which every image that imports needs (docs/host.md §19.1).
pub struct SharedLib {
    pub name: Str,
    pub file: Str,
}

// A GPU engine the host offers its shaders, listed in `pub const GPU`, the
// first the host's default (docs/shader.md §11.1): the engine
// (hal.engines.NAME), the std.gpu backend module its runtime calls
// (`gpu.backend` names it), and the LIBS short names that backend's
// imports need, separated by spaces, which the image loads when the
// program keeps one of them (docs/gpu.md §10.1).
pub struct GpuEngine {
    pub name: Str,
    pub backend: Str,
    pub libs: Str,
}

// A POSIX/OS signal vector, listed in `pub const SIGNALS`.
pub struct SignalVec {
    pub name: Str,
    pub num: u8,
    pub catchable: bool,
}

// The capability set of a host target, declared as `pub const CAPS: HostCaps`.
// Packages with `tier = 3` or `requires = ["mmu", "os", "threads", "fpu64", ...]`
// are checked against these fields (docs/host.md, docs/deps.md).
pub struct HostCaps {
    pub fpu32: bool,
    pub fpu64: bool,
    pub simd: bool,
    pub mmu: bool,
    pub os: bool,
    pub threads: bool,
    pub datastacks: bool,
    pub net: bool,
    pub fs: bool,
    pub gpu: bool,
}

// ---- typed OS boundary primitives ----------------------------------------------

// An owned OS file descriptor. Affine so a descriptor cannot be silently
// dropped without closing it or explicitly transferring its raw number.
pub affine struct Fd {
    pub raw: i32,
}

pub fn fd_from_raw(raw: i32) -> Fd {
    return Fd { raw: raw }
}

pub fn fd_raw(fd: &Fd) -> i32 {
    return fd.raw
}

pub fn fd_into_raw(fd: Fd) -> i32 {
    let Fd { raw } = fd
    return raw
}

pub const STDIN_RAW: i32 = 0
pub const STDOUT_RAW: i32 = 1
pub const STDERR_RAW: i32 = 2

// A struct timespec: seconds and nanoseconds, as clock_gettime and
// nanosleep take them on both AArch64 hosts.
pub struct Timespec c {
    pub sec: i64,
    pub nsec: i64,
}

// ---- the process (docs/host.md §9.1) --------------------------------------------

// The process ends with status, from any depth: as when main returns (a
// `mote run --statics` image writes its statics first), then exit_group on
// Linux and _exit on macOS. std.os's process.exit and the executor's end
// (docs/exec.md §16) are this.
#[intrinsic] pub fn exit(status: i32) -> never

// The program ends with status: in main's program the process, as exit;
// in a thread program (docs/threads.md §2) its thread alone, the others
// running on. The executor's end on a host (docs/exec.md §16) is this.
#[intrinsic] pub fn end(status: i32) -> never

// Loads from the process's own memory at an address the OS gave it (argv,
// envp), or within a slice addr gave (std.str's eq on a host, at any
// alignment): a byte, a word. Nothing can be stored through them. mem_u32
// is one 32-bit load (an io_uring ring's index the kernel moves, docs/os.md
// §3.4, at a multiple of 4; std.str's eq, at any alignment).
#[intrinsic] pub fn mem_u8(addr: usize) -> u8
#[intrinsic] pub fn mem_u32(addr: usize) -> u32
#[intrinsic] pub fn mem_word(addr: usize) -> usize

// Whether the program's wake source is io_uring (docs/os.md §3.4): the
// host manifest's first wake kind, or [target] wake / --wake. A constant:
// `if wake_ring() { … } else { … }` lowers only the branch the program
// takes, as exec.event.exec_full() does.
#[intrinsic] pub fn wake_ring() -> bool

// Whether `mote prof --gpu` built the program (docs/gpu.md §7): a constant,
// as wake_ring is. std.gpu then writes each frame's timestamps on stderr.
#[intrinsic] pub fn prof_gpu() -> bool

// The address of b's first byte, as the OS takes it in an array of
// pointers (posix_spawn's argv): a number, through which nothing can be
// reached. b must not be empty.
#[intrinsic] pub fn addr(b: &[u8]) -> usize

// The address of what r refers to (an array of such addresses, for the
// OS): a number too.
#[intrinsic] pub fn addr_of<T>(r: &T) -> usize

// T's bytes in its layout: a constant (std.gpu copies a value of T into a
// mapped buffer, docs/gpu.md §5.3). T has a fixed size.
#[intrinsic] pub fn size_of<T>() -> usize

// len bytes the OS mapped at addr (os.mmap's maps, docs/os.md §9), as a
// slice: a cast and a slice, no built-in. The slice is rooted at what
// owner points to, interior (docs/roots.md §5): the handle that owns the
// mapping, whose move (its unmap) ends the slice, and which it cannot
// outlive. view_mut's is writable: a copy-on-write map's.
#[intrinsic] pub fn view<T>(owner: &T, addr: usize, len: usize) -> &mapped [u8]
#[intrinsic] pub fn view_mut<T>(owner: &mut T, addr: usize, len: usize) -> &mut mapped [u8]

// view's typed form: count values of E at addr (E has a fixed size: a gpu
// struct, a number, a simd), rooted the same way. std.gpu's buffers as
// slices (docs/gpu.md §11), both type arguments written: view_as<E, T>.
#[intrinsic] pub fn view_as<E, T>(owner: &T, addr: usize, count: usize) -> &mapped [E]
#[intrinsic] pub fn view_mut_as<E, T>(owner: &mut T, addr: usize, count: usize) -> &mut mapped [E]

// The signals the program handles (an #[isr(SIG)] fn bound, docs/host.md
// §16), bit n - 1 for signal n: _start stores them here only when the
// program reads this static (os.wake does), as it does ARGS.
pub static var HANDLED: u64 = 0

// argc, argv and envp as the OS gave them: _start stores them here only
// when the program reads this static (std.os.env does), so a program
// that does not has no such code (docs/host.md §10.1).
pub static var ARGS: [usize; 3] = [0; 3]

// A typed OS error code (positive errno number).
pub struct Errno {
    pub code: i32,
}

// Virtual memory protection flags for mmap / mprotect.
pub struct Prot {
    pub bits: u32,
}

pub const PROT_NONE: Prot = Prot { bits: 0 }
pub const PROT_READ: Prot = Prot { bits: 1 }
pub const PROT_WRITE: Prot = Prot { bits: 2 }
pub const PROT_EXEC: Prot = Prot { bits: 4 }

// Virtual memory mapping flags for mmap.
pub struct MapFlags {
    pub bits: u32,
}
