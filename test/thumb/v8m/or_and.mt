// mote: build --sim --asm
// Atomic or and and on ARMv8-M Main (docs/thumb.md §6.10, docs/ir.md
// §2.4), of a byte and of a word: LDREX/STREX loops as add and sub are
// (the full executor's sync primitives use them, docs/exec.md §14.7),
// with SysTick's handler setting bit 31 of the word every 97 cycles
// inside main's loop. And cpu.mask/unmask: PRIMASK kept and set (`mrs ;
// cpsid i`), then put back (`msr`), so the section inside another leaves
// interrupts off and the outer one turns them on again.
use hal.cpu

static flags: Atomic<u8> = Atomic.new(0x0f)
static word: Atomic<u32> = Atomic.new(0)
static isrs: Atomic<u32> = Atomic.new(0)
static var ok: u32 = 0

#[isr(SYSTICK)]
fn tick() {
    word.or(0x8000_0000)
    isrs.add(1)
}

fn main() {
    SYST_RVR = 96
    SYST_CSR = 7
    var n: u32 = 0
    while n < 500 {
        word.or(1)
        word.and(0x8000_0000)
        flags.or(0x30)
        flags.and(0x3c)
        n = n + 1
    }
    SYST_CSR = 0
    let outer = cpu.mask()
    let inner = cpu.mask()
    cpu.unmask(inner)
    let still = cpu.mask()
    cpu.unmask(still)
    cpu.unmask(outer)
    if flags.load() == 0x3c && word.load() == 0x8000_0000 && isrs.load() > 0 && outer == 0 && inner == 1 && still == 1 {
        ok = 1
    }
}
