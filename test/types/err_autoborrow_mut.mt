// mote: check
// Only a shared reference is taken for the call: a &mut parameter wants
// the borrow written out, so a mutation is visible at the call.
struct Count { n: u8 }

fn bump(c: &mut Count) { c.n = c.n +% 1 }

fn main() {
    var c = Count { n: 0 }
    // error@+1: expected &mut Count, found Count
    bump(c)
}
