// mote: check --target attiny85
// A library with an interrupt handler: it is bound only when a program
// uses the library (docs/passes.md §2), here when it calls count().
static TICKS: Atomic<u16> = Atomic.new(0)

#[isr(TIMER0_OVF)]
fn tick() { TICKS.add(1) }

pub fn count() -> u16 { TICKS.load() }

pub fn unrelated() -> u8 { 7 }
