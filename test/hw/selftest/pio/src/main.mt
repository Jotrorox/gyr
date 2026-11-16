// mote: check
// The PIO self-test (docs/hw.md §15, docs/program.md §14): a program on
// one state machine drives GPIO2 and samples it back, bit by bit, with
// nothing wired to the pin: what it reads is its own output through the
// pad's input and the PIO's input synchroniser.
//
//   1. every byte 0..255 pushed comes back the same from the RX FIFO;
//   2. the pin keeps the last bit the program drove, and the SIO reads it
//      too (GPIO_IN): high after a byte whose top bit is set, low after
//      one whose top bit is clear;
//   3. the reboot into BOOTSEL 2 s after the start.
use selftest
use hal.timer

// For each byte from the CPU, its bits from bit 0: each driven on the pin,
// then, two cycles on (the synchroniser's), read back into the byte for
// the CPU.
program loopback {
    clock 1_000_000.hz()
    inout line: 1 pin
    in tx: u8 shift right 8
    out rx: u8 shift right 8
    loop {
        line = tx.next()
        wait 3
        rx.push(line)
    }
}

async fn main() {
    let c = selftest.start()
    let p = loopback.load(line = GPIO2).start()
    var b: u32 = 0
    while b < 256 {
        await p.tx.push(b as u8)
        let r = await p.rx.pop()
        await selftest.check(r == b as u8, 1)
        b += 1
    }
    await p.tx.push(0x80)
    let _ = await p.rx.pop()
    await selftest.check(SIO_GPIO_IN as u32 & 1 << 2 != 0, 2)
    await p.tx.push(0x7F)
    let _ = await p.rx.pop()
    await selftest.check(SIO_GPIO_IN as u32 & 1 << 2 == 0, 2)
    await selftest.pass(&c, 2.s())
}
