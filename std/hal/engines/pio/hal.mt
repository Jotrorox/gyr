// The program's handle at run time (docs/program.md §14): what the
// compiler calls for each method of `program P`, `Program<P, …>` and
// `Fifo<T>`. Every function is an instance for the program's place: B
// its block, M its state machine, O its first instruction slot (value
// generics the compiler gives from assign, so each folds to its own
// registers), and img the program's Image, the flash constant.
//
// This runtime is the RP2040's and the RP2350's: blocks 0 and 1 by their
// registers' names (regs.mt), block 2, the RP2350's PIO2, through its
// manifest's pio2_* hooks, and RESETS for the block itself; the pins go
// through hal.gpio, which takes IO_BANK0 and PADS_BANK0 out of reset (a
// HAL block leaves reset in the module that uses it). The waits (push,
// pop, irq) suspend on the executor's events, woken by the block's first
// interrupt (irq0, irq1, irq2).

use exec.event
use hal.engines.pio.irq0
use hal.engines.pio.irq1
use hal.engines.pio.irq2
use hal.gpio
use hal.traits.{DmaDir, DmaTarget}

// P.load(GROUP = pin, ...): the block out of reset, the machine stopped,
// the words into the instruction memory at O (a jump's target moved by
// O), the pins of each driven group given to the block and made outputs,
// low, by forced `set` instructions, X and Y preset, the configuration
// with the pins' bases, and the machine restarted at the program's first
// word. pins: the first pin of group g < 4 in bits 8g..8g+7, more: of
// groups 4 to 7.
pub fn load<B: u32, M: u32, O: u32>(img: &Image, pins: u32, more: u32) {
    gpio.banks_on()
    if B == 0 {
        RESETS_RESET.pio0 = 0
        while RESETS_RESET_DONE.pio0 == 0 {}
        PIO0_CTRL = PIO0_CTRL.sm_enable & ~((1 as u32) << M)
    } else if B == 1 {
        RESETS_RESET.pio1 = 0
        while RESETS_RESET_DONE.pio1 == 0 {}
        PIO1_CTRL = PIO1_CTRL.sm_enable & ~((1 as u32) << M)
    } else {
        pio2_reset()
        pio2_ctrl(pio2_enabled() & ~((1 as u32) << M))
    }
    var i: u32 = 0
    while i < img.len as u32 {
        var w = img.words[i] as u32
        if w >> 13 == 0 {
            w = w + O      // a jump's target
        }
        if img.ngpio > 0 {
            w = w | wait_pin(img, i, pins, more)
        }
        if B == 0 {
            imem0(O + i, w)
        } else if B == 1 {
            imem1(O + i, w)
        } else {
            pio2_imem(O + i, w)
        }
        i += 1
    }
    shiftctrl_w<B, M>(0x000C_0000)
    group<B, M, 0>(img, pins, more)
    group<B, M, 1>(img, pins, more)
    group<B, M, 2>(img, pins, more)
    group<B, M, 3>(img, pins, more)
    group<B, M, 4>(img, pins, more)
    group<B, M, 5>(img, pins, more)
    group<B, M, 6>(img, pins, more)
    group<B, M, 7>(img, pins, more)
    if img.preset & 1 != 0 {
        txf_w<B, M>(img.x)
        instr_w<B, M>(0x80A0)    // pull block
        instr_w<B, M>(0xA027)    // mov x, osr
    }
    if img.preset & 2 != 0 {
        txf_w<B, M>(img.y)
        instr_w<B, M>(0x80A0)
        instr_w<B, M>(0xA047)    // mov y, osr
    }
    clkdiv_w<B, M>(img.clkdiv)
    execctrl_w<B, M>(img.execctrl + (O << 12) + (O << 7) | group_pin(pins, more, img.jmp_group) << 24)
    shiftctrl_w<B, M>(img.shiftctrl)
    pinctrl_w<B, M>(img.pinctrl | group_pin(pins, more, img.out_group) | group_pin(pins, more, img.set_group) << 5 |
        group_pin(pins, more, img.side_group) << 10 | group_pin(pins, more, img.in_group) << 15)
    restart<B, M, O>(img)
}

// Group g's first pin.
fn pin(pins: u32, more: u32, g: u32) -> u32 {
    if g < 4 { (pins >> (8 * g)) & 0xFF } else { (more >> (8 * (g - 4))) & 0xFF }
}

