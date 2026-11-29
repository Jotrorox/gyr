// os.uring: Linux's io_uring as os.wake's WakeSource (docs/os.md §3.4),
// the Linux executor's wake source when the program is built for it (the
// host manifest's first wake kind, hal.host.wake_ring). One ring per
// executor, its state the Uring in os.wake's SOURCE: io_uring_setup's
// descriptor, the submission and completion rings and the SQE array the
// kernel shares with the process (mmap), and where they are.
//
// A call (os.wake.Io) is one SQE whose user data is the operation's,
// `(slot + 1) << 8 | (waker + 1)`: the waiting task's waker crosses the
// kernel in it. A readiness wait (os.wake.ready, for what std.os still
// does by readiness) is a one-shot IORING_OP_POLL_ADD. SQEs are queued as
// tasks run and submitted when the executor sleeps (or when the ring is
// full): the sleep is one io_uring_enter that submits them and waits for
// a completion, and the timer queue's deadline is an IORING_OP_TIMEOUT in
// the same submission, counting one completion (so a sleep a completion
// ended leaves no timer behind). Every completion then on the ring is
// os.wake.complete'd.
//
// A program that handles signals (hal.host.HANDLED, docs/os.md §10)
// waits with them blocked (the executor's masked section), and the sleep
// lets them through for io_uring_enter alone, by its signal mask, as
// epoll_pwait's does (docs/os.md §3.2a).
//
// The rings' indices are shared with the kernel: a completion's index is
// read with one 32-bit load (hal.host.mem_u32) and a fence after it, the
// completion head stored after a fence; the submission tail is read by
// the kernel only inside io_uring_enter, on this thread.

use hal.cpu
use hal.host
use hal.host.{Errno, Timespec, fd_from_raw, fd_into_raw}
use os.wake
use os.wake.{Interest, Io}

// io_uring_setup's ring sizes: the SQEs a round may queue before they are
// submitted, and room for a completion of every operation os.wake's table
// can have in flight and more (IORING_SETUP_CQSIZE).
pub const SQ_ENTRIES: u32 = 1024
pub const CQ_ENTRIES: u32 = 16384

const SETUP_CQSIZE: u32 = 8
const FEAT_SINGLE_MMAP: u32 = 1
const ENTER_GETEVENTS: u32 = 1
const OFF_SQ_RING: i64 = 0
const OFF_CQ_RING: i64 = 0x800_0000
const OFF_SQES: i64 = 0x1000_0000
const OP_POLL_ADD: u8 = 6
const OP_TIMEOUT: u8 = 11
const OP_ASYNC_CANCEL: u8 = 14
const POLLIN: u32 = 0x1
const POLLOUT: u32 = 0x4
const EINTR: i32 = 4
const MAP_SHARED_POPULATE: u32 = 0x8001

pub struct Uring {
    fd: i32,
    sqes: usize,      // the SQE array
    sq_head: usize,   // where the kernel's submission head is
    sq_tail: usize,
    cq_head: usize,
    cq_tail: usize,
    cqes: usize,      // the completion array
    sq_mask: u32,
    cq_mask: u32,
    tail: u32,        // the submission tail as queued here
    head: u32,        // the completion head as read here
    ts: Timespec,     // the deadline's timeout, read by the kernel as it submits
}

pub const EMPTY: Uring = Uring {
    fd: -1, sqes: 0, sq_head: 0, sq_tail: 0, cq_head: 0, cq_tail: 0, cqes: 0, sq_mask: 0, cq_mask: 0,
    tail: 0, head: 0, ts: Timespec { sec: 0, nsec: 0 },
}

fn get32(p: &[u8; 120], at: usize) -> u32 {
    (p[at] as u32) | (p[at + 1] as u32) << 8 | (p[at + 2] as u32) << 16 | (p[at + 3] as u32) << 24
}

fn put32(s: &mut [u8], at: usize, v: u32) {
    s[at] = v as u8
    s[at + 1] = (v >> 8) as u8
    s[at + 2] = (v >> 16) as u8
    s[at + 3] = (v >> 24) as u8
}

