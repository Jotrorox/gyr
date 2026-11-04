// mote: ir --after async --verify
// A select arm may wait on a handle (docs/async.md §8): the arm is ready
// when the task's slot is DONE, and its result is read from the slot,
// which is then free again. The arms are polled in order and the first
// ready one runs; the loser here is a wait, which needs no cancel. Joining
// a task that was cancelled traps (`cancelled`).
static TICK: Atomic<bool> = Atomic.new(false)

async fn worker() -> u8 {
    await TICK.wait()
    7
}

async fn main() {
    if let Ok(h) = spawn worker() {
        select {
            v = h => {}
            _ = TICK.wait() => {}
        }
    }
}
