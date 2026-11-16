// mote: build --target rv32full --asm --debug --sim
// The write hook's side table on the RV32 backend (docs/rv32.md §8, docs/thumb.md
// §9): test/thumb/hook.mt on the full test part. A call pushes a
// callee's frame below main's stack pointer while the callee's code runs, so
// the table the build makes is silent on this program; hook.run.sim runs
// it with a deliberately wrong table and the hook fires.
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
