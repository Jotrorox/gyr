// mote: timing --target attiny85 --strict-timing
// doc.pdf's two interrupt handlers with their budgets ("Interrupts and
// signals" and the Tier 0 example), checked with --strict-timing: an ISR
// saves only what its body uses, an atomic on a static is lds/sts, and an
// atomic needs no cli inside an ISR, where interrupts are off already
// (docs/avr.md §5, §6.5). By hand:
//   tick:      push r26, in r26 SREG, push r26 (5); lds, subi, sts, lds,
//              sbci, sts (10); pop r26, out SREG, pop r26 (5); reti (4) = 24
//   on_change: push r26 (2); ldi, sts (3); pop r26 (2); reti (4) = 11
static ticks: Atomic<u16> = Atomic.new(0)
static changed: Atomic<bool> = Atomic.new(false)

#[isr(TIMER0_OVF, budget = 40.cycles())]
#[ram]                                   // placed in SRAM, so the budget is exact even on an XIP part
fn tick() { ticks.add(1) }               // `ticks` is an Atomic<u16>

#[isr(PCINT0, budget = 12.cycles())]
fn on_change() { changed.store(true) }

fn main() -> never {
    loop {
        if changed.load() { ticks.store(0) }
    }
}
