// mote: check
// A UartTx on big5's USART0 (docs/sim.md §8.6), for these tests: 8N1 at
// double speed, UBRR from the configured clock and the baud. The baud is
// the type's value argument, so the log table names its pin and baud
// (docs/fmt.md §4) and the simulator decodes the log.
use hal.device.Pin
use hal.devices.big5.{UBRR0, UCSR0A, UCSR0B, UDR0}

pub affine struct Usart<baud: u32> { bit: u8 }

// Claims the TX pin p and turns the transmitter on.
#[claim(p)]
pub fn tx<baud: u32>(p: Pin) -> Usart<baud> {
    let ubrr = (DEVICE.clock / 1.hz() + 4 * baud) / (8 * baud) - 1
    UBRR0.ubrr0 = ubrr as u16
    UCSR0A = 0x02               // u2x0
    UCSR0B = 0x08               // txen0
    Usart { bit: p.bit }
}

// Sends b once the data register is empty; never suspends.
pub async fn write<baud: u32>(t: &mut Usart<baud>, b: u8) {
    while UCSR0A.udre0 == 0 {}
    UDR0 = b
}
