// mote: check
fn fill(xs: &mut [u8]) {}
fn f() {
    var buf: [u8; ..16] = []
    // error@+1: expected &mut [u8], found &ram [u8; ..16]; borrow it with '&mut'
    fill(&buf)
}
