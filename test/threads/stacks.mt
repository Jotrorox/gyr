// mote: check --host macos-aarch64
// A thread's own data stacks (docs/threads.md §7): three workers grow a
// growing array each, at once, every thread on its own data stacks'
// reservation (mapped when it starts, the guards above them, unmapped by
// join), whose tops are its block's. run.sh runs it on both AArch64
// hosts, plain and with --check-roots.
use fmt.sink
use os.stdio
use thread

struct Ask {
    n: u32,
}

struct Sum {
    n: u32,
    sum: u64,
    len: u32,
}

#[thread] fn summer() {
    loop {
        let a = thread.qget<Ask>()
        if a.n == 0 {
            break
        }
        var xs: [u64; >..] = []
        for i in 0..a.n {
            xs.push(i as u64)
        }
        var s: u64 = 0
        for x in xs {
            s += x
        }
        thread.qput(Sum { n: a.n, sum: s, len: xs.len() as u32 })
    }
}

fn main() -> u8 {
    var out = stdio.stdout()
    var ids: [thread.Thread; ..3] = []
    for _ in 0..3 {
        ids.push(thread.spawn(summer).unwrap())
    }
    for k in 0..6 {
        thread.qput(Ask { n: 100000 + k as u32 })
    }
    var total: u64 = 0
    var elems: u32 = 0
    for _ in 0..6 {
        let s = thread.qget<Sum>()
        total += s.sum
        elems += s.len
    }
    for _ in 0..3 {
        thread.qput(Ask { n: 0 })
    }
    for t in ids {
        thread.join(t)
    }
    let _ = sink.print(&mut out, "six arrays of {} elements in all, their sum {}\n", elems, total)
    0
}