// The WAIT GPIO word k waits on: its group's pin, else 0.
fn wait_pin(img: &Image, k: u32, pins: u32, more: u32) -> u32 {
    var i: u32 = 0
    while i < img.ngpio as u32 {
        let g = img.gpio[i] as u32
        if g & 0xFF == k {
            return pin(pins, more, g >> 8)
        }
        i += 1
    }
    0
}

fn group_pin(pins: u32, more: u32, g: u8) -> u32 {
    if g == NONE { 0 } else { pin(pins, more, g as u32) }
}

// Program<P, Loaded>.start(): the machine runs.
pub fn start<B: u32, M: u32, O: u32>(img: &Image) {
    if B == 0 {
        PIO0_CTRL.sm_enable = PIO0_CTRL.sm_enable | (1 as u32) << M
    } else if B == 1 {
        PIO1_CTRL.sm_enable = PIO1_CTRL.sm_enable | (1 as u32) << M
    } else {
        pio2_ctrl(pio2_enabled() | (1 as u32) << M)
    }
}

// Program<P, Running>.stop(): the machine stops where it is.
pub fn stop<B: u32, M: u32, O: u32>(img: &Image) {
    if B == 0 {
        PIO0_CTRL = PIO0_CTRL.sm_enable & ~((1 as u32) << M)
    } else if B == 1 {
        PIO1_CTRL = PIO1_CTRL.sm_enable & ~((1 as u32) << M)
    } else {
        pio2_ctrl(pio2_enabled() & ~((1 as u32) << M))
    }
}

// restart(): SM_RESTART and CLKDIV_RESTART (the shift counters, the delay
// and a stall cleared, X, Y and the FIFOs kept), then a forced jump to
// the program's first word: the body starts again from the top.
pub fn restart<B: u32, M: u32, O: u32>(img: &Image) {
    if B == 0 {
        PIO0_CTRL = PIO0_CTRL.sm_enable | (0x110 as u32) << M
    } else if B == 1 {
        PIO1_CTRL = PIO1_CTRL.sm_enable | (0x110 as u32) << M
    } else {
        pio2_ctrl(pio2_enabled() | (0x110 as u32) << M)
    }
    instr_w<B, M>(O)    // jmp O
}

// set_clock(f): CLKDIV for f from clk_sys, as the comptime divisor is
// computed (rounded to 1/256); a clock outside the divider's range is
// clamped to it.
pub fn set_clock<B: u32, M: u32, O: u32>(img: &Image, f: Frequency) {
    let hz = (f / 1.hz()) as u64
    let sys = (DEVICE.clock / 1.hz()) as u64
    var d: u64 = if hz == 0 { 65536 * 256 } else { (sys * 256 + hz / 2) / hz }
    if d < 256 {
        d = 256
    }
    if d > 65536 * 256 {
        d = 65536 * 256
    }
    let int: u64 = if d == 65536 * 256 { 0 } else { d / 256 }
    clkdiv_w<B, M>((int << 16 | (d % 256) << 8) as u32)
}

// The TX FIFO is full / the RX FIFO is empty (FSTAT).
fn tx_full<B: u32, M: u32>() -> bool {
    if B == 0 {
        (PIO0_FSTAT.txfull >> M) & 1 != 0
    } else if B == 1 {
        (PIO1_FSTAT.txfull >> M) & 1 != 0
    } else {
        (pio2_fstat() >> (16 + M)) & 1 != 0
    }
}

fn rx_empty<B: u32, M: u32>() -> bool {
    if B == 0 {
        (PIO0_FSTAT.rxempty >> M) & 1 != 0
    } else if B == 1 {
        (PIO1_FSTAT.rxempty >> M) & 1 != 0
    } else {
        (pio2_fstat() >> (8 + M)) & 1 != 0
    }
}

// Fifo<T>.try_push(v) of in stream k: false when the FIFO is full. The
// word goes in shifted left by adj[k], so a stream that shifts left
// starts at its word's top bit.
pub fn try_push<B: u32, M: u32, O: u32>(img: &Image, k: u32, v: u32) -> bool {
    if tx_full<B, M>() {
        return false
    }
    txf_w<B, M>(v << img.adj[k])
    true
}

