// mote: size --stacks --host macos-aarch64
// A growing array's length on a host is a u32 (docs/host.md §13.1): its
// view is [T; ..N], N the elements the region holds, so the length takes 4
// bytes of its stack (7 of padding, 4 of length, 70000 × 4 of elements,
// 280011 rounded up to 280016)
// and a push past 65535 elements no longer traps (bench/goose/run.sh runs
// sum.mt with a million). It was a u16 until Phase 4 task 71.
const N: u32 = 70000

fn main() -> u8 {
    var xs: [u32; >..] = []
    for i in 0..N { xs.push(i) }
    (xs.len() % 251) as u8
}
