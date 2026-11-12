// mote: size --target rp2040 -v
// An NVIC_ISER write of a value computed at run time (docs/thumb.md §4):
// it may enable any interrupt, so the vector table keeps all 47 entries,
// unbound ones at __bad_interrupt; mote size -v says why, and reports each
// function's size and frame (§11).
static var lines: u32 = 1

#[isr(TIMER_IRQ_0)]
fn tick() {
    TIMER_INTR = 1
}

fn main() -> never {
    NVIC_ISER = lines
    loop {}
}
