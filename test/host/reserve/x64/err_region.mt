// mote: check --host linux-x86_64
// The x86-64 backend keeps task 72's region (docs/host.md §13.1): a .bss
// static of [memory] data split into the stacks' shares, each push onto a
// checked stack comparing its top, at most 1 GiB. mote.toml's 2 GB, which
// an AArch64 host takes as each checked stack's reservation, is refused
// at its value.
fn main() -> u8 {
    var xs: [u8; >..] = []
    var i: u32 = 0
    while i < 10 {
        xs.push(1)
        i = i + 1
    }
    xs.len() as u8
}
