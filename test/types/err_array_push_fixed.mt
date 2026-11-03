// mote: check
fn f() {
    var a: [u8; 4] = [0; 4]
    // error@+1: cannot push: the length of [u8; 4] is fixed
    a.push(1)
}
