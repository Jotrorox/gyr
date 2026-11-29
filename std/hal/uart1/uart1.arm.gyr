// UART1's transmitter on a Cortex-M part (docs/fmt.md §2): the second
// PL011 of the RP2040 and the RP2350, as hal.uart's UART0 is, for a
// program whose UART0 is taken — the ws2812 example's frame log beside its
// console (docs/drivers.md §9.5):
//
//     var log = fmt.logger(uart1.tx(GPIO4, baud = 115200))
//
// TX on GPIO4, GPIO8, GPIO20 or GPIO24 (the pins whose function 2 is
// UART1, datasheet §2.19.2). 8N1 with the FIFOs on; the divisor is a
// comptime constant from the configured clock, as hal.uart's. It is a
// Cortex-M part's only: on AVR the module has no file.

use hal.device.Pin
use hal.gpio

// The transmitter and the pin it claims; its type holds the baud, as a
// UART's must for the log table (docs/fmt.md §4).
pub affine struct Tx<baud: u32> { bit: u8 }

// Claims p, UART1's TX pin, and turns UART1 on: out of reset, its
// divisors for baud, 8 bits with the FIFOs, its transmitter on.
#[claim(p)]
pub fn tx<baud: u32>(p: Pin) -> Tx<baud> {
    gpio.banks_on()
    RESETS_RESET.uart1 = 0
    while RESETS_RESET_DONE.uart1 == 0 {}
    let div = 8 * (DEVICE.clock / 1.hz()) / baud + 1
    UART1_IBRD = div >> 7
    UART1_FBRD = (div & 0x7F) >> 1
    UART1_LCR_H = 0x70          // wlen 8 bits, fen
    UART1_CR = 0x101            // uarten, txe
    gpio.function(p.bit, 2)
    Tx { bit: p.bit }
}

// Sends b once the TX FIFO has room (UartTx's method: async, and it never
// suspends). Interrupts stay on.
pub async fn write<baud: u32>(t: &mut Tx<baud>, b: u8) {
    while UART1_FR.txff == 1 {}
    UART1_DR = b as u32
}
