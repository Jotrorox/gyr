// mote: size --target attiny85
// Task 12's done criterion, checked on the image (docs/passes.md §2,
// docs/avr.md §11): what no entry point reaches is absent from the .hex.
// The size table lists every part and static of the image: `unused` and
// `also_unused` (which only `unused` calls) are not there, nor is the
// static `table` only they read; the string literal in `greet` stays with
// it. test/opt/reach.mt shows the same program after the passes.
use hal.devices.attiny85.{PORTB, TIFR}

static count: Atomic<u8> = Atomic.new(0)
static table: [u8; 4] = [1, 2, 4, 8]

fn also_unused() -> u8 { table[1] }
fn unused() -> u8 { also_unused() +% 1 }

fn greet() -> usize { "hi".len() }

fn led(on: bool) {
    PORTB.pb0 = on as u8
}

fn blink() {
    led(true)
    led(false)
}

#[isr(TIMER0_OVF)]
fn tick() {
    TIFR.tov0 = 1
    count.add(1)
}

fn main() -> never {
    let n = greet()
    loop { blink() }
}
