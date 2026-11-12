// hal.uart on the RP2040 and the RP2350 under mote test (docs/fmt.md §2,
// docs/exec.md §13): UART0 out of reset with the divisors of 115200 baud
// at the configured clock (125 MHz: 67 + 52/64; 150 MHz: 81 + 24/64), 8
// bits with the FIFOs, the transmitter and receiver on, and its pins on
// function 2; a byte written is sent.
use hal.uart

const MHZ: u32 = DEVICE.clock / 1.hz() / 1000000

#[test]
fn transmitter_setup() {
    var tx = uart.tx(GPIO0, baud = 115200)
    assert(RESETS_RESET_DONE.uart0 == 1)
    if MHZ == 125 {
        assert(UART0_IBRD as u32 == 67 && UART0_FBRD as u32 == 52)
    } else {
        assert(UART0_IBRD as u32 == 81 && UART0_FBRD as u32 == 24)
    }
    assert(UART0_LCR_H as u32 == 0x70 && UART0_CR as u32 == 0x301)
    assert(IO_BANK0_GPIO0_CTRL.funcsel == 2)
    tx.write(0x55).block()
    tx.write(0xAA).block()
    while UART0_FR.busy == 1 {}
    assert(UART0_FR.txfe == 1)
    tx.leak()
}

// 9600 baud: 813 + 51/64 at 125 MHz, 976 + 36/64 at 150 MHz.
#[test]
fn receiver_setup() {
    var rx = uart.rx(GPIO1, baud = 9600)
    assert(IO_BANK0_GPIO1_CTRL.funcsel == 2)
    if MHZ == 125 {
        assert(UART0_IBRD as u32 == 813 && UART0_FBRD as u32 == 51)
    } else {
        assert(UART0_IBRD as u32 == 976 && UART0_FBRD as u32 == 36)
    }
    assert(UART0_FR.rxfe == 1)
    rx.leak()
}
