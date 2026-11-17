// mote: size --mpu
// The region table and the PMP entries of ../rv32/table.mt's layout on
// rv32noa (docs/security.md §10), whose unit has TOR, NA4 and a granule of
// 4 bytes: the guard above data stack 0 is 4 bytes, one NA4 entry;
// .ramtext, not an aligned power of two and inside the RAM's row (which
// allows something else), is a TOR pair: an OFF entry holding its start
// and the TOR entry ending it. The main stack's guard (256 bytes: two of
// the largest frame and the trap entry's 80), flash, RAM and the
// peripherals as on rv32full. table.run.sim runs it.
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
