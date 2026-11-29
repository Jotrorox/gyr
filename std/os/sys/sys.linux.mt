// os.sys on Linux (docs/os.md §2): the names of sys.macos.mt over raw
// system calls (hal.hosts.linux_aarch64's SYSCALLS and wrappers). Every
// descriptor is made close-on-exec; every socket non-blocking; a socket's
// write is a send with MSG_NOSIGNAL, so a write to a closed peer is EPIPE
// and not SIGPIPE; a child is started by a fork (clone with SIGCHLD alone)
// whose execve's failure comes back through a close-on-exec pipe, so a
// program that is not there is Err(ENOENT) as posix_spawn gives on macOS.

use hal.host
use hal.host.{Errno, Fd, Timespec, fd_from_raw, fd_into_raw, fd_raw}

// open(2)'s flags (asm-generic/fcntl.h; x86-64's are the same but for
// O_DIRECTORY, which the host's manifest gives).
pub const O_RDONLY: i32 = 0
pub const O_WRONLY: i32 = 1
pub const O_RDWR: i32 = 2
pub const O_CREAT: i32 = 0x40
pub const O_TRUNC: i32 = 0x200
pub const O_APPEND: i32 = 0x400
pub const O_NONBLOCK: i32 = 0x800
pub const O_DIRECTORY: i32 = LINUX_O_DIRECTORY
pub const O_CLOEXEC: i32 = 0x80000

// The directory openat and unlinkat start from: the current one.
const AT_FDCWD: i32 = -100
const AT_REMOVEDIR: i32 = 0x200

// fcntl(2)'s commands.
const F_SETFD: i32 = 2
const F_GETFL: i32 = 3
const F_SETFL: i32 = 4

// errno values (asm-generic/errno-base.h, errno.h).
pub const ESRCH: i32 = 3
pub const EINTR: i32 = 4
pub const E2BIG: i32 = 7
pub const EBADF: i32 = 9
pub const ECHILD: i32 = 10
pub const EAGAIN: i32 = 11
pub const ENOMEM: i32 = 12
pub const ENOENT: i32 = 2
pub const EEXIST: i32 = 17
pub const ENOTDIR: i32 = 20
pub const EISDIR: i32 = 21
pub const EINVAL: i32 = 22
pub const EMFILE: i32 = 24
pub const EPIPE: i32 = 32
pub const ENOTEMPTY: i32 = 39
pub const EADDRINUSE: i32 = 98
pub const ECONNRESET: i32 = 104
pub const ETIMEDOUT: i32 = 110
pub const ECONNREFUSED: i32 = 111
pub const EINPROGRESS: i32 = 115

// Sockets (linux/socket.h, linux/net.h).
const AF_INET: i32 = 2
const SOCK_STREAM: i32 = 1
const SOCK_DGRAM: i32 = 2
const SOCK_NONBLOCK: i32 = 0x800
const SOCK_CLOEXEC: i32 = 0x80000
const SOL_SOCKET: i32 = 1
const SO_REUSEADDR: i32 = 2
const SO_ERROR: i32 = 4
const MSG_NOSIGNAL: i32 = 0x4000

// Clocks (linux/time.h).
pub const CLOCK_REALTIME: i32 = 0
pub const CLOCK_MONOTONIC: i32 = 1

// A directory entry's kind (d_type: the same numbers on both hosts).
pub const DT_DIR: u8 = 4
pub const DT_REG: u8 = 8
pub const DT_LNK: u8 = 10

// ---- files ----------------------------------------------------------------

// path: the first byte of a NUL-terminated path (os.sys's CPath).
pub fn open(path: &u8, flags: i32, mode: u32) -> Result<Fd, Errno> {
    loop {
        match sys_openat(AT_FDCWD, path, flags | O_CLOEXEC, mode) {
            Ok(fd) => return Ok(fd),
            Err(e) => if e.code == EINTR { continue } else { return Err(e) },
        }
    }
}

pub fn read(fd: &Fd, buf: &mut [u8]) -> Result<usize, Errno> { sys_read(fd, buf) }

