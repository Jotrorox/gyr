// mote: size --stacks
// An array that no longer grows may sit under another (docs/stacks.md
// §3.2): 'header' is done growing before 'body' is declared, so 'body'
// goes on top of it on the same stack; only an array pushed while another
// is above it needs a stack of its own. The two are live at once, so the
// high-water mark is their sum.
fn main() {
    var header: [u8; >..] = []
    for i in 0..4 { header.push(i) }
    var body: [u8; >..] = []
    for i in 0..6 { body.push(header[i % 4] +% 10) }
    assert(header.len() == 4)
    assert(body.len() == 6)
    assert(body[5] == 11)
}
