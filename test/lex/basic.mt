// mote: lex
use hal.{gpio, timer}

const BLINK: Duration = 500.ms()

fn main() -> never {
    let led = gpio.pin(PB0).output()
    loop {
        led.toggle()
        timer.delay(BLINK)
    }
}
