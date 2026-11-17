// mote: build --target rv32full --asm
// The trap entry's jump table (docs/rv32.md §4): four sources side by
// side, TIMER's four alarms, are cheaper as a table than as a test each:
// meinext's four times the source indexes the table, whose entry n is a
// jal to source n's handler; the #[ram] handler of TIMER_IRQ_3 is out of a
// jal's reach and its entry jumps to a veneer after the table (auipc t0 ;
// jalr zero, t0). __irq stacks only what the handlers write.
static seen: Atomic<u32> = Atomic.new(0)

#[isr(TIMER_IRQ_0)]
fn a0() {
    TIMER_INTR = 1
    seen.add(1)
}

#[isr(TIMER_IRQ_1)]
fn a1() {
    TIMER_INTR = 2
    seen.add(2)
}

#[isr(TIMER_IRQ_2)]
fn a2() {
    TIMER_INTR = 4
    seen.add(4)
}

#[ram]
#[isr(TIMER_IRQ_3)]
fn a3() { TIMER_INTR = 8 }

fn main() -> never {
    RESETS_RESET.timer = 0
    while RESETS_RESET_DONE.timer == 0 {}
    TIMER_INTE = 15
    NVIC_ISER.timer_irq_0 = 1
    NVIC_ISER.timer_irq_1 = 1
    NVIC_ISER.timer_irq_2 = 1
    NVIC_ISER.timer_irq_3 = 1
    loop {}
}
