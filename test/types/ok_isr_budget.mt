// mote: check
// Attribute arguments may use units.
static ticks: Atomic<u16> = Atomic.new(0)
#[isr(TIMER0_OVF, budget = 40.cycles())]
#[ram]
fn tick() { ticks.add(1) }
