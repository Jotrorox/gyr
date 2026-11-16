// mote: build --target rv32full -o /dev/null
// An interrupt enabled at the controller that the program does not bind
// (docs/rv32.md §4): the trap entry's jump table ends at the last bound
// source, so the store of its bit to IRQ_ENABLES' set word is an error
// naming it, as on Thumb.
fn main() -> never {
    // error@+1: this write may enable the TIMER_IRQ_1 interrupt, but the program binds no #[isr(TIMER_IRQ_1)], so the trap entry would find no handler for source 1; bind one with #[isr(TIMER_IRQ_1)] fn …
    NVIC_ISER.timer_irq_1 = 1
    loop {}
}
