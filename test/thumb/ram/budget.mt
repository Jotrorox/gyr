// mote: timing --strict-timing
// An ISR with a budget under --strict-timing (docs/stack.md §5, §10.2):
// `alarm` is #[ram], so it and everything it runs are in SRAM and its
// cycles are exact; it meets its budget of 40 cycles. TIMER's alarm 0
// fires every 100 us; budget.run.sim measures the handler in the
// simulator, with the XIP cache on: exactly these cycles, no miss.
// err_budget_xip.mt is the same handler without #[ram].
use hal.cpu

static ticks: Atomic<u32> = Atomic.new(0)

#[isr(TIMER_IRQ_0, budget = 40.cycles())]
#[ram]
fn alarm() {
    TIMER_INTR = 1
    TIMER_ALARM0 = TIMER_ALARM0 +% 100
    ticks.add(1)
}

fn main() -> never {
    RESETS_RESET.timer = 0
    while RESETS_RESET_DONE.timer == 0 {}
    TIMER_ALARM0 = TIMER_TIMELR +% 100
    TIMER_INTE.alarm_0 = 1
    NVIC_ISER.timer_irq_0 = 1
    loop { cpu.cpu_sleep(false) }
}
