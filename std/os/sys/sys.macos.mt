// os.sys on macOS (docs/os.md §2): the boundary std.os is written against,
// over the macOS manifest's libSystem imports (hal.hosts.macos_aarch64).
// The Linux file (sys.linux.mt) gives the same names over raw system
// calls; what it does not give yet is Phase 4 task 74's.

use hal.host.{Errno, Fd, Timespec, fd_from_raw, fd_into_raw, fd_raw}

// open(2)'s flags (sys/fcntl.h).
pub const O_RDONLY: i32 = 0x0000
pub const O_WRONLY: i32 = 0x0001
pub const O_RDWR: i32 = 0x0002
pub const O_NONBLOCK: i32 = 0x0004
pub const O_APPEND: i32 = 0x0008
pub const O_CREAT: i32 = 0x0200
pub const O_TRUNC: i32 = 0x0400
pub const O_CLOEXEC: i32 = 0x0100_0000

// fcntl(2)'s commands.
const F_GETFL: i32 = 3
const F_SETFL: i32 = 4

// errno values (sys/errno.h).
pub const EINTR: i32 = 4
pub const EBADF: i32 = 9
pub const EAGAIN: i32 = 35
pub const EINPROGRESS: i32 = 36
pub const EMFILE: i32 = 24
pub const EPIPE: i32 = 32
pub const ECONNRESET: i32 = 54
pub const ETIMEDOUT: i32 = 60

// Sockets (sys/socket.h, netinet/in.h).
const AF_INET: i32 = 2
const SOCK_STREAM: i32 = 1
const SOL_SOCKET: i32 = 0xFFFF
const SO_REUSEADDR: i32 = 0x0004
const SO_NOSIGPIPE: i32 = 0x1022
const SO_ERROR: i32 = 0x1007

// Clocks (time.h): CLOCK_MONOTONIC counts while the machine sleeps too.
pub const CLOCK_REALTIME: i32 = 0
pub const CLOCK_MONOTONIC: i32 = 6

// ---- files ----------------------------------------------------------------

// path: the first byte of a NUL-terminated path (os.sys's CPath).
pub fn open(path: &u8, flags: i32, mode: u32) -> Result<Fd, Errno> {
    loop {
        match sys_open(path, flags | O_CLOEXEC, mode) {
            Ok(fd) => return Ok(fd),
            Err(e) => if e.code == EINTR { continue } else { return Err(e) },
        }
    }
}

pub fn read(fd: &Fd, buf: &mut [u8]) -> Result<usize, Errno> { sys_read(fd, buf) }

pub fn write(fd: &Fd, data: &[u8]) -> Result<usize, Errno> { sys_write(fd, data) }

pub fn pread(fd: &Fd, buf: &mut [u8], offset: u64) -> Result<usize, Errno> { sys_pread(fd, buf, offset as i64) }

pub fn close(fd: Fd) -> Result<(), Errno> {
    sys_close(fd)?
    Ok(())
}

pub fn fsync(fd: &Fd) -> Result<(), Errno> {
    sys_fsync(fd)?
    Ok(())
}

pub fn unlink(path: &u8) -> Result<(), Errno> {
    sys_unlink(path)?
    Ok(())
}

// Reads and writes on fd stop waiting: EAGAIN instead.
pub fn set_nonblocking(fd: &Fd) -> Result<(), Errno> {
    let fl = sys_fcntl(fd, F_GETFL, 0)?
    sys_fcntl(fd, F_SETFL, (fl as i32 | O_NONBLOCK) as i64)?
    Ok(())
}

// A pipe: fds[0] its read end, fds[1] its write end, both close-on-exec.
pub fn pipe(fds: &mut [i32; 2]) -> Result<(), Errno> {
    sys_pipe(fds)?
    let r = fd_from_raw(fds[0])
    let w = fd_from_raw(fds[1])
    let _ = sys_fcntl(&r, 2, 1)   // F_SETFD FD_CLOEXEC
    let _ = sys_fcntl(&w, 2, 1)
    let _ = fd_into_raw(r)
    let _ = fd_into_raw(w)
    Ok(())
}

// ---- sockets: IPv4 TCP ------------------------------------------------------

// A struct sockaddr_in of addr:port: Darwin's starts with its length.
pub fn sockaddr_in(ip: [u8; 4], port: u16, out: &mut [u8; 16]) {
    var i: usize = 0
    while i < 16 {
        out[i] = 0
        i += 1
    }
    out[0] = 16
    out[1] = AF_INET as u8
    out[2] = (port >> 8) as u8
    out[3] = port as u8
    out[4] = ip[0]
    out[5] = ip[1]
    out[6] = ip[2]
    out[7] = ip[3]
}

// The port and address of a struct sockaddr_in.
pub fn sockaddr_port(b: &[u8; 16]) -> u16 { (b[2] as u16) << 8 | b[3] as u16 }

pub fn sockaddr_ip(b: &[u8; 16]) -> [u8; 4] { [b[4], b[5], b[6], b[7]] }