// buf filled from the kernel's random number generator (getrandom(2),
// which waits only until the pool is first seeded): std.tls's keys.
pub fn random(buf: &mut [u8]) {
    var at: usize = 0
    while at < buf.len() {
        match sys_getrandom(&mut buf[at..buf.len()], 0) {
            Ok(n) => { at += n }
            Err(_) => {}
        }
    }
}

pub fn write(fd: &Fd, data: &[u8]) -> Result<usize, Errno> { sys_write(fd, data) }

pub fn pread(fd: &Fd, buf: &mut [u8], offset: u64) -> Result<usize, Errno> { sys_pread64(fd, buf, offset as i64) }

pub fn pwrite(fd: &Fd, data: &[u8], offset: u64) -> Result<usize, Errno> { sys_pwrite64(fd, data, offset as i64) }

pub fn close(fd: Fd) -> Result<(), Errno> {
    sys_close(fd)?
    Ok(())
}

pub fn fsync(fd: &Fd) -> Result<(), Errno> {
    sys_fsync(fd)?
    Ok(())
}

pub fn unlink(path: &u8) -> Result<(), Errno> {
    sys_unlinkat(AT_FDCWD, path, 0)?
    Ok(())
}

pub fn mkdir(path: &u8, mode: u32) -> Result<(), Errno> {
    sys_mkdirat(AT_FDCWD, path, mode)?
    Ok(())
}

pub fn rmdir(path: &u8) -> Result<(), Errno> {
    sys_unlinkat(AT_FDCWD, path, AT_REMOVEDIR)?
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
    sys_pipe2(fds, O_CLOEXEC)?
    Ok(())
}

// The size of the file fd is open on (struct stat: st_size at 48, on
// AArch64 and on x86-64).
pub fn file_size(fd: &Fd) -> Result<u64, Errno> {
    var st: [u8; 144] = [0; 144]
    sys_fstat(fd, &mut st)?
    Ok(le64(&st, 48))
}

fn le64(b: &[u8; 144], at: usize) -> u64 {
    var v: u64 = 0
    var i: usize = 8
    while i > 0 {
        i -= 1
        v = v << 8 | b[at + i] as u64
    }
    v
}

// ---- directories ------------------------------------------------------------

// A directory being read: its descriptor and getdents64's records, read a
// buffer at a time.
pub affine struct DirStream {
    fd: Fd,
    buf: [u8; 2048],
    at: usize,
    len: usize,
}

// One entry: its name's length (copied into the caller's buffer, cut to
// it) and its kind (DT_*; 0: unknown).
pub struct DirEnt {
    pub len: usize,
    pub kind: u8,
}

pub fn dir_open(path: &u8) -> Result<DirStream, Errno> {
    let fd = open(path, O_RDONLY | O_DIRECTORY, 0)?
    Ok(DirStream { fd: fd, buf: [0; 2048], at: 0, len: 0 })
}

// The next entry, its name into name: None after the last. "." and ".."
// are entries too (os.dir skips them).
pub fn dir_next(d: &mut DirStream, name: &mut [u8]) -> Result<Option<DirEnt>, Errno> {
    if d.at >= d.len {
        let n = sys_getdents64(&d.fd, &mut d.buf)?
        if n == 0 {
            return Ok(None)
        }
        d.at = 0
        d.len = n
    }
    // struct linux_dirent64: d_ino 8, d_off 8, d_reclen 2, d_type 1, d_name
    let rec = d.buf[d.at + 16] as usize | (d.buf[d.at + 17] as usize) << 8
    let kind = d.buf[d.at + 18]
    var i: usize = 0
    while d.at + 19 + i < d.len && d.buf[d.at + 19 + i] != 0 {
        if i < name.len() {
            name[i] = d.buf[d.at + 19 + i]
        }
        i += 1
    }
    d.at += rec
    Ok(Some(DirEnt { len: if i < name.len() { i } else { name.len() }, kind: kind }))
}

