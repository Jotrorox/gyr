// mote: ir --after lower --std ../../std --target attiny85 --verify
// An #[isr] function starts with isr_enter and leaves with isr_exit
// (reti) on every path; Atomic operations are intrinsics on the static's
// address. The header carries the vector, for task 12's entry points.
use hal.devices.attiny85.{TIFR, PORTB}

static ticks: Atomic<u16> = Atomic.new(0)
static seen: Atomic<u8> = Atomic.new(0)

#[isr(TIMER0_OVF)]
fn tick() {
    TIFR.tov0 = 1
    ticks.add(1)
    if seen.load() > 9 { return }
    seen.add(1)
}

#[isr(PCINT0)]
fn changed() { PORTB.pb4 ^= 1 }

fn now() -> u16 { ticks.load() }
fn reset() { ticks.store(0) }
fn back() { ticks.sub(1) }

fn main() -> never {
    loop {
        if now() > 1000 { reset() }
    }
}
