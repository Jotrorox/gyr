// The timer's interrupt for the cpu engine's state slot 0 in isr mode
// (docs/program.md §17.11): TIMER's alarm 1 (alarm 0 is the executor's)
// runs the step that is due and arms the next one. This module binds
// TIMER_IRQ_1 only when a program in isr mode is loaded on slot 0: the
// compiler calls hal.engines.cpu's loaded1() at its load, which calls
// wanted().

use hal.engines.cpu

#[isr(TIMER_IRQ_1)]
fn fired() {
    cpu_timer_ack0()
    cpu.isr_step<0>()
}

pub fn wanted() {}
