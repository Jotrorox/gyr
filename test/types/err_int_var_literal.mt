// mote: check
fn f() {
    // error@+1: 'x' needs a type: an integer literal has no width; write 'var x: u8 = ...'
    var x = 0
}
