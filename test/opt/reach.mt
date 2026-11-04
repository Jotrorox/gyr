// mote: ir -v --after async --std ../../std --target attiny85
// Reachability (docs/passes.md §2): main and every #[isr] are entry
// points; what they do not reach is deleted before codegen. `unused` and
// `also_unused` (which only `unused` calls) are absent from the dump, and
// so is the static only they read; the string literal in `greet` stays
// with it. -v lists the entry points, what was not reached, and the
// vectors the handlers bind.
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
