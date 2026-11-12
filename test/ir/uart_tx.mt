// mote: ir --target attiny85 --verify
// hal.uart's write is `intrinsic uart_tx(mask, byte, baud)` (docs/ir.md
// §4): the baud is the type's value argument, an immediate from lowering;
// the mask folds to an immediate once write is inlined into main
// (docs/passes.md §4), and the backend calls its transmitter for the bit
// time the clock and the baud give (docs/avr.md §6.9).
use hal.uart

fn main() -> never {
    var tx = uart.soft_tx(PB2, baud = 9600)
    for b in "ok\n" { tx.write(b).block() }
    loop {}
}
