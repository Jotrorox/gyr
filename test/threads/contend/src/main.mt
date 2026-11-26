// mote: check
// The queues under contention (docs/threads.md §6): eight workers take
// 40 000 jobs from one queue and put their results on another while main
// fills the first, every put and take under the queue's lock, a futex
// mutex taken by Atomic swap. When the AArch64 backend's swap gave its
// exclusive store's status instead of the old value (its address and its
// operand in scratch registers), the lock excluded nobody, and about one
// run in thirty of the threaded Mandelbrot lost a value and hung; here
// that is a wrong count or sum, or the run's limit. run.sh runs it on both
// AArch64 hosts, plain and with --check-roots.
use fmt.sink
use os.stdio
use thread

const JOBS: u32 = 40000
const WORKERS: u32 = 8

struct Job {
    k: u32,
}

struct Done {
    k: u32,
}

#[thread] fn worker() {
    loop {
        let j = thread.qget<Job>()
        if j.k == 0 {
            break
        }
        thread.qput(Done { k: j.k })
    }
}

fn main() -> u8 {
    var out = stdio.stdout()
    var ids: [thread.Thread; ..8] = []
    for _ in 0..WORKERS {
        ids.push(thread.spawn(worker).unwrap())
    }
    var sum: u64 = 0
    var got: u32 = 0
    var k: u32 = 1
    while k <= JOBS {
        thread.qput(Job { k: k })
        k += 1
        // take what has come back meanwhile, without waiting
        var d = Done { k: 0 }
        while thread.qpoll<Done>(&mut d) {
            sum += d.k as u64
            got += 1
        }
    }
    while got < JOBS {
        sum += thread.qget<Done>().k as u64
        got += 1
    }
    for _ in 0..WORKERS {
        thread.qput(Job { k: 0 })
    }
    for t in ids {
        thread.join(t)
    }
    let _ = sink.print(&mut out, "{} results through two queues and eight workers, their sum {} (expected {})\n",
        got, sum, (JOBS as u64) * (JOBS as u64 + 1) / 2)
    0
}