pub fn dir_close(d: DirStream) -> Result<(), Errno> {
    let DirStream { fd, buf, at, len } = d
    close(fd)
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

// ---- sockets: IPv4 TCP and UDP -------------------------------------------------

// A struct sockaddr_in of addr:port: Linux's starts with its family.
pub fn sockaddr_in(ip: [u8; 4], port: u16, out: &mut [u8; 16]) {
    var i: usize = 0
    while i < 16 {
        out[i] = 0
        i += 1
    }
    out[0] = AF_INET as u8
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

// A TCP socket, close-on-exec and non-blocking.
pub fn tcp_socket() -> Result<Fd, Errno> { sys_socket(AF_INET, SOCK_STREAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0) }

// A UDP socket, close-on-exec and non-blocking.
pub fn udp_socket() -> Result<Fd, Errno> { sys_socket(AF_INET, SOCK_DGRAM | SOCK_NONBLOCK | SOCK_CLOEXEC, 0) }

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

// A connection the listener has queued, close-on-exec and non-blocking.
pub fn accept(fd: &Fd) -> Result<Fd, Errno> { sys_accept4(fd, 0, 0, SOCK_NONBLOCK | SOCK_CLOEXEC) }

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

// A connected socket's write: EPIPE, not SIGPIPE, when the peer is gone.
pub fn send(fd: &Fd, data: &[u8]) -> Result<usize, Errno> { sys_sendto(fd, data, MSG_NOSIGNAL, 0, 0) }

// A datagram to addr (a struct sockaddr_in).
pub fn send_to(fd: &Fd, data: &[u8], addr: &[u8; 16]) -> Result<usize, Errno> {
    sys_sendto(fd, data, MSG_NOSIGNAL, host.addr_of(addr), 16)
}

// A datagram into buf, its sender into peer: the bytes it held (cut to buf).
pub fn recv_from(fd: &Fd, buf: &mut [u8], peer: &mut [u8; 16]) -> Result<usize, Errno> {
    var len: u32 = 16
    sys_recvfrom(fd, buf, 0, host.addr_of(peer), host.addr_of(&len))
}

// ---- processes ----------------------------------------------------------------

// clone's flags for a fork: SIGCHLD to the parent when the child ends.
const SIGCHLD_FLAG: u64 = 17

// Starts the program at path (NUL-terminated) with argv and envp, the
// addresses of NULL-terminated arrays of string addresses; stdin, stdout
// and stderr are descriptors the child gets as its 0, 1 and 2 (-1: the
// parent's). Gives the child's process id: a fork, which in the child puts
// the descriptors in place and calls execve; an execve that fails writes
// its errno into a close-on-exec pipe the parent reads (nothing comes when
// it succeeds, the pipe closing with the exec).
pub fn start_process(path: &u8, argv: usize, envp: usize, stdin: i32, stdout: i32, stderr: i32) -> Result<i32, Errno> {
    var ep: [i32; 2] = [0; 2]
    pipe(&mut ep)?
    let pid = match sys_clone(SIGCHLD_FLAG, 0, 0, 0, 0) {
        Ok(p) => p,
        Err(e) => {
            close_raw(ep[0])
            close_raw(ep[1])
            return Err(e)
        }
    }
    if pid == 0 {
        child(path, argv, envp, stdin, stdout, stderr, ep[1])
    }
    close_raw(ep[1])
    var b: [u8; 4] = [0; 4]
    let r = fd_from_raw(ep[0])
    var n: usize = 0
    loop {
        match sys_read(&r, &mut b) {
            Ok(k) => {
                n = k
                break
            }
            Err(e) => if e.code != EINTR { break },
        }
    }
    let _ = sys_close(r)
    if n == 4 {
        var st: i32 = 0
        let _ = sys_wait4(pid, &mut st, 0, 0)
        return Err(Errno { code: b[0] as i32 | (b[1] as i32) << 8 | (b[2] as i32) << 16 | (b[3] as i32) << 24 })
    }
    Ok(pid)
}

fn close_raw(fd: i32) {
    let f = fd_from_raw(fd)
    let _ = sys_close(f)
}

// fd onto the child's descriptor to (dup3), or, when it is that one
// already, kept across the exec.
fn onto(fd: i32, to: i32) {
    if fd < 0 {
        return
    }
    if fd == to {
        let f = fd_from_raw(fd)
        let _ = sys_fcntl(&f, F_SETFD, 0)
        let _ = fd_into_raw(f)
    } else {
        let _ = sys_dup3(fd, to, 0)
    }
}

// The child's side of start_process: it never returns.
fn child(path: &u8, argv: usize, envp: usize, stdin: i32, stdout: i32, stderr: i32, ep: i32) -> never {
    onto(stdin, 0)
    onto(stdout, 1)
    onto(stderr, 2)
    let code = match sys_execve(path, argv, envp) {
        Ok(_) => 0,
        Err(e) => e.code,
    }
    let b: [u8; 4] = [code as u8, (code >> 8) as u8, (code >> 16) as u8, (code >> 24) as u8]
    let w = fd_from_raw(ep)
    let _ = sys_write(&w, &b)
    let _ = fd_into_raw(w)
    loop {
        sys_exit_group(127)
    }
}

// Waits for the child pid to end: its wait status.
pub fn waitpid(pid: i32) -> Result<i32, Errno> {
    var status: i32 = 0
    loop {
        match sys_wait4(pid, &mut status, 0, 0) {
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
// gives the set blocked before.
pub fn block_signals(set: u64) -> u64 {
    var old: u64 = 0
    let _ = sys_rt_sigprocmask(0, &set, &mut old, 8)
    old
}

pub fn unblock_signals(set: u64) {
    var old: u64 = 0
    let _ = sys_rt_sigprocmask(1, &set, &mut old, 8)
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

// A file of /proc/self read whole into buf (what fits): its length, 0
// when it cannot be read.
fn proc_self(path: &[u8], buf: &mut [u8]) -> usize {
    let p = match cpath(path) {
        Ok(p) => p,
        Err(_) => return 0,
    }
    let fd = match open(first(&p), O_RDONLY, 0) {
        Ok(fd) => fd,
        Err(_) => return 0,
    }
    var at: usize = 0
    while at < buf.len() {
        match sys_read(&fd, &mut buf[at..buf.len()]) {
            Ok(n) => {
                if n == 0 { break }
                at += n
            }
            Err(e) => if e.code != EINTR { break },
        }
    }
    let _ = close(fd)
    at
}

fn digits(s: &[u8], at: usize) -> u64 {
    var k = at
    var v: u64 = 0
    while k < s.len() && s[k] >= 48 && s[k] <= 57 {
        v = v * 10 + (s[k] - 48) as u64
        k += 1
    }
    v
}

// The CPU time as the kernel's accounting counts it: utime + stime of
// /proc/self/stat (its 14th and 15th fields, after the command's closing
// parenthesis), ticks of 10 ms (USER_HZ 100), in microseconds.
pub fn stat_cpu_us() -> u64 {
    var b: [u8; 512] = [0; 512]
    let n = proc_self("/proc/self/stat", &mut b)
    var i = n
    while i > 0 && b[i - 1] != 41 {
        i -= 1
    }
    var field: u32 = 2   // after ") ", the state is field 3
    var ticks: u64 = 0
    while i < n {
        if b[i] == 32 {
            field += 1
            if field == 14 || field == 15 {
                ticks += digits(&b[0..n], i + 1)
            }
        }
        i += 1
    }
    ticks * 10_000
}

// The resident set now: VmRSS of /proc/self/status, in KB.
pub fn resident_kb() -> u64 {
    var b: [u8; 2048] = [0; 2048]
    let n = proc_self("/proc/self/status", &mut b)
    let key = "VmRSS:"
    var i: usize = 0
    while i + key.len() <= n {
        if i == 0 || b[i - 1] == 10 {
            var j: usize = 0
            while j < key.len() && b[i + j] == key[j] {
                j += 1
            }
            if j == key.len() {
                var k = i + j
                while k < n && (b[k] == 32 || b[k] == 9) {
                    k += 1
                }
                return digits(&b[0..n], k)
            }
        }
        i += 1
    }
    0
}