fn put64(s: &mut [u8], at: usize, v: u64) {
    put32(s, at, v as u32)
    put32(s, at + 4, (v >> 32) as u32)
}

fn map(fd: i32, len: usize, off: i64) -> Result<usize, Errno> {
    sys_mmap(0, len, host.Prot { bits: 3 }, host.MapFlags { bits: MAP_SHARED_POPULATE }, fd, off)
}

// The ring: made, its regions mapped, every submission slot's index its
// own (the SQ array is never written again). Err: io_uring_setup's errno
// (EPERM or ENOSYS where a seccomp profile or the kernel refuses it).
pub fn open(u: &mut Uring) -> Result<(), Errno> {
    if u.fd >= 0 {
        return Ok(())
    }
    var p: [u8; 120] = [0; 120]
    put32(&mut p, 4, CQ_ENTRIES)
    put32(&mut p, 8, SETUP_CQSIZE)
    let fd = sys_io_uring_setup(SQ_ENTRIES, &mut p)?
    let raw = fd_into_raw(fd)
    let sq_n = get32(&p, 0)
    let cq_n = get32(&p, 4)
    // struct io_sqring_offsets at 40, struct io_cqring_offsets at 80
    let sq_len = get32(&p, 64) as usize + sq_n as usize * 4
    let cq_len = get32(&p, 100) as usize + cq_n as usize * 16
    var sq: usize = 0
    var cq: usize = 0
    if get32(&p, 20) & FEAT_SINGLE_MMAP != 0 {
        sq = map(raw, if sq_len > cq_len { sq_len } else { cq_len }, OFF_SQ_RING)?
        cq = sq
    } else {
        sq = map(raw, sq_len, OFF_SQ_RING)?
        cq = map(raw, cq_len, OFF_CQ_RING)?
    }
    u.sqes = map(raw, sq_n as usize * 64, OFF_SQES)?
    u.fd = raw
    u.sq_head = sq + get32(&p, 40) as usize
    u.sq_tail = sq + get32(&p, 44) as usize
    u.cq_head = cq + get32(&p, 80) as usize
    u.cq_tail = cq + get32(&p, 84) as usize
    u.cqes = cq + get32(&p, 100) as usize
    u.sq_mask = sq_n - 1
    u.cq_mask = cq_n - 1
    u.tail = host.mem_u32(u.sq_tail)
    u.head = host.mem_u32(u.cq_head)
    let arr = sq + get32(&p, 64) as usize
    let a = host.view_mut(u, arr, sq_n as usize * 4)
    var i: u32 = 0
    while i < sq_n {
        put32(a, i as usize * 4, i)
        i += 1
    }
    Ok(())
}

// io_uring_enter: the queued SQEs submitted, and with GETEVENTS a wait
// for min completions; sig: a signal mask for the wait, or 0.
fn enter(u: &mut Uring, min: u32, flags: u32, sig: usize) -> Result<u32, Errno> {
    let n = u.tail -% host.mem_u32(u.sq_head)
    let s = host.view_mut(u, u.sq_tail, 4)
    put32(s, 0, u.tail)
    let q = fd_from_raw(u.fd)
    let r = sys_io_uring_enter(&q, n, min, flags, sig, 8)
    let _ = fd_into_raw(q)
    r
}

// The next SQE, zeroed, its fields from io and ud; when the ring is full
// what is queued is submitted first (and what completed taken, so that a
// full completion ring cannot stop the submission).
fn push(u: &mut Uring, op: u8, fd: i32, addr: usize, len: u32, off: u64, flags: u32, ud: u64) {
    while u.tail -% host.mem_u32(u.sq_head) > u.sq_mask {
        let _ = enter(u, 0, 0, 0)
        reap(u)
    }
    let at = u.sqes + (u.tail & u.sq_mask) as usize * 64
    let s = host.view_mut(u, at, 64)
    var i: usize = 0
    while i < 64 {
        s[i] = 0
        i += 1
    }
    s[0] = op
    put32(s, 4, fd as u32)
    put64(s, 8, off)
    put64(s, 16, addr as u64)
    put32(s, 24, len)
    put32(s, 28, flags)
    put64(s, 32, ud)
    u.tail += 1
}

