// mote: test --target rp2040
// The DMA model at its registers (docs/sim_rp2.md §13): each test programs
// channels by hand and checks what they did. test/dma/run.sh runs it on
// the RP2350 too, whose CTRL fields sit elsewhere (manifest's dma_ctrl,
// and RP2350 below for the rest). The cycles: unpaced, an element a
// clk_sys cycle; paced by TIMER0 at 1/16, one every 16.
use hal.dma

const RP2350: bool = DMA_CHANNELS == 16

static var A1: [u32; 16] = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]
static var B1: [u32; 16] = [0; 16]
static var A2: [u32; 16] = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]
static var B2: [u32; 16] = [0; 16]
static var C2: [u32; 16] = [0; 16]
static var A3: [u32; 16] = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]
static var B3: [u32; 16] = [0; 16]
static var A4: [u32; 16] = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]
static var B4: [u32; 16] = [0; 16]
static var A5: [u32; 16] = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]
static var B5: [u32; 16] = [0; 16]
static var A6: [u32; 16] = [1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16]
static var B6: [u32; 16] = [0; 16]
static var H: [u16; 4] = [0x1122, 0x3344, 0x5566, 0x7788]
static var S: [u8; 8] = [0; 8]

// The fields dma_ctrl leaves out, where each part has them.
fn quiet() -> u32 { if RP2350 { 1 << 23 } else { 1 << 21 } }

fn bswap() -> u32 { if RP2350 { 1 << 24 } else { 1 << 22 } }

fn ring_write(bits: u32) -> u32 { if RP2350 { bits << 8 | 1 << 12 } else { bits << 6 | 1 << 10 } }

fn busy0() -> bool { dma_busy<0>() }

fn busy1() -> bool { dma_busy<1>() }

fn on() {
    RESETS_RESET.dma = 0
    while RESETS_RESET_DONE.dma == 0 {}
}

// An unpaced copy of sixteen words: TRANS_COUNT counts down to 0, the
// addresses move on, INTR's bit is raised.
#[test]
fn copy_unpaced() {
    on()
    let a = dma.buffer32(&mut A1)
    let b = dma.buffer32(&mut B1)
    DMA_INTR = 0xFFFF
    DMA_CH0_READ_ADDR = a.addr()
    DMA_CH0_WRITE_ADDR = b.addr()
    DMA_CH0_TRANS_COUNT = 16
    DMA_CH0_CTRL_TRIG = dma_ctrl(2, true, true, 0x3F, 0)
    while busy0() {}
    assert(b.get(0) == 1 && b.get(15) == 16)
    assert(dma_left<0>() == 0)
    assert(DMA_CH0_READ_ADDR == a.addr() + 64 && DMA_CH0_WRITE_ADDR == b.addr() + 64)
    assert(DMA_INTR as u32 & 1 == 1)
    a.leak()
    b.leak()
}

// Channel 0 copies A to B and chains to channel 1, which copies B to C:
// one trigger, both done, both interrupts raised.
#[test]
fn chain_to() {
    on()
    let a = dma.buffer32(&mut A2)
    let b = dma.buffer32(&mut B2)
    let c = dma.buffer32(&mut C2)
    DMA_INTR = 0xFFFF
    DMA_CH1_READ_ADDR = b.addr()
    DMA_CH1_WRITE_ADDR = c.addr()
    DMA_CH1_TRANS_COUNT = 8
    DMA_CH1_AL1_CTRL = dma_ctrl(2, true, true, 0x3F, 1)   // not a trigger
    assert(!busy1())
    DMA_CH0_READ_ADDR = a.addr()
    DMA_CH0_WRITE_ADDR = b.addr()
    DMA_CH0_TRANS_COUNT = 8
    DMA_CH0_CTRL_TRIG = dma_ctrl(2, true, true, 0x3F, 1)
    while busy0() || busy1() {}
    assert(c.get(0) == 1 && c.get(7) == 8 && c.get(8) == 0)
    assert(DMA_INTR as u32 & 3 == 3)
    a.leak()
    b.leak()
    c.leak()
}

// A channel paced by TIMER0 (X/Y = 1/16) aborted midway: it stops with
// transfers left, raises no interrupt, and CHAN_ABORT clears.
#[test]
fn abort() {
    on()
    let a = dma.buffer32(&mut A3)
    let b = dma.buffer32(&mut B3)
    DMA_INTR = 0xFFFF
    DMA_TIMER0 = 1 << 16 | 16
    DMA_CH0_READ_ADDR = a.addr()
    DMA_CH0_WRITE_ADDR = b.addr()
    DMA_CH0_TRANS_COUNT = 16
    DMA_CH0_CTRL_TRIG = dma_ctrl(2, true, true, 0x3B, 0)
    var spin: u32 = 0
    while dma_left<0>() > 10 { spin += 1 }
    DMA_CHAN_ABORT = 1
    while busy0() {}
    let left = dma_left<0>()
    assert(left > 0 && left <= 10)
    assert(DMA_INTR as u32 & 1 == 0)
    a.leak()
    b.leak()
}

