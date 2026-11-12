// mote: check --target attiny85
// 115200 baud is beyond the factory 1 MHz: the nearest bit time, 9
// cycles, is 3.6 % off; and 250000 baud would be 4 cycles, fewer than the
// transmitter's loop needs (docs/avr.md §6.9). The manifest pass checks
// the bit time at the call, against the clock.
use hal.uart

fn main() -> never {
    var fast = uart.soft_tx(PB2, baud = 115200) // error@+0: the soft UART cannot send 115200 baud on the attiny85 at 1000000 Hz: the nearest bit time, 9 cycles, is 3.6 % off (at most 2 %)
    var faster = uart.soft_tx(PB3, baud = 250000) // error@+0: the soft UART cannot send 250000 baud on the attiny85 at 1000000 Hz: a bit would be 4 cycles, and the transmitter needs at least 9
    fast.write(1).block()
    faster.write(2).block()
    loop {}
}
