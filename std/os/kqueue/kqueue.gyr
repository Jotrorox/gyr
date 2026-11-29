// os.kqueue: macOS's kqueue as os.wake's WakeSource (docs/os.md §3.2).
// Each arm is a one-shot EVFILT_READ or EVFILT_WRITE event whose udata is
// the operation's user data, `(slot + 1) << 8 | (waker + 1)`: the waiting
// task's waker crosses the kernel in it. A wait is one kevent call, with
// the timer queue's next deadline as its timeout, and every event it
// gives completes its operation; a cancelled operation's event is
// deleted. The calls of a completion source (submit) are not kqueue's:
// std.os makes its calls itself and waits for readiness.
//
// A program that handles signals (hal.host.HANDLED, docs/os.md §10) has
// them registered too, as EVFILT_SIGNAL events (udata 0): the executor
// waits with them blocked (its masked section), and a wait lets them
// through for the kevent call alone; one that comes between the
// executor's test of its mask and the call is still an event in the
// queue, so kevent returns at once and the wake the handler made is not
// lost.

use hal.host
use hal.host.{Errno, Timespec, fd_from_raw, fd_into_raw}
use os.wake
use os.wake.{Interest, Io}

const EVFILT_READ: i16 = -1
const EVFILT_WRITE: i16 = -2
const EVFILT_SIGNAL: i16 = -6
const EV_ADD: u16 = 0x0001
const EV_DELETE: u16 = 0x0002
const EV_ONESHOT: u16 = 0x0010
const EV_RECEIPT: u16 = 0x0040
const EV_ERROR: u16 = 0x4000
const EINTR: i32 = 4

// A wait with no deadline still ends after a day, and the executor goes
// round again.
const LONGEST_S: i64 = 86400

// The events one wait takes at most.
const BATCH: usize = 128

pub struct Kqueue {
    kq: i32,
}

pub const EMPTY: Kqueue = Kqueue { kq: -1 }

fn filter_of(i: Interest) -> i16 {
    match i {
        Interest.Read => EVFILT_READ,
        Interest.Write => EVFILT_WRITE,
    }
}

fn blank() -> Kevent { Kevent { ident: 0, filter: 0, flags: 0, fflags: 0, data: 0, udata: 0 } }

pub fn open(k: &mut Kqueue) -> Result<(), Errno> {
    if k.kq >= 0 {
        return Ok(())
    }
    let fd = sys_kqueue()?
    k.kq = fd_into_raw(fd)
    var s: u8 = 1
    while s <= 32 {
        if host.HANDLED & (1 as u64) << (s - 1) as u64 != 0 {
            let _ = change(k, s as i32, EVFILT_SIGNAL, EV_ADD, 0)
        }
        s += 1
    }
    Ok(())
}

// One change, its receipt read back: Ok, or the error it made.
fn change(k: &Kqueue, fd: i32, filter: i16, flags: u16, udata: u64) -> Result<(), Errno> {
    let ch: [Kevent; 1] = [Kevent { ident: fd as usize, filter: filter, flags: flags | EV_RECEIPT, fflags: 0, data: 0, udata: udata as usize }]
    var out: [Kevent; 1] = [blank()]
    let ts = Timespec { sec: 0, nsec: 0 }
    let q = fd_from_raw(k.kq)
    let r = sys_kevent(&q, &ch, &mut out, &ts)
    let _ = fd_into_raw(q)
    r?
    if out[0].flags & EV_ERROR != 0 && out[0].data != 0 {
        return Err(Errno { code: out[0].data as i32 })
    }
    Ok(())
}

pub fn arm(k: &mut Kqueue, fd: i32, interest: Interest, ud: u64) -> Result<(), Errno> {
    open(k)?
    change(k, fd, filter_of(interest), EV_ADD | EV_ONESHOT, ud)
}

pub fn submit(k: &mut Kqueue, io: &Io, ud: u64) -> Result<(), Errno> { wake.no_ring() }

pub fn cancel(k: &mut Kqueue, fd: i32, interest: Interest, ud: u64) {
    let _ = change(k, fd, filter_of(interest), EV_DELETE, 0)
}

pub fn wait(k: &mut Kqueue, timeout_us: i64) {
    if open(k).is_err() {
        return
    }
    let t = if timeout_us < 0 || timeout_us / 1_000_000 >= LONGEST_S { LONGEST_S * 1_000_000 } else { timeout_us }
    let ts = Timespec { sec: t / 1_000_000, nsec: (t % 1_000_000) * 1000 }
    let none: [Kevent; 1] = [blank()]
    var evs: [Kevent; 128] = [blank(); 128]
    let sigs = host.HANDLED as u32
    var old: u32 = 0
    if sigs != 0 {
        let _ = sys_sigprocmask(2, &sigs, &mut old)   // SIG_UNBLOCK
    }
    let q = fd_from_raw(k.kq)
    let r = sys_kevent(&q, &none[0..0], &mut evs, &ts)
    let _ = fd_into_raw(q)
    if sigs != 0 {
        let _ = sys_sigprocmask(1, &sigs, &mut old)   // SIG_BLOCK
    }
    let got = match r {
        Ok(n) => n as usize,
        Err(_) => 0,   // EINTR: the executor goes round again
    }
    var j: usize = 0
    while j < got && j < BATCH {
        wake.complete(evs[j].udata as u64, 0)
        j += 1
    }
}

pub fn wait_fd(k: &mut Kqueue, fd: i32, interest: Interest) -> Result<(), Errno> {
    open(k)?
    let filter = filter_of(interest)
    change(k, fd, filter, EV_ADD | EV_ONESHOT, 0)?
    let none: [Kevent; 1] = [blank()]
    var evs: [Kevent; 1] = [blank()]
    let ts = Timespec { sec: LONGEST_S, nsec: 0 }
    loop {
        let q = fd_from_raw(k.kq)
        let r = sys_kevent(&q, &none[0..0], &mut evs, &ts)
        let _ = fd_into_raw(q)
        match r {
            Ok(n) => {
                if n > 0 && evs[0].ident == fd as usize && evs[0].filter == filter {
                    return Ok(())
                }
            }
            Err(e) => {
                if e.code != EINTR { return Err(e) }
            }
        }
    }
}
