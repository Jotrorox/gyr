// os.sys on Windows (docs/windows.md §5): the names of sys.macos.mt and
// sys.linux.mt over the Windows manifest's kernel32, ws2_32 and bcrypt
// imports (hal.hosts.windows_x86_64). A path crosses as UTF-16, converted
// from the caller's UTF-8 (MultiByteToWideChar); a handle or a socket is a
// Fd's raw i32 (both fit in 32 bits); an error is errno_of's: the POSIX
// error a Win32 or Winsock code means, by Linux's numbers, so that a
// program compares with sys.ENOENT and gets the same lines everywhere. A
// handle is never inherited unless start_process passes it on; a socket
// is non-blocking; there is no SIGPIPE to avoid. What a POSIX call does
// that Win32 does not is made here: pread and pwrite keep the file's
// position, a datagram cut to its buffer is its length (not WSAEMSGSIZE),
// a non-blocking connect under way is EINPROGRESS, a child's exit is a
// wait status (its signal when kill ended it or a fault did).

use hal.host
use hal.host.{Errno, Fd, fd_from_raw, fd_into_raw, fd_raw}

// open(2)'s flags, by Linux's numbers: open turns them into CreateFileW's
// access and disposition.
pub const O_RDONLY: i32 = 0
pub const O_WRONLY: i32 = 1
pub const O_RDWR: i32 = 2
pub const O_CREAT: i32 = 0x40
pub const O_TRUNC: i32 = 0x200
pub const O_APPEND: i32 = 0x400
pub const O_NONBLOCK: i32 = 0x800
pub const O_DIRECTORY: i32 = 0x10000
pub const O_CLOEXEC: i32 = 0x80000

// errno values (errno_of's, Linux's numbers).
pub const ENOENT: i32 = 2
pub const ESRCH: i32 = 3
pub const EINTR: i32 = 4
pub const E2BIG: i32 = 7
pub const EBADF: i32 = 9
pub const ECHILD: i32 = 10
pub const EAGAIN: i32 = 11
pub const ENOMEM: i32 = 12
pub const EACCES: i32 = 13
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

// Clocks: what clock_ns tells apart (QueryPerformanceCounter, the system
// time).
pub const CLOCK_REALTIME: i32 = 0
pub const CLOCK_MONOTONIC: i32 = 1

// A directory entry's kind (the numbers of the other hosts).
pub const DT_DIR: u8 = 4
pub const DT_REG: u8 = 8
pub const DT_LNK: u8 = 10

// CreateFileW's access, sharing, dispositions and flags (winnt.h, fileapi.h).
const GENERIC_READ: u32 = 0x8000_0000
const GENERIC_WRITE: u32 = 0x4000_0000
const FILE_APPEND_DATA: u32 = 0x0004
const FILE_READ_ATTRIBUTES: u32 = 0x0080
const SYNCHRONIZE: u32 = 0x0010_0000
const SHARE_ALL: u32 = 7   // FILE_SHARE_READ | WRITE | DELETE: a file may be removed while open
const CREATE_ALWAYS: u32 = 2
const OPEN_EXISTING: u32 = 3
const OPEN_ALWAYS: u32 = 4
const TRUNCATE_EXISTING: u32 = 5
const FILE_ATTRIBUTE_NORMAL: u32 = 0x80
const FILE_ATTRIBUTE_DIRECTORY: u32 = 0x10
const FILE_ATTRIBUTE_REPARSE_POINT: u32 = 0x400
const FILE_FLAG_BACKUP_SEMANTICS: u32 = 0x0200_0000
const INVALID_ATTRIBUTES: u32 = 0xFFFF_FFFF
const FILE_CURRENT: u32 = 1
const FILE_BEGIN: u32 = 0
const CP_UTF8: u32 = 65001
const MB_ERR_INVALID_CHARS: u32 = 8

// Winsock (winsock2.h).
const AF_INET: i32 = 2
const SOCK_STREAM: i32 = 1
const SOCK_DGRAM: i32 = 2
const IPPROTO_TCP: i32 = 6
const IPPROTO_UDP: i32 = 17
const WSA_FLAG_OVERLAPPED: u32 = 0x01
const WSA_FLAG_NO_HANDLE_INHERIT: u32 = 0x80
const SOL_SOCKET: i32 = 0xFFFF
const SO_ERROR: i32 = 0x1007
const FIONBIO: u32 = 0x8004_667E
const SD_SEND: i32 = 1
const WSAENOTSOCK: i32 = 10038
const WSANOTINITIALISED: i32 = 10093
const WSAEWOULDBLOCK: i32 = 10035
const WSAEMSGSIZE: i32 = 10040

// Processes (processthreadsapi.h, winbase.h).
const STARTF_USESTDHANDLES: u32 = 0x100
const HANDLE_FLAG_INHERIT: u32 = 1
const INFINITE: u32 = 0xFFFF_FFFF
const PROCESS_TERMINATE: u32 = 0x0001
const EVENT_MODIFY_STATE: u32 = 0x0002
const PROCESS_QUERY_LIMITED_INFORMATION: u32 = 0x1000
const CREATE_UNICODE_ENVIRONMENT: u32 = 0x400

