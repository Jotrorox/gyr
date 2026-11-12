// mote: debug --dry-run --target atmega328p --debugger avr-gdb
// mote debug with no target (docs/debug.md §7.1): no --connect, no
// [debug] target in a mote.toml, no probe; the init script loads the ELF
// file for inspection only and says how to name a target.
use hal.gpio

fn main() -> never {
    let led = gpio.pin(PB5).output()
    loop {
        led.toggle()
    }
}
