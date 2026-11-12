// mote: check
// A reference assigned more than one array (docs/stacks.md §3.1) makes
// them share a stack; the call of 'grow' pushes through 'r' onto 'old'
// while 'new' is above it.
fn grow(xs: &mut [u16; >..]) { xs.push(7) }

fn main() {
    var old: [u16; >..] = [1]
    var r = &mut old
    var new: [u16; >..] = []
    new.push(2)
    // error@+1: this call of 'grow' pushes onto 'old' while 'new' is on top of its data stack
    grow(r)
    r = &mut new
    grow(r)
}
