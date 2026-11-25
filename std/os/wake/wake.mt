// os.wake: the executor's wake source (docs/os.md §3, docs/exec.md §16).
// When no task is ready, the host's full executor blocks here until a
// descriptor a task armed is ready or the timer queue's next deadline
// comes, so an idle program uses no CPU. Each operating system gives one
// implementation of WakeSource, its type named Source in its file of this
// module: macOS's kqueue (os.kqueue, wake.macos.mt), Linux's epoll
// (os.epoll, wake.linux.mt); task 75's io_uring is the next behind the
// same trait. Dispatch is static (docs/bytes.md §6.1): the executor's
// calls go through generic functions bound by the trait, so a Source that
// lacks a method is a type error.
//
// A descriptor's wait: the task tries its call (non-blocking), and on
// EAGAIN arms the descriptor with its waker (the ready bit of the task
// being polled, exec.event.current()) and awaits exec.event.pending();
// the readiness sets that bit, and the next poll tries again. Where no
// executor runs (a plain fn main, a test: `.block()`), arm waits for the
// descriptor on the spot instead.

use exec.event
use hal.host
use hal.host.{Errno, Fd, STDERR_RAW, fd_from_raw, fd_into_raw, fd_raw}

// What a task waits for a descriptor to allow.
pub enum Interest { Read, Write }

pub trait WakeSource {
    // Opens the source (once; again does nothing).
    fn open(&mut self) -> Result<(), Errno>
    // Arms fd for one readiness of interest: the waker's ready bit is set
    // when it comes. Arming it again before then replaces the waiter.
    fn arm(&mut self, fd: i32, interest: Interest, waker: u8) -> Result<(), Errno>
    // fd is being closed: it is armed no more.
    fn disarm(&mut self, fd: i32)
    // Whether anything is armed.
    fn armed(&self) -> bool
    // Blocks until an armed descriptor is ready or timeout_us passes (-1:
    // no limit): the ready bits of the wakers whose descriptors came.
    fn wait(&mut self, timeout_us: i64) -> u32
    // Blocks until fd allows interest, with no executor.
    fn wait_fd(&mut self, fd: i32, interest: Interest) -> Result<(), Errno>
}

// The most descriptors armed at once; one more is Err(EMFILE).
pub const WAKE_MAX: usize = 64

static var SOURCE: Source = EMPTY

fn open_on<W: WakeSource>(w: &mut W) -> Result<(), Errno> { w.open() }
fn arm_on<W: WakeSource>(w: &mut W, fd: i32, interest: Interest, waker: u8) -> Result<(), Errno> { w.arm(fd, interest, waker) }
fn disarm_on<W: WakeSource>(w: &mut W, fd: i32) { w.disarm(fd) }
fn armed_on<W: WakeSource>(w: &W) -> bool { w.armed() }
fn wait_on<W: WakeSource>(w: &mut W, timeout_us: i64) -> u32 { w.wait(timeout_us) }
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
    let _ = sys_write(&e, "mote: the executor's wake source could not be opened\n")
    let _ = fd_into_raw(e)
    host.exit(71)
}

// Whether a descriptor is armed: with none, and no deadline queued,
// nothing can make a task ready again (docs/exec.md §16).
pub fn armed() -> bool { armed_on(&SOURCE) }

// Blocks until an armed descriptor is ready or timeout_us passes (-1: no
// limit), and makes the tasks that waited for them ready.
pub fn wait(timeout_us: i64) {
    let m = wait_on(&mut SOURCE, timeout_us)
    if m != 0 {
        event.wake_bits(m)
    }
}

// The task being polled waits for fd to allow interest: armed with its
// waker, then the caller awaits event.pending(). With no executor, the
// wait is here.
pub fn arm(fd: &Fd, interest: Interest) -> Result<(), Errno> {
    if event.executor() {
        arm_on(&mut SOURCE, fd_raw(fd), interest, event.current())
    } else {
        wait_fd_on(&mut SOURCE, fd_raw(fd), interest)
    }
}

// fd is being closed: whatever waited for it waits no more.
pub fn disarm(fd: &Fd) { disarm_on(&mut SOURCE, fd_raw(fd)) }

// Waits until fd allows interest (or a spurious wake: the caller tries
// its call again either way).
pub async fn ready(fd: &Fd, interest: Interest) -> Result<(), Errno> {
    arm(fd, interest)?
    if event.executor() {
        await event.pending()
    }
    Ok(())
}
