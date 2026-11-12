// mote: check
// max = N on a growing array's declaration (docs/stacks.md §2): a literal,
// a const or comptime, of type usize.
const LINE: usize = 80

fn f() -> usize {
    var a: [u8; >..] = [] max = 16
    var b: [u16; >..<] = [] max = LINE
    var c: [u8; >..] = [1, 2] max = comptime (LINE / 2)
    a.push(1)
    b.push(2)
    a.len() + b.len() + c.len()
}
