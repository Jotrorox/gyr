// mote: build --sim --asm
// Atomic<u32>.add on ARMv8-M Main (docs/thumb.md §6.10, docs/ir.md §2.4):
// a LDREX/STREX loop, retried while STREX reports that the monitor was
// cleared, here by SysTick, whose handler adds to the same static every
// 97 cycles, inside main's loop at every phase of it. No increment is
// lost: hits ends at main's 2000 plus the handler's count.
use hal.cpu

static hits: Atomic<u32> = Atomic.new(0)
static isrs: Atomic<u32> = Atomic.new(0)
static var ok: u32 = 0

#[isr(SYSTICK)]
fn tick() {
    hits.add(1)
    isrs.add(1)
}

fn main() {
    SYST_RVR = 96
    SYST_CSR = 7
    var n: u32 = 0
    while n < 2000 {
        hits.add(1)
        n = n + 1
    }
    SYST_CSR = 0
    if hits.load() == 2000 +% isrs.load() {
        ok = 1
    }
}
