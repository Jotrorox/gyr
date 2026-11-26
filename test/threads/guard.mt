// mote: check --host macos-aarch64
// Traps on threads (docs/threads.md §7): a contained worker recurses
// without end into its stack's guard, which the guard handler names (the
// thread's stack, by its program) and which ends that thread alone, wait
// giving the reason stack; then a worker spawned plainly runs an index
// out of bounds, and its trap is the program's: its line, and the process
// ends with 128 + bounds. run.sh runs it on both AArch64 hosts.
use fmt.sink
use os.stdio
use thread

struct Deep {
    k: u32,
}

struct Back {
    v: u32,
}

#[recursive(max_depth = 1000)]
fn deep(k: u32) -> u32 {
    var pad: [u32; 16] = [k; 16]
    if k == 0 {
        return 0
    }
    pad[k % 16] + deep(k - 1)
}

#[thread] fn runaway() {
    let d = thread.qget<Deep>()
    thread.qput(Back { v: deep(d.k) })
}

#[thread] fn reckless() {
    let d = thread.qget<Deep>()
    let xs: [u32; 4] = [1, 2, 3, 4]
    thread.qput(Back { v: xs[d.k as usize] })
}

fn main() -> u8 {
    var out = stdio.stdout()
    let r = thread.spawn_contained(runaway).unwrap()
    thread.qput(Deep { k: 4000000000 })
    var why = thread.Why { trapped: false, reason: 0 }
    let ok = thread.wait(r, &mut why)
    let _ = sink.print(&mut out, "the runaway returned: {}; it trapped: {}\n", ok, thread.name(&why))
    let t = thread.spawn(reckless).unwrap()
    thread.qput(Deep { k: 9 })
    thread.join(t)
    stdio.out("not reached: the reckless worker's trap ends the program\n")
    0
}
