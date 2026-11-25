// Linux AArch64 system call table (asm-generic/unistd.h) and typed wrappers.
// Regenerable from kernel headers with tools/syscall2mote.

use hal.host.{Errno, Fd, MapFlags, Prot, Syscall, Timespec}

pub const SYS_epoll_create1: u32 = 20
pub const SYS_epoll_ctl: u32 = 21
pub const SYS_epoll_pwait: u32 = 22
pub const SYS_dup3: u32 = 24
pub const SYS_fcntl: u32 = 25
pub const SYS_ioctl: u32 = 29
pub const SYS_mkdirat: u32 = 34
pub const SYS_unlinkat: u32 = 35
pub const SYS_openat: u32 = 56
pub const SYS_close: u32 = 57
pub const SYS_pipe2: u32 = 59
pub const SYS_getdents64: u32 = 61
pub const SYS_lseek: u32 = 62
pub const SYS_read: u32 = 63
pub const SYS_write: u32 = 64
pub const SYS_pread64: u32 = 67
pub const SYS_pwrite64: u32 = 68
pub const SYS_fstat: u32 = 80
pub const SYS_exit: u32 = 93
pub const SYS_exit_group: u32 = 94
pub const SYS_futex: u32 = 98
pub const SYS_nanosleep: u32 = 101
pub const SYS_clock_gettime: u32 = 113
pub const SYS_sched_getaffinity: u32 = 123
pub const SYS_kill: u32 = 129
pub const SYS_tgkill: u32 = 131
pub const SYS_rt_sigaction: u32 = 134
pub const SYS_rt_sigprocmask: u32 = 135
pub const SYS_rt_sigreturn: u32 = 139
pub const SYS_getrusage: u32 = 165
pub const SYS_prctl: u32 = 167
pub const SYS_getpid: u32 = 172
pub const SYS_gettid: u32 = 178
pub const SYS_socket: u32 = 198
pub const SYS_bind: u32 = 200
pub const SYS_listen: u32 = 201
pub const SYS_connect: u32 = 203
pub const SYS_sendto: u32 = 206
pub const SYS_recvfrom: u32 = 207
pub const SYS_setsockopt: u32 = 208
pub const SYS_shutdown: u32 = 210
pub const SYS_munmap: u32 = 215
pub const SYS_execve: u32 = 221
pub const SYS_mmap: u32 = 222
pub const SYS_mprotect: u32 = 226
pub const SYS_accept4: u32 = 242
pub const SYS_wait4: u32 = 260
pub const SYS_getrandom: u32 = 278
pub const SYS_statx: u32 = 291
pub const SYS_io_uring_setup: u32 = 425
pub const SYS_io_uring_enter: u32 = 426
pub const SYS_io_uring_register: u32 = 427
pub const SYS_clone3: u32 = 435

pub const SYSCALLS: [Syscall; 53] = [
    Syscall { name: "epoll_create1", nr: SYS_epoll_create1, args: 1 },
    Syscall { name: "epoll_ctl", nr: SYS_epoll_ctl, args: 4 },
    Syscall { name: "epoll_pwait", nr: SYS_epoll_pwait, args: 6 },
    Syscall { name: "dup3", nr: SYS_dup3, args: 3 },
    Syscall { name: "fcntl", nr: SYS_fcntl, args: 3 },
    Syscall { name: "ioctl", nr: SYS_ioctl, args: 3 },
    Syscall { name: "mkdirat", nr: SYS_mkdirat, args: 3 },
    Syscall { name: "unlinkat", nr: SYS_unlinkat, args: 3 },
    Syscall { name: "openat", nr: SYS_openat, args: 4 },
    Syscall { name: "close", nr: SYS_close, args: 1 },
    Syscall { name: "pipe2", nr: SYS_pipe2, args: 2 },
    Syscall { name: "getdents64", nr: SYS_getdents64, args: 3 },
    Syscall { name: "lseek", nr: SYS_lseek, args: 3 },
    Syscall { name: "read", nr: SYS_read, args: 3 },
    Syscall { name: "write", nr: SYS_write, args: 3 },
    Syscall { name: "pread64", nr: SYS_pread64, args: 4 },
    Syscall { name: "pwrite64", nr: SYS_pwrite64, args: 4 },
    Syscall { name: "fstat", nr: SYS_fstat, args: 2 },
    Syscall { name: "exit", nr: SYS_exit, args: 1 },
    Syscall { name: "exit_group", nr: SYS_exit_group, args: 1 },
    Syscall { name: "futex", nr: SYS_futex, args: 6 },
    Syscall { name: "nanosleep", nr: SYS_nanosleep, args: 2 },
    Syscall { name: "clock_gettime", nr: SYS_clock_gettime, args: 2 },
    Syscall { name: "sched_getaffinity", nr: SYS_sched_getaffinity, args: 3 },
    Syscall { name: "kill", nr: SYS_kill, args: 2 },
    Syscall { name: "tgkill", nr: SYS_tgkill, args: 3 },
    Syscall { name: "rt_sigaction", nr: SYS_rt_sigaction, args: 4 },
    Syscall { name: "rt_sigprocmask", nr: SYS_rt_sigprocmask, args: 4 },
    Syscall { name: "rt_sigreturn", nr: SYS_rt_sigreturn, args: 0 },
    Syscall { name: "getrusage", nr: SYS_getrusage, args: 2 },
    Syscall { name: "prctl", nr: SYS_prctl, args: 5 },
    Syscall { name: "getpid", nr: SYS_getpid, args: 0 },
    Syscall { name: "gettid", nr: SYS_gettid, args: 0 },
    Syscall { name: "socket", nr: SYS_socket, args: 3 },
    Syscall { name: "bind", nr: SYS_bind, args: 3 },
    Syscall { name: "listen", nr: SYS_listen, args: 2 },
    Syscall { name: "connect", nr: SYS_connect, args: 3 },
    Syscall { name: "sendto", nr: SYS_sendto, args: 6 },
    Syscall { name: "recvfrom", nr: SYS_recvfrom, args: 6 },
    Syscall { name: "setsockopt", nr: SYS_setsockopt, args: 5 },
    Syscall { name: "shutdown", nr: SYS_shutdown, args: 2 },
    Syscall { name: "munmap", nr: SYS_munmap, args: 2 },
    Syscall { name: "execve", nr: SYS_execve, args: 3 },
    Syscall { name: "mmap", nr: SYS_mmap, args: 6 },
    Syscall { name: "mprotect", nr: SYS_mprotect, args: 3 },
    Syscall { name: "accept4", nr: SYS_accept4, args: 4 },
    Syscall { name: "wait4", nr: SYS_wait4, args: 4 },
    Syscall { name: "getrandom", nr: SYS_getrandom, args: 3 },
    Syscall { name: "statx", nr: SYS_statx, args: 5 },
    Syscall { name: "io_uring_setup", nr: SYS_io_uring_setup, args: 2 },
    Syscall { name: "io_uring_enter", nr: SYS_io_uring_enter, args: 6 },
    Syscall { name: "io_uring_register", nr: SYS_io_uring_register, args: 4 },
    Syscall { name: "clone3", nr: SYS_clone3, args: 2 },
]