// The children start_process made and wait has not reaped: a pid's
// process handle, kept so that its exit code outlives the process, and the
// signal kill ended it with (0: none).
const CHILDREN_MAX: usize = 64

struct ChildRec {
    pid: u32,
    h: i64,
    sig: u8,
}

static var CHILDREN: [ChildRec; 64] = [ChildRec { pid: 0, h: 0, sig: 0 }; 64]
static var WSA_UP: bool = false

// ---- paths ------------------------------------------------------------------

// A path as Windows takes it: UTF-16 and a NUL, at most 1024 units (with
// the room `\*` needs after a directory's).
struct WPath {
    w: [u16; 1030],
}

// The UTF-8 path at p (NUL-terminated, os.sys's CPath) as UTF-16:
// Err(EINVAL) when it is not UTF-8 or too long.
fn wide(p: &u8) -> Result<WPath, Errno> {
    var w = WPath { w: [0; 1030] }
    let n = sys_MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, host.addr_of(p), -1, host.addr_of(&w.w), 1024)
    if n <= 0 {
        return Err(Errno { code: EINVAL })
    }
    Ok(w)
}

// The units before w's NUL.
fn wlen(w: &WPath) -> usize {
    var n: usize = 0
    while n < 1024 && w.w[n] != 0 {
        n += 1
    }
    n
}

// The UTF-16 string at src (NUL-terminated) as UTF-8 into buf, cut to it:
// the bytes.
fn narrow(src: usize, buf: &mut [u8]) -> usize {
    var tmp: [u8; 1100] = [0; 1100]
    let n = sys_WideCharToMultiByte(CP_UTF8, 0, src, -1, host.addr_of(&tmp), 1100, 0, 0)
    if n <= 1 {
        return 0
    }
    var i: usize = 0
    while i < (n - 1) as usize && i < buf.len() {
        buf[i] = tmp[i]
        i += 1
    }
    i
}

fn handle(fd: &Fd) -> i64 { handle_of(fd) }

// ---- files --------------------------------------------------------------------

// path: the first byte of a NUL-terminated UTF-8 path (os.sys's CPath).
pub fn open(path: &u8, flags: i32, mode: u32) -> Result<Fd, Errno> {
    let w = wide(path)?
    let acc = flags & 3
    var access: u32 = if acc == O_RDONLY { GENERIC_READ } else if acc == O_WRONLY { GENERIC_WRITE } else { GENERIC_READ | GENERIC_WRITE }
    if flags & O_APPEND != 0 {
        // append-only access: every write goes at the end, as O_APPEND's
        access = (if acc == O_RDWR { GENERIC_READ } else { 0 }) | FILE_APPEND_DATA | SYNCHRONIZE | FILE_READ_ATTRIBUTES
    }
    let creat = flags & O_CREAT != 0
    let trunc = flags & O_TRUNC != 0
    let disp = if creat && trunc { CREATE_ALWAYS } else if creat { OPEN_ALWAYS } else if trunc { TRUNCATE_EXISTING } else { OPEN_EXISTING }
    let fl = if flags & O_DIRECTORY != 0 { FILE_FLAG_BACKUP_SEMANTICS } else { FILE_ATTRIBUTE_NORMAL }
    let h = sys_CreateFileW(&w.w[0], access, SHARE_ALL, 0, disp, fl, 0)
    if h == -1 {
        let e = sys_GetLastError()
        // a directory opened as a file: EISDIR, as open(2) gives
        if e == 5 {
            let a = sys_GetFileAttributesW(&w.w[0])
            if a != INVALID_ATTRIBUTES && a & FILE_ATTRIBUTE_DIRECTORY != 0 {
                return Err(Errno { code: EISDIR })
            }
        }
        return Err(errno_of(e))
    }
    Ok(fd_from_raw(h as i32))
}

// A socket's read is recv; a file's, a pipe's or a console's ReadFile.
pub fn read(fd: &Fd, buf: &mut [u8]) -> Result<usize, Errno> {
    let n = sys_recv(fd, buf, 0)
    if n >= 0 {
        return Ok(n as usize)
    }
    let e = sys_WSAGetLastError()
    if e != WSAENOTSOCK && e != WSANOTINITIALISED {
        return Err(errno_of(e as u32))
    }
    sys_read(fd, buf)
}

// buf filled from the system's random number generator (BCryptGenRandom
// with the system's preferred one, which cannot fail): std.tls's keys.
pub fn random(buf: &mut [u8]) {
    let _ = sys_BCryptGenRandom(0, buf, 2)   // BCRYPT_USE_SYSTEM_PREFERRED_RNG
}

pub fn write(fd: &Fd, data: &[u8]) -> Result<usize, Errno> {
    let n = sys_send(fd, data, 0)
    if n >= 0 {
        return Ok(n as usize)
    }
    let e = sys_WSAGetLastError()
    if e != WSAENOTSOCK && e != WSANOTINITIALISED {
        return Err(errno_of(e as u32))
    }
    sys_write(fd, data)
}

