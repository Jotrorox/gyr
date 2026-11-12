// The micro executor's clock (docs/exec.md §4): Timer0 counts the system
// clock divided by 64, and each overflow (256 counts) is a tick, 16.384 ms
// at the ATtiny85's 1 MHz. The overflow's handler only records the tick
// in the executor's event byte; the tasks count their own waits down in
// the round that follows (timer.after). This module binds TIMER0_OVF only
// when a program uses it (docs/passes.md §2), through timer.after, which
// calls wanted(); the executor starts Timer0 when the vector is bound.

use exec.event

// [std] tick (docs/exec.md §14.4), configured from mote.toml (0: not
// given): Timer0's prescaler, 64 by default (the manifest's exec_tick
// writes the same, its TICK_CS).
pub const STD_TICK_US: u32 = 0
pub const TICK_PRESCALER: u32 = if STD_TICK_US == 0 { 64 } else { (STD_TICK_US as u64 * (DEVICE.clock / 1.hz()) as u64 / 256_000_000) as u32 }

// One tick, from the device's clock: 256 × 64 cycles, or 256 × the
// prescaler [std] tick asks for (the manifest's TICK_PRESCALER).
pub const TICK: Duration = (256_000_000_000 * TICK_PRESCALER as u64 / (DEVICE.clock / 1.hz()) as u64).ns()

#[isr(TIMER0_OVF)]
fn overflow() {
    if event.exec_full() {
        event.clock_tick()   // the full executor's clock (docs/exec.md §14.4)
    } else {
        GPIOR1.b2 = 1
    }
}

// A wait on the tick: calling it is what makes a program use this module
// and so bind the handler above. It does nothing else.
pub fn wanted() {}
