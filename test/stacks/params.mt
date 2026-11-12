// mote: size --stacks
// A callee grows its caller's array through a reference (docs/stacks.md
// §3.1, §7): 'append' pushes through 'to', so the IR makes one instance
// of it per stack of the arrays it is given (append{ds0}, append{ds1});
// 'twice' forwards its parameter, and a push through it lands on its
// caller's array. 'a' is pushed while 'b' is above it: two stacks.
fn append(to: &mut [u16; >..], v: u16, n: u8) {
    for i in 0..4 {
        if i < n { to.push(v + i as u16) }
    }
}

fn twice(to: &mut [u16; >..], v: u16) {
    append(to, v, 2)
    append(to, v + 100, 2)
}

fn main() {
    var a: [u16; >..] = []
    var b: [u16; >..] = []
    append(&mut b, 50, 1)
    twice(&mut a, 1)
    append(&mut b, 60, 3)
    assert(a.len() == 4)
    assert(a[3] == 102)
    assert(b.len() == 4)
    assert(b[0] == 50)
    assert(b[3] == 62)
}
