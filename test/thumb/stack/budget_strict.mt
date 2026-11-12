// mote: timing --strict-timing
// --strict-timing on the RP2040 (docs/stack.md §5, §10, §10.2): both
// handlers are #[ram], so their cycles are exact; `alarm` takes more than
// its budget, which with --strict-timing is an error; `edge` meets its
// budget, given as a duration (1 us at 125 MHz is 125 cycles). The
// exception's entry and return come on top (30 cycles).
static ticks: Atomic<u32> = Atomic.new(0)
static changed: Atomic<bool> = Atomic.new(false)

#[isr(TIMER_IRQ_0, budget = 10.cycles())]
#[ram]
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
