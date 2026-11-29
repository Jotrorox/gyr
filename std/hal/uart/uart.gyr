// The soft UART transmitter (docs/fmt.md §2): 8N1, idle high, least
// significant bit first, on a pin of port B, bit-banged by the
// backend's transmitter with every bit exactly clock / baud cycles
// (rounded to the nearest cycle; more than 2 % off the baud is a compile
// error, docs/avr.md §6.9) and interrupts held off for each byte. The
// baud is part of the type, so it is a constant wherever a byte is sent,
// and the clock is the configured one (docs/manifest.md §10). SoftTx
// implements hal.traits.UartTx (its write is async and never suspends),
// so std.fmt's logger is written against the trait:
//
//     var log = fmt.logger(uart.soft_tx(PB2, baud = 9600))

use hal.device.Pin

// A pin claimed for sending; mask is its bit in PORTB. The pin stays
// claimed for the whole program: a transmitter is not closed.
pub affine struct SoftTx<baud: u32> { mask: u8 }

// Claims p, drives it high (the idle line) and makes it an output.
#[claim(p)]
pub fn soft_tx<baud: u32>(p: Pin) -> SoftTx<baud> {
    let m: u8 = 1 << (p.bit & 7)
    PORTB = PORTB | m
    DDRB = DDRB | m
    SoftTx { mask: m }
}

// Sends b: the start bit, its eight bits, the stop bit, ten bit times.
// UartTx's method: async, and complete at its first poll (it never
// suspends), so `await tx.write(b)` and `tx.write(b).block()` are the
// call of the transmitter (docs/async.md §10).
pub async fn write<baud: u32>(t: &mut SoftTx<baud>, b: u8) { uart_tx(t.mask, b, baud) }

// The transmitter of the backend (docs/avr.md §6.9).
#[intrinsic] fn uart_tx(mask: u8, b: u8, baud: u32)
