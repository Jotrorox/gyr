// The executor's events on a host (docs/exec.md §16): event.arm.mt's
// interface in statics, as on a Cortex-M part. A host has no interrupts:
// what wakes a task is another task, a deadline of the timer queue, or a
// descriptor the wake source (os.wake) reports ready, and all of them
// run on the executor's one thread. The micro executor's names are here
// because hal.timer and hal.gpio type-check both executors' branches
// (docs/exec.md §14.1); a host runs the full one.
//
//   ready_not   the micro executor's ready mask, kept as its complement
//   woken, ticks, changes   what happened since the round started
//   round       what they held when this round started

use hal.host

static var ready_not: u8 = 0
static woken: Atomic<bool> = Atomic.new(false)
static ticks: Atomic<bool> = Atomic.new(false)
static changes: Atomic<bool> = Atomic.new(false)
static var round: u8 = 0

// A future that is pending at its first poll and ready at the next: what
// a wait written in Mote suspends on (docs/exec.md §2).
#[intrinsic] pub async fn pending()

// Something a task may wait for has happened: every task is polled in the
// next round.
#[isr_safe]
pub fn wake() {
    if exec_full() {
        wake_bits(0xFFFF_FFFF)   // the full executor: every task (docs/exec.md §14.3)
    } else {
        woken.store(true)
    }
}

#[isr_safe]
pub fn tick() { ticks.store(true) }

#[isr_safe]
pub fn change() { changes.store(true) }

// Slot `slot` is ready: async lowering calls this where a spawn starts a
// task.
pub fn ready(slot: u8) {
    if exec_full() {
        wake_bits((1 as u32) << slot)   // its waker (docs/exec.md §14.3)
    } else {
        ready_not = ready_not & ~(1 << (slot & 7))
    }
}

// The round's events: a tick of hal.timer's clock, a pin change. A host
// has neither interrupt; they stay false.
pub fn ticked() -> bool { round & 4 != 0 }
pub fn changed() -> bool { round & 2 != 0 }

// The round's events, taken (b0 a wake, b1 a pin change, b2 a tick).
pub fn latch() -> u8 {
    var ev: u8 = 0
    if woken.load() { woken.store(false); ev = 1 }
    if changes.load() { changes.store(false); ev = ev | 2 }
    if ticks.load() { ticks.store(false); ev = ev | 4 }
    round = ev
    ev
}

pub fn not_ready() -> u8 { ready_not }
pub fn set_not_ready(v: u8) { ready_not = v }

// One turn of .block()'s loop on a wait of these events where no executor
// runs (docs/exec.md §3.3). Nothing interrupts a host's thread, so the
// latch needs no masked section.
pub fn spin() {
    let _ = latch()
}

// async fn main returned: the program ends with status 0, as a plain fn
// main's return does (docs/exec.md §16): the process in main's program,
// the thread in a thread program's (docs/threads.md §2). Async lowering
// calls it where main's task finishes; the other tasks end with it.
pub fn main_end() { host.end(0) }
