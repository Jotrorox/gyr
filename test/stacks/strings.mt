// mote: size --stacks
// A growing array of bytes is how Mote builds text (doc.pdf, "Strings":
// [u8; >..] builds, Str views; docs/stacks.md §2): it may start from a
// string, whose bytes are copied in one go, and from [v; N].
fn main() {
    var s: [u8; >..] = "abc"
    s.push(100)
    let v = s.as_str()
    assert(s.len() == 4)
    assert(s[0] == 97)
    assert(s[3] == 100)
    var pad: [u8; >..] = [32; 5]
    assert(pad.len() == 5)
    assert(pad[4] == 32)
}
