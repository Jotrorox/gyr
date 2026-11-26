// macOS AArch64 libSystem import table and typed wrappers.
// On Darwin, user binaries cross into the OS through dynamic symbols in
// /usr/lib/libSystem.B.dylib rather than direct svc instructions.

use hal.host.{Errno, Fd, Import, MapFlags, Prot, Timespec, Variadic}

pub const LIBSYSTEM: Str = "/usr/lib/libSystem.B.dylib"

pub const IMPORTS: [Import; 63] = [
    Import { name: "read", lib: LIBSYSTEM, symbol: "_read", args: 3 },
    Import { name: "write", lib: LIBSYSTEM, symbol: "_write", args: 3 },
    Import { name: "open", lib: LIBSYSTEM, symbol: "_open", args: 3 },
    Import { name: "close", lib: LIBSYSTEM, symbol: "_close", args: 1 },
    Import { name: "lseek", lib: LIBSYSTEM, symbol: "_lseek", args: 3 },
    Import { name: "pread", lib: LIBSYSTEM, symbol: "_pread", args: 4 },
    Import { name: "pwrite", lib: LIBSYSTEM, symbol: "_pwrite", args: 4 },
    Import { name: "fstat", lib: LIBSYSTEM, symbol: "_fstat", args: 2 },
    Import { name: "opendir", lib: LIBSYSTEM, symbol: "_opendir", args: 1 },
    Import { name: "readdir", lib: LIBSYSTEM, symbol: "_readdir", args: 1 },
    Import { name: "closedir", lib: LIBSYSTEM, symbol: "_closedir", args: 1 },
    Import { name: "fdopendir", lib: LIBSYSTEM, symbol: "_fdopendir", args: 1 },
    Import { name: "mmap", lib: LIBSYSTEM, symbol: "_mmap", args: 6 },
    Import { name: "munmap", lib: LIBSYSTEM, symbol: "_munmap", args: 2 },
    Import { name: "mprotect", lib: LIBSYSTEM, symbol: "_mprotect", args: 3 },
    Import { name: "socket", lib: LIBSYSTEM, symbol: "_socket", args: 3 },
    Import { name: "bind", lib: LIBSYSTEM, symbol: "_bind", args: 3 },
    Import { name: "listen", lib: LIBSYSTEM, symbol: "_listen", args: 2 },
    Import { name: "accept", lib: LIBSYSTEM, symbol: "_accept", args: 3 },
    Import { name: "connect", lib: LIBSYSTEM, symbol: "_connect", args: 3 },
    Import { name: "sendto", lib: LIBSYSTEM, symbol: "_sendto", args: 6 },
    Import { name: "recvfrom", lib: LIBSYSTEM, symbol: "_recvfrom", args: 6 },
    Import { name: "setsockopt", lib: LIBSYSTEM, symbol: "_setsockopt", args: 5 },
    Import { name: "shutdown", lib: LIBSYSTEM, symbol: "_shutdown", args: 2 },
    Import { name: "pipe", lib: LIBSYSTEM, symbol: "_pipe", args: 1 },
    Import { name: "dup2", lib: LIBSYSTEM, symbol: "_dup2", args: 2 },
    Import { name: "fcntl", lib: LIBSYSTEM, symbol: "_fcntl", args: 3 },
    Import { name: "ioctl", lib: LIBSYSTEM, symbol: "_ioctl", args: 3 },
    Import { name: "posix_spawn", lib: LIBSYSTEM, symbol: "_posix_spawn", args: 6 },
    Import { name: "waitpid", lib: LIBSYSTEM, symbol: "_waitpid", args: 3 },
    Import { name: "pthread_create", lib: LIBSYSTEM, symbol: "_pthread_create", args: 4 },
    Import { name: "pthread_join", lib: LIBSYSTEM, symbol: "_pthread_join", args: 2 },
    Import { name: "pthread_self", lib: LIBSYSTEM, symbol: "_pthread_self", args: 0 },
    Import { name: "pthread_sigmask", lib: LIBSYSTEM, symbol: "_pthread_sigmask", args: 3 },
    // a thread's park and wake on a 32-bit word (std.thread, docs/threads.md §6)
    Import { name: "ulock_wait", lib: LIBSYSTEM, symbol: "___ulock_wait", args: 4 },
    Import { name: "ulock_wake", lib: LIBSYSTEM, symbol: "___ulock_wake", args: 3 },
    Import { name: "exit", lib: LIBSYSTEM, symbol: "_exit", args: 1 },
    Import { name: "_exit", lib: LIBSYSTEM, symbol: "__exit", args: 1 },
    Import { name: "getpid", lib: LIBSYSTEM, symbol: "_getpid", args: 0 },
    Import { name: "kill", lib: LIBSYSTEM, symbol: "_kill", args: 2 },
    Import { name: "sigaction", lib: LIBSYSTEM, symbol: "_sigaction", args: 3 },
    Import { name: "sigprocmask", lib: LIBSYSTEM, symbol: "_sigprocmask", args: 3 },
    Import { name: "clock_gettime", lib: LIBSYSTEM, symbol: "_clock_gettime", args: 2 },
    Import { name: "nanosleep", lib: LIBSYSTEM, symbol: "_nanosleep", args: 2 },
    Import { name: "kqueue", lib: LIBSYSTEM, symbol: "_kqueue", args: 0 },
    Import { name: "kevent", lib: LIBSYSTEM, symbol: "_kevent", args: 6 },
    Import { name: "sysctlbyname", lib: LIBSYSTEM, symbol: "_sysctlbyname", args: 5 },
    Import { name: "getenv", lib: LIBSYSTEM, symbol: "_getenv", args: 1 },
    Import { name: "arc4random_buf", lib: LIBSYSTEM, symbol: "_arc4random_buf", args: 2 },
    Import { name: "unlink", lib: LIBSYSTEM, symbol: "_unlink", args: 1 },
    Import { name: "mkdir", lib: LIBSYSTEM, symbol: "_mkdir", args: 2 },
    Import { name: "rmdir", lib: LIBSYSTEM, symbol: "_rmdir", args: 1 },
    Import { name: "setitimer", lib: LIBSYSTEM, symbol: "_setitimer", args: 3 },
    Import { name: "gettimeofday", lib: LIBSYSTEM, symbol: "_gettimeofday", args: 2 },
    Import { name: "getsockname", lib: LIBSYSTEM, symbol: "_getsockname", args: 3 },
    Import { name: "getsockopt", lib: LIBSYSTEM, symbol: "_getsockopt", args: 5 },
    Import { name: "getrusage", lib: LIBSYSTEM, symbol: "_getrusage", args: 2 },
    Import { name: "fsync", lib: LIBSYSTEM, symbol: "_fsync", args: 1 },
    Import { name: "posix_spawn_file_actions_init", lib: LIBSYSTEM, symbol: "_posix_spawn_file_actions_init", args: 1 },
    Import { name: "posix_spawn_file_actions_adddup2", lib: LIBSYSTEM, symbol: "_posix_spawn_file_actions_adddup2", args: 3 },
    Import { name: "posix_spawn_file_actions_addclose", lib: LIBSYSTEM, symbol: "_posix_spawn_file_actions_addclose", args: 2 },
    Import { name: "posix_spawn_file_actions_destroy", lib: LIBSYSTEM, symbol: "_posix_spawn_file_actions_destroy", args: 1 },
    // errno's address in this thread: how a wrapper that gives
    // Result<_, Errno> reads the error of a call that returned -1
    // (docs/host.md §9).
    Import { name: "__error", lib: LIBSYSTEM, symbol: "___error", args: 0 },
]