// The file's position now, and set again (pread and pwrite keep it).
fn position(h: i64) -> i64 {
    var p: i64 = 0
    let _ = sys_SetFilePointerEx(h, 0, host.addr_of(&p), FILE_CURRENT)
    p
}

fn overlapped_at(offset: u64) -> Overlapped {
    Overlapped { internal: 0, internal_high: 0, offset: offset as u32, offset_high: (offset >> 32) as u32, event: 0 }
}

pub fn pread(fd: &Fd, buf: &mut [u8], offset: u64) -> Result<usize, Errno> {
    let h = handle(fd)
    let at = position(h)
    let ov = overlapped_at(offset)
    var got: u32 = 0
    let ok = sys_ReadFile(h, buf, &mut got, host.addr_of(&ov))
    let e = sys_GetLastError()
    let _ = sys_SetFilePointerEx(h, at, 0, FILE_BEGIN)
    if ok == 0 {
        if e == 38 {   // ERROR_HANDLE_EOF: at or past the end
            return Ok(0)
        }
        return Err(errno_of(e))
    }
    Ok(got as usize)
}

pub fn pwrite(fd: &Fd, data: &[u8], offset: u64) -> Result<usize, Errno> {
    let h = handle(fd)
    let at = position(h)
    let ov = overlapped_at(offset)
    var put: u32 = 0
    let ok = sys_WriteFile(h, data, &mut put, host.addr_of(&ov))
    let e = sys_GetLastError()
    let _ = sys_SetFilePointerEx(h, at, 0, FILE_BEGIN)
    if ok == 0 {
        return Err(errno_of(e))
    }
    Ok(put as usize)
}

// A socket is closed by closesocket, anything else by CloseHandle.
pub fn close(fd: Fd) -> Result<(), Errno> {
    let raw = fd_into_raw(fd)
    if raw >= 0 && raw <= 2 {
        return Ok(())   // the standard streams stay
    }
    let f = fd_from_raw(raw)
    let r = sys_closesocket(raw as i64)
    let _ = fd_into_raw(f)
    if r == 0 {
        return Ok(())
    }
    if sys_CloseHandle(raw as i64) == 0 {
        return Err(last_errno())
    }
    Ok(())
}

pub fn fsync(fd: &Fd) -> Result<(), Errno> {
    if sys_FlushFileBuffers(handle(fd)) == 0 {
        return Err(last_errno())
    }
    Ok(())
}

pub fn unlink(path: &u8) -> Result<(), Errno> {
    let w = wide(path)?
    if sys_DeleteFileW(&w.w[0]) == 0 {
        return Err(last_errno())
    }
    Ok(())
}

pub fn mkdir(path: &u8, mode: u32) -> Result<(), Errno> {
    let w = wide(path)?
    if sys_CreateDirectoryW(&w.w[0], 0) == 0 {
        return Err(last_errno())
    }
    Ok(())
}

pub fn rmdir(path: &u8) -> Result<(), Errno> {
    let w = wide(path)?
    if sys_RemoveDirectoryW(&w.w[0]) == 0 {
        return Err(last_errno())
    }
    Ok(())
}

// A socket's reads and writes stop waiting: EAGAIN instead (FIONBIO). A
// pipe or a file has no such mode here; it stays as it is.
pub fn set_nonblocking(fd: &Fd) -> Result<(), Errno> {
    var one: u32 = 1
    let _ = sys_ioctlsocket(fd, FIONBIO, &mut one)
    Ok(())
}

// A pipe: fds[0] its read end, fds[1] its write end, neither inherited.
pub fn pipe(fds: &mut [i32; 2]) -> Result<(), Errno> {
    var r: i64 = 0
    var w: i64 = 0
    if sys_CreatePipe(&mut r, &mut w, 0, 0) == 0 {
        return Err(last_errno())
    }
    fds[0] = r as i32
    fds[1] = w as i32
    Ok(())
}

pub fn file_size(fd: &Fd) -> Result<u64, Errno> {
    var n: i64 = 0
    if sys_GetFileSizeEx(handle(fd), &mut n) == 0 {
        return Err(last_errno())
    }
    Ok(n as u64)
}

// ---- directories ------------------------------------------------------------

// A directory being read: FindFirstFileW's search handle and the entry it
// gave first, which dir_next gives before it asks FindNextFileW.
pub affine struct DirStream {
    h: i64,
    first: bool,
    data: FindData,
}

pub struct DirEnt {
    pub len: usize,
    pub kind: u8,
}

fn find_blank() -> FindData { FindData { attrs: 0, times: [0; 6], size_hi: 0, size_lo: 0, reserved: [0; 2], name: [0; 260], alt: [0; 14] } }

