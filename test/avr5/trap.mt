// mote: build --asm
// A trap on big5, whose flash is larger than rjmp's reach: the checks call
// their stub with `call` (two words), so the handler takes 2 from the
// return address to get the word address of the call (docs/avr.md §6.3,
// §7), and starts the watchdog through SYSTEM.watchdog, WDTCSR, which is
// in extended I/O (sts). trap.run.sim runs it to the reset.
use hal.gpio

fn main() -> never {
    let btn = gpio.pin(PB0).input(pullup)
    var n: u8 = 250
    loop {
        if btn.is_high() { n = n + 1 }
    }
}