// Typed syscall boundary wrappers. Lowered by the AArch64 host backend to
// `svc #0` with syscall number in x8 and arguments in x0..x5.
#[intrinsic] pub fn sys_read(fd: &Fd, buf: &mut [u8]) -> Result<usize, Errno>
#[intrinsic] pub fn sys_write(fd: &Fd, buf: &[u8]) -> Result<usize, Errno>
#[intrinsic] pub fn sys_openat(dirfd: i32, path: Str, flags: u32, mode: u32) -> Result<Fd, Errno>
#[intrinsic] pub fn sys_close(fd: Fd) -> Result<u32, Errno>
#[intrinsic] pub fn sys_lseek(fd: &Fd, offset: i64, whence: i32) -> Result<i64, Errno>
#[intrinsic] pub fn sys_pread64(fd: &Fd, buf: &mut [u8], offset: i64) -> Result<usize, Errno>
#[intrinsic] pub fn sys_pwrite64(fd: &Fd, buf: &[u8], offset: i64) -> Result<usize, Errno>
#[intrinsic] pub fn sys_mmap(addr: usize, len: usize, prot: Prot, flags: MapFlags, fd: i32, offset: i64) -> Result<usize, Errno>
#[intrinsic] pub fn sys_munmap(addr: usize, len: usize) -> Result<u32, Errno>
#[intrinsic] pub fn sys_mprotect(addr: usize, len: usize, prot: Prot) -> Result<u32, Errno>
#[intrinsic] pub fn sys_socket(domain: i32, kind: i32, proto: i32) -> Result<Fd, Errno>
#[intrinsic] pub fn sys_listen(fd: &Fd, backlog: i32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_shutdown(fd: &Fd, how: i32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_getpid() -> i32
#[intrinsic] pub fn sys_gettid() -> i32
#[intrinsic] pub fn sys_kill(pid: i32, sig: u8) -> Result<u32, Errno>
#[intrinsic] pub fn sys_getrandom(buf: &mut [u8], flags: u32) -> Result<usize, Errno>
#[intrinsic] pub fn sys_exit(code: i32)
#[intrinsic] pub fn sys_exit_group(code: i32)

// struct epoll_event on AArch64 (not packed, as on x86-64): the events
// mask, then the 8 bytes of data the kernel gives back.
pub struct EpollEvent c {
    pub events: u32,
    pub data: u64,
}

// struct rusage's first two fields, user and system time (seconds,
// microseconds), then fourteen longs: 144 bytes, as getrusage writes.
pub struct Rusage c {
    pub utime_sec: i64,
    pub utime_usec: i64,
    pub stime_sec: i64,
    pub stime_usec: i64,
    pub rest: [i64; 14],
}

#[intrinsic] pub fn sys_clock_gettime(clock: i32, ts: &mut Timespec) -> Result<u32, Errno>
#[intrinsic] pub fn sys_nanosleep(req: &Timespec, rem: usize) -> Result<u32, Errno>
#[intrinsic] pub fn sys_getrusage(who: i32, usage: &mut Rusage) -> Result<u32, Errno>
#[intrinsic] pub fn sys_epoll_create1(flags: i32) -> Result<Fd, Errno>
#[intrinsic] pub fn sys_epoll_ctl(ep: &Fd, op: i32, fd: i32, ev: &EpollEvent) -> Result<u32, Errno>
// events: where the ready ones go (address and count); timeout in ms, -1
// none; sigmask: 0, with its size 8.
#[intrinsic] pub fn sys_epoll_pwait(ep: &Fd, events: &mut [EpollEvent], timeout: i32, sigmask: usize, size: usize) -> Result<u32, Errno>
