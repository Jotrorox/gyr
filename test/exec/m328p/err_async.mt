// mote: check --std ../../../std --target atmega328p
// The micro executor drives the ATtiny85's Timer0 and sleep control
// (docs/exec.md §7): async fn main on the ATmega328P is one error at
// main.
use hal.{gpio, timer}

// error@+1: module exec.micro is written for the attiny85 (it uses hal.devices.attiny85), and the program's device is the atmega328p
async fn main() -> never {
    let led = gpio.pin(PB5).output()
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
