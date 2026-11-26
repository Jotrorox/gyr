// mote: check --host macos-aarch64
// The statics rule between threads (docs/threads.md §3): each #[thread]
// fn is a program of its own, so a plain static main and a worker both
// reach is refused, at the worker's first use, and so is an Atomic (which
// serves a signal handler and its program, not two threads). A static
// only the worker reaches is its own (each thread's block has a copy), and
// an immutable one is one both read.
use thread

static var COUNT: u32 = 0
static var MINE: u32 = 0
static READY: Atomic<bool> = Atomic.new(false)
static LIMIT: u32 = 10

fn bump() {
    // error@+1: static var 'COUNT' is touched by two programs, main (main -> bump) and thread worker (worker -> bump); each thread runs a program of its own, so a static belongs to one of them: what two programs share crosses through qput and qget (docs/threads.md §3)
    COUNT += 1
}

#[thread] fn worker() {
    bump()
    MINE += LIMIT
    // error@+1: 'READY' (Atomic<bool>) is reached by two programs, main (main) and thread worker (worker); Atomic and Critical serve a signal handler and its program, not two threads: what two programs share crosses through qput and qget (docs/threads.md §3)
    READY.store(true)
}

fn main() -> u8 {
    bump()
    let t = thread.spawn(worker).unwrap()
    thread.join(t)
    if READY.load() { LIMIT as u8 } else { 0 }
}
