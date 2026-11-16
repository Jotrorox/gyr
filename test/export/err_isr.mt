// mote: build --lib --target rp2040 -o libx.a
// An interrupt handler needs the image's vector table (docs/export.md §2).
use hal.cpu

static ticks: Atomic<u32> = Atomic.new(0)

#[isr(TIMER_IRQ_0)]
// error@+1: build --lib: 'alarm' (isr TIMER_IRQ_0) would need the image's vector table, and a library has none (docs/export.md §2)
fn alarm() {
    ticks.add(1)
}

pub extern "C" fn mote_ticks() -> u32 { ticks.load() }
