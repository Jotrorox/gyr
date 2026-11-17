// mote: size --mpu
// The region table and the PMP entries of a full layout on rv32full
// (docs/security.md §10): a data stack, code in SRAM and an interrupt
// handler. The rows: the guard under the main stack, as deep as two of
// the largest frame and the trap entry's 80 bytes (a power of two,
// aligned to itself, so one NAPOT entry); the guard above data stack 0,
// one granule; .ramtext, the one executable RAM, on the granule; flash,
// RAM, the peripherals. The entries in the same order, each locked: the
// RAM widened to the aligned 512 KB that holds it (the rest of that is
// the peripherals' row, which allows the same), the peripherals to the
// whole address space (every earlier row is decided by an earlier entry,
// and what lies in no row gets read and write, never execute); .ramtext,
// not a power of two, in the aligned powers of two it is made of (the
// unit has no TOR). With #[ram] code __pmp writes all eight entries.
use hal.cpu

static ticks: Atomic<u32> = Atomic.new(0)
static var total: u32 = 0

#[ram]
fn mix(x: u32) -> u32 { x *% 1664525 +% 1013904223 }

#[ram]
fn fold(x: u32, y: u32) -> u32 { (x ^ (y >> 3)) *% 2654435761 +% (y << 7) }

#[isr(TIMER_IRQ_0)]
fn alarm() {
    TIMER_INTR = 1
    ticks.add(1)
}

fn main() -> never {
    var xs: [u32; >..] = []
    for i in 0..8 { xs.push(fold(mix(i), i)) }
    total = xs[2]
    loop { cpu.cpu_sleep(false) }
}
