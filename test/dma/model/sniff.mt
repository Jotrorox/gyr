// mote: test --target rp2040
// The DMA's sniffer at its registers (docs/sim_rp2.md §13.4): channel 0
// copies "123456789" a byte a transfer, unpaced, with SNIFF_EN, and
// SNIFF_DATA is checked against the check values of the CRC catalogue's
// algorithms each mode computes (Greg Cook, "Catalogue of parametrised CRC
// algorithms"): CALC 0 from 0xFFFFFFFF is CRC-32/MPEG-2 (0x0376E6E7), with
// OUT_INV CRC-32/BZIP2 (0xFC891918); CALC 1 with OUT_REV and OUT_INV is
// CRC-32 as zip has it (0xCBF43926); CALC 2 from 0xFFFF is
// CRC-16/IBM-3740 (0x29B1) and from 0 CRC-16/XMODEM (0x31C3); the sum of
// the bytes is 0x1DD (9 × 0x30 + 45) and their parity 1 (33 bits set).
// test/dma/run.sh runs it on the RP2350 too, whose SNIFF_EN sits
// elsewhere (the manifest's DMA_SNIFF_EN).
use hal.dma

const CHECK: [u8; 9] = "123456789"

static var SRC: [u8; 9] = [0; 9]
static var DST: [u8; 9] = [0; 9]

fn on() {
    RESETS_RESET.dma = 0
    while RESETS_RESET_DONE.dma == 0 {}
}

// SNIFF_CTRL for channel 0: EN, CALC, OUT_REV (10) and OUT_INV (11).
fn ctrl(calc: u32, rev: bool, inv: bool) -> u32 {
    var c: u32 = 1 | calc << 5
    if rev { c |= 1 << 10 }
    if inv { c |= 1 << 11 }
    c
}

// The nine bytes through the sniffer from seed; SNIFF_DATA as read.
fn sniff(seed: u32, c: u32) -> u32 {
    on()
    var s = dma.buffer(&mut SRC)
    let d = dma.buffer(&mut DST)
    var i: u32 = 0
    while i < 9 {
        s.set(i, CHECK[i as usize])
        i += 1
    }
    DMA_SNIFF_DATA = seed
    DMA_SNIFF_CTRL = c
    DMA_CH0_READ_ADDR = s.addr()
    DMA_CH0_WRITE_ADDR = d.addr()
    DMA_CH0_TRANS_COUNT = 9
    DMA_CH0_CTRL_TRIG = dma_ctrl(0, true, true, 0x3F, 0) | DMA_SNIFF_EN
    while dma_busy<0>() {}
    s.leak()
    d.leak()
    DMA_SNIFF_DATA as u32
}

#[test]
fn crc32_mpeg2() {
    assert(sniff(0xFFFFFFFF, ctrl(0, false, false)) == 0x0376E6E7)
}

#[test]
fn crc32_bzip2() {
    assert(sniff(0xFFFFFFFF, ctrl(0, false, true)) == 0xFC891918)
}

#[test]
fn crc32_zip() {
    assert(sniff(0xFFFFFFFF, ctrl(1, true, true)) == 0xCBF43926)
}

#[test]
fn crc16_ibm3740() {
    assert(sniff(0xFFFF, ctrl(2, false, false)) & 0xFFFF == 0x29B1)
}

#[test]
fn crc16_xmodem() {
    assert(sniff(0, ctrl(2, false, false)) & 0xFFFF == 0x31C3)
}

#[test]
fn sum_and_parity() {
    assert(sniff(0, ctrl(0xF, false, false)) == 0x1DD)
    assert(sniff(0, ctrl(0xE, false, false)) == 1)
}

// SNIFF_CTRL reads back what was written; SNIFF_DATA's raw value is what
// a write sets, OUT_INV only changes what a read shows.
#[test]
fn registers() {
    on()
    DMA_SNIFF_CTRL = ctrl(1, true, false)
    assert(DMA_SNIFF_CTRL as u32 == ctrl(1, true, false))
    DMA_SNIFF_CTRL = ctrl(0, false, true)
    DMA_SNIFF_DATA = 0x12345678
    assert(DMA_SNIFF_DATA as u32 == 0xEDCBA987)
}
