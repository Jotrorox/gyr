// mote: size --stacks --host linux-x86_64
// The x86-64 backend reserves the data stacks as the AArch64 one does
// (docs/host.md §13.1, task 69): mote.toml's 2 GB is each checked stack's
// reservation, with a guard above it, mapped by _start (MAP_NORESERVE).
// Task 72 refused it there, when its region was a .bss static of at most
// 1 GiB.
fn main() -> u8 {
    var xs: [u8; >..] = []
    var i: u32 = 0
    while i < 10 {
        xs.push(1)
        i = i + 1
    }
    xs.len() as u8
}
