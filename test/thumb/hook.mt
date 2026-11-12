// mote: build --target rp2040 --asm --debug --sim
// The write hook's side table (docs/thumb.md §9): one region, below main's
// stack from the end of .bss, over main's code after its prologue. A call
// pushes a callee's frame below main's stack pointer while the callee's
// code runs, so the table is silent on this program; hook.run.sim runs it
// with a deliberately wrong table and the hook fires.
static var total: u32 = 0

fn fill(n: u32) -> u32 {
    var buf: [u32; 8] = [0; 8]
    for i in 0..8 { buf[i] = n +% i as u32 }
    buf[3] +% buf[7]
}

fn main() {
    var mine: [u32; 4] = [1, 2, 3, 4]
    mine[total as usize] = fill(10)
    total = mine[0] +% mine[3]
}