pub fn dir_open(path: &u8) -> Result<DirStream, Errno> {
    var w = wide(path)?
    let a = sys_GetFileAttributesW(&w.w[0])
    if a == INVALID_ATTRIBUTES {
        return Err(last_errno())
    }
    if a & FILE_ATTRIBUTE_DIRECTORY == 0 {
        return Err(Errno { code: ENOTDIR })
    }
    // path\*
    var n = wlen(&w)
    if n > 0 && w.w[n - 1] != 92 && w.w[n - 1] != 47 {
        w.w[n] = 92   // '\'
        n += 1
    }
    w.w[n] = 42   // '*'
    w.w[n + 1] = 0
    var d = DirStream { h: 0, first: true, data: find_blank() }
    let h = sys_FindFirstFileW(&w.w[0], &mut d.data)
    if h == -1 {
        let e = sys_GetLastError()
        if e != 2 {   // ERROR_FILE_NOT_FOUND: no entry at all
            let DirStream { h: _, first: _, data: _ } = d
            return Err(errno_of(e))
        }
        d.first = false
    }
    d.h = h
    Ok(d)
}

// The next entry, its name into name (UTF-8, cut to it): None after the
// last. "." and ".." are entries too (os.dir skips them).
pub fn dir_next(d: &mut DirStream, name: &mut [u8]) -> Result<Option<DirEnt>, Errno> {
    if d.h == -1 {
        return Ok(None)
    }
    if d.first {
        d.first = false
    } else if sys_FindNextFileW(d.h, &mut d.data) == 0 {
        let e = sys_GetLastError()
        if e == 18 {   // ERROR_NO_MORE_FILES
            return Ok(None)
        }
        return Err(errno_of(e))
    }
    let n = narrow(host.addr_of(&d.data.name), name)
    let a = d.data.attrs
    let kind = if a & FILE_ATTRIBUTE_REPARSE_POINT != 0 { DT_LNK } else if a & FILE_ATTRIBUTE_DIRECTORY != 0 { DT_DIR } else { DT_REG }
    Ok(Some(DirEnt { len: n, kind: kind }))
}

pub fn dir_close(d: DirStream) -> Result<(), Errno> {
    let DirStream { h, first: _, data: _ } = d
    if h != -1 && sys_FindClose(h) == 0 {
        return Err(last_errno())
    }
    Ok(())
}

// ---- maps -------------------------------------------------------------------

// len bytes of fd from offset 0 mapped: read-only (writable false) or
// copy-on-write (true). A file mapping, its view, and the mapping's handle
// closed (the view keeps it). Gives the address.
pub fn map(fd: &Fd, len: usize, writable: bool) -> Result<usize, Errno> {
    let prot: u32 = if writable { 0x08 } else { 0x02 }        // PAGE_WRITECOPY, PAGE_READONLY
    let view: u32 = if writable { 0x0001 } else { 0x0004 }    // FILE_MAP_COPY, FILE_MAP_READ
    let m = sys_CreateFileMappingW(handle(fd), 0, prot, 0, 0, 0)
    if m == 0 {
        return Err(last_errno())
    }
    let a = sys_MapViewOfFile(m, view, 0, 0, len)
    let e = sys_GetLastError()
    let _ = sys_CloseHandle(m)
    if a == 0 {
        return Err(errno_of(e))
    }
    Ok(a)
}

pub fn unmap(addr: usize, len: usize) -> Result<(), Errno> {
    if sys_UnmapViewOfFile(addr) == 0 {
        return Err(last_errno())
    }
    Ok(())
}

// len bytes of zeroed memory of this process alone, readable and writable
// (VirtualAlloc, committed): std.gpu's CPU backend's buffers, docs/gpu.md
// §11. unmap_anon gives it back.
pub fn map_anon(len: usize) -> Result<usize, Errno> {
    let a = sys_VirtualAlloc(0, len, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE)
    if a == 0 {
        return Err(last_errno())
    }
    Ok(a)
}

pub fn unmap_anon(addr: usize, len: usize) -> Result<(), Errno> {
    let _ = len
    if sys_VirtualFree(addr, 0, MEM_RELEASE) == 0 {
        return Err(last_errno())
    }
    Ok(())
}

// ---- sockets: IPv4 TCP and UDP ------------------------------------------------

// Winsock started, once (version 2.2).
fn wsa() -> Result<(), Errno> {
    if WSA_UP {
        return Ok(())
    }
    var data: [u8; 512] = [0; 512]
    let r = sys_WSAStartup(0x0202, &mut data)
    if r != 0 {
        return Err(errno_of(r as u32))
    }
    WSA_UP = true
    Ok(())
}

fn wsa_errno() -> Errno { errno_of(sys_WSAGetLastError() as u32) }

// A struct sockaddr_in of addr:port (sin_family little-endian first).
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

pub fn sockaddr_port(b: &[u8; 16]) -> u16 { (b[2] as u16) << 8 | b[3] as u16 }

pub fn sockaddr_ip(b: &[u8; 16]) -> [u8; 4] { [b[4], b[5], b[6], b[7]] }

// A socket, not inherited, non-blocking.
fn socket_of(kind: i32, proto: i32) -> Result<Fd, Errno> {
    wsa()?
    let s = sys_WSASocketW(AF_INET, kind, proto, 0, 0, WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT)
    if s == -1 {
        return Err(wsa_errno())
    }
    let fd = fd_from_raw(s as i32)
    var one: u32 = 1
    if sys_ioctlsocket(&fd, FIONBIO, &mut one) != 0 {
        let e = wsa_errno()
        let _ = sys_closesocket(fd_into_raw(fd) as i64)
        return Err(e)
    }
    Ok(fd)
}

