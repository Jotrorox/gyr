// std.thread on Windows (docs/threads.md §5, §6; docs/windows.md §4.6): a
// parked thread waits in WaitOnAddress on the word it parks on (the API
// set api-ms-win-core-synch-l1-2-0, what the C runtime's and Rust's waits
// use); a thread is joined by a wait on the handle CreateThread gave
// (__mote_thread_spawn keeps it in the slot), after which it can no
// longer touch its stack, and the handle is closed.

use hal.host

const INFINITE: u32 = 0xFFFF_FFFF

// Sleeps while the word holds v (or until a wake: the caller looks again).
fn park(w: &Atomic<u32>, v: u32) {
    let _ = sys_WaitOnAddress(host.addr_of(w), &v, 4, INFINITE)
}

// Wakes one thread parked on the word.
fn unpark(w: &Atomic<u32>) {
    sys_WakeByAddressSingle(host.addr_of(w))
}

// Waits until the slot's thread has ended (tid: 1 while it is joinable).
fn ended(s: &Slot) {
    if s.tid.load() != 0 {
        let h = s.handle as i64
        let _ = sys_WaitForSingleObject(h, INFINITE)
        let _ = sys_CloseHandle(h)
        s.tid.store(0)
    }
}

// The CPUs the process may run on, in every processor group.
pub fn cores() -> u32 {
    let n = sys_GetActiveProcessorCount(0xFFFF)   // ALL_PROCESSOR_GROUPS
    if n == 0 { 1 } else { n }
}
