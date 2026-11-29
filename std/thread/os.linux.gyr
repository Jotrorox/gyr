// std.thread on Linux (docs/threads.md §5, §6): a parked thread waits in
// the futex of the word it parks on; a thread is gone when the kernel has
// cleared its slot's tid (clone3's CLONE_CHILD_CLEARTID, which also wakes
// the futex on it).

use hal.host

const FUTEX_WAIT: i32 = 0
const FUTEX_WAIT_PRIVATE: i32 = 128
const FUTEX_WAKE_PRIVATE: i32 = 129

// Sleeps while the word holds v (or until a wake: the caller looks again).
fn park(w: &Atomic<u32>, v: u32) {
    let _ = sys_futex(host.addr_of(w), FUTEX_WAIT_PRIVATE, v, 0, 0, 0)
}

// Wakes one thread parked on the word.
fn unpark(w: &Atomic<u32>) {
    let _ = sys_futex(host.addr_of(w), FUTEX_WAKE_PRIVATE, 1, 0, 0, 0)
}

// Waits until the slot's thread is gone: it can no longer touch its stack.
// The kernel's wake of the tid word at a thread's end is a shared futex's
// (FUTEX_WAKE, not _PRIVATE), so the wait is too.
fn ended(s: &Slot) {
    loop {
        let t = s.tid.load()
        if t == 0 {
            return
        }
        let _ = sys_futex(host.addr_of(&s.tid), FUTEX_WAIT, t, 0, 0, 0)
    }
}

// The CPUs the process may run on: sched_getaffinity's mask, counted.
pub fn cores() -> u32 {
    var mask: [u64; 16] = [0; 16]
    match sys_sched_getaffinity(0, 128, &mut mask) {
        Ok(_) => {}
        Err(_) => return 1,
    }
    var n: u32 = 0
    var k: usize = 0
    while k < 16 {
        var w = mask[k]
        while w != 0 {
            n += (w & 1) as u32
            w = w >> 1
        }
        k += 1
    }
    if n == 0 { 1 } else { n }
}