pub fn tcp_socket() -> Result<Fd, Errno> { socket_of(SOCK_STREAM, IPPROTO_TCP) }

pub fn udp_socket() -> Result<Fd, Errno> { socket_of(SOCK_DGRAM, IPPROTO_UDP) }

// What SO_REUSEADDR does on the other hosts (a port bound again while its
// old connections wait out TIME_WAIT) Windows does without it; its own
// SO_REUSEADDR lets a second socket take a port in use, which nothing here
// wants.
pub fn reuse_addr(fd: &Fd) -> Result<(), Errno> { Ok(()) }

pub fn bind(fd: &Fd, addr: &[u8; 16]) -> Result<(), Errno> {
    if sys_bind(fd, addr, 16) != 0 {
        return Err(wsa_errno())
    }
    Ok(())
}

pub fn listen(fd: &Fd, backlog: i32) -> Result<(), Errno> {
    if sys_listen(fd, backlog) != 0 {
        return Err(wsa_errno())
    }
    Ok(())
}

// A connection the listener has queued, non-blocking (as its listener)
// and not inherited.
pub fn accept(fd: &Fd) -> Result<Fd, Errno> {
    let s = sys_accept(fd, 0, 0)
    if s == -1 {
        return Err(wsa_errno())
    }
    let c = fd_from_raw(s as i32)
    var one: u32 = 1
    let _ = sys_ioctlsocket(&c, FIONBIO, &mut one)
    Ok(c)
}

// Starts connecting: Ok, or Err(EINPROGRESS) on a non-blocking socket
// (Winsock's WSAEWOULDBLOCK).
pub fn connect(fd: &Fd, addr: &[u8; 16]) -> Result<(), Errno> {
    if sys_connect(fd, addr, 16) != 0 {
        let e = sys_WSAGetLastError()
        if e == WSAEWOULDBLOCK {
            return Err(Errno { code: EINPROGRESS })
        }
        return Err(errno_of(e as u32))
    }
    Ok(())
}

// The error a non-blocking connect ended with (SO_ERROR): 0 when made.
pub fn socket_error(fd: &Fd) -> i32 {
    var v: i32 = 0
    var len: i32 = 4
    if sys_getsockopt(fd, SOL_SOCKET, SO_ERROR, &mut v, &mut len) != 0 {
        return wsa_errno().code
    }
    errno_of(v as u32).code
}

pub fn local_addr(fd: &Fd, out: &mut [u8; 16]) -> Result<(), Errno> {
    var len: i32 = 16
    if sys_getsockname(fd, out, &mut len) != 0 {
        return Err(wsa_errno())
    }
    Ok(())
}

pub fn shutdown_write(fd: &Fd) -> Result<(), Errno> {
    if sys_shutdown(fd, SD_SEND) != 0 {
        return Err(wsa_errno())
    }
    Ok(())
}

// A connected socket's write: a closed peer is ECONNRESET or EPIPE.
pub fn send(fd: &Fd, data: &[u8]) -> Result<usize, Errno> {
    let n = sys_send(fd, data, 0)
    if n < 0 {
        return Err(wsa_errno())
    }
    Ok(n as usize)
}

// A datagram to addr (a struct sockaddr_in).
pub fn send_to(fd: &Fd, data: &[u8], addr: &[u8; 16]) -> Result<usize, Errno> {
    let n = sys_sendto(fd, data, 0, host.addr_of(addr), 16)
    if n < 0 {
        return Err(wsa_errno())
    }
    Ok(n as usize)
}

// A datagram into buf, its sender into peer: the bytes it held, cut to
// buf (Winsock gives WSAEMSGSIZE for a cut one, with the buffer filled).
pub fn recv_from(fd: &Fd, buf: &mut [u8], peer: &mut [u8; 16]) -> Result<usize, Errno> {
    var len: i32 = 16
    let n = sys_recvfrom(fd, buf, 0, host.addr_of(peer), host.addr_of(&len))
    if n < 0 {
        let e = sys_WSAGetLastError()
        if e == WSAEMSGSIZE {
            return Ok(buf.len())
        }
        return Err(errno_of(e as u32))
    }
    Ok(n as usize)
}

// ---- processes ----------------------------------------------------------------

// The C string at p (one of argv's) appended to cmd as one argument of a
// Windows command line, quoted as CommandLineToArgvW and the C runtime
// read it back: in double quotes when it is empty or holds a blank or a
// quote, a quote escaped by a backslash and the backslashes before a quote
// (or the closing one) doubled. Gives cmd's new length, or None when it
// does not fit.
fn quote_arg(cmd: &mut [u8; 8192], at: usize, p: usize) -> Option<usize> {
    var n: usize = 0
    var plain = true
    while host.mem_u8(p + n) != 0 {
        let c = host.mem_u8(p + n)
        if c == 32 || c == 9 || c == 34 || c == 10 || c == 11 {
            plain = false
        }
        n += 1
    }
    if n == 0 {
        plain = false
    }
    var o = at
    if o + 2 * n + 4 >= 8192 {
        return None
    }
    if plain {
        var i: usize = 0
        while i < n {
            cmd[o] = host.mem_u8(p + i)
            o += 1
            i += 1
        }
        return Some(o)
    }
    cmd[o] = 34
    o += 1
    var i: usize = 0
    var bs: usize = 0
    while i < n {
        let c = host.mem_u8(p + i)
        if c == 92 {
            bs += 1
        } else {
            if c == 34 {
                var k: usize = 0
                while k < bs + 1 {
                    cmd[o] = 92
                    o += 1
                    k += 1
                }
            }
            bs = 0
        }
        cmd[o] = c
        o += 1
        i += 1
    }
    var k: usize = 0
    while k < bs {
        cmd[o] = 92
        o += 1
        k += 1
    }
    cmd[o] = 34
    o += 1
    Some(o)
}

