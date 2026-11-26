// os.epoll: Linux's epoll as os.wake's WakeSource (docs/os.md §3), the
// fallback task 75 keeps behind its io_uring. Each arm is a one-shot
// registration whose data holds the descriptor and the waiting task's
// waker plus one; a wait is one epoll_pwait, with the timer queue's next
// deadline as its timeout in milliseconds (rounded up, so a deadline is
// never early). The armed descriptors are kept in a table of WAKE_MAX
// entries, so the executor knows when nothing is armed. A descriptor is
// one registration: arming it for reading and for writing at once leaves
// the later interest.
//
// A program that handles signals (hal.host.HANDLED, docs/os.md §10)
// waits with them blocked (the executor's masked section), and the wait
// lets them through for epoll_pwait alone, by its signal mask: one that
// came between the executor's test of its mask and the call is pending,
// and is delivered as the call starts, which it ends (EINTR).

use hal.host
use hal.host.{Errno, fd_from_raw, fd_into_raw}
use os.wake.Interest

const EPOLLIN: u32 = 0x001
const EPOLLOUT: u32 = 0x004
const EPOLLONESHOT: u32 = 0x4000_0000
const EPOLL_CTL_ADD: i32 = 1
const EPOLL_CTL_MOD: i32 = 3
const EPOLL_CLOEXEC: i32 = 0x80000
const EEXIST: i32 = 17
const EINTR: i32 = 4
const EMFILE: i32 = 24

pub struct Epoll {
    ep: i32,
    n: usize,
    fds: [i32; 64],
}

pub const EMPTY: Epoll = Epoll { ep: -1, n: 0, fds: [0; 64] }

pub fn open(e: &mut Epoll) -> Result<(), Errno> {
    if e.ep >= 0 {
        return Ok(())
    }
    let fd = sys_epoll_create1(EPOLL_CLOEXEC)?
    e.ep = fd_into_raw(fd)
    Ok(())
}

fn ctl(e: &Epoll, fd: i32, events: u32, data: u64) -> Result<(), Errno> {
    let ev = EpollEvent { events: events, data: data }
    let q = fd_from_raw(e.ep)
    var r = sys_epoll_ctl(&q, EPOLL_CTL_ADD, fd, &ev)
    match r {
        Err(x) => {
            if x.code == EEXIST {
                r = sys_epoll_ctl(&q, EPOLL_CTL_MOD, fd, &ev)
            }
        }
        Ok(_) => {}
    }
    let _ = fd_into_raw(q)
    r?
    Ok(())
}

fn find(e: &Epoll, fd: i32) -> usize {
    var i: usize = 0
    while i < e.n {
        if e.fds[i] == fd {
            return i
        }
        i += 1
    }
    e.n
}

fn forget(e: &mut Epoll, i: usize) {
    e.n -= 1
    e.fds[i] = e.fds[e.n]
}

fn events_of(i: Interest) -> u32 {
    match i {
        Interest.Read => EPOLLIN | EPOLLONESHOT,
        Interest.Write => EPOLLOUT | EPOLLONESHOT,
    }
}

pub fn arm(e: &mut Epoll, fd: i32, interest: Interest, waker: u8) -> Result<(), Errno> {
    open(e)?
    let i = find(e, fd)
    if i == e.n && e.n == 64 {
        return Err(Errno { code: EMFILE })
    }
    ctl(e, fd, events_of(interest), (fd as u32 as u64) << 8 | (waker as u64 + 1))?
    if i == e.n {
        e.fds[e.n] = fd
        e.n += 1
    }
    Ok(())
}

pub fn disarm(e: &mut Epoll, fd: i32) {
    let i = find(e, fd)
    if i < e.n {
        forget(e, i)
    }
}

pub fn armed(e: &Epoll) -> bool { e.n > 0 }

pub fn wait(e: &mut Epoll, timeout_us: i64) -> u32 {
    if open(e).is_err() {
        return 0
    }
    // milliseconds, rounded up; at most a day, after which the executor
    // goes round again
    let ms: i32 = if timeout_us < 0 || timeout_us >= 86_400_000_000 { 86_400_000 } else { ((timeout_us + 999) / 1000) as i32 }
    var evs: [EpollEvent; 16] = [EpollEvent { events: 0, data: 0 }; 16]
    let none: u64 = 0
    let mask = if host.HANDLED != 0 { host.addr_of(&none) } else { 0 }
    let q = fd_from_raw(e.ep)
    let r = sys_epoll_pwait(&q, &mut evs, ms, mask, 8)
    let _ = fd_into_raw(q)
    let got = match r {
        Ok(n) => n as usize,
        Err(_) => 0,   // EINTR: the executor goes round again
    }
    var bits: u32 = 0
    var j: usize = 0
    while j < got && j < 16 {
        let d = evs[j].data
        let i = find(e, (d >> 8) as u32 as i32)
        if i < e.n {
            forget(e, i)
        }
        let w = d & 0xFF
        if w != 0 {
            bits = bits | (1 as u32) << ((w - 1) as u32 & 31)
        }
        j += 1
    }
    bits
}

pub fn wait_fd(e: &mut Epoll, fd: i32, interest: Interest) -> Result<(), Errno> {
    open(e)?
    ctl(e, fd, events_of(interest), (fd as u32 as u64) << 8)?
    var evs: [EpollEvent; 1] = [EpollEvent { events: 0, data: 0 }]
    loop {
        let q = fd_from_raw(e.ep)
        let r = sys_epoll_pwait(&q, &mut evs, -1, 0, 8)
        let _ = fd_into_raw(q)
        match r {
            Ok(n) => {
                if n > 0 && (evs[0].data >> 8) as u32 as i32 == fd {
                    return Ok(())
                }
            }
            Err(x) => {
                if x.code != EINTR { return Err(x) }
            }
        }
    }
}
