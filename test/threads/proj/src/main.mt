// mote: check
// [threads] (docs/threads.md §5.1) from this project's mote.toml: max = 3
// slots, so a fourth spawn is Err(Full) with errno 0 until one is joined;
// workers = 2 is what thread.workers() gives; queue = 4 values, so a
// fifth qput waits until a worker takes one. run.sh runs it on both
// AArch64 hosts.
use fmt.sink
use os.stdio
use thread

struct Tick {
    n: u32,
}

struct Tock {
    n: u32,
}

#[thread] fn echo() {
    loop {
        let t = thread.qget<Tick>()
        if t.n == 0 {
            break
        }
        thread.qput(Tock { n: t.n })
    }
}

fn main() -> u8 {
    var out = stdio.stdout()
    let _ = sink.print(&mut out, "slots {}, workers {}, queue {}\n", thread.MAX, thread.workers(),
        thread.QUEUE)
    var ids: [thread.Thread; ..3] = []
    for _ in 0..3 {
        ids.push(thread.spawn(echo).unwrap())
    }
    match thread.spawn(echo) {
        Ok(_) => stdio.out("a fourth thread: no limit?\n"),
        Err(e) => { let _ = sink.print(&mut out, "a fourth: Full, errno {}\n", e.errno) }
    }
    // more ticks than the queue holds: the workers make room as they go
    var sum: u32 = 0
    for i in 1..11 {
        thread.qput(Tick { n: i as u32 })
        if i > 4 {
            sum += thread.qget<Tock>().n
        }
    }
    for _ in 0..4 {
        sum += thread.qget<Tock>().n
    }
    for _ in 0..3 {
        thread.qput(Tick { n: 0 })
    }
    for t in ids {
        thread.join(t)
    }
    let _ = sink.print(&mut out, "ten ticks through a queue of four, their sum {}\n", sum)
    0
}
