// os.sys on macOS (docs/os.md §2): the boundary std.os is written against,
// over the macOS manifest's libSystem imports (hal.hosts.macos_aarch64).
// The Linux file (sys.linux.mt) gives the same names over raw system
// calls.

use hal.host
use hal.host.{Errno, Fd, Timespec, fd_from_raw, fd_into_raw, fd_raw}

// open(2)'s flags (sys/fcntl.h).
pub const O_RDONLY: i32 = 0x0000
pub const O_WRONLY: i32 = 0x0001
pub const O_RDWR: i32 = 0x0002
pub const O_NONBLOCK: i32 = 0x0004
pub const O_APPEND: i32 = 0x0008
pub const O_CREAT: i32 = 0x0200
pub const O_TRUNC: i32 = 0x0400
pub const O_DIRECTORY: i32 = 0x0010_0000
pub const O_CLOEXEC: i32 = 0x0100_0000

// fcntl(2)'s commands.
const F_GETFL: i32 = 3
const F_SETFL: i32 = 4

// errno values (sys/errno.h).
pub const ENOENT: i32 = 2
pub const ESRCH: i32 = 3
pub const EINTR: i32 = 4
pub const E2BIG: i32 = 7
pub const EBADF: i32 = 9
pub const ECHILD: i32 = 10
pub const ENOMEM: i32 = 12
pub const EEXIST: i32 = 17
pub const ENOTDIR: i32 = 20
pub const EISDIR: i32 = 21
pub const EINVAL: i32 = 22
pub const EMFILE: i32 = 24
pub const EPIPE: i32 = 32
pub const EAGAIN: i32 = 35
pub const EINPROGRESS: i32 = 36
pub const EADDRINUSE: i32 = 48
pub const ECONNRESET: i32 = 54
pub const ETIMEDOUT: i32 = 60
pub const ECONNREFUSED: i32 = 61
pub const ENOTEMPTY: i32 = 66

// Sockets (sys/socket.h, netinet/in.h).
const AF_INET: i32 = 2
const SOCK_STREAM: i32 = 1
const SOCK_DGRAM: i32 = 2
const SOL_SOCKET: i32 = 0xFFFF
const SO_REUSEADDR: i32 = 0x0004
const SO_NOSIGPIPE: i32 = 0x1022
const SO_ERROR: i32 = 0x1007

// Clocks (time.h): CLOCK_MONOTONIC counts while the machine sleeps too.
pub const CLOCK_REALTIME: i32 = 0
pub const CLOCK_MONOTONIC: i32 = 6

// A directory entry's kind (d_type: the same numbers on both hosts).
pub const DT_DIR: u8 = 4
pub const DT_REG: u8 = 8
pub const DT_LNK: u8 = 10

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

// buf filled from the system's random number generator (arc4random_buf(3),
// which cannot fail): std.tls's keys.
pub fn random(buf: &mut [u8]) { sys_arc4random_buf(buf) }

pub fn write(fd: &Fd, data: &[u8]) -> Result<usize, Errno> { sys_write(fd, data) }

pub fn pread(fd: &Fd, buf: &mut [u8], offset: u64) -> Result<usize, Errno> { sys_pread(fd, buf, offset as i64) }

pub fn pwrite(fd: &Fd, data: &[u8], offset: u64) -> Result<usize, Errno> { sys_pwrite(fd, data, offset as i64) }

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

pub fn mkdir(path: &u8, mode: u32) -> Result<(), Errno> {
    sys_mkdir(path, mode)?
    Ok(())
}

