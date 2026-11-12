// The DMA on a Cortex-M part (docs/dma.md): channels claimed once per
// program as pins are (docs/manifest.md §7), and buffers handed to a
// channel by value and given back when it is done with them, so no code
// can touch a buffer while the DMA owns it: it is not there to touch.
//
//     static var MSG: [u8; 6] = "hello\n"
//
//     let ch = dma.channel(DMA0)
//     let msg = dma.buffer(&mut MSG)
//     let t = ch.start(msg, tx.tx_dma())       // msg moves into t
//     ...                                      // the bytes go out meanwhile
//     let (msg, ch) = await t.done()           // and come back
//
// A channel's interrupt (DMA_IRQ_0, hal.dma.irq) wakes the task that waits
// for it through its waker slot, on either executor. The part's manifest
// writes the channel's registers (dma_go, dma_busy, dma_left: Mote has no
// address arithmetic) and holds the cache hooks dma_handoff and
// dma_return, called when a buffer is handed over and when it comes back
// (docs/dma.md §5).

use exec.event
use hal.cpu
use hal.device.DmaChannel
use hal.traits.{DmaBuf, DmaDir, DmaTarget}
use hal.traits as tr
use hal.dma.irq as dmairq

// The capability the module needs (docs/dma.md §7).
pub const REQUIRES: Str = "dma"

// A claimed channel. Only this module makes one, from a claim.
pub affine struct Channel<n: u8> { z: () }

// A running transfer: the doc.pdf's Transfer<Running>. It holds the
// channel and the buffer until done() (or abort()) gives them back; it
// may not be dropped, and a task cancelled holding one aborts it (close).
pub affine struct Transfer<T, n: u8> {
    ch: Channel<n>,
    buf: DmaBuf<T>,
    count: u32,
    writes: bool,
}

// Claims channel c (DMA0, DMA1, ... of the part's manifest), once per
// program, and takes the DMA out of reset.
#[claim(c)]
pub fn channel<n: u8>(c: DmaChannel<n>) -> Channel<n> {
    RESETS_RESET.dma = 0
    while RESETS_RESET_DONE.dma == 0 {}
    Channel { z: () }
}

// Claims the static s as a DMA buffer of bytes, halfwords or words
// (hal.traits' DmaBuf): `&mut NAME` of a static var that nothing else in
// the program names. A buffer is what makes a program use DMA_IRQ_0.
#[claim(s)]
pub fn buffer(s: &mut [u8]) -> DmaBuf<u8> {
    dmairq.wanted()
    tr.dma_buffer(s)
}

#[claim(s)]
pub fn buffer16(s: &mut [u16]) -> DmaBuf<u16> {
    dmairq.wanted()
    tr.dma_buffer16(s)
}

#[claim(s)]
pub fn buffer32(s: &mut [u32]) -> DmaBuf<u32> {
    dmairq.wanted()
    tr.dma_buffer32(s)
}

// DATA_SIZE for an element of size bytes.
fn size_code(size: u8) -> u32 {
    if size == 4 { 2 } else if size == 2 { 1 } else { 0 }
}

// Channel n's INTR bit cleared, its INTE0 bit on (a masked read-modify-
// write: the handler turns bits off) and DMA_IRQ_0 on at the NVIC; and
// the other way. For hal.dma.mem too.
pub fn arm(n: u8) {
    DMA_INTR = 1 << n
    let s = cpu.mask()
    DMA_INTE0 = DMA_INTE0 as u32 | 1 << n
    cpu.unmask(s)
    NVIC_ISER.dma_irq_0 = 1
}

pub fn disarm(n: u8) {
    let s = cpu.mask()
    DMA_INTE0 = DMA_INTE0 as u32 & ~(1 << n)
    cpu.unmask(s)
    DMA_INTR = 1 << n
}

// Whether channel n has finished its transfer: its INTR bit, which the
// handler leaves set.
pub fn ended(n: u8) -> bool { (DMA_INTR as u32 >> n) & 1 != 0 }

