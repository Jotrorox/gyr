// The ATmega328P's USART0 as a UartTx (doc.pdf, "Hardware buses via
// traits: ... UartTx"): 8N1 at double speed (U2X0), UBRR0 from the
// configured clock and the baud, the transmitter on TXD, PD1 (the Uno's
// D1, wired to its USB-serial bridge). The baud is the type's value
// argument, so the log table names the pin and the baud (docs/fmt.md §4)
// and mote sim decodes the log (docs/sim.md §8.6):
//
//     var log = fmt.logger(usart.tx(PD1, baud = 38400))
//
// At 16 MHz, 38400 baud is UBRR0 = 51 with U2X0: 38 461.5 baud, 0.16 %
// fast. The receiver is not in Phase 1.

use hal.device.Pin
use hal.devices.atmega328p.{UBRR0, UCSR0A, UCSR0B, UDR0}

// The transmitter, and the pin it claims (its TX pin, PD1).
pub affine struct Usart<baud: u32> { bit: u8 }

// Claims p, the USART's TX pin, and turns the transmitter on: UBRR0 =
// round(clock / (8 x baud)) - 1, U2X0, TXEN0 (UCSR0C keeps its 8N1).
#[claim(p)]
pub fn tx<baud: u32>(p: Pin) -> Usart<baud> {
    let ubrr = (DEVICE.clock / 1.hz() + 4 * baud) / (8 * baud) - 1
    UBRR0.ubrr0 = ubrr as u16
    UCSR0A = 0x02               // u2x0
    UCSR0B = 0x08               // txen0
    Usart { bit: p.bit }
}

// Sends b once the data register is empty (UartTx's method: async, and
// it never suspends, docs/async.md §10). Interrupts stay on.
pub async fn write<baud: u32>(t: &mut Usart<baud>, b: u8) {
    while UCSR0A.udre0 == 0 {}
    UDR0 = b
}