// The waits' interrupt (docs/program.md §14.2): the compiler calls
// wantedB() before each push, pop or irq of a program on block B, which
// binds that block's handler (irq0, irq1); a wait turns on its source in
// IRQ0_INTE (one store to the set alias) and the interrupt at the NVIC,
// then suspends; the handler turns the sources off and wakes the tasks.
// A source that is already true interrupts at once, so no wake is lost.
pub fn wanted0() { irq0.wanted() }
pub fn wanted1() { irq1.wanted() }
pub fn wanted2() { irq2.wanted() }

// The full executor's waker slots of machine M's FIFOs and of flag n
// (irq0's and irq1's, docs/exec.md §14.5): a wait registers in its slot
// before it turns its source on, and the block's handler wakes only the
// waiters of the sources that interrupted.
fn tx_slot<B: u32, M: u32>() -> &Atomic<u8> {
    if B == 0 { &irq0.TXW[M & 3] } else if B == 1 { &irq1.TXW[M & 3] } else { &irq2.TXW[M & 3] }
}

fn rx_slot<B: u32, M: u32>() -> &Atomic<u8> {
    if B == 0 { &irq0.RXW[M & 3] } else if B == 1 { &irq1.RXW[M & 3] } else { &irq2.RXW[M & 3] }
}

fn flag_slot<B: u32>(n: u8) -> &Atomic<u8> {
    if B == 0 { &irq0.FLAGW[n & 3] } else if B == 1 { &irq1.FLAGW[n & 3] } else { &irq2.FLAGW[n & 3] }
}

fn nvic_on<B: u32>() {
    if B == 0 {
        NVIC_ISER.pio0_irq_0 = 1
    } else if B == 1 {
        NVIC_ISER.pio1_irq_0 = 1
    } else {
        pio2_nvic()
    }
}

// Fifo<T>.push(v): waits while the FIFO is full, the core asleep until
// the machine takes a word (TXNFULL).
pub async fn push<B: u32, M: u32, O: u32>(img: &Image, k: u32, v: u32) {
    while tx_full<B, M>() {
        event.register(tx_slot<B, M>())
        txnfull_on<B, M>()
        nvic_on<B>()
        await event.pending()
    }
    txf_w<B, M>(v << img.adj[k])
}

// Fifo<T>.pop() and try_pop() of out stream k, per word type: the word
// shifted right by adj[k], so a stream that shifts right ends at bit 0.
// pop waits while the FIFO is empty, asleep until a word comes (RXNEMPTY).
fn take<B: u32, M: u32>(img: &Image, k: u32) -> u32 {
    rxf_r<B, M>() >> img.adj[k]
}

async fn pop_wait<B: u32, M: u32>() {
    while rx_empty<B, M>() {
        event.register(rx_slot<B, M>())
        rxnempty_on<B, M>()
        nvic_on<B>()
        await event.pending()
    }
}

pub async fn pop_u8<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u8 {
    await pop_wait<B, M>()
    take<B, M>(img, k) as u8
}

pub async fn pop_u16<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u16 {
    await pop_wait<B, M>()
    take<B, M>(img, k) as u16
}

pub async fn pop_u32<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u32 {
    await pop_wait<B, M>()
    take<B, M>(img, k)
}

pub fn try_pop_u8<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> Option<u8> {
    if rx_empty<B, M>() {
        return None
    }
    Some(take<B, M>(img, k) as u8)
}

pub fn try_pop_u16<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> Option<u16> {
    if rx_empty<B, M>() {
        return None
    }
    Some(take<B, M>(img, k) as u16)
}

pub fn try_pop_u32<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> Option<u32> {
    if rx_empty<B, M>() {
        return None
    }
    Some(take<B, M>(img, k))
}

// Program<P, Running>.irq(n): waits until the body raises flag n, and
// clears it (a body's `irq wait n` goes on). Flags 0 to 3 reach the
// block's interrupt (IRQ0_INTE's SM0..SM3), so the core sleeps until the
// flag is raised; flags 4 to 7 are the block's own, and are spun on.
pub async fn irq<B: u32, M: u32, O: u32>(img: &Image, n: u8) {
    while !flag<B>(n) {
        if n < 4 {
            event.register(flag_slot<B>(n))
            flag_on<B>(n)
            nvic_on<B>()
            await event.pending()
        }
    }
    if B == 0 {
        PIO0_IRQ = (1 as u32) << n
    } else if B == 1 {
        PIO1_IRQ = (1 as u32) << n
    } else {
        pio2_clear((1 as u32) << n)
    }
}