// Starts a transfer of buf to or from at (a peripheral's DmaTarget), paced
// by its DREQ: the channel and the buffer move into it. The manifest's
// dma_handoff sees the buffer before the channel starts.
pub fn start<T, n: u8>(c: Channel<n>, buf: DmaBuf<T>, at: DmaTarget) -> Transfer<T, n> {
    let a = buf.addr()
    let count = buf.len()
    let writes = at.dir == DmaDir.FromPeripheral
    dma_handoff(a, count *% buf.size() as u32, writes)
    arm(n)
    let ctrl = dma_ctrl(size_code(buf.size()), !writes, writes, at.dreq as u32, n as u32)
    if writes {
        dma_go<n>(at.addr, a, count, ctrl)
    } else {
        dma_go<n>(a, at.addr, count, ctrl)
    }
    Transfer { ch: c, buf: buf, count: count, writes: writes }
}

// Whether the transfer is done, and the elements it moved so far.
pub fn finished<T, n: u8>(t: &Transfer<T, n>) -> bool { ended(n) }

pub fn moved<T, n: u8>(t: &Transfer<T, n>) -> u32 { t.count -% dma_left<n>() }

// Waits for the transfer to finish, keeping it: a wait a select or
// with_timeout may abandon (then abort() gives the buffer back).
pub async fn wait<T, n: u8>(t: &mut Transfer<T, n>) {
    loop {
        event.register(&dmairq.DONE[n])   // before the test: the handler may fire at once
        if ended(n) { return }
        await event.pending()
    }
}

// Waits for the transfer to finish and gives the buffer and the channel
// back (the doc.pdf's `await transfer.done()`).
pub async fn done<T, n: u8>(t: Transfer<T, n>) -> (DmaBuf<T>, Channel<n>) {
    loop {
        event.register(&dmairq.DONE[n])
        if ended(n) { break }
        await event.pending()
    }
    give_back(t)
}

// The channel let go of the buffer: its interrupt off and acknowledged,
// and the manifest's dma_return sees the buffer before the program does.
fn give_back<T, n: u8>(t: Transfer<T, n>) -> (DmaBuf<T>, Channel<n>) {
    let Transfer { ch, buf, count, writes } = t
    disarm(n)
    dma_return(buf.addr(), count *% buf.size() as u32, writes)
    (buf, ch)
}

// Stops the transfer where it is (CHAN_ABORT, then until the channel is
// no longer busy) and gives the buffer and the channel back, with the
// elements it moved.
pub fn abort<T, n: u8>(t: Transfer<T, n>) -> (DmaBuf<T>, Channel<n>, u32) {
    let s = cpu.mask()
    DMA_INTE0 = DMA_INTE0 as u32 & ~(1 << n)
    cpu.unmask(s)
    DMA_CHAN_ABORT = 1 << n
    while dma_busy<n>() {}
    let k = t.count -% dma_left<n>()
    let (b, c) = give_back(t)
    (b, c, k)
}

// The transfer's closer (docs/async.md §7, docs/dma.md §8): abort() by the
// name the cancel glue calls, so a task that is cancelled holding a
// transfer — with_timeout or a select's losing arm abandoning t.done() —
// stops the channel before anything can reach the buffer again. The glue
// discards what it gives back: the buffer and the channel stay claimed,
// never used again.
pub fn close<T, n: u8>(t: Transfer<T, n>) -> (DmaBuf<T>, Channel<n>, u32) { abort(t) }

// hal.traits' Dma (docs/dma.md §4): the same handoff in one wait. A
// channel borrowed for it is not in a transfer (a transfer holds its
// channel), so its twin starts one; two futures made from one &mut, which
// Mote does not stop, would find the channel in use: a trap.
pub async fn send<n: u8>(c: &mut Channel<n>, buf: DmaBuf<u8>, to: DmaTarget) -> DmaBuf<u8> {
    await run(twin(c), buf, to)
}

pub async fn receive<n: u8>(c: &mut Channel<n>, buf: DmaBuf<u8>, at: DmaTarget) -> DmaBuf<u8> {
    await run(twin(c), buf, at)
}

fn twin<n: u8>(c: &mut Channel<n>) -> Channel<n> {
    let free: Option<u8> = if ((DMA_INTE0 as u32 | DMA_INTR as u32) >> n) & 1 == 0 && !dma_busy<n>() {
        Some(0)
    } else {
        None
    }
    let _ = free.unwrap()
    Channel { z: () }
}

async fn run<n: u8>(c: Channel<n>, buf: DmaBuf<u8>, at: DmaTarget) -> DmaBuf<u8> {
    let (b, c) = await start(c, buf, at).done()
    c.leak()
    b
}
