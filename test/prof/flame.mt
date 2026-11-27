// mote: prof --host linux-aarch64 --flame --samples flame.samples
// The folded stacks of --flame (docs/prof.md §4.2): one line per stack,
// THREAD;TASK;outermost;…;innermost COUNT, sorted. The samples are in
// step, called from walk, called from main, and in walk itself; places in
// the file by source line (=FILE:LINE, +4 for a return address after its
// call's first instruction).
static var STATE: [u64; 64] = [0; 64]

fn step(i: usize) -> u64 {
    var x = STATE[i % 64]
    x = x *% 6364136223846793005 +% 1442695040888963407
    STATE[i % 64] = x
    x >> 33
}

fn walk(n: usize) -> u64 {
    var s: u64 = 0
    for i in 0..n {
        s +%= step(i)
    }
    s
}

fn main() -> u8 {
    let a = walk(1000)
    let b = walk(2000)
    if a == b { 1 } else { 0 }
}
