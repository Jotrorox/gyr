// mote: stack --sim
// test/thumb/stack/paths.mt on the full test part (docs/stack.md §12):
// the deepest path from the startup goes into main and through a call of
// five words, all in a0-a4 here (eight argument registers). TIMER's alarm
// handler is called from the trap entry's jump table, so its entry adds
// the 80 bytes __irq stacks (ra, t0-t6, a0-a7, gp, tp); handlers do not
// nest. paths.run.sim runs it with --profile: the watermark stays within
// the bound.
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