// The variadic C functions among the imports (docs/host.md §9): Darwin
// passes the arguments after the fixed ones on the stack.
pub const VARIADIC: [Variadic; 3] = [
    Variadic { name: "open", fixed: 2 },
    Variadic { name: "fcntl", fixed: 2 },
    Variadic { name: "ioctl", fixed: 2 },
]

// Darwin's struct kevent (sys/event.h), 32 bytes: what kevent takes and
// gives (std.os's kqueue wake source, docs/os.md §3).
pub struct Kevent c {
    pub ident: usize,
    pub filter: i16,
    pub flags: u16,
    pub fflags: u32,
    pub data: i64,
    pub udata: usize,
}

// Darwin's struct rusage's first two fields (sys/resource.h): the user and
// system time, each a struct timeval of seconds and microseconds, 16
// bytes; then fourteen longs (getrusage writes all 144 bytes).
pub struct Rusage c {
    pub utime_sec: i64,
    pub utime_usec: i64,
    pub stime_sec: i64,
    pub stime_usec: i64,
    pub rest: [i64; 14],
}

// Typed libSystem boundary wrappers (docs/host.md §9): each sys_NAME is a
// call of the IMPORTS entry NAME through its bound pointer in __DATA, and
// a Result<_, Errno> is Err(*__error()) when the call returns -1.
#[intrinsic] pub fn sys_read(fd: &Fd, buf: &mut [u8]) -> Result<usize, Errno>
#[intrinsic] pub fn sys_write(fd: &Fd, buf: &[u8]) -> Result<usize, Errno>
// path: the first byte of a NUL-terminated path (a Str has no NUL).
#[intrinsic] pub fn sys_open(path: &u8, flags: i32, mode: u32) -> Result<Fd, Errno>
#[intrinsic] pub fn sys_close(fd: Fd) -> Result<u32, Errno>
#[intrinsic] pub fn sys_lseek(fd: &Fd, offset: i64, whence: i32) -> Result<i64, Errno>
#[intrinsic] pub fn sys_pread(fd: &Fd, buf: &mut [u8], offset: i64) -> Result<usize, Errno>
#[intrinsic] pub fn sys_pwrite(fd: &Fd, buf: &[u8], offset: i64) -> Result<usize, Errno>
#[intrinsic] pub fn sys_mmap(addr: usize, len: usize, prot: Prot, flags: MapFlags, fd: i32, offset: i64) -> Result<usize, Errno>
#[intrinsic] pub fn sys_munmap(addr: usize, len: usize) -> Result<u32, Errno>
#[intrinsic] pub fn sys_mprotect(addr: usize, len: usize, prot: Prot) -> Result<u32, Errno>
#[intrinsic] pub fn sys_socket(domain: i32, kind: i32, proto: i32) -> Result<Fd, Errno>
#[intrinsic] pub fn sys_listen(fd: &Fd, backlog: i32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_shutdown(fd: &Fd, how: i32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_kqueue() -> Result<Fd, Errno>
#[intrinsic] pub fn sys_getpid() -> i32
#[intrinsic] pub fn sys_kill(pid: i32, sig: u8) -> Result<u32, Errno>
#[intrinsic] pub fn sys_arc4random_buf(buf: &mut [u8])
#[intrinsic] pub fn sys_exit(code: i32)
#[intrinsic] pub fn sys_fsync(fd: &Fd) -> Result<u32, Errno>
#[intrinsic] pub fn sys_unlink(path: &u8) -> Result<u32, Errno>
#[intrinsic] pub fn sys_fcntl(fd: &Fd, cmd: i32, arg: i64) -> Result<u32, Errno>
#[intrinsic] pub fn sys_pipe(fds: &mut [i32; 2]) -> Result<u32, Errno>
// addr: a struct sockaddr's bytes; addrlen: a socklen_t (u32) to update.
#[intrinsic] pub fn sys_bind(fd: &Fd, addr: &[u8]) -> Result<u32, Errno>
#[intrinsic] pub fn sys_connect(fd: &Fd, addr: &[u8]) -> Result<u32, Errno>
#[intrinsic] pub fn sys_accept(fd: &Fd, addr: usize, addrlen: usize) -> Result<Fd, Errno>
#[intrinsic] pub fn sys_getsockname(fd: &Fd, addr: &mut [u8; 16], addrlen: &mut u32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_getsockopt(fd: &Fd, level: i32, name: i32, val: &mut i32, len: &mut u32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_setsockopt(fd: &Fd, level: i32, name: i32, val: &i32, len: u32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_clock_gettime(clock: i32, ts: &mut Timespec) -> Result<u32, Errno>
#[intrinsic] pub fn sys_nanosleep(req: &Timespec, rem: usize) -> Result<u32, Errno>
// std.thread (docs/threads.md §5, §6): op UL_COMPARE_AND_WAIT (1) with
// ULF_NO_ERRNO (0x01000000), addr a 32-bit word's address, value what it
// must hold to wait, timeout in microseconds (0: none); a wake wakes one.
// pthread_join's result is its error number, not -1.
#[intrinsic] pub fn sys_ulock_wait(op: u32, addr: usize, value: u64, timeout: u32) -> i32
#[intrinsic] pub fn sys_ulock_wake(op: u32, addr: usize, value: u64) -> i32
#[intrinsic] pub fn sys_pthread_join(thread: usize, ret: usize) -> i32
// name: the first byte of a NUL-terminated name; old, oldlen: the value's
// bytes and their count.
#[intrinsic] pub fn sys_sysctlbyname(name: &u8, old: &mut u32, oldlen: &mut usize, new: usize, newlen: usize) -> Result<u32, Errno>
// changes, events: arrays of Kevent (address and count); timeout: a
// Timespec: the longest wait.
#[intrinsic] pub fn sys_kevent(kq: &Fd, changes: &[Kevent], events: &mut [Kevent], timeout: &Timespec) -> Result<u32, Errno>
#[intrinsic] pub fn sys_getrusage(who: i32, usage: &mut Rusage) -> Result<u32, Errno>
// file_actions: a posix_spawn_file_actions_t, a pointer on Darwin.
#[intrinsic] pub fn sys_posix_spawn_file_actions_init(fa: &mut usize) -> i32
#[intrinsic] pub fn sys_posix_spawn_file_actions_adddup2(fa: &mut usize, fd: i32, to: i32) -> i32
#[intrinsic] pub fn sys_posix_spawn_file_actions_addclose(fa: &mut usize, fd: i32) -> i32
#[intrinsic] pub fn sys_posix_spawn_file_actions_destroy(fa: &mut usize) -> i32
// pid: where the child's id goes; path: the program's NUL-terminated
// path; file_actions: as above; attr: 0; argv, envp: the addresses
// of NULL-terminated arrays of string addresses. Gives 0 or an errno.
#[intrinsic] pub fn sys_posix_spawn(pid: &mut i32, path: &u8, fa: &usize, attr: usize, argv: usize, envp: usize) -> i32
#[intrinsic] pub fn sys_waitpid(pid: i32, status: &mut i32, options: i32) -> Result<u32, Errno>

