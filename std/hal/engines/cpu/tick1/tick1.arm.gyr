// The timer's interrupt for the cpu engine's state slot 1 in isr mode
// (docs/program.md §17.11): TIMER's alarm 2 (alarm 0 is the executor's)
// runs the step that is due and arms the next one. This module binds
// TIMER_IRQ_2 only when a program in isr mode is loaded on slot 1: the
// compiler calls hal.engines.cpu's loaded2() at its load, which calls
// wanted().

use hal.engines.cpu

#[isr(TIMER_IRQ_2)]
fn fired() {
    cpu_timer_ack1()
    cpu.isr_step<1>()
}

pub fn wanted() {}
