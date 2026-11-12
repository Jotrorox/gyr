// UART0 on a Cortex-M part (docs/fmt.md §2, docs/exec.md §13): the
// RP2040's PL011 as a hal.traits.UartTx and UartRx, 8N1 with its FIFOs on.
// The baud is the type's value argument, so the divisor is a comptime
// constant from the configured clock (clk_peri runs from clk_sys,
// docs/manifest.md §16.3): BAUDDIV = clock / (16 × baud), its integer part
// in IBRD and its fraction in 64ths in FBRD, rounded as the pico-sdk
// rounds it; 115200 baud at 125 MHz is 67 + 52/64 (0.002 % off). The log
// table names the transmitter's pin and baud, so mote sim decodes a
// program's deferred log (docs/fmt.md §4):
//
//     var log = fmt.logger(uart.tx(GPIO0, baud = 115200))
//
// TX on GPIO0, GPIO12, GPIO16 or GPIO28 and RX on GPIO1, GPIO13, GPIO17
// or GPIO29 (the pins whose function 2 is UART0, datasheet §2.19.2).

use exec.event
use hal.device.Pin
use hal.gpio
use hal.traits.{DmaDir, DmaTarget}
use hal.uart.irq as rxirq

// The transmitter and the receiver, and the pins they claim. The
// transmitter's type holds the baud, as a UART's must for the log table
// (docs/fmt.md §4); the receiver's does not, so that read, which binds the
// receive interrupt's handler, is no instance (docs/passes.md §2: a
// library's handler is bound by what pass_reach keeps, before instances).
pub affine struct Tx<baud: u32> { bit: u8 }
pub affine struct Rx { bit: u8 }

// UART0 out of reset (the HAL takes a block out of reset where it uses
// it), its divisors for baud, 8 bits with the FIFOs, then on with its
// transmitter and receiver.
fn on(baud: u32) {
    RESETS_RESET.uart0 = 0
    while RESETS_RESET_DONE.uart0 == 0 {}
    let div = 8 * (DEVICE.clock / 1.hz()) / baud + 1
    UART0_IBRD = div >> 7
    UART0_FBRD = (div & 0x7F) >> 1
    UART0_LCR_H = 0x70          // wlen 8 bits, fen
    UART0_CR = 0x301            // uarten, txe, rxe
}

// Claims p, UART0's TX pin, and turns the UART on.
#[claim(p)]
pub fn tx<baud: u32>(p: Pin) -> Tx<baud> {
    gpio.banks_on()
    on(baud)
    gpio.function(p.bit, 2)
    Tx { bit: p.bit }
}

// Claims p, UART0's RX pin, and turns the UART on.
#[claim(p)]
pub fn rx<baud: u32>(p: Pin) -> Rx {
    gpio.banks_on()
    on(baud)
    gpio.function(p.bit, 2)
    Rx { bit: p.bit }
}

// Sends b once the TX FIFO has room (UartTx's method: async, and it never
// suspends). Interrupts stay on.
pub async fn write<baud: u32>(t: &mut Tx<baud>, b: u8) {
    while UART0_FR.txff == 1 {}
    UART0_DR = b as u32
}

// The next byte received (UartRx's method). With the RX FIFO empty it
// turns on the receive and timeout interrupts (whose handler, in
// hal.uart.irq, turns them off and wakes the tasks) and waits; .block()
// spins on the FIFO. A byte the FIFO had no room for is lost (the PL011's
// overrun).
pub async fn read(r: &mut Rx) -> u8 {
    rxirq.wanted()
    loop {
        if UART0_FR.rxfe == 0 { return UART0_DR.data as u8 }
        event.register(&rxirq.RX)   // its waker slot (docs/exec.md §14.5), before the interrupt
        UART0_IMSC = 0x50           // rxim, rtim
        uart0_irq_on()                // NVIC_ISER for UART0_IRQ: the manifest knows its word
        await event.pending()
    }
}

// The transmitter and the receiver as a DMA's other end (docs/dma.md §2):
// UART0's data register, paced by its TX DREQ (a free place in the TX
// FIFO) or RX DREQ (a byte in the RX FIFO), whose requests DMACR turns on
// here. hal.dma's start(ch, buf, tx.tx_dma()) sends a buffer's bytes;
// rx.rx_dma() fills one as bytes come.
pub fn tx_dma<baud: u32>(t: &Tx<baud>) -> DmaTarget {
    UART0_DMACR.txdmae = 1
    DmaTarget { addr: UART0_DR_ADDR, dreq: DREQ_UART0_TX, dir: DmaDir.ToPeripheral }
}

pub fn rx_dma(r: &Rx) -> DmaTarget {
    UART0_DMACR.rxdmae = 1
    DmaTarget { addr: UART0_DR_ADDR, dreq: DREQ_UART0_RX, dir: DmaDir.FromPeripheral }
}
