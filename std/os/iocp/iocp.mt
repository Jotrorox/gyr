// os.iocp: Windows's I/O completion port as os.wake's WakeSource
// (docs/windows.md §5.2). The executor sleeps in one
// GetQueuedCompletionStatusEx on the port, its timeout the timer queue's
// next deadline, and every completion it takes completes its operation.
//
// What a task waits for is readiness, as on kqueue and epoll: std.os makes
// its non-blocking calls itself and, on WSAEWOULDBLOCK, arms the socket.
// Winsock has no readiness call that completes on a port, but the driver
// under it, AFD, has: IOCTL_AFD_POLL on a handle of \Device\Afd associated
// with the port completes, through the port, when the socket allows what
// was asked (data or a connection to take, room to send, the connection
// made, failed, reset or closed). It is how libuv, mio and wepoll wait for
// sockets on Windows. Each poll is issued by NtDeviceIoControlFile with
// the operation's user data as its APC context, which the port gives back
// as the completion's OVERLAPPED pointer: the waiting task's waker crosses
// the kernel in it. The poll's IO_STATUS_BLOCK and AFD_POLL_INFO are the
// kernel's until it completes: one of each per slot of os.wake's table, in
// statics. A cancelled poll still completes (STATUS_CANCELLED): cancel
// takes completions until its own has come, so a slot is never completed
// by a stale one.
//
// A program that handles signals has its handlers run by the runtime on a
// thread Windows makes (docs/windows.md §4.4), which takes the handlers'
// lock (hal.cpu.cli's) and then posts a completion of no operation to the
// port in hal.hosts.windows_x86_64.WAKE_PORT: the executor waits with the
// lock held (its masked section) and lets it go for the wait alone, so a
// signal that came between the executor's test of its mask and the wait
// has its handler run then and its completion in the port, and the wait
// returns at once.

use hal.cpu
use hal.host
use hal.host.Errno
use os.wake
use os.wake.{Interest, Io}

const AFD_POLL_RECEIVE: u32 = 0x0001
const AFD_POLL_SEND: u32 = 0x0004
const AFD_POLL_DISCONNECT: u32 = 0x0008
const AFD_POLL_ABORT: u32 = 0x0010
const AFD_POLL_LOCAL_CLOSE: u32 = 0x0020
const AFD_POLL_ACCEPT: u32 = 0x0080
const AFD_POLL_CONNECT_FAIL: u32 = 0x0100
const IOCTL_AFD_POLL: u32 = 0x0001_2024
const STATUS_PENDING: i64 = 0x103
const SYNCHRONIZE: u32 = 0x0010_0000
const FILE_SHARE_RW: u32 = 3
const FILE_OPEN: u32 = 1
const FILE_SKIP_SET_EVENT_ON_HANDLE: u8 = 2
const INFINITE: u32 = 0xFFFF_FFFF
const POLLRDNORM: i16 = 0x0100
const POLLWRNORM: i16 = 0x0010
const WAIT_SLOT: usize = 12288   // wait_fd's poll (no slot of the table)

// A wait with no deadline still ends after a day, and the executor goes
// round again.
const LONGEST_MS: i64 = 86_400_000

// The completions one wait takes at most.
const BATCH: usize = 128

pub struct Iocp {
    port: i64,
    afd: i64,
}

pub const EMPTY: Iocp = Iocp { port: 0, afd: 0 }

// One poll: its IO_STATUS_BLOCK, then its AFD_POLL_INFO (the timeout, one
// handle, not exclusive; the socket, the events asked for and, when it
// completes, those that came) — 48 bytes the kernel owns while it is in
// flight.
struct Poll c {
    status: i64,
    info: usize,
    timeout: i64,
    n: u32,
    exclusive: u32,
    socket: i64,
    events: u32,
    result: i32,
}

const POLL0: Poll = Poll { status: 0, info: 0, timeout: 0, n: 0, exclusive: 0, socket: 0, events: 0, result: 0 }

static var POLLS: [Poll; 12289] = [POLL0; 12289]

fn events_of(i: Interest) -> u32 {
    let always = AFD_POLL_DISCONNECT | AFD_POLL_ABORT | AFD_POLL_LOCAL_CLOSE | AFD_POLL_CONNECT_FAIL
    match i {
        Interest.Read => AFD_POLL_RECEIVE | AFD_POLL_ACCEPT | always,
        Interest.Write => AFD_POLL_SEND | always,
    }
}

fn status_errno(st: i32) -> Errno { errno_of(sys_RtlNtStatusToDosError(st)) }

