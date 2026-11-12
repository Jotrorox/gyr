// mote: timing --strict-timing --target rp2350
// budget.mt on the RP2350 (docs/stack.md §10.1, §10.2), its timer TIMER0:
// the #[ram] handler is exact on the Cortex-M33 and meets its budget. It
// sets a flag: an Atomic<u32>'s add is an LDREX/STREX loop there, whose
// passes no count bounds. budget_rp2350.run.sim measures it.
use hal.cpu

static fired: Atomic<bool> = Atomic.new(false)

#[isr(TIMER_IRQ_0, budget = 40.cycles())]
#[ram]
fn alarm() {
    TIMER0_INTR = 1
    TIMER0_ALARM0 = TIMER0_ALARM0 +% 100
    fired.store(true)
}

fn main() -> never {
    RESETS_RESET.timer0 = 0
    while RESETS_RESET_DONE.timer0 == 0 {}
    TIMER0_ALARM0 = TIMER0_TIMERAWL +% 100
    TIMER0_INTE.alarm_0 = 1
    NVIC_ISER.timer_irq_0 = 1
    loop { cpu.cpu_sleep(false) }
}
