// mote: build --target rp2040 --asm
// An interrupt handler (docs/thumb.md §4, §5, §6.5): TIMER's alarm 0 every
// 100 us, its #[isr] a plain AAPCS function in the vector table's slot of
// TIMER_IRQ_0 (the table ends there: no unbound interrupt can be
// enabled); the handler counts in an Atomic<u32> and re-arms the alarm.
// main sleeps in wfi, and reads the count with interrupts off around a
// 64-bit total (cpsid / msr primask). isr.run.sim runs it.
use hal.cpu

static ticks: Atomic<u32> = Atomic.new(0)
static var total: u64 = 0

#[isr(TIMER_IRQ_0)]
fn alarm() {
    TIMER_INTR = 1
    TIMER_ALARM0 = TIMER_ALARM0 +% 100
    ticks.add(1)
}

fn main() -> never {
    RESETS_RESET.timer = 0
    while RESETS_RESET_DONE.timer == 0 {}
    TIMER_ALARM0 = TIMER_TIMELR +% 100
    TIMER_INTE.alarm_0 = 1
    NVIC_ISER.timer_irq_0 = 1
    loop {
        cpu.cpu_sleep(false)
        total = total +% ticks.load() as u64
    }
}
