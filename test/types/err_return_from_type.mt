// mote: check
// A target that returns no Result takes exactly its result type.
fn visit(x: u8) {
    // error@+1: expected u8, found bool
    if x == 0 { return false from find }
}
fn find(x: u8) -> u8 {
    visit(x)
    0
}
