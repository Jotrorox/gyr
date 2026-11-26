// os.wake: the executor's wake source (docs/os.md §3, docs/exec.md §16).
// When no task is ready, the host's full executor blocks here until an
// operation a task started completes or the timer queue's next deadline
// comes, so an idle program uses no CPU. Each operating system gives
// implementations of WakeSource, its type named Source in its file of
// this module: macOS's kqueue (os.kqueue, source.macos.mt), Linux's
// io_uring (os.uring) and its fallback epoll (os.epoll), one of the two
// chosen when the program is built (source.linux.mt, hal.host.wake_ring:
// the host manifest's first wake kind, or [target] wake / --wake).
// Dispatch is static (docs/bytes.md §6.1): the executor's calls go through
// generic functions bound by the trait, so a Source that lacks a method is
// a type error.
//
// An operation is a slot of the table below (OPS_MAX of them), its user
// data `(slot + 1) << 8 | (waker + 1)`: the task that waits parks with its
// waker in the user-data field the kernel gives back. Two shapes share it:
//
// - readiness (kqueue, epoll; io_uring's POLL_ADD for what stays a
//   readiness wait): the task tries its call (non-blocking), and on
//   EAGAIN arms the descriptor (`ready`), the readiness completes the
//   slot, and the task tries again;
// - completion (io_uring): the task submits the call itself (`io`) and
//   its completion's result is the call's.
//
// A completion marks its slot done and sets the waker's ready bit; the
// task, polled, finds its own slot done (or not: a pool's instances share
// one waker) and goes on. An operation is an affine Op while it is in
// flight: a task cancelled meanwhile closes it, and its closer cancels
// the operation in the kernel and, for io_uring, waits until the kernel
// is done with it, so a buffer the call writes is never written after
// its task is gone. Where no executor runs (a plain fn main, a test:
// `.block()`), a wait is on the spot (wait_fd) and nothing is submitted.

use exec.event
use hal.host
use hal.host.{Errno, Fd, STDERR_RAW, fd_from_raw, fd_into_raw, fd_raw}

// What a task waits for a descriptor to allow.
pub enum Interest { Read, Write }

// A call for a completion source to make (io_uring's SQE): the opcode
// (IO_*), the descriptor, an address and a length (a buffer, a sockaddr),
// an offset, and the opcode's flags.
pub struct Io {
    pub op: u8,
    pub fd: i32,
    pub addr: usize,
    pub len: u32,
    pub off: u64,
    pub flags: u32,
}

// io_uring's opcodes (include/uapi/linux/io_uring.h) that std.os submits.
pub const IO_ACCEPT: u8 = 13
pub const IO_CONNECT: u8 = 16
pub const IO_READ: u8 = 22
pub const IO_WRITE: u8 = 23
pub const IO_SEND: u8 = 26
pub const IO_RECV: u8 = 27

pub trait WakeSource {
    // Opens the source (once; again does nothing).
    fn open(&mut self) -> Result<(), Errno>
    // Arms fd for one readiness of interest, completing the operation of
    // user data ud when it comes.
    fn arm(&mut self, fd: i32, interest: Interest, ud: u64) -> Result<(), Errno>
    // Submits io, completing the operation of user data ud with its
    // result (a completion source; a readiness source refuses: ENOSYS).
    fn submit(&mut self, io: &Io, ud: u64) -> Result<(), Errno>
    // The operation of user data ud (armed or submitted on fd) is
    // cancelled: when this returns, the kernel completes it no more and
    // touches none of its memory.
    fn cancel(&mut self, fd: i32, interest: Interest, ud: u64)
    // Blocks until an operation completes or timeout_us passes (-1: no
    // limit), and completes (`complete`) every one that came.
    fn wait(&mut self, timeout_us: i64)
    // Blocks until fd allows interest, with no executor.
    fn wait_fd(&mut self, fd: i32, interest: Interest) -> Result<(), Errno>
}

// The most operations in flight at once; one more is Err(EMFILE).
pub const OPS_MAX: usize = 12288

// The user data of wait_fd's arm (no slot, no waker).
pub const WAIT_FD: u64 = 0x4000_0000_0000_0000

const EMFILE: i32 = 24
const ENOSYS: i32 = 38
const FREE: u8 = 0
const FLIGHT: u8 = 1
const DONE: u8 = 2

static var SOURCE: Source = EMPTY

// The table: each slot's state and result, the free list (a slot plus
// one, 0 the end) and the slots used so far, the operations in flight.
static var STATE: [u8; 12288] = [0; 12288]
static var RES: [i32; 12288] = [0; 12288]
static var NEXT: [u16; 12288] = [0; 12288]
static var FREE_AT: u32 = 0
static var USED: u32 = 0
static var FLYING: u32 = 0
static var FD_READY: bool = false

// An operation in flight: its user data, its descriptor, and what it
// waits for (0 readable, 1 writable, 2 a submitted call).
pub affine struct Op {
    ud: u64,
    fd: i32,
    kind: u8,
}

