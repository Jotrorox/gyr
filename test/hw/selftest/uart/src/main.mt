// mote: check
// The UART self-test (docs/hw.md §15, docs/exec.md §13): UART0, the
// PL011, at 115200 baud in its loopback mode (CR.LBE), so what it sends
// comes back to its own receiver with nothing wired; hal.uart turns it on,
// sends with write and receives with read, which sleeps until the
// receive interrupt.
//
//   1. 64 bytes sent one at a time each come back the same;
//   2. a burst of 16 (the FIFO takes them all) comes back the same, in
//      order, without a framing, parity, break or overrun error (RSR);
//   3. the burst takes 16 frames of 10 bits at 115200 baud, the last one
//      taken in its stop bit: 1385 µs, within 1350..1500 (the divisors
//      from clk_peri are right);
//   4. the reboot into BOOTSEL 2 s after the start.
use selftest
use hal.uart

async fn main() {
    let c = selftest.start()
    var tx = uart.tx(GPIO0, baud = 115200)
    var rx = uart.rx(GPIO1, baud = 115200)
    UART0_CR.lbe = 1
    var b: u32 = 0
    while b < 64 {
        await tx.write((b * 37 + 5) as u8)
        let r = await rx.read()
        await selftest.check(r == (b * 37 + 5) as u8, 1)
        b += 1
    }
    let t = selftest.us(&c)
    b = 0
    while b < 16 {
        await tx.write((0xF0 ^ b) as u8)
        b += 1
    }
    b = 0
    while b < 16 {
        let r = await rx.read()
        await selftest.check(r == (0xF0 ^ b) as u8 && UART0_RSR as u32 & 0xF == 0, 2)
        b += 1
    }
    let took = selftest.us(&c) - t
    await selftest.check(took >= 1350 && took <= 1500, 3)
    tx.leak()
    rx.leak()
    await selftest.pass(&c, 2.s())
}
