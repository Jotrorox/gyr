// mote: timing --strict-timing
// The rule of docs/stack.md §10.2: an ISR with a budget runs from XIP
// flash unless it is #[ram], so its cycles are only bounded (its worst
// case and the misses of its cache lines), and --strict-timing refuses it.
// Without --strict-timing the bound is checked against the budget and the
// build goes on (test/thumb/stack/budget.mt). budget.mt is the same
// handler with #[ram].
static ticks: Atomic<u32> = Atomic.new(0)

#[isr(TIMER_IRQ_0, budget = 40.cycles())]
// error@+1: the isr alarm (TIMER_IRQ_0) has a budget of 40 cycles, but it runs from XIP flash, so its cycles are only bounded (up to 318 with the misses of XIP flash); mark it #[ram] to place it in SRAM, where its cycles are exact
fn alarm() {
    TIMER_INTR = 1
    TIMER_ALARM0 = TIMER_ALARM0 +% 100
    ticks.add(1)
}

fn main() -> never {
    TIMER_INTE.alarm_0 = 1
    NVIC_ISER.timer_irq_0 = 1
    loop {}
}
