// mote: check
// extend (docs/stacks.md §8.1) appends a slice's elements to a growing
// array: a literal, a fixed array by reference, a slice, another growing
// array (ok_extend_kinds.mt: other element types); on a capped array all of
// it or nothing, an Option<()>.

fn main() {
    var a: [u8; >..] = []
    let b: [u8; 3] = [1, 2, 3]
    a.extend(b"xyz")
    a.extend(&b)
    a.extend(&b[1..3])
    var c: [u8; >..<] = []
    c.extend(&a)
    var d: [u8; ..8] = []
    let fitted: Option<()> = d.extend(b"abc")
    d.extend(&b).unwrap()
}
