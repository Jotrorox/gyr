// mote: build --host linux-x86_64 -o /dev/null
// The x86-64 backend has no thread runtime yet (docs/threads.md §9, task
// 69): a program with a #[thread] fn is refused at build.
use thread

// error@+1: #[thread] runs on a host's threads (CAPS.threads), and linux-x86_64's backend has no thread runtime yet (Phase 4 task 69; docs/threads.md §9)
#[thread] fn worker() {}

fn main() -> u8 {
    thread.join(thread.spawn(worker).unwrap())
    0
}
