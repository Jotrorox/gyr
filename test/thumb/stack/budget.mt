// mote: timing
// #[isr(V, budget = …)] on the RP2040 (docs/stack.md §5, §10, §10.2):
// `alarm` runs from XIP flash, so its budget is checked against its bound,
// its worst case and the misses of its cache lines, which is over: the
// build warns. `edge` is #[ram], exact, and meets its budget, given as a
// duration (1 us at 125 MHz is 125 cycles). The exception's entry and
// return come on top (30 cycles). budget_strict.mt makes an ISR over its
// budget an error; test/thumb/ram/err_budget_xip.mt refuses one in flash.
static ticks: Atomic<u32> = Atomic.new(0)
static changed: Atomic<bool> = Atomic.new(false)

#[isr(TIMER_IRQ_0, budget = 10.cycles())]
fn alarm() {
    TIMER_INTR = 1
    ticks.add(1)
}

#[isr(IO_IRQ_BANK0, budget = 1.us())]
#[ram]
fn edge() {
    IO_BANK0_INTR0 = IO_BANK0_PROC0_INTS0 as u32
    changed.store(true)
}

fn main() -> never {
    loop {}
}
