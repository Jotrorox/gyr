// mote: size --tasks
// f32 in the tasks of the full executor on the RP2350 (docs/thumb.md
// §6.11, §9; docs/exec.md §14): a Channel<f32, 4> between two tasks, the
// producer waking every millisecond, so TIMER_IRQ_0 interrupts code that
// holds an FP context and stacks the extended frame (104 bytes and 4 of
// realignment). The write hook's region below main's stack leaves room
// for it: f32_tasks.run.sim runs silent. Atomic add and or of a word are
// the ldrex/strex loops (docs/ir.md §2.4).
use exec.full.{Channel}
use hal.timer

static CH: Channel<f32, 4> = Channel.new()
static N: Atomic<u32> = Atomic.new(0)
static var acc: f32 = 0.0

async fn prod() -> never {
    var x: f32 = 0.5
    loop {
        await CH.send(x)
        x = x * 1.5
        N.add(1)
        await timer.after(1.ms())
    }
}

async fn main() -> never {
    spawn prod()
    loop {
        let v = await CH.recv()
        acc = acc + v
        N.or(0x100)
    }
}
