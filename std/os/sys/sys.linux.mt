// os.sys on Linux (docs/os.md §2): the names of sys.macos.mt over raw
// system calls (hal.hosts.linux_aarch64). What the executor needs is here
// (the clocks, sleep, CPU time; os.epoll calls the manifest itself); the
// files, sockets and processes over system calls are Phase 4 task 74,
// whose os.file, os.socket and os.process are refused on Linux until then
// (their .linux.mt files, docs/os.md §7).

use hal.host.{Errno, Fd, Timespec}

// errno values (asm-generic/errno.h).
pub const EINTR: i32 = 4
pub const EBADF: i32 = 9
pub const EAGAIN: i32 = 11
pub const EMFILE: i32 = 24
pub const EPIPE: i32 = 32
pub const EINPROGRESS: i32 = 115
pub const ECONNRESET: i32 = 104
pub const ETIMEDOUT: i32 = 110

// Clocks (linux/time.h).
pub const CLOCK_REALTIME: i32 = 0
pub const CLOCK_MONOTONIC: i32 = 1

pub fn read(fd: &Fd, buf: &mut [u8]) -> Result<usize, Errno> { sys_read(fd, buf) }

pub fn write(fd: &Fd, data: &[u8]) -> Result<usize, Errno> { sys_write(fd, data) }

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