fn std_handle(fd: i32, which: i32) -> i64 {
    if fd >= 0 {
        let f = fd_from_raw(fd)
        let h = handle_of(&f)
        let _ = fd_into_raw(f)
        h
    } else {
        sys_GetStdHandle(which)
    }
}

// Starts the program at path with argv (the address of a NULL-terminated
// array of string addresses; argument 0 is path) as its command line;
// envp is not used: the child gets this program's environment, as on the
// other hosts. stdin, stdout and stderr are handles the child gets as its
// standard ones (-1: this program's), inherited for the call alone. The
// program is found as CreateProcessW finds the command line's first word
// (the directory of this program, the system's, then PATH, with .exe
// added). Gives the child's process id; its process handle is kept for
// waitpid.
pub fn start_process(path: &u8, argv: usize, envp: usize, stdin: i32, stdout: i32, stderr: i32) -> Result<i32, Errno> {
    var slot: usize = 0
    while slot < CHILDREN_MAX && CHILDREN[slot].pid != 0 {
        slot += 1
    }
    if slot == CHILDREN_MAX {
        return Err(Errno { code: 11 })   // EAGAIN: too many children not waited for
    }
    var cmd: [u8; 8192] = [0; 8192]
    var o: usize = 0
    var k: usize = 0
    loop {
        let p = host.mem_word(argv + k * 8)
        if p == 0 {
            break
        }
        if k > 0 {
            cmd[o] = 32
            o += 1
        }
        o = match quote_arg(&mut cmd, o, p) {
            Some(x) => x,
            None => return Err(Errno { code: E2BIG }),
        }
        k += 1
    }
    cmd[o] = 0
    var wcmd: [u16; 8192] = [0; 8192]
    if sys_MultiByteToWideChar(CP_UTF8, 0, host.addr_of(&cmd), -1, host.addr_of(&wcmd), 8192) <= 0 {
        return Err(Errno { code: EINVAL })
    }
    let hin = std_handle(stdin, -10)
    let hout = std_handle(stdout, -11)
    let herr = std_handle(stderr, -12)
    let _ = sys_SetHandleInformation(hin, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)
    let _ = sys_SetHandleInformation(hout, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)
    let _ = sys_SetHandleInformation(herr, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT)
    let si = StartupInfo { cb: 104, reserved: 0, desktop: 0, title: 0, x: 0, y: 0, xsize: 0, ysize: 0, xchars: 0, ychars: 0, fill: 0, flags: STARTF_USESTDHANDLES, show: 0, reserved2: 0, reserved3: 0, stdin: hin, stdout: hout, stderr: herr }
    var pi = ProcessInfo { process: 0, thread: 0, pid: 0, tid: 0 }
    let ok = sys_CreateProcessW(0, &mut wcmd[0], 0, 0, 1, CREATE_UNICODE_ENVIRONMENT, 0, 0, &si, &mut pi)
    let e = sys_GetLastError()
    // what this program opened stops being inherited again
    if stdin >= 3 { let _ = sys_SetHandleInformation(hin, HANDLE_FLAG_INHERIT, 0) }
    if stdout >= 3 { let _ = sys_SetHandleInformation(hout, HANDLE_FLAG_INHERIT, 0) }
    if stderr >= 3 { let _ = sys_SetHandleInformation(herr, HANDLE_FLAG_INHERIT, 0) }
    if ok == 0 {
        return Err(errno_of(e))
    }
    let _ = sys_CloseHandle(pi.thread)
    CHILDREN[slot] = ChildRec { pid: pi.pid, h: pi.process, sig: 0 }
    Ok(pi.pid as i32)
}

fn child_of(pid: i32) -> usize {
    var i: usize = 0
    while i < CHILDREN_MAX {
        if CHILDREN[i].pid != 0 && CHILDREN[i].pid == pid as u32 {
            return i
        }
        i += 1
    }
    CHILDREN_MAX
}

// The signal an exception code stands for (as the runtime's fault ends a
// Mote program: 128 + it), 0 for an exit.
fn signal_of(code: u32) -> i32 {
    match code {
        0xC000_0005 => 11,   // access violation: SIGSEGV
        0xC000_00FD => 11,   // stack overflow
        0xC000_001D => 4,    // illegal instruction: SIGILL
        0xC000_0096 => 4,
        0xC000_0094 => 8,    // integer division by zero: SIGFPE
        0xC000_0095 => 8,
        0x8000_0003 => 5,    // breakpoint: SIGTRAP
        0xC000_013A => 2,    // STATUS_CONTROL_C_EXIT: SIGINT
        _ => 0,
    }
}

