// mote: build --target attiny85 --asm
// A soft UART (docs/avr.md §13): "Hello, world!" at 9600 baud, 8N1, on
// PB1. Timer0 in CTC mode with OCR0A = 103 at clk/1 sets OCF0A every 104
// cycles (9615 baud at the manifest's 1 MHz, 0.2 % fast); each bit waits
// for the flag, so the code between bits only has to take less than a bit
// time. The registers are the device prelude's; the string is a [u8] in
// flash, read with lpm.
use hal.gpio
use hal.gpio.Output

fn wait_bit() {
    while TIFR.ocf0a == 0 {}
    TIFR.ocf0a = 1
}

fn send(tx: &Output, b: u8) {
    tx.set_low()
    wait_bit()
    var x = b
    for i in 0..8 {
        if x & 1 != 0 { tx.set_high() } else { tx.set_low() }
        x = x >> 1
        wait_bit()
    }
    tx.set_high()
    wait_bit()
}

fn main() -> never {
    let tx = gpio.pin(PB1).output()
    tx.set_high()
    TCCR0A.wgm0 = 2
    OCR0A = 103
    TCCR0B.cs0 = 1
    wait_bit()
    for b in "Hello, world!\n" {
        send(&tx, b)
    }
    loop {}
}
