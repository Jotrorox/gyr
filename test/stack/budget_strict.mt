// mote: timing --target attiny85 --strict-timing
// --strict-timing makes an ISR over its budget an error (docs/stack.md §5).
static ticks: Atomic<u16> = Atomic.new(0)

#[isr(TIMER0_OVF, budget = 20.cycles())]
// error@+1: the isr tick (TIMER0_OVF) takes 24 cycles, over its budget of 20 cycles
fn tick() { ticks.add(1) }

fn main() -> never {
    TIMSK.toie0 = 1
    loop {}
}
