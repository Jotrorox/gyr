// UART0 on an ESP part (docs/manifest.md §24.6, docs/fmt.md §2): the
// ESP32-C3's UART0 as a hal.traits.UartTx and UartRx, 8N1 with its 128-byte
// FIFOs. The UART runs from the APB clock, 80 MHz whenever the CPU runs
// from the PLL (the manifest's clock_init), and the baud is the type's
// value argument, so the divisor is a comptime constant: CLKDIV = 80 MHz /
// baud, its integer part in clkdiv and its fraction in sixteenths in frag
// (115200 baud: 694 + 7/16, 0.0006 % off). The log table names the
// transmitter's pin and baud, so mote sim decodes a program's deferred log
// (docs/fmt.md §4):
//
//     var log = fmt.logger(uart.tx(GPIO21, baud = 115200))
//
// TXD and RXD go through the GPIO matrix (signal 6 both ways, the C3's
// U0TXD_OUT and U0RXD_IN), so any pin will do; GPIO21 and GPIO20 are the
// pins whose function 0 is UART0's, where the ROM and the second stage
// print. The receiver spins on its FIFO: its interrupt comes with the RV32
// backend's startup (docs/manifest.md §24.6).

use hal.device.Pin
use hal.gpio
use hal.device.Pull

// The transmitter and the receiver, and the pins they claim. The
// transmitter's type holds the baud, as a UART's must for the log table
// (docs/fmt.md §4).
pub affine struct Tx<baud: u32> { bit: u8 }
pub affine struct Rx { bit: u8 }

// The APB clock the UART counts (SYSTEM's CPU_PER_CONF on the PLL).
const APB_HZ: u32 = 80_000_000

// UART0 clocked and out of reset, its core clock the APB clock, undivided,
// and its divisor for baud.
fn on(baud: u32) {
    SYSTEM_PERIP_CLK_EN0.uart_clk_en = 1
    SYSTEM_PERIP_RST_EN0.uart_rst = 0
    UART0_CLK_CONF = 1 << 25 | 1 << 24 | 1 << 22 | 1 << 20   // rx_sclk_en, tx_sclk_en, sclk_en, sclk_sel 1 (APB)
    let div = 16 * APB_HZ / baud
    UART0_CLKDIV = div >> 4 | (div & 15) << 20
    UART0_CONF0.bit_num = 3      // 8 bits, no parity, one stop bit
}

// Claims p, UART0's TX pin, and turns the UART on.
#[claim(p)]
pub fn tx<baud: u32>(p: Pin) -> Tx<baud> {
    on(baud)
    gpio.out_sel(p.bit, 6)         // U0TXD_OUT, its enable the UART's
    gpio.matrix(p.bit, Pull.Floating)
    Tx { bit: p.bit }
}

// Claims p, UART0's RX pin, and turns the UART on.
#[claim(p)]
pub fn rx<baud: u32>(p: Pin) -> Rx {
    on(baud)
    gpio.matrix(p.bit, Pull.Up)
    GPIO_FUNC6_IN_SEL_CFG = 1 << 6 | p.bit as u32   // U0RXD_IN from the pin, through the matrix
    Rx { bit: p.bit }
}

// Sends b once the TX FIFO has room (UartTx's method: async, and it never
// suspends). Interrupts stay on.
pub async fn write<baud: u32>(t: &mut Tx<baud>, b: u8) {
    while UART0_STATUS.txfifo_cnt >= 127 {}
    UART0_FIFO = b as u32
}

// The next byte received (UartRx's method): it waits on the RX FIFO, and
// never suspends.
pub async fn read(r: &mut Rx) -> u8 {
    while UART0_STATUS.rxfifo_cnt == 0 {}
    UART0_FIFO.rxfifo_rd_byte as u8
}
