// mote: build --sim -o /dev/null
// The full executor under [target] opt = "debug" with no timer wait
// (docs/exec.md §14.4): clock_start's `if cpu.bound(TIMER_IRQ_0.vector)
// { exec_clock() }` folds away with the bound, so the manifest's
// exec_clock, which enables TIMER_IRQ_0, is not in the image. The fold
// once came a round late, which only pass inline's clean-up gave: under
// opt = "debug" the build was refused for enabling an interrupt with no
// handler. signal.run.sim runs it.
use exec.full.{Signal}

static GO: Signal<u32> = Signal.new()
static DONE: Atomic<u32> = Atomic.new(0)

async fn waiter() {
    let v = await GO.wait()
    DONE.store(v)
}

async fn main() {
    spawn waiter()
    GO.signal(5)
}