fn open_on<W: WakeSource>(w: &mut W) -> Result<(), Errno> { w.open() }
fn arm_on<W: WakeSource>(w: &mut W, fd: i32, interest: Interest, ud: u64) -> Result<(), Errno> { w.arm(fd, interest, ud) }
fn submit_on<W: WakeSource>(w: &mut W, io: &Io, ud: u64) -> Result<(), Errno> { w.submit(io, ud) }
fn cancel_on<W: WakeSource>(w: &mut W, fd: i32, interest: Interest, ud: u64) { w.cancel(fd, interest, ud) }
fn wait_on<W: WakeSource>(w: &mut W, timeout_us: i64) { w.wait(timeout_us) }
fn wait_fd_on<W: WakeSource>(w: &mut W, fd: i32, interest: Interest) -> Result<(), Errno> { w.wait_fd(fd, interest) }

// The executor's start (exec.full's clock_start): the source opened. A
// host that cannot open one cannot run the executor: the process ends.
pub fn start() {
    match open_on(&mut SOURCE) {
        Ok(_) => {}
        Err(_) => host_fail(),
    }
}

fn host_fail() {
    let e = fd_from_raw(STDERR_RAW)
    if host.wake_ring() {
        // never a silent fallback to epoll (docs/os.md §3.4)
        let _ = sys_write(&e, "mote: io_uring_setup failed: this kernel or its seccomp profile refuses io_uring (build with --wake epoll for the fallback)\n")
    } else {
        let _ = sys_write(&e, "mote: the executor's wake source could not be opened\n")
    }
    let _ = fd_into_raw(e)
    host.exit(71)
}

// Whether an operation is in flight: with none, and no deadline queued,
// nothing can make a task ready again (docs/exec.md §16).
pub fn armed() -> bool { FLYING > 0 }

// Blocks until an operation completes or timeout_us passes (-1: no
// limit); the tasks that waited for them are ready.
pub fn wait(timeout_us: i64) { wait_on(&mut SOURCE, timeout_us) }

// fd is being closed. Nothing is in flight on it: the task that waited
// for it holds its handle, and a task cancelled while it waited closed
// its Op first (the kernel drops a closed descriptor's registrations). A
// handle's closer calls it all the same, where a source would need it.
pub fn disarm(fd: &Fd) {}

// The source's completion of the operation of user data ud, with res (a
// readiness source's 0; a call's result, or −errno): its slot done, its
// waker's ready bit set. User data 0 is no operation of the table (a
// timeout, a cancel).
pub fn complete(ud: u64, res: i32) {
    if ud == WAIT_FD {
        FD_READY = true
        return
    }
    let s = (ud >> 8) as usize
    if s > 0 && s <= OPS_MAX {
        if STATE[s - 1] == FLIGHT {
            STATE[s - 1] = DONE
            RES[s - 1] = res
            FLYING -= 1
        }
    }
    let w = (ud & 0xFF) as u32
    if w != 0 {
        if event.executor() {
            event.wake_bits((1 as u32) << ((w - 1) & 31))
        }
    }
}

// Whether wait_fd's descriptor came (and the flag cleared): the sources'
// wait_fd loops on it.
pub fn fd_came() -> bool {
    let c = FD_READY
    FD_READY = false
    c
}

// Whether ud's operation is still in flight (a source's cancel waits for
// that to end).
pub fn in_flight(ud: u64) -> bool {
    let s = (ud >> 8) as usize
    s > 0 && s <= OPS_MAX && STATE[s - 1] == FLIGHT
}

// A slot for an operation of the task being polled on fd.
fn take(fd: i32, kind: u8) -> Result<Op, Errno> {
    var s: u32 = 0
    if FREE_AT != 0 {
        s = FREE_AT - 1
        FREE_AT = NEXT[s as usize] as u32
    } else if (USED as usize) < OPS_MAX {
        s = USED
        USED += 1
    } else {
        return Err(Errno { code: EMFILE })
    }
    STATE[s as usize] = FLIGHT
    FLYING += 1
    let ud = ((s as u64 + 1) << 8) | (event.current() as u64 + 1)
    Ok(Op { ud: ud, fd: fd, kind: kind })
}

fn release(ud: u64) {
    let s = (ud >> 8) as usize - 1
    if STATE[s] == FLIGHT {
        FLYING -= 1
    }
    STATE[s] = FREE
    NEXT[s] = FREE_AT as u16
    FREE_AT = s as u32 + 1
}

fn interest_of(kind: u8) -> Interest { if kind == 1 { Interest.Write } else { Interest.Read } }

fn pending(o: &Op) -> bool { STATE[((o.ud >> 8) as usize) - 1] == FLIGHT }

// The operation's result, its slot free again.
fn finish(o: Op) -> i32 {
    let Op { ud, fd, kind } = o
    let r = RES[((ud >> 8) as usize) - 1]
    release(ud)
    r
}

