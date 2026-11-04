// mote: build --target attiny85 -o -
// A budget is a constant number of cycles (or a duration): docs/stack.md §5.
static ticks: Atomic<u16> = Atomic.new(0)

// error@+1: the budget of an #[isr] is a constant number of cycles, as in budget = 40.cycles()
#[isr(TIMER0_OVF, budget = 40)]
fn tick() { ticks.add(1) }

fn main() -> never {
    TIMSK.toie0 = 1
    loop {}
}