// Waits for the child pid to end: a wait status, as waitpid(2) makes it
// (the exit code's low byte << 8, or the signal: kill's, or a fault's).
pub fn waitpid(pid: i32) -> Result<i32, Errno> {
    let i = child_of(pid)
    var h: i64 = 0
    var sig: u8 = 0
    if i < CHILDREN_MAX {
        h = CHILDREN[i].h
        sig = CHILDREN[i].sig
    } else {
        h = sys_OpenProcess(SYNCHRONIZE | PROCESS_QUERY_LIMITED_INFORMATION, 0, pid as u32)
        if h == 0 {
            return Err(Errno { code: ECHILD })
        }
    }
    let _ = sys_WaitForSingleObject(h, INFINITE)
    var code: u32 = 0
    let _ = sys_GetExitCodeProcess(h, &mut code)
    let _ = sys_CloseHandle(h)
    if i < CHILDREN_MAX {
        CHILDREN[i] = ChildRec { pid: 0, h: 0, sig: 0 }
    }
    if sig != 0 {
        return Ok(sig as i32)
    }
    let s = signal_of(code)
    if s != 0 {
        return Ok(s)
    }
    Ok(((code & 0xFF) << 8) as i32)
}

// ---- signals --------------------------------------------------------------------

pub fn getpid() -> i32 { sys_GetCurrentProcessId() as i32 }

// The console control event a signal stands for (the manifest's SIGNALS).
fn event_of(sig: u8) -> u32 {
    if sig == SIGBREAK { CTRL_BREAK_EVENT } else if sig == SIGTERM { CTRL_CLOSE_EVENT } else { CTRL_C_EVENT }
}

// The name of process pid's event for sig, Local\mote-signal-PPPPPPPP-NN
// (the id in 8 hex digits, the signal in 2 decimal ones), which the
// runtime makes for each signal a program handles (docs/windows.md §4.4).
fn signal_event_name(pid: i32, sig: u8, out: &mut [u16; 32]) {
    let prefix = "Local\\mote-signal-"
    var i: usize = 0
    for c in prefix {
        out[i] = c as u16
        i += 1
    }
    var k: u32 = 0
    while k < 8 {
        let d = ((pid as u32) >> (28 - 4 * k)) & 15
        out[i] = if d < 10 { (0x30 + d) as u16 } else { (0x41 + d - 10) as u16 }
        i += 1
        k += 1
    }
    out[i] = 0x2d
    out[i + 1] = (0x30 + sig / 10) as u16
    out[i + 2] = (0x30 + sig % 10) as u16
    out[i + 3] = 0
}

// To this process: its handler (the runtime's console handler, on a thread
// of its own as Windows runs it, waited for), or, with none, the end a
// POSIX default gives, status 128 + sig. To the process group, pid 0: the
// console's control event (GenerateConsoleCtrlEvent: SIGINT is Ctrl+C,
// SIGBREAK Ctrl+Break) to every process attached to this console, this
// one too; SIGTERM, the console's close, is no event a program can send:
// EINVAL. To another process: when it handles sig (a Mote program's
// runtime made its event), the event set, and its handler runs there; else
// the process ended (TerminateProcess with status 128 + sig, POSIX's
// default), its wait status that signal when it is this program's child
// (docs/windows.md §5.5).
pub fn kill(pid: i32, sig: u8) -> Result<(), Errno> {
    if pid == 0 {
        if sig != SIGINT && sig != SIGBREAK {
            return Err(Errno { code: EINVAL })
        }
        if sys_GenerateConsoleCtrlEvent(event_of(sig), 0) == 0 {
            return Err(last_errno())
        }
        return Ok(())
    }
    if pid == getpid() {
        if CTRL_HANDLER == 0 {
            host.exit(128 + sig as i32)
        }
        let t = sys_CreateThread(0, 0, CTRL_HANDLER, event_of(sig) as usize, 0, 0)
        if t == 0 {
            return Err(last_errno())
        }
        let _ = sys_WaitForSingleObject(t, INFINITE)
        let _ = sys_CloseHandle(t)
        return Ok(())
    }
    var name: [u16; 32] = [0; 32]
    signal_event_name(pid, sig, &mut name)
    let ev = sys_OpenEventW(EVENT_MODIFY_STATE, 0, &name[0])
    if ev != 0 {
        let ok = sys_SetEvent(ev)
        let e = sys_GetLastError()
        let _ = sys_CloseHandle(ev)
        if ok == 0 {
            return Err(errno_of(e))
        }
        return Ok(())
    }
    let i = child_of(pid)
    var h: i64 = 0
    if i < CHILDREN_MAX {
        h = CHILDREN[i].h
    } else {
        h = sys_OpenProcess(PROCESS_TERMINATE, 0, pid as u32)
        if h == 0 {
            return Err(Errno { code: ESRCH })
        }
    }
    let ok = sys_TerminateProcess(h, 128 + sig as u32)
    let e = sys_GetLastError()
    if i < CHILDREN_MAX {
        if ok != 0 && CHILDREN[i].sig == 0 {
            CHILDREN[i].sig = sig
        }
    } else {
        let _ = sys_CloseHandle(h)
    }
    if ok == 0 {
        return Err(errno_of(e))
    }
    Ok(())
}

