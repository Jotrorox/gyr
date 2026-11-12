// mote: build --target rp2040 -o /dev/null
// An interrupt enabled at the NVIC that the program does not bind
// (docs/thumb.md §4): it would run into __bad_interrupt, so the write is an
// error naming the vector, as on AVR.
fn main() -> never {
    // error@+1: this write may enable the TIMER_IRQ_1 interrupt, but the program binds no #[isr(TIMER_IRQ_1)], so it would run into vector 16, which has no handler; bind one with #[isr(TIMER_IRQ_1)] fn …
    NVIC_ISER.timer_irq_1 = 1
    loop {}
}
