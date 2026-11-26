// mote: check --host macos-aarch64
// A supervisor (docs/threads.md §5, §7, §10): a worker started with
// spawn_contained traps on its first three attempts (an index out of
// bounds, an unwrap of None, an overflow), each trap ending that thread
// alone, its reason in its slot, which wait gives; the supervisor logs it
// and spawns the worker again into the freed slot, until an attempt
// returns. run.sh runs it on both AArch64 hosts, plain and --check-roots.
use fmt.sink
use os.stdio
use thread

struct Work {
    attempt: u32,
}

#[thread] fn flaky() {
    let w = thread.qget<Work>()
    let xs: [u8; 3] = [1, 2, 3]
    if w.attempt == 0 {
        let i = w.attempt as usize + 3
        thread.qput(xs[i] as u32)
    }
    if w.attempt == 1 {
        var none: ?u32 = None
        if xs[0] == 1 {
            none = None
        }
        thread.qput(none.unwrap())
    }
    if w.attempt == 2 {
        let big = xs[2] + 253
        thread.qput(big as u32)
    }
    thread.qput(w.attempt + 100)
}

fn main() -> u8 {
    var out = stdio.stdout()
    var attempt: u32 = 0
    loop {
        let t = thread.spawn_contained(flaky).unwrap()
        thread.qput(Work { attempt: attempt })
        var why = thread.Why { trapped: false, reason: 0 }
        if thread.wait(t, &mut why) {
            let _ = sink.print(&mut out, "attempt {} returned\n", attempt)
            break
        }
        let _ = sink.print(&mut out, "attempt {} trapped: {} (reason {}); restarting\n", attempt,
            thread.name(&why), why.reason)
        attempt += 1
    }
    let v = thread.qget<u32>()
    let _ = sink.print(&mut out, "its result {}, after {} restarts\n", v, attempt)
    var none = 0 as u32
    if thread.qpoll<u32>(&mut none) {
        stdio.out("a value too many\n")
        return 1
    }
    stdio.out("the queue is empty\n")
    0
}
