// The timer's interrupt for the cpu engine's state slot 1 in isr mode
// (docs/program.md §17.11): Timer1's compare B runs the step that is due
// and arms the next one. This module binds TIMER1_COMPB only when a
// program in isr mode is loaded on slot 1: the compiler calls
// hal.engines.cpu's loaded2() at its load, which calls wanted().

use hal.engines.cpu

#[isr(TIMER1_COMPB)]
fn fired() {
    cpu.isr_step<1>()
}

pub fn wanted() {}
