// mote: ir --host macos-aarch64
// A checked data stack on an AArch64 host (docs/host.md §13.1, Phase 4 task
// 73): the count of xs is unbounded (a while loop pushes), so on a part its
// declaration and each push compare the new top with the stack's limit
// (check_le, reason stack); on the host the stack is a reservation with a
// guard above it, and neither compares: the top is stored as it is. The
// length is a u32 (the view [u32; ..268435456]) and needs no compare either.
fn main() -> u8 {
    var xs: [u32; >..] = []
    var i: u32 = 0
    while i < 1000 {
        xs.push(i)
        i = i + 1
    }
    (xs.len() % 251) as u8
}