// Every completion on the ring, completed in os.wake.
fn reap(u: &mut Uring) {
    let tail = host.mem_u32(u.cq_tail)
    cpu.fence()   // the entries are read after the tail that publishes them
    while u.head != tail {
        let c = u.cqes + (u.head & u.cq_mask) as usize * 16
        let ud = host.mem_word(c) as u64
        let res = host.mem_u32(c + 8) as i32
        u.head += 1
        wake.complete(ud, res)
    }
    cpu.fence()   // and read before the kernel may reuse them
    let h = u.head
    let s = host.view_mut(u, u.cq_head, 4)
    put32(s, 0, h)
}

fn events_of(i: Interest) -> u32 {
    match i {
        Interest.Read => POLLIN,
        Interest.Write => POLLOUT,
    }
}

pub fn arm(u: &mut Uring, fd: i32, interest: Interest, ud: u64) -> Result<(), Errno> {
    open(u)?
    push(u, OP_POLL_ADD, fd, 0, 0, 0, events_of(interest), ud)
    Ok(())
}

// A connect's address is read by the kernel when the SQE is submitted,
// not when it completes: it is submitted at once, while the caller's
// sockaddr is surely there. Every other call's memory is the caller's
// until its completion (os.wake keeps it in the task's state).
pub fn submit(u: &mut Uring, io: &Io, ud: u64) -> Result<(), Errno> {
    open(u)?
    push(u, io.op, io.fd, io.addr, io.len, io.off, io.flags, ud)
    if io.op == wake.IO_CONNECT {
        let _ = enter(u, 0, 0, 0)
    }
    Ok(())
}

// IORING_OP_ASYNC_CANCEL of ud's operation, then completions until its
// own has come: the kernel is done with its buffer.
pub fn cancel(u: &mut Uring, fd: i32, interest: Interest, ud: u64) {
    push(u, OP_ASYNC_CANCEL, -1, ud as usize, 0, 0, 0, 0)
    while wake.in_flight(ud) {
        let _ = enter(u, 1, ENTER_GETEVENTS, 0)
        reap(u)
    }
}

pub fn wait(u: &mut Uring, timeout_us: i64) {
    if open(u).is_err() {
        return
    }
    if timeout_us >= 0 {
        // a timeout that a completion ends too (off 1): none outlives the sleep
        u.ts = Timespec { sec: timeout_us / 1_000_000, nsec: (timeout_us % 1_000_000) * 1000 }
        let t = host.addr_of(&u.ts)
        push(u, OP_TIMEOUT, -1, t, 1, 1, 0, 0)
    }
    let none: u64 = 0
    let mask = if host.HANDLED != 0 { host.addr_of(&none) } else { 0 }
    let _ = enter(u, 1, ENTER_GETEVENTS, mask)   // EINTR, ETIME: the executor goes round again
    reap(u)
}

// What no executor waits on (os.wake.linux's wait_fd is epoll's); the
// trait's, all the same: a POLL_ADD and completions until it came.
pub fn wait_fd(u: &mut Uring, fd: i32, interest: Interest) -> Result<(), Errno> {
    open(u)?
    push(u, OP_POLL_ADD, fd, 0, 0, 0, events_of(interest), wake.WAIT_FD)
    loop {
        match enter(u, 1, ENTER_GETEVENTS, 0) {
            Ok(_) => {}
            Err(e) => {
                if e.code != EINTR { return Err(e) }
            }
        }
        reap(u)
        if wake.fd_came() {
            return Ok(())
        }
    }
}

// Whether this process may make a ring: Ok, or io_uring_setup's errno
// (the test scripts' probe, docs/os.md §3.4). The ring is closed again.
pub fn probe() -> Result<(), Errno> {
    var p: [u8; 120] = [0; 120]
    let fd = sys_io_uring_setup(4, &mut p)?
    let _ = sys_close(fd)
    Ok(())
}
