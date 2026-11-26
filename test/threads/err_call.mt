// mote: check --host linux-aarch64
// A #[thread] fn is started by its program, never called or taken as a
// value otherwise (docs/threads.md §1).
use thread

#[thread] fn worker() {}

fn main() -> u8 {
    // error@+1: worker is a #[thread] fn: its program starts it, through thread.spawn(worker) (spawn_contained, spawn_async) or blocking.start(worker), and nothing calls it or takes its value otherwise (docs/threads.md §1)
    worker()
    // error@+1: worker is a #[thread] fn: its program starts it, through thread.spawn(worker) (spawn_contained, spawn_async) or blocking.start(worker), and nothing calls it or takes its value otherwise (docs/threads.md §1)
    let f = worker
    thread.join(thread.spawn(worker).unwrap())
    0
}
