// mote: check
// push and pop where the length can change.
fn f() -> usize {
    var b: [u8; ..4] = []
    b.push(1)
    let p: Option<u8> = b.pop()
    b.clear()
    var g: [u8; >..] = []
    g.push(2)
    b.len() + g.len
}
