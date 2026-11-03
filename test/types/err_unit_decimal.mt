// mote: check
fn f() {
    // error@+1: a decimal literal needs a unit or a float type, as in 3.3.v()
    let x = 3.3
}
