// mote: size --target attiny85
// doc.pdf, "Traps": "a failed from_bytes in a context that demanded one"
// traps (docs/bytes.md §2). The bytes hold 2 for a bool, so from_bytes
// gives Err and .expect("frame") traps with reason 7, unwrap; the message
// is dropped on a part. At the next boot power.wake_cause() finds
// Cause.Trap with Reason.Unwrap, stores 1 in SEEN and lights PB0. A good
// frame's .unwrap() (Some) passes.
use std.bytes
use hal.{gpio, power}
use hal.power.{Cause, Reason}

struct Frame wire { a: u8, ok: bool }

static SEEN: Atomic<u8> = Atomic.new(0)

fn main() -> never {
    let led = gpio.pin(PB0).output()
    match power.wake_cause() {
        Some(Cause.Trap(t)) => {
            if t.reason() == Reason.Unwrap {
                SEEN.store(1)
                led.set_high()
            }
            loop {}
        }
        _ => {}
    }
    let fine: [u8; 2] = [7, 1]
    let f = bytes.from_bytes<Frame>(&fine).ok().unwrap()
    SEEN.store(f.a)
    let bad: [u8; 2] = [PINB as u8, 2]
    let g = bytes.from_bytes<Frame>(&bad).expect("frame")
    SEEN.store(g.a)
    loop {}
}
