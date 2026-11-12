// mote: check --std ../../../std --target atmega328p
// async fn main on the ATmega328P: the micro executor finds Timer0 and
// sleep control through the manifest's exec_tick and exec_sleep, and its
// event bytes in the device prelude (docs/exec.md §7), so it checks on any
// part whose manifest gives them.
use hal.{gpio, timer}

async fn main() -> never {
    let led = gpio.pin(PB5).output()
    loop {
        led.toggle()
        await timer.after(500.ms())
    }
}
