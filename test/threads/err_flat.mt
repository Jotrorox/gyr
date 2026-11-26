// mote: check --host macos-aarch64
// What crosses a queue is flat, as between cores (docs/threads.md §6): no
// reference at any depth, no growing array, no affine handle.
use thread

struct Job {
    name: Str,
}

struct Batch {
    ids: [u32; 4],
    owner: ?&u32,
}

#[thread] fn worker() {
    // error@+1: qget's T crosses threads, and what crosses must be flat, with no reference at any depth: Job.name is a reference (a string) (docs/threads.md §6)
    let j = thread.qget<Job>()
    var b = Batch { ids: [0; 4], owner: None }
    // error@+1: qpoll's T crosses threads, and what crosses must be flat, with no reference at any depth: Batch.owner is a reference (docs/threads.md §6)
    let _ = thread.qpoll<Batch>(&mut b)
}

fn main() -> u8 {
    thread.join(thread.spawn(worker).unwrap())
    // error@+1: qput's T crosses threads, and what crosses must be flat, with no reference at any depth: Job.name is a reference (a string) (docs/threads.md §6)
    thread.qput(Job { name: "x" })
    0
}
