// The timer's interrupt for the cpu engine's state slot 0 in isr mode
// (docs/program.md §17.11): Timer1's compare A runs the step that is due
// and arms the next one. This module binds TIMER1_COMPA only when a
// program in isr mode is loaded on slot 0: the compiler calls
// hal.engines.cpu's loaded1() at its load, which calls wanted().

use hal.engines.cpu

#[isr(TIMER1_COMPA)]
fn fired() {
    cpu.isr_step<0>()
}

pub fn wanted() {}
