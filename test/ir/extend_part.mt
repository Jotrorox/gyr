// mote: ir --verify --target rp2040
// extend on a part (docs/stacks.md §8.1): a loop of pushes, each with the
// checks a push makes (the max, the stack's limit), as `for b in s {
// xs.push(b) }` would be.
fn main() -> u8 {
    var a: [u8; >..] = []
    a.extend(b"0123")
    a[0]
}
