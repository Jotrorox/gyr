// os.epoll: Linux's epoll as os.wake's WakeSource (docs/os.md §3.3), the
// fallback a program is built for where the kernel has no io_uring
// ([target] wake = "epoll", --wake epoll). Each arm is a one-shot
// registration whose data is the operation's user data, `(slot + 1) << 8
// | (waker + 1)`; a wait is one epoll_pwait, with the timer queue's next
// deadline as its timeout in milliseconds (rounded up, so a deadline is
// never early), and every event it gives completes its operation. A
// descriptor is one registration: arming it again replaces its data, and
// arming it for reading and for writing at once leaves the later
// interest. A cancelled operation's registration is deleted. The calls of
// a completion source (submit) are not epoll's: std.os makes its calls
// itself and waits for readiness (os.wake.ring() is false).
//
// A program that handles signals (hal.host.HANDLED, docs/os.md §10)
// waits with them blocked (the executor's masked section), and the wait
// lets them through for epoll_pwait alone, by its signal mask: one that
// came between the executor's test of its mask and the call is pending,
// and is delivered as the call starts, which it ends (EINTR).

use hal.host
use hal.host.{Errno, fd_from_raw, fd_into_raw}
use os.wake
use os.wake.{Interest, Io}

const EPOLLIN: u32 = 0x001
const EPOLLOUT: u32 = 0x004
const EPOLLONESHOT: u32 = 0x4000_0000
const EPOLL_CTL_ADD: i32 = 1
const EPOLL_CTL_DEL: i32 = 2
const EPOLL_CTL_MOD: i32 = 3
const EPOLL_CLOEXEC: i32 = 0x80000
const EEXIST: i32 = 17
const EINTR: i32 = 4

// The events one wait takes at most.
const BATCH: usize = 128

pub struct Epoll {
    ep: i32,
}

pub const EMPTY: Epoll = Epoll { ep: -1 }

pub fn open(e: &mut Epoll) -> Result<(), Errno> {
    if e.ep >= 0 {
        return Ok(())
    }
    let fd = sys_epoll_create1(EPOLL_CLOEXEC)?
    e.ep = fd_into_raw(fd)
    Ok(())
}

fn ctl(e: &Epoll, op: i32, fd: i32, events: u32, data: u64) -> Result<(), Errno> {
    let ev = EpollEvent { events: events, data: data }
    let q = fd_from_raw(e.ep)
    var r = sys_epoll_ctl(&q, op, fd, &ev)
    match r {
        Err(x) => {
            if x.code == EEXIST && op == EPOLL_CTL_ADD {
                r = sys_epoll_ctl(&q, EPOLL_CTL_MOD, fd, &ev)
            }
        }
        Ok(_) => {}
    }
    let _ = fd_into_raw(q)
    r?
    Ok(())
}

fn events_of(i: Interest) -> u32 {
    match i {
        Interest.Read => EPOLLIN | EPOLLONESHOT,
        Interest.Write => EPOLLOUT | EPOLLONESHOT,
    }
}

pub fn arm(e: &mut Epoll, fd: i32, interest: Interest, ud: u64) -> Result<(), Errno> {
    open(e)?
    ctl(e, EPOLL_CTL_ADD, fd, events_of(interest), ud)
}

pub fn submit(e: &mut Epoll, io: &Io, ud: u64) -> Result<(), Errno> { wake.no_ring() }

pub fn cancel(e: &mut Epoll, fd: i32, interest: Interest, ud: u64) {
    let _ = ctl(e, EPOLL_CTL_DEL, fd, 0, 0)
}

pub fn wait(e: &mut Epoll, timeout_us: i64) {
    if open(e).is_err() {
        return
    }
    // milliseconds, rounded up; at most a day, after which the executor
    // goes round again
    let ms: i32 = if timeout_us < 0 || timeout_us >= 86_400_000_000 { 86_400_000 } else { ((timeout_us + 999) / 1000) as i32 }
    var evs: [EpollEvent; 128] = [EpollEvent { events: 0, data: 0 }; 128]
    let none: u64 = 0
    let mask = if host.HANDLED != 0 { host.addr_of(&none) } else { 0 }
    let q = fd_from_raw(e.ep)
    let r = sys_epoll_pwait(&q, &mut evs, ms, mask, 8)
    let _ = fd_into_raw(q)
    let got = match r {
        Ok(n) => n as usize,
        Err(_) => 0,   // EINTR: the executor goes round again
    }
    var j: usize = 0
    while j < got && j < BATCH {
        wake.complete(evs[j].data, 0)
        j += 1
    }
}

pub fn wait_fd(e: &mut Epoll, fd: i32, interest: Interest) -> Result<(), Errno> {
    open(e)?
    ctl(e, EPOLL_CTL_ADD, fd, events_of(interest), wake.WAIT_FD)?
    var evs: [EpollEvent; 1] = [EpollEvent { events: 0, data: 0 }]
    loop {
        let q = fd_from_raw(e.ep)
        let r = sys_epoll_pwait(&q, &mut evs, -1, 0, 8)
        let _ = fd_into_raw(q)
        match r {
            Ok(n) => {
                if n > 0 && evs[0].data == wake.WAIT_FD {
                    return Ok(())
                }
            }
            Err(x) => {
                if x.code != EINTR { return Err(x) }
            }
        }
    }
}
