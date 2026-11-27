// mote: size --stacks --host macos-aarch64
// An extend past a data stack's reservation (docs/stacks.md §8.1,
// docs/host.md §13.1): one copy of 4 MB onto a stack that reserves 1 MB.
// Nothing compares; the copy runs upward from the top, so its first store
// past the reservation is into the guard above it, and the trap names data
// stack 0 before a byte beyond the guard is written. (A slice, not &BIG:
// an extend of a fixed array counts its elements, and the stack would be
// proven, reserving 4 MB.)
static BIG: [u8; 4194304] = [7; 4194304]

fn main() -> u8 {
    var xs: [u8; >..] = []
    xs.push(1)
    let n = BIG.len() - xs.len() as usize + 1
    xs.extend(&BIG[0..n])
    xs[xs.len() - 1]
}
