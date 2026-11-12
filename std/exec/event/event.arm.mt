// The micro executor's events on a Cortex-M part (docs/exec.md §13): what
// event.mt keeps in the AVR's three I/O bytes, here in statics, since an
// Arm part has no general purpose I/O registers and RAM to spare. The
// interface is event.mt's, so hal.timer, hal.gpio and the compiler's
// hooks (spawn's ready, a flag's wake) are the same on every part.
//
//   ready_not   the ready mask, kept as its complement: bit j clear means
//               task slot j is ready (.bss starts it at 0: all ready)
//   woken, ticks, changes   what happened since the round started, each
//               an Atomic<bool> that an interrupt sets with one store
//   round       what they held when this round started

use hal.cpu

static var ready_not: u8 = 0
static woken: Atomic<bool> = Atomic.new(false)
static ticks: Atomic<bool> = Atomic.new(false)
static changes: Atomic<bool> = Atomic.new(false)
static var round: u8 = 0

// A future that is pending at its first poll and ready at the next: what
// a wait written in Mote suspends on (docs/exec.md §2).
#[intrinsic] pub async fn pending()

// Something a task may wait for has happened: every task is polled in the
// next round (one store, in an ISR or anywhere).
#[isr_safe]
pub fn wake() {
    if exec_full() {
        wake_bits(0xFFFF_FFFF)   // the full executor: every task (docs/exec.md §14.3)
    } else {
        woken.store(true)
    }
}

// The interrupts of hal.timer.tick and hal.gpio.edge record their events.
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

// The round's events: a tick of hal.timer's clock, a pin change.
pub fn ticked() -> bool { round & 4 != 0 }
pub fn changed() -> bool { round & 2 != 0 }

// The executor's round, with interrupts off (so the interrupt that sets a
// flag cannot fall between its load and its store): what happened since
// the last round becomes this round's events (b0 a wake, b1 a pin change, b2 a
// tick) and is cleared; the result is them.
pub fn latch() -> u8 {
    var ev: u8 = 0
    if woken.load() { woken.store(false); ev = 1 }
    if changes.load() { changes.store(false); ev = ev | 2 }
    if ticks.load() { ticks.store(false); ev = ev | 4 }
    round = ev
    ev
}

// The ready mask's complement, for the executor (exec.micro).
pub fn not_ready() -> u8 { ready_not }
pub fn set_not_ready(v: u8) { ready_not = v }

// One turn of .block()'s loop on a wait of these events where no executor
// runs (docs/exec.md §3.3): latch with interrupts off, as the round does.
pub fn spin() {
    cpu.cli()
    latch()
    cpu.sei()
}
