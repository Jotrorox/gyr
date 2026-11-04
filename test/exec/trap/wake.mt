// mote: build --target attiny85 --asm
// A trap resets the part, and power.wake_cause() says why at the next
// boot (docs/exec.md §6): the first run adds until a u8 overflows, the
// trap handler writes the reason and the faulting address to the
// reserved word and resets through the watchdog; the startup marks the
// word as this boot's, and the second run finds Cause.Trap with reason
// Overflow, records it in SEEN and lights PB0.
use hal.{gpio, power}
use hal.power.{Cause, Reason}

static SEEN: Atomic<u8> = Atomic.new(0)

fn main() -> never {
    let led = gpio.pin(PB0).output()
    match power.wake_cause() {
        Some(Cause.Trap(t)) => {
            if t.reason() == Reason.Overflow {
                SEEN.store(1)
                led.set_high()
            }
            loop {}
        }
        Some(_) => SEEN.store(2),
        None => SEEN.store(3),
    }
    var x = PINB as u8
    loop {
        x = x + 50
    }
}
