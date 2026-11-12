// mote: check --target atmega328p
// A function that declares a growing array cannot run in two contexts
// (docs/stacks.md §3.3): main's call and the ISR's would put the same
// array on one stack, and the interrupt may land in the middle of main's
// push.
use hal.devices.atmega328p.TIMSK0

static TICKS: Atomic<u8> = Atomic.new(0)

#[isr_safe]
// error@+1: 'count' declares the growing array 'xs' and runs both in main and in ISR 'tick': arrays of two contexts never share a stack (docs/stacks.md §3.3)
fn count() -> u8 {
    var xs: [u8; >..] = [1, 2]
    xs.len() as u8
}

#[isr(TIMER0_OVF)]
fn tick() { TICKS.add(count()) }

fn main() -> never {
    TIMSK0.toie0 = 1
    TICKS.add(count())
    loop {}
}