fn flag<B: u32>(n: u8) -> bool {
    if B == 0 {
        (PIO0_IRQ.irq >> n) & 1 != 0
    } else if B == 1 {
        (PIO1_IRQ.irq >> n) & 1 != 0
    } else {
        (pio2_flags() >> n) & 1 != 0
    }
}

// h.irq_set(n) / h.irq_clear(n): flag n of the block raised from the CPU
// (IRQ_FORCE: a body at `wait irq n` goes on, clearing it) or cleared (IRQ,
// write 1 to clear: a body at `irq wait n` goes on).
pub fn irq_set<B: u32, M: u32, O: u32>(img: &Image, n: u8) {
    if B == 0 {
        PIO0_IRQ_FORCE = (1 as u32) << n
    } else if B == 1 {
        PIO1_IRQ_FORCE = (1 as u32) << n
    } else {
        pio2_force((1 as u32) << n)
    }
}

pub fn irq_clear<B: u32, M: u32, O: u32>(img: &Image, n: u8) {
    if B == 0 {
        PIO0_IRQ = (1 as u32) << n
    } else if B == 1 {
        PIO1_IRQ = (1 as u32) << n
    } else {
        pio2_clear((1 as u32) << n)
    }
}

// The waits' .block() forms, where no executor runs (docs/exec.md §3.3:
// .block() spins on the spot): the compiler calls these for
// `h.tx.push(v).block()`, `h.rx.pop().block()` and `h.irq(n).block()`,
// so a program that only blocks binds no interrupt and polls no future.
pub fn push_block<B: u32, M: u32, O: u32>(img: &Image, k: u32, v: u32) {
    while tx_full<B, M>() {}
    txf_w<B, M>(v << img.adj[k])
}

pub fn pop_u8_block<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u8 {
    while rx_empty<B, M>() {}
    take<B, M>(img, k) as u8
}

pub fn pop_u16_block<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u16 {
    while rx_empty<B, M>() {}
    take<B, M>(img, k) as u16
}

pub fn pop_u32_block<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> u32 {
    while rx_empty<B, M>() {}
    take<B, M>(img, k)
}

pub fn irq_block<B: u32, M: u32, O: u32>(img: &Image, n: u8) {
    while !flag<B>(n) {}
    if B == 0 {
        PIO0_IRQ = (1 as u32) << n
    } else if B == 1 {
        PIO1_IRQ = (1 as u32) << n
    } else {
        pio2_clear((1 as u32) << n)
    }
}

// h.tx.dma_to() / h.rx.dma_from() (docs/program.md §14.4, docs/dma.md
// §2): the machine's TX FIFO (TXF M, at block B's base + 0x10 + 4M) or
// RX FIFO (RXF M, + 0x20 + 4M) as a DMA's other end, paced by its DREQ
// (the block's first, DREQ_PIOB, + M; + 4 + M for RX). The DMA moves the
// buffer's words as they are: a stream that shifts left wants them
// shifted already (push's adj[k], in the Image).
pub fn dma_to<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> DmaTarget {
    let base = if B == 0 { PIO0_BASE } else if B == 1 { PIO1_BASE } else { PIO2_BASE }
    let dreq = if B == 0 { DREQ_PIO0 } else if B == 1 { DREQ_PIO1 } else { DREQ_PIO2 }
    DmaTarget { addr: base + 0x10 + 4 * M, dreq: dreq + M as u8, dir: DmaDir.ToPeripheral }
}

pub fn dma_from<B: u32, M: u32, O: u32>(img: &Image, k: u32) -> DmaTarget {
    let base = if B == 0 { PIO0_BASE } else if B == 1 { PIO1_BASE } else { PIO2_BASE }
    let dreq = if B == 0 { DREQ_PIO0 } else if B == 1 { DREQ_PIO1 } else { DREQ_PIO2 }
    DmaTarget { addr: base + 0x20 + 4 * M, dreq: dreq + 4 + M as u8, dir: DmaDir.FromPeripheral }
}
