// A soft-UART hello: "Hello, world!" at 9600 baud on PB1, bit times from
// Timer0 in CTC mode. bench/c/uart.c is the same in C; test/avr/uart runs it.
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
