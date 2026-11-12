// mote: size --stacks --target atmega328p
// An ISR's growing arrays never share a stack with main's (docs/stacks.md
// §3.3): an interrupt may land between the store of a push's top and its
// element, so each context has stacks of its own. The ISR's array lives
// within one call of it: proven at its count.
use hal.devices.atmega328p.TIMSK0

static TICKS: Atomic<u8> = Atomic.new(0)

#[isr(TIMER0_OVF)]
#[isr_safe]
fn tick() {
    var seen: [u8; >..] = []
    for i in 0..4 { seen.push(i) }
    TICKS.add(seen.len() as u8)
}

fn main() -> never {
    var log: [u8; >..] = []
    for i in 0..6 { log.push(i) }
    TIMSK0.toie0 = 1
    loop {}
}