// The port, and \Device\Afd opened and associated with it (key 1).
pub fn open(k: &mut Iocp) -> Result<(), Errno> {
    if k.port != 0 {
        return Ok(())
    }
    let p = sys_CreateIoCompletionPort(-1, 0, 0, 1)
    if p == 0 {
        return Err(last_errno())
    }
    // "\Device\Afd\Mote": the name after \Device\Afd is the endpoint's
    // and arbitrary
    let name: [u16; 16] = [92, 68, 101, 118, 105, 99, 101, 92, 65, 102, 100, 92, 77, 111, 116, 101]
    let us = UnicodeString { len: 32, max: 32, buf: host.addr_of(&name) }
    let oa = ObjectAttributes { len: 48, root: 0, name: host.addr_of(&us), attrs: 0, sd: 0, qos: 0 }
    var iosb = IoStatus { status: 0, info: 0 }
    var h: i64 = 0
    let st = sys_NtCreateFile(&mut h, SYNCHRONIZE, &oa, &mut iosb, 0, 0, FILE_SHARE_RW, FILE_OPEN, 0, 0, 0)
    if st != 0 {
        let _ = sys_CloseHandle(p)
        return Err(status_errno(st))
    }
    if sys_CreateIoCompletionPort(h, p, 1, 0) == 0 {
        let e = last_errno()
        let _ = sys_CloseHandle(h)
        let _ = sys_CloseHandle(p)
        return Err(e)
    }
    let _ = sys_SetFileCompletionNotificationModes(h, FILE_SKIP_SET_EVENT_ON_HANDLE)
    k.port = p
    k.afd = h
    WAKE_PORT = p
    Ok(())
}

fn slot_of(ud: u64) -> usize {
    if ud == wake.WAIT_FD { WAIT_SLOT } else { ((ud >> 8) as usize) - 1 }
}

// One poll of fd for interest, completing ud's operation.
pub fn arm(k: &mut Iocp, fd: i32, interest: Interest, ud: u64) -> Result<(), Errno> {
    open(k)?
    let s = slot_of(ud)
    POLLS[s] = Poll { status: STATUS_PENDING, info: 0, timeout: 0x7FFF_FFFF_FFFF_FFFF, n: 1, exclusive: 0, socket: fd as i64, events: events_of(interest), result: 0 }
    let info = host.addr_of(&POLLS[s].timeout)
    let st = sys_NtDeviceIoControlFile(k.afd, 0, 0, ud as usize, host.addr_of(&POLLS[s]), IOCTL_AFD_POLL, info, 32, info, 32)
    if st != 0 && st as i64 != STATUS_PENDING {
        return Err(status_errno(st))
    }
    Ok(())
}

pub fn submit(k: &mut Iocp, io: &Io, ud: u64) -> Result<(), Errno> { wake.no_ring() }

// ud's poll cancelled, and the port's completions taken (each completing
// its own operation) until the cancelled one's has come.
pub fn cancel(k: &mut Iocp, fd: i32, interest: Interest, ud: u64) {
    let s = slot_of(ud)
    var out = IoStatus { status: 0, info: 0 }
    let _ = sys_NtCancelIoFileEx(k.afd, host.addr_of(&POLLS[s]), &mut out)
    var evs: [OverlappedEntry; 128] = [OverlappedEntry { key: 0, ovl: 0, internal: 0, bytes: 0 }; 128]
    loop {
        var n: u32 = 0
        if sys_GetQueuedCompletionStatusEx(k.port, &mut evs, 128, &mut n, INFINITE, 0) == 0 {
            return
        }
        var found = false
        var j: usize = 0
        while j < n as usize && j < BATCH {
            let u = evs[j].ovl as u64
            if u == ud {
                found = true
            } else if u != 0 {
                wake.complete(u, 0)
            }
            j += 1
        }
        if found {
            return
        }
    }
}

pub fn wait(k: &mut Iocp, timeout_us: i64) {
    if open(k).is_err() {
        return
    }
    let ms: u32 = if timeout_us < 0 { LONGEST_MS as u32 } else if (timeout_us + 999) / 1000 >= LONGEST_MS { LONGEST_MS as u32 } else { ((timeout_us + 999) / 1000) as u32 }
    var evs: [OverlappedEntry; 128] = [OverlappedEntry { key: 0, ovl: 0, internal: 0, bytes: 0 }; 128]
    var n: u32 = 0
    let sigs = host.HANDLED != 0
    if sigs {
        cpu.sei()   // the handlers' lock let go for the wait alone
    }
    let ok = sys_GetQueuedCompletionStatusEx(k.port, &mut evs, 128, &mut n, ms, 0)
    if sigs {
        cpu.cli()
    }
    if ok == 0 {
        return   // WAIT_TIMEOUT: the deadline came
    }
    var j: usize = 0
    while j < n as usize && j < BATCH {
        let u = evs[j].ovl as u64
        if u != 0 {
            wake.complete(u, 0)   // 0: a handler's post, no operation
        }
        j += 1
    }
}

// Blocks until fd allows interest, with no executor: WSAPoll on the one
// socket.
pub fn wait_fd(k: &mut Iocp, fd: i32, interest: Interest) -> Result<(), Errno> {
    let ev: i16 = match interest {
        Interest.Read => POLLRDNORM,
        Interest.Write => POLLWRNORM,
    }
    var p = PollFd { fd: fd as i64, events: ev, revents: 0 }
    loop {
        let r = sys_WSAPoll(&mut p, 1, -1)
        if r > 0 {
            return Ok(())
        }
        if r < 0 {
            return Err(errno_of(sys_WSAGetLastError() as u32))
        }
    }
}
