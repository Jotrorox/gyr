// mote: timing --target attiny85
// #[isr(V, budget = …)] (docs/stack.md §5): `tick` takes more cycles than
// its budget, so every build warns, naming the cycles and the budget
// (doc.pdf: "the compiler warns when an ISR body exceeds its cycle
// budget"); `edge` meets its budget, given as a duration (50 us at the
// part's 1 MHz is 50 cycles). budget_strict.mt makes the warning an error.
static ticks: Atomic<u16> = Atomic.new(0)
static changed: Atomic<bool> = Atomic.new(false)

#[isr(TIMER0_OVF, budget = 20.cycles())]
fn tick() { ticks.add(1) }

#[isr(PCINT0, budget = 50.us())]
fn edge() { changed.store(true) }

fn main() -> never {
    TIMSK.toie0 = 1
    loop {}
}
