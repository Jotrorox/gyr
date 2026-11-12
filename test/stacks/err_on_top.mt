// mote: check
// The one-on-top rule (docs/stacks.md §3): 'r' may point to 'a' or 'b',
// so the two share one stack (a push through r lands on one stack,
// whichever it is). 'b' is declared after 'a' and is in scope when r
// pushes, so pushing onto a would write over b: an error naming the
// array that is on top.
fn main() {
    var a: [u8; >..] = []
    var b: [u8; >..] = []
    b.push(1)
    let r = if b.len() > 0 { &mut a } else { &mut b }
    // error@+1: push onto 'a' while 'b' is on top of its data stack
    r.push(2)
}
