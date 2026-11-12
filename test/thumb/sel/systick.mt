// mote: build --sim --asm
// An ISR that calls (docs/thumb.md §4, §5): SysTick every 1000 core cycles,
// its handler calling bump(), so it pushes lr (EXC_RETURN) and returns by
// pop {pc}; the table ends at SYSTICK, the write that enables it (TICKINT)
// being a constant. main counts its own wakes. systick.run.sim runs it.
use hal.cpu

static ticks: Atomic<u32> = Atomic.new(0)
static var wakes: u32 = 0

#[isr_safe]
fn bump(n: u32) -> u32 { n +% 1 }

#[isr(SYSTICK)]
fn tick() {
    ticks.store(bump(ticks.load()))
}

fn main() {
    SYST_RVR = 999
    SYST_CSR = 7
    while ticks.load() < 10 {
        cpu.cpu_sleep(false)
        wakes = wakes +% 1
    }
    SYST_CSR = 0
}
