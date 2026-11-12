// mote: stack --sim
// mote stack on the RP2040 (docs/stack.md §10): the deepest path from the
// startup goes into main and through a call with a stacked argument (the
// fifth word, in main's outgoing area, so part of main's locals); TIMER's
// alarm handler calls a function, so it pushes r4 and lr, on top of the
// 32-byte exception frame and the 4 bytes the core may leave to realign
// it; one interrupt level (no priority is set). paths.run.sim runs it with
// --profile: the watermark stays within the bound, and every exact
// function takes the cycles mote timing gives.
static var acc: u32 = 7
static hits: Atomic<u32> = Atomic.new(0)

fn leaf(a: u32, b: u32) -> u32 { a *% b }

fn wide(a: u32, b: u32, c: u32, d: u32, e: u32) -> u32 {
    leaf(a +% e, b) +% c +% d
}

#[isr_safe]
fn bump(x: u32) -> u32 { x +% 1 }

#[isr(TIMER_IRQ_0)]
fn alarm() {
    TIMER_INTR = 1
    TIMER_ALARM0 = TIMER_ALARM0 +% 50
    hits.store(bump(hits.load()))
}

fn main() {
    RESETS_RESET.timer = 0
    while RESETS_RESET_DONE.timer == 0 {}
    TIMER_ALARM0 = TIMER_TIMERAWL +% 50
    TIMER_INTE.alarm_0 = 1
    NVIC_ISER.timer_irq_0 = 1
    while hits.load() < 20 {
        acc = wide(1, 2, 3, 4, acc)
    }
}
