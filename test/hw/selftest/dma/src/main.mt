// mote: check
// The DMA self-test (docs/hw.md §15, docs/dma.md): a copy from memory to
// memory, and UART0 fed and emptied by two channels at once, its PL011 in
// loopback (CR.LBE) so the bytes come back with nothing wired; each
// transfer awaited, the core asleep until the DMA's interrupt wakes it.
//
//   1. DMA2 copies 64 words (done() awaited: a copy that never ends never
//      reboots), word for word;
//   2. DMA0 sends 100 bytes to the UART paced by its TX DREQ while DMA1
//      takes what comes back paced by its RX DREQ; the receiving
//      channel's completion interrupt wakes main within 50 ms;
//   3. the 100 bytes came back the same;
//   4. the round trip took 100 frames of 10 bits at 115200 baud, 8.68 ms,
//      within 8.6..9.5 ms (the DREQs pace the channels);
//   5. the reboot into BOOTSEL 3 s after the start.
use selftest
use exec.full.with_timeout
use hal.{dma, uart}
use hal.dma.mem

static var SRC: [u32; 64] = [0; 64]
static var DST: [u32; 64] = [0; 64]
static var OUT: [u8; 100] = [0; 100]
static var IN: [u8; 100] = [0; 100]

async fn main() {
    let c = selftest.start()
    var src = dma.buffer32(&mut SRC)
    var i: u32 = 0
    while i < 64 {
        src.set(i, i * 0x01010101 ^ 0x5A5AA5A5)
        i += 1
    }
    let cp = mem.copy(dma.channel(DMA2), src, dma.buffer32(&mut DST))
    let (s, d, ch2) = await cp.done()
    i = 0
    while i < 64 {
        await selftest.check(d.get(i) == i * 0x01010101 ^ 0x5A5AA5A5, 1)
        i += 1
    }
    var tx = uart.tx(GPIO0, baud = 115200)
    var rx = uart.rx(GPIO1, baud = 115200)
    UART0_CR.lbe = 1
    var out = dma.buffer(&mut OUT)
    i = 0
    while i < 100 {
        out.set(i, (i * 7 + 3) as u8)
        i += 1
    }
    let t0 = selftest.us(&c)
    var tin = dma.channel(DMA1).start(dma.buffer(&mut IN), rx.rx_dma())
    var tout = dma.channel(DMA0).start(out, tx.tx_dma())
    let r = await with_timeout(50.ms(), tin.wait())
    let took = selftest.us(&c) - t0
    await selftest.check(r.is_ok(), 2)
    let (inb, ch1) = await tin.done()
    let (outb, ch0) = await tout.done()
    i = 0
    while i < 100 {
        await selftest.check(inb.get(i) == (i * 7 + 3) as u8, 3)
        i += 1
    }
    await selftest.check(took >= 8_600 && took <= 9_500, 4)
    s.leak()
    d.leak()
    inb.leak()
    outb.leak()
    ch0.leak()
    ch1.leak()
    ch2.leak()
    tx.leak()
    rx.leak()
    await selftest.pass(&c, 3.s())
}
