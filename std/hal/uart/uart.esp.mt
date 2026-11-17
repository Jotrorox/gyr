// UART0 on an ESP part (docs/manifest.md §24.6, docs/fmt.md §2): the
// ESP32-C3's and the ESP32-C6's UART0 as a hal.traits.UartTx and UartRx,
// 8N1 with its 128-byte FIFOs. The UART runs from the APB clock, 80 MHz whenever the CPU runs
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
// print. The receiver sleeps: with its FIFO empty, read turns on the
// receive interrupt (hal.uart.irq) and waits; .block() spins on the FIFO.

use exec.event
use hal.device.Pin
use hal.gpio
use hal.device.Pull
use hal.uart.irq as rxirq

// The transmitter and the receiver, and the pins they claim. The
// transmitter's type holds the baud, as a UART's must for the log table
// (docs/fmt.md §4).
pub affine struct Tx<baud: u32> { bit: u8 }
pub affine struct Rx { bit: u8 }

// UART0 clocked and out of reset by the manifest's uart0_clock (the C3's
// SYSTEM and its own CLK_CONF, the C6's PCR: docs/manifest.md §24.6), its
// divisor for baud from the manifest's UART0_SCLK_HZ, 8N1, then
// uart0_update (the C6's REG_UPDATE).
fn on(baud: u32) {
    uart0_clock()
    let div = 16 * UART0_SCLK_HZ / baud
    UART0_CLKDIV = div >> 4 | (div & 15) << 20
    UART0_CONF0.bit_num = 3      // 8 bits, no parity, one stop bit
    uart0_update()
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
    // the pin first, pulled up, so the receiver never sees the line low
    gpio.matrix(p.bit, Pull.Up)
    GPIO_FUNC6_IN_SEL_CFG = IN_SEL_ON | p.bit as u32   // U0RXD_IN from the pin, through the matrix
    on(baud)
    UART0_CONF0.rxfifo_rst = 1       // nothing the line did before counts
    UART0_CONF0.rxfifo_rst = 0
    uart0_update()
    Rx { bit: p.bit }
}

// Sends b once the TX FIFO has room (UartTx's method: async, and it never
// suspends). Interrupts stay on.
pub async fn write<baud: u32>(t: &mut Tx<baud>, b: u8) {
    while UART0_STATUS.txfifo_cnt >= 127 {}
    UART0_FIFO = b as u32
}

// The next byte received (UartRx's method). With the RX FIFO empty it
// turns on the receive interrupt, rxfifo_full over a threshold of 0 (one
// byte; whose handler, in hal.uart.irq, turns it off and wakes the tasks)
// and waits; .block() spins on the FIFO. A byte the 128-byte FIFO has no
// room for is lost.
pub async fn read(r: &mut Rx) -> u8 {
    rxirq.wanted()
    loop {
        if UART0_STATUS.rxfifo_cnt != 0 { return UART0_FIFO.rxfifo_rd_byte as u8 }
        event.register(&rxirq.RX)   // its waker slot (docs/exec.md §14.5), before the interrupt
        UART0_CONF1.rxfifo_full_thrhd = 0
        uart0_update()
        UART0_INT_CLR = 1
        UART0_INT_ENA = 1           // rxfifo_full_int_ena
        await event.pending()
    }
}