// Op's closer: a task cancelled while its operation was in flight. The
// source cancels it in the kernel (and io_uring waits for its end), then
// its slot is free.
pub fn close(o: Op) {
    let Op { ud, fd, kind } = o
    if in_flight(ud) {
        cancel_on(&mut SOURCE, fd, interest_of(kind), ud)
    }
    release(ud)
}

// Waits until fd allows interest (or a spurious wake: the caller tries
// its call again either way). With an executor, the descriptor is armed
// with the task's waker and the task suspends until its slot completes;
// without one, the wait is here.
pub async fn ready(fd: &Fd, interest: Interest) -> Result<(), Errno> {
    if event.executor() {
        let kind: u8 = match interest {
            Interest.Read => 0,
            Interest.Write => 1,
        }
        let o = take(fd_raw(fd), kind)?
        match arm_on(&mut SOURCE, o.fd, interest, o.ud) {
            Ok(_) => {}
            Err(e) => {
                let _ = finish(o)
                return Err(e)
            }
        }
        while pending(&o) {
            await event.pending()
        }
        let _ = finish(o)
        return Ok(())
    }
    wait_fd_on(&mut SOURCE, fd_raw(fd), interest)
}

// io submitted, the task parked until it completes: its result, a count
// or −errno (−EMFILE when the table is full).
pub async fn io(c: Io) -> i32 {
    let o = match take(c.fd, 2) {
        Ok(x) => x,
        Err(e) => return -e.code,
    }
    match submit_on(&mut SOURCE, &c, o.ud) {
        Ok(_) => {}
        Err(e) => {
            let _ = finish(o)
            return -e.code
        }
    }
    while pending(&o) {
        await event.pending()
    }
    finish(o)
}

fn result_of(r: i32) -> Result<usize, Errno> {
    if r < 0 { Err(Errno { code: -r }) } else { Ok(r as usize) }
}

// What a submitted call gives a readiness source that cannot submit.
pub fn no_ring() -> Result<(), Errno> { Err(Errno { code: ENOSYS }) }

// The memory a call names crosses the kernel as a number (host.addr),
// which async lowering does not see: each call below uses its buffer
// again after its await, so the buffer — and the caller's local it
// borrows — stays in the task's state until the kernel is done with it
// (docs/os.md §3.4).
fn held(b: &[u8]) -> usize { b.len() }

// The completion source's calls, each one SQE (call them where
// hal.host.wake_ring() and exec.event.executor() are true; buf and data
// not empty): a receive into buf, a send of data (MSG_NOSIGNAL: a closed
// peer is EPIPE), a read and a write at offset (AT_POSITION: the
// descriptor's position).
pub async fn recv(fd: &Fd, buf: &mut [u8]) -> Result<usize, Errno> {
    let r = await io(Io { op: IO_RECV, fd: fd_raw(fd), addr: host.addr(buf), len: buf.len() as u32, off: 0, flags: 0 })
    let _ = held(buf)
    result_of(r)
}

pub async fn send(fd: &Fd, data: &[u8]) -> Result<usize, Errno> {
    let r = await io(Io { op: IO_SEND, fd: fd_raw(fd), addr: host.addr(data), len: data.len() as u32, off: 0, flags: 0x4000 })
    let _ = held(data)
    result_of(r)
}

pub const AT_POSITION: u64 = 0xFFFF_FFFF_FFFF_FFFF

pub async fn read(fd: &Fd, buf: &mut [u8], offset: u64) -> Result<usize, Errno> {
    let r = await io(Io { op: IO_READ, fd: fd_raw(fd), addr: host.addr(buf), len: buf.len() as u32, off: offset, flags: 0 })
    let _ = held(buf)
    result_of(r)
}

pub async fn write(fd: &Fd, data: &[u8], offset: u64) -> Result<usize, Errno> {
    let r = await io(Io { op: IO_WRITE, fd: fd_raw(fd), addr: host.addr(data), len: data.len() as u32, off: offset, flags: 0 })
    let _ = held(data)
    result_of(r)
}

// The next connection of a listener: its descriptor (non-blocking and
// close-on-exec, as os.sys's accept makes them).
pub async fn accept(fd: &Fd) -> Result<Fd, Errno> {
    let r = await io(Io { op: IO_ACCEPT, fd: fd_raw(fd), addr: 0, len: 0, off: 0, flags: 0x80800 })
    if r < 0 { Err(Errno { code: -r }) } else { Ok(fd_from_raw(r)) }
}

// A connection to the IPv4 address sa (a struct sockaddr_in): Ok once
// made.
pub async fn connect(fd: &Fd, sa: &[u8; 16]) -> Result<(), Errno> {
    let r = await io(Io { op: IO_CONNECT, fd: fd_raw(fd), addr: host.addr_of(sa), len: 0, off: 16, flags: 0 })
    let _ = held(sa)
    if r < 0 { Err(Errno { code: -r }) } else { Ok(()) }
}
