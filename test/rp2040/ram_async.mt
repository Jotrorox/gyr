// mote: size
// #[ram] on an async fn (docs/thumb.md §15): its poll function, which the
// executor calls, goes to SRAM (`settle.poll`); the rest of the program,
// the micro executor included, stays in flash. A #[ram] fn is not inlined
// into a caller in flash, however small (`bump`, docs/passes.md §9), nor
// flattened into the task that awaits it. ram_async.run.sim runs it.
use hal.timer

static var out: u32 = 0
static flag: Atomic<bool> = Atomic.new(false)

#[ram]
async fn settle() -> u32 {
    await flag.wait()
    7
}

#[ram]
fn bump(a: u32) -> u32 { a +% 1 }

async fn main() {
    flag.store(true)
    out = bump(await settle())
    await timer.after(1.ms())
}
