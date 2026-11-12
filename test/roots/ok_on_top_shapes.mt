// mote: check
// Programs the one-on-top rule accepts (docs/stacks.md §3.2): arrays in
// sibling scopes; an array under another once it no longer grows; a
// callee's array above a caller's that it does not push; and a reference
// that may be either of two arrays when neither is above the other while
// it pushes.
fn grow(xs: &mut [u8; >..], v: u8) { xs.push(v) }

fn local(v: u8) -> u8 {
    var t: [u8; >..] = [v, v]
    t.len() as u8
}

fn main() {
    {
        var a: [u8; >..] = [1]
        a.push(2)
    }
    {
        var b: [u8; >..] = [3]
        b.push(local(4))
    }
    var done: [u8; >..] = [1, 2]
    var after: [u8; >..] = []
    after.push(done[0])
    var x: [u8; >..] = []
    var y: [u8; >..] = []
    let r = if done.len() > 1 { &mut x } else { &mut y }
    grow(r, 5)
    grow(&mut y, 6)
}
