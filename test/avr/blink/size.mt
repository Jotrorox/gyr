// mote: size --target attiny85
// The Phase 1 size gate (task 16, doc.pdf: "Mote compiles a blinking LED
// to under 120 bytes on an ATtiny85"): doc.pdf's blink, as blink.mt has
// it, measured by mote size. This golden locks the number; bench/size.sh
// fails when blink passes 120 bytes.
use hal.{gpio, timer}

const BLINK: Duration = 500.ms()

fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        led.toggle()
        timer.delay(BLINK)
    }
}
