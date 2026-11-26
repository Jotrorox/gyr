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
pub const SYS_fsync: u32 = 82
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
pub const SYS_getsockname: u32 = 204
pub const SYS_sendto: u32 = 206
pub const SYS_recvfrom: u32 = 207
pub const SYS_setsockopt: u32 = 208
pub const SYS_getsockopt: u32 = 209
pub const SYS_shutdown: u32 = 210
pub const SYS_munmap: u32 = 215
pub const SYS_clone: u32 = 220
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

pub const SYSCALLS: [Syscall; 57] = [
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
    Syscall { name: "fsync", nr: SYS_fsync, args: 1 },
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
    Syscall { name: "getsockname", nr: SYS_getsockname, args: 3 },
    Syscall { name: "sendto", nr: SYS_sendto, args: 6 },
    Syscall { name: "recvfrom", nr: SYS_recvfrom, args: 6 },
    Syscall { name: "setsockopt", nr: SYS_setsockopt, args: 5 },
    Syscall { name: "getsockopt", nr: SYS_getsockopt, args: 5 },
    Syscall { name: "shutdown", nr: SYS_shutdown, args: 2 },
    Syscall { name: "munmap", nr: SYS_munmap, args: 2 },
    Syscall { name: "clone", nr: SYS_clone, args: 5 },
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

// open(2)'s O_DIRECTORY, the one flag std.os uses whose value differs
// between the Linux architectures (asm-generic/fcntl.h's on AArch64; os.sys takes it from here).
pub const LINUX_O_DIRECTORY: i32 = 0x4000

// Typed syscall boundary wrappers. Lowered by the AArch64 host backend to
// `svc #0` with syscall number in x8 and arguments in x0..x5.
#[intrinsic] pub fn sys_read(fd: &Fd, buf: &mut [u8]) -> Result<usize, Errno>
#[intrinsic] pub fn sys_write(fd: &Fd, buf: &[u8]) -> Result<usize, Errno>
// path: the first byte of a NUL-terminated path (std.os's CPath: a Str has
// no NUL, docs/host.md §9).
#[intrinsic] pub fn sys_openat(dirfd: i32, path: &u8, flags: i32, mode: u32) -> Result<Fd, Errno>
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

// make and read one (std.os's epoll; x86-64's is packed, docs/os.md §3.2)
pub fn epoll_event(events: u32, data: u64) -> EpollEvent {
    EpollEvent { events: events, data: data }
}

pub fn epoll_data(e: &EpollEvent) -> u64 {
    e.data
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
// io_uring (docs/os.md §3.4): params, a struct io_uring_params (120 bytes:
// sq_entries, cq_entries, flags, …, the SQ ring's offsets at 40, the CQ
// ring's at 80); enter's sig a sigset_t's address or 0, its size the last.
#[intrinsic] pub fn sys_io_uring_setup(entries: u32, params: &mut [u8; 120]) -> Result<Fd, Errno>
#[intrinsic] pub fn sys_io_uring_enter(ring: &Fd, to_submit: u32, min_complete: u32, flags: u32, sig: usize, size: usize) -> Result<u32, Errno>

// std.os's files, sockets, processes and signals (docs/os.md §2): the
// rest of what os.sys's Linux file calls. A path is the first byte of a
// NUL-terminated copy; a struct sockaddr_in is its 16 bytes; an address
// the kernel may write to or read from that is not always there (accept's,
// sendto's) crosses as a number (hal.host.addr_of, 0 for none).
#[intrinsic] pub fn sys_fsync(fd: &Fd) -> Result<u32, Errno>
#[intrinsic] pub fn sys_unlinkat(dirfd: i32, path: &u8, flags: i32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_mkdirat(dirfd: i32, path: &u8, mode: u32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_fcntl(fd: &Fd, cmd: i32, arg: i64) -> Result<u32, Errno>
#[intrinsic] pub fn sys_pipe2(fds: &mut [i32; 2], flags: i32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_dup3(old: i32, new: i32, flags: i32) -> Result<u32, Errno>
// st: a struct stat (128 bytes on AArch64; st_mode at 16, st_size at 48).
#[intrinsic] pub fn sys_fstat(fd: &Fd, st: &mut [u8; 144]) -> Result<u32, Errno>
// buf: where the struct linux_dirent64 records go.
#[intrinsic] pub fn sys_getdents64(fd: &Fd, buf: &mut [u8]) -> Result<usize, Errno>
#[intrinsic] pub fn sys_bind(fd: &Fd, addr: &[u8]) -> Result<u32, Errno>
#[intrinsic] pub fn sys_connect(fd: &Fd, addr: &[u8]) -> Result<u32, Errno>
#[intrinsic] pub fn sys_accept4(fd: &Fd, addr: usize, addrlen: usize, flags: i32) -> Result<Fd, Errno>
#[intrinsic] pub fn sys_getsockname(fd: &Fd, addr: &mut [u8; 16], addrlen: &mut u32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_getsockopt(fd: &Fd, level: i32, name: i32, val: &mut i32, len: &mut u32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_setsockopt(fd: &Fd, level: i32, name: i32, val: &i32, len: u32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_sendto(fd: &Fd, buf: &[u8], flags: i32, addr: usize, addrlen: u32) -> Result<usize, Errno>
#[intrinsic] pub fn sys_recvfrom(fd: &Fd, buf: &mut [u8], flags: i32, addr: usize, addrlen: usize) -> Result<usize, Errno>
// clone(flags, stack, parent_tid, tls, child_tid), AArch64's order: with
// SIGCHLD alone and no stack, a fork; 0 in the child.
#[intrinsic] pub fn sys_clone(flags: u64, stack: usize, ptid: usize, tls: usize, ctid: usize) -> Result<i32, Errno>
#[intrinsic] pub fn sys_execve(path: &u8, argv: usize, envp: usize) -> Result<u32, Errno>
#[intrinsic] pub fn sys_wait4(pid: i32, status: &mut i32, options: i32, rusage: usize) -> Result<i32, Errno>
// how: SIG_BLOCK 0, SIG_UNBLOCK 1, SIG_SETMASK 2; set, old: a sigset_t of
// 8 bytes (its size the last argument).
#[intrinsic] pub fn sys_rt_sigprocmask(how: i32, set: &u64, old: &mut u64, size: usize) -> Result<u32, Errno>
// std.thread (docs/threads.md §6): uaddr a 32-bit word's address, op
// FUTEX_WAIT_PRIVATE (128) or FUTEX_WAKE_PRIVATE (129), val what it must
// hold to wait, or how many to wake; timeout a struct timespec's address
// (0: none).
#[intrinsic] pub fn sys_futex(uaddr: usize, op: i32, val: u32, timeout: usize, uaddr2: usize, val3: u32) -> Result<i32, Errno>
// the CPUs pid (0: this thread) may run on, a bit each, into mask's size bytes
#[intrinsic] pub fn sys_sched_getaffinity(pid: i32, size: usize, mask: &mut [u64; 16]) -> Result<i32, Errno>
// hal.linux (docs/hal_linux.md §2): ioctl(fd, request, arg), arg the
// address of the struct the request names (hal.host.addr_of: a number,
// which the kernel reads or writes through), or an integer for a request
// that takes one (I2C_SLAVE's address).
#[intrinsic] pub fn sys_ioctl(fd: &Fd, req: u64, arg: usize) -> Result<i32, Errno>