// A TCP socket, close-on-exec, non-blocking, and one whose write to a
// closed peer gives EPIPE rather than SIGPIPE.
pub fn tcp_socket() -> Result<Fd, Errno> {
    let fd = sys_socket(AF_INET, SOCK_STREAM, 0)?
    let one: i32 = 1
    let _ = sys_setsockopt(&fd, SOL_SOCKET, SO_NOSIGPIPE, &one, 4)
    let _ = sys_fcntl(&fd, 2, 1)   // F_SETFD FD_CLOEXEC
    match set_nonblocking(&fd) {
        Ok(_) => Ok(fd),
        Err(e) => {
            let _ = sys_close(fd)
            Err(e)
        }
    }
}

pub fn reuse_addr(fd: &Fd) -> Result<(), Errno> {
    let one: i32 = 1
    sys_setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, 4)?
    Ok(())
}

pub fn bind(fd: &Fd, addr: &[u8; 16]) -> Result<(), Errno> {
    sys_bind(fd, addr)?
    Ok(())
}

pub fn listen(fd: &Fd, backlog: i32) -> Result<(), Errno> {
    sys_listen(fd, backlog)?
    Ok(())
}

// A connection the listener has queued, made close-on-exec and
// non-blocking, as tcp_socket's.
pub fn accept(fd: &Fd) -> Result<Fd, Errno> {
    let c = sys_accept(fd, 0, 0)?
    let one: i32 = 1
    let _ = sys_setsockopt(&c, SOL_SOCKET, SO_NOSIGPIPE, &one, 4)
    let _ = sys_fcntl(&c, 2, 1)
    match set_nonblocking(&c) {
        Ok(_) => Ok(c),
        Err(e) => {
            let _ = sys_close(c)
            Err(e)
        }
    }
}

// Starts connecting: Ok, or Err(EINPROGRESS) on a non-blocking socket.
pub fn connect(fd: &Fd, addr: &[u8; 16]) -> Result<(), Errno> {
    sys_connect(fd, addr)?
    Ok(())
}

// The error a non-blocking connect ended with (SO_ERROR): 0 when it was
// made.
pub fn socket_error(fd: &Fd) -> i32 {
    var v: i32 = 0
    var len: u32 = 4
    match sys_getsockopt(fd, SOL_SOCKET, SO_ERROR, &mut v, &mut len) {
        Ok(_) => v,
        Err(e) => e.code,
    }
}

pub fn local_addr(fd: &Fd, out: &mut [u8; 16]) -> Result<(), Errno> {
    var len: u32 = 16
    sys_getsockname(fd, out, &mut len)?
    Ok(())
}

pub fn shutdown_write(fd: &Fd) -> Result<(), Errno> {
    sys_shutdown(fd, 1)?
    Ok(())
}

// ---- processes ----------------------------------------------------------------

// Starts the program at path (NUL-terminated) with argv and envp, the
// addresses of NULL-terminated arrays of string addresses; stdin and
// stdout are descriptors the child gets as its 0 and 1 (-1: the
// parent's). Gives the child's process id.
pub fn start_process(path: &u8, argv: usize, envp: usize, stdin: i32, stdout: i32) -> Result<i32, Errno> {
    var fa: usize = 0
    let made = sys_posix_spawn_file_actions_init(&mut fa)
    if made != 0 {
        return Err(Errno { code: made })
    }
    if stdin >= 0 { let _ = sys_posix_spawn_file_actions_adddup2(&mut fa, stdin, 0) }
    if stdout >= 0 { let _ = sys_posix_spawn_file_actions_adddup2(&mut fa, stdout, 1) }
    var pid: i32 = 0
    let r = sys_posix_spawn(&mut pid, path, &fa, 0, argv, envp)
    let _ = sys_posix_spawn_file_actions_destroy(&mut fa)
    if r != 0 { Err(Errno { code: r }) } else { Ok(pid) }
}

// Waits for the child pid to end: its wait status.
pub fn waitpid(pid: i32) -> Result<i32, Errno> {
    var status: i32 = 0
    loop {
        match sys_waitpid(pid, &mut status, 0) {
            Ok(_) => return Ok(status),
            Err(e) => if e.code == EINTR { continue } else { return Err(e) },
        }
    }
}

// ---- clocks, sleep, CPU time ----------------------------------------------------

pub fn clock_ns(clock: i32) -> u64 {
    var ts = Timespec { sec: 0, nsec: 0 }
    let _ = sys_clock_gettime(clock, &mut ts)
    ts.sec as u64 * 1_000_000_000 + ts.nsec as u64
}

pub fn sleep_ns(ns: u64) {
    let ts = Timespec { sec: (ns / 1_000_000_000) as i64, nsec: (ns % 1_000_000_000) as i64 }
    let _ = sys_nanosleep(&ts, 0)
}

// The CPU time the process has used, user and system, in microseconds.
pub fn cpu_time_us() -> u64 {
    var ru = Rusage { utime_sec: 0, utime_usec: 0, stime_sec: 0, stime_usec: 0, rest: [0; 14] }
    let _ = sys_getrusage(0, &mut ru)
    (ru.utime_sec + ru.stime_sec) as u64 * 1_000_000 + (ru.utime_usec + ru.stime_usec) as u64
}
