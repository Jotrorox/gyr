// mote: check --std ../../std --target attiny85
// What an ISR may do (docs/calls.md §2): call #[isr_safe] functions, at
// any depth, generic ones included, and std's exec.event.wake(); use the
// built-in methods (an Atomic's, a Critical's, a Duration's spin); read
// constants, flash statics and statics without `var`; touch an Atomic or
// a Critical static, `var` or not; write registers. A function only main
// calls may touch a static var and need not be #[isr_safe].
use exec.event

const STEP: u8 = 3
static TABLE: [u8; 4] = [1, 2, 4, 8]
static FONT: [u8; 2] in flash = [5, 6]
static ticks: Atomic<u16> = Atomic.new(0)
static var flag: Atomic<bool> = Atomic.new(false)
static last: Critical<u32> = Critical.new(0)
static var count: u8 = 0

#[isr_safe]
fn pick<T>(a: T, b: T, first: bool) -> T { if first { a } else { b } }

#[isr_safe]
fn step(x: u8) -> u8 { pick(x +% STEP, x, true) }

#[isr_safe]
fn bump() { ticks.add(step(TABLE[1]) as u16) }

#[isr(TIMER0_OVF)]
fn tick() {
    bump()
    flag.store(true)
    last.set(last.get() +% FONT[0] as u32)
    event.wake()
    GPIOR1.b2 = 1
    2.us().spin()
}

#[isr(PCINT0)]
fn changed() { bump() }

fn helper() { count +%= 1 }

fn main() -> never {
    loop {
        helper()
        if flag.swap(false) { count = 0 }
    }
}
