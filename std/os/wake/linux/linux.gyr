// os.wake.linux: Linux's wake source as the program is built (docs/os.md
// §3.4): io_uring (os.uring) when hal.host.wake_ring() is true — the host
// manifest's first wake kind, or [target] wake = "io_uring" / --wake
// io_uring — and epoll (os.epoll) when the build chose the fallback
// ([target] wake = "epoll", --wake epoll). The choice is the compiler's:
// `if host.wake_ring()` lowers only the branch the program takes, so a
// program's executor carries one source's code, never both, and never
// falls back at run time (a kernel that refuses io_uring ends the
// executor at its start with a line saying so, os.wake.start). A program
// with no executor waits with epoll_pwait on one descriptor (wait_fd).

use hal.host
use hal.host.Errno
use os.epoll
use os.uring
use os.wake.{Interest, Io}

pub struct Linux {
    u: uring.Uring,
    e: epoll.Epoll,
}

pub const EMPTY: Linux = Linux { u: uring.EMPTY, e: epoll.EMPTY }

pub fn open(s: &mut Linux) -> Result<(), Errno> {
    if host.wake_ring() { uring.open(&mut s.u) } else { epoll.open(&mut s.e) }
}

pub fn arm(s: &mut Linux, fd: i32, interest: Interest, ud: u64) -> Result<(), Errno> {
    if host.wake_ring() { uring.arm(&mut s.u, fd, interest, ud) } else { epoll.arm(&mut s.e, fd, interest, ud) }
}

pub fn submit(s: &mut Linux, io: &Io, ud: u64) -> Result<(), Errno> {
    if host.wake_ring() { uring.submit(&mut s.u, io, ud) } else { epoll.submit(&mut s.e, io, ud) }
}

pub fn cancel(s: &mut Linux, fd: i32, interest: Interest, ud: u64) {
    if host.wake_ring() { uring.cancel(&mut s.u, fd, interest, ud) } else { epoll.cancel(&mut s.e, fd, interest, ud) }
}

pub fn wait(s: &mut Linux, timeout_us: i64) {
    if host.wake_ring() { uring.wait(&mut s.u, timeout_us) } else { epoll.wait(&mut s.e, timeout_us) }
}

// Where no executor runs (a plain fn main, a test) nothing is submitted
// and nothing woken: the wait on the spot is epoll's one-descriptor wait
// on either build, so such a program makes no ring (and runs where a
// seccomp profile refuses io_uring).
pub fn wait_fd(s: &mut Linux, fd: i32, interest: Interest) -> Result<(), Errno> { epoll.wait_fd(&mut s.e, fd, interest) }
