// The micro executor's clock (docs/exec.md §4): Timer0 counts the system
// clock divided by 64, and each overflow (256 counts) is a tick, 16.384 ms
// at the ATtiny85's 1 MHz. The overflow's handler only records the tick
// in the executor's event byte; the tasks count their own waits down in
// the round that follows (timer.after). This module binds TIMER0_OVF only
// when a program uses it (docs/passes.md §2), through timer.after, which
// calls wanted(); the executor starts Timer0 when the vector is bound.

// One tick, from the device's clock: 256 × 64 cycles.
pub const TICK: Duration = (16_384_000_000_000 / (DEVICE.clock / 1.hz()) as u64).ns()

#[isr(TIMER0_OVF)]
fn overflow() { GPIOR1.b2 = 1 }

// A wait on the tick: calling it is what makes a program use this module
// and so bind the handler above. It does nothing else.
pub fn wanted() {}
