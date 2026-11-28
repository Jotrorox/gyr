// mote: check
// extend's elements are any scalar type (docs/stacks.md §8.1): integers of
// any width, floats, bools; through a &mut parameter too.
fn add(to: &mut [u16; >..], s: &[u16]) { to.extend(s) }

fn main() {
    var w: [u16; >..] = []
    add(&mut w, &[7, 8])
    var f: [f32; >..] = []
    f.extend(&[1.0, 2.0])
    var t: [bool; >..] = []
    t.extend(&[true])
    var q: [i64; >..<] = []
    q.extend(&[-1, 2])
}
