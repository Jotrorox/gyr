// std.thread on macOS (docs/threads.md §5, §6): a parked thread waits in
// libSystem's __ulock_wait on the word it parks on (UL_COMPARE_AND_WAIT,
// what libc++'s and Rust's waits use); a thread is joined with
// pthread_join, after which it can no longer touch its stack.

use hal.host

const UL_COMPARE_AND_WAIT: u32 = 1
const ULF_NO_ERRNO: u32 = 0x01000000

// Sleeps while the word holds v (or until a wake: the caller looks again).
fn park(w: &Atomic<u32>, v: u32) {
    let _ = sys_ulock_wait(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, host.addr_of(w), v as u64, 0)
}

// Wakes one thread parked on the word.
fn unpark(w: &Atomic<u32>) {
    let _ = sys_ulock_wake(UL_COMPARE_AND_WAIT | ULF_NO_ERRNO, host.addr_of(w), 0)
}

// Waits until the slot's thread has ended (tid: 1 while it is joinable).
fn ended(s: &Slot) {
    if s.tid.load() != 0 {
        let _ = sys_pthread_join(s.handle as usize, 0)
        s.tid.store(0)
    }
}

// The CPUs the process may run on: sysctl's hw.activecpu.
pub fn cores() -> u32 {
    let name: [u8; 13] = [104, 119, 46, 97, 99, 116, 105, 118, 101, 99, 112, 117, 0]   // "hw.activecpu"
    var n: u32 = 0
    var len: usize = 4
    match sys_sysctlbyname(&name[0], &mut n, &mut len, 0, 0) {
        Ok(_) => {}
        Err(_) => return 1,
    }
    if n == 0 { 1 } else { n }
}
