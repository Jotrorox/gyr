// mote: build --target attiny85 -o /dev/null
// mote build's one-line bar (doc.pdf: mote build "prints flash, static
// RAM, data-stack regions and worst-case stack as a one-line bar";
// docs/avr.md §11): the first line of mote size, printed after the image
// is written (on stderr when -o - writes the image to stdout, hex.mt).
// Phase 1 has no data stacks, so the bar has no field for them.
use hal.{gpio, timer}

const BLINK: Duration = 500.ms()

fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        led.toggle()
        timer.delay(BLINK)
    }
}