// Signals are no interrupts of this thread on Windows: the runtime runs a
// handler on a thread of its own, and its lock (hal.cpu.cli/sei) is what
// keeps it out of a masked section (docs/windows.md §4.4). These are for
// the POSIX hosts' sources; here there is nothing to block.
pub fn block_signals(set: u64) -> u64 { 0 }

pub fn unblock_signals(set: u64) {}

// ---- clocks, sleep, CPU time ----------------------------------------------------

static var QPF: i64 = 0

pub fn clock_ns(clock: i32) -> u64 {
    if clock == CLOCK_REALTIME {
        // 100 ns since 1601: since 1970, in ns
        var ft: u64 = 0
        sys_GetSystemTimePreciseAsFileTime(&mut ft)
        return (ft - 116_444_736_000_000_000) * 100
    }
    if QPF == 0 {
        var f: i64 = 0
        let _ = sys_QueryPerformanceFrequency(&mut f)
        QPF = f
    }
    var c: i64 = 0
    let _ = sys_QueryPerformanceCounter(&mut c)
    let f = QPF as u64
    let t = c as u64
    (t / f) * 1_000_000_000 + (t % f) * 1_000_000_000 / f
}

// The thread asleep for ns, rounded up to Sleep's milliseconds.
pub fn sleep_ns(ns: u64) {
    var ms = (ns + 999_999) / 1_000_000
    while ms > 0 {
        let step: u64 = if ms > 0x7FFF_FFFF { 0x7FFF_FFFF } else { ms }
        sys_Sleep(step as u32)
        ms -= step
    }
}

// The CPU time the process has used, user and system, in microseconds
// (GetProcessTimes, in 100 ns).
pub fn cpu_time_us() -> u64 {
    var c: u64 = 0
    var x: u64 = 0
    var k: u64 = 0
    var u: u64 = 0
    let _ = sys_GetProcessTimes(sys_GetCurrentProcess(), &mut c, &mut x, &mut k, &mut u)
    (k + u) / 10
}

// The CPU time as the system's accounting counts it: GetProcessTimes's.
pub fn stat_cpu_us() -> u64 { cpu_time_us() }

// The resident set now: the working set (K32GetProcessMemoryInfo), in KB.
pub fn resident_kb() -> u64 {
    var m = MemoryCounters { cb: 72, faults: 0, peak_ws: 0, ws: 0, quota: [0; 4], pagefile: 0, peak_pagefile: 0 }
    let _ = sys_K32GetProcessMemoryInfo(sys_GetCurrentProcess(), &mut m, 72)
    m.ws as u64 / 1024
}

// ---- a socket pair (thread.blocking's pipe on Windows) ----------------------

// Two connected TCP sockets on 127.0.0.1: fds[0] the read end,
// non-blocking, which the IOCP source can wait on (a pipe it cannot);
// fds[1] the write end, blocking and not overlapped, so that the runtime's
// WriteFile at a thread's end writes it (docs/windows.md §4.6).
pub fn socket_pair(fds: &mut [i32; 2]) -> Result<(), Errno> {
    let l = tcp_socket()?
    var sa: [u8; 16] = [0; 16]
    sockaddr_in([127, 0, 0, 1], 0, &mut sa)
    match pair_listen(&l, &mut sa) {
        Ok(_) => {}
        Err(e) => {
            let _ = close(l)
            return Err(e)
        }
    }
    let w = sys_WSASocketW(AF_INET, SOCK_STREAM, IPPROTO_TCP, 0, 0, WSA_FLAG_NO_HANDLE_INHERIT)
    if w == -1 {
        let e = wsa_errno()
        let _ = close(l)
        return Err(e)
    }
    let wf = fd_from_raw(w as i32)
    if sys_connect(&wf, &sa, 16) != 0 {
        let e = wsa_errno()
        let _ = close(wf)
        let _ = close(l)
        return Err(e)
    }
    // the connection is queued: the listener is non-blocking, so wait for it
    loop {
        match accept(&l) {
            Ok(r) => {
                let _ = close(l)
                fds[0] = fd_into_raw(r)
                fds[1] = fd_into_raw(wf)
                return Ok(())
            }
            Err(e) => {
                if e.code != EAGAIN {
                    let _ = close(wf)
                    let _ = close(l)
                    return Err(e)
                }
                var p = PollFd { fd: fd_raw(&l) as i64, events: 0x0100, revents: 0 }
                let _ = sys_WSAPoll(&mut p, 1, 1000)
            }
        }
    }
}

fn pair_listen(l: &Fd, sa: &mut [u8; 16]) -> Result<(), Errno> {
    bind(l, sa)?
    listen(l, 1)?
    local_addr(l, sa)
}
