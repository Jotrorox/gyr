// mote: size --std ../../../std --target esp32c3
// GPIO edge waits on the ESP32-C3 (Phase 3 task 56): hal.pcint turns on
// the falling-edge interrupt of the SuperMini's BOOT button (GPIO9, pulled
// up), whose source GPIO the startup routes to a CPU line; the task sleeps
// in btn.edge() until a press, toggles the LED (GPIO8), and waits 5 ms
// before it looks again.
use hal.{gpio, pcint, timer}

async fn main() -> never {
    let led = gpio.output(gpio.pin(GPIO8))
    let btn = gpio.input(gpio.pin(GPIO9), pullup)
    pcint.enable(btn, falling)
    loop {
        await btn.edge(falling)
        led.toggle()
        await timer.after(5.ms())
    }
}
