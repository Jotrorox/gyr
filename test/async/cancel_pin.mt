// mote: ir --after async --std ../../std --target attiny85 --verify
// Cancelling a task that holds a claimed pin releases the pin
// (docs/async.md §7). blink owns `led`, an affine Output made by a
// #[claim] function, at its await; main cancels it through its handle.
// The cancel bit is tested on entry to blink.poll, which then calls
// blink.cancel: in either state the task can be in (START, never polled,
// or suspended at point 0) it calls the closer `release` on the field
// that holds the pin. Nothing in the program calls release itself: the
// pass finds it by the rule (a function named close or release in the
// type's module, taking it by value) and lowers it.
use hal.device.Pin
use hal.devices.attiny85.{PB0, PORTB}

affine struct Output { pin: Pin }

#[claim(p)]
fn output(p: Pin) -> Output { Output { pin: p } }

fn release(o: Output) -> Pin {
    let Output { pin } = o
    pin
}

fn toggle(o: &Output) { PORTB ^= 1 << o.pin.bit }

static TICK: Atomic<bool> = Atomic.new(false)

async fn blink(led: Output) -> never {
    loop {
        toggle(&led)
        await TICK.wait()
    }
}

async fn main() {
    match spawn blink(output(PB0)) {
        Ok(h) => {
            await TICK.wait()
            h.cancel()
        }
        Err(b) => b.led.leak(),  // no free slot: the pin comes back
    }
}
