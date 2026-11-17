// mote: build --target rv32full --asm
// The trap entry (docs/rv32.md §4): test/thumb/isr.mt's TIMER alarm every
// 100 us on the full test part, its #[isr] a plain ILP32 function. The
// startup sets mtvec to __irq, aligned to 4 for mtvec's mode bits, and
// turns mie.MEIE and mstatus.MIE on; __irq stacks what its handlers and
// what they call write (and its own registers), checks mcause's interrupt
// bit, and asks meinext for each pending source; with two sources far
// apart (TIMER_IRQ_0 and SIO_IRQ_PROC0, 15) it tests each in turn rather
// than keep a jump table to 15 (table.mt has the table); the #[ram]
// handler of SIO_IRQ_PROC0 is out of a jal's reach and is called by auipc
// ra ; jalr ra. The store of NVIC_ISER's bit is Xh3irq's csrrs meiea
// (IRQ_ENABLES, docs/manifest.md §24.4). isr.run.sim runs it.
use hal.cpu

static ticks: Atomic<u32> = Atomic.new(0)
static var total: u64 = 0

#[isr(TIMER_IRQ_0)]
fn alarm() {
    TIMER_INTR = 1
    TIMER_ALARM0 = TIMER_ALARM0 +% 100
    ticks.add(1)
}

#[ram]
#[isr(SIO_IRQ_PROC0)]
fn fifo() { SIO_FIFO_ST = 0xc }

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