// std.os's directories, maps, datagrams and signals (docs/os.md §2).
// st: a struct stat (144 bytes; st_mode at 4, st_size at 96).
#[intrinsic] pub fn sys_fstat(fd: &Fd, st: &mut [u8; 144]) -> Result<u32, Errno>
#[intrinsic] pub fn sys_mkdir(path: &u8, mode: u32) -> Result<u32, Errno>
#[intrinsic] pub fn sys_rmdir(path: &u8) -> Result<u32, Errno>
// A DIR* of a directory's descriptor, which it then owns (0: none);
// readdir's struct dirent, 0 at the end; closedir closes the descriptor.
#[intrinsic] pub fn sys_fdopendir(fd: i32) -> usize
#[intrinsic] pub fn sys_readdir(dir: usize) -> usize
#[intrinsic] pub fn sys_closedir(dir: usize) -> Result<u32, Errno>
// addr: a struct sockaddr's address, or 0; addrlen: its length, or (for
// recvfrom) the address of a socklen_t to update.
#[intrinsic] pub fn sys_sendto(fd: &Fd, buf: &[u8], flags: i32, addr: usize, addrlen: u32) -> Result<usize, Errno>
#[intrinsic] pub fn sys_recvfrom(fd: &Fd, buf: &mut [u8], flags: i32, addr: usize, addrlen: usize) -> Result<usize, Errno>
// how: SIG_BLOCK 1, SIG_UNBLOCK 2, SIG_SETMASK 3; a sigset_t is 4 bytes.
#[intrinsic] pub fn sys_sigprocmask(how: i32, set: &u32, old: &mut u32) -> Result<u32, Errno>