// The trigger aliases: AL1_TRANS_COUNT_TRIG, AL2_WRITE_ADDR_TRIG,
// AL3_READ_ADDR_TRIG each start the channel with what is set.
#[test]
fn trigger_aliases() {
    on()
    let a = dma.buffer32(&mut A4)
    let b = dma.buffer32(&mut B4)
    DMA_CH0_AL1_CTRL = dma_ctrl(2, true, true, 0x3F, 0)
    DMA_CH0_AL1_READ_ADDR = a.addr()
    DMA_CH0_AL1_WRITE_ADDR = b.addr()
    DMA_CH0_AL1_TRANS_COUNT_TRIG = 2
    while busy0() {}
    DMA_CH0_AL2_READ_ADDR = a.addr() + 8
    DMA_CH0_AL2_WRITE_ADDR_TRIG = b.addr() + 8
    while busy0() {}
    DMA_CH0_AL3_WRITE_ADDR = b.addr() + 16
    DMA_CH0_AL3_READ_ADDR_TRIG = a.addr() + 16
    while busy0() {}
    assert(b.get(0) == 1 && b.get(3) == 4 && b.get(5) == 6 && b.get(6) == 0)
    a.leak()
    b.leak()
}

// A null trigger (0 written to a trigger) starts nothing, and with
// IRQ_QUIET raises the interrupt; IRQ_QUIET keeps a finished channel's
// quiet; INTF0 forces INTS0.
#[test]
fn interrupts() {
    on()
    let a = dma.buffer32(&mut A5)
    let b = dma.buffer32(&mut B5)
    DMA_INTR = 0xFFFF
    DMA_CH2_READ_ADDR = a.addr()
    DMA_CH2_WRITE_ADDR = b.addr()
    DMA_CH2_TRANS_COUNT = 1
    DMA_CH2_AL1_CTRL = dma_ctrl(2, true, true, 0x3F, 2) | quiet()
    DMA_CH2_AL1_TRANS_COUNT_TRIG = 0
    assert(DMA_INTR as u32 == 4 && b.get(0) == 0)
    DMA_INTR = 4
    DMA_CH2_AL1_TRANS_COUNT_TRIG = 1
    while dma_busy<2>() {}
    assert(DMA_INTR as u32 == 0 && b.get(0) == 1)
    DMA_INTE0 = 0
    DMA_INTF0 = 8
    assert(DMA_INTS0 as u32 == 8)
    DMA_INTF0 = 0
    assert(DMA_INTS0 as u32 == 0)
    a.leak()
    b.leak()
}

// MULTI_CHAN_TRIGGER starts channels 0 and 1 together; N_CHANNELS is the
// manifest's count.
#[test]
fn multi_trigger() {
    on()
    let a = dma.buffer32(&mut A6)
    let b = dma.buffer32(&mut B6)
    DMA_CH0_READ_ADDR = a.addr()
    DMA_CH0_WRITE_ADDR = b.addr()
    DMA_CH0_TRANS_COUNT = 4
    DMA_CH0_AL1_CTRL = dma_ctrl(2, true, true, 0x3F, 0)
    DMA_CH1_READ_ADDR = a.addr() + 32
    DMA_CH1_WRITE_ADDR = b.addr() + 32
    DMA_CH1_TRANS_COUNT = 4
    DMA_CH1_AL1_CTRL = dma_ctrl(2, true, true, 0x3F, 1)
    DMA_MULTI_CHAN_TRIGGER = 3
    while busy0() || busy1() {}
    assert(b.get(3) == 4 && b.get(4) == 0 && b.get(8) == 9 && b.get(11) == 12)
    assert(DMA_N_CHANNELS as u32 == DMA_CHANNELS as u32)
    a.leak()
    b.leak()
}

// Halfwords with BSWAP, then bytes into a write ring of 4 bytes, which
// wraps: the eight bytes of H land twice over in S[0..4].
#[test]
fn sizes_bswap_ring() {
    on()
    let h = dma.buffer16(&mut H)
    var s = dma.buffer(&mut S)
    DMA_CH0_READ_ADDR = h.addr()
    DMA_CH0_WRITE_ADDR = s.addr()
    DMA_CH0_TRANS_COUNT = 4
    DMA_CH0_CTRL_TRIG = dma_ctrl(1, true, true, 0x3F, 0) | bswap()
    while busy0() {}
    assert(s.get(0) == 0x11 && s.get(1) == 0x22 && s.get(6) == 0x77 && s.get(7) == 0x88)
    s.fill(0)
    DMA_CH0_READ_ADDR = h.addr()
    DMA_CH0_WRITE_ADDR = s.addr()
    DMA_CH0_TRANS_COUNT = 8
    DMA_CH0_CTRL_TRIG = dma_ctrl(0, true, true, 0x3F, 0) | ring_write(2)
    while busy0() {}
    assert(s.get(0) == 0x66 && s.get(1) == 0x55 && s.get(3) == 0x77 && s.get(4) == 0)
    h.leak()
    s.leak()
}
