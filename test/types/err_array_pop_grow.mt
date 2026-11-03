// mote: check
fn f() {
    var g: [u8; >..] = []
    // error@+1: cannot pop a grow-only array [u8; >..]; use [T; >..<]
    g.pop()
}
