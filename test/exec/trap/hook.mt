// mote: size --target attiny85
// doc.pdf, "Traps": the trap handler "calls the optional #[trap] fn
// on_trap(t: Trap), and resets through the watchdog". Here the hook
// records the reason in SEEN (an overflow: 1) and drives PB1 high before
// the reset; the hook may not trap itself (it is #[checkfree], docs/avr.md
// §7). hook.run.sim runs it.
use hal.{gpio, power}
use hal.power.Trap

static SEEN: Atomic<u8> = Atomic.new(0)

#[trap]
fn on_trap(t: Trap) {
    SEEN.store(t.reason() as u8)
    DDRB.ddb1 = 1
    PORTB.pb1 = 1
}

fn main() -> never {
    var x = PINB as u8
    loop {
        x = x + 50
    }
}