pub fn rmdir(path: &u8) -> Result<(), Errno> {
    sys_rmdir(path)?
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

// The size of the file fd is open on (struct stat: st_size at 96).
pub fn file_size(fd: &Fd) -> Result<u64, Errno> {
    var st: [u8; 144] = [0; 144]
    sys_fstat(fd, &mut st)?
    var v: u64 = 0
    var i: usize = 8
    while i > 0 {
        i -= 1
        v = v << 8 | st[96 + i] as u64
    }
    Ok(v)
}

// ---- directories ------------------------------------------------------------

// A directory being read: libSystem's DIR*, which owns its descriptor.
pub affine struct DirStream {
    dir: usize,
}

// One entry: its name's length (copied into the caller's buffer, cut to
// it) and its kind (DT_*; 0: unknown).
pub struct DirEnt {
    pub len: usize,
    pub kind: u8,
}

pub fn dir_open(path: &u8) -> Result<DirStream, Errno> {
    let fd = open(path, O_RDONLY | O_DIRECTORY, 0)?
    let raw = fd_into_raw(fd)
    let dir = sys_fdopendir(raw)
    if dir == 0 {
        close_raw(raw)
        return Err(Errno { code: ENOMEM })
    }
    Ok(DirStream { dir: dir })
}

// The next entry, its name into name: None after the last. "." and ".."
// are entries too (os.dir skips them). Darwin's struct dirent: d_ino 8,
// d_seekoff 8, d_reclen 2, d_namlen 2, d_type 1, d_name.
pub fn dir_next(d: &mut DirStream, name: &mut [u8]) -> Result<Option<DirEnt>, Errno> {
    let e = sys_readdir(d.dir)
    if e == 0 {
        return Ok(None)
    }
    let n = host.mem_u8(e + 18) as usize | (host.mem_u8(e + 19) as usize) << 8
    var i: usize = 0
    while i < n && i < name.len() {
        name[i] = host.mem_u8(e + 21 + i)
        i += 1
    }
    Ok(Some(DirEnt { len: i, kind: host.mem_u8(e + 20) }))
}

pub fn dir_close(d: DirStream) -> Result<(), Errno> {
    let DirStream { dir } = d
    sys_closedir(dir)?
    Ok(())
}

fn close_raw(fd: i32) {
    let f = fd_from_raw(fd)
    let _ = sys_close(f)
}

// ---- maps -------------------------------------------------------------------

// len bytes of fd from offset 0 mapped: read-only (writable false) or
// copy-on-write (true), private either way. Gives the address.
pub fn map(fd: &Fd, len: usize, writable: bool) -> Result<usize, Errno> {
    let prot = if writable { host.Prot { bits: host.PROT_READ.bits | host.PROT_WRITE.bits } } else { host.PROT_READ }
    sys_mmap(0, len, prot, MAP_PRIVATE, fd_raw(fd), 0)
}

pub fn unmap(addr: usize, len: usize) -> Result<(), Errno> {
    sys_munmap(addr, len)?
    Ok(())
}

// len bytes of zeroed memory of this process alone, readable and writable:
// an anonymous private map (std.gpu's CPU backend's buffers, docs/gpu.md
// §11). unmap_anon gives it back.
pub fn map_anon(len: usize) -> Result<usize, Errno> {
    let prot = host.Prot { bits: host.PROT_READ.bits | host.PROT_WRITE.bits }
    sys_mmap(0, len, prot, host.MapFlags { bits: MAP_PRIVATE.bits | MAP_ANON.bits }, -1, 0)
}

pub fn unmap_anon(addr: usize, len: usize) -> Result<(), Errno> { unmap(addr, len) }

// ---- sockets: IPv4 TCP and UDP ------------------------------------------------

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

// A UDP socket, close-on-exec and non-blocking.
pub fn udp_socket() -> Result<Fd, Errno> {
    let fd = sys_socket(AF_INET, SOCK_DGRAM, 0)?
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

// A connected socket's write (SO_NOSIGPIPE: EPIPE when the peer is gone).
pub fn send(fd: &Fd, data: &[u8]) -> Result<usize, Errno> { sys_write(fd, data) }

// A datagram to addr (a struct sockaddr_in).
pub fn send_to(fd: &Fd, data: &[u8], addr: &[u8; 16]) -> Result<usize, Errno> {
    sys_sendto(fd, data, 0, host.addr_of(addr), 16)
}

// A datagram into buf, its sender into peer: the bytes it held (cut to buf).
pub fn recv_from(fd: &Fd, buf: &mut [u8], peer: &mut [u8; 16]) -> Result<usize, Errno> {
    var len: u32 = 16
    sys_recvfrom(fd, buf, 0, host.addr_of(peer), host.addr_of(&len))
}

// ---- processes ----------------------------------------------------------------

// Starts the program at path (NUL-terminated) with argv and envp, the
// addresses of NULL-terminated arrays of string addresses; stdin and
// stdout and stderr are descriptors the child gets as its 0, 1 and 2 (-1:
// the parent's). Gives the child's process id.
pub fn start_process(path: &u8, argv: usize, envp: usize, stdin: i32, stdout: i32, stderr: i32) -> Result<i32, Errno> {
    var fa: usize = 0
    let made = sys_posix_spawn_file_actions_init(&mut fa)
    if made != 0 {
        return Err(Errno { code: made })
    }
    if stdin >= 0 { let _ = sys_posix_spawn_file_actions_adddup2(&mut fa, stdin, 0) }
    if stdout >= 0 { let _ = sys_posix_spawn_file_actions_adddup2(&mut fa, stdout, 1) }
    if stderr >= 0 { let _ = sys_posix_spawn_file_actions_adddup2(&mut fa, stderr, 2) }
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

// ---- signals --------------------------------------------------------------------

pub fn getpid() -> i32 { sys_getpid() }

pub fn kill(pid: i32, sig: u8) -> Result<(), Errno> {
    sys_kill(pid, sig)?
    Ok(())
}

// The signals in set (bit n - 1: signal n) blocked, or let through again;
// gives the set blocked before. Darwin's sigset_t is 32 bits.
pub fn block_signals(set: u64) -> u64 {
    let s = set as u32
    var old: u32 = 0
    let _ = sys_sigprocmask(1, &s, &mut old)
    old as u64
}

pub fn unblock_signals(set: u64) {
    let s = set as u32
    var old: u32 = 0
    let _ = sys_sigprocmask(2, &s, &mut old)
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

// The CPU time as the kernel's accounting counts it: getrusage's, as
// cpu_time_us (macOS has no /proc).
pub fn stat_cpu_us() -> u64 { cpu_time_us() }

// The resident set: getrusage's ru_maxrss (the peak; in bytes on
// Darwin), in KB.
pub fn resident_kb() -> u64 {
    var ru = Rusage { utime_sec: 0, utime_usec: 0, stime_sec: 0, stime_usec: 0, rest: [0; 14] }
    let _ = sys_getrusage(0, &mut ru)
    ru.rest[0] as u64 / 1024
}
