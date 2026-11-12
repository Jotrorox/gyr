// The micro executor's events (docs/exec.md §3), apart from the executor
// itself so that the HAL's waits (timer.after, pin.edge) can be written on
// any part with three general purpose I/O registers, and a program that
// never runs the executor loads none of it (exec.micro is loaded only for
// async fn main).
//
//   GPIOR0  the ready mask, kept as its complement: bit j clear means task
//           slot j is ready (polled in the next round)
//   GPIOR1  what happened since the round started, set by interrupts:
//           b0 a wake, b1 a pin change, b2 a tick
//   GPIOR2  what GPIOR1 held when this round started

use hal.cpu

// A future that is pending at its first poll and ready at the next: what
// a wait written in Mote suspends on (docs/exec.md §2).
#[intrinsic] pub async fn pending()

// Something a task may wait for has happened: every task is polled in the
// next round. Async lowering calls it where a flag some task waits on is
// set, a task finishes or is cancelled; an ISR may call it (one sbi).
#[isr_safe]
pub fn wake() {
    if exec_full() {
        wake_bits(0xFFFF_FFFF)   // the full executor: every task (docs/exec.md §14.3)
    } else {
        GPIOR1.b0 = 1
    }
}

// Slot `slot` is ready: async lowering calls this where a spawn starts a
// task.
pub fn ready(slot: u8) {
    if exec_full() {
        wake_bits((1 as u32) << slot)   // its waker (docs/exec.md §14.3)
    } else {
        GPIOR0 = GPIOR0 & ~(1 << (slot & 7))
    }
}

// The round's events: a tick of hal.timer's clock, a pin change.
pub fn ticked() -> bool { GPIOR2.b2 == 1 }
pub fn changed() -> bool { GPIOR2.b1 == 1 }

// One turn of .block()'s loop on a wait of these events where no executor
// runs (docs/exec.md §3.3): what happened since the last turn becomes this
// turn's events, as the executor's round makes them. Async lowering calls
// it before each poll of the blocked future. Interrupts are off for the
// move, so no event is lost; a program that waits on these events binds
// their handlers, so the startup has turned them on (docs/avr.md §3).
pub fn spin() {
    cpu.cli()
    let ev = GPIOR1 as u8
    GPIOR1 = 0
    cpu.sei()
    GPIOR2 = ev
}
