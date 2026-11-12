// mote: stack
// Interrupt priorities on the RP2040 (docs/stack.md §10): the program
// writes NVIC_IPR, so its interrupts may nest, one handler active per
// priority level (four on the M0+'s two priority bits): the worst case is
// main and the deepest entries of as many levels.
static a: Atomic<u32> = Atomic.new(0)

#[isr_safe]
fn deep(x: u32) -> u32 { x +% 1 }

#[isr(TIMER_IRQ_0)]
fn first() {
    TIMER_INTR = 1
    a.store(deep(a.load()))
}

#[isr(TIMER_IRQ_1)]
fn second() {
    TIMER_INTR = 2
    a.store(a.load() +% 2)
}

fn main() -> never {
    NVIC_IPR0 = 0x0000_4000          // TIMER_IRQ_1 at priority 1, below TIMER_IRQ_0's 0
    loop {}
}
