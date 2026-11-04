// mote: check
// doc.pdf: "An ISR cannot call anything not marked #[isr_safe]"
// (docs/calls.md §2). The rule holds through every #[isr_safe] function
// the ISR reaches, and the error names the ISR and the path to the call
// or the static; an #[isr_safe] function reached from two ISRs is
// reported once, from the first.
static var total: u16 = 0

fn log() {}

#[isr_safe]
fn inner() {
    // error@+1: ISR 'edge' touches static var 'total' (edge -> outer -> inner -> total); data an ISR shares must be an Atomic<T> or a Critical<T>
    total = total +% 1
    // error@+1: ISR 'edge' calls 'log', which is not #[isr_safe] (edge -> outer -> inner -> log)
    log()
}

#[isr_safe]
fn outer() { inner() }

#[isr(INT0)]
fn edge() { outer() }

#[isr(PCINT0)]
fn changed() {
    outer()
    // error@+1: ISR 'changed' calls 'log', which is not #[isr_safe] (changed -> log)
    log()
}

fn main() -> never {
    loop { log() }
}
