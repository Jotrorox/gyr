// mote: check --host macos-aarch64
// Threads (docs/threads.md §10): four workers of one thread fn, jobs to
// them and results back through the typed queues, each worker's statics
// its own block's (CALLS starts at 100 in every thread, from the
// program's template, and counts that thread's jobs), then a quit job
// each and a join each. run.sh runs it on both AArch64 hosts.
use fmt.sink
use os.stdio
use thread

static var CALLS: u32 = 100

struct Job {
    n: i32,
}

struct Done {
    n: i32,
    calls: u32,
    sq: i64,
}

#[thread] fn worker() {
    loop {
        let job = thread.qget<Job>()
        if job.n < 0 {
            break
        }
        CALLS += 1
        thread.qput(Done { n: job.n, calls: CALLS, sq: job.n as i64 * job.n as i64 })
    }
}

fn main() -> u8 {
    var out = stdio.stdout()
    var ids: [thread.Thread; ..4] = []
    for _ in 0..4 {
        ids.push(thread.spawn(worker).unwrap())
    }
    for i in 0..40 {
        thread.qput(Job { n: i as i32 })
    }
    var sum: i64 = 0
    var low: u32 = 1000
    var high: u32 = 0
    for _ in 0..40 {
        let d = thread.qget<Done>()
        sum += d.sq
        if d.calls < low { low = d.calls }
        if d.calls > high { high = d.calls }
    }
    for _ in 0..4 {
        thread.qput(Job { n: -1 })
    }
    for t in ids {
        thread.join(t)
    }
    let _ = sink.print(&mut out, "40 jobs, the squares' sum {}\n", sum)
    let _ = sink.print(&mut out, "each thread's CALLS from 100: lowest {}, at most 140: {}\n", low,
        high <= 140)
    // the slots are free again: four more
    for _ in 0..4 {
        let t = thread.spawn(worker).unwrap()
        thread.qput(Job { n: -1 })
        thread.join(t)
    }
    stdio.out("spawned again into the freed slots\n")
    0
}
