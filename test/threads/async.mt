// mote: check --host macos-aarch64
// A thread program on an executor of its own (docs/threads.md §2): the
// async thread fn is its program's async fn main, run by its own full
// executor, timer queue and wake source; two of its tasks beat on 5 ms
// timers, and when its main returns, its thread ends (hal.host.end), not
// the process: plain fn main, which runs no executor, joins it and goes
// on. Twice, so the second thread's executor starts from its own block's
// statics again. run.sh runs it on both AArch64 hosts.
use exec.full
use fmt.sink
use hal.timer
use os.stdio
use thread

static var BEATS: u32 = 0

// what a thread sends back (a type of its own: the u32 queue carries the
// jobs, and main would take its own job back from it)
struct Beats {
    n: u32,
}

async fn beat(n: u32) {
    for _ in 0..n {
        await timer.after(5.ms())
        BEATS += 1
    }
}

#[thread] async fn clocked() {
    let n = thread.qget<u32>()
    let a = spawn beat(n)
    let b = spawn beat(n + 1)
    let _ = await a.unwrap()
    let _ = await b.unwrap()
    thread.qput(Beats { n: BEATS })
}

fn main() -> u8 {
    var out = stdio.stdout()
    var round: u32 = 0
    while round < 2 {
        let t = thread.spawn_async(clocked).unwrap()
        thread.qput(3 + round)
        let n = thread.qget<Beats>().n
        thread.join(t)
        let _ = sink.print(&mut out, "round {}: the thread's executor ran its tasks to {} beats\n", round, n)
        round += 1
    }
    stdio.out("main goes on after both threads' executors ended\n")
    0
}
