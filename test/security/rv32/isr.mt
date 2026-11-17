// mote: sim --until 30ms
// A stack overflow with an interrupt handler bound (docs/security.md §10):
// mtvec is the trap entry __irq, which in a guard build looks at mcause
// before it touches the stack and sends every exception on to __guard
// (on an overflow sp is in the guard, and its frame would be a second
// fault). TIMER's alarm fires every 20 us while overflow_main.mt's lying
// recursion runs the stack down; the guard under the stack is deep enough
// for two of the largest frame and the trap entry's 80 bytes (256 bytes:
// mote size --mpu), so whichever frame reaches it first stores into it.
// The fault names the main stack's guard; the second boot stays.
use hal.cpu

static ticks: Atomic<u32> = Atomic.new(0)
static var depth: u32 = 0

#[isr(TIMER_IRQ_0)]
fn alarm() {
    TIMER_INTR = 1
    TIMER_ALARM0 = TIMER_ALARM0 +% 20
    ticks.add(1)
}

#[recursive(max_depth = 4)]
fn dive(k: u32) -> u32 {
    depth = k
    if k == 0 { 0 } else { dive(k - 1) +% 1 }
}

fn main() -> never {
    if cpu.boot() & 0x8000 == 0 {
        RESETS_RESET.timer = 0
        while RESETS_RESET_DONE.timer == 0 {}
        TIMER_ALARM0 = TIMER_TIMELR +% 20
        TIMER_INTE.alarm_0 = 1
        NVIC_ISER.timer_irq_0 = 1
        depth = dive(1_000_000)
    }
    loop {}
}
