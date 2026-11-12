// mote: ir --verify --target atmega328p --after reach
// Data stacks in the IR (docs/ir.md §4, docs/stacks.md §7): a growing
// array is the [T; ..65535] it is laid out as, at an offset into the
// region (@ds.region) that its stack's top (@ds.top0, a u16) gave; a push
// stores the top past the new element before the element and the length;
// a checked stack's push compares the top with the stack's limit
// (check_le … stack), a max = compares the length (check_lt); every exit
// of a scope stores the mark back. 'append' has one instance per stack of
// the arrays it pushes onto.
fn append(to: &mut [u16; >..], v: u16) { to.push(v) }

fn grown(n: u8) -> [u8; >..] {
    var out: [u8; >..] = [1]
    var i: u8 = 0
    while i < n {
        out.push(i)
        i += 1
    }
    out
}

fn main() {
    var a: [u16; >..] = []
    var b: [u16; >..] = [] max = 4
    append(&mut a, 2)
    var n: u8 = 0
    while n < 3 {
        append(&mut b, n as u16)
        n += 1
    }
    let g = grown(3)
    for i in 0..2 {
        var s: [u8; >..] = "ab"
        if s.len() > i as usize { break }
    }
    a.push(g.len() as u16)
}
